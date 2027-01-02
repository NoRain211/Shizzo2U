# SPDX-License-Identifier: GPL-3.0-or-later
"""Convert a Dead or Alive 1 Ultimate costume to DOA2U's .xpr and .cat layout.

DOA1U shares DOA3's compact mesh container and bone axes, but swaps whole hand
meshes and face textures where DOA2U morphs. Each hand or face variant becomes
part of one mesh, and DOA2U's own shape sets collapse the ones not in use.
"""
from dataclasses import dataclass, replace
import struct

try:
    import numpy as np
except ImportError:
    np = None

from costume_doa1_joints import bend_joints, joint_section, triangles
from costume_doa1_physics import (
    borrow_colliders, chain_offsets, leg_capsules, physics_section, replace_section_b, section_b, split_skirt)
from costume_doa3 import _canonical_w, convert_xpr, triangle_count
from costume_doa3_physics import adapt_doa3_skeleton
from costume_doa4_rig import PARENT
from costume_format import (
    CAT_LIMIT,
    SLOT_OBJECTS,
    XPR_SLOT_LIMIT,
    apa_block,
    apv_sets,
    check_physics_limits,
    f32s,
    matmul,
    pack_apv_section,
    parse_xpr,
    pose_tables,
    require_numpy,
    u32,
)

CHEST, HEAD, LEFT_HAND, RIGHT_HAND = 0, 1, 5, 11
LEGS = 6, 12, 7, 13  # thighs, then shins
SKIRT_SPLITS = 2          # each doubles a skirt's strands
MIRRORED = 0x80000000     # shape set of a left-hand mesh, stored with X negated

# DOA2U hand pose keys that look like DOA1U's fist (shape 1) and flat hand (shape 4).
FIST_KEYS, FLAT_KEYS = frozenset({1, 8, 9, 14}), frozenset({6, 13, 16})
HAND_FIST, HAND_SPECIAL, HAND_FLAT = 1, 3, 4

# The head's first strip draws one of seven textures at the end of the file:
# 0 neutral, 2 mouth part open, 4 mouth open, 5 eyes shut. Lei Fang's 5 is a
# smile, and Raidou's 4 to 6 are blank.
FACE_FRAMES = 7
FACE_STATES = {"rai": 3}
PARTED, OPEN, OPEN_OF = 2, 4, {"rai": 3}
SHUT, SHUT_OF = 5, {"lei": 3, "rai": 1}

# Offsets in a regular DOA2U material record.
MAT_TEXTURES, MAT_NO_SPECULAR, MAT_STAGES, STAGE_BYTES, STAGE_KIND = 0x64, 0x68, 0x70, 16, 8


@dataclass
class _Mesh:
    verts: object  # (n, 8): position, normal, uv
    strips: list   # [(material record, vertex index per strip corner)]


def _decode(xpr):
    out = []
    for obj in parse_xpr(xpr)[3]:
        count, at, indices, index_at = obj.slots[0]
        index = np.frombuffer(xpr, "<u2", indices, index_at)
        out.append(_Mesh(
            np.frombuffer(xpr, "<f4", 8 * count, at).reshape(-1, 8).copy(),
            [(bytearray(xpr[m.off:m.off + m.size - 16]), index[m.tail[1]:m.tail[1] + m.tail[2] + 2].astype(int))
             for m in obj.mats],
        ))
    return out


def _bound(points):
    middle = (points.min(0) + points.max(0)) / 2
    return struct.pack("<4f", *middle, np.linalg.norm(points - middle, axis=1).max())


