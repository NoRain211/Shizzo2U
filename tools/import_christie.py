#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Make Christie playable from your own Dead or Alive 3 disc.

DOA2U's disc still lists Christie, DOA3's fighter, and carries two of her DOA3
costumes, but not her moves. This tool converts her move bank and motions
from your DOA3 ISO or extracted disc (the Japan or Europe release) and those
two costumes from your DOA2U disc into private/christie/, where the game
finds them (recomp-runtime/christie.c) and gives her a slot on Character
Select. Build the game first: it reads the DOA2U disc in private/play-disc.
Nothing it writes may be committed.

    python tools/import_christie.py F:/DOA3/doa3.iso
"""
import argparse
import hashlib
import os
import struct
import sys

import christie_bank
import christie_model
import xbe_info
from disc_source import Folder, open_source

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
CHRISTIE = 20
# DOA2U (DOA2.xbe): a fighter's (BIN, MOT) file ids, three pairs behind the
# first pointer of its 8-byte row; a file id's archive (u8) and entry (u16 at
# +2); and the costumes the disc installs: {u8 character, 0, u8 0xa0 + n, 0,
# u32 XPR id, u32 CAT id, sizes}, 20 bytes each.
FILE_LISTS, FILE_TABLE, INSTALLED = 0x693b50, 0x69f120, 0x694018
# Sprites: a sprite id is group << 16 | index, its 12-byte rectangle {left,
# top, right, bottom, u16 texture} is in the group's table at 0x686698; group
# 1 (the fight's) is loaded from spgame.xpr and group 4 (Character Select's)
# from spchrsel.xpr. Christie's select icon is the first sprite of her row of
# the select grid's template (20 bytes a row from 0x6e0c28, sprites from +4);
# the life bar's faces are per character at 0x68ee08 and 0x68ee88.
SPRITE_RECTS, SELECT_TEMPLATE, CHRISTIE_ROW = 0x686698, 0x6e0c28, 16
FACE_TABLES, FRAME_DONOR = (0x68ee08, 0x68ee88), 13          # Ayane's frames
SPRITE_FILES = {1: "spgame.xpr", 4: "spchrsel.xpr"}
ARCHIVES = ("DOA2/datadvd.afs", "DOA2/datahdd.afs", "DOA2/datahdd2.afs")
# The fighters both games have, as DOA2U characters; Hitomi is the last but one.
SHARED = (*range(10), 12, 13, 21, 24)
HITOMI = SHARED.index(21)
# DOA3's executable, Japan then Europe: its common reaction records and the
# pointer to Christie's body table, with what each must hash to.
DOA3_TABLES = ((0x2c94e0, 0x2dc5c8), (0x2c9ee8, 0x2dcfc8))
REACTIONS = "4fa47082c305535f12a10e3ad67efd5a0136f8172ffc1319a78b879a73a8377c"
BODY = "af27d8acca8b479298b2897905e41fb5082a954d9c7f17073945ffaa373fe6fa"
# Christie's BIN, main MOT and her two other MOTs in DOA3's loadfile.afs, by size and hash.
DOA3_FILES = (
    (68986, "43232c3b65ae6f1dc586759503fad652ffdc2dc7a47ce67d1f6d383c79f62c81"),
    (1523452, "fc80abd678aa71642b30fa960326f2aac9320dd72341dfb845b469f5635cb598"),
    (527488, "dfef4b0773b059bd6b45e62903d7d791173e7cd386c79597f87a116396c24ee7"),
    (26608, "3d8a067b62af9e1c72352724e7a2461fce12788aeeb40d578fccb94d9806ef01"),
)
# What the conversion must give: the files that were tested in the game.
RESULTS = {
    "christie.bin": "64e32354e9d1512b771a6bc32ea5ecc79840233b0e85cc33910347278de6670a",
    "christie.mot": "d8430c6016ac0686e5d8c125810a017e549c42994f497b77357f164e4e8382f4",
    "m_christie.mot": DOA3_FILES[2][1],
    "c_christie.mot": DOA3_FILES[3][1],
    "cos00.xpr": "af6d27352bd402fb0e2e8c62710f8067bb09f6dd11ac1b980064c19ec67cf62a",
    "cos00.cat": "1fdd640b8ec598bc3a26cb39b8f6a286afd6651a999231442086f85e635922df",
    "cos01.xpr": "9c4a958e0be50b910057f18a34f9056ef1dd117279f52c9826e590e5c66372b8",
    "cos01.cat": "5216cf11e72006133a138decd027746b6aae7033e61d84052acb3bff1f259851",
    # The life bar's face, one per face set: 64 x 64 ARGB, row by row.
    "face0.argb": "26995b3c1690399f943c294db3064e9c01da5be2d2e669e8bc02afe2383eaf71",
    "face1.argb": "631358e7b07fd81bcdf77f8a01bdf051eaa6c3d15dfe6ccf996329bfb02ef0fa",
}


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def image(xbe):
    """An Xbox executable as it is loaded: its sections at their addresses."""
    if xbe is None or xbe[:4] != b"XBEH":
        raise ValueError("no Xbox executable")
    _base, sections = xbe_info.load(xbe)
    out = bytearray(max(virtual + size for virtual, size, _on_disc, _offset, _name in sections))
    for virtual, _size, on_disc, offset, _name in sections:
        out[virtual:virtual + on_disc] = xbe[offset:offset + on_disc]
    return bytes(out)


class Afs:
    """An AFS archive on a disc, read in place: its entries and their names."""

    def __init__(self, source, path):
        self.source, self.path = source, path
        head = source.read_at(path, 0, 8)
        if head is None or head[:3] != b"AFS":
            raise ValueError(f"{path} is not on the disc")
        count = struct.unpack_from("<I", head, 4)[0]
        table = source.read_at(path, 8, 8 * count + 8)
        self.entries = [struct.unpack_from("<II", table, 8 * i) for i in range(count)]
        names_at, names_size = struct.unpack_from("<II", table, 8 * count)
        if not names_at:                    # some archives keep that pair before the first file
            names_at, names_size = struct.unpack("<II", source.read_at(path, self.entries[0][0] - 8, 8))
        names = source.read_at(path, names_at, names_size)
        self.names = [names[48 * i:48 * i + 32].split(b"\0")[0].decode("latin-1").lower() for i in range(count)]

    def read(self, index):
        return self.source.read_at(self.path, *self.entries[index])

    def named(self, name):
        if name not in self.names:
            raise ValueError(f"{self.path} has no {name}")
        return self.read(self.names.index(name))

    def matching(self, size, digest):
        """The entry of that size and SHA-256."""
        for index, (_offset, length) in enumerate(self.entries):
            if length == size and sha256(self.read(index)) == digest:
                return self.read(index)
        raise ValueError(f"{self.path} does not hold Christie's files of the Japan and Europe releases")


def doa3_tables(x3):
    """DOA3's common reaction records and Christie's body table."""
    for reactions, body_pointer in DOA3_TABLES:
        table = x3[reactions:reactions + 16 * christie_bank.N3]
        body = x3[struct.unpack_from("<I", x3, body_pointer)[0]:][:0x110] if body_pointer + 4 <= len(x3) else b""
        if sha256(table) == REACTIONS and sha256(body) == BODY:
            return table, body
    raise ValueError("the executable is not Dead or Alive 3's Japan or Europe release")


def convert(doa3, doa2u):
    """{file name: bytes} of Christie's folder, from the two discs."""
    x2 = image(doa2u.read("DOA2.xbe"))
    archives = [Afs(doa2u, path) for path in ARCHIVES]

    def entry(file_id):
        archive, index = x2[FILE_TABLE + 4 * file_id], struct.unpack_from("<H", x2, FILE_TABLE + 4 * file_id + 2)[0]
        return archives[archive], index

    table3, body = doa3_tables(image(doa3.read("default.xbe")))
    loadfile = Afs(doa3, "loadfile.afs")
    shared, mots2 = [], []
    for character in SHARED:                # the same fighter's BIN has the same name in both games
        ids = struct.unpack_from("<2H", x2, struct.unpack_from("<I", x2, FILE_LISTS + 8 * character)[0])
        archive, index = entry(ids[0])
        shared.append((loadfile.named(archive.names[index]), archive.read(index)))
        archive, index = entry(ids[1])
        mots2.append(archive.read(index))
    bin3, mot3, m_mot, c_mot = (loadfile.matching(size, digest) for size, digest in DOA3_FILES)
    tables = christie_bank.Tables(x2, table3, shared, HITOMI)
    files = [*christie_bank.convert(tables, bin3, mot3, mots2), m_mot, c_mot]
    row = INSTALLED
    while x2[row + 2] & 0xf0 == 0xa0 and x2[row + 1] == 0:
        if x2[row] == CHRISTIE:
            pair = [archive.read(index) for archive, index in map(entry, struct.unpack_from("<2I", x2, row + 4))]
            files += christie_model.convert(*pair, body)
        row += 20
    sprites = {group: archives[1].named(name) for group, name in SPRITE_FILES.items()}

    def sprite(sprite_id):
        """A sprite's whole texture and its rectangle."""
        group, index = sprite_id >> 16, sprite_id & 0xffff
        *rect, texture = struct.unpack_from("<4hH", x2, struct.unpack_from("<I", x2, SPRITE_RECTS + 4 * group)[0] + 12 * index)
        return christie_model.sprite_texture(sprites[group], texture), rect

    texture, rect = sprite(struct.unpack_from("<I", x2, SELECT_TEMPLATE + 20 * CHRISTIE_ROW + 4)[0])
    icon = christie_model.crop(texture, *rect)
    for table, fit in zip(FACE_TABLES, christie_model.FACE_FITS):   # the frame keeps its transparent rows
        frame, _ = sprite(struct.unpack_from("<I", x2, table + 4 * FRAME_DONOR)[0])
        files.append(struct.pack("<4096I", *christie_model.life_bar_face(icon, frame, fit)))
    if [sha256(data) for data in files] != list(RESULTS.values()):
        raise ValueError("the files did not convert to the tested ones; is this the built DOA2U disc?")
    return dict(zip(RESULTS, files)), tables.notes


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("source", help="your DOA3 ISO or extracted disc folder (Japan or Europe release)")
    parser.add_argument("--disc", default=os.path.join(ROOT, "private", "play-disc"), help="the built DOA2U disc folder")
    parser.add_argument("--out", default=os.path.join(ROOT, "private", "christie"))
    args = parser.parse_args(argv)
    if not os.path.isfile(os.path.join(args.disc, "DOA2.xbe")):
        sys.exit(f"{args.disc} has no DOA2U disc; build the game first")
    try:
        doa3 = open_source(args.source)
    except (OSError, ValueError) as error:
        sys.exit(f"Cannot read {args.source}: {error}")
    try:
        files, notes = convert(doa3, Folder(args.disc))
    except (ValueError, KeyError, IndexError, struct.error) as error:   # a disc that is not the expected one
        sys.exit(f"Christie was not imported: {error if isinstance(error, ValueError) else repr(error)}")
    finally:
        doa3.close()
    os.makedirs(args.out, exist_ok=True)
    for name, data in files.items():
        with open(os.path.join(args.out, name), "wb") as file:
            file.write(data)
    print(f"Wrote Christie's {len(files)} files to {os.path.abspath(args.out)}: "
          f"{sum(name.endswith('.xpr') for name in files)} costumes; " +
          ", ".join(f"{count} {what}" for what, count in sorted(notes.items())))
    print("She is on Character Select in Versus and Sparring, under the first column.")


if __name__ == "__main__":
    main()
