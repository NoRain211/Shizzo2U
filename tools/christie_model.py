# SPDX-License-Identifier: GPL-3.0-or-later
"""Convert a Dead or Alive 3 costume (XPR model and CAT) to one DOA2U loads.

The XPR0 container, its vertex and index data and its textures are the same in
both games. The objects are rewritten in DOA2U's layout, with DOA3's strips of
a block as one strip, and the CAT gets DOA2U's header and script: the draw
list (tag 1), reflection set (9), shadow set (5) and the fighter's skeleton
(8). In DOA2U every bone rests in the fighter's frame; DOA3's limb bones rest
turned, so vertices, spheres, joints and collision shapes on those bones are
turned into DOA2U's bone space.

DOA3's LNK targets become DOA2U's apv frames and apa script for the hands,
eyes, mouth and chest.

Material animations are not converted.
"""
import math
import struct

from christie_bank import need, u32

# v_doa3 = v_doa2u @ C[bone] for a point in the bone's space (row vectors),
# per DOA3 bone. Every one is an axis swap with signs.
I3 = ((1, 0, 0), (0, 1, 0), (0, 0, 1))
FORE_L, FORE_R = ((0, 0, -1), (0, 1, 0), (1, 0, 0)), ((0, 0, 1), (0, 1, 0), (-1, 0, 0))
C = {0: I3, 1: I3, 2: I3, 3: I3, 4: FORE_L, 5: I3,
     6: ((0, -1, 0), (0, 0, -1), (1, 0, 0)), 7: ((0, -1, 0), (0, 0, 1), (-1, 0, 0)),
     8: ((0, 0, 1), (0, 1, 0), (-1, 0, 0)), 9: I3, 10: FORE_R, 11: I3,
     12: ((0, 1, 0), (0, 0, -1), (-1, 0, 0)), 13: ((0, 1, 0), (0, 0, 1), (1, 0, 0)),
     14: ((0, 0, -1), (0, 1, 0), (1, 0, 0)), 15: I3, 16: I3, 19: FORE_L, 20: FORE_R}
# DOA3 bone -> DOA2U matrix slot: the eyes 15/16 -> 17/21, the forearm twists 19/20 -> 24/25.
SLOT = {**{k: k for k in range(15)}, 15: 17, 16: 21, 19: 24, 20: 25}
LIGHTING = {0: 3, 2: 0, 4: 1, 6: 1}       # DOA3 block word 8 -> DOA2U +0x68 (bit 0 light, 1 specular)
CULL = {0: 0, 0x900: 1, 0x901: 2}          # DOA3 first strip's word 3 -> DOA2U cull index


def align(x, a): return (x + a - 1) // a * a


def turn(v, bone):
    """A point or direction in a DOA3 bone's space -> DOA2U's (v @ C[bone].T)."""
    return tuple(sum(v[j] * row[j] for j in range(3)) + 0.0 for row in C[bone])


def turn_floats(data, at, bone, triples):
    """Turn the float triples at the given offsets from `at`, in place."""
    for t in triples:
        struct.pack_into("<3f", data, at + t, *turn(struct.unpack_from("<3f", data, at + t), bone))


# ---- DOA3 readers ------------------------------------------------------------

def cat_sections(cat):
    """DOA3 CAT header: a seed, then the script, physics, LNK and joint offsets under a key."""
    seed, *offs = struct.unpack_from("<5I", cat, 0)
    key = 0 if offs[0] == 0x14 else seed >> 5
    out = []
    for o in offs:
        out.append(o ^ key)
        key = key * 5 // 7
    need(out[0] == 0x14 and all(0 <= o < len(cat) for o in out), "not a DOA3 costume CAT")
    return out


def piece_map(script):
    """Script tag 1 -> {table byte: [object or None]}; 0xe0 is none and 0xff ends."""
    pos, tag = 4, None
    while u32(script, pos):
        if u32(script, pos) == 1:
            tag = u32(script, pos + 4)
        pos += 8
    need(tag is not None, "the costume has no piece map")
    sizes = {0xfe: 15, 0xfd: 2, 0xfb: 2, 0xf9: 15, 0xf8: 15, 0xf6: 4, 0xf7: 4}
    tables, p = {}, tag
    while script[p] != 0xff:
        n = sizes[script[p]]
        tables[script[p]] = [None if b == 0xe0 else b for b in script[p + 1:p + 1 + n]]
        p += 1 + n
    return tables