def _encode(meshes, source):
    """Write `meshes` as a regular MDL XPR0 with the textures of `source`."""
    header = u32(source, 8)
    textures = [bytearray(source[at:at + size]) for kind, at, size in parse_xpr(source)[0] if kind == 4]
    first = min(u32(t, 4) for t in textures)
    blob = bytearray(0x28 + 4 * len(meshes))
    struct.pack_into("<4s3I", blob, 0, b"XPR0", 0, 0, 0x80000000)
    struct.pack_into("<4s4I", blob, 20, b"MDL\0", len(meshes), len(textures), 0, len(meshes))
    data, buffers, vertex_offsets = bytearray(), bytearray(), []
    for i, mesh in enumerate(meshes):
        at = len(blob)
        struct.pack_into("<I", blob, 0x28 + 4 * i, at)
        records, indices = bytearray(), []
        for record, strip in mesh.strips:
            record = bytearray(record)
            record[16:32] = _bound(mesh.verts[strip, :3])
            records += record + struct.pack("<4I", 0x20, len(indices), len(strip) - 2, 2)
            indices += list(strip)
        head = bytearray(0xA0)
        struct.pack_into("<4s3I", head, 0, b"OBJ\0", 0, 4, len(indices))
        head[16:32] = _bound(mesh.verts[:, :3])
        struct.pack_into("<4I", head, 0x20, len(mesh.verts), len(data), len(indices), at + 0xA0 + len(records) + 8)
        vertex_offsets.append(at + 0x24)
        blob += head + records + struct.pack("<2I", 0, 0x12345678) + np.asarray(indices, "<u2").tobytes()
        blob += bytes(-len(blob) % 4)
        buffers += struct.pack("<3I", 0x800001, len(data), 0)
        data += mesh.verts.astype("<f4").tobytes()
    data += bytes(-len(data) % 128)
    moved = len(data) - first
    data += source[header + first:]
    struct.pack_into("<I", blob, 16, len(blob) - 20)
    blob += buffers
    for texture in textures:
        struct.pack_into("<I", texture, 4, u32(texture, 4) + moved)
        blob += texture
    blob += b"\xff" * 4
    blob += bytes(-len(blob) % 2048)
    data += bytes(-len(data) % 2048)
    for at in vertex_offsets:
        struct.pack_into("<I", blob, at, u32(blob, at) + len(blob))
    struct.pack_into("<2I", blob, 4, len(blob) + len(data), len(blob))
    return bytes(blob + data)


def _merge(meshes):
    """One mesh of several, and each part's vertex range."""
    strips, spans, at = [], [], 0
    for mesh in meshes:
        spans.append((at, at + len(mesh.verts)))
        strips += [(record, strip + at) for record, strip in mesh.strips]
        at += len(mesh.verts)
    return _Mesh(np.concatenate([m.verts for m in meshes]), strips), spans


def _placements(bones):
    """(bone, object, shift) of everything drawn, with nested nodes placed on their bone."""
    out = []

    def walk(node, bone, at):
        out.append((bone, node.obj, at))
        for child in node.children:
            walk(child, bone, at + child.pos)

    for bone, root in enumerate(bones):
        walk(root, bone, np.zeros(3))
    return out


def _turned(points, turn):
    return matmul(points.astype(float), turn.T)


def _smooth_normals(mesh):
    """Rebuild a mesh's normals from its triangles.

    DOA1U gives each vertex the flat normal of one polygon around it, so the two
    corners of a mouth can face different ways and light the face in patches.
    """
    points = mesh.verts[:, :3].astype(float)
    corner = np.unique(points.round(4), axis=0, return_inverse=True)[1].reshape(-1)
    total = np.zeros_like(points)
    for _record, strip in mesh.strips:
        tris = triangles(strip)
        a, b, c = points[tris].transpose(1, 0, 2)
        np.add.at(total, corner[tris], np.cross(b - a, c - a)[:, None])
    normals = total[corner]
    length = np.linalg.norm(normals, axis=1)
    found = length > 1e-9  # a card with two sides has no sum of its own
    mesh.verts[found, 3:6] = normals[found] / length[found, None]


def _light(meshes):
    """Let the stage light every mesh: DOA1U draws texture stages 2 and 3 unlit, DOA2U's 0 and 1 are the lit versions."""
    for mesh in meshes:
        for record, _strip in mesh.strips:
            struct.pack_into("<I", record, MAT_NO_SPECULAR, 1)
            for stage in range(u32(record, MAT_TEXTURES)):
                at = MAT_STAGES + STAGE_BYTES * stage + STAGE_KIND
                kind = u32(record, at)
                if kind in (2, 3):
                    blended = u32(record, 0) & 1
                    struct.pack_into("<I", record, at, int(kind == 3 and blended))


def _hold_head(meshes, head_objects, section, shift):
    """Move everything on the head bone by `shift` and return the updated physics section.

    DOA2U's head joint sits up to 46 mm above DOA1U's. Stretching the neck to it made the
    neck too long, so the joint moves alone and the head stays where DOA1U draws it.
    """
    for obj in head_objects:
        meshes[obj].verts[:, :3] += shift
    section = bytearray(section)
    for at in chain_offsets(bytes(section)):
        if section[at + 1] == HEAD:
            struct.pack_into("<3f", section, at + 0x14, *(np.array(f32s(section, at + 0x14, 3)) + shift))
    return bytes(section)


