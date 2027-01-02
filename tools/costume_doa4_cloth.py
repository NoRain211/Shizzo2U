# SPDX-License-Identifier: GPL-3.0-or-later
"""DOA4 Section-B physics conversion and native MULTI_CLOTH (.mcl) exporter."""
import struct

try:
    import numpy as np
except ImportError:
    np = None

from costume_doa4_rig import moved_points
import costume_doa4_x360 as x360
from costume_format import MAX_CHAIN_LINKS, grid_fits, remap_model_object, require_numpy

# FUN_000587f0 (DOA2.xbe 0x587f0) has 80 kind-1 slots and 8 kind-FA copy records per fighter.
MAX_CHAINS = 80
MAX_COPIES = 8

# DOA2U capsule handlers (0x4d290/0x4c4d0/0x4c770) pair span axis 0 with (z, y),
# 1 with (x, z), and 2 with (x, y).
CAP_UV = ((2, 1), (0, 2), (0, 1))


def vertex_indices(model, obj, refs):
    """Translate packed source declaration/byte offsets to concatenated XPR indices."""
    require_numpy()
    source = getattr(model, "obj_source", None)
    if source is not None:
        which, mesh = source[int(obj)]
    else:
        which, mesh = int(obj >= model.base), obj % model.base
    x = model.sources[which]
    decls = x360.decls(x.d, x360.Chunk(x.d, x.chunks()["MdlGeo"].offs[mesh]))
    sizes = np.array([d[2] for d in decls])
    strides = np.array([d[4] for d in decls])
    decl = refs >> 24
    idx, rem = np.divmod(refs & 0xFFFFFF, strides[decl])
    if rem.any() or not (idx < sizes[decl]).all():
        raise ValueError(f"invalid vertex reference on OBJ {obj}")
    return (sizes.cumsum() - sizes)[decl] + idx


def records(cat, base):
    """Yield (kind, off, obj, data, tag) for DOA4 Section-B physics entries."""
    start, end = x360.u32s(cat, 8, 2)
    if not start:
        return
    data = cat[start:end or len(cat)]
    mode = None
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
            ptr, = x360.u32s(data, off + 76, 1)
            tag, obj = struct.unpack_from(">HH", data, ptr)
            if tag not in (65534, 65535):
                continue
        elif mode == 2:
            obj, = struct.unpack_from(">H", data, off + 4)
            if data[off + 2] == 128:
                continue
            tag = 2
        else:
            continue
        if obj & 0x1000:
            continue
        yield kind, off, obj + base, data, tag


def low_maps(model):
    """Yield (high_obj, low_obj, packed_refs) for DOA4 kind-FA high-to-low vertex copies."""
    for cat, base in reversed(model.cats):
        start, end = x360.u32s(cat, 8, 2)
        if not start:
            continue
        data = cat[start:end]
        for p in range(0, len(data), 8):
            if data[p] == 255:
                break
            if data[p] != 0xFA:
                continue
            at = x360.u32s(data, p + 4, 1)[0]
            tag, high, low, ix = struct.unpack_from(">HHH2xI", data, at)
            if tag != 0xFFFF:
                continue
            high = remap_model_object(model, high + base)
            low = remap_model_object(model, low + base)
            ends = np.flatnonzero(np.frombuffer(data, ">u4", offset=ix) == 0xFFFFFFFF)
            if not len(ends):
                raise ValueError("unterminated kind-FA copy list")
            raw = np.frombuffer(data, ">u4", offset=ix)[:ends[0]]
            source = np.zeros(len(raw), bool)
            pos = 0
            while pos < len(raw):
                source[pos] = True
                pos += 1
                while pos < len(raw) and raw[pos] & 1:
                    pos += 1
                if pos >= len(raw):
                    raise ValueError("trailing copy entry in kind-FA copy list")
                pos += 1
            copy = raw & 1
            for obj, keep in ((high, source), (low, ~source)):
                copy[keep] |= vertex_indices(model, obj, raw[keep] & 0xFFFFFFFE).astype(np.uint32) * 32
            yield high, low, copy.astype("<u4").tobytes()


