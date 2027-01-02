# SPDX-License-Identifier: GPL-3.0-or-later
"""Convert a Dead or Alive 4 costume (XPR2 .tpr + .cat + optional head) to DOA2U.

Produces plain DOA2U XPR0 + CAT 0x20 plus an optional native MULTI_CLOTH (.mcl)
sidecar consumed by recomp-runtime/multi_cloth.c. Adapts DOA4 skeletons onto
each host fighter's stock DOA2U joint offsets and eye-bone pivots measured from
DOA2U's datahdd2.afs.
"""
from dataclasses import dataclass
import io
from pathlib import Path
import struct

try:
    import numpy as np
except ImportError:
    np = None

from costume_doa4_cloth import low_maps, make_mcl, mcl_objects, physics_section, records, vertex_indices
from costume_doa4_rig import (
    MEASURED_EYES,
    PARENT,
    WRIST,
    adapt_skeleton,
    compare_skeleton,
    load_stock_host_data,
    quantize,
)
import costume_doa4_x360 as x360
from disc_source import resolve_disc_file
from costume_format import (
    AfsReader,
    CAT_LIMIT,
    MAX_CHAIN_LINKS,
    PHYSICS_POOL_LIMIT,
    SLOT_OBJECTS,
    XPR_DATA_LIMIT,
    XPR_SLOT_LIMIT,
    apa_block,
    apv_sets,
    check_physics_limits,
    decrypt_doa2u,
    matmul,
    nearest,
    pack_apv_section,
    parse_xpr,
    physics_pool_bytes,
    pose_tables,
    read_joints,
    remap_model_object,
    require_numpy,
    rgba8,
    u32,
)


def shadow_normals(mesh):
    """The 12-byte declarations have no normals or UVs. Sum face area vectors."""
    pos = mesh.vertices[:, :3].astype(float)
    normal = np.zeros_like(pos)
    for mat in mesh.materials:
        start = 0
        for stop in [*np.flatnonzero(mat.indices < 0), len(mat.indices)]:
            line = mat.indices[start:stop]
            start = stop + 1
            a, b, c = line[:-2], line[1:-1], line[2:]
            face = np.cross(pos[b] - pos[a], pos[c] - pos[a])
            face[1::2] *= -1
            for idx in (a, b, c):
                np.add.at(normal, idx, face)
    normal[~normal.any(axis=1)] = (0, 1, 0)
    return normal


def tag5_objects(cat):
    """Extract the 15-byte tag-5 shadow object table from a DOA2U 0x20 CAT, or None."""
    if len(cat) < 0x1C or u32(cat, 0) != 0x20:
        return None
    q = 0x14
    while q + 8 <= len(cat):
        val, kind = struct.unpack_from("<2I", cat, q)
        if kind == 0:
            break
        if kind == 5:
            off = 0x14 + val
            if off + 17 > len(cat) or cat[off] != 0xF0 or cat[off + 16] != 0xFE:
                raise ValueError("malformed shadow draw list (tag 5)")
            return list(cat[off + 1:off + 16])
        q += 8
    return None


def stock_shadow_prisms(template_cat, template_xpr):
    """Extract the host's 15 exact stock DOA2U tag-5 shadow prisms as (Mesh, vertices)."""
    require_numpy()
    t5 = tag5_objects(template_cat)
    if t5 is None:
        return None
    objects = parse_xpr(template_xpr)[3]
    prisms = {}
    for bone, oi in enumerate(t5):
        if oi >= len(objects):
            raise ValueError(f"tag 5 references out-of-range OBJ {oi}")
        ob = objects[oi]
        if ob.compact or not ob.mats or ob.mats[0].tex:
            raise ValueError(f"unsupported stock tag-5 OBJ {oi}")
        stride = ob.mats[0].tail[0] & 0xFFFF
        if stride != 32:
            raise ValueError(f"stock tag-5 OBJ {oi} uses stride {stride}, expected 32")
        nv, vo, ni, io = ob.slots[0]
        verts = np.frombuffer(template_xpr, "<f4", nv * 8, vo).reshape(nv, 8).copy()
        indices = np.frombuffer(template_xpr, "<u2", ni, io).astype(np.int32)
        mat = x360.Material(
            indices=indices,
            texture=None,
            colors=(1.0,) * 12 + (1.0,),
            blend=False,
            cull=False,
        )
        prisms[bone] = (x360.Mesh(vertices=verts, weights=None, palette=(), materials=[mat]), verts)
    return prisms


def load_stock_shadow_prisms(disc_dir, templates):
    """Load exact stock tag-5 shadow prisms from `<host>00.xpr` for each DOA2U host template."""
    wanted = {host: cat for host, cat in templates.items() if tag5_objects(cat) is not None}
    if not wanted:
        return {}
    hdd2 = Path(disc_dir) / "DOA2" / "datahdd2.afs"
    if not hdd2.is_file():
        raise FileNotFoundError(f"{hdd2} not found; build the DOA2U game first")
    prisms = {}
    with AfsReader.open_file(hdd2) as afs:
        for host, cat_bytes in sorted(wanted.items()):
            xpr_name = f"{host}00.xpr"
            if afs.find(xpr_name) is None:
                raise KeyError(f"{xpr_name} not found in {hdd2}")
            xpr_bytes = decrypt_doa2u(xpr_name, afs.read_named(xpr_name))
            prisms[host] = stock_shadow_prisms(cat_bytes, xpr_bytes)
    return prisms


def replace_shadow_prisms(model, shadow_prisms):
    """Replace DOA4 3D shadow-map meshes in `model.shadow` with the host's stock tag-5 prisms.

    Reuses dedicated DOA4 shadow object slots in place whenever they are not
    referenced by visible geometry, physics, or morphs; appends new prism objects
    only for bones whose shadow entry fell back to a shared high/low mesh.
    """
    require_numpy()
    used_non_shadow = (
        set(model.high.values())
        | set(model.low.values())
        | set(model.joint.values())
        | {obj for lst in model.extra.values() for _b, obj in lst}
        | {entry[2] for entry in model.entries}
    )
    for slot in range(4):
        info = mpp_info(model, slot)
        if info is not None:
            used_non_shadow.add(info[2])

    old_shadow = dict(model.shadow)
    spare_slots = [
        oi for oi in dict.fromkeys(old_shadow.values())
        if oi not in used_non_shadow
    ]
    targets = {}
    assigned = set()
    # First keep each bone's own dedicated shadow slot in place.
    for bone in range(15):
        oi = old_shadow.get(bone)
        if oi is not None and oi not in used_non_shadow and oi not in assigned:
            targets[bone] = oi
            assigned.add(oi)
    # Assign any remaining bones (shared fallbacks) to unused spare slots or append.
    for bone in range(15):
        if bone in targets:
            continue
        free = next((s for s in spare_slots if s not in assigned), None)
        if free is not None:
            targets[bone] = free
            assigned.add(free)
        else:
            targets[bone] = len(model.mesh)
            model.mesh.append(None)
            model.vertices.append(None)
            model.world.append(None)
            assigned.add(targets[bone])
    for bone in range(15):
        prism_mesh, prism_verts = shadow_prisms[bone]
        target = targets[bone]
        model.mesh[target] = prism_mesh
        model.vertices[target] = prism_verts.copy()
        model.world[target] = np.eye(4, dtype=np.float32)
        model.bone[target] = bone
        model.shadow[bone] = target


class Costume:
    def __init__(self, body, body_cat, head=None, head_cat=None, *, head_bow_override=True):
        self.name = body.name
        self.helena_bow_override = None
        if self.name.lower().startswith("hel"):
            cats = (head_cat, body_cat) if head_bow_override else (body_cat,)
            for cat in cats:
                if cat is None:
                    continue
                ov = x360.material_overrides(cat).get(HELENA_BOW_TAG & 0x00FFFFFF)
                if ov is not None:
                    self.helena_bow_override = ov
                    break
        self.sources = [body] + ([head] if head else [])
        self.mesh = [m for x in self.sources for m in x360.meshes(x)]
        self.body_cat, self.head_cat = body_cat, head_cat
        self.high, self.joint, self.low, self.shadow = x360.lists(body_cat)
        self.notes, self.extra, self.reduced = [], {1: [], 9: []}, []
        self.shortened = []
        bm = x360.world_matrices(body)
        self.base = len(bm)
        self.world = [bm[i] for i in range(self.base)]
        self.cats = [(body_cat, 0)]
        for a, k in ((4, 32), (10, 33)):
            if k in self.joint:
                self.high.setdefault(a, self.joint.pop(k))
        for a in [a for a in self.joint if a not in PARENT]:
            # DOA2U has no joint for these bones (eyes): draw them rigidly.
            self.high.setdefault(a, self.joint.pop(a))
        if head:
            self.cats.insert(0, (head_cat, self.base))
            hh, _hj, hl, hs = x360.lists(head_cat)
            for group, other in ((self.high, hh), (self.low, hl), (self.shadow, hs)):
                group.update({b: self.base + i for b, i in other.items()})
            # Separate heads can be exported in neck, chest or root space.
            hm = x360.world_matrices(head)
            neck = bm[self.joint[1]][3, :3]
            for i in range(len(hm)):
                m = hm[i].copy()
                group = hl if i in hl.values() else hs if i in hs.values() else hh
                root = hm[group[1]][3, :3]
                if np.linalg.norm(root) < 1e-5:
                    m = matmul(m, bm[self.joint[1]])
                elif np.linalg.norm(root - neck) > 1e-5:
                    m[3, :3] += neck - root
                self.world.append(m)
        if not self.low:
            self.low = {b: self.high[b] for b in range(15) if b in self.high}
        # The target draw list needs all 15 slots, even for a partial shadow list.
        fallback = self.high.get(0, 0)
        self.shadow = {b: self.shadow.get(b, self.low.get(b, fallback)) for b in range(15)}
        self.origins = {b: self.world[i][3, :3] for b, i in self.high.items()}
        self.bone = {}
        for group in (self.high, self.joint, self.low, self.shadow):
            for b, i in group.items():
                if b in self.origins:
                    self.bone.setdefault(i, b)
        self.local = set()
        self.entries = []
        for cat, base in self.cats:
            for entry in records(cat, base):
                _kind, off, obj, src, tag = entry
                if obj >= len(self.mesh):
                    raise ValueError(f"unknown physics target {obj}")
                if tag in (3, 65535):
                    b = src[off + (3 if tag == 3 else 1)]
                    self.bone.setdefault(obj, b)
                    self.local.add(obj)
                self.entries.append(entry)
            for detail, variant, op, b, obj in x360.commands(cat):
                if op == 0x90 and variant is None and obj + base not in self.bone and b in self.origins:
                    self.extra[9 if detail else 1].append((b, obj + base))
                    self.bone[obj + base] = b
        nodes = x360.hierarchy(body)
        for _, i, par, _ in nodes:
            if par >= 0 and nodes[par][1] in self.bone and i not in self.bone:
                if self.bone[nodes[par][1]] == 2:
                    self.bone[i] = 2
        for i in range(len(self.mesh)):
            if i in self.bone:
                continue
            b = min(self.origins, key=lambda b: np.linalg.norm(self.world[i][3, :3] - self.origins[b]))
            self.bone[i] = 1 if i >= self.base else b
        self.vertices = []
        self.textures = {}
        for i, m in enumerate(self.mesh):
            matrix = self.world[i]
            v = m.vertices.copy()
            origin = matrix[3, :3] if i in self.local else self.origins[self.bone[i]]
            v[:, :3] = matmul(v[:, :3], matrix[:3, :3]) + matrix[3, :3] - origin
            source = (
                shadow_normals(m)
                if i in self.shadow.values() and not v[:, 3:6].any()
                else v[:, 3:6]
            )
            # The inverse transpose, up to a scale the division below removes.
            turn = np.cross(matrix[[1, 2, 0], :3], matrix[[2, 0, 1], :3])
            normal = matmul(source, turn if (matrix[0, :3] * turn[0]).sum() > 0 else -turn)
            lengths = np.linalg.norm(normal, axis=1, keepdims=True)
            normal[lengths[:, 0] == 0] = (0, 1, 0)
            v[:, 3:6] = normal / np.where(lengths > 0, lengths, 1)
            self.vertices.append(v)
            for mat in m.materials:
                key = (int(i >= self.base), mat.texture)
                if mat.texture is not None and key not in self.textures:
                    self.textures[key] = x360.texture(self.sources[key[0]], key[1])
        if head and self.name.lower().startswith("aya") and self.high.get(1, -1) >= self.base:
            # DOA2U draws blended cards in material order with depth writes on. ayaaa,
            # unlike the other DOA4 heads, lists its fringe before the rear hair, so
            # the fringe's soft edge hid that hair and showed scalp across the crown.
            v = self.vertices[self.high[1]]
            self.mesh[self.high[1]].materials.sort(
                key=lambda mat: mat.blend and v[np.unique(mat.indices[mat.indices >= 0]), 2].mean() >= 0.04
            )