def _tag_offset(cat, tag):
    p = 0x14
    while u32(cat, p):
        if u32(cat, p + 4) == tag:
            return 0x14 + u32(cat, p)
        p += 8
    raise ValueError(f"template has no section {tag}")


def _build_cat(draws, template, shadows, sets):
    directory, body, start = [(2, 0xFFFFFFFF)], bytearray(), 0x40

    def add(tag, data):
        directory.append((start + len(body), tag))
        body.extend(data)

    draw_list = b"".join(bytes((1, bone, obj)) for bone, obj, _shift in draws) + b"\0"
    add(3, b"\xff" + bytes(0x4F))
    add(6, apa_block(template, start + len(body)))
    add(5, b"\xf0" + bytes(shadows) + b"\xfe")
    add(1, draw_list)
    add(9, draw_list)
    parts = b"".join(struct.pack("<2I", *entry) for entry in directory)
    section_a = parts.ljust(start, b"\0") + bytes(body)
    section_a += bytes(-len(section_a) % 4)
    physics = struct.pack("<2I", 0xFF, 0)
    morphs = pack_apv_section(sets)
    morphs += bytes(-len(morphs) % 4)
    b = 0x14 + len(section_a)
    c = b + len(physics)
    return struct.pack("<5I", 0x20, 0x14, b, c, c + len(morphs)) + section_a + physics + morphs + bytes(4)


def _shape_set(mesh, vertices, shapes, mirrored=False):
    """One set for pack_apv_section; the first shape must equal the mesh's own vertices."""
    if mirrored:
        shapes = [shape * (-1, 1, 1) + 0.0 for shape in shapes]
    return (mesh | (MIRRORED if mirrored else 0), vertices, shapes, np.zeros(0, int), [None] * len(shapes))


def _still_set(meshes, obj, count):
    return _shape_set(obj, np.zeros(1, int), [meshes[obj].verts[:1, :3]] * count)


def _hand_set(meshes, hands, fighter, left, count, poses):
    """Merge a side's hands and show the one that suits each DOA2U hand shape."""
    keys, between = poses
    order = sorted(hands)
    root = hands[0]
    meshes[root], spans = _merge([meshes[hands[shape]] for shape in order])
    full = meshes[root].verts[:, :3].copy()
    wrist = np.array([0.02 if left else -0.02, 0, 0])  # inside the forearm
    fist = HAND_FIST if HAND_FIST in hands else 0
    flat = HAND_FLAT if HAND_FLAT in hands else 0
    if fighter == "gen" and HAND_SPECIAL in hands:
        flat = HAND_SPECIAL  # Gen Fu has no flat hand; his special one is open

    def show(shape):
        points = np.repeat(wrist[None], len(full), 0)
        start, end = spans[order.index(shape)]
        points[start:end] = full[start:end]
        return points

    wanted = [0] * count
    for key, target in keys:
        if 0 < target < count:
            for i in (target, *between.get(target, ())):
                if i < count:
                    wanted[i] = fist if key in FIST_KEYS else flat if key in FLAT_KEYS else 0
    meshes[root].verts[:, :3] = show(0)
    shapes = [meshes[root].verts[:, :3], *(show(shape) for shape in wanted[1:])]
    return _shape_set(root, np.arange(len(full)), shapes, mirrored=left)


def _moves(reference):
    rest = reference[3][0]
    return [np.asarray(shape, float) - rest for shape in reference[3]]


