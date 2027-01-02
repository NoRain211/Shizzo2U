# SPDX-License-Identifier: GPL-3.0-or-later
"""DOA3 Section-B physics bone-frame conversion and head/eye bone alignment."""
import struct

try:
    import numpy as np
except ImportError:
    np = None

from costume_doa4_rig import PARENT, WRIST, measure_stock_offsets
from costume_format import (
    apv_sets,
    cat_section_end,
    pack_apv_section,
    parse_xpr,
    read_joints,
    require_numpy,
    u16,
    u32,
)

# DOA3 numbers the second forearm segments 19/20; DOA2U lists them as 0x80/0x81.
FOREARM2_LIST = {19: 0x80, 20: 0x81}

# DOA2U capsule handlers (0x4d290/0x4c4d0/0x4c770) pair span axis 0 with (z, y),
# 1 with (x, z), and 2 with (x, y).
CAP_UV = ((2, 1), (0, 2), (0, 1))


def parse_physics_dir(phys):
    """Parse Section-B directory into (eff_entries [(kind, eff_kind, off)], collider_list_offs)."""
    eff_entries, lists = [], set()
    q, prev_kind = 0, None
    while q + 8 <= len(phys) and u32(phys, q) != 0xFF:
        kind, off = u32(phys, q), u32(phys, q + 4)
        q += 8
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
    return eff_entries, sorted(lists)


def _iter_collider_offsets(phys, lists):
    """Yield each unique 28-byte collider record offset across `lists`."""
    seen = set()
    for at in lists:
        while at + 28 <= len(phys) and phys[at + 1] != 0xFF:
            if at not in seen:
                seen.add(at)
                yield at
            at += 28


def _iter_grid_nodes(phys, p58, need, *, strict=False, bone=0):
    """Yield byte offsets of non-sentinel 4-float nodes in a kind-2 cloth grid block."""
    sentinels, p = 0, p58
    while sentinels < need and p + 16 <= len(phys):
        if abs(struct.unpack_from("<f", phys, p)[0]) >= 900.0:
            sentinels += 1
        else:
            yield p
        p += 16
    if strict and sentinels != need:
        raise ValueError(f"cloth grid nodes at {p58:#x} on bone {bone} ended early ({sentinels}/{need})")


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


def _rotate_axis_unit(M, axis_in, label, bone):
    e_out = M[:, axis_in]
    axis_out = int(np.argmax(np.abs(e_out)))
    if abs(abs(e_out[axis_out]) - 1.0) > 1e-4:
        raise ValueError(f"{label} on turned bone {bone}")
    return axis_out, e_out[axis_out]


def _rotate_collider(physics, at, bone, M):
    shape = physics[at + 1]
    values = struct.unpack_from("<6f", physics, at + 4)
    if shape in (2, 6) and values[0] in (0.0, 1.0, 2.0):
        axis_in = int(values[0])
        u_in, v_in = CAP_UV[axis_in]
        c_in = np.zeros(3)
        c_in[u_in], c_in[v_in] = values[1], values[2]
        axis_out, sign = _rotate_axis_unit(M, axis_in, f"collision shape {shape}", bone)
        c_out = M @ c_in
        lo, hi = sorted((sign * values[4], sign * values[5]))
        u_out, v_out = CAP_UV[axis_out]
        struct.pack_into("<6f", physics, at + 4, float(axis_out), c_out[u_out], c_out[v_out], values[3], lo, hi)
    elif shape == 7:
        cx, cy, r0, r1, z0, z1 = values
        axis_out, sign = _rotate_axis_unit(M, 2, "collision shape 7", bone)
        c_out = M @ np.array([cx, cy, 0.0])
        lo, hi = sorted((sign * z0, sign * z1))
        u_out, v_out = CAP_UV[axis_out]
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
        raise ValueError(f"collision shape {shape} on turned bone {bone}")


def _rotate_cloth_grid(physics, off, bone, M, seen_buf):
    b1_in = physics[off + 1]
    cols, rows = physics[off + 5], physics[off + 6]
    flags = u32(physics, off + 8)
    b1_out, sign = _rotate_axis_unit(M, b1_in, f"cloth grid axis {b1_in}", bone)
    physics[off + 1] = b1_out
    if -sign > 0.0:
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
            u_in, v_in = CAP_UV[ax_in]
            c_in = np.zeros(3)
            c_in[u_in], c_in[v_in] = struct.unpack_from("<2f", physics, p54 + 4)
            ax_out, p54_sign = _rotate_axis_unit(M, ax_in, f"cloth yaw axis {ax_in}", bone)
            c_out = M @ c_in
            u_out, v_out = CAP_UV[ax_out]
            struct.pack_into("<I2f", physics, p54, ax_out, c_out[u_out], c_out[v_out])
            f20, _f24, f28 = struct.unpack_from("<3f", physics, p54 + 0x20)
            if p54_sign < 0.0:
                f28 = -f28
                struct.pack_into("<f", physics, p54 + 0x28, f28)
            # cloth_turn_segment assumes a Z-aligned limb; keep yaw_active off if rotated off Z.
            if ax_out != 2 and abs(rows * f28) > f20:
                struct.pack_into("<f", physics, p54 + 0x20, abs(rows * f28) + 0.01)
    p58 = u32(physics, off + 0x58)
    if p58 and (flags & 0x100) == 0 and p58 not in seen_buf:
        seen_buf.add(p58)
        for p in _iter_grid_nodes(physics, p58, cols * rows, strict=True, bone=bone):
            nv = M @ np.array(struct.unpack_from("<3f", physics, p))
            struct.pack_into("<3f", physics, p, *nv)
    if bone in FOREARM2_LIST:
        physics[off + 2] = FOREARM2_LIST[bone]


