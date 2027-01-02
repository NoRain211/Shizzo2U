# SPDX-License-Identifier: GPL-3.0-or-later
"""Convert a PlayStation Dead or Alive (SLUS-00606) costume to DOA2U's .xpr and .cat layout.

The PlayStation game shares its bones, bone axes, hair chains and skirts with
Dead or Alive 1 Ultimate, so each costume is rewritten as a DOA1U costume for
costume_doa1.py. The triangles that bridge the joints have no DOA1U equivalent
and are handed over beside it.
"""
from dataclasses import dataclass
import hashlib
from pathlib import Path
import re
import struct

try:
    import numpy as np
except ImportError:
    np = None

from costume_doa1 import (
    FACE_FRAMES,
    HAND_FIST,
    HAND_FLAT,
    convert_doa1_costume,
)
from costume_doa1_exe import CHAIN_STATIC, Chain, Costume, Link, Node
from costume_doa4_rig import PARENT
from costume_format import u16, u32
from dedication_card import morton_tables

RAW_SECTOR, SECTOR, SECTOR_DATA = 2352, 2048, 24  # MODE2/2352: 2048 data bytes after the sync and headers
BOOT_NAME, PACK_NAME = b"SLUS_006.06", "PS_DOA.BIN"
PACK_SHA256 = "c7dc104e8211e39ae07c0d580827b1ca2ad99389c0d0bd0944a0e84dd7bf7b4e"
PACK_ENTRIES, PACK_TOC_SECTORS = 338, 2

# DOA fighter code -> (fighter number, first costume entry, costume count). Costumes come in 1P/2P pairs.
FIGHTERS = {
    "tin": (1, 54, 14),
    "lei": (12, 82, 14),
    "rai": (11, 120, 3),
    "kas": (5, 146, 14),
    "bas": (9, 194, 5),
    "aya": (13, 204, 14),
}

# Entry 0, the fight program, by load address.
CODE_BASE = 0x80094420
SKELETON_ROWS = 0x800E79DC  # s16[fighter]: first joint; Ayane uses Kasumi's skeleton and Bass Bayman's
SKELETONS = 0x800E6750      # s16[4] per bone: joint offset from the parent
CHAINS = 0x800E914C         # ptr[fighter * 14 + costume] -> {chain records, limits, positions}
CHAIN_TYPES = 0x800E8460    # 16 bytes: {u8 stiffness, u8, s16 gravity, s16 bias[3], ..., +13 u8 spring shift}
SKIRTS = 0x800EA5A8         # {u8 fighter, u8 costume, pad, config ptr}, 0xFF ends
FROM_CHEST = 0x7FFF         # position marker: the next record is relative to a chest vertex
LIMIT_CHEST, LIMIT_SAME = 0x7FFF, 0x7FFE  # limit markers: up to the slope of the chest; as the chain before

FACE_CODE_BASE = 0x8012D000  # the fighter's motion pack, which also holds the face table
FACE_PACKS = {"tin": 249, "kas": 253, "lei": 254, "rai": 255, "bas": 258, "aya": 259}
FACE_TABLE = 24              # pointer number in the pack
NO_FACE_PART = 0xFF
FACE_X, FACE_PARTS_X = 704, 832  # video memory columns of the face and of its eye and mouth parts

COSTUME_BASE = 0x80172800
SLOT_BODY, SLOT_LEFT_HAND, SLOT_RIGHT_HAND, SLOT_HAIR = 3, 5, 7, 10
SLOT_CHEST, SLOT_TEXTURES = 0, 14  # slots 1 and 2 count the vertices of slot 3 to 10 objects, 13 each
SLOT_BONES = {
    3: (0, 1, 2, 6, 7, 12, 13, 4, 8, 10, 14, 3, 9),
    4: (4, 8),
    6: (10, 14),
    8: (3,),
    9: (9,),
}
SPLIT_ARM_BONES = (0, 1, 2, 6, 7, 12, 13, 3, 9)  # slot 3 with its feet but without arms
HEAD, LEFT_HAND, RIGHT_HAND = 1, 5, 11
HAND_CODES = (0, HAND_FIST, HAND_FLAT)