def _face_sets(meshes, head, fighter, first_frame, eyes, mouth, eye_keys):
    """Add shut-eye and open-mouth copies of the face; DOA2U's eye and mouth shapes bring them out."""
    mesh = meshes[head]
    record, strip = mesh.strips[0]
    struct.pack_into("<I", record, MAT_STAGES, first_frame)
    used, local = np.unique(strip, return_inverse=True)
    face = mesh.verts[used]
    hidden = (mesh.verts[:, :3].min(0) + mesh.verts[:, :3].max(0)) / 2 - (0, 0, 0.02)

    def layer(frame, lift):
        copy_record = bytearray(record)
        struct.pack_into("<I", copy_record, MAT_STAGES, first_frame + frame)
        copy = face.copy()
        copy[:, :3] = hidden
        meshes[head], spans = _merge([meshes[head], _Mesh(copy, [(copy_record, local.reshape(-1))])])
        return np.arange(*spans[1]), face[:, :3] + lift * face[:, 3:6]

    parted = layer(PARTED, 0.001)
    opened = layer(OPEN_OF.get(fighter, OPEN), 0.001)
    shut = layer(SHUT_OF.get(fighter, SHUT), 0.002)
    away = np.repeat(hidden[None], len(face), 0)

    def rest_then(vertices, shapes):
        return [meshes[head].verts[vertices, :3], *shapes[1:]]

    moves = _moves(eyes)
    blink = next((moves[shape] for key, shape in eye_keys if key == 1 and shape < len(moves)), None)
    reach = 0.0 if blink is None else (blink * blink).sum()
    eye_shapes = [shut[1] if reach and (move * blink).sum() > 0.7 * reach else away for move in moves]

    sizes = np.array([np.linalg.norm(move, axis=1).max(initial=0) for move in _moves(mouth)])
    sizes = sizes / (sizes.max(initial=0) or 1)
    mouth_vertices = np.concatenate([parted[0], opened[0]])
    mouth_shapes = [np.concatenate([parted[1] if 0.3 < size <= 0.7 else away, opened[1] if size > 0.7 else away])
                    for size in sizes]
    return [_shape_set(head, shut[0], rest_then(shut[0], eye_shapes)),
            _shape_set(head, mouth_vertices, rest_then(mouth_vertices, mouth_shapes))]


def _chest_set(meshes, chest, shapes, reference):
    """Drive DOA2U's chest shapes with whichever DOA1U shape moves the same way."""
    index = shapes["index"]
    now = meshes[chest].verts[index, :3]
    options = [shapes[k] - shapes["rest"] for k in ("a", "b")]
    out = [now]
    for move in _moves(reference)[1:]:
        mean = move.mean(0)
        best = max(options, key=lambda o: float(o.mean(0) @ mean) / (np.linalg.norm(o.mean(0)) or 1))
        size = np.linalg.norm(best, axis=1).max() or 1
        out.append(now + best * min(1.0, np.linalg.norm(move, axis=1).max() / size))
    return _shape_set(chest, index, out)


def _bridge_materials(bridges, meshes, chest):
    """`bridges` of convert_doa1_costume with a material each, in the shape bend_joints takes."""
    out = {}
    for bone, parts in bridges.items():
        for corners, uv, blended in parts:
            record = bytearray(meshes[chest].strips[0][0])  # any lit material of the atlas
            struct.pack_into("<I", record, 0, 0x80000000 | blended)
            struct.pack_into("<I", record, 12, 0)  # draw both sides
            struct.pack_into("<I", record, MAT_STAGES + STAGE_KIND, int(blended))
            out.setdefault(bone, []).append((record, corners, uv))
    return out