def joint_list(sec):
    """A joint section (either game): u32 descriptor offsets, 1 to skip, ended by 0."""
    out, i = [], 0
    while True:
        d = u32(sec, i)
        i += 4
        if d == 0:
            return out
        if d != 1:
            out.append(d)


def joint_bones(sec, d):
    """A joint's two DOA3 bones. An unflagged joint stores the other forearm twist."""
    a, b, flags = sec[d + 9], sec[d + 10], sec[d + 11]
    need(flags in (0, 1, 0x11, 0x21), "unsupported joint flags")
    return a, b ^ 7 if flags == 0 and b in (19, 20) else b


def doa3_objects(x):
    need(x[:4] == b"XPR0" and x[0x14:0x18] == b"MDL\0" and u32(x, 0xc) == 0x80000000, "not a DOA3 costume XPR")
    objs = []
    for k in range(u32(x, 0x18)):
        o = u32(x, 0x28 + 4 * k)
        need(x[o:o + 4] == b"OBJ\0", "not a DOA3 costume XPR")
        slots = [struct.unpack_from("<4I", x, o + 0x10 + 16 * s) for s in range(4)]
        need(all(not any(s) for s in slots[1:]), "an object with more than one vertex buffer is not converted")
        vcount, voff, icount, ioff = slots[0]
        blocks, b = [], o + 0x60
        while u32(x, b):
            size = u32(x, b + 4) * 4
            ns = u32(x, b + 0x68)
            p = b + 0x6c + 16 * ns
            count, vslot = u32(x, p), u32(x, p + 4)
            need(vslot == 0 and b + size == p + 8 + 16 * count, "a block with more than one strip group is not converted")
            strips = [struct.unpack_from("<4I", x, p + 8 + 16 * i) for i in range(count)]
            total = strips[0][2] + 2 + sum(s[2] + 4 + (s[3] == 2) for s in strips[1:])
            blocks.append(dict(
                flags=u32(x, b), pass_=u32(x, b + 8) & 0xffff,
                sphere=struct.unpack_from("<4f", x, b + 0x10), light=u32(x, b + 0x20),
                material=x[b + 0x24:b + 0x68], stages=x[b + 0x6c:p],
                first=strips[0][1], count=total, cull=strips[0][3]))
            b += size
        objs.append(dict(vcount=vcount, voff=voff, icount=icount, ioff=ioff,
                         sphere=struct.unpack_from("<4f", x, o + 0x50), blocks=blocks))
    return objs


# ---- conversion --------------------------------------------------------------

def object_bones(tables, joints):
    """{object: the DOA3 bone whose space its vertices are in}; joints: [(object, bone a)]."""
    bone = {}

    def put(obj, b):
        if obj is not None:
            need(C[bone.get(obj, b)] == C[b], f"object {obj} is on two bones that rest differently")
            bone[obj] = b
    for table, first in ((0xfe, 0), (0xf9, 0), (0xfd, 15), (0xfb, 19)):
        for k, obj in enumerate(tables.get(table, [])):
            put(obj, first + k)
    for obj, a in joints:
        put(obj, a)
    return bone