STITCH = 0x805A
# Primitive type -> (packet bytes, corners, normals). Every packet is stored twice for double buffering.
PRIMITIVES = {
    0x0029: (40, 4, 0),
    0x8018: (32, 3, 1),
    0x8019: (40, 4, 1),
    0x801A: (40, 3, 3),
    0x801B: (52, 4, 4),
    0x803A: (40, 3, 3),
    0x803B: (52, 4, 4),
    STITCH: (40, 3, 3),
}
DOUBLE_SIDED = {0x0029, 0x803A, 0x803B}
FULL_TURN = 16               # DOA1U angles are 16 times finer
FLIP_VERTEX, FLIP_JOINT = (1, -1, -1), (1, 1, -1)
ADDED = 1                    # blend mode: picture + texel
GUTTER = 2
MAX_STRAY = 8                # words or rows


# ---- Disc -------------------------------------------------------------------

def track_path(path):
    """The data track of a .cue sheet, or `path` itself."""
    path = Path(path)
    if path.suffix.lower() != ".cue":
        return path
    found = re.search(r'^\s*FILE\s+(?:"([^"]+)"|(\S+))', path.read_text(encoding="utf-8-sig", errors="replace"), re.M | re.I)
    if found is None:
        raise ValueError(f"{path.name} names no track")
    track = path.parent / re.split(r"[/\\]", found[1] or found[2])[-1]
    if not track.is_file():
        raise FileNotFoundError(f"{track.name}, named by {path.name}, is not beside it")
    return track


