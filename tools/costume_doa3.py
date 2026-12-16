# SPDX-License-Identifier: GPL-3.0-or-later
"""Convert a Dead or Alive 3 costume (compact MDL .xpr + v1 .cat) to DOA2U layout.

DOA2U uses regular MDL .xpr containers and 0x20 .cat files. A decrypted stock
DOA2U costume of the same host fighter supplies the 'apa' pose-to-shape block,
shape numbering, eye-bone alignment target, and fallback face shapes.
"""
import contextlib
import io
import struct
from types import SimpleNamespace

try:
    import numpy as np
except ImportError:
    np = None

from costume_format import (
    CAT_LIMIT,
    XPR_DATA_LIMIT,
    XPR_SLOT_LIMIT,
    check_physics_limits,
    f32s,
    parse_xpr,
    plain_doa3_cat,
    pose_tables,
    u32,
    xpr_resources,
)

HIGH = 0xFE
EYES = 0xFD
FOREARM2 = 0xFB
LOW = 0xF9
SHADOW = 0xF8
EXTRA = 0xF7
EYE_BONES = (17, 21)
# DOA3 numbers the second forearm segments 19/20; DOA2U lists them as 0x80/0x81 and
# names their frames 24/25 in the wrist joints.
FOREARM2_LIST = {19: 0x80, 20: 0x81}
FOREARM2_JOINT = {19: 24, 20: 25}
FOREARM_OF = {19: 4, 20: 10}

# Fixed DOA3 bone-to-character rotations (bone frame -> character frame).
_CANONICAL_TUPLES = {
    0: ((1.0, 0.0, 0.0), (0.0, 1.0, 0.0), (0.0, 0.0, 1.0)),
    1: ((1.0, 0.0, 0.0), (0.0, 1.0, 0.0), (0.0, 0.0, 1.0)),
    2: ((1.0, 0.0, 0.0), (0.0, 1.0, 0.0), (0.0, 0.0, 1.0)),
    3: ((1.0, 0.0, 0.0), (0.0, 1.0, 0.0), (0.0, 0.0, 1.0)),
    4: ((0.0, 0.0, -1.0), (0.0, 1.0, 0.0), (1.0, 0.0, 0.0)),
    5: ((1.0, 0.0, 0.0), (0.0, 1.0, 0.0), (0.0, 0.0, 1.0)),
    6: ((0.0, -1.0, 0.0), (0.0, 0.0, -1.0), (1.0, 0.0, 0.0)),
    7: ((0.0, -1.0, 0.0), (0.0, 0.0, 1.0), (-1.0, 0.0, 0.0)),
    8: ((0.0, 0.0, 1.0), (0.0, 1.0, 0.0), (-1.0, 0.0, 0.0)),
    9: ((1.0, 0.0, 0.0), (0.0, 1.0, 0.0), (0.0, 0.0, 1.0)),
    10: ((0.0, 0.0, 1.0), (0.0, 1.0, 0.0), (-1.0, 0.0, 0.0)),
    11: ((1.0, 0.0, 0.0), (0.0, 1.0, 0.0), (0.0, 0.0, 1.0)),
    12: ((0.0, 1.0, 0.0), (0.0, 0.0, -1.0), (-1.0, 0.0, 0.0)),
    13: ((0.0, 1.0, 0.0), (0.0, 0.0, 1.0), (1.0, 0.0, 0.0)),
    14: ((0.0, 0.0, -1.0), (0.0, 1.0, 0.0), (1.0, 0.0, 0.0)),
}
_CANONICAL_CACHE = None


def require_numpy():
    if np is None:
        raise ImportError("numpy is required to convert costumes; install it with: pip install numpy")
    return np


def _canonical_w():
    global _CANONICAL_CACHE
    require_numpy()
    if _CANONICAL_CACHE is None:
        _CANONICAL_CACHE = {b: np.array(m, dtype=np.float64) for b, m in _CANONICAL_TUPLES.items()}
    return _CANONICAL_CACHE


