# SPDX-License-Identifier: GPL-3.0-or-later
"""Dead or Alive Xtreme 2 (Xbox 360) swimsuits as DXC1 images for costume_asset.c.

A suit file holds only the suit: one set of meshes per body shape, drawn over
the girl's whole body from chr.afs. Both use DOAXBV's skeleton, unrotated at rest.
"""
import struct

import costume_doa4_x360 as x360
from costume_doa4_x360 import Chunk, Xpr2, buffers, decls, u32s
from costume_format import np, require_numpy

# Archive code -> (name in costume_menu.c, body shape, head up, head forward in cm).
# DOAX2 also has Kasumi, Ayane and Kokoro, who are under 18: no suits for them.
GIRLS = {
    "vtn": ("tina", 3, 7.5, 1.5),
    "vhe": ("helena", 2, 8.25, 1.5),
    "vle": ("leifang", 1, 7.0, -0.5),
    "vht": ("hitomi", 1, 5.75, 1.5),
    "vcr": ("christie", 4, 5.0, 1.25),
}
OWNERS = {"vtn": "Tina", "vhe": "Helena", "vle": "Lei Fang", "vht": "Hitomi", "vcr": "Christie", "vls": "Lisa"}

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
SPLIT_FOOT = -5  # the CAT's mark on a foot drawn in place of the one-piece foot and toes
TEXTURE_BITS = {12: 4, 15: 8, 6: 32}
BLEND, DEPTH_WRITE, CLOTH = 1, 2, 16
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

    def read(at):
        out, mark = [], None
        while True:
            bone, = struct.unpack_from(">i", cat, at)
            if bone == -1:
                return out, at + 4
            if bone < 0:
                mark, at = bone, at + 4
                continue
            out.append((bone, u32s(cat, at + 4, 1)[0], mark))
            mark, at = None, at + 8

    # The shapes' list offsets follow the last list. A list can be padded, so look for them.
    at = 24
    for at in range(24, min(len(cat) - 28, 4096), 4):
        table = u32s(cat, at, 7)
        used = [offset for offset in table if offset]
        if cat[at - 4:at] == b"\xff" * 4 and used and min(used) == 24 and max(used) < at \
                and all(offset % 4 == 0 for offset in used):
            return {shape: read(offset)[0] for shape, offset in enumerate(table) if offset}
    raise ValueError("no draw lists in the DOAX2 CAT")


def _hend3n(words):
    """Signed normalized 11:11:10 normals."""
    out = np.empty((len(words), 3), np.float32)
    for k, (shift, bits) in enumerate(((0, 11), (11, 11), (22, 10))):
        value = (words >> shift & (1 << bits) - 1).astype(np.int32)
        value -= (value >> (bits - 1)) << bits
        out[:, k] = value / float((1 << (bits - 1)) - 1)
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