def _read_file(stream, lba, size):
    stream.seek(lba * RAW_SECTOR)
    count = -(-size // SECTOR)
    raw = stream.read(count * RAW_SECTOR)
    if len(raw) != count * RAW_SECTOR:
        raise ValueError("the disc image is cut off")
    return b"".join(raw[i + SECTOR_DATA:i + SECTOR_DATA + SECTOR] for i in range(0, len(raw), RAW_SECTOR))[:size]


def _root_files(stream):
    """{name: (sector, size)} of the ISO 9660 root directory."""
    volume = _read_file(stream, 16, SECTOR)
    if volume[1:6] != b"CD001":
        return {}
    directory = _read_file(stream, *struct.unpack_from("<I4xI", volume, 156 + 2))
    files = {}
    for start in range(0, len(directory), SECTOR):
        at = start
        while at < min(start + SECTOR, len(directory)) and directory[at]:
            name = directory[at + 33:at + 33 + directory[at + 32]].split(b";")[0].decode("latin1")
            files[name] = struct.unpack_from("<I4xI", directory, at + 2)
            at += directory[at]
    return files


def read_pack(path):
    """The data pack of the player's disc, from its .cue or its Track 01 .bin."""
    track = track_path(path)
    wrong = f"{Path(path).name} is not Dead or Alive for PlayStation (USA, SLUS-00606)"
    with open(track, "rb") as stream:
        try:
            files = _root_files(stream)
        except (ValueError, IndexError, struct.error):
            raise ValueError(f"{wrong}; choose the .cue file or the Track 01 .bin") from None
        if "SYSTEM.CNF" not in files or PACK_NAME not in files:
            raise ValueError(f"{wrong}; choose the .cue file or the Track 01 .bin")
        if BOOT_NAME not in _read_file(stream, *files["SYSTEM.CNF"]):
            raise ValueError(wrong)
        pack = _read_file(stream, *files[PACK_NAME])
    if hashlib.sha256(pack).hexdigest() != PACK_SHA256:
        raise ValueError(f"{Path(path).name} is damaged or modified; dump the disc again")
    return pack


def pack_entry(pack, index):
    if not 0 <= index < PACK_ENTRIES:
        raise ValueError(f"the data pack has no entry {index}")
    size, *msf = struct.unpack_from("<I3B", pack, 8 * index)
    minute, second, frame = (10 * (b >> 4) + (b & 15) for b in msf)
    start = ((60 * minute + second) * 75 + frame + PACK_TOC_SECTORS) * SECTOR
    if start + size > len(pack):
        raise ValueError(f"entry {index} runs past the data pack")
    return pack[start:start + size]


class Memory:
    """A pack entry addressed the way the game does."""

    def __init__(self, data, base):
        self.data, self.base = data, base

    def read(self, layout, address):
        return struct.unpack_from("<" + layout, self.data, address - self.base)

    def u32(self, address):
        return self.read("I", address)[0]


# ---- Textures ---------------------------------------------------------------

@dataclass
class Tim:
    x: int
    y: int
    width: int      # in 16-bit video memory words
    height: int
    depth: int      # 0: 16 colours, 1: 256 colours
    palette: tuple  # video memory position


def load_tims(data, at):
    """Copy a run of TIM images into video memory. Returns (video memory, [Tim])."""
    video, tims = np.zeros((512, 1024), np.uint16), []

    def block(at):
        size, x, y, width, height = struct.unpack_from("<I4H", data, at)
        if size < 12 + 2 * width * height or x + width > 1024 or y + height > 512:
            raise ValueError(f"bad texture block at {at:#x}")
        video[y:y + height, x:x + width] = np.frombuffer(data, "<u2", width * height, at + 12).reshape(height, width)
        return at + size, (x, y, width, height)

    while at + 8 <= len(data) and u32(data, at) == 0x10:
        flags = u32(data, at + 4)
        if flags not in (8, 9):
            raise ValueError(f"unsupported texture type {flags:#x}")
        at, palette = block(at + 8)
        at, image = block(at)
        tims.append(Tim(*image, flags & 7, palette[:2]))
    return video, tims


def tim_texels(video, tim, palette, blend=None):
    """RGBA of a texture. Colour 0 is a hole; the top bit marks see-through texels of blended primitives."""
    words = video[tim.y:tim.y + tim.height, tim.x:tim.x + tim.width]
    bits = 8 if tim.depth else 4
    index = np.stack([(words >> s) & ((1 << bits) - 1) for s in range(0, 16, bits)], -1).reshape(tim.height, -1)
    x, y = palette
    color = video[y, x:x + (1 << bits)].astype(int)[index]
    rgb = np.stack([((color >> s) & 31) * 255 // 31 for s in (0, 5, 10)], -1)
    alpha = np.where(color == 0, 0, 255)
    if blend is not None:
        clear = color >> 15 == 1
        if blend == ADDED:  # DOA2U only mixes, so let bright texels cover and dark ones vanish
            light = rgb.max(-1)
            rgb = np.where(clear[..., None], rgb * 255 // np.maximum(light, 1)[..., None], rgb)
            alpha = np.where(clear, light, alpha)
        else:
            alpha = np.where(clear, 128, alpha)
    return np.concatenate([rgb, alpha[..., None]], -1).astype(np.uint8)


def pack_atlas(sizes):
    """Shelf-pack (width, height) cells. Returns (atlas width, atlas height, [(x, y)])."""
    order = sorted(range(len(sizes)), key=lambda i: (-sizes[i][1], -sizes[i][0], i))
    for width, height in ((256, 128), (256, 256), (256, 512), (512, 512), (1024, 512)):
        places, x, y, shelf = {}, 0, 0, 0
        for i in order:
            w, h = sizes[i][0] + 2 * GUTTER, sizes[i][1] + 2 * GUTTER
            if x + w > width:
                x, y, shelf = 0, y + shelf, 0
            shelf = max(shelf, h)
            if w > width or y + h > height:
                break
            places[i] = (x + GUTTER, y + GUTTER)
            x += w
        else:
            return width, height, [places[i] for i in range(len(sizes))]
    raise ValueError("the textures do not fit one atlas")


def _swizzled(rgba):
    """Xbox A8R8G8B8 bytes of an image."""
    height, width = rgba.shape[:2]
    xs, ys = morton_tables(width, height)
    out = np.zeros((width * height, 4), np.uint8)
    out[(np.array(ys)[:, None] | np.array(xs)).reshape(-1)] = rgba.reshape(-1, 4)[:, (2, 1, 0, 3)]
    return out.tobytes()


# ---- Costume pack -----------------------------------------------------------

@dataclass
class Polygon:
    kind: int
    uv: list
    page: int
    palette: tuple
    blend: object  # how a see-through primitive mixes with the picture, or None
    vertices: tuple
    normals: object


def read_objects(data, start):
    """The objects of a PMD block, as (vertices in metres, [[Polygon]])."""
    magic, _packets, vertex_at, count = struct.unpack_from("<4I", data, start)
    if magic != 0x42:
        raise ValueError(f"no PMD model at {start:#x}")
    at, objects, highest = start + 16, [], -1
    for _ in range(count):
        groups = struct.unpack_from(f"<{u32(data, at)}I", data, at + 4)
        at += 4 + 4 * len(groups)
        polygons = []
        for group in groups:
            number, kind = struct.unpack_from("<2H", data, start + group)
            if kind not in PRIMITIVES:
                raise ValueError(f"unknown primitive type {kind:#x}")
            size, corners, normals = PRIMITIVES[kind]
            corner_step = 12 if normals > 1 else 8  # Gouraud packets carry a colour per corner
            for i in range(number):
                p = start + group + 4 + i * (2 * size + 4 * corners + 8 * normals)
                uv = [tuple(data[p + 12 + corner_step * c:][:2]) for c in range(corners)]
                palette, = struct.unpack_from("<H", data, p + 14)
                page, = struct.unpack_from("<H", data, p + 14 + corner_step)
                vertices = tuple(v // 8 for v in struct.unpack_from(f"<{corners}I", data, p + 2 * size))
                normal = np.frombuffer(data, "<i2", 4 * normals, p + 2 * size + 4 * corners).reshape(-1, 4)
                if kind == STITCH or not normals:
                    normal = None  # a stitch stores addresses of lit colours here
                else:
                    normal = np.resize(normal[:, :3] * FLIP_VERTEX / 4096, (corners, 3))
                polygons.append(Polygon(kind, uv, page, ((palette & 63) * 16, palette >> 6),
                                        page >> 5 & 3 if data[p + 7] & 2 else None, vertices, normal))
                highest = max(highest, *vertices)
        objects.append(polygons)
    points = np.frombuffer(data, "<i2", 4 * (highest + 1), start + vertex_at).reshape(-1, 4)
    return points[:, :3] * FLIP_VERTEX / 1000, objects


def _find_tim(tims, polygon):
    """The texture a polygon samples, and its corners in that texture's texels."""
    per_word = 2 if (polygon.page >> 7) & 3 else 4
    x, y = (polygon.page & 15) * 64, (polygon.page >> 4 & 1) * 256
    u = np.array([c[0] for c in polygon.uv]) + x * per_word
    v = np.array([c[1] for c in polygon.uv]) + y
    middle_u, middle_v = (u.min() + u.max()) / 2 / per_word, (v.min() + v.max()) / 2

    def distance(i):
        tim = tims[i]
        return (max(tim.x - middle_u, middle_u - tim.x - tim.width + 1 / per_word, 0)
                + max(tim.y - middle_v, middle_v - tim.y - tim.height + 1, 0))

    # Lei Fang's lei02 hands have a sliver just past the edge of their texture.
    best = min((i for i, tim in enumerate(tims) if tim.depth == (per_word == 2)), key=distance, default=None)
    if best is None or distance(best) > MAX_STRAY:
        raise ValueError("a polygon samples no texture of its costume")
    tim = tims[best]
    u = np.clip(u - tim.x * per_word, 0, tim.width * per_word - 1)
    return best, np.stack([u, np.clip(v - tim.y, 0, tim.height - 1)], -1)


def face_parts(pack, stem):
    """{"shut", "parted", "open"} -> (x, y, width, height, source x, source y) in video memory, or None."""
    memory = Memory(pack_entry(pack, FACE_PACKS[stem[:3]]), FACE_CODE_BASE)
    parts, _talking, faces = memory.read("3I", memory.u32(FACE_CODE_BASE + 4 * FACE_TABLE))
    scripts = memory.read("3I", memory.u32(faces + 4 * int(stem[3:])))

    def part(number):
        if number == NO_FACE_PART:
            return None
        x, y, width, height, from_x, from_y = memory.read("6B", parts + 6 * number)
        return x + FACE_X, y, width, height, from_x + FACE_PARTS_X, from_y

    # Each script starts {frames, eyes, mouth}: at rest, shut eyes with a parted mouth, then an open mouth.
    (_f, _eyes, _mouth), (_f, shut, parted), (_f, _eyes, opened) = (memory.read("3B", s) for s in scripts)
    return {"shut": part(shut), "parted": part(parted), "open": part(opened)}


def _with_part(video, part):
    if part is None:
        return video
    x, y, width, height, from_x, from_y = part
    video = video.copy()
    video[y:y + height, x:x + width] = video[from_y:from_y + height, from_x:from_x + width]
    return video


class _Textures:
    """Collects the textures polygons use, then bakes them into one atlas and a set of faces."""

    def __init__(self, video, tims, parts):
        self.video, self.tims, self.parts = video, tims, parts
        self.cells, self.alpha = {}, {}
        part = next((p for p in parts.values() if p), None)
        self.face = part and next(
            (i for i, t in enumerate(tims) if t.x <= part[0] < t.x + t.width and t.y <= part[1] < t.y + t.height), None)
        if self.face is None:
            raise ValueError("the costume has no face texture")

    def locate(self, polygon):
        """(cell, corner texels, whether a corner's surroundings are see-through)"""
        tim, uv = _find_tim(self.tims, polygon)
        key = (tim, polygon.palette, polygon.blend)
        if key not in self.alpha:
            self.alpha[key] = tim_texels(self.video, self.tims[tim], polygon.palette, polygon.blend)[:, :, 3]
        low, high = uv.min(0), uv.max(0) + 1
        clear = self.alpha[key][low[1]:high[1], low[0]:high[0]].min() < 255
        return key, uv, bool(clear)

    def bake(self, cells):
        """Returns ([RGBA images: the atlas, then DOA1U's seven face frames], {cell: function of texels})."""
        images = [tim_texels(self.video, self.tims[tim], *rest) for tim, *rest in cells]
        width, height, places = pack_atlas([image.shape[1::-1] for image in images])
        atlas = np.zeros((height, width, 4), np.uint8)
        for image, (x, y) in zip(images, places):
            atlas[y - GUTTER:y + image.shape[0] + GUTTER, x - GUTTER:x + image.shape[1] + GUTTER] = np.pad(
                image, ((GUTTER, GUTTER), (GUTTER, GUTTER), (0, 0)), "edge")
        place = {cell: (np.array(at) + 0.5, np.array([width, height])) for cell, at in zip(cells, places)}

        tim = self.tims[self.face]
        plain, shut, parted, opened = (
            tim_texels(_with_part(self.video, part), tim, tim.palette)
            for part in (None, self.parts["shut"], self.parts["parted"], self.parts["open"]))
        side = [1 << (n - 1).bit_length() for n in plain.shape[:2]]
        pad = [(0, side[k] - plain.shape[k]) for k in (0, 1)]
        frames = [np.pad(f, (*pad, (0, 0)), "edge") for f in (plain, plain, parted, plain, opened, shut, plain)]
        assert len(frames) == FACE_FRAMES
        place["face"] = (np.array([0.5, 0.5]), np.array(side[::-1]))
        return [atlas, *frames], place


class _MeshBuilder:
    """Splits PlayStation vertices by normal and texture position, one strip list per material."""

    def __init__(self, points):
        self.points, self.rows, self.materials, self.source = points, {}, {}, []

    def add(self, polygon, cell, uv, blend, cull):
        normals = polygon.normals
        if normals is None:
            a, b, c = self.points[list(polygon.vertices[:3])]
            normal = np.cross(b - a, c - a)
            normals = np.repeat([normal / (np.sqrt((normal * normal).sum()) or 1)], len(uv), 0)
        strip = []
        for vertex, normal, at in zip(polygon.vertices, normals, uv):
            key = (vertex, *normal, cell, *at)
            if key not in self.rows:
                self.rows[key] = len(self.rows)
                self.source.append(vertex)
            strip.append(self.rows[key])
        self.materials.setdefault((cell == "face", blend, cull), []).append(strip)

    def vertices(self, place):
        out = np.zeros((len(self.rows), 8))
        for row, (vertex, nx, ny, nz, cell, u, v) in enumerate(self.rows):
            offset, size = place[cell]
            out[row] = (*self.points[vertex], nx, ny, nz, *((np.array([u, v]) + offset) / size))
        return out.astype("<f4")


def _sphere(points):
    middle = (points.min(0) + points.max(0)) / 2
    return struct.pack("<4f", *middle, np.linalg.norm(points - middle, axis=1).max())


def _compact_xpr(builders, images, place):
    """Write DOA1U's compact model container."""
    blob = bytearray(0x28 + 4 * len(builders))
    struct.pack_into("<4s3I", blob, 0, b"XPR0", 0, 0, 0x80000000)
    struct.pack_into("<4s4I", blob, 20, b"MDL\0", len(builders), len(images), 7, len(builders))
    data, vertex_offsets = bytearray(), []
    for i, builder in enumerate(builders):
        verts, at = builder.vertices(place), len(blob)
        struct.pack_into("<I", blob, 0x28 + 4 * i, at)
        mats, indices = bytearray(), []
        # The face comes first, then solid materials, then blended ones.
        for (face, blend, cull), strips in sorted(builder.materials.items(), key=lambda m: (not m[0][0], *m[0][1:])):
            used = verts[[v for strip in strips for v in strip], :3]
            mats += struct.pack("<4I", 0x80000000, (0x74 + 16 + 16 * len(strips)) // 4, blend, cull) + _sphere(used)
            mats += struct.pack("<I17f", 6, *[1.0] * 11, *[0.0] * 6)
            mats += struct.pack("<7I", 1, int(face), 0, 3 if blend else 2, 0x400, len(strips), 0)
            for strip in strips:
                mats += struct.pack("<4I", 2 * len(strip), len(indices), len(strip) - 2, 0)
                indices += strip
        head = bytearray(0x60)
        struct.pack_into("<4s", head, 0, b"OBJ\0")
        index_at = at + len(head) + len(mats) + 8
        struct.pack_into("<4I", head, 0x10, len(verts), len(data), len(indices), index_at)
        head[0x50:0x60] = _sphere(verts[:, :3])
        vertex_offsets.append(at + 0x14)
        blob += head + mats + bytes(8) + np.asarray(indices, "<u2").tobytes()
        blob += bytes(-len(blob) % 4)
        data += verts.tobytes()
    struct.pack_into("<I", blob, 16, len(blob) - 20)
    stored = {}
    for image in images:
        texels, (height, width) = _swizzled(image), image.shape[:2]
        if texels not in stored:  # unchanged face frames share one copy
            data += bytes(-len(data) % 128)
            stored[texels] = len(data)
            data += texels
        flags = 0x10629 | (width.bit_length() - 1) << 20 | (height.bit_length() - 1) << 24
        blob += struct.pack("<5I", 0x40001, stored[texels], 0, flags, 0)
    blob += b"\xff" * 4
    blob += bytes(-len(blob) % 2048)
    data += bytes(-len(data) % 2048)
    for at in vertex_offsets:
        struct.pack_into("<I", blob, at, u32(blob, at) + len(blob))
    struct.pack_into("<2I", blob, 4, len(blob) + len(data), len(blob))
    return bytes(blob + data)


def _skeleton(code, fighter):
    row, = code.read("h", SKELETON_ROWS + 2 * fighter)
    joints = np.array(code.read("60h", SKELETONS + 8 * row)).reshape(15, 4)
    return joints[:, :3] * FLIP_JOINT / 1000


def _chain_records(code, table):
    """[(bone, type, rest angles, [(position, chest vertex or None, limits)])] of a costume's chains."""
    records, limits, positions = code.read("3I", table)
    out = []
    while code.read("B", records)[0]:
        count, bone, kind, *rest = code.read("3B3x2h", records)
        records += 10
        links = []
        for _ in range(count):
            position, vertex = code.read("4h", positions), None
            if position[0] == FROM_CHEST:
                vertex, positions = position[2], positions + 8
                position = code.read("4h", positions)
            limit, slope = code.read("4h", limits), None
            if limit[1] == LIMIT_CHEST:
                limits += 8
                slope = code.read("4h", limits)[1:]
            links.append((np.array(position[:3]) * FLIP_JOINT / 1000, vertex, limit, slope))
            positions, limits = positions + 8, limits + 8
        out.append((bone, kind, rest, links))
    return out


def _skirt(code, fighter, number):
    row = SKIRTS
    while (key := code.read("2B", row)) != (fighter, number):
        if key[0] == 0xFF:
            return None
        row += 8
    config = code.u32(row + 4)
    bone, count = code.read("B", config + 5)[0], code.read("B", config + 11)[0]
    rows, roots = code.u32(config + 0x44), code.u32(config + 0x50)
    strands = []
    for i, length in enumerate(code.read(f"{count}B", config + 12)):
        root = np.array(code.read("3h", roots + 8 * i)) * FLIP_JOINT / 1000
        strands.append((root, list(code.read(f"{length}B", rows))))
        rows += length
    return bone, strands


def _chest_shapes(data, start, points, source):
    """The two shapes a chest swings between, on the split vertices of the chest mesh."""
    rest = points[source]
    shapes, moved = [], np.zeros(len(points), bool)
    at = start + 4
    for _ in range(min(u32(data, start), 2)):
        _pad, first, count = struct.unpack_from("<3I", data, at)
        move = np.zeros_like(points)
        move[first:first + count] = (
            np.frombuffer(data, "<i2", 4 * count, at + 12).reshape(-1, 4)[:, :3] * FLIP_VERTEX / 1000)
        moved |= move.any(1)
        shapes.append(rest + move[source])
        at += 12 + 8 * count
    index = np.flatnonzero(moved[source])
    return {"index": index, "rest": rest[index], "a": shapes[0][index], "b": shapes[-1][index]}


def read_costume(pack, stem):
    """Rewrite a costume as DOA1U's. Returns (Costume, compact .xpr, joints).

    `joints` lists the triangles bridging each joint as {bone: [([three (bone, vertex)], uv, blended)]}.
    """
    fighter, first, count = FIGHTERS[stem[:3]]
    number = int(stem[3:])
    if number >= count:
        raise ValueError(f"unknown costume {stem}")
    data = pack_entry(pack, first + 2 * number)
    code = Memory(pack_entry(pack, 0), CODE_BASE)
    slots = [p - COSTUME_BASE if p else 0 for p in struct.unpack_from("<15I", data)]
    video, tims = load_tims(data, slots[SLOT_TEXTURES])
    textures = _Textures(video, tims, face_parts(pack, stem))
    cells, builders, stitches = {}, [], []

    def build(points, polygons, head=False):
        builder = _MeshBuilder(points)
        for polygon in polygons:
            cell, uv, clear = textures.locate(polygon)
            cull = polygon.kind not in DOUBLE_SIDED
            if head and cell[0] == textures.face:
                cell, clear, cull = "face", False, False  # only the first material of a head blinks and talks
            else:
                cells.setdefault(cell, None)
            builder.add(polygon, cell, uv.tolist(), clear, cull)
        builders.append(builder)
        return len(builders) - 1

    def vertex_range(slot, number_in_slot):
        return (u16(data, slots[table] + 2 * (13 * (slot - SLOT_BODY) + number_in_slot)) for table in (2, 1))

    pools = {s: read_objects(data, slots[s]) for s in (*SLOT_BONES, SLOT_LEFT_HAND, SLOT_RIGHT_HAND, SLOT_HAIR)
             if slots[s]}
    bone_objects, vertex_bones = {}, {}
    for slot, bones in SLOT_BONES.items():
        if slot not in pools:
            continue
        points, objects = pools[slot]
        if slot == SLOT_BODY and len(objects) == len(SPLIT_ARM_BONES) + 1:
            bones = SPLIT_ARM_BONES
        for number_in_slot, polygons in enumerate(objects):
            if polygons and polygons[0].kind == STITCH:
                stitches += [(slot, polygon) for polygon in polygons]
                continue
            bone = bones[number_in_slot]
            bone_objects[bone] = (points, polygons)
            first_vertex, vertex_count = vertex_range(slot, number_in_slot)
            vertex_bones.update({(slot, first_vertex + v): bone for v in range(vertex_count)})
    hands = {}
    for bone, slot in ((LEFT_HAND, SLOT_LEFT_HAND), (RIGHT_HAND, SLOT_RIGHT_HAND)):
        points, objects = pools[slot]
        bone_objects[bone] = (points, objects[0])
        hands[bone] = objects[1:]

    offsets = _skeleton(code, fighter)
    nodes = [Node(build(*bone_objects[bone], head=bone == HEAD), offsets[bone]) for bone in range(15)]
    for bone, slot in ((LEFT_HAND, SLOT_LEFT_HAND), (RIGHT_HAND, SLOT_RIGHT_HAND)):
        shapes = [nodes[bone].obj, *(build(pools[slot][0], polygons) for polygons in hands[bone])]
        hands[bone] = dict(zip(HAND_CODES, shapes))

    hair = iter([build(pools[SLOT_HAIR][0], polygons) for polygons in pools[SLOT_HAIR][1]]
                if SLOT_HAIR in pools else [])
    chest_points, chest_source = bone_objects[0][0], builders[nodes[0].obj].source
    chains, top = [], None
    table = code.u32(CHAINS + 4 * (14 * fighter + number))
    for bone, kind, rest, records in _chain_records(code, table) if table else []:
        links = []
        for position, chest_vertex, limit, slope in records:
            low_x, high_x, low_z, high_z = limit
            if slope is not None:
                upper, lower, base = slope
                _x, y, z = (chest_points[lower] - chest_points[upper]) * FLIP_VERTEX
                top = round(base - 0x800 - np.arctan2(z, y) * 0x800 / np.pi)
            if high_x in (LIMIT_CHEST, LIMIT_SAME):
                high_x = top
            if chest_vertex is not None:
                position = position + chest_points[chest_vertex]
            # FLIP_VERTEX reverses turns around Z.
            links.append(Link(next(hair), position, tuple(FULL_TURN * a for a in (low_x, high_x, -high_z, -low_z))))
        if kind == CHAIN_STATIC:
            nodes[bone].children += [Node(link.obj, link.pos) for link in links]
            continue
        stiffness, gravity, *bias, shift = code.read("Bx4h3xB", CHAIN_TYPES + 16 * kind)
        chains.append(Chain(bone, links, None, stiffness, gravity / 1000, np.array(bias) * (-1, 1, 1) / 1000,
                            (FULL_TURN * rest[0], -FULL_TURN * rest[1], 1 / (1 << shift))))
    skirt = _skirt(code, fighter, number)
    if skirt is not None:
        obj = next(hair)
        source = builders[obj].source
        first_vertex, _count = vertex_range(SLOT_HAIR, len(pools[SLOT_HAIR][1]) - 1)
        nodes[skirt[0]].children.append(Node(obj, np.zeros(3)))  # its bone draws it; the chains only bend it
        skirt = (skirt[0], obj, [(root, [source.index(first_vertex + v) for v in rows]) for root, rows in skirt[1]])
    if next(hair, None) is not None:
        raise ValueError("a hair or cloth object hangs from nothing")

    chest = _chest_shapes(data, slots[SLOT_CHEST], chest_points, chest_source) if slots[SLOT_CHEST] else None
    joints = {}
    for slot, polygon in stitches:
        cell, uv, clear = textures.locate(polygon)
        cells.setdefault(cell, None)
        bones = [vertex_bones[slot, v] for v in polygon.vertices]
        bone = next((b for b in bones if PARENT.get(b) in bones), None)
        if bone is None or not set(bones) <= {bone, PARENT[bone]}:
            raise ValueError(f"a joint triangle spans bones {sorted(set(bones))}")
        corners = [(b, builders[nodes[b].obj].source.index(v)) for b, v in zip(bones, polygon.vertices)]
        joints.setdefault(bone, []).append((corners, cell, uv, clear))

    images, place = textures.bake(list(cells))
    for bone, triangles in joints.items():
        joints[bone] = [(corners, (uv + place[cell][0]) / place[cell][1], clear)
                        for corners, cell, uv, clear in triangles]
    costume = Costume(stem, "ps1", nodes, hands, chest, chains, skirt)
    return costume, _compact_xpr(builders, images, place), joints


def convert_doa1ps1_costume(pack, stem, stock_xpr, stock_cat, stock_offsets, host_cats):
    """Convert one costume into a DOA2U (xpr, cat) pair; see convert_doa1_costume for the host's data."""
    costume, source, joints = read_costume(pack, stem)
    return convert_doa1_costume(costume, source, stock_xpr, stock_cat, stock_offsets, host_cats, joints)