def shorten(nodes, links, step, limit):
    """Resample a hanging chain to `limit` links of the same total length."""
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
    if row != links + 1:
        raise ValueError(f"chain link count mismatch ({row - 1} != {links})")
    for group in groups:
        out.extend(group)
        out.append(separator)
    return np.asarray(out, "<f4"), new_step


def node_rows(src, first, pins, seps):
    """Pinned rows, then nodes up to the given number of 999 separators."""
    rows = pins
    while seps:
        if struct.unpack_from(">f", src, first + 16 * rows)[0] == 999:
            seps -= 1
        rows += 1
    return np.frombuffer(src, ">f4", 4 * rows, first).reshape(-1, 4).astype("<f4")


def _filter_physics_entries(model):
    entries = list(model.entries)
    for i, e in enumerate(entries):
        kind, off, _obj, src, tag = e
        if tag == 2 and not grid_fits(src[off + 6], src[off + 7], x360.u32s(src, off + 12, 1)[0]):
            model.notes.append("dropped %dx%d grid" % (src[off + 6], src[off + 7]))
            entries[i] = None
        elif tag != 2 and tag != 3:
            first = x360.u32s(src, off + 0x50, 1)[0]
            if not (node_rows(src, first, 0, src[off])[:, 0] != 999).any():
                model.notes.append("dropped empty chain")
                entries[i] = None
    for i in range(1, len(entries)):
        if entries[i - 1] is None and entries[i] and entries[i][0] == 0xFE:
            entries[i] = None
    entries = [e for e in entries if e is not None]

    chains = [i for i, e in enumerate(entries) if e[0] == 1]
    if len(chains) > MAX_CHAINS:
        def points(i):
            _, off, _, src, _ = entries[i]
            first, ix = x360.u32s(src, off + 0x50, 2)
            return (ix - first) // 16

        extra = len(chains) - MAX_CHAINS
        drop = set(sorted(chains, key=points)[:extra])
        for i in sorted(drop):
            j = i + 1
            while j < len(entries) and entries[j][0] == 0xFE:
                drop.add(j)
                j += 1
        model.notes.append("dropped %d smallest chains" % extra)
        entries = [e for i, e in enumerate(entries) if i not in drop]
    return entries


def _pack_collider(model, src, at):
    bone, shape = src[at], src[at + 1]
    v = np.array(struct.unpack_from(">6f", src, at + 4))
    if shape in (0, 1, 5):
        p0 = moved_points(model, bone, v[0::2])
        p1 = moved_points(model, bone, v[1::2])
        lo, hi = np.minimum(p0, p1), np.maximum(p0, p1)
        v = np.array([lo[0], hi[0], lo[1], hi[1], lo[2], hi[2]])
    elif shape in (2, 6) and v[0] in (0.0, 1.0, 2.0):
        axis = int(v[0])
        u, w = CAP_UV[axis]
        p_lo, p_hi = np.zeros(3), np.zeros(3)
        p_lo[u] = p_hi[u] = v[1]
        p_lo[w] = p_hi[w] = v[2]
        p_lo[axis], p_hi[axis] = v[4], v[5]
        q_lo = moved_points(model, bone, p_lo)
        q_hi = moved_points(model, bone, p_hi)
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
            qpts = moved_points(model, bone, pts)
            rw = 0.25 * (abs(qpts[0, w] - qpts[1, w]) + abs(qpts[2, w] - qpts[3, w]))
            ru = 0.5 * abs(qpts[4, u] - qpts[5, u])
            r = float(np.clip(min(ru, rw), 0.5 * r, 1.5 * r))
        lo, hi = sorted((float(q_lo[axis]), float(q_hi[axis])))
        v = np.array([float(axis), float(q_mid[u]), float(q_mid[w]), r, lo, hi])
    elif shape in (3, 4):
        v[:3] = moved_points(model, bone, v[:3])
    elif shape == 7:
        p_lo = np.array([v[0], v[1], v[4]])
        p_hi = np.array([v[0], v[1], v[5]])
        q_lo = moved_points(model, bone, p_lo)
        q_hi = moved_points(model, bone, p_hi)
        q_mid = 0.5 * (q_lo + q_hi)
        v[0], v[1] = q_mid[0], q_mid[1]
        v[4], v[5] = sorted((float(q_lo[2]), float(q_hi[2])))
    return src[at:at + 4] + struct.pack("<6f", *v)