def convert_xpr(x, bones):
    objs = doa3_objects(x)
    n, ntex, _, nvb = struct.unpack_from("<4I", x, 0x18)
    head = u32(x, 8)
    res_start = 0x14 + u32(x, 0x10)
    res_end = x.index(b"\xff\xff\xff\xff", res_start) + 4
    data = bytearray(x[head:])

    user = bytearray(b"MDL\0" + struct.pack("<4I", n, ntex, 0, nvb) + bytes(4 * n + 4))
    for k, ob in enumerate(objs):
        bone = bones.get(k, 0)
        if C[bone] != I3:                   # positions and normals of 32-byte vertices
            for v in range(ob["vcount"]):
                turn_floats(data, ob["voff"] - head + 32 * v, bone, (0, 12))
        body = bytearray()
        for bl in ob["blocks"]:
            need(bl["flags"] & ~1 == 0x80000000, "a block's flags are not converted")
            ns = len(bl["stages"]) // 16
            body += struct.pack("<4I", 0x80000000 | (bl["pass_"] != 0), 0x80 + 16 * ns, 0,
                                CULL[bl["cull"]] | (4 if bl["flags"] & 1 else 0))
            body += struct.pack("<4f", *turn(bl["sphere"], bone), bl["sphere"][3]) + bl["material"]
            body += struct.pack("<3I", ns, LIGHTING[bl["light"]], 0xffffffff) + bl["stages"]
            body += struct.pack("<4I", 0x20, bl["first"], bl["count"] - 2, 2)
        body += bytes(8)
        obj_off = 0x14 + len(user)
        ioff = obj_off + 0xa0 + len(body)
        user[0x14 + 4 * k:0x18 + 4 * k] = struct.pack("<I", obj_off)
        user += b"OBJ\0" + struct.pack("<3I", 0, 4, ob["icount"])
        user += struct.pack("<4f", *turn(ob["sphere"], bone), ob["sphere"][3])
        user += struct.pack("<4I", ob["vcount"], ob["voff"], ob["icount"], ioff) + bytes(0x70)
        user += body + x[ob["ioff"]:ob["ioff"] + 2 * ob["icount"]]
        user += bytes(align(len(user), 4) - len(user))
    resources = x[res_start:res_end]
    new_head = align(0x14 + len(user) + len(resources), 0x800)
    # The vertex buffer fields are file offsets; the game puts its buffers there.
    for k, ob in enumerate(objs):
        o = u32(user, 0x14 + 4 * k) - 0x14
        user[o + 0x24:o + 0x28] = struct.pack("<I", ob["voff"] + new_head - head)
    out = bytearray(b"XPR0" + struct.pack("<4I", new_head + len(data), new_head, 0x80000000, len(user)))
    out += user + resources
    out += b"\xad" * (new_head - len(out)) + data
    return bytes(out)


def convert_joints(sec):
    sec = bytearray(sec)
    for d in joint_list(sec):
        frame = u32(sec, d + 4)
        a, b = joint_bones(sec, d)
        # The frame's ten rows of four floats: the axes a0 b0 a1 b1 a2 b2, then
        # points in a, b, b and a.
        for row, bone in enumerate((a, b, a, b, a, b, a, b, b, a)):
            turn_floats(sec, frame + 16 * row, bone, (0,))
        f = struct.unpack_from("<40f", sec, frame)
        need(all(abs(f[8 * k + i] - f[8 * k + 4 + i]) < 1e-3 for k in range(3) for i in range(3)),
             f"joint of bones {a} and {b} does not rest as DOA2U's bones do")
        # 0x639d0 binds the same optional lists at +12 and +16. They refer
        # to objects and vertex byte offsets, both unchanged by convert_xpr.
        sec[d + 9:d + 12] = bytes((SLOT[a], SLOT[b], sec[d + 11] | 1))
        # The vertices inside the joint: a group placed by a blended frame (step
        # below 16) is in that frame's space and stays; one placed before any
        # blended step is in bone b's.
        interior, vertex, relative = u32(sec, d), frame + 160, True
        while (step := u32(sec, interior)):
            interior += 4
            relative &= step >= 16
            while u32(sec, interior) != 0xffffffff:
                while u32(sec, interior) != 0xffffffff:
                    interior += 4
                interior += 4
                if relative:
                    turn_floats(sec, vertex, b, (0, 16))
                vertex += 32
            interior += 4
    return bytes(sec)


def convert_collision(entry):
    """A 0x1c-byte collision shape {u8 bone, u8 type, u16, 6 floats} in its bone's space."""
    bone, kind = entry[0], entry[1]
    f = list(struct.unpack_from("<6f", entry, 4))
    if C[bone] != I3:
        if kind == 7 and bone in (7, 13):
            # 0x4c610 only tapers along Z. The shin now runs along Y, so
            # approximate its taper by a capsule at the mean radius.
            kind = 2
            f = [2, f[0], f[1], (f[2] + f[3]) / 2, f[4], f[5]]
        if kind == 2:                        # capsule: axis, the other two coordinates, radius, low, high
            a = int(f[0])
            centre = [0.0, 0.0, 0.0]
            centre[(a == 0)], centre[2 - (a == 2)] = f[1], f[2]
            axis = turn([float(k == a) for k in range(3)], bone)
            b = max(range(3), key=lambda k: abs(axis[k]))
            centre = turn(centre, bone)
            low, high = (f[4], f[5]) if axis[b] > 0 else (-f[5], -f[4])
            f = [b, *[centre[k] for k in range(3) if k != b], f[3], low, high]
        elif kind == 0:                      # box: x0 x1 y0 y1 z0 z1
            p, q = turn(f[0::2], bone), turn(f[1::2], bone)
            f = [v for pair in zip(map(min, p, q), map(max, p, q)) for v in pair]
        elif kind == 3:                      # sphere: centre, radius
            f[:3] = turn(f[:3], bone)
        else:
            raise ValueError(f"a collision shape of type {kind} on bone {bone} is not converted")
    return bytes((SLOT[bone], kind)) + entry[2:4] + struct.pack("<6f", *f)


