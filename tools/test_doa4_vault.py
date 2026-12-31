#!/usr/bin/env python3
"""doa4_vault.py on made-up files: what the runtime gets behind collision.bin."""

from __future__ import annotations

import struct
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import doa4_vault  # noqa: E402

_MOVE_COUNT, _MOTION = 0xDA, 1


def _moves(script) -> bytes:
    """A fighter's .bin: each move plays motion 1, with this script."""
    head, table = 34 * 4, 10 * _MOVE_COUNT
    scripts = head + table
    out = bytearray(head) + struct.pack(">H8x", _MOTION) * _MOVE_COUNT
    out += struct.pack(">2I", 0, scripts + 8) + struct.pack(f">{len(script)}H", *script)
    struct.pack_into(">I", out, 0, head)
    struct.pack_into(">I", out, 4 * 0x15, scripts)
    return bytes(out)


def _motions() -> bytes:
    """Two motions: the second has two channels, one of them twice."""
    record = 12 + 176
    channels = [record + 176, record + 180, record + 176] + [0] * 41
    return (struct.pack(">3I", 12, record, 0) + bytes(176) + struct.pack(">44I", *channels)
            + struct.pack(">4H", 0x1234, 0x5678, 0x9ABC, 0xDEF0))


class TestDoa4Vault(unittest.TestCase):
    def test_motions_and_scripts(self) -> None:
        script = (0, _MOTION, 1, 3, 0x34, 3, 0x101A, 0x42, 5, 1, 0x2E, 0x45, 0, 0xA, 0xFFFF)
        files = {".bin": _moves(script), ".mot": _motions()}
        data, rows = doa4_vault.build_motions(lambda archive, name: files[name[-4:]], 32)
        self.assertEqual(rows[0][0], 5)  # stands in for a fighter that is not here
        self.assertEqual(len({row[0] for row in rows}), 16)
        for at in rows[-1][1::2]:
            record = struct.unpack_from("<44I", data, at - 32)
            self.assertEqual((record[0], record[3]), (record[2], 0))
            self.assertEqual(struct.unpack_from("<2H", data, record[1] - 32), (0x9ABC, 0xDEF0))
        # Without the voice and the face, whose numbers are DOA4's own.
        self.assertEqual(struct.unpack_from("<11H", data, rows[-1][2] - 32),
                         (0, _MOTION, 1, 3, 0x34, 1, 0x2E, 0x45, 0, 0xA, 0xFFFF))

    def test_an_unknown_op(self) -> None:
        files = {".bin": _moves((0, _MOTION, 1, 0x77, 0xFFFF)), ".mot": _motions()}
        with self.assertRaises(ValueError):
            doa4_vault.build_motions(lambda archive, name: files[name[-4:]], 0)


if __name__ == "__main__":
    unittest.main()
