#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Write the DOAXBV accessory recipes the game builds from the player's own disc.

Developers only: recipes/doaxbv-accessories.pack.gz ships with the port. Like the swimsuit
recipes it holds numbers and disc locations (suit_recipe.c), never the disc's bytes.
Requires numpy and a Dead or Alive Xtreme Beach Volleyball disc.

    python tools/doaxbv_accessories.py path/to/doaxbv.iso
"""
import argparse
import gzip
from pathlib import Path
import struct
import sys
import tempfile

import costume_doax2 as doax2
from costume_format import AfsReader, np, parse_xpr, require_numpy
from disc_source import detect, open_source
from import_doax2_swimsuits import FIRST_ACCESSORY_ID, KIND_IDS, KINDS, write_pack

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "recipes" / "doaxbv-accessories.pack.gz"
PACK_HEAD = struct.pack("<4sI", b"DXP1", 1)  # a pack of recipes
ARCHIVES = ("datahdd.afs", "datadvd.afs")
PLACEMENTS = range(4070, 4509)  # where datahdd.afs keeps what a girl can wear
GLASSES = range(4126, 4205)
KIND_OF_BONE = {1: "hea", 3: "ank", 4: "wri", 9: "ank", 10: "wri"}
FIRST_IN_KIND = 250  # its numbers follow DOAX2's of the same kind

RECORD = 0x168
VARIANT, MORE, RIGID = 0x7F, 0x80, 1  # a record's type: one of several by hairstyle, another follows, a mesh on a bone
UNPLACED = (0.0, 0.2, 0.0)  # above the head: this girl cannot wear it
CLOTH_FLAGS = doax2.DEPTH_WRITE | doax2.CLOTH
TRIANGLE_STRIP, FVF, FVF_ANKLE = 6, 0x112, 0x116
SKIN = (*[1.0] * 8, 0.15, 0.1, 0.1, 1.0, 0.0, 0.0, 0.0, 0.0, 10.0)
RIGID_RECIPE = 2
# Body object -> its foot and shin: the ankles and feet raised for heels.
HEEL_ANKLES, HEEL_FEET = {5: (3, 7), 23: (9, 13)}, {10: 3, 28: 9}
SHINS = {"vks": 0.3932, "vay": 0.3932, "vcr": 0.4381, "vtn": 0.4195, "vhe": 0.4195, "vht": 0.4254, "vle": 0.4254}


def placements(data):
    """[(bone, object, {girl: its 4x4 row-vector placement on the bone, None if she cannot wear it})]."""
    def record(at):
        if at + RECORD > len(data):
            raise ValueError("truncated DOAXBV accessory record")
        return data[at + 1]

    at, out = 0, []
    while True:
        kind = record(at)
        if kind & 0x7F == RIGID or kind == VARIANT:  # the first hairstyle's; they differ by millimetres
            girls = {}
            for slot, code in enumerate(doax2.WEARERS[:8]):
                *position, _w, rx, ry, rz = struct.unpack_from("<4f3h", data, at + 12 + 24 * slot)
                scale_at, = struct.unpack_from("<I", data, at + 0xCC + 4 * slot)
                scale = struct.unpack_from("<3f", data, scale_at or at + 0x110)
                matrix = np.eye(4, dtype=np.float64)
                for axis, angle in enumerate(np.array((rx, ry, rz)) * (2 * np.pi / 0x10000)):
                    turn, (i, j) = np.eye(4), ((1, 2), (2, 0), (0, 1))[axis]
                    turn[i, i] = turn[j, j] = np.cos(angle)
                    turn[i, j], turn[j, i] = np.sin(angle), -np.sin(angle)
                    matrix = matrix @ turn
                matrix[:3, :3] = np.diag(scale) @ matrix[:3, :3]
                matrix[3, :3] = position
                if not np.isfinite(matrix).all() or np.abs(matrix).max() > 10:
                    raise ValueError("invalid DOAXBV accessory placement")
                unplaced = np.allclose(position, UNPLACED, atol=1e-6) and scale == (1.0, 1.0, 1.0)
                girls[code] = None if unplaced else matrix.astype(np.float32)
            out.append((data[at + 0xED], data[at + 0xF1], girls))
        if kind == VARIANT or not kind & MORE:
            return out
        at += RECORD


def location(archive, entry, offset):
    return struct.pack("<3I", archive, entry, offset)


class Model:
    """A disc model's textures and meshes as recipe pieces."""

    def __init__(self, data, archive, entry, first_texture=0):
        self.data, self.archive, self.entry, self.first_texture = data, archive, entry, first_texture
        resources, _mdl, _size, self.objects = parse_xpr(data)
        self.resources = [at for kind, at, _size in resources if kind == 4]
        self.textures, self.slots = [], {}

    def _texture(self, number):
        if number not in self.slots:
            _, at, _, layout = struct.unpack_from("<4I", self.data, self.resources[number])
            fmt, width, height = layout >> 8 & 0xFF, 1 << (layout >> 20 & 15), 1 << (layout >> 24 & 15)
            if fmt not in (12, 15):
                raise ValueError(f"unexpected DOAXBV texture format {fmt}")
            at += struct.unpack_from("<I", self.data, 8)[0]
            size = max(width, 4) * max(height, 4) * doax2.TEXTURE_BITS[fmt] // 8
            if at + size > len(self.data):
                raise ValueError("DOAXBV texture overruns its file")
            self.slots[number] = self.first_texture + len(self.textures)
            self.textures.append(struct.pack("<7I", fmt, width, height, 1, doax2.TEXTURE_BITS[fmt], 0, 0)
                                 + location(self.archive, self.entry, at) + struct.pack("<I", size)
                                 + location(0, 0, 0) + bytes(4))
        return self.slots[number]

    def parts(self, obj, skin=False, ankle=False):
        """[(head, the pieces after its bones, positions)] of an object, one per material."""
        out, seen = [], self.objects[obj]
        for material in seen.mats:
            step, first, triangles, _cull = material.tail
            stride, slot = step & 0xFFFF, step >> 16  # a layout with more texture coordinates has its own vertices
            count, vertices_at, index_count, indices_at = seen.slots[slot]
            indices_at, length = indices_at + 2 * first, triangles + 2
            if (seen.nw or stride < 32 or first + length > index_count or vertices_at + count * stride > len(self.data)
                    or indices_at + 2 * length > len(self.data)):
                raise ValueError(f"DOAXBV object {obj} overruns its buffers")
            used = np.unique(np.frombuffer(self.data, "<u2", length, indices_at))
            if used[-1] >= count:
                raise ValueError(f"DOAXBV object {obj} indexes past its vertices")
            rows = np.frombuffer(self.data, "<f4", count * stride // 4, vertices_at).reshape(count, -1)
            texture = self._texture(material.tex[0][0]) if material.tex else 0xFFFFFFFF
            blend = material.id & 1
            colors = list(SKIN if skin else material.colors)
            if not skin:  # as DOAX2's: the maps that dim the highlights are not used
                shine = doax2.SPECULAR if material.w68 & 2 else 0.0
                colors[8:11] = [shine * c for c in colors[8:11]]
            flags = doax2.DEPTH_WRITE if skin else CLOTH_FLAGS | blend
            weights = np.ones(len(used) if ankle else 0, "<f4")  # suit_recipe.c finds how the ankle bends
            head = struct.pack("<7I", stride + 4 * ankle, FVF_ANKLE if ankle else FVF, TRIANGLE_STRIP, len(used),
                               texture, flags, 1 + ankle)
            tail = (struct.pack("<I17f3I", 1, *colors, blend, doax2.GREATER, 8)
                    + struct.pack("<I", len(weights)) + weights.tobytes()
                    + location(self.archive, self.entry, indices_at) + struct.pack("<I", 2 * length)
                    + struct.pack("<I", 1) + location(self.archive, self.entry, vertices_at)  # copied as they are
                    + struct.pack("<3I", count * stride, stride, FVF)
                    + struct.pack("<I", len(used)) + used.astype("<u4").tobytes())
            out.append((head, tail, rows[used, :3]))
        return out


def bind(bone, matrix):
    return struct.pack("<I", bone) + np.asarray(matrix, "<f4").tobytes()


def heel_feet(code, model):
    """Recipe pieces of a girl's own ankles and feet, raised for heels."""
    shin = np.eye(4, dtype=np.float32)
    shin[3, 1] = -SHINS[code]
    chunks = []
    for obj, (foot, leg) in HEEL_ANKLES.items():
        for head, tail, _points in model.parts(obj, skin=True, ankle=True):
            chunks += [head, bind(foot, np.eye(4)) + bind(leg, shin), tail]
    for obj, foot in HEEL_FEET.items():
        for head, tail, _points in model.parts(obj, skin=True):
            chunks += [head, bind(foot, np.eye(4)), tail]
    return chunks


def recipe(model, records, kind, code, body):
    """A girl's recipe of an accessory as chunks, so that a pack stores what girls share once."""
    # The ears made for one girl fit the others as they fit her.
    placed = [next(m for m in (girls[code], *girls.values()) if m is not None).copy() for _bone, _obj, girls in records]
    meshes = [model.parts(obj) for _bone, obj, _girls in records]
    points = [[mesh for _head, _tail, mesh in parts] for parts in meshes]
    if kind in ("hea", "fac"):
        doax2.fit_head(code, placed, points)
    chunks = []
    for (bone, _obj, _girls), matrix, parts in zip(records, placed, meshes):
        for head, tail, _points in parts:
            chunks += [head, bind(bone, matrix), tail]
    textures = model.textures
    if kind == "ank" and min((mesh @ matrix[:3, :3] + matrix[3, :3])[:, 1].min()
                             for matrix, parts in zip(placed, points) for mesh in parts) < doax2.FLAT_SOLE:
        feet = Model(*body(code), first_texture=len(textures))
        chunks += heel_feet(code, feet)
        textures = textures + feet.textures
    count = len(chunks) // 3
    image = struct.pack("<4s5I", b"DXC1", 5, 0, len(textures), count, 0)
    return [struct.pack("<4s2I", b"DXR1", RIGID_RECIPE, len(image)) + image + struct.pack("<I", len(textures))
            + b"".join(textures) + struct.pack("<I", count), *chunks]


def convert(source):
    """Yields ((number, archive, entry, name), {girl: recipe}, errors) of every accessory a girl can wear."""
    with AfsReader.open_disc(source, ARCHIVES[0]) as items, AfsReader.open_disc(source, ARCHIVES[1]) as bodies:
        if len(items.names) <= PLACEMENTS.stop:
            raise ValueError("this DOAXBV disc keeps its accessories elsewhere")

        def body(code):
            entry = bodies.names.index(f"{code}00.xpr")
            return bodies.read(entry), 1, entry

        counts = dict.fromkeys(KINDS, 0)
        for entry in PLACEMENTS:
            data = items.read(entry)
            if data[:4] == b"XPR0" or len(data) <= 16:
                continue
            records = placements(data)
            if not any(matrix is not None for _bone, _obj, girls in records for matrix in girls.values()):
                continue  # a pendant: the game only shows it as a gift
            kind = "fac" if entry in GLASSES else KIND_OF_BONE[records[0][0]]
            # Followed by an empty placement, the next model is what she wears and the one before is the shop's.
            worn = entry + 1 if len(items.read(entry + 2)) <= 16 else entry - 1
            model = Model(items.read(worn), 0, worn)
            number = FIRST_ACCESSORY_ID + list(KINDS).index(kind) * KIND_IDS + FIRST_IN_KIND + counts[kind]
            counts[kind] += 1
            yield ((number, ARCHIVES[0], entry, f"{KINDS[kind]} {counts[kind]} (DOAXBV)"),
                   {code: recipe(model, records, kind, code, body) for code in doax2.GIRLS}, [])


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("source", help="DOAXBV ISO or extracted disc folder")
    parser.add_argument("--out", type=Path, default=OUT)
    args = parser.parse_args(argv)
    require_numpy()
    source = open_source(args.source)
    try:
        if detect(source) != "doaxbv":
            parser.error("not a Dead or Alive Xtreme Beach Volleyball disc")
        with tempfile.TemporaryDirectory() as folder:
            pack = Path(folder) / "pack"
            count = write_pack(pack, convert(source), what="accessory", pack_head=PACK_HEAD)
            args.out.write_bytes(gzip.compress(pack.read_bytes(), 9, mtime=0))
    finally:
        source.close()
    print(f"{count} accessory recipes written to {args.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
