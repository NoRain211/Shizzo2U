# SPDX-License-Identifier: GPL-3.0-or-later
"""Dead or Alive Xtreme 2 (Xbox 360) ribbons, skirts and cloth as DXC1 sections for costume_asset.c.

A suit's CAT holds a set for each body shape: DOAXBV's chain and skirt records
(suit_recipe.c), big-endian and a little rearranged, and DOA4's MULTI_CLOTH meshes.
What a chain or skirt moves is not in the CAT's draw list, and is modelled on its bone."""
import math
import struct

from costume_doa4_cloth import pack_mcl_layer, vertex_indices
from costume_doa4_x360 import Chunk, decls, u32s
from costume_format import np

RECORDS, CLOTH = 8, 20  # places in the CAT header
END = 999.0  # ends a list of points
WHOLE_VERTICES = 0xFFFF  # a chain that moves a mesh's vertices, not one rigid object for each link
TAPERED = 7
SHAPES = {1: 2, 2: 3, 3: 4, 4: 5, TAPERED: 8}  # to suit_skirt.h's
# The engine's thigh frames, whose z runs down the leg: bone, and which way their y runs along its x.
THIGHS = {0x82: (6, -1.0), 0x86: (12, 1.0)}
CHAIN_NODES, CHAIN_COLLIDERS = 20, 8  # suit_chain.h
SKIRT_SIZE, SKIRT_COLLIDERS = 32, 16  # suit_skirt.h


def section(cat, pointer, shape):
    """The part for one body shape of the pack a CAT header points to, or None."""
    at, = u32s(cat, pointer, 1)
    if not at:
        return None
    if cat[at:at + 6] != b"tdpack":
        raise ValueError("not a DOAX2 physics pack")
    table, = u32s(cat, at + 0x20, 1)
    first, = u32s(cat, at + table + 4 * shape, 1)
    return cat[at + first:] if first else None


def _colliders(data, at, limit):
    out = []
    while at and data[at + 1] != 0xFF:
        bone, kind = data[at], data[at + 1]
        p = struct.unpack_from(">6f", data, at + 4)
        at += 28
        if kind == TAPERED and bone in THIGHS:
            bone, side = THIGHS[bone]
            x, y, hip, knee, low, high = p
            p = side * y, -side * x, knee, hip, -high, -low
        elif kind == TAPERED or kind not in SHAPES or bone >= 32:
            raise ValueError(f"DOAX2 collider {kind} on bone {bone}")
        out.append(struct.pack("<2I6f", bone, SHAPES[kind], *p))
    if len(out) > limit:
        raise ValueError(f"DOAX2 physics has {len(out)} colliders")
    return out


def _draw(bone, obj, model):
    """Adds a mesh only the physics draws."""
    if obj not in model.placed:
        model.add_object(bone, obj)


def _hanger(word, obj, bone, model):
    """Where a chain hangs from a vertex of another mesh, on its own bone."""
    sources = decls(model.xpr.d, Chunk(model.xpr.d, model.geometry.offs[obj]))
    source = word >> 24 & 0x7F  # 7 stands for the last
    first = sum(entry[2] for entry in sources[:source if source < len(sources) else -1])
    stride = sources[min(source, len(sources) - 1)][4]
    vertex, rest = divmod(word & 0xFFFFFF, stride)
    if rest:
        raise ValueError(f"invalid DOAX2 chain root on object {obj}")
    return model.vertices[obj][first + vertex] + model.skeleton[model.bone[obj]] - model.skeleton[bone]


def _references(data, points, words, groups, model, obj):
    """[(group, part, vertex, point)]: a list of points for each group, each placing a run of vertices."""
    out = []
    for group in range(groups):
        while (point := struct.unpack_from(">4f", data, points))[0] != END:
            points += 16
            more = True
            while more:
                word, = u32s(data, words, 1)
                words += 4
                if word == 0xFFFFFFFF:
                    break
                more = word & 1
                index = int(vertex_indices(model, obj, np.array([word & ~1]))[0])
                out += [(group, *place, point[:3]) for place in model.placed[obj].get(index, ())]
        points += 16
    return out


