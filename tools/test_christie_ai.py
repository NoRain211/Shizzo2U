# SPDX-License-Identifier: GPL-3.0-or-later
import struct
import unittest

import christie_ai as ai

ROWS = 300


def fighter_bin():
    """A bank with ROWS moves and an AI naming DOA3 moves, and the offsets of its parts."""
    sec0 = b"\1" * 8 * ROWS + bytes.fromhex("002000ffff000000")
    sec29 = 4 * 33 + len(sec0)
    script = struct.pack("<3H", 0, 0x8a, 0x14) + struct.pack("<13H", 0x30, 0x43, 1, 0x8b, 2, 3, 0x31, 0x59, 5, 0x1e, 0, 0x22, 0)
    weighted = struct.pack("<BBHBB", 10, 0, 0x8a, 0, 0xff) + struct.pack("<BBHBB", 20, 0, 0x30, 1, 0xff)
    weighted += struct.pack("<BBHBB", 30, 0, 7, 5, 0xff) + struct.pack("<BBHBB", 0, 0, 0xffff, 9, 0)
    pairs, triples = struct.pack("<4H", 0x28, 0xb4, 0, 0xffff), struct.pack("<6H", 0x8a, 0x8b, 0x8c, 0xffff, 0, 0)
    at = {"script": sec29, "table": sec29 + len(script)}
    at["weighted"] = at["table"] + 4
    at["pairs"] = at["weighted"] + len(weighted)
    at["triples"] = at["pairs"] + len(pairs)
    at["situations"] = at["triples"] + len(triples)
    at["lists"] = at["situations"] + 4 * ai.SITUATIONS
    sec9 = at["lists"] + 4
    situations = [0] * ai.SITUATIONS
    situations[0], situations[0x20], situations[0x22] = at["weighted"], at["pairs"], at["triples"]
    ai_bytes = (script + struct.pack("<I", at["script"]) + weighted + pairs + triples
                + struct.pack(f"<{ai.SITUATIONS}I", *situations) + struct.pack("<I", at["weighted"]))
    header = [0] * 33
    header[0], header[29], header[9] = 4 * 33, sec29, sec9
    b = struct.pack("<33I", *header) + sec0 + ai_bytes
    b += struct.pack("<10I", at["situations"], 0, 0, 0, 0, 0, at["lists"], 0, 0, at["table"])
    return b, at


class ConvertAiTests(unittest.TestCase):
    def test_moves_are_renumbered_once_and_moves_doa2u_lacks_never_play(self):
        b, at = fighter_bin()
        notes = {}
        out = ai.convert_ai(b, notes)
        words = struct.unpack_from("<16H", out, at["script"])
        self.assertEqual(words, (0, 0x85, 0x14, ai.NEVER, 0x43, 1, 0x86, 2, ai.SKIP, 0, *ai.END, 0x1e, 0, 0x22, 0))
        # The situation list is also op 0x1e's list: renumbered once.
        rows = [struct.unpack_from("<BBHBB", out, at["weighted"] + 6 * k) for k in range(3)]
        self.assertEqual(rows, [(10, 0, 0x85, 0, 0xff), (0, 0, 0x30, 1, 0xff), (30, 0, 7, 5, 0xff)])
        self.assertEqual(struct.unpack_from("<4H", out, at["pairs"]), (0x28, 0xaf, 0, 0xffff))
        self.assertEqual(struct.unpack_from("<3H", out, at["triples"]), (0x85, 0x86, 0x87))
        self.assertEqual(notes, {"moves dropped": 3, "DOA3-only ops failed": 1})

    def test_drop_moves_retires_scripts_and_zeroes_their_weights(self):
        b, at = fighter_bin()
        # Add a script reference to script 0 in the weighted list (row 2 currently names script 7).
        out = bytearray(b)
        struct.pack_into("<H", out, at["weighted"] + 6 * 2 + 2, 0)
        notes = {}
        converted = ai.convert_ai(bytes(out), notes, drop_moves=(0x85,))
        # Script 0 issued DOA3 0x8a -> DOA2U 0x85: retired to END and zero-weighted in the list.
        self.assertEqual(struct.unpack_from("<2H", converted, at["script"]), ai.END)
        rows = [struct.unpack_from("<BBHBB", converted, at["weighted"] + 6 * k) for k in range(3)]
        self.assertEqual(rows, [(0, 0, 0x8a, 0, 0xff), (0, 0, 0x30, 1, 0xff), (0, 0, 0, 5, 0xff)])


if __name__ == "__main__":
    unittest.main()