def _pack_yaw_limit(model, bone, src, p54, axial_ref):
    """Convert a DOA4 big-endian 0x34-byte kind-2 yaw/tube limit record (+0x58 -> +0x54)."""
    ax, = x360.u32s(src, p54, 1)
    f04 = list(struct.unpack_from(">5f", src, p54 + 4))
    b18 = src[p54 + 0x18:p54 + 0x1C]
    f1c = struct.unpack_from(">6f", src, p54 + 0x1C)
    if ax in (0, 1, 2):
        u, w = CAP_UV[ax]
        c = np.zeros(3)
        c[u], c[w], c[ax] = f04[0], f04[1], axial_ref
        qc = moved_points(model, bone, c)
        f04[0], f04[1] = float(qc[u]), float(qc[w])
    return struct.pack("<I5f", ax, *f04) + b18 + struct.pack("<6f", *f1c)


def physics_section(model):
    """Build DOA2U Section-B physics bytes from a DOA4 Costume's entries."""
    require_numpy()
    entries = _filter_physics_entries(model)
    maps = list(low_maps(model))
    if len(maps) > MAX_COPIES:
        keep = sorted(sorted(range(len(maps)), key=lambda k: -len(maps[k][2]))[:MAX_COPIES])
        model.notes.append("kept %d of %d low copies" % (MAX_COPIES, len(maps)))
        maps = [maps[k] for k in keep]

    count = len(entries) + len(maps)
    out = bytearray(8 * (count + 1))
    struct.pack_into("<I", out, count * 8, 0xFF)

    def append(data):
        at = len(out)
        out.extend(data)
        return at

    def words(src, at, n):
        return struct.pack(f"<{n}I", *x360.u32s(src, at, n))

    def colliders(src, at):
        if not at:
            return 0
        first = len(out)
        while True:
            append(_pack_collider(model, src, at))
            if src[at + 1] == 0xFF:
                return first
            at += 28

    for i, (kind, off, obj, src, tag) in enumerate(entries):
        if tag == 3:
            record = bytearray(struct.pack("<H", obj) + src[off + 2:off + 4] + words(src, off + 4, 6))
            struct.pack_into("<3f", record, 4, *moved_points(model, src[off + 3], struct.unpack_from("<3f", record, 4)))
            struct.pack_into("<II", out, 8 * i, kind, append(bytes(record)))
            continue
        if tag != 2:
            collision, _, first, ix, _tail = x360.u32s(src, off + 0x48, 5)
            pins, seps = 0, src[off]
        else:
            lengths, widths, angles, first, ix, collision = x360.u32s(src, off + 0x38, 6)
            p54, = x360.u32s(src, off + 0x58, 1)
            pins = src[off + 6]
            seps = pins * src[off + 7]
        nodes = node_rows(src, first, pins, 0 if tag == 2 and ix == first + 16 * pins else seps)
        if tag == 2 and len(nodes) == pins:
            point = np.array([[0, 0, 0, 0], [999, 0, 0, 0]], "<f4")
            nodes = np.vstack([nodes, np.tile(point, (seps, 1))])
            model.notes.append("direct grid %dx%d" % (pins, src[off + 7]))
        pt_count = np.count_nonzero(nodes[pins:, 0] != 999)
        words_left = np.frombuffer(src, ">u4", offset=ix)
        size = np.flatnonzero((words_left & 1) == 0)[pt_count - 1] + 1
        raw = words_left[:size]
        indices = vertex_indices(model, obj, raw & 0xFFFFFFFE)
        offsets = (indices * 32 + (raw & 1)).astype("<u4").tobytes()
        groups = iter(indices[(raw & 1) == 0])
        row = 1
        for node in nodes[pins:]:
            if node[0] == 999:
                row += 1
                continue
            index = next(groups)
            if obj in model.local and not np.isclose(model.world[obj][1, 1], 1):
                step, = struct.unpack_from(">f", src, off + 4)
                node[1] = model.vertices[obj][index, 1] + row * step
        if next(groups, None) is not None:
            raise ValueError(f"unconsumed physics vertex group on OBJ {obj}")
        header = bytearray(src[off:off + 4] + words(src, off + 4, 17))
        if tag != 2:
            # DOA2U 0x58DA0 reads the root from the anchor OBJ's flat vertex buffer.
            anchor, = struct.unpack_from("<I", header, 0x44)
            if anchor:
                anchor_obj = header[2]
                if obj >= model.base:
                    anchor_obj += getattr(model, "orig_base", model.base)
                anchor_obj = remap_model_object(model, anchor_obj)
                header[2] = anchor_obj
                index, = vertex_indices(model, anchor_obj, np.array([anchor], dtype=np.uint32))
                # At 0x58D99 zero selects the fixed root instead of reading a vertex.
                if index == 0:
                    raise ValueError(f"chain anchor on OBJ {header[2]} maps to reserved offset zero")
                struct.pack_into("<I", header, 0x44, int(index) * 32)
            struct.pack_into("<3f", header, 0x14, *moved_points(model, header[1], struct.unpack_from("<3f", header, 0x14)))
            # DOA4 criAA hair chains ship with damp=0.35, |rest|~0.09, rdec=0.7-0.9,
            # maxd=0.008, which snaps her bob rigid in DOA2U's kind-1 solver.
            if header[1] == 1:
                vel, damp = struct.unpack_from("<2f", header, 0x0C)
                maxd, = struct.unpack_from("<f", header, 0x40)
                if damp < 0.45 and maxd < 0.010:
                    rx, ry, rz = struct.unpack_from("<3f", header, 0x24)
                    rdec, = struct.unpack_from("<f", header, 0x34)
                    struct.pack_into("<2f", header, 0x0C, min(vel * 1.35, 0.65), 0.62)
                    struct.pack_into("<3f", header, 0x24, rx * 0.65, ry * 0.65, rz * 0.65)
                    struct.pack_into("<f", header, 0x34, min(rdec, 0.76))
                    struct.pack_into("<f", header, 0x40, 0.014)
        elif pins:
            raw_root_mean = nodes[:pins, :3].mean(0)
            nodes[:pins, :3] = moved_points(model, src[off + 2], nodes[:pins, :3])
        limit = getattr(model, "max_links", MAX_CHAIN_LINKS)
        if tag != 2 and src[off] > limit:
            if row != src[off] + 1:
                raise ValueError(f"chain row count mismatch on OBJ {obj}")
            step, = struct.unpack_from("<f", header, 4)
            nodes, step = shorten(nodes, src[off], step, limit)
            model.shortened.append("%d>%d" % (src[off], limit))
            header[0] = limit
            struct.pack_into("<f", header, 4, step)
            row = limit + 1
        points = append(nodes.tobytes())
        refs = append(offsets)
        if tag != 2:
            if row != header[0] + 1:
                raise ValueError(f"chain link count mismatch on OBJ {obj}")
            stop = append(struct.pack("<3I", 0xFFFFFFFF, 0, 0))
            binding = append(struct.pack("<HH", tag, obj))
            record = bytes(header) + struct.pack("<7I", colliders(src, collision), binding, points, refs, stop, 0, 0)
        else:
            record = bytearray(src[off:off + 4] + bytes([obj]) + src[off + 6:off + 9] + words(src, off + 12, 11))
            if ix != first + 16 * pins and not record[8] & 0x80 and not record[9] & 1:
                record[8] |= 0x80
            height = src[off + 7]
            length_table = append(words(src, lengths, height)) if lengths else 0
            width_table = append(words(src, widths, pins)) if widths else 0
            angle_table = append(words(src, angles, pins)) if angles else 0
            yaw_limit = 0
            if p54:
                ax, = x360.u32s(src, p54, 1)
                axial_ref = float(raw_root_mean[ax]) if pins and ax in (0, 1, 2) else 0.0
                yaw_limit = append(_pack_yaw_limit(model, src[off + 2], src, p54, axial_ref))
            record = bytes(record) + struct.pack(
                "<14I", length_table, width_table, angle_table, points, refs,
                colliders(src, collision), 0, 0, yaw_limit, points + 16 * pins, 0, 0, 0, 0,
            )
        struct.pack_into("<II", out, 8 * i, kind, append(record))

    for i, (high, low, refs) in enumerate(maps, len(entries)):
        start = append(refs + b"\xff" * 4)
        at = append(struct.pack("<HHII", 0xFFFF, high, low, start))
        struct.pack_into("<II", out, 8 * i, 0xFA, at)
    return out


