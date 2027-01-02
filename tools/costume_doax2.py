# SPDX-License-Identifier: GPL-3.0-or-later
"""Dead or Alive Xtreme 2 (Xbox 360) swimsuits as DXC1 images for costume_asset.c.

A suit file holds only the suit: one set of meshes per body shape, drawn over
the girl's whole body from chr.afs. Both use DOAXBV's skeleton, unrotated at rest.
An accessory file holds rigid meshes and where each girl wears them.
"""
import struct

import costume_doa4_x360 as x360
from costume_doa4_x360 import Chunk, Xpr2, buffers, decls, u32s
import costume_doax2_physics as physics
from costume_format import np, require_numpy

# Archive code -> (name in costume_menu.c, body shape, head up, head forward in cm).
GIRLS = {
    "vks": ("kasumi", 0, 6.75, 1.75),
    "vay": ("ayane", 0, 6.75, 1.75),
    "vle": ("leifang", 1, 7.0, -0.5),
    "vht": ("hitomi", 1, 5.75, 1.5),
    "vhe": ("helena", 2, 8.25, 1.5),
    "vtn": ("tina", 3, 7.5, 1.5),
    "vcr": ("christie", 4, 5.0, 1.25),
}
OWNERS = {
    "vks": "Kasumi",
    "vay": "Ayane",
    "vco": "Kokoro",
    "vle": "Lei Fang",
    "vht": "Hitomi",
    "vhe": "Helena",
    "vls": "Lisa",
    "vtn": "Tina",
    "vcr": "Christie",
}

# An accessory CAT's ten placements in order; the last, unlisted, is the shop's shelf.
WEARERS = ("vtn", "vks", "vhe", "vle", "vay", "vht", "vls", "vcr", "vco")
# DOAX2's head above and in front of DOA2U's in cm, so that both games' eyes, which are as
# far apart on every girl, meet. GIRLS' head offsets fit the neck instead.
FACES = {
    "vks": (6.69, 1.79),
    "vay": (6.78, 1.78),
    "vle": (6.92, -0.46),
    "vht": (5.64, 1.38),
    "vhe": (8.24, 1.53),
    "vtn": (7.62, 1.54),
    "vcr": (6.40, 0.93),
}
HEAD = 1
SKULL = (0.0, 0.125, 0.0)  # its centre on DOA2U's head bone
HAT_SCALE = 1.1  # DOA2U's animated hair is thicker than the hair DOAX2's hats go over
FLAT_SOLE = -0.115  # flat shoes reach 0.10 m below the ankle; heels 0.13, under a raised foot
ACCESSORY_BONES = {"hea": {HEAD}, "fac": {HEAD}, "wri": {4, 10}, "ank": {3, 9}}

# CAT bones past DOA2U's own 0..14 -> DOAXBV's helper bones.
BONES = {**{bone: bone for bone in range(15)}, 18: 16, 19: 18, 20: 19, 21: 20, 22: 22, 23: 23}
# (bone, parent) in the order doax_bank() places them.
HIERARCHY = (
    (23, 2), (0, 23), (19, 0), (1, 19), (16, 0), (20, 0), (8, 16), (14, 20), (4, 8), (10, 14), (5, 4),
    (11, 10), (6, 2), (12, 2), (7, 6), (13, 12), (3, 7), (9, 13), (18, 3), (22, 9),
)
# Bones DOA2U lacks, from their parent; the neck and waist also from the bone past them.
RELATIVE = ((23, 2), (16, 0), (20, 0), (19, 0), (18, 3), (22, 9), (19, 1), (23, 0))