class Model:
    """One body shape's textures and DXC1 parts from an XPR2 and its CAT."""

    def __init__(self, xpr, draw_list, skeleton, *, cloth, first_texture=0, hands=None):
        require_numpy()
        self.xpr, self.cloth, self.first_texture = xpr, cloth, first_texture
        self.textures, self.parts, self.slots = [], [], {}
        self.hands, self.hand_offsets = hands or {}, []
        chunks = xpr.chunks()
        self.geometry, self.info = chunks["MdlGeo"], chunks["MdlInfo"]
        self.vertex_buffers, self.index_buffers = buffers(xpr, b"VBUF"), buffers(xpr, b"IBUF")
        self.rest, self.skeleton = rest_positions(xpr), skeleton
        for bone, obj, _mark in draw_list:
            self._object(BONES[bone], obj)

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

    def _object(self, own_bone, obj):
        d = self.xpr.d
        geometry = Chunk(d, self.geometry.offs[obj])
        info = self.info.offs[obj]
        ident, _, count = u32s(d, info + 0x34, 3)
        if ident != obj:
            raise ValueError(f"DOAX2 object {obj} is recorded as {ident}")
        palette = struct.unpack_from(f">{count}h", d, info + 0x90) if count else (obj,)
        if len(palette) > 4:
            raise ValueError(f"DOAX2 object {obj} has {len(palette)} bones")
        # The forearm's weights share out a twist DOA2U's forearm bone already has. Without
        # them it meets the elbow and wrist parts exactly, as DOAXBV's one-bone forearm does.
        rigid = own_bone in FOREARMS and len(palette) == 3
        bones, palette = len(palette), (obj,) if rigid else palette
        worlds = b""
        for node in palette:
            offset = np.eye(4, dtype=np.float32)
            offset[3, :3] = self.rest[obj] - self.rest[node]
            bone = own_bone if node == obj else self._bone(node)
            worlds += struct.pack("<I", UPPER_ARMS.get(bone, bone)) + offset.astype("<f4").tobytes()
        sources = decls(d, geometry)
        for material in geometry.offs:
            _, _, source, _, first, length, stages, stage_at, colors_at = u32s(d, material, 9)
            index_buffer, _, vertex_count, vertex_buffer, stride, elements = sources[source]
            if vertex_count < 4:  # placeholder triangle on an undrawn node
                continue
            slot, _, number = u32s(d, material + stage_at, 3)
            if not stages or slot != 0 or number >= len(self.xpr.of(b"TX2D")):
                raise ValueError(f"DOAX2 object {obj} has no diffuse texture")
            address, size = self.vertex_buffers[vertex_buffer]
            index_address, index_size = self.index_buffers[index_buffer]
            if vertex_count * stride > size or 2 * (first + length) > index_size:
                raise ValueError(f"DOAX2 object {obj} overruns its buffers")
            strip = np.frombuffer(d, ">u2", length, index_address + 2 * first).astype(np.int64)
            indices = _triangles(strip)
            if not indices.size:
                continue
            if indices.max() >= vertex_count:
                raise ValueError(f"DOAX2 object {obj} indexes past its vertices")
            rows = _vertices(self.xpr, address, vertex_count, stride, elements, bones, rigid)
            width = rows.shape[1]
            if obj in self.hands:
                vertices, fist, flat = self.hands[obj]
                offsets = np.zeros((vertex_count, 6), np.float32)
                offsets[vertices] = np.hstack([fist, flat])
                rows = np.hstack([rows, offsets])
            # The disc repeats a vertex for each triangle strip; keep one of each used.
            used, indices = np.unique(indices, return_inverse=True)
            rows, welded = np.unique(rows[used], axis=0, return_inverse=True)
            indices = welded.ravel()[indices]
            if obj in self.hands:
                self.hand_offsets.append(struct.pack("<3I", len(self.parts), own_bone, len(rows))
                                         + rows[:, width:width + 3].astype("<f4").tobytes()
                                         + rows[:, width + 3:].astype("<f4").tobytes())
                rows = np.ascontiguousarray(rows[:, :width])
            colors = struct.unpack_from(">13f", d, material + colors_at)
            blend = u32s(d, material + 0x50, 1)[0] != 0
            flags = DEPTH_WRITE | (BLEND if blend else 0) | (CLOTH if self.cloth else 0)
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
                + worlds + lit + struct.pack("<3I", blend, GREATER, 8)
                + rows.astype("<f4").tobytes() + indices.astype("<u2").tobytes())


def body(code, xpr_bytes, cat, morphs):
    """(Model of the girl's body, its skeleton)."""
    lists = draw_lists(cat)
    if set(lists) != {GIRLS[code][1]}:
        raise ValueError(f"{code} has an unexpected body shape")
    draw_list = [entry for entry in lists[GIRLS[code][1]] if entry[2] != SPLIT_FOOT]
    xpr = Xpr(xpr_bytes)
    skeleton = body_skeleton(draw_list, rest_positions(xpr))
    return Model(xpr, draw_list, skeleton, cloth=False, hands=hand_poses(morphs)), skeleton


def suit(xpr_bytes, cat, shape, skeleton, first_texture):
    """Model of a suit's meshes for one body shape, or None when it has none.

    A suit that covers neither chest nor hips is refused: the body is never drawn bare."""
    draw_list = draw_lists(cat).get(shape)
    if draw_list is None:
        return None
    model = Model(Xpr(xpr_bytes), draw_list, skeleton, cloth=True, first_texture=first_texture)
    if not {0, 2} <= {bone for bone, _obj, _mark in draw_list} or not model.parts:
        raise ValueError("DOAX2 suit has no chest or hip piece")
    return model


def header(skeleton, texture_count, part_count):
    """DXC1's magic, counts and skeleton."""
    out = struct.pack("<4s4I", b"DXC1", 7, len(RELATIVE), texture_count, part_count)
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
    textures = body_model.textures + suit_model.textures
    parts = body_model.parts + suit_model.parts
    # No joints, then the hand parts, then two unfitted legs and no leg parts.
    hands = struct.pack("<2I", 0, len(body_model.hand_offsets)) + b"".join(body_model.hand_offsets)
    return [header(skeleton, len(textures), len(parts)), *textures, *parts, hands + bytes(2 * 68 + 4)]