def turn_grid(sec, o):
    """Turn the shin grid's ring, per-node offsets, twist clamp and seed normals into DOA2U bone space."""
    bone = sec[o + 2]
    if C[bone] == I3:
        return
    columns, rows = sec[o + 5:o + 7]
    ring, end = struct.unpack_from("<2I", sec, o + 0x40)
    offsets = u32(sec, o + 0x58)
    need(bone in (7, 13) and sec[o + 1] == 2 and u32(sec, o + 8) == 0xc0
         and not u32(sec, o + 0x3c) and 0 < ring < offsets < end <= len(sec)
         and ring + 16 * columns == offsets, "unsupported rotated cloth grid")
    sec[o + 1] = 1                         # 0x4cad0: negative Z becomes negative Y
    for col in range(columns):
        turn_floats(sec, ring + 16 * col, bone, (0,))
    # 0x50a50: each node ends with a 999 sentinel, including empty nodes.
    nodes = 0
    for at in range(offsets, end, 16):
        if struct.unpack_from("<f", sec, at)[0] == 999:
            nodes += 1
        else:
            turn_floats(sec, at, bone, (0,))
    need(nodes == columns * rows and struct.unpack_from("<f", sec, end - 16)[0] == 999,
         "invalid cloth grid offsets")
    # 0x520b0 / 0x4df60 (cloth_twist_limit): axial clamp & cross-section circle.
    # DOA3 axis 2 (Z, plane XY) becomes DOA2U axis 1 (Y, plane XZ); +Z -> +Y keeps step sign.
    twist = u32(sec, o + 0x54)
    if twist:
        need(twist + 44 <= len(sec) and u32(sec, twist) == 2, "unsupported rotated cloth twist limit")
        cx, cy = struct.unpack_from("<2f", sec, twist + 4)
        tx, _, tz = turn((cx, cy, 0.0), bone)
        struct.pack_into("<I2f", sec, twist, 1, tx, tz)
    # 0x51110 / fighter_vertex_chain_constrain: border-vertex normal seeds (u16 idx, u16, 4f).
    normals = u32(sec, o + 0x4c)
    if normals:
        seeds = u32(sec, normals + 8)
        if seeds:
            q = seeds
            while True:
                need(q + 2 <= len(sec), "invalid cloth normal seed list")
                if struct.unpack_from("<H", sec, q)[0] == 0xffff:
                    break
                need(q + 20 <= len(sec), "invalid cloth normal seed entry")
                turn_floats(sec, q + 4, bone, (0,))
                q += 20


def convert_physics(sec):
    """DOA3's physics section -> DOA2U's. The records are the same in both
    games (0x587f0): {u8 type, u32 offset} until 0xff. Chains and cloth grids
    use bone-local anchors and collision shapes."""
    sec = bytearray(sec)
    lists, i = set(), 0
    while sec[i] != 0xff:
        t, o = sec[i], u32(sec, i + 4)
        i += 8
        if t == 1:
            need(C[sec[o + 1]] == I3, f"a chain on bone {sec[o + 1]} is not converted")
            if u32(sec, o + 0x48):
                lists.add(u32(sec, o + 0x48))
        elif t == 2:
            turn_grid(sec, o)
            lists.add(u32(sec, o + 0x48))
        elif t == 3:
            lists.add(o + 0x1c)
    for q in sorted(lists):
        while sec[q + 1] != 0xff:
            need(sec[q] < 23 and sec[q + 1] < 8, "not a collision list")
            sec[q:q + 0x1c] = convert_collision(bytes(sec[q:q + 0x1c]))
            q += 0x1c
    return bytes(sec)


def body_table(doa3_table):
    """DOA3's body table (0x110 bytes: an offset per bone slot, 16 bytes each) -> DOA2U's 0x180."""
    need(len(doa3_table) == 0x110, "not a body table")
    t = bytearray(0x180)
    t[:0xf0] = doa3_table[:0xf0]
    t[0x110:0x120] = doa3_table[0xf0:0x100]     # left eye: slot 15 -> 17
    t[0x150:0x160] = doa3_table[0x100:0x110]    # right eye: slot 16 -> 21
    return bytes(t)