def _chain(data, at, model):
    """RecompSuitChainShape and its vertices, or None when it moves none."""
    nodes, bone, anchor_object = data[at:at + 3]
    anchor, collision, draw, points, words = u32s(data, at + 0x44, 5)
    tag, obj = struct.unpack_from(">2H", data, draw)
    if not 0 < nodes <= CHAIN_NODES or bone >= 32:
        raise ValueError(f"DOAX2 chain of {nodes} links on bone {bone}")
    length, gravity, inertia, damping = struct.unpack_from(">4f", data, at + 4)
    root, force = struct.unpack_from(">3f", data, at + 0x14), struct.unpack_from(">3f", data, at + 0x24)
    decay, follow = struct.unpack_from(">2f", data, at + 0x34)
    if anchor:
        root = _hanger(anchor, anchor_object, bone, model)
    colliders = _colliders(data, collision, CHAIN_COLLIDERS)
    if tag == WHOLE_VERTICES:
        _draw(bone, obj, model)
        refs = _references(data, points, words, nodes, model, obj)
    else:  # a rigid object on each link, modelled from the link's start; one can be on several chains
        refs = []
        for node, obj in enumerate(struct.unpack_from(f">{nodes}H", data, draw)):
            model.add_object(bone, obj)
            refs += [(node, *place, model.vertices[obj][index] + (0, length, 0))
                     for index, places in model.placed[obj].items() for place in places]
    return _pack_chain(bone, nodes, (length, gravity, inertia, damping, decay, follow, *root, *force), colliders, refs)


def _pack_chain(bone, nodes, numbers, colliders, refs):
    if not refs:
        return None
    return struct.pack("<2I12fI", bone, nodes, *numbers, len(colliders)) \
        + b"".join(colliders).ljust(32 * CHAIN_COLLIDERS, b"\0") + struct.pack("<I", len(refs)) \
        + b"".join(struct.pack("<3I3f", *ref[:3], *ref[3]) for ref in refs)


def _rope(data, at, model):
    """A cord tied at both ends, as (a chain of the links between its points and its ends, its RecompSuitRope)."""
    links, bone, far = data[at] + 1, data[at + 4], data[at + 0x18]
    root, end = struct.unpack_from(">3f", data, at + 8), struct.unpack_from(">3f", data, at + 0x1C)
    length, gravity, damping, drag = struct.unpack_from(">4f", data, at + 0x2C)
    push = struct.unpack_from(">3f", data, at + 0x48) + struct.unpack_from(">3f", data, at + 0x58)
    collision, draw, points, words = u32s(data, at + 0x68, 4)
    tag, obj = struct.unpack_from(">2H", data, draw)
    if not 1 < links <= CHAIN_NODES or bone >= 32 or far >= 32 or tag != WHOLE_VERTICES:
        raise ValueError(f"unsupported DOAX2 cord of {links} links on bones {bone} and {far}")
    _draw(bone, obj, model)
    chain = _pack_chain(bone, links, (length, gravity, 0, damping, drag, 0, *root, 0, 0, 0),
                        _colliders(data, collision, CHAIN_COLLIDERS),
                        _references(data, points, words, links, model, obj))
    return chain, struct.pack("<I9f", far, *end, *push)


def _fixed(data, at, model):
    """Adds a mesh that only stays at its place on a bone."""
    obj, bone = struct.unpack_from(">HxB", data, at)
    x, y, z, *turn = struct.unpack_from(">6f", data, at + 4)
    if bone >= 32 or any(turn):
        raise ValueError(f"unsupported DOAX2 fixed object {obj} on bone {bone}")
    model.add_object(bone, obj, (x, y, z))


