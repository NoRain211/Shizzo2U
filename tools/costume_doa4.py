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

import costume_doa3 as doa3
import costume_doa4_x360 as x360
from costume_format import (
    CAT_LIMIT,
    MAX_CHAIN_LINKS,
    PHYSICS_POOL_LIMIT,
    XPR_DATA_LIMIT,
    XPR_SLOT_LIMIT,
    AfsReader,
    check_physics_limits,
    decrypt_doa2u,
    grid_fits,
    parse_xpr,
    physics_pool_bytes,
    pose_tables,
    u32,
)

# Stock DOA2U left-eye bone (bone 17) offsets from head (bone 1) in model units;
# right eye (bone 21) mirrors X. Measured from stock head/eye world matrices.
MEASURED_EYES = {
    "aya": (0.0295, 0.1102, 0.0759),
    "bas": (0.0320, 0.2197, 0.1168),
    "bay": (0.0314, 0.1349, 0.0812),
    "ein": (0.0323, 0.1138, 0.0669),
    "gen": (0.0302, 0.1515, 0.0890),
    "hel": (0.0287, 0.1188, 0.0767),
    "jan": (0.0300, 0.1207, 0.0910),
    "kas": (0.0302, 0.1113, 0.0775),
    "kor": (0.0290, 0.1030, 0.0803),
    "lei": (0.0308, 0.1178, 0.0619),
    "leo": (0.0333, 0.1128, 0.0805),
    "ryu": (0.0305, 0.1170, 0.0960),
    "tin": (0.0291, 0.1195, 0.0718),
    "tng": (0.0360, 0.1885, 0.0992),
    "zac": (0.0305, 0.1342, 0.0860),
}
EYE_RESIDUAL = 0.003


# Child -> parent in retail joint order. 24/25 are the wrist joints' forearm
# frames. Their bind origins coincide with 4/10. No extra forearm draw here.
PARENT = {1: 0, 0: 2, 3: 7, 8: 0, 4: 8, 7: 6, 6: 2, 5: 4,
          9: 13, 14: 0, 10: 14, 13: 12, 12: 2, 11: 10}
WRIST = {5: 24, 11: 25}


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
    # One vertex on the hip shadow has zero incident area.
    normal[~normal.any(axis=1)] = (0, 1, 0)
    return normal


def records(cat, base):
    start, end = x360.u32s(cat, 8, 2)
    if not start:
        return
    data = cat[start:end or len(cat)]
    for pos in range(0, len(data), 8):
        kind, off = x360.u32s(data, pos, 2)
        kind >>= 24
        if kind == 255:
            break
        if kind != 254:
            mode = kind
        if mode == 3:
            obj, = struct.unpack_from(">H", data, off)
            tag = 3
        elif mode == 1:
            ptr, = x360.u32s(data, off+76, 1)
            tag, obj = struct.unpack_from(">HH", data, ptr)
            if tag not in (65534, 65535):
                continue
        elif mode == 2:
            obj, = struct.unpack_from(">H", data, off+4)
            if data[off+2] == 128:
                continue
            tag = 2
        else:
            continue
        if obj & 0x1000:
            continue
        yield kind, off, obj+base, data, tag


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
            hh, hj, hl, hs = x360.lists(head_cat)
            for group, other in [(self.high, hh), (self.low, hl), (self.shadow, hs)]:
                group.update({b: self.base+i for b,i in other.items()})
            # Separate heads can be exported in neck, chest or root space.
            hm = x360.world_matrices(head)
            neck = bm[self.joint[1]][3,:3]
            for i in range(len(hm)):
                m = hm[i].copy()
                group = hl if i in hl.values() else hs if i in hs.values() else hh
                root = hm[group[1]][3,:3]
                if np.linalg.norm(root) < 1e-5:
                    m = m @ bm[self.joint[1]]
                elif np.linalg.norm(root-neck) > 1e-5:
                    m[3,:3] += neck-root
                self.world.append(m)
        if not self.low:
            self.low = {i:34+i for i in range(15)}
            self.shadow = {i:49+i for i in range(15)}
        self.origins = {b: self.world[i][3, :3] for b, i in self.high.items()}
        self.bone = {i: b for group in (self.high, self.joint, self.low, self.shadow)
                     for b, i in group.items()}
        self.local = set()
        self.entries = []
        for cat, base in self.cats:
            for entry in records(cat, base):
                kind, off, obj, src, tag = entry
                if obj >= len(self.mesh):
                    raise ValueError(("unknown physics target", obj))
                if tag == 3 or tag == 65535:
                    b = src[off + (3 if tag == 3 else 1)]
                    self.bone.setdefault(obj, b)
                    self.local.add(obj)
                self.entries.append(entry)
            for detail, variant, op, b, obj in x360.commands(cat):
                if op == 0x90 and variant is None and obj+base not in self.bone and b in self.origins:
                    self.extra[9 if detail else 1].append((b, obj+base))
                    self.bone[obj+base] = b
        nodes = x360.hierarchy(body)
        for _, i, par, _ in nodes:
            if par >= 0 and nodes[par][1] in self.bone and i not in self.bone:
                parent = nodes[par][1]
                if self.bone[parent] == 2:
                    self.bone[i] = 2
        for i in range(len(self.mesh)):
            if i in self.bone:
                continue
            # Keep unlisted helper geometry in the nearest bind frame.
            b = min(self.origins, key=lambda b: np.linalg.norm(self.world[i][3,:3]-self.origins[b]))
            self.bone[i] = 1 if i >= self.base else b
        self.vertices = []
        self.textures = {}
        for i, m in enumerate(self.mesh):
            matrix = self.world[i]
            v = m.vertices.copy()
            origin = matrix[3,:3] if i in self.local else self.origins[self.bone[i]]
            v[:, :3] = v[:, :3] @ matrix[:3, :3] + matrix[3, :3] - origin
            source = shadow_normals(m) if i in self.shadow.values() else v[:, 3:6]
            normal = source @ np.linalg.inv(matrix[:3, :3]).T
            lengths = np.linalg.norm(normal, axis=1, keepdims=True)
            normal[lengths[:,0] == 0] = (0, 1, 0)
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
    # Restart resets parity. Use only repeated indices between real strips.
    out = []
    start = 0
    for stop in [*np.flatnonzero(indices == -1), len(indices)]:
        seq = indices[start:stop].tolist()
        start = stop + 1
        assert len(seq) >= 3
        if out:
            out.extend([out[-1], seq[0]])
            if len(out) % 2:
                out.append(seq[0])
        if doa3.strip_sign(vertices, seq) < 0:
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
        colors = list(mat.colors[:12]) + [0., 0., 0., 0., mat.colors[12]]
        colors[3] = colors[7] = colors[11] = 1.
        # Every stock DOA2U material has ambient 1. DOA4's 0.5 halves the
        # stage ambient, so shaded skin takes the key light's blue tint.
        colors[4:7] = [1., 1., 1.]
        if tex and not colors[16]:
            # Power 0 adds the whole specular colour to every pixel.
            colors[8:11] = [0., 0., 0.]
        # The fringe has coincident front/back sheets with opposing normals.
        # Drawing both sides of each sheet lets the dark underside show through.
        mats += struct.pack("<4I", 0x80000000 | blend, 0x80 + len(tex), 0, int(mat.cull))
        mats += sphere(v[seq, :3])
        mats += struct.pack("<17f3I", *colors, len(tex) // 16, 1 if blend or not tex else 3,
                            doa3.rgba8(colors[8:11]) | 0xff000000)
        mats += tex + struct.pack("<4I", 32, len(indices), len(seq) - 2, 2)
        indices.extend(seq)
    assert len(v) < 65536
    head = bytearray(0xa0)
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
    half = len(data)
    for fmt, w, h, raw in model.textures.values():
        data += bytes(-len(data) % 128)
        half += -half % 128 + len(raw) // 4
        flags = 0x10029 | fmt << 8 | (w.bit_length() - 1) << 20 | (h.bit_length() - 1) << 24
        directory += struct.pack("<5I", 0x40001, len(data), 0, flags, 0)
        data += raw
    blob += directory + b"\xff" * 4
    blob += bytes(-len(blob) % 2048)
    data += bytes(-len(data) % 2048)
    for p in fix:
        struct.pack_into("<I", blob, p, u32(blob, p) + len(blob))
    struct.pack_into("<II", blob, 4, len(blob) + len(data), len(blob))
    return bytes(blob + data), len(blob) + half + (-half % 2048)