def prune_unused_objects(model):
    """Drop DOA4 meshes no draw list, joint, physics or cloth layer references."""
    if getattr(model, "obj_map", None) is not None:
        return 0
    total = len(model.mesh)
    refs = set(model.high.values()) | set(model.low.values()) | set(model.shadow.values()) | set(model.joint.values())
    for items in getattr(model, "extra", {}).values():
        refs.update(obj for _bone, obj in items)
    orig_base = getattr(model, "orig_base", model.base)
    for entry in getattr(model, "entries", ()):
        kind, off, obj, src, tag = entry
        refs.add(obj)
        if len(entry) >= 5 and tag not in (2, 3):
            anchor, = x360.u32s(src, off + 0x44, 1)
            if anchor:
                refs.add(src[off + 2] + (orig_base if obj >= orig_base else 0))
    for high, low, _ in low_maps(model):
        refs.update((high, low))
    mcl = mcl_objects(model)
    if mcl is None:
        return 0
    refs.update(mcl)
    if getattr(model, "cats", None):
        for slot in range(5):
            info = mpp_info(model, slot)
            if info:
                refs.add(info[2])
    keep = [i for i in range(total) if i in refs]
    removed = total - len(keep)
    if not removed:
        return 0
    remap = [None] * total
    for new, old in enumerate(keep):
        remap[old] = new
    model.orig_base = orig_base
    model.obj_map = remap
    model.obj_source = [
        (0, old) if old < orig_base else (1, old - orig_base)
        for old in keep
    ]
    model.base = sum(1 for old in keep if old < orig_base)
    model.mesh = [model.mesh[old] for old in keep]
    model.vertices = [model.vertices[old] for old in keep]
    model.world = [model.world[old] for old in keep]
    model.high = {b: remap[obj] for b, obj in model.high.items()}
    model.low = {b: remap[obj] for b, obj in model.low.items()}
    model.shadow = {b: remap[obj] for b, obj in model.shadow.items()}
    model.joint = {b: remap[obj] for b, obj in model.joint.items()}
    model.bone = {remap[obj]: bone for obj, bone in model.bone.items() if remap[obj] is not None}
    model.local = {remap[obj] for obj in model.local}
    model.extra = {
        key: [(bone, remap[obj]) for bone, obj in items]
        for key, items in getattr(model, "extra", {}).items()
    }
    model.entries = [
        (kind, off, remap[obj], src, tag)
        for kind, off, obj, src, tag in model.entries
    ]
    model.notes.append(f"{removed} unreferenced objects removed")
    return removed


def check_object_limit(model):
    effect_pack = getattr(model, "effect_pack", None)
    effect_count = len(effect_pack.objects) if effect_pack is not None else 0
    total = len(model.mesh) + effect_count
    if total > SLOT_OBJECTS:
        raise ValueError(
            f"costume has {total} objects ({len(model.mesh)} mesh + {effect_count} effect), "
            f"exceeding {SLOT_OBJECTS}-object fighter slot table"
        )


def sphere(points):
    center = (points.min(0) + points.max(0)) * 0.5
    radius = np.linalg.norm(points.astype(float) - center, axis=1).max()
    return struct.pack("<4f", *center, radius + 1e-6)


def stitch(vertices, indices, *, flip=False):
    """Stitch primitive-restart strips into one DOA2U strip, preserving DOA4 winding."""
    out = []
    start = 0
    for stop in [*np.flatnonzero(indices == -1), len(indices)]:
        seq = indices[start:stop].tolist()
        start = stop + 1
        if not seq:
            continue
        if len(seq) < 3:
            raise ValueError(f"degenerate strip length {len(seq)}")
        if out:
            out.extend([out[-1], seq[0]])
            if (len(out) % 2) != int(flip):
                out.append(seq[0])
        elif flip:
            out.append(seq[0])
        out.extend(seq)
    return out


HELENA_BOW_TAG = 0xFF4D001A
# DOA2U's runtime fighter material override table (0x5cfa0 -> 0x64c9c0) matches
# standard female skin on truncated specular tag 0xFF191926 (0.15, 0.10, 0.10).
_DOA2U_SKIN_SPEC_KEY = 0xFF191926
_DOA2U_SKIN_COLORS = (
    1.0, 1.0, 1.0, 1.0,
    1.0, 1.0, 1.0, 1.0,
    0.15, 0.1, 0.1, 1.0,
    0.0, 0.0, 0.0, 0.0,
    10.0,
)
_DOA2U_SKIN_HOSTS = frozenset({"aya", "hel", "kas", "kor", "lei", "tin"})


def _doa4_skin_spec(model):
    """Return raw specular RGB of bone 1's first untinted opaque skin material."""
    head_obj = getattr(model, "high", {}).get(1)
    if head_obj is None or head_obj >= len(model.mesh):
        return None
    for mat in model.mesh[head_obj].materials:
        if mat.blend or mat.texture is None or not mat.colors[12]:
            continue
        if all(abs(c - 1.0) <= 1e-4 for c in mat.colors[0:3]):
            return tuple(mat.colors[8:11])
        return None
    return None


def _trunc_rgba8(color):
    return sum(int(max(0.0, min(1.0, c)) * 255.0) << (8 * i) for i, c in enumerate(color))


def _is_back_to_back_sheets(vertices, indices):
    """True when >=90% of vertices pair at the same position with opposite normals."""
    uv = np.unique(indices)
    if len(uv) < 6:
        return False
    qpos = np.round(vertices[uv, :3] * 10000.0).astype(np.int64)
    nrm = vertices[uv, 3:6]
    groups = {}
    for local, key in enumerate(map(tuple, qpos)):
        groups.setdefault(key, []).append(local)
    paired = 0
    for group in groups.values():
        if len(group) >= 2:
            gn = nrm[group]
            paired += int((matmul(gn, gn.T) < -0.9).any(axis=1).sum())
    return paired >= 0.9 * len(uv)


# DOA2U hardware vertex-blend palette slots (0x64C8B0): child/parent leg pairs
# drawn via tag-1 op=2 (model_draw_flags, D3DFVF_XYZB1) instead of section D's
# 16-tag quadratic spline solver (0x63630).
LEG_BLEND_PALETTE = {6: 6, 12: 7, 7: 8, 13: 9}


def leg_blend_objects(model):
    """Map promoted leg bone -> OBJ index for joints eligible for XYZB1 blending."""
    joints = getattr(model, "joint", None)
    if not joints:
        return {}
    out = {}
    for bone in sorted(LEG_BLEND_PALETTE):
        obj = joints.get(bone)
        if obj is None:
            continue
        weights = getattr(model.mesh[obj], "weights", None)
        if weights is not None and weights.ndim == 2 and weights.shape[1] >= 2:
            out[bone] = obj
    return out


def leg_blend_own_weight(weights):
    """Continuous own-bone blend weight for DOA2U XYZB1 (1 - parent fraction)."""
    w = np.maximum(np.asarray(weights, dtype=np.float64), 0.0)
    total = w.sum(1)
    parent = np.divide(w[:, 1] + 0.5 * w[:, 2:].sum(1), total, out=np.zeros(len(w)), where=total > 0)
    return np.clip(1.0 - parent, 0.0, 1.0).astype(np.float32)


