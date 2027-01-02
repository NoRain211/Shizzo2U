# SPDX-License-Identifier: GPL-3.0-or-later
"""Read costumes from an installed Dead or Alive 5 Last Round (PC).

`Game` finds the tables in the player's own game.exe and unpacks archive
entries; `Tmc` reads a TMC/TMCL model. Nothing from the game is stored here:
the archive key is a text the executable holds.
"""
from dataclasses import dataclass, field
from pathlib import Path
import struct
import zlib

try:
    import numpy as np
except ImportError:
    np = None

BODY, BODY_L, HAIR, FACE, CHANGE, COLORS, COLORS_L = 25, 26, 17, 19, 8, 23, 24
NONE = 0xFFFF
CHARACTER_STRIDE = 0x24
COSTUME_STRIDE = 28
BLOCK = 0x4000
KEY_START = b"Except as expressly authorized"
# Entries of these kinds are stored as they are.
PLAIN = (b"texc", b"char", b"dlic", b"PHYD", b"LANG", b"tdpa", b"sprp", b"ecb\0", b"SCEN", b"XWSF", b"UNDD", b"TNF\0")
# DOA5 keeps DOA2U's character numbers.
CHARACTERS = {0: "zac", 1: "tin", 2: "jan", 3: "ein", 4: "ryu", 5: "kas", 6: "gen", 7: "hel", 8: "leo", 9: "bas",
              11: "hyt", 12: "lei", 13: "aya", 20: "cri", 21: "kor", 24: "bay"}


@dataclass
class Hair:
    """One hairstyle of a costume: resource numbers, 0 where there is none."""
    hair: int
    face: int


@dataclass
class Costume:
    character: int
    index: int
    body: int
    hairs: list = field(default_factory=list)  # the default first
    colors: int | None = None  # the default color set, where the body has only small stand-ins


def section_reader(exe):
    """Virtual address -> file offset for a 32-bit executable, None when unmapped."""
    pe = struct.unpack_from("<I", exe, 0x3C)[0]
    if exe[:2] != b"MZ" or exe[pe:pe + 4] != b"PE\0\0" or struct.unpack_from("<H", exe, pe + 24)[0] != 0x10B:
        raise ValueError("game.exe is not a 32-bit Windows program")
    count, optional = struct.unpack_from("<H12xH", exe, pe + 6)
    base = struct.unpack_from("<I", exe, pe + 24 + 28)[0]
    sections = [struct.unpack_from("<4I", exe, pe + 24 + optional + 40 * i + 8) for i in range(count)]
    spans = [(base + va, min(raw_size, len(exe) - raw), raw) for _size, va, raw_size, raw in sections if raw]

    def offset(va):
        for start, size, raw in spans:
            if start <= va < start + size:
                return raw + va - start
        return None
    return offset, spans


def text_at(data, at, limit=200):
    return data[at:at + limit].split(b"\0", 1)[0].decode("latin1")