UPPER_ARMS = {8: 30, 14: 31}  # drawn on the bones costume_pose.c gives half the arm's twist, as DOAXBV does
FOREARMS = (4, 10)
HEEL_FOOT = -5  # the CAT's mark on a foot raised for heels, drawn in place of the flat foot and toes
TEXTURE_BITS = {12: 4, 15: 8, 6: 32}
BLEND, DEPTH_WRITE, CLOTH, BREAST_MORPH = 1, 2, 16, 32
# Extra stream order -> canonical (+X, -X, +Y, -Y, +Z, -Z); shape 1 swaps +X/-X.
MORPH_ORDER = {1: (3, 0, 4, 5, 1, 2)}
DEFAULT_MORPH_ORDER = (0, 3, 4, 5, 1, 2)
TRIANGLE_LIST, GREATER = 5, 4
HANDS = {12: 5, 31: 11}  # body object -> hand bone
HAND_STRIDE = 32
FIST_REACH, FLAT_REACH = 0.095, 0.180  # finger reach costume_inject.c takes for a fist and a flat hand
SPECULAR = 0.3  # the masks that dim DOAX2's highlights are not carried over


class Xpr(Xpr2):
    extra_header = 12


def draw_lists(cat):
    """{body shape: [(CAT bone, object, mark or None)]}."""
    if cat[:4] != b"CAT\0":
        raise ValueError("not a DOAX2 CAT file")

    def read(at, limit):
        out, mark = [], None
        while True:
            if at + 4 > limit:
                return None, at
            bone, = struct.unpack_from(">i", cat, at)
            if bone == -1:
                return out, at + 4
            if bone < 0:
                mark, at = bone, at + 4
                continue
            if bone not in BONES or at + 8 > limit:
                return None, at
            out.append((bone, u32s(cat, at + 4, 1)[0], mark))
            mark, at = None, at + 8

    # The five body shapes' list offsets follow the last list. Lists can be padded with
    # 0x00 or 0xFF bytes between lists, and 0xFF bytes before the table; some exclusive
    # suits follow the table with 0xFFFFFFFF or point a shape at an empty -1 list.
    best = None
    for at in range(24, min(len(cat) - 19, 4096), 4):
        table = u32s(cat, at, 5)
        used = [offset for offset in table if offset]
        if cat[at - 4:at] == b"\xff" * 4 and used and len(used) == len(set(used)) \
                and min(used) == 24 and max(used) < at and all(offset % 4 == 0 for offset in used):
            parsed, valid, prev_end = {}, True, 24
            for offset in sorted(used):
                if offset < prev_end or any(b not in (0x00, 0xFF) for b in cat[prev_end:offset]):
                    valid = False
                    break
                entries, prev_end = read(offset, at)
                if entries is None:
                    valid = False
                    break
                parsed[offset] = entries
            if valid and all(b == 0xFF for b in cat[prev_end:at]):
                out = {shape: parsed[offset] for shape, offset in enumerate(table) if offset and parsed[offset]}
                if out and (best is None or prev_end > best[0]):
                    best = (prev_end, out)
    if best is not None:
        return best[1]
    raise ValueError("no draw lists in the DOAX2 CAT")


def _hend3n(words):
    """Signed normalized 11:11:10 normals."""
    out = np.empty((len(words), 3), np.float32)
    for k, (shift, bits) in enumerate(((0, 11), (11, 11), (22, 10))):
        value = (words >> shift & (1 << bits) - 1).astype(np.int32)
        value -= (value >> (bits - 1)) << bits
        out[:, k] = np.maximum(-1.0, value / float((1 << (bits - 1)) - 1))
    return out