# ---- Native MULTI_CLOTH (.mcl) exporter -------------------------------------

def _parse_mcl_colliders(model, buf, base):
    out = []
    if not base:
        return out
    q, seen = base, set()
    while q not in seen:
        seen.add(q)
        t, bone, nxt, sz = x360.u32s(buf, q, 4)
        fl = x360.u32s(buf, q + 16, 4)
        # fl[1] == 1 is a broad-phase bounding volume, not a push-out collider.
        if t == 9 and fl[1] == 0 and isinstance(getattr(model, "skeleton", None), dict):  # Christie's is bytes
            # A capsule from this bone to a point on another. shortcut: both ends ride on this
            # bone, which fits a thigh and its hip, until a layer joins bones farther apart.
            p0 = np.array(struct.unpack_from(">3f", buf, q + 0x30))
            end = np.array(struct.unpack_from(">3f", buf, q + 0x50))
            other, = x360.u32s(buf, q + 0x60, 1)
            radius, = struct.unpack_from(">f", buf, q + 0x64)
            axis = end + model.skeleton[other] - model.skeleton[bone] - p0
            out.append((1, bone, tuple(map(float, p0)), tuple(map(float, axis)), (0.0, 0.0, 0.0), radius))
        if fl[1] == 0 and bone < 32 and t in (1, 2, 4, 8):
            f30 = struct.unpack_from(">4f", buf, q + 0x30)
            f40 = struct.unpack_from(">4f", buf, q + 0x40)
            f60 = struct.unpack_from(">4f", buf, q + 0x60) if sz >= 0x70 else (0.0, 0.0, 0.0, 0.0)
            p0 = moved_points(model, bone, f30[:3])
            p2, radius = (0.0, 0.0, 0.0), 0.0
            if t == 1:
                p1 = moved_points(model, bone, np.array(f30[:3], float) + np.array(f40[:3], float)) - p0
                radius = float(f40[3])
            elif t == 2:
                p1 = (0.0, 0.0, 0.0)
                radius = float(f30[3])
            elif t == 4:
                p1 = (float(f40[0]), float(f40[1]), float(f40[2]))
            else:  # t == 8 OBB
                p1 = (float(f40[0]), float(f40[1]), float(f40[2]))
                p2 = (float(f60[0]), float(f60[1]), float(f60[2]))
            out.append((t, bone, (float(p0[0]), float(p0[1]), float(p0[2])),
                        (float(p1[0]), float(p1[1]), float(p1[2])), p2, radius))
        if not nxt:
            break
        q = base + nxt
    return out