# ---- morphs (DOA3 LNK -> DOA2U apv and apa) --------------------------------
# DOA3 (0x4c910, 0x4b380) morphs a mesh by blending targets: a LNK channel is
# {target count, groups, base, a delta per target}, the groups being (n,
# vertex indices) that share one position, positions int16 / 32767. DOA2U
# (fighter_apv_section_bind 0x60360) plays whole frames instead: an apv record
# is {frames, object, position count, normal count, frame table, position offsets, normal offsets},
# and the CAT script's apa blob (tag 6, 0x605c0) maps expression codes to the
# eyes' and the mouth's frames (0x5d3f0). DOA2U built its frames from DOA3's
# targets; these are the weights it used, read from its costumes made from DOA3
# ones: the eyes of Lei Fang (one target, as Christie), the mouth of Ayane (the
# same five-target map as Christie's) and the chest jiggle of every fighter.
LNK_EYES, LNK_MOUTH, LNK_CHEST = 0, 2, 3
# Christie's ten hand targets are the first ten of Lei Fang's. Her DOA2U
# frames put the endpoint first, then the two intermediate poses for each
# transition from codes 0 and 4 (0x5d420). Code 10 has just one target.
HAND_FRAMES = ({}, *({i: 1.0} for i in (2, 0, 1, 9, 8, 6, 7, 5, 3, 4)))
HAND_CODES = ((0, 0), (1, 1), (10, 4), (6, 5), (3, 8))
HAND_TRANSITIONS = ((1, 2, 2, 3), (5, 2, 6, 7), (8, 2, 9, 10))
EYE_FRAMES = ({}, {0: 1.0}, {0: 0.5})
EYE_CODES = ((0, 0), (1, 1), (2, 2))
MOUTH_FRAMES = ({}, {0: 1.0}, {3: 1.0}, {1: 1.0}, {4: 1.0}, {2: 1.0})
MOUTH_CODES = ((0, 0), (1, 0), (2, 1), (3, 1), (4, 3), (6, 2), (5, 5), (7, 4))
CHEST_FRAMES = ({}, {0: 1.0}, {1: 1.0})
HEAD, CHEST = 1, 0                        # the piece map's bones they deform
VERTEX = 32                               # bytes per vertex; positions first


MAX_LNK_CHANNELS = 32
MAX_LNK_TARGETS = 64
MAX_LNK_TRIPLES = 1 << 20


def lnk_channels(lnk):
    """{LNK type: ([(vertex, group)], base, [deltas])}, positions as int16 triples."""
    need(lnk[:4] == b"LNK\0" and u32(lnk, 8) >= 1, "not a DOA3 LNK section")
    t = u32(lnk, 0x10)
    count = u32(lnk, t)
    need(count <= MAX_LNK_CHANNELS, f"too many LNK channels ({count})")
    out, total_triples = {}, 0
    for kind in range(count):
        o = struct.unpack_from("<i", lnk, t + 4 + 4 * kind)[0]
        if o < 0:
            continue
        at = t + o
        targets, groups_at, base_at = struct.unpack_from("<i2I", lnk, at)
        need(0 <= targets <= MAX_LNK_TARGETS, f"invalid LNK target count ({targets})")
        refs, groups, p = [], 0, at + groups_at
        while (n := struct.unpack_from("<h", lnk, p)[0]) != 0:
            need(n > 0, f"invalid LNK group size ({n})")
            refs += [(v, groups) for v in struct.unpack_from("<%dh" % n, lnk, p + 2)]
            groups += 1
            p += 2 + 2 * n
        total_triples += groups * (1 + targets)
        need(total_triples <= MAX_LNK_TRIPLES, "too many LNK morph triples")
        def triples(q):
            need(0 <= q and q + 6 * groups <= len(lnk), "truncated LNK morph data")
            return [struct.unpack_from("<3h", lnk, q + 6 * g) for g in range(groups)]
        out[kind] = (refs, triples(at + base_at),
                     [triples(at + u32(lnk, at + 12 + 4 * j)) for j in range(targets)])
    return out


