# SPDX-License-Identifier: GPL-3.0-or-later
"""Read Dead or Alive 2: Hardcore (PS2) costumes and rebuild them in DOA3's layout.

Hardcore's costumes are the direct ancestor of DOA3's: the same bones, joints,
int16 shapes and draw lists in PS2 containers. Each one becomes a DOA3 compact
.xpr and version 1 .cat, which costume_doa3.py then converts for DOA2U.
"""
from dataclasses import dataclass
import hashlib
from pathlib import Path
import struct

try:
    import numpy as np
except ImportError:
    np = None

from costume_doa3 import convert_doa3_pair
from costume_doa3_physics import _eye_metrics, _eye_opening_center, _shift_head_bone
from costume_doa4_rig import MEASURED_EYES
from costume_format import f32s, require_numpy, u16, u32
from dedication_card import morton_tables

SECTOR = 2048
EXECUTABLE = "SLUS_200.71"
EXECUTABLE_SHA256 = "fe58b29cdd7fb9ff80299d0a3fc5ef564b476a6109c3f4c92ebe8277bb7f30fe"
ARCHIVE = "ROM_00.BIN"
LOAD_BASE = 0x1FF000          # executable file offset -> address
FILE_TABLE, FILE_COUNT = 0x2F3584, 1655
HEAD = 1                      # bone