def mpp_info(model, slot):
    for cat, base in model.cats:
        mpv, = x360.u32s(cat, 12, 1)
        if not mpv or cat[mpv:mpv+4] != b"MPV\0" or slot >= x360.u32s(cat, mpv+32, 1)[0]:
            continue
        off = mpv + x360.u32s(cat, mpv+36+4*slot, 1)[0]
        if off == mpv:
            continue
        assert cat[off:off+4] == b"MPP\0"
        obj, mode, count = x360.u32s(cat, off+12, 3)
        first, = x360.u32s(cat, off + 24, 1)
        if x360.u32s(cat, off + first, 1)[0] == 0xffffffff:
            return None  # A slot without vertices.
        return cat, off, obj+base, mode, count


def mpp(model, slot):
    cat, off, obj, mode, count = mpp_info(model, slot)
    offsets = x360.u32s(cat, off + 24, count + 1)
    raw = np.frombuffer(cat, ">u4", (offsets[1] - offsets[0]) // 4, off + offsets[0])
    raw = raw[:np.flatnonzero(raw == 0xffffffff)[0]]
    # Group zero is implicit. A set high bit starts the NEXT welded group.
    group = (raw >> 31).cumsum().astype(int)
    ids = vertex_indices(model, obj, raw & 0x7fffffff)
    n, stride = group[-1] + 1, 6 if mode else 3
    poses = np.stack([np.frombuffer(cat, ">f4", n * stride, off + p).reshape(n, stride)
                      for p in offsets[1:]])
    delta = model.vertices[obj][ids, :3] - poses[0, group, :3]
    if abs(delta).max() > 2e-6:
        poses[:, group, :3] += delta
    # The hand streams sometimes name a vertex repeatedly in the same group.
    vi, first, inverse = np.unique(ids, return_index=True, return_inverse=True)
    assert np.array_equal(group[first][inverse], group)
    return vi, group[first], poses


def hand_sets(model, keys):
    right, rg, rposes = mpp(model, 0)
    left, lg, lposes = mpp(model, 1)
    # The two exports permute groups sharing a position at hard edges.
    # Match normals too, then pad the smaller UV split on either hand.
    mirrored = lposes[0] * (-1, 1, 1, -1, 1, 1)
    dist, match = map(np.concatenate, zip(*(doa3.nearest(rposes[0], mirrored[i:i+128])
                                           for i in range(0, len(mirrored), 128))))
    # Gen Fu's and Bass's hands mirror to 0.03 mm; sharing halves their size.
    if (dist.max() >= 1e-4 or len(np.unique(match)) != len(rposes[0])
            or not np.allclose(rposes[:, match, :3], lposes[:, :, :3] * (-1, 1, 1), atol=2e-6)):
        yield model.high[11], right, rposes[keys][:, rg]
        # DOA2U (sub_00060360 -> sub_0005DB80) unconditionally X-mirrors APV set 1 (left hand).
        sign = (-1, 1, 1, -1, 1, 1)[:lposes.shape[-1]]
        yield model.high[5] | 0x80000000, left, lposes[keys][:, lg] * sign + 0.0
        return
    lg = match[lg]
    sizes = np.maximum(np.bincount(rg), np.bincount(lg))
    groups = np.repeat(np.arange(len(sizes)), sizes)
    # Same apa keys and their two intermediate poses, in retail slot order.
    # Retail keys 8/9 (grip) have no direct match. Use the curled pose 13.
    values = rposes[keys][:, groups]
    for mesh, ids, gi in [(model.high[11], right, rg), (model.high[5] | 0x80000000, left, lg)]:
        vi = np.concatenate([np.resize(ids[gi == i], size) for i, size in enumerate(sizes)])
        yield mesh, vi, values


def hand_motion(rows, rest):
    """Finger-tip motion from rest in four bands across the hand, so that a
    curl toward the palm and a bend back read as different shapes."""
    rest = np.asarray(rest)[:, :3]
    tip = np.abs(rest[:, 0]) >= np.quantile(np.abs(rest[:, 0]), .85)
    move = (np.asarray(rows)[:, :3] - rest)[tip]
    bands = np.array_split(np.argsort(rest[tip, 2]), 4)
    return np.concatenate([move[b].mean(0) for b in bands])


def nearest_hand_keys(model, template):
    """For each stock DOA2U hand shape, the DOA4 hand pose that moves the
    fingers most alike. Hand keys do not mean the same shape across the two
    games (Gen Fu's key 13 is a palm bent back; DOA4 has none under 13)."""
    stock = doa3.apv_sets(template)[0][3]
    poses = mpp(model, 0)[2]
    have = [hand_motion(p, poses[0]) for p in poses]
    return [0] + [int(np.argmin([np.linalg.norm(hand_motion(s, stock[0]) - h) for h in have]))
                  for s in stock[1:]]


def drop_hand_pose(sets):
    """Merge the two most alike hand poses on both hands, keeping the more
    used one (or rest), so that a fist and a palm bent back both survive.
    Pose data is stored once per distinct pose, so each merge saves one.
    False when only the rest pose and one other are left."""
    values = sets[0][2]
    groups = {}
    for s, rows in enumerate(values):
        groups.setdefault(rows.tobytes(), []).append(s)
    groups = sorted(groups.values(), key=lambda g: (0 not in g, -len(g)))
    if len(groups) < 3:
        return False
    motion = [hand_motion(values[g[0]], values[0]) for g in groups]
    # groups[0] is rest and is never merged away; a later group merges into an earlier one.
    gone, to = min(((j, i) for j in range(1, len(groups)) for i in range(j)),
                   key=lambda p: np.linalg.norm(motion[p[0]] - motion[p[1]]))
    gone, to = groups[gone], groups[to][0]
    for k in (0, 1):
        v = sets[k][2].copy()
        v[gone] = v[to]
        sets[k] = (*sets[k][:2], v)
    return True


def pose_keys(model, template, slot, size):
    count = mpp_info(model, slot)[4]
    if slot == 4:
        return [0, 2, 1]
    if model.name.startswith("kas"):
        return {0: [0, 1, 2, 3, 7, 15, 16, 17, 4, 5, 6, 10, 11, 12, 13],
                2: [0, 1, 1, 1, 3, 2, 1], 3: [0, 1, 4, 6, 2, 6, 7, 5, 3, 1]}[slot]
    if slot == 0:
        return nearest_hand_keys(model, template)
    k = 0 if slot == 0 else slot-1
    cat = model.body_cat
    at = cat.find(b"\x00apa")+4
    mapping = {}
    if at >= 4 and k < x360.u32s(cat, at, 1)[0]:
        ptr = x360.u32s(cat, at+4+4*k, 1)[0]
        n, start = x360.u32s(cat, ptr, 2)
        mapping = dict(struct.iter_unpack("BB", cat[start:start+n*2]))
    keys = [0]*size
    table, chains = pose_tables(template)[k]
    for key, dst in table:
        if dst >= size:
            continue
        src = mapping.get(key, 1 if key and slot == 0 else min(dst, count-1))
        keys[dst] = min(src, count-1)
        for j, sub in enumerate(chains.get(dst, []), 1):
            if sub < size:
                keys[sub] = min(src+j, count-1)
    keys[0] = 0
    return keys


def morph_sets(model, template):
    sizes = [len(s[3]) for s in doa3.apv_sets(template)]
    sets = []
    if mpp_info(model, 0):
        sets.extend(hand_sets(model, pose_keys(model, template, 0, sizes[0])))
    for slot in range(len(sets), len(sizes)):
        info = mpp_info(model, slot)
        if not info:
            mesh = model.high[[11, 5, 1, 1, 0][slot]]
            sign = (-1, 1, 1) if slot == 1 else (1, 1, 1)
            sets.append((mesh | (0x80000000 if slot == 1 else 0), np.array([0]),
                         np.repeat(model.vertices[mesh][None, :1, :3] * sign + 0.0, sizes[slot], 0)))
            model.notes.append("static set "+str(slot))
            continue
        mesh = info[2]
        keys = pose_keys(model, template, slot, sizes[slot])
        vi, group, src = mpp(model, slot)
        poses = src[keys][:, group]
        if slot == 2 and model.name.startswith("kas"):
            poses[3] += poses[4] - poses[0]
            right = poses[0, :, 0] < 0
            poses[6, right] = poses[0, right]
        sets.append((mesh, vi, poses))
    return sets


def morph_section(sets):
    out = bytearray(8 + 32 * len(sets))
    struct.pack_into("<4sI", out, 0, b"apv\0", len(sets))
    blocks = {}

    def store(rows):
        data = rows.astype("<f4").tobytes()
        if data not in blocks:
            blocks[data] = len(out)
            out.extend(data)
        return blocks[data]

    for k, (mesh, vi, poses) in enumerate(sets):
        normals = poses.shape[2] == 6
        table = len(out)
        out += bytes(8 * len(poses))
        for j, pose in enumerate(poses):
            struct.pack_into("<II", out, table + j * 8, store(pose[:, :3]),
                             store(pose[:, 3:]) if normals else 0)
        plist = len(out)
        out += (vi * 32).astype("<u4").tobytes()
        nlist = len(out) if normals else 0
        if normals:
            out += (vi * 32 + 12).astype("<u4").tobytes()
        at = 8 + 4 * len(sets) + k * 28
        struct.pack_into("<I", out, 8 + 4 * k, at)
        struct.pack_into("<7I", out, at, len(poses), mesh, len(vi), len(vi) if normals else 0,
                         table, plist, nlist)
    return out


def quantize(weights):
    # Palette 0 = joint's own limb, 1 = parent. The third elbow entry
    # references the elbow itself. Treat it and the two additional waist
    # channels as midpoint influences. Clamp the small half-float undershoot.
    w = np.maximum(weights, 0.)
    parent = (w[:, 1] + 0.5 * w[:, 2:].sum(1)) / w.sum(1)
    return np.floor(16 * parent + 0.5).astype(int)


def joint_section(model, template):
    anchors = {(a, b): template[f + 96:f + 160]
               for r, f, _, _, a, b in doa3.read_joints(template) if r != u32(template, 16) + 1}
    pairs = [(a,b) for a,b in PARENT.items() if a in model.joint]
    out = bytearray(4 * (len(pairs) + 1))
    for j, (a, parent) in enumerate(pairs):
        i, b = model.joint[a], WRIST.get(a, parent)
        v, weights = model.vertices[i], quantize(model.mesh[i].weights)
        delta = model.origins[parent] - model.origins[a]
        # Reuse the retail pivot rows, or put a shared pivot at A's origin
        # for the four leg pairs which use inline weights in retail kas00.
        pivot = anchors.get((a, b), struct.pack("<16f", 0, 0, 0, 1, *-delta, 1, *-delta, 1, 0, 0, 0, 1))
        r0, r1 = np.frombuffer(pivot, "<f4").reshape(4, 4)[:2, :3]
        r = len(out)
        struct.pack_into("<I", out, 4 * j, r)
        out += bytes(12)
        out += bytes(-len(out) % 16)
        fb = len(out)
        out += np.eye(3, 4, dtype="<f4").repeat(2, axis=0).tobytes() + pivot
        indices = bytearray()
        # Zero is implicit: those vertices remain rigid in A. Weight 16
        # stores B-local positions. Partial rows are relative to the blended
        # pivot in A. The inverse is the formula in check_joints.joints.
        for w in [16, *range(1, 16)]:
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
                indices += struct.pack("<%dI" % len(offsets), *offsets) + b"\xff" * 4
            indices += b"\xff" * 4
        struct.pack_into("<2I4B", out, r, len(out), fb, i, a, b, 1)
        out += indices + bytes(4)
    return out


def vertex_indices(model, obj, refs):
    """Translate packed source declaration/byte offsets to concatenated XPR indices."""
    x = model.sources[int(obj >= model.base)]
    decls = x360.decls(x.d, x360.Chunk(x.d, x.chunks()["MdlGeo"].offs[obj % model.base]))
    sizes = np.array([d[2] for d in decls])
    strides = np.array([d[4] for d in decls])
    decl = refs >> 24
    idx, rem = np.divmod(refs & 0xffffff, strides[decl])
    assert not rem.any() and (idx < sizes[decl]).all()
    return (sizes.cumsum() - sizes)[decl] + idx


def hair_grids(model):
    """Each THREAD_DATA pair runs down opposite edges of a strip."""
    cat = model.head_cat
    base, = x360.u32s(cat, 20, 1)
    assert cat[base:base + 11] == b"MULTI_CLOTH"
    count, table = x360.u32s(cat, base + 24, 2)
    assert count == 6
    for off in x360.u32s(cat, base + table, count):
        cloth = cat[base + off:]
        grid, _, fixed, write, threads = x360.u32s(cloth, 36, 5)
        first, n = x360.u32s(cloth, grid + 32, 2)
        v = np.ndarray((n, 3), ">f4", cloth, grid + first, (48, 4))

        def writes(at, expected):
            obj, start, size, used = x360.u32s(cloth, at + 24, 4)
            assert obj == expected and size == n and used in (0, n)
            if not used:
                return None
            pairs = np.frombuffer(cloth, ">u4", 2 * n, at + start).reshape(n, 2)
            assert np.array_equal(pairs[:, 0], np.arange(n) + 0x80000000)
            ids = vertex_indices(model, model.base + obj, pairs[:, 1])
            assert np.allclose(model.vertices[model.base + obj][ids, :3], v, atol=1e-7)
            return ids

        high = writes(write, 0)
        low = writes(write + x360.u32s(cloth, write + 40, 1)[0], 6)
        t, nthreads = x360.u32s(cloth, threads + 24, 2)
        pin_start, pins = x360.u32s(cloth, fixed + 24, 2)
        assert nthreads == pins and pins % 2 == 0
        for j in range(0, nthreads, 2):
            strips = []
            for edge in (j, j + 1):
                start, length = x360.u32s(cloth, threads + t + edge * 24 + 8, 2)
                rows = np.frombuffer(cloth, ">u4", 3 * length, threads + start)[::3]
                assert rows[0] == x360.u32s(cloth, fixed + pin_start + edge * 32 + 20, 1)[0]
                assert not ((rows - first) % 48).any()
                strips.append((rows - first) // 48)
            pair = np.stack(strips, axis=1)
            yield high[pair], low[pair] if low is not None else None


def back_hair(model, template, grids):
    # Use retail's two outer, two intermediate and one centre guide. Keep
    # both edges of each strip together and leave the FIX_GRID row pinned.
    data = template[u32(template, 8):u32(template, 12)]
    guides = []
    for pos in range(0, len(data), 8):
        kind, off = struct.unpack_from("<II", data, pos)
        if kind == 255:
            break
        if kind == 1 and data[off + 1] == 1 and data[off] >= 10:
            guides.append(off)
    assert len(guides) == 5
    anchors = np.array([struct.unpack_from("<3f", data, p + 20) for p in guides])
    rows = [[[] for _ in range(data[p])] for p in guides]
    v = model.vertices[model.high[1]][:, :3]
    for ids, _ in grids:
        root = v[ids[0]].mean(axis=0)
        g = np.linalg.norm((anchors - root)[:, [0, 2]], axis=1).argmin()
        step, = struct.unpack_from("<f", data, guides[g] + 4)
        for edge in ids[1:]:
            link = round((anchors[g, 1] - v[edge, 1].mean()) / step)
            rows[g][min(max(link, 1), len(rows[g])) - 1].extend(edge)
    for p, anchor, links in zip(guides, anchors, rows):
        step, = struct.unpack_from("<f", data, p + 4)
        nodes, refs = [], []
        for j, indices in enumerate(links, 1):
            assert indices
            for idx in indices:
                nodes.append((*((v[idx] - anchor) + (0, j * step, 0)), 0))
                refs.append(idx * 32)
            nodes.append((999, 0, 0, 0))
        start = end = u32(data, p + 72)
        while data[end + 1] != 255:
            end += 28
        volumes = bytearray(data[start:end + 28])
        # The simulator collides the guide, not each sheet edge. Leave room
        # for the DOA4 outer and inner layers on either side of the guide.
        assert volumes[:2] == bytes((0, 1))
        back, front = struct.unpack_from("<2f", volumes, 20)
        struct.pack_into("<2f", volumes, 20, back - .025, front + .050)
        yield (data[p:p + 72], volumes,
               np.asarray(nodes, "<f4").tobytes(), np.asarray(refs, "<u4").tobytes())


def low_maps(model, fringe, grids):
    # FA copies one simulated high position to one or more low vertices.
    for cat, base in reversed(model.cats):
        start, end = x360.u32s(cat, 8, 2)
        if not start:
            continue
        data = cat[start:end]
        for p in range(0, len(data), 8):
            if data[p] == 255:
                break
            if data[p] != 0xfa:
                continue
            at = x360.u32s(data, p+4, 1)[0]
            tag, high, low, ix = struct.unpack_from(">HHH2xI", data, at)
            if tag != 0xffff:
                continue
            high += base
            low += base
            raw = np.frombuffer(data, ">u4", offset=ix)
            raw = raw[:np.flatnonzero(raw == 0xffffffff)[0]]
            source = np.zeros(len(raw), bool)
            pos = 0
            while pos < len(raw):
                source[pos] = True
                pos += 1
                while raw[pos] & 1:
                    pos += 1
                pos += 1
            copy = raw & 1
            for obj, keep in [(high, source), (low, ~source)]:
                copy[keep] |= vertex_indices(model, obj, raw[keep] & 0xfffffffe).astype(np.uint32) * 32
            yield high, low, copy.astype("<u4").tobytes()

    if not grids:
        return
    pairs = []
    for a, b in grids:
        if b is not None:
            pairs.extend(zip(a[1:].flat, b[1:].flat))
    # Only the outer grid has low writes. The low fringe uses the identical
    # positions of the high fringe, with one side of each sheet omitted.
    ids = np.unique(fringe)
    dist, near = doa3.nearest(model.vertices[model.high[1]][ids, :3], model.vertices[model.low[1]][:, :3])
    pairs.extend((ids[near[j]], j) for j in np.flatnonzero(dist < 1e-6))
    yield model.high[1], model.low[1], (np.asarray(pairs) * 32).astype("<u4").tobytes()


# fighter_strand_skin_chain (DOA2.xbe 0x50510) keeps one direction per link in
# a 16-entry stack array. A 17th link overwrites its return address and the
# caller's chain pointer. Stock DOA2U chains have at most 16 links.
MAX_LINKS = 16
# FUN_000587f0 (DOA2.xbe 0x587f0) has 80 kind-1 slots of 0x68 bytes per
# fighter. Further chains overwrite the fighter's kind-2 cloth state.
MAX_CHAINS = 80
# The same loader keeps only the first 8 kind-FA (high to low copy) records.
MAX_COPIES = 8


def shorten(nodes, links, step, limit):
    """Resample a hanging chain to `limit` links of the same total length.

    Each node is relative to the end of its link in the vertical rest pose.
    Move every node to the new link nearest its old link end and keep the
    node order, so the reference groups still follow their nodes.
    """
    new_step = step * links / limit
    out, row, separator = [], 1, None
    groups = [[] for _ in range(limit)]
    for node in nodes:
        if node[0] == 999:
            row += 1
            separator = node
            continue
        k = min(max(round(row * limit / links), 1), limit)
        node = node.copy()
        node[1] += k * new_step - row * step
        groups[k - 1].append(node)
    assert row == links + 1
    for group in groups:
        out.extend(group)
        out.append(separator)
    return np.asarray(out, "<f4"), new_step


def node_rows(src, first, pins, seps):
    """Pinned rows, then nodes up to the given number of 999 separators.

    Records do not always store nodes before their vertex references.
    """
    rows = pins
    while seps:
        if struct.unpack_from(">f", src, first + 16 * rows)[0] == 999:
            seps -= 1
        rows += 1
    return np.frombuffer(src, ">f4", 4 * rows, first).reshape(-1, 4).astype("<f4")


def physics_section(model, template):
    entries = list(model.entries)
    grids = []
    # DOA4 MULTI_CLOTH hair/cloth layers are exported to a .mcl sidecar and
    # simulated natively by recomp-runtime/multi_cloth.c, replacing the old
    # 5-strand kasaa back_hair approximation.
    for i, e in enumerate(entries):
        kind, off, obj, src, tag = e
        if kind == 2 and not grid_fits(src[off + 6], src[off + 7], x360.u32s(src, off + 12, 1)[0]):
            # Larger grids overrun the solver's fixed arrays. The grid's
            # vertices stay rigid on their object.
            model.notes.append("dropped %dx%d grid" % (src[off + 6], src[off + 7]))
            entries[i] = None
        elif kind != 2 and off and tag != 3:
            first = x360.u32s(src, off + 0x50, 1)[0]
            if not (node_rows(src, first, 0, src[off])[:, 0] != 999).any():
                model.notes.append("dropped empty chain")
                entries[i] = None
    for i in range(1, len(entries)):
        # FE alternatives belong to the record before them.
        if entries[i - 1] is None and entries[i] and entries[i][0] == 0xfe:
            entries[i] = None
    entries = [e for e in entries if e is not None]
    chains = [i for i, e in enumerate(entries) if e[0] == 1 and e[1]]
    if sum(e[0] == 1 for e in entries) > MAX_CHAINS:
        # Keep the chains with the most simulated points. A dropped chain's
        # vertices stay rigid on their object; its FE alternatives go too.
        def points(i):
            _, off, _, src, _ = entries[i]
            first, ix = x360.u32s(src, off + 0x50, 2)
            return (ix - first) // 16
        extra = sum(e[0] == 1 for e in entries) - MAX_CHAINS
        drop = set(sorted(chains, key=points)[:extra])
        for i in sorted(drop):
            j = i + 1
            while j < len(entries) and entries[j][0] == 0xfe:
                drop.add(j)
                j += 1
        model.notes.append("dropped %d smallest chains" % extra)
        entries = [e for i, e in enumerate(entries) if i not in drop]
    fringe = []
    def low_copies(fringe, grids):
        maps = list(low_maps(model, fringe, grids))
        if len(maps) > MAX_COPIES:
            # The loader ignores further FA records. Keep the largest maps.
            keep = sorted(sorted(range(len(maps)), key=lambda k: -len(maps[k][2]))[:MAX_COPIES])
            model.notes.append("kept %d of %d low copies" % (MAX_COPIES, len(maps)))
            maps = [maps[k] for k in keep]
        return maps

    maps = low_copies([], [])
    count = len(entries) + min(len(maps) + bool(grids), MAX_COPIES)
    out = bytearray(8 * (count+1))
    struct.pack_into("<I", out, count*8, 0xff)

    def append(data):
        at = len(out)
        out.extend(data)
        return at

    def words(at, count):
        return struct.pack("<%dI" % count, *x360.u32s(src, at, count))

    shift = getattr(model, "shift", None)

    def moved(bone, xyz):
        """Bone-space positions follow the skeleton fit (skeleton4.adapt)."""
        xyz = np.asarray(xyz, float)
        if shift is None or bone >= 0x80 or bone not in model.origins:
            return xyz
        return xyz + shift(bone, xyz.reshape(-1, 3)).reshape(xyz.shape)

    def collider(at):
        bone, shape = src[at], src[at + 1]
        v = np.array(struct.unpack_from(">6f", src, at + 4))
        if shape in (0, 1, 5):
            # Axis-aligned box: x0 x1 y0 y1 z0 z1.
            t = moved(bone, v.reshape(3, 2).mean(1)) - v.reshape(3, 2).mean(1)
            v += np.repeat(t, 2)
        elif shape == 2:
            # Capsule along axis v[0]: two other coordinates, radius, range.
            axis = int(v[0])
            other = [k for k in range(3) if k != axis]
            centre = np.zeros(3)
            centre[other], centre[axis] = v[1:3], v[4:6].mean()
            t = moved(bone, centre) - centre
            v[1:3] += t[other]
            v[4:6] += t[axis]
        elif shape in (3, 4):
            # Sphere x y z r, ellipsoid x y z rx ry rz.
            v[:3] = moved(bone, v[:3])
        elif shape == 7:
            # Tapered capsule along Z: x y r0 r1 z0 z1.
            centre = np.array([v[0], v[1], v[4:6].mean()])
            t = moved(bone, centre) - centre
            v[[0, 1]] += t[:2]
            v[4:6] += t[2]
        return src[at:at + 4] + struct.pack("<6f", *v)

    def colliders(at):
        if not at:
            return 0
        first = len(out)
        while True:
            append(collider(at))
            if src[at + 1] == 0xff:
                return first
            at += 28

    for i, (kind, off, obj, src, tag) in enumerate(entries):
        if not off:
            header, volumes, nodes, offsets = src
            points, refs = append(nodes), append(offsets)
            stop = append(struct.pack("<3I", 0xffffffff, 0, 0))
            binding = append(struct.pack("<HH", 0xfffe, obj))
            record = header + struct.pack("<7I", append(volumes), binding, points, refs, stop, 0, 0)
            struct.pack_into("<II", out, 8 * i, kind, append(record))
            continue
        if tag == 3:
            # Same 28-byte attachment as retail: u16 object, mode, bone,
            # translation and rotation. The FE rows follow their kind 3.
            record = bytearray(struct.pack("<H", obj) + src[off + 2:off + 4] + words(off + 4, 6))
            struct.pack_into("<3f", record, 4, *moved(src[off + 3], struct.unpack_from("<3f", record, 4)))
            record = bytes(record)
            struct.pack_into("<II", out, 8 * i, kind, append(record))
            continue
        if kind != 2:
            collision, _, first, ix, tail = x360.u32s(src, off + 0x48, 5)
            pins, seps = 0, src[off]
        else:
            lengths, widths, angles, first, ix, collision = x360.u32s(src, off + 0x38, 6)
            pins = src[off + 6]
            seps = pins * src[off + 7]
        nodes = node_rows(src, first, pins, 0 if kind == 2 and ix == first + 16 * pins else seps)
        if kind == 2 and len(nodes) == pins:
            # A direct grid binds vertices to the simulated points themselves.
            # DOA2U expects nodes: give each point one zero offset.
            point = np.array([[0, 0, 0, 0], [999, 0, 0, 0]], "<f4")
            nodes = np.vstack([nodes, np.tile(point, (seps, 1))])
            model.notes.append("direct grid %dx%d" % (pins, src[off + 7]))
        # One group of byte offsets per simulated point, excluding the fixed
        # top row and the 999 separators. Bit 0 continues a split UV seam.
        count = np.count_nonzero(nodes[pins:, 0] != 999)
        words_left = np.frombuffer(src, ">u4", offset=ix)
        size = np.flatnonzero((words_left & 1) == 0)[count - 1] + 1
        raw = words_left[:size]
        indices = vertex_indices(model, obj, raw & 0xfffffffe)
        if obj == model.high[1]:
            fringe.extend(indices)
        offsets = (indices * 32 + (raw & 1)).astype("<u4").tobytes()
        groups = iter(indices[(raw & 1) == 0])
        row = 1
        for node in nodes[pins:]:
            if node[0] == 999:
                row += 1
                continue
            index = next(groups)
            if obj in model.local and not np.isclose(model.world[obj][1,1], 1):
                # Hie scales these two ties by 1.2. Recompute the residual
                # from the baked vertex and the solver's unscaled link length.
                step, = struct.unpack_from(">f", src, off + 4)
                node[1] = model.vertices[obj][index, 1] + row * step
        assert next(groups, None) is None
        header = bytearray(src[off:off + 4] + words(off + 4, 17))
        if kind != 2:
            # Chain root in the space of bone header[1].
            struct.pack_into("<3f", header, 0x14, *moved(header[1], struct.unpack_from("<3f", header, 0x14)))
            # DOA4 criAA hair chains ship with damp=0.35, |rest|~0.09, rdec=0.7-0.9,
            # maxd=0.008, which snaps her bob rigid in DOA2U's kind-1 solver.
            if header[1] == 1:
                vel, damp = struct.unpack_from("<2f", header, 0x0c)
                maxd, = struct.unpack_from("<f", header, 0x40)
                if damp < 0.45 and maxd < 0.010:
                    rx, ry, rz = struct.unpack_from("<3f", header, 0x24)
                    rdec, = struct.unpack_from("<f", header, 0x34)
                    struct.pack_into("<2f", header, 0x0c, min(vel * 1.35, 0.65), 0.62)
                    struct.pack_into("<3f", header, 0x24, rx * 0.65, ry * 0.65, rz * 0.65)
                    struct.pack_into("<f", header, 0x34, min(rdec, 0.76))
                    struct.pack_into("<f", header, 0x40, 0.014)
        elif pins:
            # The fixed top row of a grid is in the space of bone src[off + 2].
            nodes[:pins, :3] = moved(src[off + 2], nodes[:pins, :3])
        limit = getattr(model, "max_links", MAX_LINKS)
        if kind != 2 and src[off] > limit:
            assert row == src[off] + 1
            step, = struct.unpack_from("<f", header, 4)
            nodes, step = shorten(nodes, src[off], step, limit)
            model.shortened.append("%d>%d" % (src[off], limit))
            header[0] = limit
            struct.pack_into("<f", header, 4, step)
            row = limit + 1
        points = append(nodes.tobytes())
        refs = append(offsets)
        if kind != 2:
            assert row == header[0] + 1
            stop = append(struct.pack("<3I",0xffffffff,0,0))
            binding = append(struct.pack("<HH", tag, obj))
            record = bytes(header)
            record += struct.pack("<7I", colliders(collision), binding, points, refs, stop, 0, 0)
        else:
            record = bytearray(src[off:off+4] + bytes([obj]) + src[off+6:off+9] + words(off+12, 11))
            if ix != first + 16 * pins and not record[8] & 0x80 and not record[9] & 1:
                # FUN_00050a50 adds node offsets only with flag 0x80 or 0x100.
                # Without either the game puts every group on its grid point.
                record[8] |= 0x80
            record = bytes(record)
            height = src[off+7]
            length_table = append(words(lengths, height)) if lengths else 0
            width_table = append(words(widths, pins+1)) if widths else 0
            angle_table = append(words(angles, height)) if angles else 0
            record += struct.pack("<14I", length_table, width_table, angle_table, points, refs,
                                  colliders(collision), 0, 0, 0, points + 16 * pins, 0, 0, 0, 0)
        record_at = append(record)
        struct.pack_into("<II", out, 8 * i, kind, record_at)
    if grids:
        maps = low_copies(fringe, grids)
    for i, (high, low, refs) in enumerate(maps, len(entries)):
        start = append(refs + b"\xff" * 4)
        at = append(struct.pack("<HHII", 0xffff, high, low, start))
        struct.pack_into("<II", out, 8 * i, 0xfa, at)
    return out


def make_cat(model, template):
    assert u32(template, 0) == 0x20
    section = bytearray(0x40)
    pairs = [(2, 0xffffffff)]

    def add(kind, data):
        pairs.append((len(section), kind))
        section.extend(data)

    def draws(objects, key):
        pairs = sorted(objects.items()) + model.extra[key]
        return b"".join(bytes((1, b, i)) for b, i in pairs) + b"\0"

    add(3, b"\xff" + bytes(79))
    add(6, doa3.apa_block(template, len(section)))
    add(5, b"\xf0" + bytes(model.shadow[b] for b in range(15)) + b"\xfe")
    add(1, draws(model.high, 1))
    add(9, draws(model.low, 9))
    if getattr(model, "skeleton", None):
        add(8, model.skeleton)
    for j, pair in enumerate(pairs):
        struct.pack_into("<2I", section, 8 * j, *pair)
    section += bytes(-len(section) % 4)
    phy = 20 + len(section)
    section += physics_section(model, template)
    morph = 20 + len(section)
    rings = joint_section(model, template)
    sets = morph_sets(model, template)
    room = 0xc0000 - morph - len(rings)
    poses = morph_section(sets)
    if len(poses) > room:
        # Omit unchanged rows and share neutral normals before reducing poses.
        for k, (mesh, vi, values) in enumerate(sets):
            use = np.any(abs(values[:, :, :3]-values[0, :, :3]) > 1e-7, axis=(0,2))
            if use.any():
                sets[k] = (mesh, vi[use], values[:, use])
        poses = morph_section(sets)
    if len(poses) > room:
        model.notes.append("static hand normals")
        sets = [(mesh, vi, values[:,:,:3]) for mesh, vi, values in sets]
        poses = morph_section(sets)
    if len(poses) > room:
        model.notes.append("shared hand in-betweens")
        for k in (0,1):
            values = sets[k][2].copy()
            for dst, chain in pose_tables(template)[0][1].items():
                values[chain] = values[dst]
            sets[k] = (*sets[k][:2], values)
        poses = morph_section(sets)
    # DOA4 hands have about eight times the stock vertices. Leave out hand and
    # face points that barely move before giving up whole hand shapes.
    for threshold in (.0001,.0005,.001,.002):
        if len(poses) <= room:
            break
        for k in (0,1,2,3):
            mesh, vi, values = sets[k]
            moving = np.linalg.norm(values[:,:,:3]-values[0,:,:3],axis=2).max(0) >= threshold
            if moving.any():
                sets[k] = mesh, vi[moving], values[:,moving]
        poses = morph_section(sets)
        if len(poses) <= room:
            model.notes.append("hand and face motion >= %g mm" % (threshold*1000))
    dropped = 0
    while len(poses) > room and drop_hand_pose(sets):
        dropped += 1
        poses = morph_section(sets)
    if dropped:
        model.notes.append("%d hand poses merged" % dropped)
    for threshold in (.0001,.0005,.001,.002,.003,.005,.008,.012):
        if len(poses) <= room:
            break
        for k in (2,3):
            mesh, vi, values = sets[k]
            moving = np.linalg.norm(values-values[0],axis=2).max(0) >= threshold
            if moving.any():
                sets[k] = mesh, vi[moving], values[:,moving]
        poses = morph_section(sets)
        if len(poses) <= room:
            model.notes.append("face motion >= %g mm" % (threshold*1000))
    assert len(poses) <= room, (len(poses), room)
    section += poses
    joints = 20 + len(section)
    return struct.pack("<5I", 0x20, 20, phy, morph, joints) + section + rings


def make_mcl(model):
    """Export DOA4 MULTI_CLOTH layers (and body SPARE_CHUNK colliders) to MCL0 v1."""
    shift = getattr(model, "shift", None)

    def moved(bone, xyz):
        xyz = np.asarray(xyz, float)
        if shift is None or bone >= 0x80 or bone not in model.origins:
            return xyz
        return xyz + shift(bone, xyz.reshape(-1, 3)).reshape(xyz.shape)

    def parse_colliders(buf, base):
        out = []
        if not base:
            return out
        q = base
        seen = set()
        while q not in seen:
            seen.add(q)
            t, bone, nxt, sz = x360.u32s(buf, q, 4)
            fl = x360.u32s(buf, q + 16, 4)
            # fl[1] == 1 is a broad-phase bounding volume, not a push-out collider.
            if fl[1] == 0 and bone < 32 and t in (1, 2, 4, 8):
                f30 = struct.unpack_from(">4f", buf, q + 0x30)
                f40 = struct.unpack_from(">4f", buf, q + 0x40)
                f60 = struct.unpack_from(">4f", buf, q + 0x60) if sz >= 0x70 else (0.0, 0.0, 0.0, 0.0)
                p0 = moved(bone, f30[:3])
                if t == 1:
                    p1 = moved(bone, np.array(f30[:3], float) + np.array(f40[:3], float)) - p0
                    p2 = (0.0, 0.0, 0.0)
                    radius = float(f40[3])
                elif t == 2:
                    p1 = (0.0, 0.0, 0.0)
                    p2 = (0.0, 0.0, 0.0)
                    radius = float(f30[3])
                elif t == 4:
                    p1 = (float(f40[0]), float(f40[1]), float(f40[2]))
                    p2 = (0.0, 0.0, 0.0)
                    radius = 0.0
                else:  # t == 8 OBB
                    p1 = (float(f40[0]), float(f40[1]), float(f40[2]))
                    p2 = (float(f60[0]), float(f60[1]), float(f60[2]))
                    radius = 0.0
                out.append((t, bone, (float(p0[0]), float(p0[1]), float(p0[2])),
                            (float(p1[0]), float(p1[1]), float(p1[2])), p2, radius))
            if not nxt:
                break
            q = base + nxt
        return out

    # Per-outfit body SPARE_CHUNK colliders (e.g. kas00..kas06, lei01..lei12).
    spare = {}
    body_mc, = x360.u32s(model.body_cat, 20, 1)
    if body_mc and model.body_cat[body_mc:body_mc + 11] == b"MULTI_CLOTH":
        sp_off, = x360.u32s(model.body_cat, body_mc + 0x20, 1)
        if sp_off:
            sp = body_mc + sp_off
            scnt, stbl = x360.u32s(model.body_cat, sp + 0x1c, 2)
            if scnt and stbl:
                for off in x360.u32s(model.body_cat, sp + stbl, scnt):
                    e0 = sp + off
                    nm = model.body_cat[e0 + 0x40:e0 + 0x60].split(b"\0")[0].decode("ascii", "replace").lower()
                    key = nm[5:] if nm.startswith("hair_") else nm
                    col_rel, = x360.u32s(model.body_cat, e0 + 0x28, 1)
                    if col_rel:
                        spare[key] = parse_colliders(model.body_cat, e0 + col_rel)

    layers = []
    for cat, base in model.cats:
        mc, = x360.u32s(cat, 20, 1)
        if not mc or cat[mc:mc + 11] != b"MULTI_CLOTH":
            continue
        cnt, tbl = x360.u32s(cat, mc + 24, 2)
        if not cnt or not tbl:
            continue
        is_head = (cat is model.head_cat)
        for off in x360.u32s(cat, mc + tbl, cnt):
            cl = cat[mc + off:]
            cw = x360.u32s(cl, 24, 16)
            g, fx, wr, th, col_off, p9 = cw[3], cw[5], cw[6], cw[7], cw[8], cw[9]
            name = cl[p9:p9 + 24].split(b"\0")[0].decode("ascii", "replace")
            raw_substeps, = x360.u32s(cl, p9 + 0x40, 1)
            raw_grav, = struct.unpack_from(">f", cl, p9 + 0x44)

            gw = x360.u32s(cl, g + 24, 10)
            pt_start, n_nodes, tri_start, n_tris = gw[2], gw[3], gw[4], gw[5]

            # GRID_WRITE linked list -> (obj, node, vb_offset | flip_bit).
            # nxt is relative to the first GRID_WRITE block (wr); flag=1 flips the
            # vertex normal for the back face of double-sided cloth sashes.
            writes = []
            wpos = wr
            seen_w = set()
            while wpos and wpos not in seen_w:
                seen_w.add(wpos)
                obj_rel, start, size, used, nxt, wflag = x360.u32s(cl, wpos + 24, 6)
                if used:
                    obj = base + obj_rel
                    cur_node = None
                    node_ids, raw_offs = [], []
                    p = wpos + start
                    left = used
                    while left > 0:
                        w, = x360.u32s(cl, p, 1)
                        p += 4
                        if w & 0x80000000:
                            cur_node = w & 0x7fffffff
                        else:
                            assert cur_node is not None and cur_node < n_nodes
                            node_ids.append(cur_node)
                            raw_offs.append(w)
                            left -= 1
                    idxs = vertex_indices(model, obj, np.array(raw_offs, dtype=np.uint32)).astype(np.int64)
                    flip_bit = 0x80000000 if (wflag & 1) else 0
                    for ni, vi in zip(node_ids, idxs):
                        writes.append((obj, int(ni), (int(vi) * 32) | flip_bit))
                wpos = (wr + nxt) if nxt else 0
            if not writes:
                continue

            target_bone = model.bone[writes[0][0]]
            assert target_bone < 32

            # GRID_DATA points + deduplicated spring edges.
            rest = np.zeros((n_nodes, 3), float)
            is_free = np.zeros(n_nodes, np.uint32)
            edge_map = {}
            for i in range(n_nodes):
                po = g + pt_start + i * 48
                rest[i] = struct.unpack_from(">3f", cl, po)
                ecnt, eoff = x360.u32s(cl, po + 0x10, 2)
                is_free[i] = 1 if x360.u32s(cl, po + 0x28, 1)[0] else 0
                for j in range(ecnt):
                    nbr_off, _, ekind, _ = struct.unpack_from(">IfII", cl, g + eoff + j * 16)
                    assert (nbr_off - pt_start) % 48 == 0
                    nb = (nbr_off - pt_start) // 48
                    if nb == i or nb >= n_nodes:
                        continue
                    key = (i, nb) if i < nb else (nb, i)
                    ek = int(ekind) if ekind in (1, 2, 3) else 1
                    if key not in edge_map or ek < edge_map[key]:
                        edge_map[key] = ek

            rest = moved(target_bone, rest)

            # Verify shifted rest positions match the adapted XPR vertex buffer.
            max_err = 0.0
            for obj, ni, vb_off in writes:
                if model.bone[obj] == target_bone:
                    err = float(np.linalg.norm(rest[ni] - model.vertices[obj][(vb_off & 0x7fffffff) // 32, :3]))
                    if err > max_err:
                        max_err = err
            assert max_err < 2e-4, (model.name, name, max_err)

            edges = []
            for (a, b), ek in sorted(edge_map.items()):
                rlen = float(np.linalg.norm(rest[b] - rest[a]))
                if rlen > 1e-6:
                    edges.append((a, b, ek, rlen))

            # FIX_GRID bone-pinned nodes.
            pins = []
            if fx:
                f_start, f_cnt = x360.u32s(cl, fx + 24, 2)
                for i in range(f_cnt):
                    fo = fx + f_start + i * 32
                    lpos = struct.unpack_from(">3f", cl, fo)
                    pbone, pt_off = x360.u32s(cl, fo + 16, 2)
                    assert pbone < 32 and (pt_off - pt_start) % 48 == 0
                    ni = (pt_off - pt_start) // 48
                    assert ni < n_nodes
                    is_free[ni] = 0
                    lpos_m = moved(pbone, lpos)
                    pins.append((ni, int(pbone), float(lpos_m[0]), float(lpos_m[1]), float(lpos_m[2])))

            # THREAD_DATA root-to-tip tether links.
            thread_links = []
            if th:
                t_off, nthreads = x360.u32s(cl, th + 24, 2)
                for i in range(nthreads):
                    us = x360.u32s(cl, th + t_off + i * 24, 6)
                    tstart, tlen = us[2], us[3]
                    nodes = []
                    for j in range(tlen):
                        pt_off, = x360.u32s(cl, th + tstart + j * 12, 1)
                        assert (pt_off - pt_start) % 48 == 0
                        nodes.append((pt_off - pt_start) // 48)
                    for a, b in zip(nodes[:-1], nodes[1:]):
                        rlen = float(np.linalg.norm(rest[b] - rest[a]))
                        if rlen > 1e-6:
                            thread_links.append((a, b, rlen))

            # GRID_DATA smooth normal triangles.
            tris = []
            for i in range(n_tris):
                _, oa, ob, oc = x360.u32s(cl, g + tri_start + i * 16, 4)
                ia = (oa - pt_start) // 48
                ib = (ob - pt_start) // 48
                ic = (oc - pt_start) // 48
                if ia < n_nodes and ib < n_nodes and ic < n_nodes:
                    tris.append((ia, ib, ic))

            # Layer colliders + matching body SPARE_CHUNK colliders.
            colliders = parse_colliders(cl, col_off)
            if is_head and spare:
                lname = name.lower()
                for skey, scols in spare.items():
                    if lname.endswith(skey):
                        colliders.extend(scols)
                        break

            # Scale DOA4 per-step gravity to 60 Hz Verlet (hair ~-0.0031, skirt ~-0.0062).
            grav = max(-0.007, min(-0.0015, float(raw_grav) * 0.25))
            substeps = max(1, min(4, int(raw_substeps) if raw_substeps else 1))

            buf = bytearray()
            buf += struct.pack(
                "<BBH7I6f",
                target_bone, substeps, 0,
                n_nodes, len(pins), len(edges), len(thread_links), len(tris), len(writes), len(colliders),
                grav, 0.88, 0.95, 0.50, 0.20, 0.25,
            )
            for i in range(n_nodes):
                buf += struct.pack("<3fI", float(rest[i, 0]), float(rest[i, 1]), float(rest[i, 2]), int(is_free[i]))
            for ni, pbone, lx, ly, lz in pins:
                buf += struct.pack("<2H3f", ni, pbone, lx, ly, lz)
            for a, b, ek, rlen in edges:
                buf += struct.pack("<4Hf", a, b, ek, 0, rlen)
            for a, b, rlen in thread_links:
                buf += struct.pack("<2Hf", a, b, rlen)
            for ia, ib, ic in tris:
                buf += struct.pack("<4H", ia, ib, ic, 0)
            for obj, ni, vb_off in writes:
                buf += struct.pack("<2HI", obj, ni, vb_off)
            for ct, cbone, p0, p1, p2, rad in colliders:
                buf += struct.pack("<4B10f", ct, cbone, 0, 0, *p0, *p1, *p2, rad)
            layers.append(bytes(buf))

    if not layers:
        return b""
    assert len(layers) <= 16
    return struct.pack("<4s3I", b"MCL0", 1, len(layers), 0) + b"".join(layers)



# ---- Stock skeleton measurement & adaptation --------------------------------

def stock_eyes(host):
    """bone -> (offset from head in model units, residual) for stock `host`."""
    doa3.require_numpy()
    x, y, z = MEASURED_EYES[host]
    return {17: (np.array([x, y, z]), 0.0), 21: (np.array([-x, y, z]), 0.0)}


def measure_stock_offsets(cat, xpr):
    """Yield (bone, xyz) joint offsets measured from one decrypted DOA2U costume."""
    doa3.require_numpy()
    objects = parse_xpr(xpr)[3]
    for r, fb, ib, mesh, a, b in doa3.read_joints(cat):
        if r == u32(cat, 16) + 1 or a not in PARENT:
            continue
        if b != WRIST.get(a, PARENT[a]):
            continue
        if not np.allclose(doa3.joint_rotation(cat, fb), np.eye(3)):
            raise ValueError(f"non-identity stock joint rotation on ({a}, {b})")
        vn, vo = objects[mesh].slots[0][:2]
        v = np.frombuffer(xpr, "<f4", vn * 8, vo).reshape(-1, 8)
        rows = np.frombuffer(cat, "<f4", (ib - fb) // 4, fb).reshape(-1, 4)
        row, full, partial = 10, [], []
        p = ib
        while 0 < u32(cat, p) <= 16:
            w = u32(cat, p) / 16
            p += 4
            while u32(cat, p) != 0xFFFFFFFF:
                idx = u32(cat, p) // 32
                while u32(cat, p) != 0xFFFFFFFF:
                    p += 4
                p += 4
                diff = rows[row, :3] - v[idx, :3]
                if w == 1:
                    full.append(diff)
                else:
                    partial.append((diff + (1 - w) * rows[6, :3] + w * rows[7, :3]) / w)
                row += 2
            p += 4
        if full or partial:
            yield a, np.median(full or partial, axis=0).astype(float)


def load_stock_host_data(disc_dir, hosts):
    """Read stock `<host>00.cat` templates and full 14-joint offsets from DOA2/datahdd2.afs."""
    doa3.require_numpy()
    from pathlib import Path

    hdd2 = Path(disc_dir) / "DOA2" / "datahdd2.afs"
    if not hdd2.is_file():
        raise FileNotFoundError(f"{hdd2} not found; build the DOA2U game first")
    templates = {}
    offsets = {}
    with AfsReader.open_file(hdd2) as afs:
        for host in sorted(set(hosts)):
            host_offsets = {}
            for num in range(25):
                cat_name = f"{host}{num:02d}.cat"
                xpr_name = f"{host}{num:02d}.xpr"
                if afs.find(cat_name) is None or afs.find(xpr_name) is None:
                    continue
                cat_bytes = decrypt_doa2u(cat_name, afs.read_named(cat_name))
                xpr_bytes = decrypt_doa2u(xpr_name, afs.read_named(xpr_name))
                if num == 0:
                    templates[host] = cat_bytes
                for bone, xyz in measure_stock_offsets(cat_bytes, xpr_bytes):
                    host_offsets.setdefault(bone, xyz)
                if host in templates and host_offsets.keys() == PARENT.keys():
                    break
            if host not in templates:
                raise KeyError(f"{host}00.cat not found in {hdd2}")
            if host_offsets.keys() != PARENT.keys():
                missing = sorted(set(PARENT) - set(host_offsets))
                raise ValueError(f"stock {host} missing joint offsets for bones {missing}")
            offsets[host] = host_offsets
    return templates, offsets


def compare_skeleton(model, target_offsets):
    return {a: target_offsets[a] - (model.origins[a] - model.origins[b]) for a, b in PARENT.items()}


def _head_lift(host, old):
    eyes = stock_eyes(host)
    if any(b not in old or eyes.get(b) is None or eyes[b][1] > EYE_RESIDUAL for b in (17, 21)):
        return np.zeros(3), {}
    stock_mid = (eyes[17][0] + eyes[21][0]) / 2
    doa4_mid = (old[17] + old[21]) / 2 - old[1]
    lift = stock_mid - doa4_mid
    lift[0] = 0
    return lift, {b: eyes[b][0] for b in (17, 21)}


def adapt_skeleton(model, host, target_offsets):
    """Stretch each DOA4 limb onto the host fighter's stock DOA2U joint offsets."""
    doa3.require_numpy()
    errors = compare_skeleton(model, target_offsets)
    model.delta_mm = max(np.linalg.norm(d) * 1000 for d in errors.values())
    model.shift = None
    if model.delta_mm < 0.1:
        return
    old = model.origins.copy()
    new = {2: old[2]}

    def origin(a):
        if a not in new:
            new[a] = origin(PARENT[a]) + target_offsets[a]
        return new[a]

    for a in PARENT:
        origin(a)
    lift, eyes = _head_lift(host, old)
    model.head_lift_mm = lift * 1000
    for a, parent in ((17, 1), (21, 1), (24, 4), (25, 10)):
        if a in old:
            new[a] = new[parent] + (eyes[a] if a in eyes else old[a] - old[parent])
    neck = errors[1] + lift
    ends = {4: 5, 8: 4, 10: 11, 14: 10, 6: 7, 7: 3, 12: 13, 13: 9, 24: 5, 25: 11}

    def shift(a, xyz):
        xyz = np.atleast_2d(xyz)
        if a in ends:
            child = ends[a]
            axis = old[child] - old[a]
            t = np.clip(xyz @ axis / (axis @ axis), 0, 1)
            return t[:, None] * errors[child]
        if a == 0:
            y = np.clip(xyz[:, 1] / (old[1] - old[0])[1], 0, 1)
            arm = np.where(xyz[:, 0:1] > 0, errors[8], errors[14])
            f = np.clip(abs(xyz[:, 0]) / abs(old[8][0]), 0, 1)
            return y[:, None] * (neck + f[:, None] * (arm - neck))
        if a == 2:
            thigh = np.where(xyz[:, 0:1] > 0, errors[6], errors[12])
            w = np.clip(xyz[:, 1] / old[0][1], 0, 1)
            return thigh + w[:, None] * (errors[0] - thigh)
        if a == 1:
            return np.broadcast_to(lift, xyz.shape).copy()
        if a in (17, 21):
            return np.broadcast_to(old[a] - old[1] + lift - (new[a] - new[1]), xyz.shape).copy()
        return np.zeros_like(xyz)

    joints = {i: a for a, i in model.joint.items()}
    for i, a in model.bone.items():
        if i in model.local or a not in new:
            continue
        v = model.vertices[i][:, :3]
        dif = shift(a, v)
        if i in joints:
            b = PARENT[a]
            w = quantize(model.mesh[i].weights)[:, None] / 16
            dif = (1 - w) * dif + w * (shift(b, v + old[a] - old[b]) - errors[a])
        model.vertices[i][:, :3] = v + dif.astype(np.float32)
    model.origins = new
    model.shift = shift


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
        pixels = np.frombuffer(raw, "u1").reshape(-1, 4, 4)
        raw = np.rint(pixels.mean(axis=1)).astype("u1").tobytes()
    else:
        from PIL import Image

        img = Image.frombytes("RGBA", (w, h), raw, "bcn", (1 if fmt == 12 else 3,))
        buf = io.BytesIO()
        img.resize((w // 2, h // 2), Image.Resampling.LANCZOS).save(
            buf, "DDS", pixel_format="DXT1" if fmt == 12 else "DXT5"
        )
        raw = buf.getvalue()[128:]
    if len(raw) != texture_bytes(fmt, w // 2, h // 2):
        raise ValueError("halved texture byte size mismatch")
    return fmt, w // 2, h // 2, raw


def fit_textures(model):
    """Downscale the largest textures only when a costume exceeds the 8 MiB data block."""
    def total_data():
        total = sum(v.nbytes for v in model.vertices)
        for t in model.textures.values():
            total += (-total % 128) + len(t[3])
        return total

    while total_data() > XPR_DATA_LIMIT:
        k = max(model.textures, key=lambda key: len(model.textures[key][3]))
        fmt, w, h, raw = model.textures[k]
        model.reduced.append(f"{'BH'[k[0]]}{k[1]} {w}x{h} to {w // 2}x{h // 2}")
        model.textures[k] = _halve_texture((fmt, w, h, raw))


def verify_converted(model, template, xpr, cat):
    """Run full container, vertex, texture, triangle, APV, joint, and physics checks."""
    doa3.require_numpy()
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
    for k, ((mesh, flip, vi, ps, ni, ns), ref) in enumerate(zip(doa3.apv_sets(cat), doa3.apv_sets(template), strict=True)):
        if bool(flip) != (k == 1):
            raise ValueError(f"APV set {k} mirror flag {flip} violates DOA2U convention")
        if len(ps) != len(ref[3]) or not np.isfinite(ps).all():
            raise ValueError(f"APV set {k} shape count or finiteness invalid")
        if not np.allclose(ps[0] * ([-1, 1, 1] if flip else 1), model.vertices[mesh][vi, :3], atol=2e-5):
            raise ValueError(f"APV set {k} rest pose mismatch")
        if len(ni) and (max(ni) >= len(model.vertices[mesh]) or not np.isfinite(ns).all()):
            raise ValueError(f"APV set {k} normals invalid")
    for _r, fb, ib, obj, a, _b in doa3.read_joints(cat):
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


def convert_doa4_costume(name, body_tpr, body_cat, head_tpr, head_cat, host, template_cat, stock_offsets):
    """Convert one DOA4 costume into verified (xpr, cat, mcl, info) outputs."""
    doa3.require_numpy()
    body = x360.Xpr2.from_bytes(name, body_tpr)
    head = x360.Xpr2.from_bytes(f"{name[:3]}aa", head_tpr) if head_tpr is not None else None
    model = Costume(body, body_cat, head, head_cat)
    adapt_skeleton(model, host, stock_offsets)
    err_after = max(np.linalg.norm(v) for v in compare_skeleton(model, stock_offsets).values())
    if err_after >= 0.000101:
        raise ValueError(f"skeleton adaptation residual {err_after:.6f} exceeds 0.1 mm")
    fit_textures(model)
    xpr = make_xpr(model)[0]
    base_notes = list(model.notes)
    while True:
        model.notes, model.shortened = list(base_notes), []
        cat = make_cat(model, template_cat)
        if physics_pool_bytes(cat) <= PHYSICS_POOL_LIMIT:
            break
        next_limit = getattr(model, "max_links", MAX_CHAIN_LINKS) - 1
        if next_limit < 2:
            raise ValueError(f"physics pool {physics_pool_bytes(cat)} still exceeds {PHYSICS_POOL_LIMIT}")
        model.max_links = next_limit
    if model.shortened:
        model.notes.append("chains " + " ".join(sorted(set(model.shortened))))
    verify_converted(model, template_cat, xpr, cat)
    mcl = make_mcl(model)
    info = {
        "name": name,
        "host": host,
        "xpr": len(xpr),
        "cat": len(cat),
        "header": u32(xpr, 8),
        "mcl": len(mcl),
        "delta_mm": round(float(getattr(model, "delta_mm", 0.0)), 2),
        "reduced": model.reduced,
        "notes": model.notes,
    }
    return xpr, cat, mcl, info