def morph_stream(channel, recipes, vertices, *, normal=False, mirror=False):
    """One position or normal stream: byte offsets and frames of float triples."""
    refs, base, deltas = channel
    need(all(j < len(deltas) for r in recipes for j in r), "the morph has too few targets")
    need(refs and all(0 <= v < vertices for v, _ in refs), "the morph moves a vertex its object lacks")
    frames = []
    for recipe in recipes:
        points = []
        for g, point in enumerate(base):
            x, y, z = (point[c] + sum(w * deltas[j][g][c] for j, w in recipe.items()) for c in range(3))
            # DOA3 clamps large normal deltas to int16. Restore unit length.
            scale = math.hypot(x, y, z) if normal else 32767
            need(scale, "zero morph normal")
            points.append(((-x if mirror else x) / scale, y / scale, z / scale))
        frames.append([points[g] for _, g in refs])
    return [VERTEX * v + (12 if normal else 0) for v, _ in refs], frames


def apv_section(records):
    """DOA2U's apv: a record per entry, None for none. Offsets are from its start."""
    out = bytearray(b"apv\0" + struct.pack("<I", len(records)) + bytes(4 * len(records)))
    at = {}
    for i, rec in enumerate(records):
        if rec:
            at[i] = len(out)
            out += bytes(0x1c)
    for i, (obj, streams) in ((i, r) for i, r in enumerate(records) if r):
        struct.pack_into("<I", out, 8 + 4 * i, at[i])
        count = len(streams[0][1])
        table = len(out)
        out += bytes(8 * count)
        struct.pack_into("<2I", out, at[i], count, obj)
        struct.pack_into("<I", out, at[i] + 16, table)
        for stream, (offsets, frames) in enumerate(streams):
            struct.pack_into("<I", out, at[i] + 8 + stream * 4, len(offsets))
            struct.pack_into("<I", out, at[i] + 20 + stream * 4, len(out))
            out += struct.pack("<%dI" % len(offsets), *offsets)
            for k, frame in enumerate(frames):
                struct.pack_into("<I", out, table + 8 * k + stream * 4, len(out))
                out += struct.pack("<%df" % (3 * len(frame)), *(c for p in frame for c in p))
    return bytes(out)


def apa_blob(at, maps):
    """DOA2U's apa (CAT script tag 6) placed at `at` in the script: per entry the
    (code, frame) pairs, or None. Entry 0 is the hands', 1 the eyes', 2 the mouth's."""
    out = bytearray(b"apa\0" + struct.pack("<I", len(maps)) + bytes(4 * len(maps)))
    entries = len(out)
    out += bytes(16 * len(maps))
    for i, pairs in enumerate(maps):
        struct.pack_into("<I", out, 8 + 4 * i, at + entries + 16 * i)
        if pairs:
            struct.pack_into("<2I", out, entries + 16 * i, len(pairs), at + len(out))
            out += bytes(c & 0xff for pair in pairs for c in pair)
            if i == 0:
                transitions = at + len(out)
                out += bytes(c for row in HAND_TRANSITIONS for c in row) + b"\xff"
                out += bytes(align(len(out), 4) - len(out))
                struct.pack_into("<2I", out, entries + 8, 2, at + len(out))
                out += struct.pack("<4I", 0, transitions, 4, transitions)
    return bytes(out)


def face(lnk, tables, vertices):
    """(apv, apa maps) for a costume's LNK section; (None, None) when it has no face."""
    channels = lnk_channels(lnk) if lnk else {}
    if LNK_EYES not in channels or LNK_MOUTH not in channels:
        return None, None

    def record(bone, kind, recipes, normals=None, mirror=False):
        obj = tables[0xfe][bone]
        need(obj is not None and 0 <= obj < len(vertices), "missing morph object")
        streams = [morph_stream(channels[kind], recipes, vertices[obj], mirror=mirror)]
        if normals is not None:
            streams.append(morph_stream(channels[normals], recipes, vertices[obj], normal=True, mirror=mirror))
        return obj | (0x80000000 if mirror else 0), streams

    records = [None, None, record(HEAD, LNK_EYES, EYE_FRAMES), record(HEAD, LNK_MOUTH, MOUTH_FRAMES),
               record(CHEST, LNK_CHEST, CHEST_FRAMES) if LNK_CHEST in channels else None]
    maps = [None, EYE_CODES, MOUTH_CODES]
    if any(k in channels for k in range(5, 9)):
        need(all(k in channels and len(channels[k][2]) == 10 for k in range(5, 9)), "unsupported hand targets")
        # Both hands rest in I3. 0x60467/0x6049a select the second hand's
        # mirrored writer (0x5deb0), which negates X on positions and normals.
        records[0] = record(11, 6, HAND_FRAMES, 8)
        records[1] = record(5, 5, HAND_FRAMES, 7, mirror=True)
        maps[0] = HAND_CODES
    return apv_section(records), maps


