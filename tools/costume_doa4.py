# SPDX-License-Identifier: GPL-3.0-or-later
"""Convert a Dead or Alive 4 costume (XPR2 .tpr + .cat + optional head) to DOA2U.

Produces plain DOA2U XPR0 + CAT 0x20 plus an optional native MULTI_CLOTH (.mcl)
sidecar consumed by recomp-runtime/multi_cloth.c. Adapts DOA4 skeletons onto
each host fighter's stock DOA2U joint offsets and eye-bone pivots measured from
DOA2U's datahdd2.afs.
"""
import io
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
from costume_format import (
    CAT_LIMIT,
    MAX_CHAIN_LINKS,
    PHYSICS_POOL_LIMIT,
    XPR_DATA_LIMIT,
    XPR_SLOT_LIMIT,
    apa_block,
    apv_sets,
    check_physics_limits,
    nearest,
    pack_apv_section,
    parse_xpr,
    physics_pool_bytes,
    pose_tables,
    read_joints,
    require_numpy,
    rgba8,
    strip_sign,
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


class Costume:
    def __init__(self, body, body_cat, head=None, head_cat=None):
        self.name = body.name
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
                    m = m @ bm[self.joint[1]]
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
            v[:, :3] = v[:, :3] @ matrix[:3, :3] + matrix[3, :3] - origin
            source = (
                shadow_normals(m)
                if i in self.shadow.values() and not v[:, 3:6].any()
                else v[:, 3:6]
            )
            normal = source @ np.linalg.inv(matrix[:3, :3]).T
            lengths = np.linalg.norm(normal, axis=1, keepdims=True)
            normal[lengths[:, 0] == 0] = (0, 1, 0)
            v[:, 3:6] = normal / np.where(lengths > 0, lengths, 1)
            self.vertices.append(v)
            for mat in m.materials:
                key = (int(i >= self.base), mat.texture)
                if mat.texture is not None and key not in self.textures:
                    self.textures[key] = x360.texture(self.sources[key[0]], key[1])


def sphere(points):
    center = (points.min(0) + points.max(0)) * 0.5
    radius = np.linalg.norm(points.astype(float) - center, axis=1).max()
    return struct.pack("<4f", *center, radius + 1e-6)


def stitch(vertices, indices):
    """Stitch primitive-restart strips into one DOA2U strip wound along vertex normals."""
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
            if len(out) % 2:
                out.append(seq[0])
        if strip_sign(vertices, seq) < 0:
            out.append(seq[0])
        out.extend(seq)
    return out


def object_data(model, i, at, vo, tex_ids):
    v = model.vertices[i]
    mats, indices = bytearray(), []
    for mat in model.mesh[i].materials:
        seq = stitch(v, mat.indices)
        tex = b""
        blend = 0
        if mat.texture is not None:
            key = (int(i >= model.base), mat.texture)
            # Both eye maps have an opaque DXT5 alpha plane.
            blend = int(mat.blend and model.bone[i] not in (17, 21))
            tex = struct.pack("<4I", tex_ids[key], 0, blend, 0x400)
        colors = list(mat.colors[:12]) + [0.0, 0.0, 0.0, 0.0, mat.colors[12]]
        colors[3] = colors[7] = colors[11] = 1.0
        # Every stock DOA2U material has ambient 1; DOA4's 0.5 tints shaded skin blue.
        colors[4:7] = [1.0, 1.0, 1.0]
        if tex and not colors[16]:
            colors[8:11] = [0.0, 0.0, 0.0]
        mats += struct.pack("<4I", 0x80000000 | blend, 0x80 + len(tex), 0, int(mat.cull))
        mats += sphere(v[seq, :3])
        mats += struct.pack("<17f3I", *colors, len(tex) // 16, 1 if blend or not tex else 3,
                            rgba8(colors[8:11]) | 0xFF000000)
        mats += tex + struct.pack("<4I", 32, len(indices), len(seq) - 2, 2)
        indices.extend(seq)
    if len(v) >= 65536:
        raise ValueError(f"OBJ {i} vertex count {len(v)} exceeds 16-bit index limit")
    head = bytearray(0xA0)
    struct.pack_into("<4s3I", head, 0, b"OBJ\0", 0, 4, len(indices))
    head[16:32] = sphere(v[:, :3])
    struct.pack_into("<4I", head, 32, len(v), vo, len(indices), at + len(head) + len(mats) + 8)
    return head + mats + struct.pack("<II", 0, 0x12345678) + np.asarray(indices, "<u2").tobytes()


def make_xpr(model):
    n = len(model.mesh)
    tex_ids = {key: k for k, key in enumerate(model.textures)}
    blob = bytearray(0x28 + n * 4)
    struct.pack_into("<4s3I", blob, 0, b"XPR0", 0, 0, 0x80000000)
    struct.pack_into("<4s4I", blob, 20, b"MDL\0", n, len(tex_ids), 0, n)
    directory, data = bytearray(), bytearray()
    fix = []
    for i, v in enumerate(model.vertices):
        struct.pack_into("<I", blob, 0x28 + 4 * i, len(blob))
        fix.append(len(blob) + 0x24)
        blob += object_data(model, i, len(blob), len(data), tex_ids)
        directory += struct.pack("<3I", 0x800001, len(data), 0)
        data += v.astype("<f4").tobytes()
    blob += bytes(-len(blob) % 4)
    struct.pack_into("<I", blob, 16, len(blob) - 20)
    for fmt, w, h, raw in model.textures.values():
        data += bytes(-len(data) % 128)
        flags = 0x10029 | fmt << 8 | (w.bit_length() - 1) << 20 | (h.bit_length() - 1) << 24
        directory += struct.pack("<5I", 0x40001, len(data), 0, flags, 0)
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
        return cat, off, obj + base, mode, count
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

    for code, dst in table:
        if dst < size and code in m4 and keys[dst] is None:
            keys[dst] = m4[code]
            assign_chain(dst, m4[code])

    if any(k is None for k in keys):
        stock = apv_sets(template)[0][3]
        poses = mpp(model, 0)[2]
        ref_code = 6 if (6 in m2 and 6 in m4) else (1 if (1 in m2 and 1 in m4) else 0)
        sref = stock[m2[ref_code]] if ref_code in m2 else stock[0]
        dref = poses[m4[ref_code]] if ref_code in m4 else poses[0]
        have = [hand_motion(p, poses[0], dref) for p in poses]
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
    base = getattr(model, "base", 0)
    for entry in model.entries:
        obj = entry[2]
        protected.add(obj)
        if len(entry) >= 5 and entry[4] not in (2, 3):
            anchor, = x360.u32s(entry[3], entry[1] + 0x44, 1)
            if anchor:
                protected.add(entry[3][entry[1] + 2] + (base if obj >= base else 0))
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
        if obj in protected or objects.count(obj) != 1 or len(vi) < 2:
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

def joint_section(model, template):
    anchors = {(a, b): template[f + 96:f + 160]
               for r, f, _, _, a, b in read_joints(template) if r != u32(template, 16) + 1}
    pairs = [(a, b) for a, b in PARENT.items() if a in model.joint]
    out = bytearray(4 * (len(pairs) + 1))
    for j, (a, parent) in enumerate(pairs):
        i, b = model.joint[a], WRIST.get(a, parent)
        v, weights = model.vertices[i], quantize(model.mesh[i].weights)
        delta = model.origins[parent] - model.origins[a]
        pivot = anchors.get((a, b), struct.pack("<16f", 0, 0, 0, 1, *-delta, 1, *-delta, 1, 0, 0, 0, 1))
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
    return out


def make_cat(model, template):
    if u32(template, 0) != 0x20:
        raise ValueError("template is not a plain DOA2U 0x20 CAT")
    section = bytearray(0x40)
    pairs = [(2, 0xFFFFFFFF)]

    def add(kind, data):
        pairs.append((len(section), kind))
        section.extend(data)

    def draws_bytes(objects, key):
        return b"".join(bytes((1, b, i)) for b, i in sorted(objects.items()) + model.extra[key]) + b"\0"

    add(3, b"\xff" + bytes(79))
    add(6, apa_block(template, len(section)))
    add(5, b"\xf0" + bytes(model.shadow[b] for b in range(15)) + b"\xfe")
    add(1, draws_bytes(model.high, 1))
    add(9, draws_bytes(model.low, 9))
    if getattr(model, "skeleton", None):
        add(8, model.skeleton)
    for j, pair in enumerate(pairs):
        struct.pack_into("<2I", section, 8 * j, *pair)
    section += bytes(-len(section) % 4)
    phy = 20 + len(section)
    base_notes = list(model.notes)
    limit = getattr(model, "max_links", MAX_CHAIN_LINKS)
    while True:
        model.notes, model.shortened = list(base_notes), []
        model.max_links = limit
        phy_bytes = physics_section(model)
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
    rings = joint_section(model, template)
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
    def total_data():
        total = sum(v.nbytes for v in model.vertices)
        for t in model.textures.values():
            total += (-total % 128) + len(t[3])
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
    header = u32(xpr, 8)
    if header > XPR_SLOT_LIMIT or len(xpr) - header > XPR_DATA_LIMIT or len(cat) > CAT_LIMIT:
        raise ValueError(f"size out of limits (header={header}, data={len(xpr) - header}, cat={len(cat)})")
    if u32(xpr, 4) != len(xpr):
        raise ValueError("XPR total size header mismatch")
    res, _mdl, _mdlsize, objects = parse_xpr(xpr)
    if len(objects) != len(model.mesh):
        raise ValueError("object count mismatch")
    tex = [p for k, p, _ in res if k == 4]
    if len(tex) != len(model.textures):
        raise ValueError("texture count mismatch")
    for p, (fmt, w, h, raw) in zip(tex, model.textures.values()):
        start = header + u32(xpr, p + 4)
        if start % 128 != 0 or xpr[start:start + len(raw)] != raw or len(raw) != texture_bytes(fmt, w, h):
            raise ValueError("texture payload alignment or readback mismatch")
    for i, obj in enumerate(objects):
        n, at, count, p = obj.slots[0]
        if n != len(model.vertices[i]) or at < header or p + count * 2 > header:
            raise ValueError(f"invalid slot bounds on OBJ {i}")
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
    check_physics_limits(cat)
    dlists = draws(cat)
    if max(dlists[5]) >= len(objects) or not all(i < len(objects) for k in (1, 9) for _, _b, i in dlists[k]):
        raise ValueError("draw list references invalid OBJ index")
    if pose_tables(cat) != pose_tables(template):
        raise ValueError("pose tables do not match template")
    for k, ((mesh, flip, vi, ps, ni, ns), ref) in enumerate(zip(apv_sets(cat), apv_sets(template), strict=True)):
        if bool(flip) != (k == 1):
            raise ValueError(f"APV set {k} mirror flag {flip} violates DOA2U convention")
        if len(ps) != len(ref[3]) or not np.isfinite(ps).all():
            raise ValueError(f"APV set {k} shape count or finiteness invalid")
        if not np.allclose(ps[0] * ([-1, 1, 1] if flip else 1), model.vertices[mesh][vi, :3], atol=2e-5):
            raise ValueError(f"APV set {k} rest pose mismatch")
        if len(ni) and (max(ni) >= len(model.vertices[mesh]) or not np.isfinite(ns).all()):
            raise ValueError(f"APV set {k} normals invalid")
    for _r, fb, ib, obj, a, _b in read_joints(cat):
        if model.joint[a] != obj:
            raise ValueError(f"joint bone {a} object mismatch")
        rows = np.frombuffer(cat, "<f4", (ib - fb) // 4, fb).reshape(-1, 4)
        p, row = ib, 10
        v = model.vertices[obj]
        seen = np.zeros(len(v), int)
        delta = model.origins[PARENT[a]] - model.origins[a]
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
):
    """Convert one DOA4 costume into verified (xpr, cat, mcl, notes) outputs."""
    require_numpy()
    body = x360.Xpr2.from_bytes(name, body_tpr)
    head = x360.Xpr2.from_bytes(f"{name[:3]}aa", head_tpr) if head_tpr is not None else None
    model = Costume(body, body_cat, head, head_cat)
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
    fit_textures(model)
    # CAT fitting can weld duplicate vertices and remap the XPR draw indices.
    cat = make_cat(model, template_cat)
    xpr = make_xpr(model)
    verify_converted(model, template_cat, xpr, cat)
    mcl = make_mcl(model)
    return xpr, cat, mcl, [*model.reduced, *model.notes]