class Game:
    def __init__(self, folder):
        self.folder = Path(folder)
        exe = self.folder / "game.exe"
        if not exe.is_file():
            raise ValueError(f"{folder} has no game.exe: choose the Dead or Alive 5 Last Round folder")
        self.exe = exe.read_bytes()
        self.offset, self.spans = section_reader(self.exe)
        at = self.exe.find(b"\0" + KEY_START) + 1
        if not at:
            raise ValueError("game.exe holds no archive key: this version is not supported")
        self.key = np.frombuffer(self.exe[at:self.exe.index(b"\0", at)], np.uint8)
        self.resources = self._resources()
        self.types = np.array([r[1] for r in self.resources] + [0])
        self.characters = self._characters()
        self._archives = {}

    def _resources(self):
        """The longest run of {name, type, archive, small negative number} rows."""
        best = (0, 0)
        for start, size, raw in self.spans:
            words = np.frombuffer(self.exe, "<u4", size // 4, raw)
            low, high = self.spans[0][0], self.spans[-1][0] + self.spans[-1][1]
            for phase in range(4):
                rows = words[phase:phase + (len(words) - phase) // 4 * 4].reshape(-1, 4)
                good = ((rows[:, 3] >= 0xFFFF0000) & (rows[:, 1] < 64) & (rows[:, 0] >= low) & (rows[:, 0] < high)
                        & (rows[:, 2] >= low) & (rows[:, 2] < high))
                edges = np.flatnonzero(np.diff(np.concatenate(([0], good.view(np.int8), [0]))))
                if len(edges):
                    runs = edges[1::2] - edges[::2]
                    k = int(runs.argmax())
                    best = max(best, (int(runs[k]), raw + 4 * (phase + 4 * int(edges[2 * k]))))
        if best[0] < 1000:
            raise ValueError("game.exe holds no resource table: this version is not supported")
        rows = np.frombuffer(self.exe, "<u4", best[0] * 4, best[1]).reshape(-1, 4).tolist()
        names = {}

        def name(va):
            if va not in names:
                at = self.offset(va)
                names[va] = text_at(self.exe, at) if at is not None else ""
            return names[va]
        return [(name(n), kind, name(archive)) for n, kind, archive, _ in rows]

    def _words(self, va, count):
        at = self.offset(va)
        if at is None or at + 4 * count > len(self.exe):
            return None
        return struct.unpack_from(f"<{count}I", self.exe, at)

    def _kind(self, resource):
        return int(self.types[resource]) if resource < len(self.resources) else 0

    def _is_costume(self, va):
        row = self._words(va, 7)  # an unused slot has no body
        return row is not None and (row[0] == row[1] == NONE or self._kind(row[0]) == BODY
                                    and self._kind(row[1]) == BODY_L) and (row[2] == NONE or self._kind(row[2]) == CHANGE)

    def _characters(self):
        """The first of the rows, CHARACTER_STRIDE apart, that point at each character's costumes."""
        step = CHARACTER_STRIDE // 4
        for _start, size, raw in self.spans:
            words = np.frombuffer(self.exe, "<u4", size // 4, raw)
            low, high = self.spans[0][0], self.spans[-1][0] + self.spans[-1][1]
            pointer = (words >= low) & (words < high) & (words % 4 == 0)
            likely = pointer.copy()
            for k in range(1, 5):
                likely[:-k * step] &= pointer[k * step:]
                likely[-k * step:] = False
            for at in np.flatnonzero(likely).tolist():
                if all(self._is_costume(int(words[at + k * step])) for k in range(5)):
                    return raw + 4 * at
        raise ValueError("game.exe holds no character table: this version is not supported")

    def _colors(self, va):
        """The first installed one of a costume's four {colors, colorsL} pairs."""
        row = self._words(va, 8) if va else None
        for k in range(0, 8 if row else 0, 2):
            if self._kind(row[k]) == COLORS and self._kind(row[k + 1]) == COLORS_L \
                    and self.installed(row[k]) and self.installed(row[k + 1]):
                return row[k]
        return None

    def _row(self, character):
        return struct.unpack_from("<I", self.exe, self.characters + CHARACTER_STRIDE * character)[0]

    def _looks(self, va):
        """{hair, hairL, face, faceL, body, bodyL} rows; the body pair is 0 unless a costume varies by look."""
        out = []
        while (row := self._words(va, 6)) is not None:
            hair, _, face, _, body, body_l = row
            if self._kind(face) != FACE or not (hair == NONE or self._kind(hair) == HAIR) or body >= len(self.types) \
                    or body_l >= len(self.types):
                break
            body = body if body_l and self._kind(body) == BODY and self._kind(body_l) == BODY_L else NONE
            out.append((Hair(0 if hair == NONE else hair, face), body))
            va += 24
        return out

    def costumes(self, character):
        """Every costume whose files are installed. The list has no end mark: it stops at a row
        that is no costume, or where another character's list starts."""
        va = self._row(character)
        others = [self._row(c) for c in range(max(CHARACTERS) + 1)]
        stop = min((p for p in others if p > va), default=va + COSTUME_STRIDE * 256)
        starts, rows = [], []
        while va < stop:
            if not self._is_costume(va):
                break
            row = self._words(va, 7)
            rows.append(row)
            starts += row[5:7]
            va += COSTUME_STRIDE
        out = []
        for index, (body, _body_l, _change, _a, _b, looks, colors) in enumerate(rows):
            after = min((p for p in starts if p > looks), default=looks + 24 * 16)
            found = self._looks(looks)[:(after - looks) // 24] if looks else []
            if body == NONE:
                body = next((b for _, b in found if b != NONE and self.installed(b) and self.installed(b + 1)), NONE)
            if body == NONE or not self.installed(body) or not self.installed(body + 1):
                continue
            hairs = [h for h, _ in found if all(
                not r or self.installed(r) and self.installed(r + 1) for r in (h.hair, h.face))]
            out.append(Costume(character, index, body, hairs, self._colors(colors)))
        return out

    def _archive(self, name):
        """{entry name: (offset, size)} and the path of a .lnk, or None when it is not installed."""
        if name not in self._archives:
            stem = name.removeprefix("chara_dlccos_")
            path = self.folder / (f"DLC/{stem}/data/{stem}.lnk" if stem != name else f"{name}.lnk")
            self._archives[name] = read_archive(path) if path.is_file() else (path, {})
        return self._archives[name]

    def installed(self, resource):
        name, _, archive = self.resources[resource]
        return name in self._archive(archive)[1]

    def size(self, resource):
        """The entry's unpacked size."""
        name, _, archive = self.resources[resource]
        path, entries = self._archive(archive)
        with open(path, "rb") as stream:
            stream.seek(entries[name][0])
            return struct.unpack("<I", stream.read(4))[0]

    def read(self, resource):
        name, _, archive = self.resources[resource]
        path, entries = self._archive(archive)
        offset, size = entries[name]
        with open(path, "rb") as stream:
            stream.seek(offset)
            data = stream.read(size)
        if len(data) != size:
            raise ValueError(f"{path.name} is cut short")
        return data if data[:4] in PLAIN else unpack(data, self.key)

    def model(self, resource):
        return Tmc(self.read(resource), self.read(resource + 1))

    def body(self, costume):
        """A costume's body in its default colors."""
        model = self.model(costume.body)
        if costume.colors is not None:
            replace_textures(model, self.read(costume.colors), self.read(costume.colors + 1))
        return model


def read_archive(path):
    size = path.stat().st_size
    with open(path, "rb") as stream:
        count, _size, _align = struct.unpack("<8x3Q", stream.read(32))
        if count > size // 32:
            raise ValueError(f"{path.name} is damaged")
        rows = np.frombuffer(stream.read(32 * count), "<u8").reshape(-1, 4)[:, :2].tolist()
    names = path.with_suffix(".bin").read_bytes()
    strings = names[struct.unpack_from("<I", names, 0x14)[0]:].split(b"\0")
    # The first string is the folder; each file name follows in entry order.
    files = [s.decode("latin1").lstrip("/") for s in strings if s][1:]
    if any(offset + length > size for offset, length in rows):
        raise ValueError(f"{path.name} is cut short")
    return path, dict(zip(files, map(tuple, rows)))


def unpack(data, key):
    size, = struct.unpack_from("<I", data)
    source = np.frombuffer(data, np.uint8, offset=4)
    word = ((size + 999) * 7 // 11 + size % 17 + 0x1AC) & 0xFFFFFFFF
    short = np.frombuffer(bytes(b for b in word.to_bytes(4, "big") if b), np.uint8)
    i = np.arange(len(source))
    mask = key[i % len(key)] ^ short[i % len(short)]
    plain = np.where((source == 0) | (source == mask), source, source ^ mask).astype(np.uint8).tobytes()
    out, at = [], 0
    left = size
    while left > 0:
        head, = struct.unpack_from("<I", plain, at)
        length = head & 0x7FFF
        block = plain[at + 4:at + 4 + length]
        if head & 0x8000:
            block = zlib.decompressobj().decompress(block, BLOCK)
        if not block:
            raise ValueError("damaged archive entry")
        out.append(block)
        left -= len(block)
        at += (length + 0x13) & ~0xF
    if left:
        raise ValueError("damaged archive entry")
    return b"".join(out)


class Chunk:
    """A tagged block: child offsets (absolute, 0 when absent), child sizes and a header block."""
    def __init__(self, data, at):
        self.at = at
        self.tag = data[at:at + 8].split(b"\0")[0].decode("latin1")
        _, self.head, self.size, self.count, _, _, offsets, sizes, self.extra = \
            struct.unpack_from("<9I", data, at + 8)
        rows = struct.unpack_from(f"<{self.count}I", data, at + offsets) if self.count else ()
        self.children = [at + x if x else 0 for x in rows]
        self.sizes = struct.unpack_from(f"<{self.count}I", data, at + sizes) if sizes and self.count else ()


def read_textures(data, tail, at, skip=0x80):
    """(file, offset, size) of each DDS in the TTDM chunk at `at`. Large ones live in the
    companion file; a model's has a header of its own first, of 0x80 bytes."""
    table = Chunk(data, at)
    header = Chunk(data, at + table.head)
    tails = Chunk(data, at + table.extra) if table.extra else None
    out = []
    for row in header.children:
        outside, i = struct.unpack_from("<2I", data, row)
        if outside:
            start = tails.children[i] - tails.at + skip
            out.append((tail, start, tails.sizes[i]))
        else:
            out.append((data, table.children[i], table.sizes[i]))
    return out


def replace_textures(model, data, tail):
    """Put a color set's textures into a model. It holds {2, 0, texture count, 1}, then for each of
    the model's textures its replacement or -1, then the replacements. Some count a few more textures
    than their model has."""
    counts, table, chunk = Chunk(data, 0).children
    if not table or not chunk:
        return
    count, sets = struct.unpack_from("<2I", data, counts + 8)
    if sets != 1:
        raise ValueError("unknown color set layout")
    found = read_textures(data, tail, chunk, 0)
    for number, new in enumerate(struct.unpack_from(f"<{count}i", data, table)[:len(model.textures)]):
        if new >= 0:
            model.textures[number] = found[new]


# Vertex element type -> (numpy type, count).
ELEMENTS = {2: ("<f4", 3), 3: ("<f4", 4), 0xA: ("<f2", 2), 0xB: ("<f2", 4), 0xD: ("u1", 4), 5: ("u1", 4)}
POSITION, WEIGHT, BONES, NORMAL, UV, TANGENT = 0, 1, 2, 3, 5, 6


@dataclass
class Part:
    """One draw: a triangle strip over one vertex buffer with one material."""
    object: str
    node: int            # the object's own node
    buffer: tuple        # (object number, declaration number): parts with the same one share vertices
    position: object     # model space, bind pose
    normal: object
    uv: object
    tangent: object      # x y z and handedness, or None
    uv2: object          # the second pair of texture coordinates, or None
    weight: object       # one row per vertex
    joint: object        # node numbers, same shape as weight
    faces: object        # triangles, front face counter-clockwise like the strip's first
    textures: list       # (slot, kind, texture): kind 0 color, 1 normal, 2 specular, 3 environment
    blend: bool
    words: tuple         # the raw material words
    record: int          # where the material record starts in the file


class Tmc:
    def __init__(self, data, tail):
        self.data, self.tail = data, tail
        self.name = text_at(data, 0x50, 64)
        self.chunks = {}
        for at in Chunk(data, 0).children[:11]:
            if at:
                chunk = Chunk(data, at)
                self.chunks[chunk.tag] = chunk
        self.nodes, palette, owner = [], {}, {}
        for at in self.chunks["NodeLay"].children:
            node = Chunk(data, at)
            self.nodes.append(text_at(data, at + 0x40, 64))
            if node.count:
                first = node.children[0]
                number, count = struct.unpack_from("<2I", data, first)
                owner[number] = len(self.nodes) - 1
                palette[number] = struct.unpack_from(f"<{count}I", data, first + 80)
        links = self.chunks["HieLay"].children
        self.parent = [struct.unpack_from("<i", data, at + 0x40)[0] for at in links]
        self.local = np.array([np.frombuffer(data, "<f4", 16, at).reshape(4, 4) for at in links], float)
        self.bind = np.array([np.linalg.inv(np.frombuffer(data, "<f4", 16, at).reshape(4, 4).astype(float))
                              for at in self.chunks["BnOfsMtx"].children])
        table = self.chunks.get("TTDM")
        self.textures = read_textures(data, tail, table.at) if table else []
        self.parts = [part for i, at in enumerate(self.chunks["MdlGeo"].children) if at
                      for part in self._object(i, at, owner.get(i, 0), palette.get(i))]

    def node(self, name):
        return self.nodes.index(name) if name in self.nodes else None

    def texture(self, number):
        source, start, size = self.textures[number]
        return source[start:start + size]

    def _object(self, number, at, node, palette):
        data, chunk = self.data, Chunk(self.data, at)
        buffers, matrix = [], self.bind[node]
        palette = np.array(palette if palette else range(len(self.nodes)))
        for row in Chunk(data, at + chunk.extra).children:
            index, _count, vertices = struct.unpack_from("<3I", data, row + 0xC)
            buffer, stride, elements = struct.unpack_from("<3I", data, row + 0x30)
            raw = np.frombuffer(data, np.uint8, stride * vertices, self.chunks["VtxLay"].children[buffer])
            raw, found = raw.reshape(vertices, stride), {}
            for i in range(elements):
                start, kind = struct.unpack_from("<2I", data, row + 0x40 + 8 * i)
                start >>= 16
                form, width = ELEMENTS[kind & 0xFFFF]
                size = width * np.dtype(form).itemsize
                # A second set of a usage (its index is in the high bits) keeps its own key.
                found.setdefault(kind >> 16, raw[:, start:start + size].copy().view(form).reshape(vertices, width))
            buffers.append((index, found))
        name = text_at(data, at + 0x50, 64)
        for row in chunk.children:
            if not row:
                continue
            words = struct.unpack_from("<2I4xI40xI4xI3I2f2I4I4I", data, row)
            index, found = buffers[words[3]]
            first, count = words[-4:-2]
            strip = np.frombuffer(data, "<u2", count, self.chunks["IdxLay"].children[index] + 2 * first).astype(int)
            faces = np.stack([strip[:-2], strip[1:-1], strip[2:]], 1)
            faces[1::2] = faces[1::2, [1, 0, 2]]
            faces = faces[(faces[:, 0] != faces[:, 1]) & (faces[:, 1] != faces[:, 2]) & (faces[:, 0] != faces[:, 2])]
            position = found[POSITION][:, :3].astype(float)
            total = len(position)
            normal = found.get(NORMAL, np.zeros((total, 3)))[:, :3].astype(float) @ matrix[:3, :3]
            uv = found.get(UV, np.zeros((total, 2)))
            tangent = found.get(TANGENT)
            if tangent is not None:
                tangent = np.hstack([tangent[:, :3] @ matrix[:3, :3], tangent[:, 3:]])
            if WEIGHT in found:
                weight = found[WEIGHT].astype(float)
                weight = weight / 255 if found[WEIGHT].dtype == np.uint8 else weight
                joint = palette[np.minimum(found[BONES].astype(int), len(palette) - 1)]
            else:
                weight, joint = np.ones((total, 1)), np.full((total, 1), node)
            yield Part(name, node, (number, words[3]), position @ matrix[:3, :3] + matrix[3, :3], normal,
                       uv[:, :2].astype(float), tangent, uv[:, 2:4].astype(float) if uv.shape[1] > 2 else None,
                       weight, joint, faces,
                       [struct.unpack_from("<3I", data, row + 0xD0 + 0x70 * k) for k in range(words[2])],
                       bool(words[4]), words, row)


def read_dds(data):
    """(FourCC, width, height, blocks after the header)"""
    if data[:4] != b"DDS ":
        raise ValueError("not a DDS texture")
    height, width = struct.unpack_from("<2I", data, 12)
    return data[84:88].decode("latin1"), width, height, data[128:]