def convert_cat(cat, vertices, body):
    """-> (DOA2U CAT, the piece tables, [(object, bone a)] of the joints).
    vertices: the vertex count of each of the model's objects."""
    objects = len(vertices)
    script_off, phys_off, lnk_off, joint_off = cat_sections(cat)
    ends = sorted(o for o in (script_off, phys_off, lnk_off, joint_off, len(cat)) if o)
    def section(o): return cat[o:ends[ends.index(o) + 1]]
    tables = piece_map(section(script_off))
    joint_sec = section(joint_off)
    joints = [(joint_sec[d + 8], joint_bones(joint_sec, d)[0]) for d in joint_list(joint_sec)]
    need(all(0 <= obj < objects for obj, _ in joints), "a joint names an object the model lacks")

    def draws(table_bones):
        return b"".join(bytes((1, SLOT[bone], obj)) for bone, obj in table_bones if obj is not None) + b"\0"
    main = draws([*zip(range(15), tables[0xfe]), *zip((15, 16), tables.get(0xfd, [])),
                  *zip((19, 20), tables.get(0xfb, []))])
    need(all(obj < objects for obj in main[2::3]), "the piece map names an object the model lacks")
    apv, maps = face(section(lnk_off) if lnk_off else b"", tables, vertices)
    blobs = [(main, 1, 1)]
    if 0xf9 in tables:
        refl = draws(zip(range(15), tables[0xf9]))
        need(all(obj < objects for obj in refl[2::3]), "the reflection map names an object the model lacks")
        blobs.append((refl, 9, 1))
    # DOA3's f8 shadow prisms are DOA2U's tag 5 list: f0, the objects in bone order, fe.
    if 0xf8 in tables and None not in tables[0xf8]:
        need(all(0 <= obj < objects for obj in tables[0xf8]), "the shadow map names an object the model lacks")
        blobs.append((bytes((0xf0, *tables[0xf8], 0xfe)), 5, 1))
    blobs.append((body_table(body), 8, 16))
    if maps:
        blobs.append((lambda at: apa_blob(at, maps), 6, 16))
    tags, data, head_len = [(2, 0xffffffff)], bytearray(), 8 * (len(blobs) + 2)
    for blob, tag, alignment in blobs:
        data += bytes(align(head_len + len(data), alignment) - head_len - len(data))
        tags.append((head_len + len(data), tag))
        data += blob(head_len + len(data)) if callable(blob) else blob
    script = b"".join(struct.pack("<2I", v, t) for v, t in tags) + bytes(8) + data
    script += bytes(align(len(script), 16) - len(script))
    if phys_off:
        physics = convert_physics(section(phys_off))
        physics += bytes(align(len(physics), 16) - len(physics))
    else:
        physics = b"\xff" + bytes(15)     # no chains; without a section the game loads the character's own
    apv = apv or b""
    apv += bytes(align(len(apv), 16) - len(apv))
    # Header word 0x20 is "not encrypted" (0x289de0); the sections are offsets in the file.
    apv_at = 0x14 + len(script) + len(physics)
    out = struct.pack("<5I", 0x20, 0x14, 0x14 + len(script), apv_at if apv else 0, apv_at + len(apv))
    return out + script + physics + apv + convert_joints(joint_sec), tables, joints


def convert(xpr, cat, body):
    """A DOA3 costume (XPR0 and CAT) and its fighter's DOA3 body table -> (DOA2U XPR, DOA2U CAT)."""
    cat2, tables, joints = convert_cat(cat, [ob["vcount"] for ob in doa3_objects(xpr)], body)
    return convert_xpr(xpr, object_bones(tables, joints)), cat2


# ---- the life bar's face -----------------------------------------------------
# The disc's life-bar faces (spgame.xpr) are its Character Select icons
# (spchrsel.xpr) scaled into a 64 x 51 box inside a silver frame, one set per
# g_video_mode_flags bit 0: fitted on Ayane's, the first set stretches her
# 60 x 48 icon to 74 x 50 at (-6, 0) and the second to 66 x 54 at (0, -4).
FACE_FITS = ((74, 50, -6, 0), (66, 54, 0, -4))
FACE_W, FACE_H, FACE_ROWS, FRAME = 64, 64, 51, 2