def _vertices(xpr, address, count, stride, elements, bones, rigid=False):
    """Rows of position, the weights D3D8 stores (all but the last; none when rigid), normal, uv."""
    def column(offset, kind, width):
        return np.ndarray((count, width), kind, xpr.d, address + offset, (stride, struct.calcsize(kind[1:])))

    found = {(usage, index): (offset, kind) for stream, offset, kind, usage, index in elements if stream == 0}
    layout = {name: found.get((name, 0)) for name in ("pos", "nrm", "uv", "weight")}
    if (layout["pos"] or (0, ""))[1] != "f3" or (layout["nrm"] or (0, ""))[1] != "hend3n" \
            or (layout["uv"] or (0, ""))[1] != "h2" or (layout["weight"] or (0, ""))[1] != (f"f{bones}" if bones > 1 else ""):
        raise ValueError(f"unsupported DOAX2 vertex layout {elements}")
    extents = [(layout["pos"][0], 12), (layout["nrm"][0], 4), (layout["uv"][0], 4)]
    if bones > 1:
        extents.append((layout["weight"][0], 4 * bones))
    if stride <= 0 or any(off < 0 or off + width > stride for off, width in extents):
        raise ValueError(f"invalid DOAX2 vertex stride {stride}")
    rows = [column(layout["pos"][0], ">f", 3)]
    if bones > 1:
        weights = column(layout["weight"][0], ">f", bones).astype(np.float32)
        total = weights.sum(1, keepdims=True)  # above 1 on a few vertices of many suits
        if not (weights >= -0.001).all() or not (total > 0.5).all():
            raise ValueError("invalid DOAX2 bone weights")
        if not rigid:
            rows.append((weights / total)[:, :-1])
    rows.append(_hend3n(column(layout["nrm"][0], ">I", 1)[:, 0]))
    rows.append(column(layout["uv"][0], ">e", 2))
    rows = np.hstack([np.asarray(row, np.float32) for row in rows])
    if not np.isfinite(rows).all():
        raise ValueError("DOAX2 vertices are not finite")
    return rows


def _triangles(strip):
    """A triangle strip with 0xFFFF restarts as a triangle list, without the empty ones."""
    a, b, c = strip[:-2], strip[1:-1], strip[2:]
    breaks = np.flatnonzero(strip == 0xFFFF)
    starts = np.zeros(len(strip), np.int64)
    starts[breaks] = breaks + 1
    odd = (np.arange(len(a)) - np.maximum.accumulate(starts)[:len(a)]) % 2 == 1
    keep = (a != 0xFFFF) & (b != 0xFFFF) & (c != 0xFFFF) & (a != b) & (b != c) & (a != c)
    return np.stack([np.where(odd, b, a), np.where(odd, a, b), c], 1)[keep].ravel()


def rest_positions(xpr):
    """{object: its rest position}."""
    out = {}
    for node, matrix in x360.world_matrices(xpr).items():
        if not np.allclose(matrix[:3, :3], np.eye(3), atol=1e-4):
            raise ValueError(f"DOAX2 node {node} is rotated at rest")
        out[node] = matrix[3, :3]
    return out


def body_skeleton(draw_list, rest):
    """{DOAXBV bone: rest position} from a body's own draw list."""
    out = {BONES[bone]: rest[obj] for bone, obj, _mark in draw_list}
    out[1] = rest[1]
    return out