def convert_doa1_costume(costume, src_xpr, stock_xpr, stock_cat, stock_offsets, host_cats, bridges=None):
    """Convert one costume from costume_doa1_exe.read_costumes into a DOA2U (xpr, cat) pair.

    `stock_xpr` and `stock_cat` are the host fighter's decrypted <host>00 costume, `stock_offsets`
    its joint offsets, and `host_cats` all of its decrypted .cat files. `bridges` lists the
    triangles that span a joint as {bone: [([three (bone, vertex)], uv, blended)]}.
    """
    require_numpy()
    frames = _canonical_w()
    chest, head = costume.bones[CHEST].obj, costume.bones[HEAD].obj
    source = parse_xpr(src_xpr)
    textures = sum(kind == 4 for kind, *_ in source[0])

    def positions(obj):
        count, at = source[3][obj].slots[0][:2]
        points = np.frombuffer(src_xpr, "<f4", 8 * count, at).reshape(-1, 8)[:, :3].astype(float)
        if obj == chest and costume.chest is not None:
            points[costume.chest["index"]] = costume.chest["rest"]  # the game replaces these at load
        return points

    chained = {link.obj for chain in costume.chains for link in chain.links}
    draws = [draw for draw in _placements(costume.bones) if draw[1] not in chained]
    turns = {obj: frames[bone] for bone, obj, _shift in draws}
    turns.update({obj: frames[bone] for bone, hands in costume.hands.items() for obj in hands.values()})
    regular = convert_xpr(src_xpr, turns, [])
    meshes = _decode(regular)
    skirt = None
    if costume.skirt is not None:
        bone, skirt, strands = costume.skirt
        strands = [(root, [[vertex] for vertex in rows]) for root, rows in strands]
        for _ in range(SKIRT_SPLITS):
            strands = split_skirt(meshes[skirt], strands)
        costume = replace(costume, skirt=(bone, skirt, strands))
    section, chained = physics_section(
        costume, lambda obj: meshes[obj].verts[:, :3].astype(float) if obj == skirt else positions(obj), frames)
    for _bone, obj, shift in draws:
        meshes[obj].verts[:, :3] += shift
    for obj, (turn, shift) in chained.items():
        verts = meshes[obj].verts
        verts[:, :3], verts[:, 3:6] = _turned(verts[:, :3], turn) + shift, _turned(verts[:, 3:6], turn)
    if costume.chest is not None:
        meshes[chest].verts[costume.chest["index"], :3] = costume.chest["rest"]
    if costume.fighter != "ps1":  # PlayStation costumes have their own vertex normals
        _smooth_normals(meshes[head])
    _light(meshes)

    offsets = {bone: costume.bones[bone].pos for bone in PARENT}
    section = _hold_head(meshes, {obj for bone, obj, _shift in draws if bone == HEAD}, section,
                         offsets[HEAD] - stock_offsets[HEAD])
    draft = _build_cat(draws, stock_cat, [node.obj for node in costume.bones], [_still_set(meshes, chest, 1)])
    stretched, moved = adapt_doa3_skeleton(
        _encode(meshes, regular), replace_section_b(draft, section),
        {**stock_offsets, HEAD: offsets[HEAD]}, source_offsets=offsets)
    section = section_b(moved)  # chain roots follow the stretched limbs
    meshes = _decode(stretched)

    references, tables = apv_sets(stock_cat), pose_tables(stock_cat)
    sets = [_hand_set(meshes, costume.hands[bone], costume.fighter, bone == LEFT_HAND, len(references[k][3]), tables[0])
            for k, bone in enumerate((RIGHT_HAND, LEFT_HAND))]
    first_frame = textures - FACE_FRAMES * FACE_STATES.get(costume.fighter, 1)
    sets += _face_sets(meshes, head, costume.fighter, first_frame, references[2], references[3], tables[1][0])
    if len(references) > 4:
        sets.append(_still_set(meshes, chest, len(references[4][3])) if costume.chest is None
                    else _chest_set(meshes, chest, costume.chest, references[4]))

    # DOA1U's limbs are open meshes and cast broken shadows; the host's shadow shapes are closed.
    shadows = range(len(meshes), len(meshes) + 15)
    stock_meshes = _decode(stock_xpr)
    listed = _tag_offset(stock_cat, 5) + 1
    meshes += [stock_meshes[obj] for obj in stock_cat[listed:listed + 15]]

    legs = leg_capsules({bone: meshes[costume.bones[bone].obj].verts[:, :3] for bone in LEGS})
    cat = replace_section_b(_build_cat(draws, stock_cat, shadows, sets), section)
    cat = borrow_colliders(cat, host_cats, stock_offsets, legs)
    joints = []
    limbs = {bone: meshes[node.obj] for bone, node in enumerate(costume.bones)}
    for bone, verts, strips, weights in bend_joints(
            limbs, stock_offsets, _bridge_materials(bridges or {}, meshes, chest)):
        joints.append((len(meshes), bone, stock_offsets[bone], verts, weights))
        meshes.append(_Mesh(verts, strips))
    if len(meshes) > SLOT_OBJECTS:
        raise ValueError(f"{len(meshes)} objects exceed the limit of {SLOT_OBJECTS}")
    xpr, cat = _encode(meshes, regular), cat[:u32(cat, 16)] + joint_section(joints)
    _verify(xpr, cat, references)
    return xpr, cat


def _verify(xpr, cat, references):
    if len(xpr) > XPR_SLOT_LIMIT or len(cat) > CAT_LIMIT:
        raise ValueError(f"costume is too large ({len(xpr)} xpr, {len(cat)} cat)")
    sets = apv_sets(cat)
    if [len(s[3]) for s in sets] != [len(s[3]) for s in references]:
        raise ValueError("shape counts do not match the host fighter")
    objs = parse_xpr(xpr)[3]
    for mesh, mirrored, index, shapes, _ni, _normals in sets:
        count, at = objs[mesh].slots[0][:2]
        verts = np.frombuffer(xpr, "<f4", 8 * count, at).reshape(-1, 8)[index, :3]
        if not np.isfinite(shapes).all() or not np.array_equal(shapes[0] * ((-1, 1, 1) if mirrored else 1), verts):
            raise ValueError(f"shape set of object {mesh} does not start at its vertices")
    triangle_count(xpr)
    check_physics_limits(cat)