def convert_physics(cat, W, *, no_physics=False):
    """Rotate DOA3 Section-B physics records sitting on turned limbs into DOA2U bone space."""
    require_numpy()
    if no_physics:
        return bytearray(struct.pack("<II", 0xFF, 0))
    b_start = u32(cat, 8)
    physics = bytearray(cat[b_start:cat_section_end(cat, b_start)])
    turned = {b for b, M in W.items() if not np.allclose(M, np.eye(3))}
    eff_entries, lists = parse_physics_dir(physics)

    for at in _iter_collider_offsets(physics, lists):
        bone = physics[at]
        if bone in turned:
            _rotate_collider(physics, at, bone, W[bone])
        if bone in FOREARM2_LIST:
            physics[at] = FOREARM2_LIST[bone]

    seen_off, seen_buf = set(), set()
    for _kind, ek, off in eff_entries:
        if off >= len(physics) or off in seen_off:
            continue
        seen_off.add(off)
        if ek == 1 and off + 0x30 <= len(physics) and physics[off + 1] in turned:
            bone = physics[off + 1]
            M = W[bone]
            for field in (0x14, 0x24):
                vec = M @ np.array(struct.unpack_from("<3f", physics, off + field))
                struct.pack_into("<3f", physics, off + field, *vec)
            if off + 0x60 <= len(physics):
                _rotate_chain_rest(physics, u32(physics, off + 0x5C), M, seen_buf)
            if bone in FOREARM2_LIST:
                physics[off + 1] = FOREARM2_LIST[bone]
        elif ek == 2 and off + 0x5C <= len(physics) and physics[off + 7] == 0xFF and physics[off + 2] in turned:
            _rotate_cloth_grid(physics, off, physics[off + 2], W[physics[off + 2]], seen_buf)
        elif ek == 3 and off + 4 <= len(physics) and physics[off + 3] in FOREARM2_LIST:
            physics[off + 3] = FOREARM2_LIST[physics[off + 3]]
        elif ek == 5 and off + 0x28 <= len(physics) and physics[off] in turned:
            first, last = u32(physics, off + 0x1C), u32(physics, off + 0x24)
            if not first < last <= len(physics) or (last - first) % 16:
                continue
            nodes = np.frombuffer(physics, "<f4", (last - first) // 4, first).reshape(-1, 4).copy()
            real = np.abs(nodes[:, 0]) < 900  # (999, 999, 999) sentinel rows stay untouched
            nodes[real, :3] = nodes[real, :3] @ W[physics[off]].T.astype(np.float32)
            physics[first:last] = nodes.tobytes()
            if off + 0x2C <= len(physics):
                _rotate_chain_rest(physics, u32(physics, off + 0x28), W[physics[off]], seen_buf)

    return physics


# ---- Head-bone & eye alignment ----------------------------------------------

# Gravity of every knocked-off item on DOA3's other costumes.
ITEM_GRAVITY = 0.0023
# Stock Hitomi's bikini side ties (kor09): gravity, pull, carry; then rest scale, follow, wind, longest step.
TIE_FORCES = struct.pack("<3f", 0.015, 0.8, 0.2)
TIE_LIMITS = struct.pack("<4f", 0.8, 0.0, 0.4, 0.035)


def add_land_gravity(cat, stock_cat):
    """Give weight to a costume DOA3 made for underwater (Hitomi's kor07): its hair, ties and items have none.

    Hair takes the forces of the stock strand with the same links, bone, length and root. A strand that bends an
    item (a flipper's blade) goes: it follows the foot even after the item is knocked off."""
    def section(data):
        base = u32(data, 8)
        physics = data[base:cat_section_end(data, base)]
        return base, physics, parse_physics_dir(physics)[0]

    def strands(data):
        base, physics, entries = section(data)
        for _kind, ek, off in entries:
            if ek in (0, 1) and off + (0x44 if ek else 0x34) <= len(physics):
                yield ek, base + off

    def key(data, at):
        length, *root = (struct.unpack_from("<f", data, at + field)[0] for field in (4, 0x14, 0x18, 0x1C))
        return data[at], data[at + 1], *(round(value, 4) for value in (length, *root))

    out = bytearray(cat)
    stock = {key(stock_cat, at): at for ek, at in strands(stock_cat) if ek == 1}
    for ek, at in strands(cat):
        if ek == 0:
            _offset, throw, gravity = struct.unpack_from("<3f", cat, at + 4)
            if throw and not gravity:
                struct.pack_into("<f", out, at + 0xC, ITEM_GRAVITY)
            continue
        # A strand with a rest pull but no gravity is stiff on purpose.
        if struct.unpack_from("<f", cat, at + 8)[0] or struct.unpack_from("<f", cat, at + 0x34)[0]:
            continue
        twin = stock.get(key(cat, at))
        if twin is None:
            out[at + 8:at + 0x14], out[at + 0x34:at + 0x44] = TIE_FORCES, TIE_LIMITS
        else:
            out[at + 8:at + 0x14] = stock_cat[twin + 8:twin + 0x14]
            out[at + 0x24:at + 0x44] = stock_cat[twin + 0x24:twin + 0x44]

    base, physics, entries = section(cat)
    items = {u16(physics, off + 0x32) for _kind, ek, off in entries if ek == 0 and off + 0x34 <= len(physics)}

    def bends_item(ek, off):
        if ek != 1 or off + 0x50 > len(physics):
            return False
        draws = u32(physics, off + 0x4C)
        return (0 < draws <= len(physics) - 4 and u16(physics, draws) == 0xFFFE
                and u16(physics, draws + 2) in items)

    kept, headless = [], False
    for kind, ek, off in entries:
        if bends_item(ek, off):
            headless |= kind != 0xFE
            continue
        # An alternate (0xFE) takes the kind of the row before it, so one that lost its first row needs its own.
        kept.append((ek if headless else kind, off))
        headless = False
    kept += [(0xFF, 0)] * (len(entries) - len(kept))
    struct.pack_into(f"<{2 * len(kept)}I", out, base, *(value for entry in kept for value in entry))
    return bytes(out)


def _flood_fill(mask, seeds):
    """4-connected flood fill over True cells of `mask`, returning a visited boolean array."""
    H, W = mask.shape
    visited = np.zeros_like(mask)
    stack = []
    for r, col in seeds:
        if mask[r, col] and not visited[r, col]:
            visited[r, col] = True
            stack.append((r, col))
    while stack:
        r, col = stack.pop()
        for dr, dc in ((-1, 0), (1, 0), (0, -1), (0, 1)):
            nr, nc = r + dr, col + dc
            if 0 <= nr < H and 0 <= nc < W and mask[nr, nc] and not visited[nr, nc]:
                visited[nr, nc] = True
                stack.append((nr, nc))
    return visited


def _eye_metrics(xpr, cat):
    """Return (bone->obj map, left-eye radius, front z, box centre) from a DOA2U XPR/CAT."""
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
    return bm, r, ezmax, ec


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
        t0, t1, t2 = v[a[ok]], v[b[ok]], v[cc[ok]]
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
    zmax = np.full(len(qx), -1.0, dtype=np.float64)
    for start in range(0, len(P0), 256):
        end = start + 256
        p0, p1, p2 = P0[start:end], P1[start:end], P2[start:end]
        v2x = qx[:, None] - p0[None, :, 0]
        v2y = qy[:, None] - p0[None, :, 1]
        d20 = v2x * v0x[None, start:end] + v2y * v0y[None, start:end]
        d21 = v2x * v1x[None, start:end] + v2y * v1y[None, start:end]
        u = (d11[None, start:end] * d20 - d01[None, start:end] * d21) / denom[None, start:end]
        w = (d00[None, start:end] * d21 - d01[None, start:end] * d20) / denom[None, start:end]
        hit = (u >= -1e-4) & (w >= -1e-4) & (u + w <= 1.0001)
        zs = p0[None, :, 2] + u * (p2[None, :, 2] - p0[None, :, 2]) + w * (p1[None, :, 2] - p0[None, :, 2])
        np.maximum(zmax, np.where(hit, zs, -1.0).max(axis=1), out=zmax)
    zmax = zmax.reshape(len(ys), len(xs))
    solid = zmax > 0.0
    H, W = solid.shape
    border = [(r, c) for r in range(H) for c in (0, W - 1)] + [(r, c) for c in range(W) for r in (0, H - 1)]
    hole = (~solid) & (~_flood_fill(~solid, border))
    if not hole.any():
        return None
    remaining = hole.copy()
    best = np.empty((0, 2), dtype=int)
    for r, col in np.argwhere(hole):
        if not remaining[r, col]:
            continue
        comp_mask = _flood_fill(remaining, [(int(r), int(col))])
        remaining &= ~comp_mask
        comp = np.argwhere(comp_mask)
        if len(comp) > len(best):
            best = comp
    if len(best) < 15:
        return None
    rim_z = [
        zmax[r + dr, col + dc]
        for r, col in best
        for dr, dc in ((-1, 0), (1, 0), (0, -1), (0, 1))
        if 0 <= r + dr < H and 0 <= col + dc < W and solid[r + dr, col + dc]
    ]
    return np.array([float(xs[best[:, 1]].mean()), float(ys[best[:, 0]].mean()), float(np.median(rim_z))])


def _transform_xpr_obj(out_xpr, ob, delta, scale=1.0):
    """Scale and translate an XPR object's vertices and bounding spheres in-place."""
    vn, vo = ob.slots[0][:2]
    d32 = delta.astype(np.float32)
    s32 = np.float32(scale)
    v = np.frombuffer(out_xpr, "<f4", vn * 8, vo).reshape(vn, 8).copy()
    v[:, 0:3] = v[:, 0:3] * s32 + d32
    out_xpr[vo:vo + vn * 32] = v.tobytes()
    bc = np.array(ob.bound[:3], dtype=np.float32) * s32 + d32
    struct.pack_into("<4f", out_xpr, ob.off + 0x10, float(bc[0]), float(bc[1]), float(bc[2]), float(ob.bound[3] * scale))
    for m in ob.mats:
        mc = np.array(m.bound[:3], dtype=np.float32) * s32 + d32
        struct.pack_into("<4f", out_xpr, m.off + 0x10, float(mc[0]), float(mc[1]), float(mc[2]), float(m.bound[3] * scale))


def _shift_bone1_physics(out_cat, lift):
    """Translate Section-B physics colliders and records anchored to bone 1 (head) by `lift`."""
    b_start = u32(out_cat, 8)
    b_end = cat_section_end(out_cat, b_start)
    phys = out_cat[b_start:b_end]
    eff_entries, lists = parse_physics_dir(phys)
    lx, ly, lz = float(lift[0]), float(lift[1]), float(lift[2])

    for at in _iter_collider_offsets(phys, lists):
        if phys[at] != 1:
            continue
        shape = phys[at + 1]
        vals = list(struct.unpack_from("<6f", phys, at + 4))
        if shape in (2, 6) and vals[0] in (0.0, 1.0, 2.0):
            ax = int(vals[0])
            u_i, v_i = CAP_UV[ax]
            vals[1] += float(lift[u_i])
            vals[2] += float(lift[v_i])
            vals[4] += float(lift[ax])
            vals[5] += float(lift[ax])
        elif shape == 7:
            vals[0] += lx
            vals[1] += ly
            vals[4] += lz
            vals[5] += lz
        elif shape in (3, 4):
            vals[0] += lx
            vals[1] += ly
            vals[2] += lz
        elif shape in (0, 1, 5):
            vals[0] += lx
            vals[1] += lx
            vals[2] += ly
            vals[3] += ly
            vals[4] += lz
            vals[5] += lz
        else:
            continue
        struct.pack_into("<6f", phys, at + 4, *vals)

    bound, rigid = set(), set()
    seen_off, seen_buf = set(), set()
    lift32 = lift.astype(np.float32)
    for _kind, ek, off in eff_entries:
        if off >= len(phys) or off in seen_off:
            continue
        seen_off.add(off)
        if ek == 1 and off + 0x30 <= len(phys) and phys[off + 1] == 1:
            if off + 0x50 <= len(phys):
                if u32(phys, off + 0x44):
                    bound.add(phys[off + 2])
                binding = u32(phys, off + 0x4C)
                if binding and binding + 4 <= len(phys):
                    tag, obj = struct.unpack_from("<HH", phys, binding)
                    if tag in (0xFFFE, 0xFFFF):
                        bound.add(obj)
            root = np.array(struct.unpack_from("<3f", phys, off + 0x14)) + lift
            struct.pack_into("<3f", phys, off + 0x14, *root)
        elif ek == 2 and off + 0x5C <= len(phys) and phys[off + 7] == 0xFF and phys[off + 2] == 1:
            bound.add(phys[off + 4])
            cols, rows = phys[off + 5], phys[off + 6]
            flags = u32(phys, off + 8)
            p40 = u32(phys, off + 0x40)
            if p40 and p40 not in seen_buf:
                seen_buf.add(p40)
                roots = np.frombuffer(phys, "<f4", cols * 4, p40).reshape(cols, 4).copy()
                roots[:, :3] += lift32
                phys[p40:p40 + cols * 16] = roots.tobytes()
            p54 = u32(phys, off + 0x54)
            if p54 and p54 + 0x10 <= len(phys) and p54 not in seen_buf:
                seen_buf.add(p54)
                ax = u32(phys, p54)
                if ax in (0, 1, 2):
                    u_i, v_i = CAP_UV[ax]
                    c0, c1 = struct.unpack_from("<2f", phys, p54 + 4)
                    struct.pack_into("<2f", phys, p54 + 4, c0 + float(lift[u_i]), c1 + float(lift[v_i]))
            p58 = u32(phys, off + 0x58)
            if p58 and (flags & 0x100) == 0 and p58 not in seen_buf:
                seen_buf.add(p58)
                for q in _iter_grid_nodes(phys, p58, cols * rows):
                    vx, vy, vz = struct.unpack_from("<3f", phys, q)
                    struct.pack_into("<3f", phys, q, vx + lx, vy + ly, vz + lz)
        elif ek == 3 and off + 16 <= len(phys):
            rigid.add(struct.unpack_from("<H", phys, off)[0])
            if phys[off + 3] != 1:
                continue
            t3 = np.array(struct.unpack_from("<3f", phys, off + 4)) + lift
            struct.pack_into("<3f", phys, off + 4, *t3)
        elif ek == 5 and off + 0x28 <= len(phys) and phys[off] == 1:
            first, last = u32(phys, off + 0x1C), u32(phys, off + 0x24)
            if not first < last <= len(phys) or (last - first) % 16 or first in seen_buf:
                continue
            seen_buf.add(first)
            nodes = np.frombuffer(phys, "<f4", (last - first) // 4, first).reshape(-1, 4).copy()
            real = np.abs(nodes[:, 0]) < 900
            nodes[real, :3] += lift32
            phys[first:last] = nodes.tobytes()
    out_cat[b_start:b_end] = phys
    # Rigid attachments already move through their translation above.
    return bound - rigid


def _shift_head_bone(out_xpr, out_cat, lift):
    """Shift bone 1 (head) meshes, APV morphs, neck joint (1, 0), and bone-1 physics by lift."""
    objs = parse_xpr(out_xpr)[3]
    head_objs, extras = set(), set()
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
        elif tag == 7:
            while p < u32(out_cat, 8) and out_cat[p] != 0xFE:
                extras.add(out_cat[p])
                p += 1
        q += 8
    # Move the pinned vertices of extra meshes with their simulated hair or cloth.
    head_objs.update(extras & _shift_bone1_physics(out_cat, lift))
    for oi in head_objs:
        if oi < len(objs):
            _transform_xpr_obj(out_xpr, objs[oi], lift)

    m_off = u32(out_cat, 12)
    if primary_head is not None and out_cat[m_off:m_off + 3] == b"apv":
        m_end = cat_section_end(out_cat, m_off)
        d32 = lift.astype(np.float32)
        repacked = []
        changed = False
        for mesh, mir, pidx, pos_list, nidx, nrm_list in apv_sets(bytes(out_cat)):
            if mesh == primary_head and len(pidx) > 0:
                mir_vec = np.array([-1.0, 1.0, 1.0], dtype=np.float32) if mir else np.ones(3, dtype=np.float32)
                ld = d32 * mir_vec
                pos_list = [p + ld for p in pos_list]
                changed = True
            repacked.append((mesh | (0x80000000 if mir else 0), pidx, pos_list, nidx, nrm_list))
        if changed:
            new_apv = pack_apv_section(repacked)
            new_apv += bytes(-len(new_apv) % 4)
            delta_len = len(new_apv) - (m_end - m_off)
            out_cat[m_off:m_end] = new_apv
            if delta_len != 0:
                for i in (1, 2, 3, 4):
                    sec = u32(out_cat, 4 * i)
                    if sec >= m_end:
                        struct.pack_into("<I", out_cat, 4 * i, sec + delta_len)

    # Neck joint (a=1, b=0): keep pivots and torso-side weight-16 rings fixed;
    # blend intermediate rings linearly toward lift; shift static head-side verts by lift.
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


def fit_doa3_eyes(xpr, cat, stock_xpr, stock_cat):
    """Align DOA3 head eye openings onto the stock fighter's eye bones (via head-lift in Y/Z
    so eyeballs rotate around their own centers) and scale oversized DOA3 eyeballs to stock radius."""
    require_numpy()
    st_s = _eye_metrics(stock_xpr, stock_cat)
    st_d = _eye_metrics(xpr, cat)
    if not st_s or not st_d:
        return xpr, cat
    sbm, sr, sz, sec = st_s
    bm, dr, dz, dec = st_d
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
            _shift_head_bone(out_xpr, out_cat, np.array([0.0, -delta[1], -delta[2]]))
            eye_shift[0] += delta[0]
        else:
            eye_shift += delta

    if scale != 1.0 or np.linalg.norm(eye_shift) > 0.0015:
        objs = parse_xpr(out_xpr)[3]
        for bone, sx in ((17, 1.0), (21, -1.0)):
            _transform_xpr_obj(out_xpr, objs[bm[bone]], eye_shift * np.array([sx, 1.0, 1.0]), scale=scale)
    return bytes(out_xpr), bytes(out_cat)


# ---- DOA3 skeleton adaptation onto host DOA2U joint offsets ------------------

def _pack_sphere(points):
    center = (points.min(0) + points.max(0)) * 0.5
    radius = float(np.linalg.norm(points.astype(float) - center, axis=1).max()) if len(points) else 0.0
    return struct.pack("<4f", float(center[0]), float(center[1]), float(center[2]), radius + 1e-6)


def _rotate_normals(normals, rotations):
    """Apply per-vertex unit quaternions, retaining the authored shading and length."""
    axis = rotations[:, :3]
    twice = 2 * np.cross(axis, normals)
    return normals + rotations[:, 3:] * twice + np.cross(axis, twice)


def _adapt_mesh(out_xpr, ob, verts, delta):
    """Move a regular mesh, rotate its normals with the surface and update bounds."""
    vn, vo, inum, ioff = ob.slots[0]
    if not vn:
        return np.empty((0, 4))
    before = verts[:, :3].copy()
    verts[:, :3] += delta
    old = np.zeros((vn, 3))
    new = np.zeros_like(old)
    out_xpr[ob.off + 0x10:ob.off + 0x20] = _pack_sphere(verts[:, :3])
    idx = np.frombuffer(out_xpr, "<u2", inum, ioff)
    for m in ob.mats:
        start, count = m.tail[1], m.tail[2]
        seq = idx[start:start + count + 2]
        if m.tail[3] != 2 or len(seq) != count + 2 or seq.max() >= vn:
            raise ValueError(f"invalid regular strip on OBJ {ob.index}")
        out_xpr[m.off + 0x10:m.off + 0x20] = _pack_sphere(verts[seq, :3])
        a, b, c = seq[:-2], seq[1:-1], seq[2:]
        for xyz, total in ((before, old), (verts[:, :3], new)):
            faces = np.cross(xyz[b] - xyz[a], xyz[c] - xyz[a])
            faces[1::2] *= -1
            for corners in (a, b, c):
                np.add.at(total, corners, faces)

    # Shortest rotation between area-weighted normals. Degenerate or opposing
    # faces have no unique turn, so leave their authored normals alone.
    lengths = np.linalg.norm(old, axis=1) * np.linalg.norm(new, axis=1)
    turns = np.column_stack((np.cross(old, new), lengths + (old * new).sum(axis=1)))
    norm = np.linalg.norm(turns, axis=1)
    valid = norm > lengths * 1e-8
    turns[valid] /= norm[valid, None]
    turns[~valid] = 0
    verts[:, 3:6] = _rotate_normals(verts[:, 3:6], turns)
    out_xpr[vo:vo + vn * 32] = verts.tobytes()
    return turns


def _adapt_doa3_physics(out_cat, move_pt):
    """Adapt Section-B physics colliders and records using `move_pt(bone, xyz)`."""
    b_start = u32(out_cat, 8)
    b_end = cat_section_end(out_cat, b_start)
    phys = out_cat[b_start:b_end]
    eff_entries, lists = parse_physics_dir(phys)

    for at in _iter_collider_offsets(phys, lists):
        bone, shape = phys[at], phys[at + 1]
        v = np.array(struct.unpack_from("<6f", phys, at + 4), dtype=float)
        if shape in (0, 1, 5):
            p0 = move_pt(bone, v[0::2])
            p1 = move_pt(bone, v[1::2])
            lo, hi = np.minimum(p0, p1), np.maximum(p0, p1)
            v = np.array([lo[0], hi[0], lo[1], hi[1], lo[2], hi[2]])
        elif shape in (2, 6) and v[0] in (0.0, 1.0, 2.0):
            ax = int(v[0])
            u, w = CAP_UV[ax]
            p_lo, p_hi = np.zeros(3), np.zeros(3)
            p_lo[u] = p_hi[u] = v[1]
            p_lo[w] = p_hi[w] = v[2]
            p_lo[ax], p_hi[ax] = v[4], v[5]
            q_lo = move_pt(bone, p_lo)
            q_hi = move_pt(bone, p_hi)
            q_mid = 0.5 * (q_lo + q_hi)
            r = v[3]
            if r > 1e-6:
                mid = 0.5 * (p_lo + p_hi)
                pts = np.vstack([p_lo, p_lo, p_hi, p_hi, mid, mid])
                pts[0, w] += r
                pts[1, w] -= r
                pts[2, w] += r
                pts[3, w] -= r
                pts[4, u] += r
                pts[5, u] -= r
                qpts = move_pt(bone, pts)
                rw = 0.25 * (abs(qpts[0, w] - qpts[1, w]) + abs(qpts[2, w] - qpts[3, w]))
                ru = 0.5 * abs(qpts[4, u] - qpts[5, u])
                r = float(np.clip(min(ru, rw), 0.5 * r, 1.5 * r))
            lo, hi = sorted((float(q_lo[ax]), float(q_hi[ax])))
            v = np.array([float(ax), float(q_mid[u]), float(q_mid[w]), r, lo, hi])
        elif shape in (3, 4):
            v[:3] = move_pt(bone, v[:3])
        elif shape == 7:
            p_lo = np.array([v[0], v[1], v[4]])
            p_hi = np.array([v[0], v[1], v[5]])
            q_lo = move_pt(bone, p_lo)
            q_hi = move_pt(bone, p_hi)
            q_mid = 0.5 * (q_lo + q_hi)
            v[0], v[1] = q_mid[0], q_mid[1]
            v[4], v[5] = sorted((float(q_lo[2]), float(q_hi[2])))
        else:
            continue
        struct.pack_into("<6f", phys, at + 4, *v)

    seen_off, seen_buf, root_means = set(), set(), {}
    for _kind, ek, off in eff_entries:
        if off >= len(phys) or off in seen_off:
            continue
        seen_off.add(off)
        if ek == 1 and off + 0x30 <= len(phys):
            bone = phys[off + 1]
            root = move_pt(bone, struct.unpack_from("<3f", phys, off + 0x14))
            struct.pack_into("<3f", phys, off + 0x14, *root)
        elif ek == 2 and off + 0x5C <= len(phys) and phys[off + 7] == 0xFF:
            bone = phys[off + 2]
            cols, rows = phys[off + 5], phys[off + 6]
            flags = u32(phys, off + 8)
            p40 = u32(phys, off + 0x40)
            if p40 and p40 not in seen_buf:
                seen_buf.add(p40)
                roots = np.frombuffer(phys, "<f4", cols * 4, p40).reshape(cols, 4).copy()
                root_means[p40] = roots[:, :3].mean(0)
                roots[:, :3] = move_pt(bone, roots[:, :3]).astype(np.float32)
                phys[p40:p40 + cols * 16] = roots.tobytes()
            raw_root_mean = root_means.get(p40, np.zeros(3))
            p54 = u32(phys, off + 0x54)
            if p54 and p54 + 0x10 <= len(phys) and p54 not in seen_buf:
                seen_buf.add(p54)
                ax = u32(phys, p54)
                if ax in (0, 1, 2):
                    u_i, v_i = CAP_UV[ax]
                    c = np.zeros(3)
                    c[u_i], c[v_i] = struct.unpack_from("<2f", phys, p54 + 4)
                    c[ax] = float(raw_root_mean[ax])
                    qc = move_pt(bone, c)
                    struct.pack_into("<2f", phys, p54 + 4, float(qc[u_i]), float(qc[v_i]))
            p58 = u32(phys, off + 0x58)
            if p58 and (flags & 0x100) == 0 and p58 not in seen_buf:
                seen_buf.add(p58)
                for q in _iter_grid_nodes(phys, p58, cols * rows):
                    pt = move_pt(bone, struct.unpack_from("<3f", phys, q))
                    struct.pack_into("<3f", phys, q, *pt)
        elif ek == 3 and off + 16 <= len(phys):
            bone = phys[off + 3]
            t3 = move_pt(bone, struct.unpack_from("<3f", phys, off + 4))
            struct.pack_into("<3f", phys, off + 4, *t3)
        elif ek == 5 and off + 0x28 <= len(phys):
            bone = phys[off]
            first, last = u32(phys, off + 0x1C), u32(phys, off + 0x24)
            if not first < last <= len(phys) or (last - first) % 16 or first in seen_buf:
                continue
            seen_buf.add(first)
            nodes = np.frombuffer(phys, "<f4", (last - first) // 4, first).reshape(-1, 4).copy()
            real = np.abs(nodes[:, 0]) < 900
            if real.any():
                nodes[real, :3] = move_pt(bone, nodes[real, :3]).astype(np.float32)
            phys[first:last] = nodes.tobytes()
    out_cat[b_start:b_end] = phys


def adapt_doa3_skeleton(xpr, cat, target_offsets, source_offsets=None):
    """Stretch a converted DOA3 costume's limbs onto the host fighter's stock DOA2U joint offsets.

    `source_offsets` replaces the offsets measured from the costume's own joint meshes.
    """
    require_numpy()
    if not target_offsets:
        return xpr, cat
    src_offsets = dict(source_offsets or measure_stock_offsets(cat, xpr))
    errors = {
        a: (np.asarray(target_offsets[a], float) - src_offsets[a])
        if (a in src_offsets and a in target_offsets) else np.zeros(3)
        for a in PARENT
    }
    if max(np.linalg.norm(d) * 1000.0 for d in errors.values()) < 0.1:
        return xpr, cat

    old, new = {2: np.zeros(3)}, {2: np.zeros(3)}

    def build_origin(table, a, off_map):
        if a not in table:
            step = off_map.get(a)
            if step is None:
                step = np.zeros(3)
            table[a] = build_origin(table, PARENT[a], off_map) + step
        return table[a]

    old_steps = {a: src_offsets.get(a, target_offsets.get(a, np.zeros(3))) for a in PARENT}
    new_steps = {a: old_steps[a] + errors[a] for a in PARENT}
    for a in PARENT:
        build_origin(old, a, old_steps)
        build_origin(new, a, new_steps)

    ends = {4: 5, 8: 4, 10: 11, 14: 10, 6: 7, 7: 3, 12: 13, 13: 9, 24: 5, 25: 11, 0x80: 5, 0x81: 11}
    base_of = {24: 4, 25: 10, 0x80: 4, 0x81: 10}
    ny = float((old[1] - old[0])[1])
    sx = abs(float(old[8][0]))
    cy = float(old[0][1])

    def shift(a, xyz):
        xyz = np.atleast_2d(np.asarray(xyz, float))
        if a in ends:
            child = ends[a]
            axis = old[child] - old[base_of.get(a, a)]
            denom = float(axis @ axis)
            if denom <= 1e-12:
                return np.zeros_like(xyz)
            t = np.clip(xyz @ axis / denom, 0.0, 1.0)
            return t[:, None] * errors[child]
        if a == 0:
            y = np.clip(xyz[:, 1] / ny, 0.0, 1.0) if abs(ny) > 1e-6 else np.zeros(len(xyz))
            arm = np.where(xyz[:, 0:1] > 0, errors[8], errors[14])
            f = np.clip(np.abs(xyz[:, 0]) / sx, 0.0, 1.0) if sx > 1e-6 else np.zeros(len(xyz))
            return y[:, None] * (errors[1] + f[:, None] * (arm - errors[1]))
        if a == 2:
            thigh = np.where(xyz[:, 0:1] > 0, errors[6], errors[12])
            w = np.clip(xyz[:, 1] / cy, 0.0, 1.0) if abs(cy) > 1e-6 else np.zeros(len(xyz))
            return thigh + w[:, None] * (errors[0] - thigh)
        return np.zeros_like(xyz)

    def move_pt(bone, xyz):
        arr = np.asarray(xyz, float)
        return arr + shift(bone, arr.reshape(-1, 3)).reshape(arr.shape)

    out_xpr = bytearray(xpr)
    out_cat = bytearray(cat)
    objs = parse_xpr(out_xpr)[3]

    # Identify joint objects and bone-to-object assignments across HIGH, LOW, and ek=3 physics.
    # Dedicated tag 5 shadow prisms are normalized (y=0..1, z=-1..0) and must not be shifted.
    joint_objs = {
        obj for _r, fb, ib, obj, a, b in read_joints(out_cat)
        if fb < ib and a in PARENT and b == WRIST.get(a, PARENT[a])
    }
    obj_bone = {}
    q = 0x14
    while u32(out_cat, q):
        tag = u32(out_cat, q + 4)
        p = 0x14 + u32(out_cat, q)
        if tag in (1, 9):
            while out_cat[p]:
                if out_cat[p] == 1:
                    obj_bone.setdefault(out_cat[p + 2], out_cat[p + 1])
                p += 3
        q += 8
    b_start = u32(out_cat, 8)
    phys_ro = out_cat[b_start:cat_section_end(out_cat, b_start)]
    for _kind, ek, off in parse_physics_dir(phys_ro)[0]:
        if ek == 3 and off + 4 <= len(phys_ro):
            oi = struct.unpack_from("<H", phys_ro, off)[0]
            obj_bone.setdefault(oi, phys_ro[off + 3])

    obj_deltas = {}
    for oi, bone in obj_bone.items():
        if oi in joint_objs or oi >= len(objs):
            continue
        ob = objs[oi]
        vn, vo = ob.slots[0][:2]
        v = np.frombuffer(out_xpr, "<f4", vn * 8, vo).reshape(vn, 8).copy()
        dif = shift(bone, v[:, :3]).astype(np.float32)
        if not np.any(dif):
            continue
        turns = _adapt_mesh(out_xpr, ob, v, dif)
        obj_deltas[oi] = (v, dif, turns)

    # Adapt Section-D joint meshes, pivots (rows 6..9), and ring rows (10..).
    for _r, fb, ib, joint_obj, a, b in read_joints(out_cat):
        if fb >= ib or a not in PARENT or b != WRIST.get(a, PARENT[a]) or joint_obj >= len(objs):
            continue
        parent = PARENT[a]
        ob = objs[joint_obj]
        vn, vo = ob.slots[0][:2]
        v = np.frombuffer(out_xpr, "<f4", vn * 8, vo).reshape(vn, 8).copy()
        block = np.frombuffer(out_cat, "<f4", (ib - fb) // 4, fb).reshape(-1, 4).copy()
        w_of = np.zeros(vn, dtype=np.float64)
        rings = []
        ring, p = 10, ib
        while ring < len(block):
            weight = u32(out_cat, p)
            p += 4
            if weight == 0 or weight > 16:
                break
            while True:
                idxs = []
                while True:
                    voff = u32(out_cat, p)
                    p += 4
                    if voff == 0xFFFFFFFF:
                        break
                    idx = voff // 32
                    w_of[idx] = float(weight)
                    idxs.append(idx)
                if not idxs:
                    break
                rings.append((weight, ring, idxs))
                ring += 2
        dif_a = shift(a, v[:, :3])
        dif_b = shift(parent, v[:, :3] + (old[a] - old[parent])) - errors[a]
        t = w_of[:, None] / 16.0
        dif = ((1.0 - t) * dif_a + t * dif_b).astype(np.float32)
        turns = _adapt_mesh(out_xpr, ob, v, dif)
        obj_deltas[joint_obj] = (v, dif, turns)

        block[6, :3] += shift(a, block[6, :3])[0]
        block[9, :3] += shift(a, block[9, :3])[0]
        block[7, :3] += shift(parent, block[7, :3])[0]
        block[8, :3] += shift(parent, block[8, :3])[0]
        new_delta = new[parent] - new[a]
        if rings:
            rows = [row + 1 for _, row, _ in rings]
            indices = [idxs[0] for _, _, idxs in rings]
            block[rows, :3] = _rotate_normals(block[rows, :3], turns[indices])
        for weight, ring_row, idxs in rings:
            v_pos = v[idxs[0], :3].astype(float)
            if weight == 16:
                block[ring_row, :3] = v_pos - new_delta
            else:
                tw = weight / 16.0
                block[ring_row, :3] = v_pos - (1.0 - tw) * block[6, :3] - tw * (block[7, :3] + new_delta)
        out_cat[fb:ib] = block.astype("<f4").tobytes()

    # Keep APV morph sets (e.g. chest on bone 0) synchronized with adapted mesh vertices.
    m_off = u32(out_cat, 12)
    if obj_deltas and out_cat[m_off:m_off + 3] == b"apv":
        m_end = cat_section_end(out_cat, m_off)
        repacked = []
        changed = False
        for mesh, mir, pidx, pos_list, nidx, nrm_list in apv_sets(bytes(out_cat)):
            if mesh in obj_deltas and (len(pidx) or len(nidx)):
                verts_new, delta, turns = obj_deltas[mesh]
                mir_vec = np.array([-1.0, 1.0, 1.0], dtype=np.float32) if mir else np.ones(3, dtype=np.float32)
                d_sel = delta[pidx] * mir_vec
                new_pos = [verts_new[pidx, :3] * mir_vec]
                new_pos.extend(p + d_sel for p in pos_list[1:])
                pos_list = new_pos
                if len(nidx):
                    nrm_list = [verts_new[nidx, 3:6] * mir_vec] + [
                        _rotate_normals(n * mir_vec, turns[nidx]) * mir_vec for n in nrm_list[1:]
                    ]
                changed = True
            repacked.append((mesh | (0x80000000 if mir else 0), pidx, pos_list, nidx, nrm_list))
        if changed:
            new_apv = pack_apv_section(repacked)
            new_apv += bytes(-len(new_apv) % 4)
            delta_len = len(new_apv) - (m_end - m_off)
            out_cat[m_off:m_end] = new_apv
            if delta_len != 0:
                for i in (1, 2, 3, 4):
                    sec = u32(out_cat, 4 * i)
                    if sec >= m_end:
                        struct.pack_into("<I", out_cat, 4 * i, sec + delta_len)

    _adapt_doa3_physics(out_cat, move_pt)
    return bytes(out_xpr), bytes(out_cat)