def _skirt(data, at, model):
    """RecompSuitSkirtShape as costume_asset.c reads it, and its vertices, or None when it moves none."""
    ring, axis, bone = data[at:at + 3]
    obj, columns, rows, split = struct.unpack_from(">H3B", data, at + 4)
    flags, = u32s(data, at + 12, 1)
    length, gravity, inertia, damping, radial, axial, decay, bend, _wind, step = \
        struct.unpack_from(">10f", data, at + 16)
    spacings, lengths, _angles, roots, words, collision, _, _, yaw, offsets = u32s(data, at + 0x38, 10)
    if axis != 1 or flags & 9 or yaw or not 0 < columns <= SKIRT_SIZE or not 0 < rows <= SKIRT_SIZE or bone >= 32:
        raise ValueError(f"unsupported DOAX2 skirt of {columns}x{rows} on bone {bone}")

    def sizes(table, count):
        found = struct.unpack_from(f">{count}f", data, table) if table else [length] * count
        return [length if size > 90 else size for size in found]

    def rest(root):  # recomp_suit_skirt_rest_direction()
        across = math.hypot(root[0], root[2])
        return (radial * root[0] / across, -axial, radial * root[2] / across) if across > 1e-6 else (0.0, -axial, 0.0)

    _draw(bone, obj, model)
    if flags & 0x80:
        refs = _references(data, offsets, words, columns * rows, model, obj)
    else:  # each grid point is its vertices' place
        at_points = struct.pack(">4f", 0, 0, 0, 0) + struct.pack(">4f", END, 0, 0, 0)
        refs = _references(data + at_points * (columns * rows), len(data), words, columns * rows, model, obj)
    if not refs:
        return None
    top = [struct.unpack_from(">3f", data, roots + 16 * i) for i in range(columns)]
    colliders = _colliders(data, collision, SKIRT_COLLIDERS)
    return struct.pack("<6I6f", bone, ring, columns // 2 if split == 0xFF else split, flags, columns, rows,
                       gravity, inertia, damping, decay, bend, step) \
        + struct.pack(f"<{rows + columns}f", *sizes(spacings, rows), *sizes(lengths, columns)) \
        + b"".join(struct.pack("<3f", *root) for root in top) \
        + b"".join(struct.pack("<3f", *rest(root)) for root in top) \
        + struct.pack("<I", len(colliders)) + b"".join(colliders) + struct.pack("<I", len(refs)) \
        + b"".join(struct.pack("<3I3f", *ref[:3], *ref[3]) for ref in refs)


def _cloth(cat, shape, model):
    """The cloth meshes as an MCL0 file (multi_cloth_load.c), writing DXC1 parts for objects."""
    data = section(cat, CLOTH, shape)
    if data is None:
        return b""
    if data[:11] != b"MULTI_CLOTH":
        raise ValueError("no MULTI_CLOTH in the DOAX2 cloth pack")

    def place(writes):
        return [(part, node, vertex * 32 | offset & 0x80000000) for obj, node, offset in writes
                for part, vertex in model.placed[obj].get((offset & 0x7FFFFFFF) // 32, ())]

    count, table = u32s(data, 24, 2)
    # One suit's cloth rests up to 8 cm from its mesh on one body shape.
    layers = [pack_mcl_layer(model, data[at:], 0, False, None, place, 0.1) for at in u32s(data, table, count)]
    layers = [layer for layer in layers if layer]
    return struct.pack("<4s3I", b"MCL0", 1, len(layers), 0) + b"".join(layers) if layers else b""


def sections(cat, shape, model):
    """DXC1's skirts, chains, cloth and ropes of a suit for one body shape."""
    data, skirts, chains, ropes = section(cat, RECORDS, shape), [], [], []
    for at in range(0, len(data or b""), 8):
        kind, place = data[at], u32s(data, at + 4, 1)[0]
        if kind == 0xFF:
            break
        if kind == 1:
            chains.append(_chain(data, place, model))
        elif kind == 2:
            skirts.append(_skirt(data, place, model))
        elif kind == 3:
            _fixed(data, place, model)
        elif kind == 15:
            ropes.append(_rope(data, place, model))
    skirts, chains = list(filter(None, skirts)), list(filter(None, chains))
    ropes = [rope for rope in ropes if rope[0]]
    ties = [struct.pack("<I", len(chains) + i) + tie for i, (_, tie) in enumerate(ropes)]
    chains += [chain for chain, _ in ropes]
    cloth = _cloth(cat, shape, model)
    return b"".join([struct.pack("<I", len(skirts)), *skirts, struct.pack("<I", len(chains)), *chains,
                     struct.pack("<I", len(cloth)), cloth, struct.pack("<I", len(ties)), *ties])