def swizzled(x, y, w, h):
    """A texel's place in an Xbox swizzled texture: the x and y bits interleaved, x first."""
    out, bit, mx, my = 0, 0, 1, 1
    while mx < w or my < h:
        if mx < w:
            out |= (1 if x & mx else 0) << bit
            bit, mx = bit + 1, mx << 1
        if my < h:
            out |= (1 if y & my else 0) << bit
            bit, my = bit + 1, my << 1
    return out


def sprite_texture(xpr, index):
    """(width, height, ARGB per texel row by row) of a sprite file's index-th
    texture, counted as the game registers them (0xaaf80: a texture and its palette)."""
    head, p, found = u32(xpr, 8), 12, -1
    while p + 4 <= head and u32(xpr, p) != 0xffffffff:
        if u32(xpr, p) == 0x80000000:
            p += u32(xpr, p + 4) + 8
            continue
        need(u32(xpr, p) & 0x70000 == 0x40000, "not a sprite file")
        _, data, _, fmt, _ = struct.unpack_from("<5I", xpr, p)
        p += 20
        palette = None
        if p + 4 <= head and u32(xpr, p) & 0x70000 == 0x30000:
            palette = head + u32(xpr, p + 4)
            p += 12
        found += 1
        if found == index:
            need((fmt >> 8) & 0xff == 0x0b and palette is not None, "the sprite is not a palette texture")
            w, h = 1 << ((fmt >> 20) & 0xf), 1 << ((fmt >> 24) & 0xf)
            colours = struct.unpack_from("<256I", xpr, palette)
            texels = xpr[head + data:head + data + w * h]
            return w, h, [colours[texels[swizzled(x, y, w, h)]] for y in range(h) for x in range(w)]
    raise ValueError("the sprite file is shorter than its sprites")


def crop(image, left, top, right, bottom):
    w, h, texels = image
    need(0 <= left < right <= w and 0 <= top < bottom <= h,
         f"crop ({left}, {top}, {right}, {bottom}) outside {w}x{h} texture")
    return right - left, bottom - top, [texels[y * w + x] for y in range(top, bottom) for x in range(left, right)]


def resize(image, nw, nh):
    """Bilinear, per ARGB channel."""
    w, h, texels = image
    out = []
    for y in range(nh):
        fy = min(max((y + 0.5) * h / nh - 0.5, 0.0), h - 1.0)
        y0, ty = int(fy), fy - int(fy)
        y1 = min(y0 + 1, h - 1)
        for x in range(nw):
            fx = min(max((x + 0.5) * w / nw - 0.5, 0.0), w - 1.0)
            x0, tx = int(fx), fx - int(fx)
            x1 = min(x0 + 1, w - 1)
            a, b, c, d = texels[y0 * w + x0], texels[y0 * w + x1], texels[y1 * w + x0], texels[y1 * w + x1]
            out.append(sum(int(round(((a >> s & 255) * (1 - tx) + (b >> s & 255) * tx) * (1 - ty) +
                                     ((c >> s & 255) * (1 - tx) + (d >> s & 255) * tx) * ty)) << s
                           for s in (0, 8, 16, 24)))
    return nw, nh, out


def life_bar_face(icon, frame, fit):
    """A 64 x 64 life-bar face (ARGB, row by row): the select icon scaled by fit
    under the frame of another fighter's face of the same set."""
    need(frame[0] == FACE_W and frame[1] == FACE_H, "not a life-bar face")
    nw, nh, left, top = fit
    _, _, scaled = resize(icon, nw, nh)
    out = list(frame[2])
    for y in range(FRAME, FACE_ROWS - FRAME):
        for x in range(FRAME, FACE_W - FRAME):
            kept = frame[2][y * FACE_W + x]
            corner = min(x, FACE_W - 1 - x) < 6 and min(y, FACE_ROWS - 1 - y) < 6
            grey = len({kept >> 16 & 255, kept >> 8 & 255, kept & 255}) == 1
            if not (corner and (grey or kept >> 24 != 255)) and 0 <= x - left < nw and 0 <= y - top < nh:
                out[y * FACE_W + x] = scaled[(y - top) * nw + x - left]
    return out