def hand_poses(morphs):
    """{hand object: (vertices, their fist offsets, their flat offsets)} from a DOAX2 hand morph file."""
    if morphs[:4] != b"MPV\0":
        raise ValueError("not a DOAX2 hand morph file")
    out = {}
    for slot in u32s(morphs, 36, u32s(morphs, 32, 1)[0]):
        if not slot:
            continue
        if morphs[slot:slot + 4] != b"MPP\0":
            raise ValueError("damaged DOAX2 hand morph file")
        obj, mode, count = u32s(morphs, slot + 12, 3)
        if obj not in HANDS:
            continue
        offsets = u32s(morphs, slot + 24, count + 1)
        listed = np.frombuffer(morphs, ">u4", (offsets[1] - offsets[0]) // 4, slot + offsets[0])
        listed = listed[:np.flatnonzero(listed == 0xFFFFFFFF)[0]]
        group = np.cumsum(listed >> 31).astype(int)  # vertices at one place share a morph entry
        width = 6 if mode else 3
        shape = [np.frombuffer(morphs, ">f4", (group[-1] + 1) * width, slot + at).reshape(-1, width)[:, :3]
                 for at in offsets[1:]]
        reach = np.array([np.abs(points[:, 0]).max() for points in shape])
        fist, flat = (shape[int(np.abs(reach - want).argmin())] - shape[0] for want in (FIST_REACH, FLAT_REACH))
        vertices = (listed & 0x7FFFFFFF).astype(int) // HAND_STRIDE  # stored as byte offsets
        out[obj] = vertices, fist[group], flat[group]
    return out


MAX_MATERIAL_INDICES = 1 << 18
MAX_MODEL_INDICES = 1 << 20


def _breast_deltas(d, geometry, source, vertex_count, vertex_buffers, base_pos, shape):
    """(vertex_count, 18) float32 deltas in canonical (+X, -X, +Y, -Y, +Z, -Z) order, or None."""
    if shape is None:
        return None
    gd = Chunk(d, geometry.o + geometry.tab[2])
    o = gd.offs[source]
    tail, nstreams = u32s(d, o, 2)
    if nstreams != 7:
        return None
    streams = [u32s(d, o + tail + 16 * s, 2) for s in range(1, 7)]
    order = MORPH_ORDER.get(shape, DEFAULT_MORPH_ORDER)
    targets = []
    for idx in order:
        vbuf, stride = streams[idx]
        if stride != 12 or vbuf >= len(vertex_buffers):
            raise ValueError(f"invalid DOAX2 breast morph stream {idx + 1}")
        addr, size = vertex_buffers[vbuf]
        if vertex_count * 12 > size:
            raise ValueError(f"DOAX2 breast morph stream {idx + 1} overruns its buffer")
        target = np.ndarray((vertex_count, 3), ">f4", d, addr, (12, 4)).astype(np.float32)
        targets.append(target - base_pos)
    deltas = np.hstack(targets)
    if not np.isfinite(deltas).all():
        raise ValueError("DOAX2 breast morph deltas are not finite")
    return deltas if np.abs(deltas).max() > 1e-4 else None


class Model:
    """One body shape's textures and DXC1 parts from an XPR2 and its CAT."""

    def __init__(self, xpr, draw_list, skeleton, *, cloth, first_texture=0, first_part=0, hands=None, rest=None,
                 shape=None):
        require_numpy()
        self.xpr, self.cloth, self.first_texture, self.first_part = xpr, cloth, first_texture, first_part
        self.shape = shape
        self.physics = b""
        self.textures, self.parts, self.slots = [], [], {}
        self.covered_bones = set()
        self.total_indices = 0
        self.hands, self.hand_offsets = hands or {}, []
        chunks = xpr.chunks()
        self.geometry, self.info = chunks["MdlGeo"], chunks["MdlInfo"]
        self.vertex_buffers, self.index_buffers = buffers(xpr, b"VBUF"), buffers(xpr, b"IBUF")
        self.rest, self.skeleton = rest_positions(xpr) if rest is None else rest, skeleton
        # For costume_doa4_cloth.py: objects' bones and vertices as the disc has them, and
        # {object: {disc vertex: [(part, its vertex)]}} once the parts have dropped repeats.
        self.name, self.sources, self.base = "suit", [xpr], 1 << 16
        self.bone, self.vertices, self.placed = {}, {}, {}
        for bone, obj, _mark in draw_list:
            self.add_object(BONES[bone], obj)

    def _bone(self, node):
        """The bone at a palette node: joints share their bone's rest position."""
        at = self.rest[node]
        bone = min(self.skeleton, key=lambda b: float(np.sum((self.skeleton[b] - at) ** 2)))
        if np.linalg.norm(self.skeleton[bone] - at) > 0.02:
            raise ValueError(f"DOAX2 node {node} is not at a bone")
        return bone

    def _texture(self, number):
        if number not in self.slots:
            fmt, width, height, data = x360.texture(self.xpr, number)
            self.slots[number] = self.first_texture + len(self.textures)
            self.textures.append(struct.pack("<9I", fmt, width, height, 1, TEXTURE_BITS[fmt], 0, 0, len(data), 0) + data)
        return self.slots[number]

    def add_object(self, own_bone, obj, at=(0, 0, 0)):
        """Adds an object's parts, `at` a place on its bone."""
        d = self.xpr.d
        geometry = Chunk(d, self.geometry.offs[obj])
        info = self.info.offs[obj]
        ident, _, count = u32s(d, info + 0x34, 3)
        if ident != obj:
            raise ValueError(f"DOAX2 object {obj} is recorded as {ident}")
        if count > 4:
            raise ValueError(f"DOAX2 object {obj} has {count} bones")
        palette = struct.unpack_from(f">{count}h", d, info + 0x90) if count else (obj,)
        # The forearm's weights share out a twist DOA2U's forearm bone already has. Without
        # them it meets the elbow and wrist parts exactly, as DOAXBV's one-bone forearm does.
        rigid = own_bone in FOREARMS and len(palette) == 3
        bones, palette = len(palette), (obj,) if rigid else palette
        worlds = b""
        for node in palette:
            offset = np.eye(4, dtype=np.float32)
            offset[3, :3] = self.rest[obj] - self.rest[node] + at
            bone = own_bone if node == obj else self._bone(node)
            worlds += struct.pack("<I", UPPER_ARMS.get(bone, bone)) + offset.astype("<f4").tobytes()
        sources = decls(d, geometry)
        before_parts = len(self.parts)
        starts = np.cumsum([0] + [entry[2] for entry in sources])
        self.bone[obj], self.placed[obj] = own_bone, {}
        self.vertices[obj] = np.zeros((starts[-1], 3), np.float32)
        for material in geometry.offs:
            _, _, source, _, first, length, stages, stage_at, colors_at = u32s(d, material, 9)
            index_buffer, _, vertex_count, vertex_buffer, stride, elements = sources[source]
            if vertex_count < 4:  # placeholder triangle on an undrawn node
                continue
            if stride <= 0 or vertex_count > 0x10000:
                raise ValueError(f"DOAX2 object {obj} has invalid vertex count or stride")
            slot, _, number = u32s(d, material + stage_at, 3)
            if not stages or slot != 0 or number >= len(self.xpr.of(b"TX2D")):
                raise ValueError(f"DOAX2 object {obj} has no diffuse texture")
            address, size = self.vertex_buffers[vertex_buffer]
            index_address, index_size = self.index_buffers[index_buffer]
            if vertex_count * stride > size or 2 * (first + length) > index_size:
                raise ValueError(f"DOAX2 object {obj} overruns its buffers")
            total_indices = getattr(self, "total_indices", 0)
            if length > MAX_MATERIAL_INDICES or total_indices + length > MAX_MODEL_INDICES:
                raise ValueError(f"DOAX2 object {obj} has too many strip indices")
            self.total_indices = total_indices + length
            strip = np.frombuffer(d, ">u2", length, index_address + 2 * first).astype(np.int64)
            indices = _triangles(strip)
            if not indices.size:
                continue
            if indices.max() >= vertex_count:
                raise ValueError(f"DOAX2 object {obj} indexes past its vertices")
            rows = _vertices(self.xpr, address, vertex_count, stride, elements, bones, rigid)
            self.vertices[obj][starts[source]:starts[source + 1]] = rows[:, :3]
            width = rows.shape[1]
            hand_at = None
            if obj in self.hands:
                vertices, fist, flat = self.hands[obj]
                offsets = np.zeros((vertex_count, 6), np.float32)
                offsets[vertices] = np.hstack([fist, flat])
                hand_at = rows.shape[1]
                rows = np.hstack([rows, offsets])
            morph_at = None
            morph_deltas = _breast_deltas(d, geometry, source, vertex_count, self.vertex_buffers,
                                          rows[:, :3], self.shape)
            if morph_deltas is not None:
                morph_at = rows.shape[1]
                rows = np.hstack([rows, morph_deltas])
            # The disc repeats a vertex for each triangle strip; keep one of each used.
            used, indices = np.unique(indices, return_inverse=True)
            rows, welded = np.unique(rows[used], axis=0, return_inverse=True)
            indices = welded.ravel()[indices]
            for vertex, kept in zip((used + starts[source]).tolist(), welded.ravel().tolist()):
                self.placed[obj].setdefault(vertex, []).append((self.first_part + len(self.parts), kept))
            if hand_at is not None:
                self.hand_offsets.append(struct.pack("<3I", len(self.parts), own_bone, len(rows))
                                         + rows[:, hand_at:hand_at + 3].astype("<f4").tobytes()
                                         + rows[:, hand_at + 3:hand_at + 6].astype("<f4").tobytes())
            breast_blob = b""
            if morph_at is not None:
                deltas = rows[:, morph_at:morph_at + 18].reshape(-1, 6, 3)
                moving = np.flatnonzero(np.abs(deltas).max(axis=(1, 2)) > 1e-4)
                if moving.size:
                    selected = deltas[moving]
                    scale = float(np.abs(selected).max())
                    if scale > 1.0:
                        raise ValueError(f"DOAX2 object {obj} has oversized breast morph delta {scale}")
                    packed = np.empty(moving.size, dtype=[("v", "<u4"), ("d", "<i2", 18)])
                    packed["v"] = moving.astype("<u4")
                    packed["d"] = np.rint(selected * (32767.0 / scale)).clip(-32767, 32767).astype("<i2").reshape(moving.size, 18)
                    breast_blob = struct.pack("<fI", scale, int(moving.size)) + packed.tobytes()
            if hand_at is not None or morph_at is not None:
                rows = np.ascontiguousarray(rows[:, :width])
            colors = struct.unpack_from(">13f", d, material + colors_at)
            blend = u32s(d, material + 0x50, 1)[0] != 0
            flags = DEPTH_WRITE | (BLEND if blend else 0) | (CLOTH if self.cloth else 0) | (BREAST_MORPH if breast_blob else 0)
            ambient = [min(1.0, 2.0 * c) for c in colors[4:7]]
            if self.cloth:
                specular, power = [SPECULAR * c for c in colors[8:11]], colors[12]
            else:  # recomp_costume_part_is_skin()'s material, which takes the head's
                specular, power = [0.15, 0.1, 0.1], 10.0
            lit = struct.pack("<I17f", 1, *colors[:3], 1.0, *ambient, 1.0, *specular, 0.0, 0.0, 0.0, 0.0, 0.0, power)
            fvf = 0x112 if len(palette) == 1 else 0x110 | (4 + 2 * (len(palette) - 1))
            self.parts.append(
                struct.pack("<8I", 4 * rows.shape[1], fvf, TRIANGLE_LIST, len(rows), indices.size,
                            self._texture(number), flags, len(palette))
                + worlds + lit + struct.pack("<3I", blend, GREATER, 8) + breast_blob
                + rows.astype("<f4").tobytes() + indices.astype("<u2").tobytes())
        if len(self.parts) > before_parts:
            self.covered_bones.add(own_bone)


def body(code, xpr_bytes, cat, morphs):
    """(Model of the girl's body, its skeleton)."""
    lists = draw_lists(cat)
    shape = GIRLS[code][1]
    if set(lists) != {shape}:
        raise ValueError(f"{code} has an unexpected body shape")
    draw_list = [entry for entry in lists[shape] if entry[2] != HEEL_FOOT]
    xpr = Xpr(xpr_bytes)
    skeleton = body_skeleton(draw_list, rest_positions(xpr))
    return Model(xpr, draw_list, skeleton, cloth=False, hands=hand_poses(morphs), shape=shape), skeleton


def heel_feet(code, xpr_bytes, cat, first_texture):
    """Model of the girl's own feet, raised for heels."""
    draw_list, xpr = draw_lists(cat)[GIRLS[code][1]], Xpr(xpr_bytes)
    skeleton = body_skeleton([entry for entry in draw_list if entry[2] != HEEL_FOOT], rest_positions(xpr))
    return Model(xpr, [entry for entry in draw_list if entry[2] == HEEL_FOOT], skeleton, cloth=False,
                 first_texture=first_texture)


def suit(xpr_bytes, cat, shape, skeleton, first_texture, first_part):
    """Model of a suit's meshes for one body shape, or None when it has none."""
    draw_list = draw_lists(cat).get(shape)
    if not draw_list:
        return None
    model = Model(Xpr(xpr_bytes), draw_list, skeleton, cloth=True, first_texture=first_texture,
                  first_part=first_part, shape=shape)
    if not model.parts:
        return None
    model.physics = physics.sections(cat, shape, model)
    return model


def header(skeleton, texture_count, part_count):
    """DXC1's magic, counts and skeleton."""
    out = struct.pack("<4s4I", b"DXC1", 12, len(RELATIVE), texture_count, part_count)
    for bone, parent in RELATIVE:
        matrix = np.eye(4, dtype=np.float32)
        matrix[3, :3] = skeleton[bone] - skeleton[parent]
        out += struct.pack("<2I", bone, parent) + matrix.astype("<f4").tobytes()
    out += struct.pack("<I", len(HIERARCHY))
    for bone, parent in HIERARCHY:
        out += struct.pack("<2I3f", bone, parent, *(skeleton[bone] - skeleton[parent]))
    return out


def image_chunks(body_model, suit_model, skeleton):
    """A DXC1 image as chunks, so a pack stores the body and textures the suits share once."""
    if (suit_model.first_texture, suit_model.first_part) != (len(body_model.textures), len(body_model.parts)):
        raise ValueError("DOAX2 suit does not follow its body's textures and parts")
    textures = body_model.textures + suit_model.textures
    parts = body_model.parts + suit_model.parts
    # No joints, then the hand parts, two unfitted legs and no leg parts, and what moves on the suit.
    hands = struct.pack("<2I", 0, len(body_model.hand_offsets)) + b"".join(body_model.hand_offsets)
    return [header(skeleton, len(textures), len(parts)), *textures, *parts, hands + bytes(2 * 68 + 4), suit_model.physics]


def accessory_lists(cat, kind):
    """{girl: [(object, bone, its 4x4 row-vector placement on the bone)]} of an accessory CAT."""
    def word(at):
        if at < 0 or at + 4 > len(cat):
            raise ValueError("truncated DOAX2 accessory CAT")
        return u32s(cat, at, 1)[0]

    if cat[:4] != b"CAT\0":
        raise ValueError("not a DOAX2 CAT file")
    # Pairs of a section's tag and place, ended by a zero tag.
    at, table = word(4), None
    while (tag := word(at)) != 0:
        if tag == 0x01000B00:
            table = word(at + 4)
        at += 8
    if table is None:
        raise ValueError("no placements in the DOAX2 accessory CAT")
    out = {}
    for slot, code in enumerate(WEARERS):
        at, entries = word(table + 4 * slot), []
        while (obj := word(at)) != 0xFFFFFFFF:
            bone = word(at + 4)
            if at + 72 > len(cat) or bone not in ACCESSORY_BONES[kind] or len(entries) == 4:
                raise ValueError("unexpected placement in the DOAX2 accessory CAT")
            matrix = np.frombuffer(cat, ">f4", 16, at + 8).reshape(4, 4).astype(np.float32)
            if not np.isfinite(matrix).all() or np.abs(matrix).max() > 10 or (matrix[:, 3] != (0, 0, 0, 1)).any():
                raise ValueError("invalid placement in the DOAX2 accessory CAT")
            entries.append((obj, bone, matrix))
            at += 72
        if not entries:
            raise ValueError("no placement in the DOAX2 accessory CAT")
        out[code] = entries
    return out


PART_VERTICES = 32 + 68 + 72 + 12  # after a one-bone part's head, bone, material and alpha test


def _part_points(part):
    stride, _fvf, _kind, count = struct.unpack_from("<4I", part)
    return np.frombuffer(part, "<f4", count * stride // 4, PART_VERTICES).reshape(count, -1)[:, :3]


def _is_hat(points):
    """Whether head-bone positions reach over the crown and down both sides."""
    x, y, z = points.T
    return bool(x.min() < -0.06 and x.max() > 0.06 and ((abs(x) < 0.03) & (abs(z) < 0.05) & (y > 0.22)).any())


def fit_head(code, placed, meshes):
    """Moves 4x4 placements on DOAX's head bone to DOA2U's, and enlarges hats; meshes: their positions."""
    up, forward = FACES[code]
    for matrix in placed:
        matrix[3, 1:3] += up / 100, forward / 100
    points = [mesh @ matrix[:3, :3] + matrix[3, :3] for matrix, parts in zip(placed, meshes) for mesh in parts]
    if _is_hat(np.concatenate(points)):
        for matrix in placed:
            matrix[:3, :3] *= HAT_SCALE
            matrix[3, :3] = SKULL + (matrix[3, :3] - SKULL) * HAT_SCALE


def accessory(xpr_bytes, cat, kind, feet):
    """{girl: a DXC1 image as chunks} of an accessory, its head pieces placed on DOA2U's head bone.

    Only the placements differ between girls, so a pack stores the meshes and textures once.
    Heels also bring feet(girl, first texture)'s Model, which the game draws for the suit's flat feet."""
    require_numpy()
    lists, xpr, models, out = accessory_lists(cat, kind), Xpr(xpr_bytes), {}, {}
    for code in GIRLS:
        entries = lists[code]
        objects = tuple(obj for obj, _bone, _matrix in entries)
        if objects not in models:
            if max(objects) >= len(xpr.chunks()["MdlGeo"].offs):
                raise ValueError("DOAX2 accessory names a missing object")
            # Its placement takes the place of the object's own rest pose.
            model = Model(xpr, [], {}, cloth=True, rest={obj: np.zeros(3, np.float32) for obj in objects})
            models[objects] = model, []
            for obj in objects:
                first = len(model.parts)
                model.add_object(HEAD, obj)
                models[objects][1].append(model.parts[first:])
        model, meshes = models[objects]
        if not model.parts:
            raise ValueError("DOAX2 accessory has no meshes")
        placed = [matrix.copy() for _obj, _bone, matrix in entries]
        if kind in ("hea", "fac"):
            fit_head(code, placed, [[_part_points(part) for part in parts] for parts in meshes])
        textures, foot_parts = model.textures, []
        if kind == "ank":
            soles = [(_part_points(part) @ matrix[:3, :3] + matrix[3, :3])[:, 1].min()
                     for matrix, parts in zip(placed, meshes) for part in parts]
            if min(soles) < FLAT_SOLE:
                foot = feet(code, len(textures))
                if not {3, 9} <= foot.covered_bones:
                    raise ValueError(f"{code} has no feet for heels")
                textures, foot_parts = textures + foot.textures, foot.parts
        chunks = [struct.pack("<4s5I", b"DXC1", 5, 0, len(textures), len(model.parts) + len(foot_parts), 0), *textures]
        for (_obj, bone, _matrix), matrix, parts in zip(entries, placed, meshes):
            for part in parts:  # its one bone and offset follow the 32-byte head
                chunks += [part[:32], struct.pack("<I", bone) + matrix.astype("<f4").tobytes(), part[100:]]
        out[code] = chunks + foot_parts
    return out
