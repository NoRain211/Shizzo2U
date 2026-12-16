# SPDX-License-Identifier: GPL-3.0-or-later
import struct
import unittest

import costume_doa4
import costume_doa4_cloth
import costume_doa4_rig
import costume_doa4_x360 as x360
from costume_format import FIGHTERS
import import_doa4_costumes


class Doa4ReaderTests(unittest.TestCase):
    def test_xpr2_from_bytes_parses_header_and_resources(self):
        # Minimal big-endian XPR2 header with 2 resources (TX2D + USER).
        hsize = 16 + 16 * 2 - 12
        blob = bytearray(12 + hsize + 32)
        struct.pack_into(">4sIII", blob, 0, b"XPR2", hsize, 32, 2)
        struct.pack_into(">4sIII", blob, 16, b"TX2D", 0, 16, 0)
        struct.pack_into(">4sIII", blob, 32, b"USER", 16, 16, 0)
        xpr = x360.Xpr2.from_bytes("kas06", bytes(blob))
        self.assertEqual(xpr.name, "kas06")
        self.assertEqual(xpr.of(b"TX2D"), [(12, 16)])
        self.assertEqual(xpr.of(b"USER"), [(28, 16)])
        with self.assertRaises(ValueError):
            x360.Xpr2.from_bytes("bad", b"XPR0" + bytes(32))

    def test_doa4_cat_commands_and_lists(self):
        # Bytecode starts at offset 24:
        #   0x90 (high, bone 0, obj 1), 0x90 (high, bone 1, obj 2),
        #   0x91 (joint, bone 1, obj 3), 0x02 (low), 0x90 (bone 0, obj 4),
        #   0x04 (shadow), 0x90 (bone 0, obj 5), 0x00, 0x00 terminator.
        stream = bytes([
            0x90, 0, 1,
            0x90, 1, 2,
            0x91, 1, 3,
            2,
            0x90, 0, 4,
            4,
            0x90, 0, 5,
            0, 0,
        ])
        cat = b"CAT\0" + bytes(20) + stream
        high, joints, low, shadow = x360.lists(cat)
        self.assertEqual(high, {0: 1, 1: 2})
        self.assertEqual(joints, {1: 3})
        self.assertEqual(low, {0: 4})
        self.assertEqual(shadow, {0: 5})

    def test_triangles_and_texture_bytes(self):
        # Strip [0, 1, 2, 3, -1, 4, 5, 6]:
        #   j=2 (even): (0, 1, 2); j=3 (odd): (2, 1, 3); restart; j=7 (even): (4, 5, 6).
        self.assertEqual(
            costume_doa4.triangles([0, 1, 2, 3, -1, 4, 5, 6]),
            [(0, 1, 2), (2, 1, 3), (4, 5, 6)],
        )
        self.assertEqual(costume_doa4.texture_bytes(6, 16, 16), 1024)
        self.assertEqual(costume_doa4.texture_bytes(12, 16, 16), 128)
        self.assertEqual(costume_doa4.texture_bytes(15, 16, 16), 256)

    def test_measured_eyes_cover_every_host_fighter(self):
        self.assertEqual(set(costume_doa4.MEASURED_EYES), set(FIGHTERS))
        self.assertTrue(callable(costume_doa4_rig.adapt_skeleton))
        self.assertTrue(callable(costume_doa4_cloth.make_mcl))


class Doa4LayoutTests(unittest.TestCase):
    def test_host_mapping(self):
        self.assertEqual(import_doa4_costumes.host_of_doa4("hyt01"), "ein")
        self.assertEqual(import_doa4_costumes.host_of_doa4("kas06"), "kas")
        self.assertIsNone(import_doa4_costumes.host_of_doa4("cri00"))
        self.assertIsNone(import_doa4_costumes.host_of_doa4("spa00"))
        self.assertIsNone(import_doa4_costumes.host_of_doa4("rtm04"))

    def test_layout_assigns_rows_variants_stock_variants_and_replacements(self):
        names = [
            "ein00", "ein03", "hyt00", "hyt01", "hyt03",
            "kas00", "kas02", "kas06",
            "kor00", "kor02", "kor05", "kor06", "kor07", "kor09",
            "tng00", "tng02",
            "cri00", "boy00",
        ]
        planned = import_doa4_costumes.plan_doa4_layout(names, stock_replacements=True)
        by_name = {name: (host, stem.as_posix()) for name, host, stem in planned}

        # DOA4-only characters excluded.
        self.assertNotIn("cri00", by_name)
        self.assertNotIn("boy00", by_name)
        # Ein primary rows (ein03, hyt00, hyt01) + Hayate variant hyt03 -> hyt01_1 + stock replacement ein00 -> r02.
        self.assertEqual(by_name["ein03"], ("ein", "costumes/03/00"))
        self.assertEqual(by_name["hyt00"], ("ein", "costumes/03/01"))
        self.assertEqual(by_name["hyt01"], ("ein", "costumes/03/02"))
        self.assertEqual(by_name["hyt03"], ("ein", "costumes/03/02_1"))
        self.assertEqual(by_name["ein00"], ("ein", "costumes/03/r02"))
        # Kasumi: kas02 primary row, kas06 stock variant s00_0, kas00 stock replacement r00.
        self.assertEqual(by_name["kas02"], ("kas", "costumes/05/00"))
        self.assertEqual(by_name["kas06"], ("kas", "costumes/05/s00_0"))
        self.assertEqual(by_name["kas00"], ("kas", "costumes/05/r00"))
        # Hitomi: maid variants on kor02 and recolor on kor00.
        self.assertEqual(by_name["kor00"], ("kor", "costumes/21/00"))
        self.assertEqual(by_name["kor09"], ("kor", "costumes/21/00_1"))
        self.assertEqual(by_name["kor02"], ("kor", "costumes/21/01"))
        self.assertEqual(by_name["kor05"], ("kor", "costumes/21/01_1"))
        self.assertEqual(by_name["kor06"], ("kor", "costumes/21/01_2"))
        self.assertEqual(by_name["kor07"], ("kor", "costumes/21/01_3"))
        # Tengu: tng00 stock replacement r00, tng02 stock variant s00_0.
        self.assertEqual(by_name["tng00"], ("tng", "costumes/17/r00"))
        self.assertEqual(by_name["tng02"], ("tng", "costumes/17/s00_0"))

        # Disabling stock replacements omits rNN entries while keeping extra rows and variants.
        no_rep = import_doa4_costumes.plan_doa4_layout(names, stock_replacements=False)
        no_rep_names = {name for name, _, _ in no_rep}
        self.assertNotIn("kas00", no_rep_names)
        self.assertNotIn("ein00", no_rep_names)
        self.assertNotIn("tng00", no_rep_names)
        self.assertIn("kas02", no_rep_names)
        self.assertIn("kas06", no_rep_names)
        self.assertIn("tng02", no_rep_names)


if __name__ == "__main__":
    unittest.main()