class HardcoreDisc:
    """The costume files of a Dead or Alive 2: Hardcore (USA) ISO."""

    def __init__(self, path):
        self.file = open(path, "rb")
        try:
            try:
                root = self._root()
            except (IndexError, struct.error):  # a malformed directory
                root = {}
            wrong = f"{Path(path).name} is not Dead or Alive 2: Hardcore for PlayStation 2 (USA, SLUS-20071)"
            if EXECUTABLE not in root or ARCHIVE not in root:
                raise ValueError(wrong)
            at, size = root[EXECUTABLE]
            self.exe = self._read(at, size)
            if hashlib.sha256(self.exe).hexdigest() != EXECUTABLE_SHA256:
                raise ValueError(wrong)
            self.archive, self.archive_size = root[ARCHIVE]
            if self.file.seek(0, 2) < self.archive + self.archive_size:
                raise ValueError(f"{Path(path).name} is cut off; dump the disc again")
            self.files = self._index()
        except BaseException:
            self.file.close()
            raise

    def __enter__(self):
        return self

    def __exit__(self, *_exc):
        self.file.close()

    def _read(self, at, size):
        self.file.seek(at)
        data = self.file.read(size)
        if len(data) != size:
            raise ValueError("the disc image is cut off")
        return data

    def _root(self):
        """{name: (offset, size)} of the ISO 9660 root folder."""
        self.file.seek(16 * SECTOR)
        volume = self.file.read(SECTOR)
        if len(volume) != SECTOR or volume[1:6] != b"CD001":
            return {}
        sector, size = u32(volume, 158), u32(volume, 166)
        folder, at, out = self._read(sector * SECTOR, size), 0, {}
        while at < size:
            if not folder[at]:
                at = (at // SECTOR + 1) * SECTOR
                continue
            name = folder[at + 33:at + 33 + folder[at + 32]].decode("latin-1").split(";")[0]
            out[name] = u32(folder, at + 2) * SECTOR, u32(folder, at + 10)
            at += folder[at]
        return out

    def _index(self):
        sizes, start, out = FILE_TABLE + 8 * FILE_COUNT, 0, {}
        for i in range(FILE_COUNT):
            at = u32(self.exe, FILE_TABLE + 8 * i) - LOAD_BASE
            name = self.exe[at:self.exe.index(b"\0", at)].decode("latin-1")
            size, end = struct.unpack_from("<2I", self.exe, sizes + 8 * i)
            out[name.rpartition("/")[2]] = start, size
            start = end
        return out

    def read(self, name):
        start, size = self.files[name]
        if start + size > self.archive_size:
            raise ValueError("the disc image is cut off")
        return self._read(self.archive + start, size)


# ---- Models -----------------------------------------------------------------

UNPACK_V4_32 = 0x6C
# GIF tag bits for a triangle strip with three registers per vertex.
STRIP_TAG, STRIP_TAG_MASK = 0x30024000, 0xF003C000


@dataclass
class Chunk:
    texture: int     # -1 for none
    flags: tuple     # raw material and chunk words
    bound: tuple     # sphere: centre, radius
    specular: tuple  # red, green, blue (0-255), power
    strips: list     # vertex indices into the object's vertices


@dataclass
class Mesh:
    verts: object    # (n, 8): position, normal, uv
    offsets: dict    # byte offset inside the object -> vertex index
    bound: tuple
    chunks: list


def read_model(psp):
    """[Mesh] of a .psp file, and the (width, height, format) of its textures in table order."""
    require_numpy()
    _head, objects_at, textures_at, objects, textures = struct.unpack_from("<5I", psp, 0)
    starts = [*struct.unpack_from(f"<{objects}I", psp, objects_at), objects_at]
    table = [struct.unpack_from("<3H", psp, textures_at + 12 * i) for i in range(textures)]
    return [_mesh(psp, start, end) for start, end in zip(starts, starts[1:])], table


def _plain_strips(first, turns):
    """Split a strip of the vertices from `first` on where it turns.

    A vertex whose y has its lowest bit set turns the strip: once a triangle has it in the middle,
    the next triangle keeps the vertex before it instead.
    """
    strips = [[]]
    for vertex, _ in enumerate(turns, first):
        strip = strips[-1]
        if len(strip) > 2 and turns[strip[-2] - first]:
            strips.append([strip[-3], strip[-1]])
        strips[-1].append(vertex)
    return strips


def _mesh(psp, start, end):
    rows, offsets, chunks, at = [], [], [], start + 0x20
    while at + 0x40 <= end and u32(psp, at) & 0x80000000:
        texture, flags, mode, qwords = struct.unpack_from("<iIII", psp, at + 0x20)
        stop, block, strips = at + 0x20 + 16 * qwords, at + 0x30, []
        while block < stop:
            size = u32(psp, block)
            if psp[block + 31] != UNPACK_V4_32 or not size:
                raise ValueError(f"unexpected model packet at {block:#x}")
            strip_count, strip = u32(psp, block + 32), block + 48 + 48  # past the clip fan's tag and colours
            for _ in range(strip_count):
                if psp[strip + 15] == UNPACK_V4_32:  # a long packet sends each strip on its own
                    strip += 16
                count, tag = u32(psp, strip) & 0x7FFF, u32(psp, strip + 4)
                if tag & STRIP_TAG_MASK != STRIP_TAG:
                    raise ValueError(f"unexpected strip tag {tag:#x} at {strip:#x}")
                strip += 16
                strips += _plain_strips(len(rows), [u32(psp, strip + 48 * i + 4) & 1 for i in range(count)])
                for i in range(count):
                    v = struct.unpack_from("<12f", psp, strip + 48 * i)
                    rows.append((*v[:3], *v[4:7], *v[8:10]))
                    offsets.append(strip + 48 * i - start)
                strip += 48 * count
            block += 16 + 16 * size
        if block != stop:
            raise ValueError(f"model chunk at {at:#x} does not end on a packet")
        # Every packet of a chunk repeats its specular colour after the clip fan's tag and colour.
        chunks.append(Chunk(texture, (*struct.unpack_from("<4I", psp, at), flags, mode), f32s(psp, at + 0x10, 4),
                            f32s(psp, at + 0x30 + 80, 4), strips))
        at = stop
    verts = np.array(rows, "<f4").reshape(-1, 8)
    verts.view("<u4")[:, 1] &= ~np.uint32(1)  # the turn bits
    verts, index = np.unique(verts, axis=0, return_inverse=True)
    index = index.reshape(-1)
    for chunk in chunks:
        chunk.strips = [index[s] for s in chunk.strips]
    return Mesh(verts, dict(zip(offsets, index.tolist())), f32s(psp, start + 16, 4), chunks)


# ---- Textures ---------------------------------------------------------------

PSMCT32, PSMT8 = 0, 0x13
OPAQUE = 1  # the model's texture formats: 0 is 1-bit alpha, 2 is 4-bit alpha


def _unswizzle8(data, width, height):
    """8-bit texels of a texture uploaded as 32-bit pixels of half its size."""
    y, x = np.mgrid[:height, :width]
    swap = (((y + 2) >> 2) & 1) * 4
    row = (((y & ~3) >> 1) + (y & 1)) & 7
    at = (y & ~15) * width + (x & ~15) * 2 + row * width * 2 + ((x + swap) & 7) * 4 + ((y >> 1) & 1) + ((x >> 2) & 2)
    return data[at]


def read_textures(tgs, table):
    """RGBA images, numbered as the model's chunks name them: those with alpha first."""
    require_numpy()
    images, texels = [], None
    for i in range(u32(tgs, 8)):
        at = u32(tgs, 0x30 + 4 * i)
        kind, low, high = u16(tgs, at), u32(tgs, at + 8), u32(tgs, at + 12)
        sent = u32(tgs, at + 0x50) * u32(tgs, at + 0x54) * 4
        data = np.frombuffer(tgs, "u1", sent, at + 0x80)
        if kind == 0:
            width, height = 1 << (low >> 26 & 15), 1 << ((low >> 30 | high << 2) & 15)
            if low >> 20 & 63 == PSMCT32:
                images.append(data.reshape(height, width, 4))
            elif low >> 20 & 63 == PSMT8 and sent == width * height:
                texels = _unswizzle8(data, width, height)
            else:
                raise ValueError(f"unexpected texture format {low >> 20 & 63:#x}")
        elif kind == 2:
            entry = np.arange(256)
            entry = entry & ~0x18 | (entry & 8) << 1 | (entry & 16) >> 1  # the palette is stored in 8x2 tiles
            images.append(data.reshape(256, 4)[entry][texels])
    order = sorted(range(len(table)), key=lambda t: table[t][2] & 0xFF == OPAQUE)
    if len(images) != len(table) or any(  # a texture can be stored smaller than the model says
            images[k].shape[1] * table[t][1] != images[k].shape[0] * table[t][0] for k, t in enumerate(order)):
        raise ValueError("textures do not match the model")
    for k, image in enumerate(images):
        alpha = np.minimum(image[..., 3].astype(int) * 255 // 128, 255).astype("u1")
        images[k] = np.dstack((image[..., :3], alpha))
    return images


# ---- Shapes (face, chest, hands) --------------------------------------------

EYES, MOUTH, CHEST, LEFT_HAND, RIGHT_HAND, LEFT_NORMALS, RIGHT_NORMALS = 0, 2, 3, 5, 6, 7, 8
SHAPE_BATCH = 128             # points per index list; a full list has no terminator


def read_shapes(apv, meshes, objects):
    """{slot: (vertex index groups, [int16 rows of the rest pose, then of each shape's move])}.

    `objects` is the object each bone draws.
    """
    out = {}
    for slot, bone in ((EYES, 1), (MOUTH, 1), (CHEST, 0), (LEFT_HAND, 5), (RIGHT_HAND, 11),
                       (LEFT_NORMALS, 5), (RIGHT_NORMALS, 11)):
        at = struct.unpack_from("<i", apv, 4 + 4 * slot)[0]
        if at < 0:
            continue
        offsets, normal = meshes[objects[bone]].offsets, 16 if slot in (LEFT_NORMALS, RIGHT_NORMALS) else 0
        shapes, count = struct.unpack_from("<2I", apv, at)
        parts = struct.unpack_from(f"<{shapes + 2}I", apv, at + 8)
        index, groups = at + parts[0], []
        for start in struct.unpack_from("<8H", apv, index):
            p, full = index + start, len(groups) + SHAPE_BATCH
            while start and len(groups) < min(count, full) and u16(apv, p):
                members = struct.unpack_from(f"<{u16(apv, p)}H", apv, p + 2)
                groups.append(sorted({offsets[16 * m - normal] for m in members}))
                p += 2 + 2 * len(members)
        if len(groups) != count:
            raise ValueError(f"shape slot {slot} has {len(groups)} of {count} points")
        out[slot] = groups, [np.frombuffer(apv, "<i2", 3 * count, at + p).reshape(-1, 3) for p in parts[1:]]
    return out


# ---- Draw lists and material colours ----------------------------------------

DRAW_LISTS = 0x2673E0 + LOAD_BASE       # table of each character's costumes
CHARACTERS = {"kas": 5, "aya": 13, "tin": 1, "lei": 12}
# Costume number of each file; the table has no entry for files the game never lists.
COSTUMES = {"kas06": 6, "kas09": 8, "kas10": 9, "kas13": 12, "aya06": 6, "aya07": 7, "tin03": 3, "tin04": 4, "lei05": 5}
# Hardcore's list markers -> DOA3's: bodies, eyes, shadows, hair and other pieces.
BODY, EYE = 0xFE, 0xFD
SHADOW, EXTRA = 0xFC, 0xFB
MARKERS = {BODY: 0xFE, EYE: 0xFD, SHADOW: 0xF8, EXTRA: 0xF7}
ONE = 128 / 255  # the PS2's 1.0 for a colour


def read_draw_lists(exe, stem):
    """({marker: [object]}, [(kind, object, material, flag, 17 colour floats)]) of a costume."""
    word = lambda address: u32(exe, address - LOAD_BASE)
    at = word(word(DRAW_LISTS + 4 * CHARACTERS[stem[:3]]) + 4 * COSTUMES[stem])
    tags = {}
    while word(at):
        tags[word(at) >> 16 & 0xFF] = word(at + 4) if word(at) & 0xFFFF == 0 else 0
        at += 8 if word(at) & 0xFFFF == 0 else 4
    groups, group, q = {}, None, tags[0] - LOAD_BASE
    while exe[q] != 0xFF:
        if exe[q] in MARKERS:
            group = groups.setdefault(exe[q], [])
        else:
            group.append(exe[q])
        q += 1
    colours, q = [], tags.get(2, 0) - LOAD_BASE
    while q > 0 and exe[q] != 0xFF:
        kind, obj, material, flag, _, _, r, g, b, _, power, *specular, _ = struct.unpack_from("<4B6fI3fI", exe, q)
        if kind in (1, 2, 3):
            tint = (r / ONE, g / ONE, b / ONE, 1.0)
            colours.append((kind, obj, material, flag, (*tint, *tint, *specular, 1.0, 0.0, 0.0, 0.0, 0.0, float(power))))
        q += 0x30
    return groups, colours


# ---- DOA3 .xpr --------------------------------------------------------------

TRANSPARENT = 0x2000000        # material word 0
NO_DEPTH_WRITE = 0x10000       # chunk mode
SWIZZLED_ARGB = 0x06


def build_xpr(meshes, textures):
    """DOA3 compact XPR0 of the meshes, with 32-bit swizzled textures."""
    see_through = [int(t[..., 3].min()) < 250 for t in textures]
    data, places = bytearray(), []
    for image in textures:
        data += bytes(-len(data) % 128)
        places.append(len(data))
        height, width = image.shape[:2]
        xs, ys = morton_tables(width, height)
        texels = np.zeros((width * height, 4), "u1")
        texels[np.array(ys)[:, None] | np.array(xs)] = image[..., [2, 1, 0, 3]]
        data += texels.tobytes()
    data += bytes(-len(data) % 128)

    base = 20                  # the MDL block's offset
    blob = bytearray(struct.pack("<5I4s4I", 0x30525058, 0, 0, 0x80000000, 0, b"MDL\0", len(meshes), len(textures), 0,
                                 len(meshes)))
    blob += bytes(4 * len(meshes))
    vertices, directory = [], b""
    for number, mesh in enumerate(meshes):
        struct.pack_into("<I", blob, 0x28 + 4 * number, len(blob))
        directory += struct.pack("<3I", 0x800001, len(data), 0)
        materials, indices = b"", []
        for chunk in mesh.chunks:
            strips = b""
            for strip in chunk.strips:
                strips += struct.pack("<4I", 2 * len(strip), len(indices), len(strip) - 2, 2)
                indices += strip.tolist()
            textured = chunk.texture >= 0
            blend = bool(chunk.flags[0] & TRANSPARENT or textured and see_through[chunk.texture])
            overlay = blend and chunk.flags[5] & NO_DEPTH_WRITE
            # The PS2 draws both sides of everything.
            body = struct.pack("<2I", blend | (2 << 16 if overlay else 0), 0) + struct.pack("<4f", *chunk.bound)
            body += struct.pack("<I17f", 1, *[1.0] * 8, *(c / 255 for c in chunk.specular[:3]), *[0.0] * 5,
                                chunk.specular[3])
            body += struct.pack("<I", textured)
            if textured:
                body += struct.pack("<4I", chunk.texture, 0, blend, 0x400)
            body += struct.pack("<2I", len(chunk.strips), 0) + strips
            materials += struct.pack("<2I", 0x80000000 | blend, 2 + len(body) // 4) + body
        index_at = len(blob) + 0x60 + len(materials) + 8
        blob += struct.pack("<4s3I", b"OBJ\0", 0, 0, len(indices))
        vertices.append((len(blob) + 4, len(data)))
        blob += struct.pack("<4I", len(mesh.verts), 0, len(indices), index_at) + bytes(48)
        blob += struct.pack("<4f", *mesh.bound) + materials + bytes(8) + struct.pack(f"<{len(indices)}H", *indices)
        blob += bytes(-len(blob) % 4)
        data += mesh.verts.tobytes()
    struct.pack_into("<I", blob, 16, len(blob) - base)
    for image, place in zip(textures, places):
        height, width = image.shape[:2]
        size = (width.bit_length() - 1) << 20 | (height.bit_length() - 1) << 24
        directory += struct.pack("<5I", 0x40001, place, 0, 0x10029 | SWIZZLED_ARGB << 8 | size, 0)
    blob += directory + b"\xff" * 4
    blob += bytes(-len(blob) % 2048)
    for at, place in vertices:
        struct.pack_into("<I", blob, at, len(blob) + place)
    data += bytes(-len(data) % 2048)
    struct.pack_into("<2I", blob, 4, len(blob) + len(data), len(blob))
    return bytes(blob + data)


# ---- DOA3 .cat --------------------------------------------------------------

# Hand poses -> shapes. Hardcore's hand shapes are DOA3's in the same order.
FIST = {1: (0, 1, 2)}
HANDS = {  # fighter: (left, right)
    "kas": ({**FIST, 3: (3, 4, 5), 4: (6, 7, 8), 6: (6, 7, 8), 8: (0, 1, 2), 9: (0, 1, 2), 10: (9,),
             11: (10, 11, 12), 13: (10, 11, 12), 27: (6,)},
            {**FIST, 3: (3, 4, 5), 4: (6, 7, 8), 6: (6, 7, 8), 8: (0, 9), 9: (0, 9), 10: (10,),
             11: (11, 12, 13), 13: (11, 12, 13), 27: (6,)}),
    "aya": ({**FIST, 4: (3, 4, 5), 6: (3, 4, 5), 10: (6,), 11: (7, 8), 13: (7, 8), 16: (9, 10, 11), 27: (3,)},) * 2,
    "tin": ({**FIST, 3: (3, 4, 5), 4: (6, 7, 8), 6: (6, 7, 8), 10: (9,), 16: (10, 11, 12), 27: (6,)},) * 2,
    "lei": ({**FIST, 3: (3, 4, 5), 4: (6, 7, 8), 6: (6, 7, 8), 10: (9,), 27: (6,)},) * 2,
}
POSES = 32


def _packed(count, blocks):
    """`count`, each block's offset from here (-1 for none), then the blocks."""
    head, at = struct.pack("<I", count), 4 + 4 * len(blocks)
    for block in blocks:
        head += struct.pack("<i", at if block else -1)
        at += len(block)
    return head + b"".join(blocks)


def _shape_section(shapes, fighter):
    entries = [b""] * (RIGHT_NORMALS + 1)
    for slot, (groups, rows) in shapes.items():
        words = [w for g in groups for w in (len(g), *g)] + [0]
        entry = _packed(len(rows) - 1, [struct.pack(f"<{len(words)}H", *words), *(r.tobytes() for r in rows)])
        entries[slot] = entry + bytes(-len(entry) % 4)
    tables = [bytes(8)] * 2  # face shapes are matched by how they move
    for poses in HANDS[fighter]:
        head, body = struct.pack("<2I", 0, POSES), b""
        for pose in range(POSES):
            keys = poses.get(pose, ())
            head += struct.pack("<2I", len(keys), 8 + 8 * POSES + len(body))
            body += struct.pack(f"<{len(keys)}I", *keys)
        tables.append(head + body)
    sets, poses = _packed(len(entries), entries), _packed(len(tables), tables)
    return struct.pack("<4s5I", b"LNK\0", 0, 0, 0, 24, 24 + len(sets)) + sets + poses


def _joint_section(dat, meshes):
    """The joints, with their seam vertices as DOA3 lists them."""
    base = u32(dat, 0)
    records, at = [], base
    while u32(dat, at):
        records.append(base + u32(dat, at))
        at += 4
    out = bytearray(-(-4 * (len(records) + 1) // 16) * 16)
    for number, record in enumerate(records):
        index, floats = base + u32(dat, record), base + u32(dat, record + 4)
        offsets, words = meshes[dat[record + 8]].offsets, []
        while u32(dat, index):  # a weight, then its lists of vertices
            words.append(u32(dat, index))
            index += 4
            while u32(dat, index):
                vertices = []
                while u32(dat, index):
                    vertices.append(32 * offsets[u32(dat, index)])
                    index += 4
                words += [*dict.fromkeys(vertices), 0xFFFFFFFF]
                index += 4
            words.append(0xFFFFFFFF)
            index += 4
        block = dat[floats:base + u32(dat, record)]
        struct.pack_into("<I", out, 4 * number, len(out))
        start = len(out) + 16
        out += struct.pack("<2I", start + len(block), start) + dat[record + 8:record + 16] + block
        out += struct.pack(f"<{len(words) + 1}I", *words, 0)
        out += bytes(-len(out) % 16)
    return bytes(out)


# ---- Hair and cloth ---------------------------------------------------------

ITEM, CHAIN, GRID, ACCESSORY, ALTERNATE, END = 0, 1, 2, 3, 0xFE, 0xFF
SKINNED = 0xFF00               # a chain that bends one object, not an object per link
ALWAYS_PULL = 0x10             # grid flag


def _vertex_groups(source, at, count, offsets):
    """`count` groups of vertices that share a point. Bit 0 says that the group goes on."""
    words = b""
    for _ in range(count):
        vertices = []
        while True:
            word = u32(source, at)
            at += 4
            vertices.append(32 * offsets[word & ~1])
            if not word & 1:
                break
        vertices = list(dict.fromkeys(vertices))
        words += struct.pack(f"<{len(vertices)}I", *(v | 1 for v in vertices[:-1]), vertices[-1])
    return words


def convert_physics(source, meshes):
    """DOA3 physics section. Kinds 9 and 0xFD are left out: they name nothing these costumes draw."""
    entries, last, at = [], None, 0
    while u32(source, at) != END:
        kind, record = u32(source, at), u32(source, at + 4)
        last = last if kind == ALTERNATE else kind
        if last in (CHAIN, GRID):
            entries.append((kind, last, record))
        elif kind == ITEM:
            if source[record] or any(source[record + 2:record + 0x34]):
                raise ValueError("an item that can fall off is not supported")
            entries.append((ACCESSORY, ITEM, record))
        at += 8
    out = bytearray(8 * len(entries) + 8)
    struct.pack_into("<I", out, 8 * len(entries), END)
    placed = {}

    def place(block):
        if block not in placed:
            placed[block] = len(out)
            out.extend(block + bytes(-len(block) % 4))
        return placed[block]

    def colliders(at):
        end = at
        while at and source[end + 1] != 0xFF:
            end += 28
        return place(source[at:end + 4]) if at else 0

    def chain(r):
        links, ids = source[r], u32(source, r + 0x58)
        first, obj = struct.unpack_from("<2H", source, ids)
        positions = indices = 0
        if first >= SKINNED:
            at = u32(source, r + 0x5C)
            end, left = at, links
            while left:
                left -= f32s(source, end, 1)[0] > 900  # each link's points end in a row of 999s
                end += 16
            positions = place(source[at:end])
            indices = place(_vertex_groups(source, u32(source, r + 0x60), (end - at) // 16 - links, meshes[obj].offsets))
        return place(source[r:r + 0x14] + source[r + 0x20:r + 0x2C] + bytes(4) + source[r + 0x30:r + 0x3C] + bytes(4)
                     + source[r + 0x40:r + 0x50]
                     + struct.pack("<8I", 0, colliders(u32(source, r + 0x54)),
                                   place(source[ids:ids + 2 * max(links, 2)]), positions, indices, 0, 0, 0))

    def grid(r):
        kind, bone, own, obj, strands, links, _, flags = source[r:r + 8]
        roots = u32(source, r + 0xE0)
        points = _vertex_groups(source, u32(source, r + 0xE4), strands * links, meshes[obj].offsets)
        return place(struct.pack("<8BI", kind, 1, bone, own, obj, strands, links, 0xFF, flags & ALWAYS_PULL)
                     + source[r + 8:r + 0x30]
                     + struct.pack("<10I", place(source[r + 0x30:r + 0x60]), place(source[r + 0xA0:r + 0xE0]),
                                   place(source[r + 0x60:r + 0xA0]), place(source[roots:roots + 16 * strands]),
                                   place(points), colliders(u32(source, r + 0xE8)), 0, 0, 0, 0))

    def item(r):
        return place(struct.pack("<H2B24x", u16(source, r + 0x36), 2, source[r + 1]))

    convert = {ITEM: item, CHAIN: chain, GRID: grid}
    for number, (kind, base, record) in enumerate(entries):
        struct.pack_into("<2I", out, 8 * number, kind, convert[base](record))
    return bytes(out)


# ---- Whole costumes ---------------------------------------------------------

def build_cat(dat, shapes, meshes, groups, colours, fighter):
    """DOA3 version 1 .cat."""
    lists = b"".join(bytes((MARKERS[m], *objects)) for m, objects in groups.items()) + b"\xff"
    lists += bytes(-len(lists) % 4)
    looks = b"".join(struct.pack("<4H17f", *record[:4], *record[4]) for record in colours) + b"\xff" * 4
    out, places = bytearray(0x14), []
    for section in (struct.pack("<6I", 0, 0, 0x18, 3, 0x18 + len(lists), 0) + lists + looks,
                    convert_physics(dat[u32(dat, 4):], meshes),
                    _shape_section(shapes, fighter), _joint_section(dat, meshes)):
        out += bytes(-len(out) % 16)
        places.append(len(out))
        out += section
    struct.pack_into("<5I", out, 0, 1, *places)
    return bytes(out)


def _seat_hidden_eyes(xpr, cat, stock_xpr, stock_cat, fighter):
    """Lift the head onto the eyes where convert_doa3_pair cannot: Ayane's stock fringe hides the opening."""
    stock_bones, _, front, _ = _eye_metrics(stock_xpr, stock_cat)
    opening = _eye_opening_center(xpr, _eye_metrics(xpr, cat)[0][1])
    if _eye_opening_center(stock_xpr, stock_bones[1]) is not None or opening is None:
        return xpr, cat
    # Kasumi's, Tina's and Lei Fang's openings sit 1 mm below the eye and 3 mm behind the eyeball's front.
    _, y, z = MEASURED_EYES[fighter]
    xpr, cat = bytearray(xpr), bytearray(cat)
    _shift_head_bone(xpr, cat, np.array([0.0, y - 0.001 - opening[1], z + front - 0.003 - opening[2]]))
    return bytes(xpr), bytes(cat)


def convert_hardcore_costume(disc, stem, stock_xpr, stock_cat, stock_offsets):
    """DOA2U (xpr, cat) of a costume."""
    groups, colours = read_draw_lists(disc.exe, stem)
    meshes, table = read_model(disc.read(f"{stem}.psp"))
    textures = read_textures(disc.read(f"{stem}.tgs"), table)
    shapes = read_shapes(disc.read(f"{stem}.apv"), meshes, groups[BODY])
    cat = build_cat(disc.read(f"{stem}.dat"), shapes, meshes, groups, colours, stem[:3])
    # Kasumi's and Ayane's head bone is lower than DOA2U's, but their heads are drawn as much higher on it.
    # Leave it out, or the chest is stretched up to the bone and hides the neck.
    offsets = {bone: offset for bone, offset in stock_offsets.items() if bone != HEAD}
    xpr, cat = convert_doa3_pair(build_xpr(meshes, textures), cat, stock_xpr, stock_cat, allow_big_xpr=True,
                                 stock_offsets=offsets)
    return _seat_hidden_eyes(xpr, cat, stock_xpr, stock_cat, stem[:3])