def lnk_entries(cat):
    """DOA3 shape sets: {entry: (vertex index groups, [rest absolute, delta per shape...])}."""
    require_numpy()
    c = u32(cat, 12)
    if cat[c:c + 3] != b"LNK":
        return {}
    b0 = c + u32(cat, c + 16)
    out = {}
    for e in range(u32(cat, b0)):
        o = struct.unpack_from("<i", cat, b0 + 4 + 4 * e)[0]
        if o < 0:
            continue
        p = b0 + o
        n = u32(cat, p)
        co = [u32(cat, p + 4 + 4 * i) for i in range(n + 2)]
        w = np.frombuffer(cat, "<u2", (co[1] - co[0]) // 2, p + co[0])
        groups = []
        i = 0
        while w[i]:
            groups.append(w[i + 1:i + 1 + w[i]].astype(int))
            i += 1 + w[i]
        chunks = [
            np.frombuffer(cat, "<i2", len(groups) * 3, p + co[k]).reshape(-1, 3).astype(float)
            for k in range(1, n + 2)
        ]
        out[e] = (groups, chunks)
    return out


def lnk_tables(cat):
    """DOA3 pose tables: [eyes, mouth, right hand {key: [shapes]}, left hand]."""
    c = u32(cat, 12)
    b1 = c + u32(cat, c + 20)
    n = u32(cat, b1)
    offs = [u32(cat, b1 + 4 + 4 * i) for i in range(n)]
    out = []
    for t in offs[:2]:
        q = b1 + t
        nk = u32(cat, q + 4)
        vals = struct.unpack_from(f"<{nk}i", cat, q + 8)
        out.append({k: v for k, v in enumerate(vals) if v >= 0})
    for t in offs[2:4]:
        q = b1 + t
        nk = u32(cat, q + 4)
        keys = {}
        for k in range(nk):
            cnt, off = struct.unpack_from("<II", cat, q + 8 + 8 * k)
            if cnt:
                keys[k] = list(struct.unpack_from(f"<{cnt}I", cat, q + off))
        out.append(keys)
    return out


def apv_sets(cat):
    """DOA2U shape sets: [(mesh, mirrored, pos_idx, [pos...], nrm_idx, [nrm...])]."""
    require_numpy()
    m = u32(cat, 12)
    if cat[m:m + 3] != b"apv":
        return []
    out = []
    for k in range(u32(cat, m + 4)):
        s = m + u32(cat, m + 8 + 4 * k)
        nshapes, mesh, npos, nnrm, table, plist, nlist = struct.unpack_from("<7I", cat, s)
        pidx = np.frombuffer(cat, "<u4", npos, m + plist) // 32
        nidx = (np.frombuffer(cat, "<u4", nnrm, m + nlist) - 12) // 32 if nnrm else np.zeros(0, int)
        pos, nrm = [], []
        for j in range(nshapes):
            po, no = struct.unpack_from("<II", cat, m + table + 8 * j)
            pos.append(np.frombuffer(cat, "<f4", npos * 3, m + po).reshape(-1, 3))
            nrm.append(np.frombuffer(cat, "<f4", nnrm * 3, m + no).reshape(-1, 3) if nnrm else None)
        out.append((mesh & 0x7FFFFFFF, mesh >> 31, pidx, pos, nidx, nrm))
    return out


def cat_section_end(cat, start):
    """End of a DOA3 .cat section: the next section offset above `start`, or EOF."""
    offs = [u32(cat, 4 * i) for i in range(1, 5)] + [len(cat)]
    return min(o for o in offs if o > start)


def forearm2_bone(a, b):
    """Some DOA3 files swap 19/20 on wrist joints (5,20)/(11,19). The hand pins the side."""
    if a == 5 and b in (19, 20):
        return 4, 24
    if a == 11 and b in (19, 20):
        return 10, 25
    if b in FOREARM_OF:
        return FOREARM_OF[b], FOREARM2_JOINT[b]
    return b, b


def read_lists(cat):
    """marker -> [OBJ] from a DOA3 .cat's section A."""
    a = u32(cat, 4)
    q = a + u32(cat, a + 8)
    groups, cur = {}, None
    while cat[q] != 0xFF:
        b = cat[q]
        q += 1
        if b >= 0xE0:
            cur = groups.setdefault(b, [])
        elif cur is not None:
            cur.append(b)
    return groups


def read_material_colors(cat):
    """(OBJ, material) -> the 17 colour floats a DOA3 .cat gives that material in place of the
    mesh file's own; section A's header lists (tag, offset) pairs ending in 0, with tag 3 for
    the material table."""
    a = u32(cat, 4)
    end = cat_section_end(cat, a)
    # Walk the header directory words starting at a + 12 until the 0 terminator.
    # Most files have (tag, off) pairs; a few carry an extra small word beside (3, off).
    mat_off, stop = None, end
    p = a + 12
    words = []
    while p < end and u32(cat, p) != 0:
        words.append(u32(cat, p))
        p += 4
    for i, w in enumerate(words):
        if w == 3 and i + 1 < len(words) and 0x14 <= words[i + 1] < end - a:
            mat_off = words[i + 1]
        elif w == 4 and i + 1 < len(words) and 0x14 <= words[i + 1] < end - a:
            stop = min(stop, a + words[i + 1])
    if mat_off is None:
        # Some files (e.g. baya0/baya1) put (3, 0) in the header and still place the
        # material table right after the 0xFF list terminator.
        if 3 not in words:
            return {}
        q = a + u32(cat, a + 8)
        while q < stop and cat[q] != 0xFF:
            q += 1
        q = (q + 4) & ~3
    else:
        q = a + mat_off
    out = {}
    while q < stop and cat[q] != 0xFF:
        _kind, obj, mat, _flag = struct.unpack_from("<4H", cat, q)
        if _kind not in (1, 3) or q + 0x4C > stop:
            raise ValueError("invalid material record")
        out[(obj, mat)] = f32s(cat, q + 8, 17)
        q += 0x4C
    return out


def read_joints(cat):
    """[(record offset, float block offset, index block offset, obj, a, b)] of section D, file offsets."""
    d = u32(cat, 16)
    out, q = [], d
    while u32(cat, q):
        r = d + u32(cat, q)
        q += 4
        out.append((r, d + u32(cat, r + 4), d + u32(cat, r), cat[r + 8], cat[r + 9], cat[r + 10]))
    return out


def joint_rotation(cat, fb):
    rows = np.frombuffer(cat, "<f4", 24, fb).reshape(6, 4)[:, :3].astype(np.float64)
    return rows[1::2]


def bind_rotations(cat):
    """bone -> 3x3 (bone frame -> character frame). DOA3 stores each limb turned along its own
    axis; the joints' frame matrices chain the turns from the hips, which are not turned."""
    W = {2: np.eye(3)}
    joints = [(r, fb, ib, obj, a, b) for r, fb, ib, obj, a, b in read_joints(cat) if fb < ib]
    for _ in range(len(joints) + 1):
        for _r, fb, _ib, _obj, a, b in joints:
            R = joint_rotation(cat, fb)
            for seg, arm in FOREARM_OF.items():
                if arm in W:
                    W.setdefault(seg, W[arm])
            aa = FOREARM_OF.get(a, a)
            bb, _ = forearm2_bone(a, b)
            if bb in W and aa not in W:
                W[aa] = W[bb] @ R.T
            elif aa in W and bb not in W:
                W[bb] = W[aa] @ R
    # Retail/mod DOA3 files may omit neck, wrist, ankle, shoulder or elbow joints.
    # Fall back to DOA3's fixed bone orientations for any bone not reached by a joint.
    for b, M in _canonical_w().items():
        W.setdefault(b, M)
    for eye in EYE_BONES:
        W[eye] = W[1]
    for seg, arm in FOREARM_OF.items():
        W.setdefault(seg, W[arm])
    return W


def object_frames(cat, nobj):
    """OBJ -> rotation to apply to its vertices (identity when absent)."""
    groups = read_lists(cat)
    W = bind_rotations(cat)
    turned = {b for b, M in W.items() if not np.allclose(M, np.eye(3))}
    frames = {}
    for marker, bones in ((HIGH, range(15)), (LOW, range(15)), (SHADOW, range(15)), (EYES, EYE_BONES), (FOREARM2, (19, 20))):
        for obj, bone in zip(groups.get(marker, ()), bones):
            frames[obj] = W[bone]
    for _r, fb, ib, obj, a, _b in read_joints(cat):
        if fb < ib:
            frames[obj] = W[FOREARM_OF.get(a, a)]
    b_start = u32(cat, 8)
    if b_start and b_start < len(cat):
        phys = cat[b_start:cat_section_end(cat, b_start)]
        q, prev = 0, None
        while q + 8 <= len(phys) and u32(phys, q) != 0xFF:
            kind, off = u32(phys, q), u32(phys, q + 4)
            q += 8
            ek = prev if kind == 0xFE else kind
            if kind != 0xFE:
                prev = kind
            if ek == 3 and off + 4 <= len(phys) and phys[off + 3] in turned:
                obj = struct.unpack_from("<H", phys, off)[0]
                frames.setdefault(obj, W[phys[off + 3]])
    return frames, W, groups


def opaque_alpha_textures(src):
    """Indices of DXT5 textures whose alpha never drops below 200. DOA3 flags a material as
    alpha by its texture's format; DOA2U would blend it after the eyes, so a face with such a
    texture has to be an ordinary opaque material."""
    out, hdr, index = set(), u32(src, 8), -1
    for kind, p, _size in xpr_resources(src)[0]:
        if kind != 4:
            continue
        index += 1
        fmt = u32(src, p + 12)
        if (fmt >> 8) & 0xFF != 0xF:
            continue
        n = (1 << ((fmt >> 20) & 0xF)) * (1 << ((fmt >> 24) & 0xF)) // 16
        b = np.frombuffer(src, np.uint8, n * 16, hdr + u32(src, p + 4)).reshape(n, 16).astype(np.int64)
        a0, a1 = b[:, 0], b[:, 1]
        bits = sum(b[:, 2 + k] << (8 * k) for k in range(6))
        used = np.stack([(bits >> (3 * i)) & 7 for i in range(16)], axis=1)
        # with a0 <= a1 the block also has codes 6 and 7 for alpha 0 and 255; only 6 is transparent
        if np.minimum(a0, a1).min() >= 200 and not ((a0 <= a1)[:, None] & (used == 6)).any():
            out.add(index)
    return out


def rgba8(color):
    return sum(int(max(0.0, min(1.0, c)) * 255.0 + 0.5) << (8 * i) for i, c in enumerate(color))


def strip_sign(v, idx):
    """+1 when a strip's triangles, read in strip order, face along the stored normals, -1 against, 0 unclear."""
    idx = np.asarray(idx)
    a, b, c = idx[:-2], idx[1:-1], idx[2:]
    g = np.cross(v[b, :3] - v[a, :3], v[c, :3] - v[a, :3])
    g[1::2] *= -1
    s = (g * (v[a, 3:6] + v[b, 3:6] + v[c, 3:6])).sum(1)
    total = np.abs(s).sum()
    return 0 if total == 0 or abs(s.sum()) < 0.5 * total else int(np.sign(s.sum()))


def material_strip(v, ind, strips, end):
    """One stitched strip for a material, every triangle wound the way DOA2U culls (along the normals).
    DOA3 stores strips of both windings in one material; an odd one gets its first index doubled.
    `end` is where the next material's indices start."""
    out, sign = [], -1
    for (_bytes, start, count, _cull), stop in zip(strips, [s[1] for s in strips[1:]] + [end]):
        if count == 0 or count >= 0x10000:
            continue
        # 0, 2 or 3 stitch indices lead a strip, so it is found from where the next one starts
        if stop - count - 2 < start:
            raise ValueError("strip at %d overruns the next" % start)
        seq = [int(i) for i in ind[stop - count - 2:stop]]
        sign = strip_sign(v, seq) or sign
        if sign < 0:
            seq.insert(0, seq[0])
        if out:
            out += [out[-1], seq[0]]
            if len(out) % 2:
                out.append(seq[0])
        out += seq
    return out


def convert_xpr(src, frames, colors_of):
    res, mdl, mdlsize, objs = parse_xpr(src)
    if not all(ob.compact for ob in objs):
        raise ValueError("not a compact (DOA3) model")
    out_data = bytearray(src)
    header = u32(src, 8)
    nobj = len(objs)
    solid = opaque_alpha_textures(src)
    table_end = 0x28 + 4 * nobj
    first = objs[0].off
    blob = bytearray(src[:first])  # header, MDL head, offset table, whatever sits before the first OBJ
    struct.pack_into("<I", blob, mdl + 12, 0)
    new_offsets, fix_vo = [], []
    for ob in objs:
        vn, vo, inum, io = ob.slots[0]
        if any(s[0] for s in ob.slots[1:]):
            raise ValueError("OBJ %d uses another vertex slot" % ob.index)
        R = frames.get(ob.index)
        if R is not None and not np.allclose(R, np.eye(3)):
            v = np.frombuffer(out_data, "<f4", vn * 8, vo).reshape(vn, 8).copy()
            v[:, 0:3] = v[:, 0:3] @ R.T.astype(np.float32)
            v[:, 3:6] = v[:, 3:6] @ R.T.astype(np.float32)
            out_data[vo:vo + vn * 32] = v.tobytes()

        def turned(bound):
            c = np.array(bound[:3]) if R is None else R @ np.array(bound[:3])
            return struct.pack("<4f", *c, bound[3])

        source = np.frombuffer(src, "<f4", vn * 8, vo).reshape(vn, 8)
        ind = np.frombuffer(src, "<u2", inum, io)
        mats, indices = bytearray(), []
        for k, m in enumerate(ob.mats):
            if m.slot != 0:
                raise ValueError("OBJ %d material on slot %d" % (ob.index, m.slot))
            colors = list(colors_of.get((ob.index, k), m.colors))
            colors[11] = 1.0  # DOA2U's specular carries an alpha DOA3 leaves at 0
            strip = material_strip(source, ind, m.strips, next((n.strips[0][1] for n in ob.mats[k + 1:] if n.strips), inum))
            if len(strip) < 3:
                continue
            blend = m.w8 & 1 and not (m.tex and m.tex[0][0] in solid)
            # Preserve DOA3 backface culling (m.wc & 1) so coincident front/back
            # cloth sheets (e.g. Kasumi's apron) don't draw their back lining on top.
            rec = struct.pack("<4I", 0x80000000 | blend, 0x80 + 16 * m.ntex, 0, m.wc & 1)
            rec += turned(m.bound) + struct.pack("<17f", *colors)
            rec += struct.pack("<3I", m.ntex, 3 if m.w20 == 0 else 1, rgba8(colors[8:11]) | 0xFF000000)
            for tex, _unit, kind, tflags in m.tex:
                if kind == 1 and not blend:
                    kind = 0  # the alpha stage type goes with the alpha flag
                rec += struct.pack("<4I", tex, 0, kind, 0 if kind == 5 else tflags)
            rec += struct.pack("<4I", 0x20, len(indices), len(strip) - 2, 2)
            mats += rec
            indices += strip
        inum = len(indices)
        new_offsets.append(len(blob))
        head = bytearray(0xA0)
        head[0:4] = b"OBJ\0"
        struct.pack_into("<3I", head, 4, 0, 4, inum)
        head[0x10:0x20] = turned(ob.bound)
        index_at = len(blob) + 0xA0 + len(mats) + 8
        struct.pack_into("<4I", head, 0x20, vn, vo, inum, index_at)
        fix_vo.append(len(blob) + 0x24)
        blob += head + mats + struct.pack("<II", 0, 0x12345678) + struct.pack("<%dH" % inum, *indices)
    for i, off in enumerate(new_offsets):
        struct.pack_into("<I", blob, 0x28 + 4 * i, off)
    if len(blob) % 4:
        blob += b"\0" * (4 - len(blob) % 4)
    new_mdlsize = len(blob) - mdl
    struct.pack_into("<I", blob, mdl - 4, new_mdlsize)
    directory = src[mdl + mdlsize:header]
    end = directory.rstrip(b"\0")
    blob += directory[:len(end) + (-len(end)) % 4]
    new_header = max(header, (len(blob) + 0x7FF) & ~0x7FF)
    delta = new_header - header
    for at in fix_vo:
        struct.pack_into("<I", blob, at, u32(blob, at) + delta)
    blob += b"\0" * (new_header - len(blob))
    struct.pack_into("<II", blob, 4, len(src) + delta, new_header)
    return bytes(blob) + bytes(out_data[header:]), table_end


def apa_block(template, at):
    """The template's pose-to-shape block ('apa') with its pointers rebased to sit `at` bytes into section A."""
    p = 0x14
    old = None
    while u32(template, p):
        if u32(template, p + 4) == 6:
            old = u32(template, p)
        p += 8
    if old is None:
        raise ValueError("template has no pose block")
    # Each character has different key counts and in-between chains. The
    # last table header ends the block, after its variable length payload.
    start = 0x14 + old
    pointers = list(range(8, 8 + 4 * u32(template, start + 4), 4))
    tables = [u32(template, start + k) - old for k in pointers]
    block = bytearray(template[start:start + max(tables) + 20])
    if block[:4] != b"apa\0":
        raise ValueError("unexpected pose block")
    for t in tables:
        pointers.append(t + 4)
        count, chains = struct.unpack_from("<II", block, t + 8)
        if count:
            pointers.append(t + 12)
            pointers.extend(chains - old + i * 8 + 4 for i in range(count))
    for k in pointers:
        if not old <= u32(block, k) < old + len(block):
            raise ValueError("pose pointer outside block")
        struct.pack_into("<I", block, k, u32(block, k) - old + at)
    return bytes(block)


def nearest(ref, pts):
    """Distance to, and index of, the closest ref point for each of pts."""
    d = np.linalg.norm(pts[:, None, :] - ref[None, :, :], axis=2)
    return d.min(axis=1), d.argmin(axis=1)


def hand_set(count, table, keys3, pos_entry, nrm_entry, verts, R, mirror, sizes):
    """Hand shapes in the template's numbering. Both games drive hands with the same pose keys,
    so a template shape takes the DOA3 shape its key names; a pose's last DOA3 shape is the
    template's first, the rest are its in-betweens. `sizes` pads each welded group to the
    larger of the two hands' (repeating its vertices), so both hands list the same positions
    and the writer stores them once."""
    groups, ch = pos_entry
    vi = np.concatenate([np.resize(g, n) for g, n in zip(groups, sizes)])
    gi = np.repeat(np.arange(len(groups)), sizes)
    ngroups, nch = nrm_entry
    ni = np.concatenate(ngroups)
    ngi = np.repeat(np.arange(len(ngroups)), [len(g) for g in ngroups])
    pos = [verts[vi, 0:3]] * count
    nrm = [verts[ni, 3:6]] * count
    keys, chains = table
    for key, shape in keys:
        if key not in keys3:
            continue
        for s, k in zip((chains.get(shape, []) + [shape])[::-1], keys3[key][::-1]):
            if s == 0:
                continue  # shape 0 is always the mesh's rest pose
            pos[s] = (((ch[0] + ch[k + 1]) / 32768.0) @ R.T)[gi]
            n = (nch[0] + nch[k + 1]) / 32767.0  # deltas saturate, so the sum needs its length back
            norms = np.linalg.norm(n, axis=1, keepdims=True)
            unit = np.divide(n, norms, out=np.zeros_like(n), where=norms > 1e-6)
            rot = (unit @ R.T)[ngi]
            zero = norms[ngi, 0] <= 1e-6
            if zero.any():
                rot[zero] = verts[ni[zero], 3:6]
            nrm[s] = rot
    if mirror:  # the game negates x of a mirrored set, so its data is the other hand's
        pos = [p * (-1, 1, 1) + 0.0 for p in pos]  # + 0.0: no negative zeros, the bytes must match the other hand's
        nrm = [n * (-1, 1, 1) for n in nrm]
    return vi, pos, ni, nrm


def face_set(tpos, entry, verts, R, tol=0.002, chest=False):
    """The template's face or chest shapes on the DOA3 mesh. The two games number these poses
    differently, so each template shape takes the DOA3 shape that moves the same way; where
    DOA3 has none (winks, expressions), it takes the template's own offsets from the nearest
    template vertex."""
    groups, ch = entry
    rest = (ch[0] / 32768.0) @ R.T
    deltas = [(c / 32768.0) @ R.T for c in ch[1:]]
    if chest and len(deltas) == 2:
        # Some garments include separate trim with exactly the same offset
        # in both opposing poses. That relocation isn't part of the motion
        # and would pull the trim across the body during either pose.
        fixed = np.all(deltas[0] == deltas[1], axis=1)
        for delta in deltas:
            delta[fixed] = 0
    grouped = np.concatenate(groups)
    gi = np.repeat(np.arange(len(groups)), [len(g) for g in groups])
    if grouped.max() >= len(verts) or np.abs(rest[gi] - verts[grouped, :3]).max() > 1e-3:
        # Modded meshes sometimes add vertices before the original head/chest,
        # shifting indices while keeping the exact rest vertex positions.
        vd, vn = nearest(rest, verts[:, 0:3])
        matched = np.nonzero(vd < 1e-3)[0]
        if not len(matched) or np.median(nearest(verts[:, 0:3], rest)[0]) > 1e-3:
            raise ValueError("face shapes do not sit on the mesh")
        grouped, gi = matched, vn[matched]
    dist, near = nearest(tpos[0], verts[:, 0:3])
    extra = np.setdiff1d(np.nonzero(dist < tol)[0], grouped)
    vi = np.concatenate([grouped, extra])
    _d, near_rest = nearest(tpos[0], rest)
    pos = [verts[vi, 0:3]]
    report = []
    for j in range(1, len(tpos)):
        t = tpos[j] - tpos[0]
        sample = t[near_rest]
        cos = [(sample * d).sum() / (np.linalg.norm(sample) * np.linalg.norm(d) or 1.0) for d in deltas]
        best = int(np.argmax(cos))
        move = np.zeros((len(vi), 3))
        if cos[best] >= 0.9:
            move[:len(grouped)] = deltas[best][gi]
            report.append("%d<-%d" % (j, best))
        else:
            move[dist[vi] < tol] = t[near[vi]][dist[vi] < tol]
            report.append("%d<-template" % j)
        pos.append(pos[0] + move)
    moved = np.any([np.any(p != pos[0], axis=1) for p in pos[1:]], axis=0)
    moved[0] |= not moved.any()
    return vi[moved], [p[moved] for p in pos], report


def morph_section(template, cat, xpr, W, hands, head, chest, drawn_only=False):
    """DOA2U shape sets ('apv') with the template's set order and shape counts, so the
    template's pose block drives them: right hand, left hand (mirrored), eyes, mouth, chest."""
    tsets = apv_sets(template)
    if len(tsets) not in (4, 5):
        raise ValueError("template has %d morph sets" % len(tsets))
    entries = lnk_entries(cat)
    tables = lnk_tables(cat) if entries else None
    hand_table = pose_tables(template)[0]
    _res, _mdl, _size, objs = parse_xpr(xpr)

    def vertices(obj):
        n, off = objs[obj].slots[0][0], objs[obj].slots[0][1]
        if objs[obj].nw:
            raise ValueError("weighted mesh %d cannot take shapes" % obj)
        return np.frombuffer(xpr, "<f4", n * 8, off).reshape(n, 8)

    # set: (mesh, bone, DOA3 position entry, DOA3 normal entry, DOA3 key table)
    plan = [(hands[0], 11, 6, 8, 3), (hands[1], 5, 5, 7, 2), (head, 1, 0, None, None), (head, 1, 2, None, None), (chest, 0, 3, None, None)]
    sizes = [np.array([len(g) for g in entries[e][0]]) for e in (6, 5) if e in entries]
    sizes = np.maximum(*sizes) if len(sizes) == 2 and len(sizes[0]) == len(sizes[1]) else None
    sets = []
    for k, (tset, (mesh, bone, pe, ne, kt)) in enumerate(zip(tsets, plan)):
        verts = vertices(mesh)
        count = len(tset[3])
        sign = (-1, 1, 1) if k == 1 else (1, 1, 1)
        vi, pos, ni, nrm = np.zeros(1, int), [verts[:1, 0:3] * sign + 0.0] * count, np.zeros(0, int), [None] * count
        used_hand = False
        if pe not in entries:
            print("set %d: no DOA3 shapes, left static" % k)
        elif ne is not None:
            pgroups, pch = entries[pe]
            ngroups, nch = entries[ne]
            pvi = np.concatenate(pgroups)
            pgi = np.repeat(np.arange(len(pgroups)), [len(g) for g in pgroups])
            rest = (pch[0] / 32768.0) @ W[bone].T
            # Detect modded hand meshes whose vertex order no longer matches the LNK table.
            bad_hand = pvi.max() >= len(verts) or (
                (np.linalg.norm(rest[pgi] - verts[pvi, :3], axis=1) - nearest(rest, verts[pvi, :3])[0]).max() > 0.05
            )
            if bad_hand:
                print("set %d: hand mesh does not match DOA3 shapes, left static" % k)
            else:
                # Repair corrupt single-hand pose chunks (e.g. Bass left-hand chunk 16) from the other hand.
                other_pe, other_ne = (6, 8) if pe == 5 else (5, 7)
                pch_clean, nch_clean = list(pch), list(nch)
                for ci in range(1, len(pch_clean)):
                    if np.abs(pch_clean[ci]).max() > 10000:
                        if other_pe in entries and ci < len(entries[other_pe][1]) and entries[other_pe][1][ci].shape == pch_clean[ci].shape:
                            pch_clean[ci] = entries[other_pe][1][ci] * np.array([-1, 1, 1], dtype=pch_clean[ci].dtype)
                        else:
                            pch_clean[ci] = np.zeros_like(pch_clean[ci])
                        if ci < len(nch_clean):
                            if other_ne in entries and ci < len(entries[other_ne][1]) and entries[other_ne][1][ci].shape == nch_clean[ci].shape:
                                nch_clean[ci] = entries[other_ne][1][ci] * np.array([-1, 1, 1], dtype=nch_clean[ci].dtype)
                            else:
                                nch_clean[ci] = np.zeros_like(nch_clean[ci])
                own = np.array([len(g) for g in pgroups])
                fits = lambda t: max(i for keys in tables[t].values() for i in keys) + 2 <= len(pch_clean)
                if not fits(kt) and fits(5 - kt):
                    kt = 5 - kt  # retail hands with unequal shape counts pair the tables the other way
                vi, pos, ni, nrm = hand_set(count, hand_table, tables[kt], (pgroups, pch_clean), (ngroups, nch_clean), verts, W[bone], k == 1, own if sizes is None else sizes)
                used_hand = True
        else:
            vi, pos, report = face_set(tset[3], entries[pe], verts, W[bone], chest=pe == 3)
            print("set %d shapes: %s" % (k, " ".join(report)))
        if drawn_only and used_hand:
            # The compact mesh also holds unused copies of hand vertices.
            # Only the indexed copies can contribute to a rendered pose.
            _, _, n, off = objs[mesh].slots[0]
            drawn = np.frombuffer(xpr, "<u2", n, off)
            keep = np.isin(vi, drawn)
            vi, pos = vi[keep], [p[keep] for p in pos]
            if len(ni):
                keep = np.isin(ni, drawn)
                ni, nrm = ni[keep], [v[keep] for v in nrm]
        sets.append((mesh | (0x80000000 if k == 1 else 0), vi, pos, ni, nrm))

    out = bytearray(8 + 4 * len(sets) + 28 * len(sets))
    out[0:4] = b"apv\0"
    struct.pack_into("<I", out, 4, len(sets))
    written = {}

    def block(values):
        """Offset of the shape data, stored once however many shapes (or hands) use it."""
        data = np.asarray(values, "<f4").tobytes()
        if data not in written:
            written[data] = len(out)
            out.extend(data)
        return written[data]

    for k, (mesh, vi, pos, ni, nrm) in enumerate(sets):
        table = len(out)
        out += bytes(8 * len(pos))
        for s in range(len(pos)):
            struct.pack_into("<I", out, table + 8 * s, block(pos[s]))
            if len(ni):
                struct.pack_into("<I", out, table + 8 * s + 4, block(nrm[s]))
        plist = len(out)
        out += (vi * 32).astype("<u4").tobytes()
        nlist = len(out) if len(ni) else 0
        out += (ni * 32 + 12).astype("<u4").tobytes()
        at = 8 + 4 * len(sets) + 28 * k
        struct.pack_into("<I", out, 8 + 4 * k, at)
        struct.pack_into("<7I", out, at, len(pos), mesh, len(vi), len(ni), table, plist, nlist)
    return bytes(out)


def seam_ring(cat, r, xpr, groups):
    """DOA3's optional seam lists copy vertices from the two adjacent limbs.
    Side A already moves with the joint OBJ. Side B needs a weight-16 ring,
    using the converted limb's own local positions and normals."""
    flags = cat[r + 11]
    if flags & 0xF0 not in (0x10, 0x20, 0x30) or flags & 0x0F > 1:
        raise ValueError("unknown joint flags %#x" % flags)
    objs = parse_xpr(xpr)[3]
    obj, a, b = cat[r + 8:r + 11]

    def vertex(mesh, offset):
        n, off = objs[mesh].slots[0][:2]
        if offset % 32 or offset >= n * 32:
            raise ValueError("bad seam vertex")
        return np.frombuffer(xpr, "<f4", 6, off + offset)

    nodes, indices = bytearray(), bytearray()
    if not (flags & 0x20):
        return nodes, indices
    q = u32(cat, 16) + u32(cat, r + 16)
    mesh = u32(cat, q)
    if mesh != groups[HIGH][b]:
        raise ValueError("seam source is not the adjacent limb")
    q += 4
    while u32(cat, q) != 0xFFFFFFFF:
        # Bit 0 is a seam flag on some retail/mod meshes; vertex offsets are 32-byte aligned.
        v = vertex(mesh, u32(cat, q) & ~1)
        q += 4
        nodes += struct.pack("<8f", *v[:3], 1, *v[3:], 0)
        while u32(cat, q) != 0xFFFFFFFF:
            vertex(obj, u32(cat, q))
            indices += cat[q:q + 4]
            q += 4
        indices += b"\xff" * 4
        q += 4
    return nodes, indices


def convert_joints(cat, W, xpr):
    d = u32(cat, 16)
    out = bytearray(cat[d:cat_section_end(cat, d)])
    kept_offs = []
    dropped = False
    for r, fb, ib, _obj, a, b in read_joints(cat):
        if fb == ib:
            dropped = True
            continue  # mod-stubbed empty joint (e.g. a == b, zero float rows)
        kept_offs.append(r - d)
        Wa = W[FOREARM_OF.get(a, a)]
        bb, b_out = forearm2_bone(a, b)
        Wb = W[bb]
        R = joint_rotation(cat, fb)
        if not np.allclose(Wa @ R @ Wb.T, np.eye(3), atol=1e-4):
            raise ValueError("joint %d>%d does not chain to an unturned frame" % (a, b))
        block = np.frombuffer(cat, "<f4", (ib - fb) // 4, fb).reshape(-1, 4).copy()
        for i in range(6):
            block[i] = (1.0 if i // 2 == 0 else 0.0, 1.0 if i // 2 == 1 else 0.0, 1.0 if i // 2 == 2 else 0.0, 0.0)
        for i, M in ((6, Wa), (7, Wb), (8, Wb), (9, Wa)):
            block[i, :3] = M @ block[i, :3]
        # ring vertices: weight 16 rings are in bone b's frame, the others in bone a's
        ring, q = 10, ib
        while True:
            weight = u32(cat, q)
            q += 4
            if weight == 0 or weight > 16:
                break
            M = Wb if weight == 16 else Wa
            while True:
                n = 0
                while u32(cat, q) != 0xFFFFFFFF:
                    q += 4
                    n += 1
                q += 4
                if n == 0:
                    break
                block[ring, :3] = M @ block[ring, :3]
                block[ring + 1, :3] = M @ block[ring + 1, :3]
                ring += 2
        if ring != len(block):
            raise ValueError("joint %d>%d: %d ring rows of %d used" % (a, b, ring, len(block)))
        out[fb - d:ib - d] = block.astype("<f4").tobytes()
        if cat[r + 11] & 0xF0:
            nodes, indices = seam_ring(cat, r, xpr, read_lists(cat))
            out[r - d + 11] = 1
            out[r - d + 12:fb - d] = bytes(fb - r - 12)
            if nodes:
                # Keep all other records at their original offsets.
                out += bytes(-len(out) % 16)
                start = len(out)
                out += block[:10].tobytes() + nodes + block[10:].tobytes()
                struct.pack_into("<II", out, r - d, len(out), start)
                out += struct.pack("<I", 16) + indices + b"\xff" * 4 + cat[ib:q]
        elif cat[r + 11] == 0:
            out[r - d + 11] = 1  # retail DOA3 leaves it 0; every DOA2U joint has 1
        if a in FOREARM2_JOINT:
            out[r - d + 9] = FOREARM2_JOINT[a]
        if b_out != b:
            out[r - d + 10] = b_out
    if dropped:
        table = b"".join(struct.pack("<I", o) for o in kept_offs) + b"\0\0\0\0"
        out[:len(table)] = table
    return bytes(out)


def _rotate_grid_angle(raw, b1_in, b1_out, M):
    """Rotate a kind-2 cloth column u16 angle (0x10000 = 2*pi) from DOA3 bone frame to DOA2U."""
    if raw == 0xFFFFFFFF:
        return raw
    scale = 2.0 * np.pi / 65536.0
    if b1_in == 0:
        ang = (raw & 0xFFFF) * scale
        u_in = np.array([0.0, np.sin(ang), np.cos(ang)])
    elif b1_in == 1:
        ang = ((raw + 0x4000) & 0xFFFF) * scale
        u_in = np.array([np.cos(ang), 0.0, np.sin(ang)])
    else:
        ang = ((raw + 0x4000) & 0xFFFF) * scale
        u_in = np.array([np.cos(ang), np.sin(ang), 0.0])
    u_out = M @ u_in
    if b1_out == 0:
        return int(round(np.arctan2(u_out[1], u_out[2]) / scale)) & 0xFFFF
    if b1_out == 1:
        return (int(round(np.arctan2(u_out[2], u_out[0]) / scale)) - 0x4000) & 0xFFFF
    return (int(round(np.arctan2(u_out[1], u_out[0]) / scale)) - 0x4000) & 0xFFFF


def _rotate_chain_rest(physics, ch_off, M, seen_buf):
    """Rotate dynamic-normal base bias vectors (0x4fd00) from DOA3 bone space to DOA2U."""
    if not ch_off or ch_off + 12 > len(physics):
        return
    p_rest = u32(physics, ch_off + 8)
    if not p_rest or p_rest in seen_buf:
        return
    seen_buf.add(p_rest)
    r = p_rest
    while r + 0x14 <= len(physics) and struct.unpack_from("<H", physics, r)[0] != 0xFFFF:
        nv = M @ np.array(struct.unpack_from("<3f", physics, r + 4))
        struct.pack_into("<3f", physics, r + 4, *nv)
        r += 0x14


def convert_physics(cat, W, opts):
    """Section B is DOA2U's physics table as it stands, except what sits in a turned limb's frame:
    collision shapes, hanging strands (kind 1), cloth grids (kind 2), forearm2 attachments (kind 3),
    and soft-body node positions (kind 5)."""
    if opts.no_physics:
        return bytearray(struct.pack("<II", 0xFF, 0))
    b_start = u32(cat, 8)
    physics = bytearray(cat[b_start:cat_section_end(cat, b_start)])
    turned = {b for b, M in W.items() if not np.allclose(M, np.eye(3))}
    entries, q = [], 0
    while u32(physics, q) != 0xFF:
        entries.append((u32(physics, q), u32(physics, q + 4)))
        q += 8
    lists = set()
    prev_kind = None
    eff_entries = []
    for kind, off in entries:
        ek = prev_kind if kind == 0xFE else kind
        if kind != 0xFE:
            prev_kind = kind
        eff_entries.append((kind, ek, off))
        if off >= len(physics):
            continue
        if ek == 1 and off + 0x4C <= len(physics) and u32(physics, off + 0x48):
            lists.add(u32(physics, off + 0x48))
        elif ek == 2 and off + 0x4C <= len(physics) and physics[off + 7] == 0xFF and u32(physics, off + 0x48):
            lists.add(u32(physics, off + 0x48))
        # 0xFB is an 8-byte record. What follows can be a collider list
        # (already referenced by the cloth) or unrelated float data.
    # DOA2U capsule handlers (0x4d290/0x4c4d0/0x4c770) pair span axis 0 with (z, y), 1 with (x, z), 2 with (x, y).
    cap_uv = ((2, 1), (0, 2), (0, 1))
    seen_coll = set()
    for at in sorted(lists):
        while at + 2 <= len(physics) and physics[at + 1] != 0xFF:
            if at not in seen_coll:
                seen_coll.add(at)
                bone, shape = physics[at], physics[at + 1]
                if bone in turned:
                    M = W[bone]
                    values = struct.unpack_from("<6f", physics, at + 4)
                    if shape in (2, 6) and values[0] in (0.0, 1.0, 2.0):
                        axis_in = int(values[0])
                        u_in, v_in = cap_uv[axis_in]
                        c_in = np.zeros(3)
                        c_in[u_in], c_in[v_in] = values[1], values[2]
                        r, z0, z1 = values[3], values[4], values[5]
                        e_out = M[:, axis_in]
                        axis_out = int(np.argmax(np.abs(e_out)))
                        if abs(abs(e_out[axis_out]) - 1.0) > 1e-4:
                            raise ValueError("collision shape %d on turned bone %d" % (shape, bone))
                        c_out = M @ c_in
                        lo, hi = sorted((e_out[axis_out] * z0, e_out[axis_out] * z1))
                        u_out, v_out = cap_uv[axis_out]
                        struct.pack_into("<6f", physics, at + 4, float(axis_out), c_out[u_out], c_out[v_out], r, lo, hi)
                    elif shape == 7:
                        cx, cy, r0, r1, z0, z1 = values
                        e_out = M[:, 2]
                        axis_out = int(np.argmax(np.abs(e_out)))
                        if abs(abs(e_out[axis_out]) - 1.0) > 1e-4:
                            raise ValueError("collision shape %d on turned bone %d" % (shape, bone))
                        c_out = M @ np.array([cx, cy, 0.0])
                        lo, hi = sorted((e_out[axis_out] * z0, e_out[axis_out] * z1))
                        u_out, v_out = cap_uv[axis_out]
                        physics[at + 1] = 2
                        struct.pack_into("<6f", physics, at + 4, float(axis_out), c_out[u_out], c_out[v_out], max(r0, r1), lo, hi)
                    elif shape == 3:
                        c_out = M @ np.array(values[:3])
                        struct.pack_into("<6f", physics, at + 4, *c_out, *values[3:])
                    elif shape == 4:
                        c_out = M @ np.array(values[:3])
                        r_out = np.abs(M) @ np.array(values[3:])
                        struct.pack_into("<6f", physics, at + 4, *c_out, *r_out)
                    elif shape in (0, 1, 5):
                        p0 = M @ np.array(values[0::2])
                        p1 = M @ np.array(values[1::2])
                        lo, hi = np.minimum(p0, p1), np.maximum(p0, p1)
                        struct.pack_into("<6f", physics, at + 4, lo[0], hi[0], lo[1], hi[1], lo[2], hi[2])
                    else:
                        raise ValueError("collision shape %d on turned bone %d" % (shape, bone))
                if bone in FOREARM2_LIST:
                    physics[at] = FOREARM2_LIST[bone]
            at += 28
    kept = []
    seen_off, seen_buf = set(), set()
    for kind, ek, off in eff_entries:
        if off < len(physics) and off not in seen_off:
            seen_off.add(off)
            if ek == 1 and off + 0x30 <= len(physics) and physics[off + 1] in turned:
                bone = physics[off + 1]
                M = W[bone]
                root = M @ np.array(struct.unpack_from("<3f", physics, off + 0x14))
                axis = M @ np.array(struct.unpack_from("<3f", physics, off + 0x24))
                struct.pack_into("<3f", physics, off + 0x14, *root)
                struct.pack_into("<3f", physics, off + 0x24, *axis)
                if off + 0x60 <= len(physics):
                    _rotate_chain_rest(physics, u32(physics, off + 0x5C), M, seen_buf)
                if bone in FOREARM2_LIST:
                    physics[off + 1] = FOREARM2_LIST[bone]
            elif ek == 2 and off + 0x5C <= len(physics) and physics[off + 7] == 0xFF and physics[off + 2] in turned:
                bone = physics[off + 2]
                M = W[bone]
                b1_in = physics[off + 1]
                cols, rows = physics[off + 5], physics[off + 6]
                flags = u32(physics, off + 8)
                e_in = np.zeros(3)
                e_in[b1_in] = -1.0
                v_out = M @ e_in
                b1_out = int(np.argmax(np.abs(v_out)))
                if abs(abs(v_out[b1_out]) - 1.0) > 1e-4:
                    raise ValueError("cloth grid axis %d on turned bone %d" % (b1_in, bone))
                physics[off + 1] = b1_out
                if v_out[b1_out] > 0.0:
                    axial = struct.unpack_from("<f", physics, off + 0x20)[0]
                    struct.pack_into("<f", physics, off + 0x20, -axial)
                p3c = u32(physics, off + 0x3C)
                if p3c and p3c not in seen_buf:
                    seen_buf.add(p3c)
                    for i in range(cols):
                        raw = u32(physics, p3c + 4 * i)
                        struct.pack_into("<I", physics, p3c + 4 * i, _rotate_grid_angle(raw, b1_in, b1_out, M))
                p40 = u32(physics, off + 0x40)
                if p40 and p40 not in seen_buf:
                    seen_buf.add(p40)
                    roots = np.frombuffer(physics, "<f4", cols * 4, p40).reshape(cols, 4).copy()
                    roots[:, :3] = roots[:, :3] @ M.T.astype(np.float32)
                    physics[p40:p40 + cols * 16] = roots.tobytes()
                _rotate_chain_rest(physics, u32(physics, off + 0x4C), M, seen_buf)
                p54 = u32(physics, off + 0x54)
                if p54 and p54 + 0x34 <= len(physics) and p54 not in seen_buf:
                    seen_buf.add(p54)
                    ax_in = u32(physics, p54)
                    if ax_in in (0, 1, 2):
                        u_in, v_in = cap_uv[ax_in]
                        c_in = np.zeros(3)
                        c_in[u_in], c_in[v_in] = struct.unpack_from("<2f", physics, p54 + 4)
                        e_p54 = M[:, ax_in]
                        ax_out = int(np.argmax(np.abs(e_p54)))
                        if abs(abs(e_p54[ax_out]) - 1.0) > 1e-4:
                            raise ValueError("cloth yaw axis %d on turned bone %d" % (ax_in, bone))
                        c_out = M @ c_in
                        u_out, v_out = cap_uv[ax_out]
                        struct.pack_into("<I2f", physics, p54, ax_out, c_out[u_out], c_out[v_out])
                        f20, _f24, f28 = struct.unpack_from("<3f", physics, p54 + 0x20)
                        if e_p54[ax_out] < 0.0:
                            f28 = -f28
                            struct.pack_into("<f", physics, p54 + 0x28, f28)
                        # cloth_turn_segment assumes a Z-aligned limb; keep yaw_active off if rotated off Z.
                        if ax_out != 2 and abs(rows * f28) > f20:
                            struct.pack_into("<f", physics, p54 + 0x20, abs(rows * f28) + 0.01)
                p58 = u32(physics, off + 0x58)
                if p58 and (flags & 0x100) == 0 and p58 not in seen_buf:
                    seen_buf.add(p58)
                    sentinels, p = 0, p58
                    need = cols * rows
                    while sentinels < need and p + 16 <= len(physics):
                        v = struct.unpack_from("<4f", physics, p)
                        if abs(v[0]) >= 900.0:
                            sentinels += 1
                        else:
                            nv = M @ np.array(v[:3])
                            struct.pack_into("<3f", physics, p, *nv)
                        p += 16
                    if sentinels != need:
                        raise ValueError("cloth grid nodes at %#x on bone %d ended early (%d/%d)" % (p58, bone, sentinels, need))
                if bone in FOREARM2_LIST:
                    physics[off + 2] = FOREARM2_LIST[bone]
            elif ek == 3 and off + 4 <= len(physics) and physics[off + 3] in FOREARM2_LIST:
                physics[off + 3] = FOREARM2_LIST[physics[off + 3]]
            elif ek == 5 and physics[off] in turned:
                first, last = u32(physics, off + 0x1C), u32(physics, off + 0x24)
                nodes = np.frombuffer(physics, "<f4", (last - first) // 4, first).reshape(-1, 4).copy()
                real = np.abs(nodes[:, 0]) < 900  # a (999, 999, 999) row ends the list and has to stay as it is
                nodes[real, :3] = nodes[real, :3] @ W[physics[off]].T.astype(np.float32)
                physics[first:last] = nodes.tobytes()
        kept.append((kind, off))
    last = None
    for i, (kind, off) in enumerate(kept):
        if off == 0xFFFFFFFF and opts.fill_alternatives and last is not None:
            kept[i] = (kind, last)
        elif off != 0xFFFFFFFF:
            last = off
    table = b"".join(struct.pack("<II", k, o) for k, o in kept) + struct.pack("<II", 0xFF, 0)
    physics[:len(table)] = table
    return physics


def _eye_metrics(xpr, cat, force_j=None):
    """Left eye (bone 17) radius, front z, box centre, and blink-weighted upper-eyelid centre."""
    objs = parse_xpr(xpr)[3]
    q, t1 = 0x14, None
    while u32(cat, q) or u32(cat, q + 4):
        if u32(cat, q + 4) == 1:
            t1 = 0x14 + u32(cat, q)
            break
        q += 8
    if t1 is None:
        return None
    bm, p = {}, t1
    while cat[p]:
        if cat[p] == 1:
            bm[cat[p + 1]] = cat[p + 2]
        p += 3
    if 17 not in bm or 21 not in bm:
        return None
    le = objs[bm[17]].slots[0]
    ev = np.frombuffer(xpr, "<f4", le[0] * 8, le[1]).reshape(-1, 8)[:, :3]
    r = float(ev[:, 0].max() - ev[:, 0].min()) / 2.0
    ezmax = float(ev[:, 2].max())
    ec = (ev.min(0) + ev.max(0)) / 2.0
    s2 = apv_sets(cat)[2]
    if len(s2[3]) < 2:
        return bm, r, ezmax, ec, None, None
    rest = s2[3][0]
    mask = rest[:, 0] > 0.005
    if force_j is not None and force_j < len(s2[3]):
        best_j = force_j
    else:
        best_j, best_score = 1, -1.0
        for j in range(1, len(s2[3])):
            dy = -(s2[3][j][mask, 1] - rest[mask, 1])
            score = float(np.sort(dy)[-5:].mean()) if len(dy) >= 5 else 0.0
            if score > best_score:
                best_score, best_j = score, j
    dy = -(s2[3][best_j][:, 1] - rest[:, 1])
    left = (dy > 0.003) & (rest[:, 0] > 0.005)
    if left.sum() < 5:
        return bm, r, ezmax, ec, None, best_j
    pts, w = rest[left], dy[left]
    lid_c = (pts * w[:, None]).sum(0) / w.sum()
    return bm, r, ezmax, ec, lid_c, best_j


def _eye_opening_center(xpr, head_obj_idx):
    """Raycast the opaque head mesh on a 1mm grid to locate the left eye opening (cx, cy, rim_z)."""
    objs = parse_xpr(xpr)[3]
    hb = objs[head_obj_idx]
    vn, vo, inum, io = hb.slots[0]
    v = np.frombuffer(xpr, "<f4", vn * 8, vo).reshape(vn, 8)[:, :3]
    idx = np.frombuffer(xpr, "<u2", inum, io)
    p0s, p1s, p2s = [], [], []
    for m in hb.mats:
        if m.id & 1:
            continue  # skip alpha-blended hair/eyebrows/lashes
        st_i = idx[m.tail[1]:m.tail[1] + m.tail[2] + 2]
        a, b, cc = st_i[:-2], st_i[1:-1], st_i[2:]
        ok = (a != b) & (b != cc) & (a != cc)
        a, b, cc = a[ok], b[ok], cc[ok]
        t0, t1, t2 = v[a], v[b], v[cc]
        in_box = (
            (np.maximum(np.maximum(t0[:, 2], t1[:, 2]), t2[:, 2]) > 0.04)
            & (np.maximum(np.maximum(t0[:, 0], t1[:, 0]), t2[:, 0]) > 0.005)
            & (np.minimum(np.minimum(t0[:, 0], t1[:, 0]), t2[:, 0]) < 0.065)
            & (np.maximum(np.maximum(t0[:, 1], t1[:, 1]), t2[:, 1]) > 0.085)
            & (np.minimum(np.minimum(t0[:, 1], t1[:, 1]), t2[:, 1]) < 0.185)
        )
        if in_box.any():
            p0s.append(t0[in_box])
            p1s.append(t1[in_box])
            p2s.append(t2[in_box])
    if not p0s:
        return None
    P0, P1, P2 = np.concatenate(p0s), np.concatenate(p1s), np.concatenate(p2s)
    xs = np.linspace(0.014, 0.052, 39)
    ys = np.linspace(0.095, 0.168, 74)
    gx, gy = np.meshgrid(xs, ys)
    qx, qy = gx.ravel(), gy.ravel()
    v0x, v0y = P2[:, 0] - P0[:, 0], P2[:, 1] - P0[:, 1]
    v1x, v1y = P1[:, 0] - P0[:, 0], P1[:, 1] - P0[:, 1]
    d00 = v0x * v0x + v0y * v0y
    d01 = v0x * v1x + v0y * v1y
    d11 = v1x * v1x + v1y * v1y
    denom = d00 * d11 - d01 * d01
    valid = np.abs(denom) > 1e-12
    if not valid.any():
        return None
    P0, P1, P2 = P0[valid], P1[valid], P2[valid]
    v0x, v0y, v1x, v1y = v0x[valid], v0y[valid], v1x[valid], v1y[valid]
    d00, d01, d11, denom = d00[valid], d01[valid], d11[valid], denom[valid]
    v2x = qx[:, None] - P0[None, :, 0]
    v2y = qy[:, None] - P0[None, :, 1]
    d20 = v2x * v0x[None, :] + v2y * v0y[None, :]
    d21 = v2x * v1x[None, :] + v2y * v1y[None, :]
    u = (d11[None, :] * d20 - d01[None, :] * d21) / denom[None, :]
    w = (d00[None, :] * d21 - d01[None, :] * d20) / denom[None, :]
    hit = (u >= -1e-4) & (w >= -1e-4) & (u + w <= 1.0001)
    zs = P0[None, :, 2] + u * (P2[None, :, 2] - P0[None, :, 2]) + w * (P1[None, :, 2] - P0[None, :, 2])
    zmax = np.where(hit, zs, -1.0).max(axis=1).reshape(len(ys), len(xs))
    solid = zmax > 0.0
    H, W = solid.shape
    ext = np.zeros_like(solid)
    stack = []
    for r in range(H):
        for col in (0, W - 1):
            if not solid[r, col]:
                ext[r, col] = True
                stack.append((r, col))
    for col in range(W):
        for r in (0, H - 1):
            if not solid[r, col] and not ext[r, col]:
                ext[r, col] = True
                stack.append((r, col))
    while stack:
        r, col = stack.pop()
        for dr, dc in ((-1, 0), (1, 0), (0, -1), (0, 1)):
            nr, nc = r + dr, col + dc
            if 0 <= nr < H and 0 <= nc < W and not solid[nr, nc] and not ext[nr, nc]:
                ext[nr, nc] = True
                stack.append((nr, nc))
    hole = (~solid) & (~ext)
    if not hole.any():
        return None
    seen = np.zeros_like(hole)
    best = []
    for r in range(H):
        for col in range(W):
            if hole[r, col] and not seen[r, col]:
                comp, q = [], [(r, col)]
                seen[r, col] = True
                while q:
                    cr, cc = q.pop()
                    comp.append((cr, cc))
                    for dr, dc in ((-1, 0), (1, 0), (0, -1), (0, 1)):
                        nr, nc = cr + dr, cc + dc
                        if 0 <= nr < H and 0 <= nc < W and hole[nr, nc] and not seen[nr, nc]:
                            seen[nr, nc] = True
                            q.append((nr, nc))
                if len(comp) > len(best):
                    best = comp
    if len(best) < 15:
        return None
    rs = np.array([p[0] for p in best])
    cs = np.array([p[1] for p in best])
    rim_z = [
        zmax[r + dr, col + dc]
        for r, col in best
        for dr, dc in ((-1, 0), (1, 0), (0, -1), (0, 1))
        if 0 <= r + dr < H and 0 <= col + dc < W and solid[r + dr, col + dc]
    ]
    return np.array([float(xs[cs].mean()), float(ys[rs].mean()), float(np.median(rim_z))])


def _shift_xpr_obj(out_xpr, ob, delta):
    """Translate an XPR object's vertices and bounding spheres in-place by delta (3-vector)."""
    vn, vo = ob.slots[0][:2]
    d32 = delta.astype(np.float32)
    v = np.frombuffer(out_xpr, "<f4", vn * 8, vo).reshape(vn, 8).copy()
    v[:, 0:3] += d32
    out_xpr[vo:vo + vn * 32] = v.tobytes()
    bc = np.array(ob.bound[:3], dtype=np.float32) + d32
    struct.pack_into("<3f", out_xpr, ob.off + 0x10, float(bc[0]), float(bc[1]), float(bc[2]))
    for m in ob.mats:
        mc = np.array(m.bound[:3], dtype=np.float32) + d32
        struct.pack_into("<3f", out_xpr, m.off + 0x10, float(mc[0]), float(mc[1]), float(mc[2]))


def _shift_head_bone(out_xpr, out_cat, lift):
    """Shift bone 1 (head) meshes, APV morphs, neck joint (1, 0), and bone-1 physics by lift."""
    objs = parse_xpr(out_xpr)[3]
    # 1. Head meshes in tag 1 (high), tag 9 (low), and tag 5 (shadow).
    head_objs = set()
    primary_head = None
    q = 0x14
    while u32(out_cat, q):
        tag = u32(out_cat, q + 4)
        p = 0x14 + u32(out_cat, q)
        if tag in (1, 9):
            while out_cat[p]:
                if out_cat[p] == 1 and out_cat[p + 1] == 1:
                    head_objs.add(out_cat[p + 2])
                    if tag == 1:
                        primary_head = out_cat[p + 2]
                p += 3
        elif tag == 5 and out_cat[p] == 0xF0 and out_cat[p + 1] != 0xFE and out_cat[p + 2] != 0xFE:
            head_objs.add(out_cat[p + 2])
        q += 8
    for oi in head_objs:
        if oi < len(objs):
            _shift_xpr_obj(out_xpr, objs[oi], lift)

    # 2. APV morph sets targeting the primary head mesh (eyelids & mouth).
    m_off = u32(out_cat, 12)
    if primary_head is not None and out_cat[m_off:m_off + 3] == b"apv":
        d32 = lift.astype(np.float32)
        for k in range(u32(out_cat, m_off + 4)):
            s = m_off + u32(out_cat, m_off + 8 + 4 * k)
            nshapes, mesh, npos, _nnrm, table, _plist, _nlist = struct.unpack_from("<7I", out_cat, s)
            if (mesh & 0x7FFFFFFF) != primary_head or npos == 0:
                continue
            mir = np.array([-1.0, 1.0, 1.0], dtype=np.float32) if (mesh >> 31) else np.ones(3, dtype=np.float32)
            ld = d32 * mir
            for j in range(nshapes):
                po = u32(out_cat, m_off + table + 8 * j)
                arr = np.frombuffer(out_cat, "<f4", npos * 3, m_off + po).reshape(-1, 3).copy()
                arr += ld
                out_cat[m_off + po:m_off + po + npos * 12] = arr.tobytes()

    # 3. Neck joint (a=1, b=0): keep bone pivots (block[6..9]) and torso-side rings
    #    (weight 16) fixed, blend intermediate rings (0 < weight < 16) linearly toward
    #    lift, and shift static head-side (unlisted) vertices of the joint OBJ by lift.
    for _r, fb, ib, joint_obj, a, b in read_joints(out_cat):
        if a != 1 or b != 0 or fb >= ib:
            continue
        block = np.frombuffer(out_cat, "<f4", (ib - fb) // 4, fb).reshape(-1, 4).copy()
        ring, p = 10, ib
        weighted_verts = set()
        while ring < len(block):
            weight = u32(out_cat, p)
            p += 4
            if weight == 0 or weight > 16:
                break
            frac = (16.0 - float(weight)) / 16.0
            while True:
                n = 0
                while True:
                    voff = u32(out_cat, p)
                    p += 4
                    if voff == 0xFFFFFFFF:
                        break
                    weighted_verts.add(voff // 32)
                    n += 1
                if n == 0:
                    break
                if frac > 0.0:
                    block[ring, :3] += lift * frac
                ring += 2
        out_cat[fb:ib] = block.astype("<f4").tobytes()
        if joint_obj < len(objs):
            ob = objs[joint_obj]
            vn, vo = ob.slots[0][:2]
            v = np.frombuffer(out_xpr, "<f4", vn * 8, vo).reshape(vn, 8).copy()
            d32 = lift.astype(np.float32)
            for vi in range(vn):
                if vi not in weighted_verts:
                    v[vi, 0:3] += d32
            out_xpr[vo:vo + vn * 32] = v.tobytes()

    # 4. Section B physics records anchored to bone 1 (head).
    b_start = u32(out_cat, 8)
    b_end = cat_section_end(out_cat, b_start)
    phys = out_cat[b_start:b_end]
    cap_uv = ((2, 1), (0, 2), (0, 1))
    entries, p = [], 0
    while p + 8 <= len(phys) and u32(phys, p) != 0xFF:
        entries.append((u32(phys, p), u32(phys, p + 4)))
        p += 8
    lists, eff_entries, prev_kind = set(), [], None
    for kind, off in entries:
        ek = prev_kind if kind == 0xFE else kind
        if kind != 0xFE:
            prev_kind = kind
        eff_entries.append((kind, ek, off))
        if off >= len(phys):
            continue
        if ek == 1 and off + 0x4C <= len(phys) and u32(phys, off + 0x48):
            lists.add(u32(phys, off + 0x48))
        elif ek == 2 and off + 0x4C <= len(phys) and phys[off + 7] == 0xFF and u32(phys, off + 0x48):
            lists.add(u32(phys, off + 0x48))
    seen_coll = set()
    for at in sorted(lists):
        while at + 2 <= len(phys) and phys[at + 1] != 0xFF:
            if at not in seen_coll and phys[at] == 1:
                seen_coll.add(at)
                shape = phys[at + 1]
                vals = list(struct.unpack_from("<6f", phys, at + 4))
                if shape in (2, 6) and vals[0] in (0.0, 1.0, 2.0):
                    ax = int(vals[0])
                    u_i, v_i = cap_uv[ax]
                    vals[1] += float(lift[u_i])
                    vals[2] += float(lift[v_i])
                    vals[4] += float(lift[ax])
                    vals[5] += float(lift[ax])
                    struct.pack_into("<6f", phys, at + 4, *vals)
                elif shape == 7:
                    vals[0] += float(lift[0]); vals[1] += float(lift[1])
                    vals[4] += float(lift[2]); vals[5] += float(lift[2])
                    struct.pack_into("<6f", phys, at + 4, *vals)
                elif shape in (3, 4):
                    vals[0] += float(lift[0]); vals[1] += float(lift[1]); vals[2] += float(lift[2])
                    struct.pack_into("<6f", phys, at + 4, *vals)
                elif shape in (0, 1, 5):
                    vals[0] += float(lift[0]); vals[1] += float(lift[0])
                    vals[2] += float(lift[1]); vals[3] += float(lift[1])
                    vals[4] += float(lift[2]); vals[5] += float(lift[2])
                    struct.pack_into("<6f", phys, at + 4, *vals)
            at += 28
    seen_off, seen_buf = set(), set()
    for _kind, ek, off in eff_entries:
        if off >= len(phys) or off in seen_off:
            continue
        seen_off.add(off)
        if ek == 1 and off + 0x30 <= len(phys) and phys[off + 1] == 1:
            root = np.array(struct.unpack_from("<3f", phys, off + 0x14)) + lift
            struct.pack_into("<3f", phys, off + 0x14, *root)
        elif ek == 2 and off + 0x5C <= len(phys) and phys[off + 7] == 0xFF and phys[off + 2] == 1:
            cols, rows = phys[off + 5], phys[off + 6]
            flags = u32(phys, off + 8)
            p40 = u32(phys, off + 0x40)
            if p40 and p40 not in seen_buf:
                seen_buf.add(p40)
                roots = np.frombuffer(phys, "<f4", cols * 4, p40).reshape(cols, 4).copy()
                roots[:, :3] += lift.astype(np.float32)
                phys[p40:p40 + cols * 16] = roots.tobytes()
            p54 = u32(phys, off + 0x54)
            if p54 and p54 + 0x10 <= len(phys) and p54 not in seen_buf:
                seen_buf.add(p54)
                ax = u32(phys, p54)
                if ax in (0, 1, 2):
                    u_i, v_i = cap_uv[ax]
                    c0, c1 = struct.unpack_from("<2f", phys, p54 + 4)
                    struct.pack_into("<2f", phys, p54 + 4, c0 + float(lift[u_i]), c1 + float(lift[v_i]))
            p58 = u32(phys, off + 0x58)
            if p58 and (flags & 0x100) == 0 and p58 not in seen_buf:
                seen_buf.add(p58)
                sentinels, q = 0, p58
                need = cols * rows
                while sentinels < need and q + 16 <= len(phys):
                    v = struct.unpack_from("<4f", phys, q)
                    if abs(v[0]) >= 900.0:
                        sentinels += 1
                    else:
                        struct.pack_into("<3f", phys, q, v[0] + float(lift[0]), v[1] + float(lift[1]), v[2] + float(lift[2]))
                    q += 16
        elif ek == 3 and off + 16 <= len(phys) and phys[off + 3] == 1:
            t3 = np.array(struct.unpack_from("<3f", phys, off + 4)) + lift
            struct.pack_into("<3f", phys, off + 4, *t3)
        elif ek == 5 and off + 0x28 <= len(phys) and phys[off] == 1:
            first, last = u32(phys, off + 0x1C), u32(phys, off + 0x24)
            if first < last <= len(phys) and first not in seen_buf:
                seen_buf.add(first)
                nodes = np.frombuffer(phys, "<f4", (last - first) // 4, first).reshape(-1, 4).copy()
                real = np.abs(nodes[:, 0]) < 900
                nodes[real, :3] += lift.astype(np.float32)
                phys[first:last] = nodes.tobytes()
    out_cat[b_start:b_end] = phys


def fit_doa3_eyes(xpr, cat, stock_xpr, stock_cat):
    """Align DOA3 head eye openings onto the stock fighter's eye bones (via head-lift in Y/Z
    so eyeballs rotate around their own centers) and scale oversized DOA3 eyeballs to stock radius."""
    st_s = _eye_metrics(stock_xpr, stock_cat)
    st_d = _eye_metrics(xpr, cat)
    if not st_s or not st_d:
        return xpr, cat
    sbm, sr, sz, sec, _, _ = st_s
    bm, dr, dz, dec, _, _ = st_d
    scale = sr / dr if dr > sr * 1.05 else 1.0
    st_open = _eye_opening_center(stock_xpr, sbm[1]) if 1 in sbm else None
    do_open = _eye_opening_center(xpr, bm[1]) if 1 in bm else None

    out_xpr = bytearray(xpr)
    out_cat = bytearray(cat)
    eye_shift = np.array([sec[0] - dec[0] * scale, sec[1] - dec[1] * scale, sz - dz * scale])

    if st_open is not None and do_open is not None:
        delta = do_open - st_open
        if abs(delta[1]) > 0.0025 or abs(delta[2]) > 0.0025:
            # Lift the head so its eye openings land on the stock eye bone's Y/Z pivot;
            # keep only the horizontal inter-pupillary offset on the eyeballs themselves.
            lift = np.array([0.0, -delta[1], -delta[2]])
            _shift_head_bone(out_xpr, out_cat, lift)
            eye_shift[0] += delta[0]
        else:
            eye_shift += delta

    if scale != 1.0 or np.linalg.norm(eye_shift) > 0.0015:
        objs = parse_xpr(out_xpr)[3]
        for bone, sx in ((17, 1.0), (21, -1.0)):
            ob = objs[bm[bone]]
            vn, vo = ob.slots[0][:2]
            s_vec = (eye_shift * np.array([sx, 1.0, 1.0])).astype(np.float32)
            v = np.frombuffer(out_xpr, "<f4", vn * 8, vo).reshape(vn, 8).copy()
            v[:, 0:3] = v[:, 0:3] * np.float32(scale) + s_vec
            out_xpr[vo:vo + vn * 32] = v.tobytes()
            bc = np.array(ob.bound[:3], dtype=np.float32) * np.float32(scale) + s_vec
            struct.pack_into("<4f", out_xpr, ob.off + 0x10, float(bc[0]), float(bc[1]), float(bc[2]), float(ob.bound[3] * scale))
            for m in ob.mats:
                mc = np.array(m.bound[:3], dtype=np.float32) * np.float32(scale) + s_vec
                struct.pack_into("<4f", out_xpr, m.off + 0x10, float(mc[0]), float(mc[1]), float(mc[2]), float(m.bound[3] * scale))
    return bytes(out_xpr), bytes(out_cat)


def convert_cat(cat, template, xpr, opts):
    if u32(cat, 0) != 1:
        raise ValueError("scrambled or unknown .cat header")
    _frames, W, groups = object_frames(cat, 0)
    high = groups[HIGH]
    t1 = bytearray()
    for bone, obj in enumerate(high):
        t1 += bytes((1, bone, obj))
        for seg, arm in FOREARM_OF.items():
            if arm == bone and len(groups.get(FOREARM2, ())) >= 2:
                t1 += bytes((1, FOREARM2_LIST[seg], groups[FOREARM2][seg - 19]))
    for bone, obj in zip(EYE_BONES, groups.get(EYES, ())):
        t1 += bytes((1, bone, obj))
    t1 += b"\0"
    low = groups.get(LOW) or high
    shadow = groups.get(SHADOW) or low
    t9 = b"".join(bytes((1, bone, obj)) for bone, obj in enumerate(low)) + b"\0"
    t5 = bytes([0xF0]) + bytes(shadow) + b"\xfe"
    t7 = bytes(groups.get(EXTRA, ())) + b"\xfe"
    t3 = b"\xff" + bytes(0x4F)
    pairs = [(2, 0xFFFFFFFF)]
    body = bytearray()
    # A fighter without a built-in skeleton (Christie) takes it from the CAT (tag 8).
    skeleton = getattr(opts, "skeleton", None)
    base = 0x50 if skeleton else 0x40

    def add(kind, data):
        pairs.append((base + len(body), kind))
        body.extend(data)

    if skeleton:
        add(8, skeleton)
    add(3, t3)
    if not opts.no_apa:
        add(6, apa_block(template, base + len(body)))
    add(5, t5)
    if groups.get(EXTRA):
        add(7, t7)
    add(1, t1)
    add(9, t9)
    section = b"".join(struct.pack("<II", a, b) for a, b in pairs)
    section += bytes(base - len(section)) + bytes(body)
    section += bytes(-len(section) % 4)
    physics = convert_physics(cat, W, opts)
    morph = morph_section(template, cat, xpr, W, (high[11], high[5]), high[1], high[0])
    joints = convert_joints(cat, W, xpr)
    at_physics = 0x14 + len(section)
    at_morph = at_physics + len(physics)
    if at_morph + len(morph) + len(joints) > CAT_LIMIT:
        morph = morph_section(template, cat, xpr, W, (high[11], high[5]), high[1], high[0], drawn_only=True)
    morph += bytes(-len(morph) % 4)
    at_joints = at_morph + len(morph)
    return struct.pack("<5I", 0x20, 0x14, at_physics, at_morph, at_joints) + section + bytes(physics) + morph + joints



def triangle_count(xpr):
    """Count non-degenerate triangles across all materials of a compact or regular XPR0."""
    require_numpy()
    count = 0
    for ob in parse_xpr(xpr)[3]:
        vn, _vo, inum, ioff = ob.slots[0]
        idx = np.frombuffer(xpr, "<u2", inum, ioff)
        for m in ob.mats:
            if ob.compact:
                count += sum(s[2] for s in m.strips if s[2] < 65536)
            else:
                _step, off, n, typ = m.tail
                line = idx[off:off + n + 2]
                if typ != 2 or len(line) != n + 2 or (len(line) and line.max() >= vn):
                    raise ValueError(f"invalid regular strip on OBJ {ob.index}")
                a, b, c = line[:-2], line[1:-1], line[2:]
                count += int(np.sum((a != b) & (a != c) & (b != c)))
    return count


def measure_joints(cat, xpr):
    """Implied bone-b origin in bone-a space per (a, b) joint (identity frames)."""
    require_numpy()
    objs = parse_xpr(xpr)[3]
    d = u32(cat, 16)
    q = d
    out = {}
    while u32(cat, q):
        o = u32(cat, q)
        q += 4
        if o == 1:
            continue
        r = d + o
        ib, fb = d + u32(cat, r), d + u32(cat, r + 4)
        obj, a, b = cat[r + 8], cat[r + 9], cat[r + 10]
        blk = np.frombuffer(cat, "<f4", (ib - fb) // 4, fb).reshape(-1, 4)
        vn, vo = objs[obj].slots[0][:2]
        v = np.frombuffer(xpr, "<f4", vn * 8, vo).reshape(vn, 8)
        ring, ts, partial, p, nlisted = 10, [], [], ib, 0
        r0, r1 = blk[6, :3], blk[7, :3]
        while True:
            w = u32(cat, p)
            p += 4
            if w == 0 or w > 16:
                break
            while True:
                lst = []
                while u32(cat, p) != 0xFFFFFFFF:
                    lst.append(u32(cat, p) // 32)
                    p += 4
                p += 4
                if not lst:
                    break
                nlisted += len(lst)
                pr = blk[ring, :3]
                ring += 2
                if w == 16:
                    ts.append(v[lst[0], :3] - pr)
                else:
                    al = w / 16
                    partial.append((v[lst[0], :3] - pr - (1 - al) * r0 - al * r1) / al)
        ts_arr = np.array(ts)
        pt_arr = np.array(partial) if partial else np.zeros((0, 3))
        out[(a, b)] = (
            ts_arr.mean(0) if len(ts_arr) else None,
            ts_arr.std(0).max() if len(ts_arr) else None,
            len(ts_arr),
            pt_arr.mean(0) if len(pt_arr) else None,
            pt_arr.std(0).max() if len(pt_arr) else None,
            vn,
            nlisted,
        )
    return out


def convert_doa3_pair(src_xpr, src_cat, stock_xpr, stock_cat, *, allow_big_xpr=False, no_physics=False):
    """Convert one DOA3 (xpr, cat) pair into a verified plain DOA2U (xpr, cat) pair."""
    require_numpy()
    cat_in = plain_doa3_cat(src_cat)
    opts = SimpleNamespace(no_physics=no_physics, no_apa=False, fill_alternatives=False)
    frames, _W, _groups = object_frames(cat_in, 0)
    out_xpr, _ = convert_xpr(src_xpr, frames, read_material_colors(cat_in))
    with contextlib.redirect_stdout(io.StringIO()):
        out_cat = convert_cat(cat_in, stock_cat, out_xpr, opts)
    out_xpr, out_cat = fit_doa3_eyes(out_xpr, out_cat, stock_xpr, stock_cat)

    # Structural verification before writing any output.
    before_tris, after_tris = triangle_count(src_xpr), triangle_count(out_xpr)
    if before_tris != after_tris:
        raise ValueError(f"triangle count changed: {before_tris} -> {after_tris}")
    if pose_tables(out_cat) != pose_tables(stock_cat):
        raise ValueError("pose tables do not match template")
    out_apv = apv_sets(out_cat)
    ref_apv = apv_sets(stock_cat)
    if [len(s[3]) for s in out_apv] != [len(s[3]) for s in ref_apv]:
        raise ValueError("APV shape counts do not match template")
    objs = parse_xpr(out_xpr)[3]
    for ob in objs:
        for m in ob.mats:
            if not np.isfinite(m.colors).all():
                raise ValueError(f"non-finite material color on OBJ {ob.index}")
    for k, (mesh, flip, pi, ps, ni, ns) in enumerate(out_apv):
        if bool(flip) != (k == 1):
            raise ValueError(f"APV set {k} mirror flag {flip} violates DOA2U convention")
        vn, vo = objs[mesh].slots[0][:2]
        verts = np.frombuffer(out_xpr, "<f4", vn * 8, vo).reshape(-1, 8)
        sign = np.array([-1, 1, 1]) if flip else 1
        if not np.isfinite(ps).all() or not np.array_equal(ps[0] * sign, verts[pi, :3]):
            raise ValueError(f"APV set {k} rest positions do not match vertices")
        if len(ni):
            if not np.isfinite(ns).all() or ni.max() >= vn:
                raise ValueError(f"APV set {k} normals invalid")
            if not np.array_equal(ns[0] * sign, verts[ni, 3:6]):
                raise ValueError(f"APV set {k} rest normals do not match vertices")

    header_size = u32(out_xpr, 8)
    data_size = len(out_xpr) - header_size
    if allow_big_xpr:
        if header_size > XPR_SLOT_LIMIT or data_size > XPR_DATA_LIMIT:
            raise ValueError(f"XPR exceeds big-XPR limits (header={header_size}, data={data_size})")
    elif len(out_xpr) > XPR_SLOT_LIMIT:
        raise ValueError(f"XPR size {len(out_xpr)} exceeds 2 MiB slot (pass allow_big_xpr=True)")
    if len(out_cat) > CAT_LIMIT:
        raise ValueError(f"CAT size {len(out_cat)} exceeds limit {CAT_LIMIT}")
    check_physics_limits(out_cat)
    return out_xpr, out_cat
