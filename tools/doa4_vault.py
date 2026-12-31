#!/usr/bin/env python3
"""DOA4's vault over a low wall, for the custom stage runtime's "vault" (docs/stages.md, section 2.6).

DOA2U has no move for it, so each fighter's two motions and their scripts go behind the stage's collision data. Both games
read the same formats, but for the byte order.
"""

from __future__ import annotations

import struct
from typing import Callable, Dict, List, Tuple

from christie_bank import mot_parts

# DOA4's walls of types 0x22 and 0x27 that a fighter goes over: x0, x1, z0, z1 in the stage's own space. Casino Street's
# are walls 07 and 0d of S*_DAT.BIN, less the stage's origin.
# shortcut: these run along z only, as the median does; the runtime needs a direction for any other wall.
RAILS: Dict[str, Tuple[Tuple[float, float, float, float], ...]] = {
    "CP": ((-4.64, -4.16, -15.77, -7.40), (-4.64, -4.16, -6.49, 0.42), (-4.64, -4.16, 5.64, 13.81)),
}

# DOA2U's fighter number -> DOA4's file. The first also serves a fighter that is not here.
_FIGHTERS = {5: "kasumi", 0: "zack", 1: "tina", 2: "janlee", 3: "karate", 4: "ryu", 6: "genfu", 7: "hika", 8: "bayman",
             9: "bass", 12: "leifang", 13: "ayane", 17: "tengu", 20: "gokei", 21: "koryu", 24: "sambo"}
FILES = {name + kind for name in (*_FIGHTERS.values(), "leifan") for kind in (".bin", ".mot")}
_MOVES = (0xD6, 0xD9)  # from beside the wall, and from further off (0x824e5408)
_MOTION, _SCRIPTS = 0x1FFF, 0x15
_CHANNELS = 44
# The script ops of these moves and how many words follow each. Both games have the same ones (DOA2U 0xdd590).
_OPS = {1: 1, 2: 1, 3: 1, 9: 0, 0xA: 1, 0xC: 1, 0x1F: 1, 0x20: 1, 0x42: 1, 0x45: 2, 0x47: 1, 0x4C: 3, 0x51: 1}
_SOUND, _FACE, _END = 3, 0x42, 0xFFFF
_VOICES = 0x1000  # a fighter's own cues: DOA2U's are others


def _script(data: bytes, at: int) -> bytes:
    """A move's script without its voice."""
    words = list(struct.unpack_from(">3H", data, at))
    at += 6
    while (op := struct.unpack_from(">H", data, at)[0]) != _END:
        if op not in _OPS:
            raise ValueError(f"DOA4's vault has an unknown script op {op:#x}")
        row = struct.unpack_from(f">{1 + _OPS[op]}H", data, at)
        if op != _FACE and not (op == _SOUND and row[1] >= _VOICES):
            words += row
        at += 2 * len(row)
    return struct.pack(f"<{len(words) + 1}H", *words, _END)


def _swapped(data: bytes) -> bytes:
    return struct.pack(f"<{len(data) // 2}H", *struct.unpack(f">{len(data) // 2}H", data))


def build_motions(read: Callable[[str, str], bytes], base: int) -> Tuple[bytes, List[List[int]]]:
    """What goes behind collision.bin's first base bytes, and the manifest's rows: a fighter, then the motion record and
    the script of each move, from the file's start. read gives a file of an archive."""
    out, rows = bytearray(), []

    def place(data: bytes) -> int:
        at = base + len(out)
        out.extend(data + bytes(-len(data) % 4))
        return at

    for fighter, name in _FIGHTERS.items():
        moves, motions = read("anm.afs", f"{name}.bin"), read("mot.afs", ("leifan" if name == "leifang" else name) + ".mot")
        index, size = mot_parts(motions, ">")
        table, scripts = (struct.unpack_from(">I", moves, 4 * section)[0] for section in (0, _SCRIPTS))
        row = [fighter]
        for move in _MOVES:
            motion = struct.unpack_from(">H", moves, table + 10 * move)[0]
            if motion > _MOTION:
                raise ValueError(f"{name}'s vault {move:#x} is not a motion of their own")
            channels = struct.unpack_from(f">{_CHANNELS}I", motions, index[motion])
            placed = {at: place(_swapped(motions[at:at + size[at]])) for at in dict.fromkeys(channels) if at}
            row.append(place(struct.pack(f"<{_CHANNELS}I", *(placed.get(at, 0) for at in channels))))
            row.append(place(_script(moves, struct.unpack_from(">I", moves, scripts + 4 * (motion & 0x3FF))[0])))
        rows.append(row)
    return bytes(out), rows
