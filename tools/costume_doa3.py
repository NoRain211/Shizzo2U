# SPDX-License-Identifier: GPL-3.0-or-later
"""Convert a Dead or Alive 3 costume (compact MDL .xpr + v1 .cat) to DOA2U layout.

DOA2U uses regular MDL .xpr containers and 0x20 .cat files. A decrypted stock
DOA2U costume of the same host fighter supplies the 'apa' pose-to-shape block,
shape numbering, eye-bone alignment target, and fallback face shapes.
"""
import struct

try:
    import numpy as np
except ImportError:
    np = None

from costume_doa3_physics import (
    FOREARM2_LIST,
    adapt_doa3_skeleton,
    convert_physics,
    fit_doa3_eyes,
    parse_physics_dir,
)
from costume_doa4_rig import measure_stock_offsets
from costume_format import (
    CAT_LIMIT,
    XPR_DATA_LIMIT,
    XPR_SLOT_LIMIT,
    apa_block,
    apv_sets,
    cat_section_end,
    check_physics_limits,
    doa3_section_a_tags,
    f32s,
    joint_rotation,
    nearest,
    pack_apv_section,
    parse_xpr,
    plain_doa3_cat,
    pose_tables,
    read_joints,
    require_numpy,
    rgba8,
    strip_sign,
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
# DOA2U's runtime fighter material override table (0x5cfa0 -> 0x64c9c0) matches
# standard female skin on truncated specular tag 0xFF191926 (0.15, 0.10, 0.10).
_DOA2U_SKIN_SPEC_KEY = 0xFF191926
# DOA3 numbers the second forearm segments 19/20; DOA2U names their frames 24/25 in wrist joints.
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


def read_material_overrides(cat):
    """Ordered (kind, obj, mat, flag, 17 colour floats) records from a DOA3 .cat section A material table."""
    a = u32(cat, 4)
    end = cat_section_end(cat, a)
    words, mat_off, tag4_off = doa3_section_a_tags(cat, a, end)
    stop = min(end, a + tag4_off) if tag4_off is not None else end
    if mat_off is None:
        if 3 not in words:
            return []
        q = a + u32(cat, a + 8)
        while q < stop and cat[q] != 0xFF:
            q += 1
        q = (q + 4) & ~3
    else:
        q = a + mat_off
    out = []
    while q < stop and cat[q] != 0xFF:
        if q + 0x4C > stop:
            raise ValueError("invalid material record")
        kind, obj, mat, flag = struct.unpack_from("<4H", cat, q)
        if kind not in (1, 2, 3):
            raise ValueError("invalid material record")
        out.append((kind, obj, mat, flag, f32s(cat, q + 8, 17)))
        q += 0x4C
    return out


def resolve_material_colors(objs, overrides):
    """Resolve DOA3 .cat material overrides against XPR objects by specular RGB.

    Matches DOA3's runtime material patcher (default.xbe 0x495e0): kind 1
    patches only (obj, mat); kind 2 patches every material on obj sharing
    (obj, mat)'s current specular RGB; kind 3 patches every material across
    all objects sharing that specular RGB. Out-of-range (obj, mat) records
    are skipped.
    """
    by_obj = {ob.index: ob for ob in objs}
    cur = {(ob.index, k): m.colors for ob in objs for k, m in enumerate(ob.mats)}
    for kind, obj, mat, _flag, colors in overrides:
        key = (obj, mat)
        if key not in cur:
            continue
        if kind == 1:
            cur[key] = colors
        elif kind == 2:
            ref_spec = cur[key][8:11]
            for k in range(len(by_obj[obj].mats)):
                if cur[(obj, k)][8:11] == ref_spec:
                    cur[(obj, k)] = colors
        elif kind == 3:
            ref_spec = cur[key][8:11]
            for ob in objs:
                for k in range(len(ob.mats)):
                    if cur[(ob.index, k)][8:11] == ref_spec:
                        cur[(ob.index, k)] = colors
    return cur


def bind_rotations(cat):
    """bone -> 3x3 (bone frame -> character frame) chained from the unturned hips (bone 2)."""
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
    for b, M in _canonical_w().items():
        W.setdefault(b, M)
    for eye in EYE_BONES:
        W[eye] = W[1]
    for seg, arm in FOREARM_OF.items():
        W.setdefault(seg, W[arm])
    return W


def object_frames(cat):
    """(OBJ -> rotation matrix, bone -> rotation matrix, section-A OBJ groups)."""
    groups = read_lists(cat)
    W = bind_rotations(cat)
    turned = {b for b, M in W.items() if not np.allclose(M, np.eye(3))}
    frames = {}
    # Tag 5 (0xF8) shadow prisms use fixed capsule axes (x=width, y=0..1 along bone,
    # z=-1..0 light extrusion), not bone-local limb axes; rotating them by W[bone]
    # turns leg/arm shadow volumes sideways by 90 deg and causes self-shadowing.
    for marker, bones in ((HIGH, range(15)), (LOW, range(15)), (EYES, EYE_BONES), (FOREARM2, (19, 20))):
        for obj, bone in zip(groups.get(marker, ()), bones):
            frames[obj] = W[bone]
    for _r, fb, ib, obj, a, _b in read_joints(cat):
        if fb < ib:
            frames[obj] = W[FOREARM_OF.get(a, a)]
    b_start = u32(cat, 8)
    if b_start and b_start < len(cat):
        phys = cat[b_start:cat_section_end(cat, b_start)]
        eff_entries, _ = parse_physics_dir(phys)
        for _kind, ek, off in eff_entries:
            if ek == 3 and off + 4 <= len(phys) and phys[off + 3] in turned:
                obj = struct.unpack_from("<H", phys, off)[0]
                frames.setdefault(obj, W[phys[off + 3]])
    return frames, W, groups


def opaque_alpha_textures(src):
    """Indices of DXT5 textures whose alpha never drops below 200 (treated as opaque in DOA2U)."""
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
        # With a0 <= a1 the block has codes 6 (alpha 0) and 7 (alpha 255); only 6 is transparent.
        if np.minimum(a0, a1).min() >= 200 and not ((a0 <= a1)[:, None] & (used == 6)).any():
            out.add(index)
    return out


def material_strip(v, ind, strips, end):
    """Stitch DOA3 material strips into one DOA2U strip wound along vertex normals."""
    out, sign = [], -1
    for (_bytes, start, count, _cull), stop in zip(strips, [s[1] for s in strips[1:]] + [end]):
        if count == 0 or count >= 0x10000:
            continue
        if stop - count - 2 < start:
            raise ValueError(f"strip at {start} overruns the next")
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


def _stock_skin_colors(stock_xpr, stock_cat):
    """Return the stock DOA2U template's bone-1 opaque skin colors when tagged 0xFF191926."""
    q = 0x14
    head_obj = None
    while q + 8 <= len(stock_cat) and u32(stock_cat, q):
        if u32(stock_cat, q + 4) == 1:
            p = 0x14 + u32(stock_cat, q)
            while p + 3 <= len(stock_cat) and stock_cat[p]:
                if stock_cat[p] == 1 and stock_cat[p + 1] == 1:
                    head_obj = stock_cat[p + 2]
                    break
                p += 3
            break
        q += 8
    if head_obj is None:
        return None
    objs = parse_xpr(stock_xpr)[3]
    if head_obj >= len(objs):
        return None
    for m in objs[head_obj].mats:
        if not (m.id & 1):
            return tuple(m.colors) if m.w6c == _DOA2U_SKIN_SPEC_KEY else None
    return None


def _doa3_skin_color_targets(objs, groups, resolved, stock_skin):
    """Return (obj_idx, mat_idx) opaque DOA3 skin materials to match stock DOA2U skin.

    DOA3's .cat skin overrides (e.g. Kasumi spec (0.66, 0.70, 0.74), power 13,
    ambient (0.95, 0.90, 0.90)) were tuned for DOA3's stage lights and produce
    harsh cool highlights under DOA2U's lighting. Only remap untinted skin
    (resolved diffuse RGB == (1, 1, 1)) against a 0xFF191926 stock template so
    deliberate skin tints (e.g. Tina) never pick up a face-vs-body seam.
    """
    if stock_skin is None:
        return set()
    high = groups.get(HIGH, ())
    if len(high) <= 1 or high[1] >= len(objs):
        return set()
    head = objs[high[1]]
    raw_spec = None
    head_key = None
    for k, m in enumerate(head.mats):
        if not (m.w8 & 1):
            raw_spec = m.colors[8:11]
            head_key = (head.index, k)
            break
    if raw_spec is None or head_key not in resolved:
        return set()
    head_col = resolved[head_key]
    if any(abs(c - 1.0) > 1e-4 for c in head_col[0:3]):
        return set()
    return {
        (ob.index, k)
        for ob in objs
        for k, m in enumerate(ob.mats)
        if not (m.w8 & 1)
        and m.colors[8:11] == raw_spec
        and (ob.index, k) in resolved
        and all(abs(c - 1.0) <= 1e-4 for c in resolved[(ob.index, k)][0:3])
    }


def convert_xpr(src, frames, overrides, *, skin_colors=None, skin_targets=None):
    """Convert a DOA3 compact MDL XPR0 into DOA2U's regular MDL XPR0 layout."""
    _res, mdl, mdlsize, objs = parse_xpr(src)
    if not all(ob.compact for ob in objs):
        raise ValueError("not a compact (DOA3) model")
    colors_of = resolve_material_colors(objs, overrides)
    skin_set = skin_targets or ()
    out_data = bytearray(src)
    header = u32(src, 8)
    solid = opaque_alpha_textures(src)
    blob = bytearray(src[:objs[0].off])
    struct.pack_into("<I", blob, mdl + 12, 0)
    new_offsets, fix_vo = [], []
    for ob in objs:
        vn, vo, inum, io = ob.slots[0]
        if any(s[0] for s in ob.slots[1:]):
            raise ValueError(f"OBJ {ob.index} uses another vertex slot")
        R = frames.get(ob.index)
        if R is not None and not np.allclose(R, np.eye(3)):
            v = np.frombuffer(out_data, "<f4", vn * 8, vo).reshape(vn, 8).copy()
            rt = R.T.astype(np.float32)
            v[:, 0:3] = v[:, 0:3] @ rt
            v[:, 3:6] = v[:, 3:6] @ rt
            out_data[vo:vo + vn * 32] = v.tobytes()

        def turned(bound):
            c = np.array(bound[:3]) if R is None else R @ np.array(bound[:3])
            return struct.pack("<4f", *c, bound[3])

        source = np.frombuffer(src, "<f4", vn * 8, vo).reshape(vn, 8)
        ind = np.frombuffer(src, "<u2", inum, io)
        mats, indices = bytearray(), []
        for k, m in enumerate(ob.mats):
            if m.slot != 0:
                raise ValueError(f"OBJ {ob.index} material on slot {m.slot}")
            is_stock_skin = skin_colors is not None and (ob.index, k) in skin_set
            colors = list(skin_colors if is_stock_skin else colors_of.get((ob.index, k), m.colors))
            colors[11] = 1.0  # DOA2U's specular carries an alpha DOA3 leaves at 0
            next_start = next((n.strips[0][1] for n in ob.mats[k + 1:] if n.strips), inum)
            strip = material_strip(source, ind, m.strips, next_start)
            if len(strip) < 3:
                continue
            blend = m.w8 & 1 and not (m.tex and m.tex[0][0] in solid)
            # DOA3 mode 2 disables depth writes for overlays such as Ein's second hair layer.
            flags = (m.wc & 1) | (8 if m.w8 >> 16 == 2 else 0)
            spec_tag = _DOA2U_SKIN_SPEC_KEY if is_stock_skin else (rgba8(colors[8:11]) | 0xFF000000)
            rec = struct.pack("<4I", 0x80000000 | blend, 0x80 + 16 * m.ntex, 0, flags)
            rec += turned(m.bound) + struct.pack("<17f", *colors)
            rec += struct.pack("<3I", m.ntex, 3 if m.w20 == 0 else 1, spec_tag)
            for tex, _unit, kind, tflags in m.tex:
                if kind == 1 and not blend:
                    kind = 0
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
        blob += head + mats + struct.pack("<II", 0, 0x12345678) + struct.pack(f"<{inum}H", *indices)
    for i, off in enumerate(new_offsets):
        struct.pack_into("<I", blob, 0x28 + 4 * i, off)
    if len(blob) % 4:
        blob += b"\0" * (4 - len(blob) % 4)
    struct.pack_into("<I", blob, mdl - 4, len(blob) - mdl)
    directory = src[mdl + mdlsize:header]
    end = directory.rstrip(b"\0")
    blob += directory[:len(end) + (-len(end)) % 4]
    new_header = max(header, (len(blob) + 0x7FF) & ~0x7FF)
    delta = new_header - header
    for at in fix_vo:
        struct.pack_into("<I", blob, at, u32(blob, at) + delta)
    blob += b"\0" * (new_header - len(blob))
    struct.pack_into("<II", blob, 4, len(src) + delta, new_header)
    return bytes(blob) + bytes(out_data[header:])


def hand_set(count, table, keys3, pos_entry, nrm_entry, verts, R, mirror, sizes):
    """Map DOA3 hand morph shapes into the DOA2U template's pose numbering."""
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
            n = (nch[0] + nch[k + 1]) / 32767.0
            norms = np.linalg.norm(n, axis=1, keepdims=True)
            unit = np.divide(n, norms, out=np.zeros_like(n), where=norms > 1e-6)
            rot = (unit @ R.T)[ngi]
            zero = norms[ngi, 0] <= 1e-6
            if zero.any():
                rot[zero] = verts[ni[zero], 3:6]
            nrm[s] = rot
    if mirror:  # + 0.0 avoids negative zeros so mirrored bytes match the opposite hand
        pos = [p * (-1, 1, 1) + 0.0 for p in pos]
        nrm = [n * (-1, 1, 1) for n in nrm]
    return vi, pos, ni, nrm


def face_set(tpos, entry, verts, R, tol=0.002, chest=False):
    """Match DOA3 face/chest shapes to template shapes by cosine similarity, with template fallback."""
    groups, ch = entry
    rest = (ch[0] / 32768.0) @ R.T
    deltas = [(c / 32768.0) @ R.T for c in ch[1:]]
    if chest and len(deltas) == 2:
        fixed = np.all(deltas[0] == deltas[1], axis=1)
        for delta in deltas:
            delta[fixed] = 0
    grouped = np.concatenate(groups)
    gi = np.repeat(np.arange(len(groups)), [len(g) for g in groups])
    if grouped.max() >= len(verts) or np.abs(rest[gi] - verts[grouped, :3]).max() > 1e-3:
        # Modded meshes sometimes add vertices before the original head/chest.
        vd, vn = nearest(rest, verts[:, 0:3])
        matched = np.nonzero(vd < 1e-3)[0]
        if not len(matched) or np.median(nearest(verts[:, 0:3], rest)[0]) > 1e-3:
            raise ValueError("face shapes do not sit on the mesh")
        grouped, gi = matched, vn[matched]
    dist, near = nearest(tpos[0], verts[:, 0:3])
    extra = np.setdiff1d(np.nonzero(dist < tol)[0], grouped)
    vi = np.concatenate([grouped, extra])
    d_rest, near_rest = nearest(tpos[0], rest)
    # Ignore unmatched brow vertices when identifying the authored blink.
    mask = d_rest < tol
    if mask.any():
        near_rest = near_rest[mask]
        candidates = [d[mask] for d in deltas]
    else:
        candidates = deltas
    pos = [verts[vi, 0:3]]
    for j in range(1, len(tpos)):
        t = tpos[j] - tpos[0]
        sample = t[near_rest]
        cos = [(sample * d).sum() / (np.linalg.norm(sample) * np.linalg.norm(d) or 1.0) for d in candidates]
        best = int(np.argmax(cos))
        move = np.zeros((len(vi), 3))
        if cos[best] >= 0.9:
            move[:len(grouped)] = deltas[best][gi]
        else:
            move[dist[vi] < tol] = t[near[vi]][dist[vi] < tol]
        pos.append(pos[0] + move)
    moved = np.any([np.any(p != pos[0], axis=1) for p in pos[1:]], axis=0)
    moved[0] |= not moved.any()
    return vi[moved], [p[moved] for p in pos]


def _repair_corrupt_hand_chunks(entries, pe, ne, pch, nch):
    """Repair corrupt single-hand pose chunks (e.g. Bass left-hand chunk 16) from the other hand."""
    other_pe, other_ne = (6, 8) if pe == 5 else (5, 7)
    pch_clean, nch_clean = list(pch), list(nch)
    for ci in range(1, len(pch_clean)):
        if np.abs(pch_clean[ci]).max() <= 10000:
            continue
        for dst, other_key in ((pch_clean, other_pe), (nch_clean, other_ne)):
            if ci >= len(dst):
                continue
            if other_key in entries and ci < len(entries[other_key][1]) and entries[other_key][1][ci].shape == dst[ci].shape:
                dst[ci] = entries[other_key][1][ci] * np.array([-1, 1, 1], dtype=dst[ci].dtype)
            else:
                dst[ci] = np.zeros_like(dst[ci])
    return pch_clean, nch_clean


def morph_section(template, cat, xpr, W, hands, head, chest, drawn_only=False):
    """Build DOA2U 'apv' shape sets in template order: right hand, left hand, eyes, mouth, chest."""
    tsets = apv_sets(template)
    if len(tsets) not in (4, 5):
        raise ValueError(f"template has {len(tsets)} morph sets")
    entries = lnk_entries(cat)
    tables = lnk_tables(cat) if entries else None
    hand_table = pose_tables(template)[0]
    objs = parse_xpr(xpr)[3]

    def vertices(obj):
        n, off = objs[obj].slots[0][:2]
        if objs[obj].nw:
            raise ValueError(f"weighted mesh {obj} cannot take shapes")
        return np.frombuffer(xpr, "<f4", n * 8, off).reshape(n, 8)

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
        if pe in entries:
            if ne is not None:
                pgroups, pch = entries[pe]
                ngroups, nch = entries[ne]
                pvi = np.concatenate(pgroups)
                pgi = np.repeat(np.arange(len(pgroups)), [len(g) for g in pgroups])
                rest = (pch[0] / 32768.0) @ W[bone].T
                bad_hand = pvi.max() >= len(verts) or (
                    (np.linalg.norm(rest[pgi] - verts[pvi, :3], axis=1) - nearest(rest, verts[pvi, :3])[0]).max() > 0.05
                )
                if not bad_hand:
                    pch_clean, nch_clean = _repair_corrupt_hand_chunks(entries, pe, ne, pch, nch)
                    own = np.array([len(g) for g in pgroups])
                    fits = lambda t: max(i for keys in tables[t].values() for i in keys) + 2 <= len(pch_clean)
                    if not fits(kt) and fits(5 - kt):
                        kt = 5 - kt
                    vi, pos, ni, nrm = hand_set(
                        count, hand_table, tables[kt], (pgroups, pch_clean),
                        (ngroups, nch_clean), verts, W[bone], k == 1, own if sizes is None else sizes,
                    )
                    used_hand = True
            else:
                vi, pos = face_set(tset[3], entries[pe], verts, W[bone], chest=pe == 3)
        if drawn_only and used_hand:
            _, _, n, off = objs[mesh].slots[0]
            drawn = np.frombuffer(xpr, "<u2", n, off)
            keep = np.isin(vi, drawn)
            vi, pos = vi[keep], [p[keep] for p in pos]
            if len(ni):
                keep = np.isin(ni, drawn)
                ni, nrm = ni[keep], [v[keep] for v in nrm]
        sets.append((mesh | (0x80000000 if k == 1 else 0), vi, pos, ni, nrm))
    return pack_apv_section(sets)


def seam_ring(cat, r, xpr, groups):
    """Convert DOA3 optional seam lists on side B into a DOA2U weight-16 ring."""
    flags = cat[r + 11]
    if flags & 0xF0 not in (0x10, 0x20, 0x30) or flags & 0x0F > 1:
        raise ValueError(f"unknown joint flags {flags:#x}")
    objs = parse_xpr(xpr)[3]
    obj, _a, b = cat[r + 8:r + 11]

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
    """Rotate DOA3 section-D joints into unturned DOA2U limb frames."""
    d = u32(cat, 16)
    out = bytearray(cat[d:cat_section_end(cat, d)])
    kept_offs = []
    dropped = False
    for r, fb, ib, _obj, a, b in read_joints(cat):
        if fb == ib:
            dropped = True
            continue  # mod-stubbed empty joint
        kept_offs.append(r - d)
        Wa = W[FOREARM_OF.get(a, a)]
        bb, b_out = forearm2_bone(a, b)
        Wb = W[bb]
        R = joint_rotation(cat, fb)
        if not np.allclose(Wa @ R @ Wb.T, np.eye(3), atol=1e-4):
            raise ValueError(f"joint {a}>{b} does not chain to an unturned frame")
        block = np.frombuffer(cat, "<f4", (ib - fb) // 4, fb).reshape(-1, 4).copy()
        for i in range(6):
            block[i] = (1.0 if i // 2 == 0 else 0.0, 1.0 if i // 2 == 1 else 0.0, 1.0 if i // 2 == 2 else 0.0, 0.0)
        for i, M in ((6, Wa), (7, Wb), (8, Wb), (9, Wa)):
            block[i, :3] = M @ block[i, :3]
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
            raise ValueError(f"joint {a}>{b}: {ring} ring rows of {len(block)} used")
        out[fb - d:ib - d] = block.astype("<f4").tobytes()
        if cat[r + 11] & 0xF0:
            nodes, indices = seam_ring(cat, r, xpr, read_lists(cat))
            out[r - d + 11] = 1
            out[r - d + 12:fb - d] = bytes(fb - r - 12)
            if nodes:
                out += bytes(-len(out) % 16)
                start = len(out)
                out += block[:10].tobytes() + nodes + block[10:].tobytes()
                struct.pack_into("<II", out, r - d, len(out), start)
                out += struct.pack("<I", 16) + indices + b"\xff" * 4 + cat[ib:q]
        elif cat[r + 11] == 0:
            out[r - d + 11] = 1
        if a in FOREARM2_JOINT:
            out[r - d + 9] = FOREARM2_JOINT[a]
        if b_out != b:
            out[r - d + 10] = b_out
    if dropped:
        table = b"".join(struct.pack("<I", o) for o in kept_offs) + b"\0\0\0\0"
        out[:len(table)] = table
    return bytes(out)


def convert_cat(cat, template, xpr, *, no_physics=False):
    """Assemble a DOA2U 0x20 CAT from a plain DOA3 CAT and stock template."""
    if u32(cat, 0) != 1:
        raise ValueError("scrambled or unknown .cat header")
    _frames, W, groups = object_frames(cat)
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
    base = 0x40

    def add(kind, data):
        pairs.append((base + len(body), kind))
        body.extend(data)

    add(3, t3)
    add(6, apa_block(template, base + len(body)))
    add(5, t5)
    if groups.get(EXTRA):
        add(7, t7)
    add(1, t1)
    add(9, t9)
    section = b"".join(struct.pack("<II", a, b) for a, b in pairs)
    section += bytes(base - len(section)) + bytes(body)
    section += bytes(-len(section) % 4)
    physics = convert_physics(cat, W, no_physics=no_physics)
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


def convert_doa3_pair(
    src_xpr,
    src_cat,
    stock_xpr,
    stock_cat,
    *,
    allow_big_xpr=False,
    no_physics=False,
    stock_offsets=None,
):
    """Convert one DOA3 (xpr, cat) pair into a verified plain DOA2U (xpr, cat) pair."""
    require_numpy()
    cat_in = plain_doa3_cat(src_cat)
    frames, _W, groups = object_frames(cat_in)
    overrides = read_material_overrides(cat_in)
    stock_skin = _stock_skin_colors(stock_xpr, stock_cat)
    skin_targets = set()
    if stock_skin is not None:
        src_objs = parse_xpr(src_xpr)[3]
        skin_targets = _doa3_skin_color_targets(
            src_objs, groups, resolve_material_colors(src_objs, overrides), stock_skin
        )
    out_xpr = convert_xpr(
        src_xpr, frames, overrides,
        skin_colors=stock_skin if skin_targets else None,
        skin_targets=skin_targets,
    )
    out_cat = convert_cat(cat_in, stock_cat, out_xpr, no_physics=no_physics)
    target_offsets = stock_offsets if stock_offsets is not None else dict(measure_stock_offsets(stock_cat, stock_xpr))
    out_xpr, out_cat = adapt_doa3_skeleton(out_xpr, out_cat, target_offsets)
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