def object_data(model, i, at, vo, tex_ids, *, nw=0):
    v = model.vertices[i]
    flip = bool(np.linalg.det(model.world[i][:3, :3]) < 0)
    mats, indices = bytearray(), []
    for mat in model.mesh[i].materials:
        seq = stitch(v, mat.indices, flip=flip)
        tex = b""
        blend = 0
        if mat.texture is not None:
            key = (int(i >= model.base), mat.texture)
            # DOA4's eye maps both have an opaque DXT5 alpha plane.
            blend = int(mat.blend and (model.bone[i] not in (17, 21) or not getattr(model, "opaque_eyes", True)))
            tex = struct.pack("<4I", tex_ids[key], 0, blend, 0x400)
        colors = list(mat.colors[:12]) + [0.0, 0.0, 0.0, 0.0, mat.colors[12]]
        colors[3] = colors[7] = colors[11] = 1.0
        # Every stock DOA2U material has ambient 1; DOA4's 0.5 tints shaded skin blue.
        colors[4:7] = [1.0, 1.0, 1.0]
        if tex and not colors[16]:
            colors[8:11] = [0.0, 0.0, 0.0]
        # DOA2U's fighter_apply_material_overrides (0x5cfa0 -> 0x3c3208) matches
        # Jann Lee's hair on truncated specular tag 0xff00004c (int(0.3*255)=0x4c),
        # tinting his red-base hair textures to dark brown/black with neutral
        # specular. Rounded rgba8() emits 0xff00004d and misses the override;
        # DOA4 janaa's high-detail hair cards also leave cull=0 on back-to-back
        # opposite-normal sheets (unlike stock DOA2U and janaa's low-detail head)
        # and blended DOA4 materials otherwise disable specular.
        spec_key = _trunc_rgba8(colors[8:11]) | 0xFF000000
        jann_hair = bool(
            tex
            and model.name.lower().startswith("jan")
            and model.bone.get(i) == 1
            and spec_key == 0xFF00004C
        )
        rounded_tag = rgba8(colors[8:11]) | 0xFF000000
        skin_spec = getattr(model, "skin_spec", None)
        skin_match = bool(
            tex
            and not blend
            and skin_spec is not None
            and mat.colors[12]
            and all(abs(c - 1.0) <= 1e-4 for c in mat.colors[0:3])
            and tuple(mat.colors[8:11]) == skin_spec
        )
        # DOA4 stores Helena's bow color as a per-costume section-A material
        # override (tag 0x004d001a) inside helAA..helAE.cat (and hel06.cat for
        # its embedded head), keeping the shared blue bow texture unchanged.
        # Keep DOA4's authored ambient here intentionally: hel06 zeroes blue
        # ambient (0.9, 0.9, 0.0) and hel02/hel05 dim ambient (0.3) so the blue
        # bow texture does not bleed through in shadow.
        helena_bow_ov = getattr(model, "helena_bow_override", None)
        if skin_match:
            colors = list(_DOA2U_SKIN_COLORS)
        elif (
            tex
            and helena_bow_ov is not None
            and model.bone.get(i) == 1
            and rounded_tag == HELENA_BOW_TAG
        ):
            bow_power = 0.0 if helena_bow_ov[12] == 0.0 else float(helena_bow_ov[12])
            bow_spec = (helena_bow_ov[8], helena_bow_ov[9], helena_bow_ov[10]) if bow_power else (0.0, 0.0, 0.0)
            colors = [
                0.0 if c == 0.0 else float(c)
                for c in (
                    helena_bow_ov[0], helena_bow_ov[1], helena_bow_ov[2], 1.0,
                    helena_bow_ov[4], helena_bow_ov[5], helena_bow_ov[6], 1.0,
                    bow_spec[0], bow_spec[1], bow_spec[2], 1.0,
                    0.0, 0.0, 0.0, 0.0,
                    bow_power,
                )
            ]
        cull = int(mat.cull or (jann_hair and _is_back_to_back_sheets(v, seq)))
        render_flags = 3 if tex and (not blend or jann_hair) else 1
        mat_tag = _DOA2U_SKIN_SPEC_KEY if skin_match else (spec_key if jann_hair else rounded_tag)
        mats += struct.pack("<4I", 0x80000000 | blend, 0x80 + len(tex), 0, cull)
        mats += sphere(v[seq, :3])
        mats += struct.pack("<17f3I", *colors, len(tex) // 16, render_flags, mat_tag)
        mats += tex + struct.pack("<4I", 32, len(indices), len(seq) - 2, 2)
        indices.extend(seq)
    if len(v) >= 65536:
        raise ValueError(f"OBJ {i} vertex count {len(v)} exceeds 16-bit index limit")
    head = bytearray(0xA0)
    struct.pack_into("<4s3I", head, 0, b"OBJ\0", nw, 4, len(indices))
    head[16:32] = sphere(v[:, :3])
    struct.pack_into("<4I", head, 32, len(v), vo, len(indices), at + len(head) + len(mats) + 8)
    return head + mats + struct.pack("<II", 0, 0x12345678) + np.asarray(indices, "<u2").tobytes()


def make_xpr(model):
    check_object_limit(model)
    effect_pack = getattr(model, "effect_pack", None)
    effect_objects = effect_pack.objects if effect_pack is not None else ()
    effect_textures = effect_pack.textures if effect_pack is not None else ()
    leg_objs = {obj: bone for bone, obj in leg_blend_objects(model).items()}
    n = len(model.mesh) + len(effect_objects)
    tex_ids = {key: k for k, key in enumerate(model.textures)}
    total_tex = len(tex_ids) + len(effect_textures)
    blob = bytearray(0x28 + n * 4)
    struct.pack_into("<4s3I", blob, 0, b"XPR0", 0, 0, 0x80000000)
    struct.pack_into("<4s4I", blob, 20, b"MDL\0", n, total_tex, 0, n)
    directory, data = bytearray(), bytearray()
    fix = []
    for i, v in enumerate(model.vertices):
        struct.pack_into("<I", blob, 0x28 + 4 * i, len(blob))
        fix.append(len(blob) + 0x24)
        nw = 1 if i in leg_objs else 0
        blob += object_data(model, i, len(blob), len(data), tex_ids, nw=nw)
        directory += struct.pack("<3I", 0x800001, len(data), 0)
        if nw:
            # DOA2U D3DFVF_XYZB1 layout: [pos3, own_weight, norm3, uv2] (36 bytes).
            v_out = np.empty((len(v), 9), dtype="<f4")
            v_out[:, :3] = v[:, :3]
            v_out[:, 3] = leg_blend_own_weight(model.mesh[i].weights)
            v_out[:, 4:9] = v[:, 3:8]
            data += v_out.tobytes()
        else:
            data += v.astype("<f4").tobytes()
    base_tex = len(tex_ids)
    for k, eobj in enumerate(effect_objects):
        obj_at = len(blob)
        struct.pack_into("<I", blob, 0x28 + 4 * (len(model.mesh) + k), obj_at)
        raw_obj = bytearray(eobj.raw)
        for s, nv, ni, orig_io, vb_bytes in eobj.slots:
            slot_pos = 0x20 + 16 * s
            if nv > 0:
                struct.pack_into("<I", raw_obj, slot_pos + 4, len(data))
                fix.append(obj_at + slot_pos + 4)
                directory += struct.pack("<3I", 0x800001, len(data), 0)
                data += vb_bytes
            if ni > 0:
                struct.pack_into("<I", raw_obj, slot_pos + 12, obj_at + (orig_io - eobj.orig_off))
        for stage_off, local_tex in eobj.tex_patches:
            struct.pack_into("<I", raw_obj, stage_off, base_tex + local_tex)
        blob += raw_obj
    blob += bytes(-len(blob) % 4)
    struct.pack_into("<I", blob, 16, len(blob) - 20)
    for fmt, w, h, raw in model.textures.values():
        data += bytes(-len(data) % 128)
        flags = 0x10029 | fmt << 8 | (w.bit_length() - 1) << 20 | (h.bit_length() - 1) << 24
        directory += struct.pack("<5I", 0x40001, len(data), 0, flags, 0)
        data += raw
    for fmt_word, size_word, raw in effect_textures:
        data += bytes(-len(data) % 128)
        directory += struct.pack("<5I", 0x40001, len(data), 0, fmt_word, size_word)
        data += raw
    blob += directory + b"\xff" * 4
    blob += bytes(-len(blob) % 2048)
    data += bytes(-len(data) % 2048)
    for p in fix:
        struct.pack_into("<I", blob, p, u32(blob, p) + len(blob))
    struct.pack_into("<II", blob, 4, len(blob) + len(data), len(blob))
    return bytes(blob + data)


# ---- DOA4 morphs (MPV/MPP -> DOA2U APV) -------------------------------------

def mpp_info(model, slot):
    for cat, base in model.cats:
        mpv, = x360.u32s(cat, 12, 1)
        if not mpv or cat[mpv:mpv + 4] != b"MPV\0" or slot >= x360.u32s(cat, mpv + 32, 1)[0]:
            continue
        off = mpv + x360.u32s(cat, mpv + 36 + 4 * slot, 1)[0]
        if off == mpv:
            continue
        if cat[off:off + 4] != b"MPP\0":
            raise ValueError(f"expected MPP header in slot {slot}")
        obj, mode, count = x360.u32s(cat, off + 12, 3)
        first, = x360.u32s(cat, off + 24, 1)
        if x360.u32s(cat, off + first, 1)[0] == 0xFFFFFFFF:
            return None
        return cat, off, remap_model_object(model, obj + base), mode, count
    return None


def mpp(model, slot):
    cat, off, obj, mode, count = mpp_info(model, slot)
    offsets = x360.u32s(cat, off + 24, count + 1)
    raw = np.frombuffer(cat, ">u4", (offsets[1] - offsets[0]) // 4, off + offsets[0])
    raw = raw[:np.flatnonzero(raw == 0xFFFFFFFF)[0]]
    group = (raw >> 31).cumsum().astype(int)
    ids = vertex_indices(model, obj, raw & 0x7FFFFFFF)
    n, stride = group[-1] + 1, 6 if mode else 3
    poses = np.stack([np.frombuffer(cat, ">f4", n * stride, off + p).reshape(n, stride)
                      for p in offsets[1:]])
    delta = model.vertices[obj][ids, :3] - poses[0, group, :3]
    if abs(delta).max() > 2e-6:
        poses[:, group, :3] += delta
    vi, first, inverse = np.unique(ids, return_index=True, return_inverse=True)
    if not np.array_equal(group[first][inverse], group):
        raise ValueError(f"inconsistent welded vertex groups in MPP slot {slot}")
    return vi, group[first], poses


def _share_hand_sets(sets):
    """Align APV sets 0 (right) and 1 (left) so mirrored hand positions share storage."""
    if len(sets) < 2:
        return
    m0, vi0, p0 = sets[0]
    m1, vi1, p1 = sets[1]
    if (m0 & 0x80000000) != 0 or (m1 & 0x80000000) == 0:
        return
    if p0.shape[0] != p1.shape[0] or p0.shape[2] != p1.shape[2] or len(vi0) == 0 or len(vi1) == 0:
        return
    # Unwind any prior padding so repeated calls stay idempotent.
    if len(np.unique(vi0)) != len(vi0):
        vi0, first0 = np.unique(vi0, return_index=True)
        p0 = p0[:, first0]
    if len(np.unique(vi1)) != len(vi1):
        vi1, first1 = np.unique(vi1, return_index=True)
        p1 = p1[:, first1]
    scale = np.array([1.0, 1.0, 1.0, 0.01, 0.01, 0.01])[:p0.shape[2]]
    u0, i0, inv0 = np.unique(np.round(p0[0], 5), axis=0, return_index=True, return_inverse=True)
    u1, i1, inv1 = np.unique(np.round(p1[0], 5), axis=0, return_index=True, return_inverse=True)
    if len(u0) == len(u1):
        r_feat, l_feat = p0[0, i0] * scale, p1[0, i1] * scale
    else:
        u0, i0, inv0 = np.unique(np.round(p0[0, :, :3], 5), axis=0, return_index=True, return_inverse=True)
        u1, i1, inv1 = np.unique(np.round(p1[0, :, :3], 5), axis=0, return_index=True, return_inverse=True)
        if len(u0) != len(u1):
            return
        r_feat, l_feat = p0[0, i0, :3], p1[0, i1, :3]
    dist, match = map(np.concatenate, zip(*(nearest(r_feat, l_feat[j:j + 128])
                                            for j in range(0, len(l_feat), 128))))
    if dist.max() >= 1e-4 or len(np.unique(match)) != len(u0):
        return
    inv1_m = match[inv1]
    sizes = np.maximum(np.bincount(inv0, minlength=len(u0)),
                       np.bincount(inv1_m, minlength=len(u0)))
    g0 = np.concatenate([np.resize(np.flatnonzero(inv0 == i), sz) for i, sz in enumerate(sizes)])
    g1 = np.concatenate([np.resize(np.flatnonzero(inv1_m == i), sz) for i, sz in enumerate(sizes)])
    if not np.allclose(p0[:, g0, :3], p1[:, g1, :3], atol=2e-6):
        return
    p0_aligned = p0[:, g0]
    p1_aligned = p1[:, g1].copy()
    p1_aligned[:, :, :3] = p0_aligned[:, :, :3]
    if p0.shape[2] == 6 and np.allclose(p0_aligned[:, :, 3:], p1_aligned[:, :, 3:], atol=2e-6):
        p1_aligned[:, :, 3:] = p0_aligned[:, :, 3:]
    sets[0] = (m0, vi0[g0], p0_aligned)
    sets[1] = (m1, vi1[g1], p1_aligned)


def hand_sets(model, keys):
    right, rg, rposes = mpp(model, 0)
    left, lg, lposes = mpp(model, 1)
    sign = (-1, 1, 1, -1, 1, 1)[:lposes.shape[-1]]
    out = [
        (model.high[11], right, rposes[keys][:, rg]),
        # DOA2U unconditionally X-mirrors APV set 1 (left hand).
        (model.high[5] | 0x80000000, left, lposes[keys][:, lg] * sign + 0.0),
    ]
    _share_hand_sets(out)
    yield from out


def hand_motion(rows, rest, ref=None):
    """Finger-tip and thumb motion from ref (default rest) in five bands across the hand."""
    rest = np.asarray(rest, dtype=np.float64)[:, :3]
    if len(rest) == 0:
        return np.zeros(15, dtype=np.float64)
    base = rest if ref is None else np.asarray(ref, dtype=np.float64)[:, :3]
    x_abs = np.abs(rest[:, 0])
    span = float(x_abs.max() - x_abs.min())
    scale = span if span > 1e-6 else 1.0
    move = (np.asarray(rows, dtype=np.float64)[:, :3] - base) / scale
    tip = x_abs >= np.quantile(x_abs, 0.85)
    z = rest[:, 2]
    order = np.argsort(z[tip])
    if len(order) < 4:
        order = order[np.linspace(0, len(order) - 1, 4).round().astype(int)]
    bands = [move[tip][b].mean(0) for b in np.array_split(order, 4)]
    if span > 1e-6:
        fx = (x_abs - x_abs.min()) / span
        mid = (fx >= 0.30) & (fx <= 0.78)
        thumb = mid & (z >= np.quantile(z[mid], 0.80)) if mid.any() else np.zeros(len(rest), bool)
        bands.append(move[thumb].mean(0) if thumb.any() else np.zeros(3, dtype=np.float64))
    else:
        bands.append(np.zeros(3, dtype=np.float64))
    return np.concatenate(bands)


def _doa4_apa_table(cat, k):
    """Parse DOA4 big-endian 'apa' table `k` -> ([(code, shape)], {dst: [in-betweens]})."""
    at = cat.find(b"\x00apa") + 4
    if at < 4 or at + 4 > len(cat):
        return [], {}
    ntab, = x360.u32s(cat, at, 1)
    if k >= ntab or at + 4 + 4 * (k + 1) > len(cat):
        return [], {}
    ptr, = x360.u32s(cat, at + 4 + 4 * k, 1)
    if ptr + 16 > len(cat):
        return [], {}
    n, start, n2, ptr2 = x360.u32s(cat, ptr, 4)
    if start + n * 2 > len(cat):
        return [], {}
    pairs = list(struct.iter_unpack("BB", cat[start:start + n * 2]))
    chains = {}
    if n2 and ptr2 + 8 * n2 <= len(cat):
        entries = [x360.u32s(cat, ptr2 + 8 * j, 2) for j in range(n2)]
        entries.sort(key=lambda e: e[0] != 0)
        for _src, r in entries:
            while r + 4 <= len(cat) and cat[r] != 0xFF:
                dst, cnt = cat[r], cat[r + 1]
                chains.setdefault(dst, list(cat[r + 2:r + 2 + min(cnt, 2)]))
                r += 4
    return pairs, chains


def nearest_hand_keys(model, template):
    """Match each stock DOA2U hand shape to the closest DOA4 hand pose by fingertip and thumb motion."""
    stock = apv_sets(template)[0][3]
    poses = mpp(model, 0)[2]
    have = [hand_motion(p, poses[0]) for p in poses]
    return [0] + [int(np.argmin([np.linalg.norm(hand_motion(s, stock[0]) - h) for h in have]))
                  for s in stock[1:]]


def _hand_pose_keys(model, template, size, count):
    """Map DOA2U template hand shapes from DOA4's APA[0] pose codes, falling back geometrically."""
    table, chains = pose_tables(template)[0]
    doa4_pairs, doa4_chains = _doa4_apa_table(model.body_cat, 0)
    m2 = {}
    for code, dst in table:
        if dst < size:
            m2.setdefault(code, dst)
    m4 = {}
    for code, src in doa4_pairs:
        if src < count:
            m4.setdefault(code, src)
    keys = [None] * size
    keys[0] = 0

    def assign_chain(dst, src):
        ch2 = chains.get(dst, [])
        ch4 = [s for s in doa4_chains.get(src, []) if s < count]
        for idx, sub in enumerate(ch2):
            if sub < size and keys[sub] is None:
                keys[sub] = ch4[min(idx, len(ch4) - 1)] if ch4 else src

    stock = apv_sets(template)[0][3]
    poses = mpp(model, 0)[2][:count]
    if not len(poses):
        return [0] * size
    count = len(poses)
    ref_code = 6 if (6 in m2 and 6 in m4) else (1 if (1 in m2 and 1 in m4) else 0)
    sref = stock[m2[ref_code]] if ref_code in m2 else stock[0]
    dref = poses[m4[ref_code]] if ref_code in m4 else poses[0]
    have = [hand_motion(p, poses[0], dref) for p in poses]

    for code, dst in table:
        if dst < size and code in m4 and keys[dst] is None:
            src = m4[code]
            hs = hand_motion(stock[dst], stock[0], sref)
            dists = [float(np.linalg.norm(hs - h)) for h in have]
            best = int(np.argmin(dists))
            # Reject an authored APA code when DOA4 repurposed it to a far different pose
            # (e.g. code 10 is flat/splayed in DOA4 vs relaxed/curled in DOA2U).
            if dists[src] - dists[best] > 0.15 and dists[src] > 1.5 * dists[best]:
                src = best
            keys[dst] = src
            assign_chain(dst, src)

    if any(k is None for k in keys):
        endpoints = sorted({s for _, s in doa4_pairs if s < count}) or list(range(count))
        for _code, dst in table:
            if dst < size and keys[dst] is None:
                hs = hand_motion(stock[dst], stock[0], sref)
                best = min(endpoints, key=lambda i: np.linalg.norm(hs - have[i]))
                keys[dst] = best
                assign_chain(dst, best)
        for dst in range(size):
            if keys[dst] is None:
                hs = hand_motion(stock[dst], stock[0], sref)
                keys[dst] = int(np.argmin([np.linalg.norm(hs - h) for h in have]))
    keys[0] = 0
    return keys


def drop_hand_pose(sets, *, refs=None):
    """Merge the two most alike hand poses on both hands to fit CAT size budget."""
    right, left = sets[0][2], sets[1][2]
    ref_r, ref_l = (right, left) if refs is None else refs
    groups = {}
    for s in range(len(right)):
        groups.setdefault((right[s].tobytes(), left[s].tobytes()), []).append(s)
    groups = sorted(groups.values(), key=lambda g: (0 not in g, -len(g)))
    if len(groups) < 3:
        return False
    motion = [
        np.concatenate([hand_motion(ref_r[g[0]], ref_r[0]), hand_motion(ref_l[g[0]], ref_l[0])])
        for g in groups
    ]
    gone, to = min(((j, i) for j in range(1, len(groups)) for i in range(j)),
                   key=lambda p: np.linalg.norm(motion[p[0]] - motion[p[1]]))
    gone, to = groups[gone], groups[to][0]
    for k in (0, 1):
        v = sets[k][2].copy()
        v[gone] = v[to]
        sets[k] = (*sets[k][:2], v)
        if refs is not None:
            refs[k][gone] = refs[k][to]
    return True


def pose_keys(model, template, slot, size):
    count = mpp_info(model, slot)[4]
    if slot == 4:
        return [0, 2, 1]
    if model.name.startswith("kas") and slot in (2, 3):
        return {2: [0, 1, 1, 1, 3, 2, 1], 3: [0, 1, 4, 6, 2, 6, 7, 5, 3, 1]}[slot]
    if slot == 0:
        left_info = mpp_info(model, 1)
        if left_info:
            count = min(count, left_info[4])
        return _hand_pose_keys(model, template, size, count)
    k = slot - 1
    doa4_pairs, _ = _doa4_apa_table(model.body_cat, k)
    mapping = {}
    for code, src in doa4_pairs:
        mapping.setdefault(code, src)
    keys = [0] * size
    table, chains = pose_tables(template)[k]
    for key, dst in table:
        if dst >= size:
            continue
        src = mapping.get(key, min(dst, count - 1))
        keys[dst] = min(src, count - 1)
        for j, sub in enumerate(chains.get(dst, []), 1):
            if sub < size:
                keys[sub] = min(src + j, count - 1)
    keys[0] = 0
    return keys


def morph_sets(model, template):
    if getattr(model, "morphs", None) is not None:
        return list(model.morphs)
    sizes = [len(s[3]) for s in apv_sets(template)]
    sets = []
    if mpp_info(model, 0) and mpp_info(model, 1):
        sets.extend(hand_sets(model, pose_keys(model, template, 0, sizes[0])))
    for slot in range(len(sets), len(sizes)):
        info = mpp_info(model, slot)
        if not info:
            mesh = model.high[[11, 5, 1, 1, 0][slot]]
            sign = (-1, 1, 1) if slot == 1 else (1, 1, 1)
            sets.append((mesh | (0x80000000 if slot == 1 else 0), np.array([0]),
                         np.repeat(model.vertices[mesh][None, :1, :3] * sign + 0.0, sizes[slot], 0)))
            model.notes.append("static set " + str(slot))
            continue
        mesh = info[2]
        keys = pose_keys(model, template, slot, sizes[slot])
        vi, group, src = mpp(model, slot)
        poses = src[keys][:, group]
        if slot == 1:
            mesh |= 0x80000000
            poses = poses.copy()
            poses[:, :, 0] = -poses[:, :, 0] + 0.0
            if poses.shape[2] == 6:
                poses[:, :, 3] = -poses[:, :, 3] + 0.0
        elif slot == 2 and model.name.startswith("kas"):
            poses[3] += poses[4] - poses[0]
            right = poses[0, :, 0] < 0
            poses[6, right] = poses[0, right]
        sets.append((mesh, vi, poses))
    return sets


def _pack_doa4_apv(sets):
    empty = np.zeros(0, int)
    packed = []
    for mesh, vi, poses in sets:
        if poses.shape[2] == 6:
            packed.append((mesh, vi, poses[:, :, :3], vi, poses[:, :, 3:]))
        else:
            packed.append((mesh, vi, poses, empty, ()))
    return pack_apv_section(packed)


def _prune_morphs(sets, indices, thresholds, room, label, notes):
    poses = _pack_doa4_apv(sets)
    for threshold in thresholds:
        if len(poses) <= room:
            break
        for k in indices:
            mesh, vi, values = sets[k]
            moving = np.linalg.norm(values[:, :, :3] - values[0, :, :3], axis=2).max(0) >= threshold
            if moving.any():
                sets[k] = (mesh, vi[moving], values[:, moving])
        poses = _pack_doa4_apv(sets)
        if len(poses) <= room:
            notes.append(f"{label} >= {threshold * 1000:g} mm")
    return poses


def _protected_morph_objects(model):
    """Objects whose vertex indices are referenced outside a single APV set."""
    mcl_objs = mcl_objects(model)
    if mcl_objs is None:
        return None
    protected = set(model.joint.values()) | mcl_objs
    for entry in model.entries:
        obj = entry[2]
        protected.add(obj)
        if len(entry) >= 5 and entry[4] not in (2, 3):
            anchor, = x360.u32s(entry[3], entry[1] + 0x44, 1)
            if anchor:
                anchor_obj = entry[3][entry[1] + 2]
                if obj >= model.base:
                    anchor_obj += getattr(model, "orig_base", model.base)
                protected.add(remap_model_object(model, anchor_obj))
    for hi, lo, _ in low_maps(model):
        protected.add(hi)
        protected.add(lo)
    return protected


def _weld_morph_vertices(model, sets):
    """Share identical animated vertices only where draw indices and one APV own them."""
    protected = _protected_morph_objects(model)
    if protected is None:
        return 0
    objects = [mesh & 0x7FFFFFFF for mesh, _, _ in sets]
    removed = 0
    for k, (mesh, vi, poses) in enumerate(sets):
        obj = objects[k]
        if obj in protected or objects.count(obj) != 1 or len(vi) < 2 or obj >= len(model.mesh):
            continue
        # Unwind any duplicate indices added by hand-set padding before welding.
        u_vi, u_first = np.unique(vi, return_index=True)
        if len(u_vi) < 2:
            continue
        # Include normals, UVs and every pose so seams and moving parts stay distinct.
        vertices = model.vertices[obj]
        u_poses = poses[:, u_first]
        keys = np.column_stack((vertices[u_vi], u_poses.transpose(1, 0, 2).reshape(len(u_vi), -1)))
        _, first, inverse = np.unique(keys, axis=0, return_index=True, return_inverse=True)
        if len(first) == len(u_vi):
            continue
        keep = np.ones(len(vertices), dtype=bool)
        keep[u_vi] = False
        keep[u_vi[first]] = True
        remap = keep.cumsum() - 1
        remap[u_vi] = remap[u_vi[first]][inverse.reshape(-1)]
        for mat in model.mesh[obj].materials:
            drawn = mat.indices >= 0  # Preserve primitive restarts.
            mat.indices[drawn] = remap[mat.indices[drawn]]
        model.vertices[obj] = vertices[keep]
        sets[k] = (mesh, remap[u_vi[first]], u_poses[:, first])
        removed += len(u_vi) - len(first)
    if removed:
        _share_hand_sets(sets)
    return removed


# ---- DOA4 joints & CAT assembly ---------------------------------------------

SHOULDER_JOINTS = (8, 14)
# DOA2U section-D rows 8/9 are the 1/5 and 4/5 points between the two
# boundary-centroid pivots (rows 6 and 7) in the opposite bone frames.
SHOULDER_SPAN = 0.2


def _mesh_boundary(vertices, mesh):
    """Mask of open-boundary vertices, welding duplicate triangle corners by rest position."""
    if mesh is None or not getattr(mesh, "materials", None):
        return None
    tris = [
        tri for mat in mesh.materials
        for tri in triangles(np.asarray(mat.indices).tolist())
    ]
    if not tris:
        return None
    tri_idx = np.asarray(tris, dtype=np.int64)
    _, weld = np.unique(np.round(vertices[:, :3], 6), axis=0, return_inverse=True)
    weld = weld.reshape(-1)
    t = weld[tri_idx]
    t = t[(t[:, 0] != t[:, 1]) & (t[:, 1] != t[:, 2]) & (t[:, 0] != t[:, 2])]
    if not len(t):
        return None
    edges = np.concatenate((t[:, [0, 1]], t[:, [1, 2]], t[:, [2, 0]]))
    edges.sort(axis=1)
    unique, counts = np.unique(edges, axis=0, return_counts=True)
    used = np.zeros(len(vertices), dtype=bool)
    used[tri_idx.reshape(-1)] = True
    return used & np.isin(weld, np.unique(unique[counts == 1]))


def _boundary_centroid(vertices, mask):
    points = vertices[mask, :3]
    if not len(points):
        return None
    _, first = np.unique(np.round(points, 6), axis=0, return_index=True)
    return points[first].astype(np.float64).mean(axis=0)


def _shoulder_pivot(vertices, weights, mesh, delta):
    """Stock DOA2U shoulder pivot from the joint mesh's weight-0/16 boundary rings."""
    boundary = _mesh_boundary(vertices, mesh)
    if boundary is None:
        return None
    p0 = _boundary_centroid(vertices, boundary & (weights == 0))
    p1 = _boundary_centroid(vertices, boundary & (weights == 16))
    if p0 is None or p1 is None:
        return None
    span = SHOULDER_SPAN * (p0 - p1)
    r6, r7 = p0, p1 - delta
    return struct.pack("<16f", *r6, 1.0, *r7, 1.0, *(r7 + span), 1.0, *(r6 - span), 1.0)


# Forearm -> its bone at the wrist end, which turns with the hand but has its origin at the hand, and that hand.
# Leon's and Kasumi's stock forearms bend from one to the other.
TWIST = {4: (28, 5), 10: (29, 11)}


def joint_objects(model):
    """(bone, the bone its joint blends toward, object, that bone's origin from the first's)."""
    at = model.origins
    out = [(a, WRIST.get(a, b), model.joint[a], at[b] - at[a]) for a, b in PARENT.items() if a in model.joint]
    twist = getattr(model, "twist", {})
    return out + [(a, b, twist[a], at[hand] - at[a]) for a, (b, hand) in TWIST.items() if a in twist]


def joint_section(model, template):
    anchors = {(a, b): template[f + 96:f + 160]
               for r, f, _, _, a, b in read_joints(template) if r != u32(template, 16) + 1}
    leg_bones = leg_blend_objects(model)
    pairs = [pair for pair in joint_objects(model) if pair[0] not in leg_bones]
    stock = getattr(model, "stock_joints", ())
    out = bytearray(4 * (len(pairs) + len(stock) + 1))
    for j, (a, b, i, delta) in enumerate(pairs):
        v, weights = model.vertices[i], quantize(model.mesh[i].weights)
        # DOA2.xbe's joint solver (0x63940/0x63510/0x63630/0x63780) blends
        # the four frame rows 6..9; stock data sets r6 to the unique centroid of
        # weight-0 boundary vertices and r7 to the weight-16 centroid in parent
        # space, with r8/r9 splitting that span at 1/5 in opposite frames.
        origin_pivot = struct.pack("<16f", 0, 0, 0, 1, *-delta, 1, *-delta, 1, 0, 0, 0, 1)
        if a in SHOULDER_JOINTS:
            pivot = _shoulder_pivot(v, weights, model.mesh[i], delta) or origin_pivot
        else:
            pivot = anchors.get((a, b), origin_pivot)
        r0, r1 = np.frombuffer(pivot, "<f4").reshape(4, 4)[:2, :3]
        r = len(out)
        struct.pack_into("<I", out, 4 * j, r)
        out += bytes(12)
        out += bytes(-len(out) % 16)
        fb = len(out)
        out += np.eye(3, 4, dtype="<f4").repeat(2, axis=0).tobytes() + pivot
        indices = bytearray()
        for w in (16, *range(1, 16)):
            members = np.flatnonzero(weights == w)
            if not len(members):
                continue
            indices += struct.pack("<I", w)
            t = w / 16
            offset = delta if w == 16 else (1 - t) * r0 + t * (r1 + delta)
            groups = {}
            for idx in members:
                row = struct.pack("<8f", *(v[idx, :3] - offset), 1, *v[idx, 3:6], 0)
                groups.setdefault(row, []).append(32 * idx)
            for row, offsets in groups.items():
                out += row
                indices += struct.pack(f"<{len(offsets)}I", *offsets) + b"\xff" * 4
            indices += b"\xff" * 4
        struct.pack_into("<2I4B", out, r, len(out), fb, i, a, b, 1)
        out += indices + bytes(4)
    for j, (i, floats, indices) in enumerate(stock, len(pairs)):  # a stock head's neck
        r = len(out)
        struct.pack_into("<I", out, 4 * j, r)
        out += bytes(12)
        out += bytes(-len(out) % 16)
        struct.pack_into("<2I4B", out, r, len(out) + len(floats), len(out), i, 1, 0, 1)
        out += floats + indices
    return out


def make_cat(model, template, *, joint_template=None):
    if u32(template, 0) != 0x20:
        raise ValueError("template is not a plain DOA2U 0x20 CAT")
    check_object_limit(model)
    effect_pack = getattr(model, "effect_pack", None)
    has_skeleton = bool(getattr(model, "skeleton", None))
    has_effects = effect_pack is not None and bool(effect_pack.tag10_local)
    pair_slots = 6 + int(has_skeleton) + int(has_effects)
    section = bytearray(max(0x40, 8 * (pair_slots + 1)))
    pairs = [(2, 0xFFFFFFFF)]

    def add(kind, data):
        pairs.append((len(section), kind))
        section.extend(data)

    leg_bones = leg_blend_objects(model)

    def draws_bytes(objects, key):
        out = b"".join(bytes((1, b, i)) for b, i in sorted(objects.items()) + model.extra[key])
        if key == 1 or getattr(model, "one_detail", False):
            out += b"".join(bytes((2, LEG_BLEND_PALETTE[b], obj)) for b, obj in sorted(leg_bones.items()))
        return out + b"\0"

    add(3, b"\xff" + bytes(79))
    add(6, apa_block(template, len(section)))
    add(5, b"\xf0" + bytes(model.shadow[b] for b in range(15)) + b"\xfe")
    add(1, draws_bytes(model.high, 1))
    add(9, draws_bytes(model.low, 9))
    if has_skeleton:
        add(8, model.skeleton)
    if effect_pack is not None:
        base_obj = len(model.mesh)
    if has_effects:
        add(0x10, bytes(base_obj + i for i in effect_pack.tag10_local))
    for j, pair in enumerate(pairs):
        struct.pack_into("<2I", section, 8 * j, *pair)
    section += bytes(-len(section) % 4)
    phy = 20 + len(section)
    base_notes = list(model.notes)
    limit = getattr(model, "max_links", MAX_CHAIN_LINKS)
    while True:
        model.notes, model.shortened = list(base_notes), []
        model.max_links = limit
        phy_bytes = getattr(model, "stock_physics", None) or physics_section(model)
        used = physics_pool_bytes(
            struct.pack("<5I", 0x20, 20, 20, 20 + len(phy_bytes), 20 + len(phy_bytes)) + phy_bytes
        )
        if used <= PHYSICS_POOL_LIMIT:
            break
        if limit <= 2:
            raise ValueError(f"physics pool {used} still exceeds {PHYSICS_POOL_LIMIT}")
        limit -= 1
    if model.shortened:
        model.notes.append("chains " + " ".join(sorted(set(model.shortened))))
    section += phy_bytes
    morph = 20 + len(section)
    rings = joint_section(model, joint_template or template)
    sets = morph_sets(model, template)
    room = CAT_LIMIT - morph - len(rings)
    notes = []
    poses = _fit_morphs(sets, template, room, notes, model=model)
    if len(poses) > room:
        raise ValueError(f"APV morph section {len(poses)} exceeds room {room}")
    model.notes.extend(notes)
    section += poses
    joints = 20 + len(section)
    return struct.pack("<5I", 0x20, 20, phy, morph, joints) + section + rings


def _fit_morphs(sets, template, room, notes, *, model=None):
    poses = _pack_doa4_apv(sets)
    hand_refs = None
    if len(poses) > room:
        # Preserve unpruned hand vertices so drop_hand_pose keeps wrist span and thumb band.
        if len(sets) >= 2:
            hand_refs = (sets[0][2].copy(), sets[1][2].copy())
        for k, (mesh, vi, values) in enumerate(sets):
            use = np.any(abs(values[:, :, :3] - values[0, :, :3]) > 1e-7, axis=(0, 2))
            if use.any():
                sets[k] = (mesh, vi[use], values[:, use])
        poses = _pack_doa4_apv(sets)
    if len(poses) > room and model is not None:
        # Weld identical morph vertices losslessly before dropping normals or poses.
        removed = _weld_morph_vertices(model, sets)
        if removed:
            notes.append(f"{removed} duplicate morph vertices welded")
            poses = _pack_doa4_apv(sets)
    if len(poses) > room:
        notes.append("static hand normals")
        sets = [(mesh, vi, values[:, :, :3]) for mesh, vi, values in sets]
        poses = _pack_doa4_apv(sets)
    if len(poses) > room:
        notes.append("shared hand in-betweens")
        chains = pose_tables(template)[0][1]
        for k in (0, 1):
            values = sets[k][2].copy()
            for dst, chain in chains.items():
                values[chain] = values[dst]
                if hand_refs is not None:
                    hand_refs[k][chain] = hand_refs[k][dst]
            sets[k] = (*sets[k][:2], values)
        poses = _pack_doa4_apv(sets)
    poses = _prune_morphs(sets, (0, 1, 2, 3), (0.0001, 0.0005, 0.001, 0.002), room, "hand and face motion", notes)
    dropped = 0
    while len(poses) > room and drop_hand_pose(sets, refs=hand_refs):
        dropped += 1
        poses = _pack_doa4_apv(sets)
    if dropped:
        notes.append(f"{dropped} hand poses merged")
    return _prune_morphs(
        sets, (2, 3), (0.0001, 0.0005, 0.001, 0.002, 0.003, 0.005, 0.008, 0.012),
        room, "face motion", notes,
    )


# ---- Texture budget & structural verification -------------------------------

def texture_bytes(fmt_id, w, h):
    return {6: 4 * w * h, 12: w * h // 2, 15: w * h}[fmt_id]


def triangles(line):
    """Ordered triangle triples from a strip list (-1 restarts parity)."""
    out = []
    start = 0
    for j, i in enumerate(line):
        if i == -1:
            start = j + 1
        elif j >= start + 2:
            a, b = line[j - 2:j]
            if a != b and b != i and i != a:
                out.append((b, a, i) if (j - start) % 2 else (a, b, i))
    return out


def draws(cat):
    """Read draw lists (tags 1, 9, 5) from a DOA2U 0x20 CAT."""
    sections = {}
    p = 20
    while u32(cat, p):
        sections[u32(cat, p + 4)] = 20 + u32(cat, p)
        p += 8
    out = {}
    for k in (1, 9):
        p = sections[k]
        out[k] = []
        while cat[p]:
            if cat[p] not in (1, 2):
                raise ValueError(f"unexpected draw command {cat[p]} in tag {k}")
            out[k].append(tuple(cat[p:p + 3]))
            p += 3
    p = sections[5]
    if cat[p] != 0xF0 or cat[p + 16] != 0xFE:
        raise ValueError("malformed shadow draw list (tag 5)")
    out[5] = list(cat[p + 1:p + 16])
    return out


def _halve_texture(tex):
    fmt, w, h, raw = tex
    if fmt == 6:
        pixels = np.frombuffer(raw, "u1").reshape(h, w, 4)
        raw = np.rint(pixels.reshape(h // 2, 2, w // 2, 2, 4).mean(axis=(1, 3))).astype("u1").tobytes()
    else:
        try:
            from PIL import Image
        except ImportError:
            raise ImportError(
                "Pillow>=11.2.1 is required to downscale >8 MiB textures; "
                "install it with: pip install 'Pillow>=11.2.1'"
            ) from None

        img = Image.frombytes("RGBA", (w, h), raw, "bcn", (1 if fmt == 12 else 3,))
        buf = io.BytesIO()
        img.resize((w // 2, h // 2), Image.Resampling.LANCZOS).save(
            buf, "DDS", pixel_format="DXT1" if fmt == 12 else "DXT5"
        )
        raw = buf.getvalue()[128:]
    expected = texture_bytes(fmt, w // 2, h // 2)
    if len(raw) != expected:
        hint = " (requires Pillow>=11.2.1 for DXT1/DXT5 DDS output)" if fmt != 6 else ""
        raise ValueError(f"halved texture byte size mismatch: got {len(raw)}, expected {expected}{hint}")
    return fmt, w // 2, h // 2, raw


def fit_textures(model):
    """Downscale the largest textures only when a costume exceeds the 8 MiB data block."""
    effect_pack = getattr(model, "effect_pack", None)

    def total_data():
        leg_objs = set(leg_blend_objects(model).values())
        total = sum(v.nbytes + (4 * len(v) if i in leg_objs else 0) for i, v in enumerate(model.vertices))
        if effect_pack is not None:
            for eobj in effect_pack.objects:
                for _s, nv, _ni, _io, vb_bytes in eobj.slots:
                    if nv > 0:
                        total += len(vb_bytes)
        for t in model.textures.values():
            total += (-total % 128) + len(t[3])
        if effect_pack is not None:
            for _fmt_word, _size_word, raw in effect_pack.textures:
                total += (-total % 128) + len(raw)
        return total

    while (used := total_data()) > XPR_DATA_LIMIT:
        shrinkable = [
            key for key, (fmt, w, h, _raw) in model.textures.items()
            if w >= (2 if fmt == 6 else 8) and h >= (2 if fmt == 6 else 8)
        ]
        if not shrinkable:
            raise ValueError(f"costume data ({used} bytes) exceeds {XPR_DATA_LIMIT} even at minimum texture sizes")
        k = max(shrinkable, key=lambda key: len(model.textures[key][3]))
        fmt, w, h, raw = model.textures[k]
        model.reduced.append(f"{'BH'[k[0]]}{k[1]} {w}x{h} to {w // 2}x{h // 2}")
        model.textures[k] = _halve_texture((fmt, w, h, raw))


def verify_converted(model, template, xpr, cat):
    """Run full container, vertex, texture, triangle, APV, joint, and physics checks."""
    require_numpy()
    effect_pack = getattr(model, "effect_pack", None)
    effect_objects = effect_pack.objects if effect_pack is not None else ()
    effect_textures = effect_pack.textures if effect_pack is not None else ()
    header = u32(xpr, 8)
    if header > XPR_SLOT_LIMIT or len(xpr) - header > XPR_DATA_LIMIT or len(cat) > CAT_LIMIT:
        raise ValueError(f"size out of limits (header={header}, data={len(xpr) - header}, cat={len(cat)})")
    if u32(xpr, 4) != len(xpr):
        raise ValueError("XPR total size header mismatch")
    res, _mdl, _mdlsize, objects = parse_xpr(xpr)
    if len(objects) != len(model.mesh) + len(effect_objects):
        raise ValueError("object count mismatch")
    if len(objects) > SLOT_OBJECTS:
        raise ValueError(f"XPR has {len(objects)} objects, exceeding {SLOT_OBJECTS}-object fighter slot table")
    tex = [p for k, p, _ in res if k == 4]
    if len(tex) != len(model.textures) + len(effect_textures):
        raise ValueError("texture count mismatch")
    for p, (fmt, w, h, raw) in zip(tex[:len(model.textures)], model.textures.values()):
        start = header + u32(xpr, p + 4)
        if start % 128 != 0 or xpr[start:start + len(raw)] != raw or len(raw) != texture_bytes(fmt, w, h):
            raise ValueError("texture payload alignment or readback mismatch")
    for p, (fmt_word, size_word, raw) in zip(tex[len(model.textures):], effect_textures):
        start = header + u32(xpr, p + 4)
        if (start % 128 != 0 or u32(xpr, p + 12) != fmt_word or u32(xpr, p + 16) != size_word
                or xpr[start:start + len(raw)] != raw):
            raise ValueError("effect texture payload alignment or readback mismatch")
    leg_bones = leg_blend_objects(model)
    leg_objs = {obj: bone for bone, obj in leg_bones.items()}
    for i in range(len(model.mesh)):
        obj = objects[i]
        n, at, count, p = obj.slots[0]
        nw = 1 if i in leg_objs else 0
        if obj.nw != nw:
            raise ValueError(f"OBJ {i} blend weight count {obj.nw} != {nw}")
        if n != len(model.vertices[i]) or at < header or p + count * 2 > header:
            raise ValueError(f"invalid slot bounds on OBJ {i}")
        if nw:
            v9 = np.frombuffer(xpr, "<f4", n * 9, at).reshape(n, 9)
            expected_w = leg_blend_own_weight(model.mesh[i].weights)
            if (not np.isfinite(v9).all()
                    or not np.array_equal(v9[:, 3], expected_w)
                    or not np.array_equal(v9[:, :3], model.vertices[i][:, :3])
                    or not np.array_equal(v9[:, 4:9], model.vertices[i][:, 3:8])):
                raise ValueError(f"vertex readback mismatch on OBJ {i}")
        else:
            v = np.frombuffer(xpr, "<f4", n * 8, at).reshape(n, 8)
            if not np.isfinite(v).all() or not np.array_equal(v, model.vertices[i]):
                raise ValueError(f"vertex readback mismatch on OBJ {i}")
        ix = np.frombuffer(xpr, "<u2", count, p)
        if ix.size and ix.max() >= n:
            raise ValueError(f"index out of range on OBJ {i}")
        for m, src in zip(obj.mats, model.mesh[i].materials, strict=True):
            step, start, total, kind = m.tail
            if step != 32 or kind != 2 or not np.isfinite(m.colors).all():
                raise ValueError(f"invalid material on OBJ {i}")
            if not all(t[0] < len(tex) for t in m.tex):
                raise ValueError(f"texture index out of range on OBJ {i}")
            got = triangles(ix[start:start + total + 2].tolist())
            expected = triangles(src.indices.tolist())
            if len(got) != len(expected) or not all(u == v or u == (v[1], v[0], v[2]) for u, v in zip(got, expected)):
                raise ValueError(f"triangle mismatch on OBJ {i}")
    for k, eobj in enumerate(effect_objects):
        obj_idx = len(model.mesh) + k
        obj = objects[obj_idx]
        for s, nv, ni, _orig_io, vb_bytes in eobj.slots:
            n, at, count, p = obj.slots[s]
            if n != nv or count != ni or at < header or p + count * 2 > header:
                raise ValueError(f"invalid effect slot bounds on OBJ {obj_idx}")
            if xpr[at:at + len(vb_bytes)] != vb_bytes:
                raise ValueError(f"effect vertex readback mismatch on OBJ {obj_idx}")
            ix = np.frombuffer(xpr, "<u2", count, p)
            if ix.size and ix.max() >= n:
                raise ValueError(f"effect index out of range on OBJ {obj_idx}")
        for m in obj.mats:
            for t in m.tex:
                if t[0] != 0x888 and t[0] >= len(tex):
                    raise ValueError(f"effect texture index out of range on OBJ {obj_idx}")
    check_physics_limits(cat)
    dlists = draws(cat)
    if max(dlists[5]) >= len(objects) or not all(i < len(objects) for k in (1, 9) for _, _b, i in dlists[k]):
        raise ValueError("draw list references invalid OBJ index")
    expected_op2 = [(2, LEG_BLEND_PALETTE[b], obj) for b, obj in sorted(leg_bones.items())]
    got_op2 = [entry for entry in dlists[1] if entry[0] == 2]
    far_op2 = [entry for entry in dlists[9] if entry[0] == 2]
    if got_op2 != expected_op2 or far_op2 != (expected_op2 if getattr(model, "one_detail", False) else []):
        raise ValueError(f"tag 1 op=2 leg blend mismatch: {got_op2} != {expected_op2}")
    got_tag10 = tag10_objects(cat)
    if effect_pack is None or not effect_pack.tag10_local:
        if got_tag10 is not None:
            raise ValueError("unexpected tag 0x10 without effect pack")
    else:
        expected_tag10 = [len(model.mesh) + i for i in effect_pack.tag10_local]
        if got_tag10 != expected_tag10 or max(got_tag10) >= min(len(objects), 128):
            raise ValueError("tag 0x10 effect table mismatch")
    if pose_tables(cat) != pose_tables(template):
        raise ValueError("pose tables do not match template")
    for k, ((mesh, flip, vi, ps, ni, ns), ref) in enumerate(zip(apv_sets(cat), apv_sets(template), strict=True)):
        if bool(flip) != (k == 1):
            raise ValueError(f"APV set {k} mirror flag {flip} violates DOA2U convention")
        if len(ps) != len(ref[3]) or not np.isfinite(ps).all():
            raise ValueError(f"APV set {k} shape count or finiteness invalid")
        count, at = objects[mesh].slots[0][:2]
        rest = np.frombuffer(xpr, "<f4", count * 8, at).reshape(count, 8)
        # Two stock heads rest up to 0.1 mm off their own first shape.
        near = 2e-5 if mesh < len(model.mesh) else 2e-4
        if not np.allclose(ps[0] * ([-1, 1, 1] if flip else 1), rest[vi, :3], atol=near):
            raise ValueError(f"APV set {k} rest pose mismatch")
        if len(ni) and (max(ni) >= count or not np.isfinite(ns).all()):
            raise ValueError(f"APV set {k} normals invalid")
    joints = {(a, b): (obj, delta) for a, b, obj, delta in joint_objects(model)}
    stock = {entry[0] for entry in getattr(model, "stock_joints", ())}
    for _r, fb, ib, obj, a, b in read_joints(cat):
        if obj in stock:
            continue
        if a in leg_bones:
            raise ValueError(f"leg bone {a} should use tag-1 op=2, not section D")
        if (a, b) not in joints or joints[a, b][0] != obj:
            raise ValueError(f"joint bone {a} object mismatch")
        delta = joints[a, b][1]
        rows = np.frombuffer(cat, "<f4", (ib - fb) // 4, fb).reshape(-1, 4)
        p, row = ib, 10
        v = model.vertices[obj]
        seen = np.zeros(len(v), int)
        while u32(cat, p):
            w = u32(cat, p)
            if not 1 <= w <= 16:
                raise ValueError(f"invalid joint weight {w}")
            p += 4
            while u32(cat, p) != 0xFFFFFFFF:
                t = w / 16
                xyz = rows[row, :3] + t * delta
                if w < 16:
                    xyz += (1 - t) * rows[6, :3] + t * rows[7, :3]
                while u32(cat, p) != 0xFFFFFFFF:
                    offset = u32(cat, p)
                    idx = offset // 32
                    if offset % 32 != 0 or seen[idx] or abs(xyz - v[idx, :3]).max() >= 1e-6:
                        raise ValueError(f"joint vertex {idx} mismatch on bone {a}")
                    seen[idx] = w
                    p += 4
                row += 2
                p += 4
            p += 4
        if row != len(rows) or not np.array_equal(seen, quantize(model.mesh[obj].weights)):
            raise ValueError(f"joint ring coverage mismatch on bone {a}")


def tag8_skeleton(cat):
    """Extract the 0x180-byte tag-8 bone offset block from a plain DOA2U 0x20 CAT."""
    if len(cat) < 0x1C or u32(cat, 0) != 0x20:
        raise ValueError("not a plain DOA2U 0x20 CAT")
    q = 0x14
    while q + 8 <= len(cat) and (u32(cat, q) or u32(cat, q + 4)):
        if u32(cat, q + 4) == 8:
            off = 0x14 + u32(cat, q)
            if off + 0x180 > len(cat):
                raise ValueError("truncated tag-8 skeleton block")
            return bytes(cat[off:off + 0x180])
        q += 8
    raise ValueError("no tag-8 skeleton block in CAT")


@dataclass(frozen=True)
class EffectObject:
    raw: bytes
    orig_off: int
    slots: tuple  # ((slot_idx, nv, ni, orig_io, vb_bytes), ...)
    tex_patches: tuple  # ((rel_offset_in_raw, local_tex_idx), ...)


@dataclass(frozen=True)
class EffectPack:
    tag10_local: tuple  # 14 local indices into `objects`
    objects: tuple  # (EffectObject, ...)
    textures: tuple  # ((fmt_word, size_word, raw_bytes), ...)


def tag10_objects(cat):
    """Extract the 14-byte tag-0x10 effect object table (Tengu wind) from a DOA2U 0x20 CAT, or None."""
    if len(cat) < 0x1C or u32(cat, 0) != 0x20:
        return None
    q = 0x14
    while q + 8 <= len(cat):
        val, kind = struct.unpack_from("<2I", cat, q)
        if kind == 0:
            break
        if kind == 0x10:
            off = 0x14 + val
            if off + 14 > len(cat):
                raise ValueError("truncated tag-0x10 effect table in CAT")
            return list(cat[off:off + 14])
        q += 8
    return None


def stock_effect_pack(template_cat, template_xpr, numbers=None):
    """Extract stock tag-0x10 effect meshes and textures (e.g. Tengu's 14 wind objects), or None.
    With object `numbers`, those objects instead, without a tag."""
    tag10 = tag10_objects(template_cat) if numbers is None else numbers
    if tag10 is None:
        return None
    res, _mdl, _mdlsize, objects = parse_xpr(template_xpr)
    hsize = u32(template_xpr, 8)
    vbs = [u32(template_xpr, p + 4) for k, p, _ in res if k == 0]
    texs = [
        (u32(template_xpr, p + 4), u32(template_xpr, p + 12), u32(template_xpr, p + 16))
        for k, p, _ in res if k == 4
    ]
    all_offsets = sorted(set(vbs + [t[0] for t in texs] + [len(template_xpr) - hsize]))
    next_offset = {a: b for a, b in zip(all_offsets, all_offsets[1:])}

    # Map every object's active VB slots in model_fixup_buffers_and_textures (0x289c80) order.
    slot_vb = {}
    vb_cursor = 0
    for ob in objects:
        slot_count = 4 if ob.compact else ob.head[2] * 2
        slot_base = 0x10 if ob.compact else 0x20
        for s in range(slot_count):
            nv = u32(template_xpr, ob.off + slot_base + 16 * s)
            if nv > 0:
                if vb_cursor >= len(vbs):
                    raise ValueError(f"template XPR VB directory exhausted at OBJ {ob.index}")
                slot_vb[(ob.index, s)] = vbs[vb_cursor]
                vb_cursor += 1

    unique_objs = []
    obj_remap = {}
    for oi in tag10:
        if oi >= len(objects):
            raise ValueError(f"tag 0x10 references out-of-range OBJ {oi}")
        if oi not in obj_remap:
            obj_remap[oi] = len(unique_objs)
            unique_objs.append(oi)

    tex_remap = {}
    tex_order = []
    effect_objs = []
    for oi in unique_objs:
        ob = objects[oi]
        if ob.compact or ob.head[2] != 4:
            raise ValueError(f"unsupported compact tag-0x10 OBJ {oi}")
        active_slots = []
        stride = (ob.mats[0].tail[0] & 0xFFFF) if ob.mats else 32
        for s in range(8):
            nv, vo, ni, io = struct.unpack_from("<4I", template_xpr, ob.off + 0x20 + 16 * s)
            if nv == 0 and ni == 0:
                continue
            if s >= 4:
                raise ValueError(f"tag-0x10 OBJ {oi} uses unsupported slot {s}")
            vb_bytes = b""
            if nv > 0:
                vb_off = slot_vb[(oi, s)]
                if vo != hsize + vb_off:
                    raise ValueError(f"tag-0x10 OBJ {oi} slot {s} VB offset mismatch")
                span = next_offset.get(vb_off, len(template_xpr) - hsize - vb_off) - vb_off
                need = nv * stride
                if need <= 0 or need > span or hsize + vb_off + need > len(template_xpr):
                    raise ValueError(f"tag-0x10 OBJ {oi} slot {s} VB size mismatch")
                vb_bytes = bytes(template_xpr[hsize + vb_off:hsize + vb_off + need])
            active_slots.append((s, nv, ni, io, vb_bytes))
        tex_patches = []
        for m in ob.mats:
            for t_idx, t in enumerate(m.tex):
                tid = t[0]
                if tid == 0x888 or tid >= 0x80000000:
                    continue
                if tid >= len(texs):
                    raise ValueError(f"tag-0x10 OBJ {oi} references out-of-range texture {tid}")
                if tid not in tex_remap:
                    tex_remap[tid] = len(tex_order)
                    tex_order.append(tid)
                tex_patches.append((m.off - ob.off + 0x70 + 16 * t_idx, tex_remap[tid]))
        effect_objs.append(EffectObject(
            raw=bytes(template_xpr[ob.off:ob.end]),
            orig_off=ob.off,
            slots=tuple(active_slots),
            tex_patches=tuple(tex_patches),
        ))

    effect_texs = []
    for tid in tex_order:
        doff, fmt_word, size_word = texs[tid]
        fmt = (fmt_word >> 8) & 0xFF
        mips = max(1, (fmt_word >> 16) & 0xF)
        w = 1 << ((fmt_word >> 20) & 0xF)
        h = 1 << ((fmt_word >> 24) & 0xF)
        nbytes = 0
        mw, mh = w, h
        for _ in range(mips):
            nbytes += texture_bytes(fmt, mw, mh)
            mw, mh = max(1, mw // 2), max(1, mh // 2)
        if hsize + doff + nbytes > len(template_xpr):
            raise ValueError(f"tag-0x10 texture {tid} truncated in template XPR")
        effect_texs.append((fmt_word, size_word, bytes(template_xpr[hsize + doff:hsize + doff + nbytes])))

    return EffectPack(
        tag10_local=tuple(obj_remap[oi] for oi in tag10) if numbers is None else (),
        objects=tuple(effect_objs),
        textures=tuple(effect_texs),
    )


def load_stock_effect_packs(disc_dir, templates):
    """Load stock tag-0x10 effect packs for any host template CAT carrying tag 0x10 (Tengu)."""
    wanted = {host: cat for host, cat in templates.items() if tag10_objects(cat) is not None}
    if not wanted:
        return {}
    hdd2 = resolve_disc_file(disc_dir, "DOA2/datahdd2.afs")
    if hdd2 is None:
        raise FileNotFoundError(f"{Path(disc_dir) / 'DOA2' / 'datahdd2.afs'} not found; build the DOA2U game first")
    packs = {}
    with AfsReader.open_file(hdd2) as afs:
        for host, cat_bytes in sorted(wanted.items()):
            xpr_name = f"{host}00.xpr"
            if afs.find(xpr_name) is None:
                raise KeyError(f"{xpr_name} not found in {hdd2}")
            xpr_bytes = decrypt_doa2u(xpr_name, afs.read_named(xpr_name))
            packs[host] = stock_effect_pack(cat_bytes, xpr_bytes)
    return packs


def convert_doa4_costume(
    name,
    body_tpr,
    body_cat,
    head_tpr,
    head_cat,
    host,
    template_cat,
    stock_offsets,
    *,
    christie_skeleton=None,
    joint_template=None,
    effect_pack=None,
    shadow_prisms=None,
    head_bow_override=True,
):
    """Convert one DOA4 costume into verified (xpr, cat, mcl, notes) outputs."""
    require_numpy()
    body = x360.Xpr2.from_bytes(name, body_tpr)
    head = x360.Xpr2.from_bytes(f"{name[:3]}aa", head_tpr) if head_tpr is not None else None
    model = Costume(body, body_cat, head, head_cat, head_bow_override=head_bow_override)
    model.effect_pack = effect_pack
    prune_unused_objects(model)
    if host in _DOA2U_SKIN_HOSTS:
        model.skin_spec = _doa4_skin_spec(model)
    if host == "cri":
        if christie_skeleton is None or len(christie_skeleton) != 0x180:
            raise ValueError("Christie conversion requires a 0x180-byte tag-8 skeleton from private/christie/cos00.cat")
        skel = bytearray(christie_skeleton)
        for eye in (17, 21):
            if eye in model.origins and 1 in model.origins:
                off = model.origins[eye] - model.origins[1]
                struct.pack_into("<3f", skel, eye * 16, *off)
        model.skeleton = bytes(skel)
    else:
        adapt_skeleton(model, host, stock_offsets)
        err_after = max(np.linalg.norm(v) for v in compare_skeleton(model, stock_offsets).values())
        if err_after >= 0.000101:
            raise ValueError(f"skeleton adaptation residual {err_after:.6f} exceeds 0.1 mm")
    if shadow_prisms is not None:
        replace_shadow_prisms(model, shadow_prisms)
    fit_textures(model)
    # CAT fitting can weld duplicate vertices and remap the XPR draw indices.
    cat = make_cat(model, template_cat, joint_template=joint_template)
    xpr = make_xpr(model)
    verify_converted(model, template_cat, xpr, cat)
    mcl = make_mcl(model)
    return xpr, cat, mcl, [*model.reduced, *model.notes]