def _parse_mcl_writes(model, cl, base, wr, n_nodes):
    writes = []
    wpos, seen_w = wr, set()
    while wpos and wpos not in seen_w:
        seen_w.add(wpos)
        obj_rel, start, _size, used, nxt, wflag = x360.u32s(cl, wpos + 24, 6)
        if used:
            obj = remap_model_object(model, base + obj_rel)
            cur_node = None
            node_ids, raw_offs = [], []
            p, left = wpos + start, used
            while left > 0:
                w, = x360.u32s(cl, p, 1)
                p += 4
                if w & 0x80000000:
                    cur_node = w & 0x7FFFFFFF
                else:
                    if cur_node is None or cur_node >= n_nodes:
                        raise ValueError(f"invalid MULTI_CLOTH node index {cur_node}")
                    node_ids.append(cur_node)
                    raw_offs.append(w)
                    left -= 1
            idxs = vertex_indices(model, obj, np.array(raw_offs, dtype=np.uint32)).astype(np.int64)
            flip_bit = 0x80000000 if (wflag & 1) else 0
            for ni, vi in zip(node_ids, idxs):
                writes.append((obj, int(ni), (int(vi) * 32) | flip_bit))
        wpos = (wr + nxt) if nxt else 0
    return writes


def pack_mcl_layer(model, cl, base, is_head, spare, place=None, slack=2e-4):
    """One layer of an MCL0 file. `place` renumbers its writes, once each node is within `slack` of its vertex."""
    cw = x360.u32s(cl, 24, 16)
    g, fx, wr, th, col_off, p9 = cw[3], cw[5], cw[6], cw[7], cw[8], cw[9]
    name = cl[p9:p9 + 24].split(b"\0")[0].decode("ascii", "replace")
    raw_substeps, = x360.u32s(cl, p9 + 0x40, 1)
    raw_grav, = struct.unpack_from(">f", cl, p9 + 0x44)
    gw = x360.u32s(cl, g + 24, 10)
    pt_start, n_nodes, tri_start, n_tris = gw[2], gw[3], gw[4], gw[5]

    writes = _parse_mcl_writes(model, cl, base, wr, n_nodes)
    if not writes:
        return None
    target_bone = model.bone[writes[0][0]]
    if target_bone >= 32:
        raise ValueError(f"invalid MULTI_CLOTH target bone {target_bone}")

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
            if (nbr_off - pt_start) % 48 != 0:
                raise ValueError(f"unaligned MULTI_CLOTH neighbor offset in {name}")
            nb = (nbr_off - pt_start) // 48
            if nb == i or nb >= n_nodes:
                continue
            key = (i, nb) if i < nb else (nb, i)
            ek = int(ekind) if ekind in (1, 2, 3) else 1
            if key not in edge_map or ek < edge_map[key]:
                edge_map[key] = ek

    rest = moved_points(model, target_bone, rest)
    max_err = 0.0
    for obj, ni, vb_off in writes:
        if model.bone[obj] == target_bone:
            err = float(np.linalg.norm(rest[ni] - model.vertices[obj][(vb_off & 0x7FFFFFFF) // 32, :3]))
            if err > max_err:
                max_err = err
    if max_err >= slack:
        raise ValueError(f"MULTI_CLOTH rest mismatch on {model.name}/{name}: {max_err:.6f}")
    if place:
        writes = place(writes)

    # Without axis, norm goes through the CPU-dependent library costume_format.matmul avoids.
    edges = [
        (a, b, ek, rlen)
        for (a, b), ek in sorted(edge_map.items())
        if (rlen := float(np.linalg.norm(rest[b] - rest[a], axis=0))) > 1e-6
    ]

    pins = []
    if fx:
        f_start, f_cnt = x360.u32s(cl, fx + 24, 2)
        for i in range(f_cnt):
            fo = fx + f_start + i * 32
            lpos = struct.unpack_from(">3f", cl, fo)
            pbone, pt_off = x360.u32s(cl, fo + 16, 2)
            if pbone >= 32 or (pt_off - pt_start) % 48 != 0:
                raise ValueError(f"invalid FIX_GRID record in {name}")
            ni = (pt_off - pt_start) // 48
            if ni >= n_nodes:
                raise ValueError(f"FIX_GRID node {ni} out of range in {name}")
            is_free[ni] = 0
            lpos_m = moved_points(model, pbone, lpos)
            pins.append((ni, int(pbone), float(lpos_m[0]), float(lpos_m[1]), float(lpos_m[2])))

    thread_links = []
    if th:
        t_off, nthreads = x360.u32s(cl, th + 24, 2)
        for i in range(nthreads):
            us = x360.u32s(cl, th + t_off + i * 24, 6)
            tstart, tlen = us[2], us[3]
            nodes = []
            for j in range(tlen):
                pt_off, = x360.u32s(cl, th + tstart + j * 12, 1)
                if (pt_off - pt_start) % 48 != 0:
                    raise ValueError(f"unaligned THREAD_DATA point in {name}")
                nodes.append((pt_off - pt_start) // 48)
            for a, b in zip(nodes[:-1], nodes[1:]):
                rlen = float(np.linalg.norm(rest[b] - rest[a], axis=0))
                if rlen > 1e-6:
                    thread_links.append((a, b, rlen))

    tris = []
    for i in range(n_tris):
        _, oa, ob, oc = x360.u32s(cl, g + tri_start + i * 16, 4)
        ia, ib, ic = (oa - pt_start) // 48, (ob - pt_start) // 48, (oc - pt_start) // 48
        if ia < n_nodes and ib < n_nodes and ic < n_nodes:
            tris.append((ia, ib, ic))

    colliders = _parse_mcl_colliders(model, cl, col_off)
    if is_head and spare:
        lname = name.lower()
        for skey, scols in spare.items():
            if lname.endswith(skey):
                colliders.extend(scols)
                break

    # Enforce runtime limits from recomp-runtime/multi_cloth_load.c:parse_layer().
    if n_nodes == 0 or n_nodes > 4096 or len(pins) > n_nodes or len(colliders) > 128:
        raise ValueError(f"MULTI_CLOTH layer {name} exceeds node/pin/collider caps")
    if max(len(edges), len(thread_links), len(tris), len(writes)) > 65536:
        raise ValueError(f"MULTI_CLOTH layer {name} exceeds per-array cap (65536)")
    if any(obj >= 128 for obj, _ni, _vb_off in writes):
        raise ValueError(f"MULTI_CLOTH layer {name} references OBJ >= 128")

    grav = max(-0.007, min(-0.0015, float(raw_grav) * 0.25))
    substeps = max(1, min(4, int(raw_substeps) if raw_substeps else 1))

    buf = bytearray(struct.pack(
        "<BBH7I6f",
        target_bone, substeps, 0,
        n_nodes, len(pins), len(edges), len(thread_links), len(tris), len(writes), len(colliders),
        grav, 0.88, 0.95, 0.50, 0.20, 0.25,
    ))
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
    return bytes(buf)


def mcl_objects(model):
    """Object indices written by DOA4 MULTI_CLOTH layers, or None if cat+20 is unknown."""
    objs = set()
    for cat, base in model.cats:
        mc, = x360.u32s(cat, 20, 1)
        if not mc:
            continue
        if cat[mc:mc + 11] != b"MULTI_CLOTH":
            return None
        cnt, tbl = x360.u32s(cat, mc + 24, 2)
        if not cnt or not tbl:
            continue
        for off in x360.u32s(cat, mc + tbl, cnt):
            cl = cat[mc + off:]
            wr = x360.u32s(cl, 24 + 6 * 4, 1)[0]
            wpos, seen_w = wr, set()
            while wpos and wpos not in seen_w:
                seen_w.add(wpos)
                obj_rel, _start, _size, used, nxt, _wflag = x360.u32s(cl, wpos + 24, 6)
                if used:
                    objs.add(remap_model_object(model, base + obj_rel))
                wpos = (wr + nxt) if nxt else 0
    return objs


def make_mcl(model):
    """Export DOA4 MULTI_CLOTH layers (and body SPARE_CHUNK colliders) to MCL0 v1."""
    require_numpy()
    spare = {}
    body_mc, = x360.u32s(model.body_cat, 20, 1)
    if body_mc and model.body_cat[body_mc:body_mc + 11] == b"MULTI_CLOTH":
        sp_off, = x360.u32s(model.body_cat, body_mc + 0x20, 1)
        if sp_off:
            sp = body_mc + sp_off
            scnt, stbl = x360.u32s(model.body_cat, sp + 0x1C, 2)
            if scnt and stbl:
                for off in x360.u32s(model.body_cat, sp + stbl, scnt):
                    e0 = sp + off
                    nm = model.body_cat[e0 + 0x40:e0 + 0x60].split(b"\0")[0].decode("ascii", "replace").lower()
                    key = nm[5:] if nm.startswith("hair_") else nm
                    col_rel, = x360.u32s(model.body_cat, e0 + 0x28, 1)
                    if col_rel:
                        spare[key] = _parse_mcl_colliders(model, model.body_cat, e0 + col_rel)

    layers = []
    for cat, base in model.cats:
        mc, = x360.u32s(cat, 20, 1)
        if not mc or cat[mc:mc + 11] != b"MULTI_CLOTH":
            continue
        cnt, tbl = x360.u32s(cat, mc + 24, 2)
        if not cnt or not tbl:
            continue
        is_head = cat is model.head_cat
        for off in x360.u32s(cat, mc + tbl, cnt):
            layer = pack_mcl_layer(model, cat[mc + off:], base, is_head, spare)
            if layer is not None:
                layers.append(layer)

    if not layers:
        return b""
    if len(layers) > 16:
        raise ValueError(f"MULTI_CLOTH layer count {len(layers)} exceeds limit 16")
    return struct.pack("<4s3I", b"MCL0", 1, len(layers), 0) + b"".join(layers)
