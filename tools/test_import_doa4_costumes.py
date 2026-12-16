# SPDX-License-Identifier: GPL-3.0-or-later
from pathlib import Path
import struct
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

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

    def test_layout_offsets_primary_slots_past_existing_mods(self):
        planned = import_doa4_costumes.plan_doa4_layout(
            ["gen02", "kor02", "kor05", "kas00", "kas06"],
            existing_next_slots={6: 2, 21: 3},
        )
        by_name = {name: stem.as_posix() for name, _host, stem in planned}
        # Primary rows start after existing mods; variants follow their shifted parent;
        # stock replacements (rNN) and stock variants (sGG_C) stay fixed.
        self.assertEqual(by_name["gen02"], "costumes/06/02")
        self.assertEqual(by_name["kor02"], "costumes/21/03")
        self.assertEqual(by_name["kor05"], "costumes/21/03_1")
        self.assertEqual(by_name["kas00"], "costumes/05/r00")
        self.assertEqual(by_name["kas06"], "costumes/05/s00_0")

    def test_fit_textures_rejects_unshrinkable_oversized_costume(self):
        model = SimpleNamespace(
            vertices=[SimpleNamespace(nbytes=costume_doa4.XPR_DATA_LIMIT + 128)],
            textures={(0, 0): (12, 4, 4, bytes(8))},
            reduced=[],
        )
        with self.assertRaises(ValueError):
            costume_doa4.fit_textures(model)

    def test_import_doa4_skips_existing_slots_and_preserves_mod_on_failure(self):
        # Minimal DOA4 CAT containing bone 1 in high list so no head file is required.
        cat = b"CAT\0" + bytes(20) + bytes([0x90, 1, 0, 0, 0])
        with tempfile.TemporaryDirectory() as tmp:
            mods = Path(tmp) / "mods"
            existing = mods / "doa3-gena1" / "costumes" / "06" / "00.xpr"
            existing.parent.mkdir(parents=True)
            existing.write_bytes(b"XPR0")

            with mock.patch.object(import_doa4_costumes, "require_numpy"), \
                 mock.patch.object(import_doa4_costumes, "collect_doa4_sources", return_value=({"gen02": (b"t", cat)}, {})), \
                 mock.patch.object(import_doa4_costumes, "load_stock_host_data", return_value=({"gen": b"tc"}, {"gen": {}})), \
                 mock.patch.object(import_doa4_costumes, "run_parallel", return_value=[("gen02", b"X", b"C", b"M", ["note"], None)]):
                rc = import_doa4_costumes.import_doa4(tmp, tmp, mods, jobs=1)
            self.assertEqual(rc, 0)
            installed = mods / "gen02" / "costumes" / "06" / "01.xpr"
            self.assertEqual(installed.read_bytes(), b"X")
            self.assertEqual((mods / "gen02" / "costumes" / "06" / "01.mcl").read_bytes(), b"M")

            # A failed re-import must keep the previously installed gen02 folder intact.
            with mock.patch.object(import_doa4_costumes, "require_numpy"), \
                 mock.patch.object(import_doa4_costumes, "collect_doa4_sources", return_value=({"gen02": (b"t", cat)}, {})), \
                 mock.patch.object(import_doa4_costumes, "load_stock_host_data", return_value=({"gen": b"tc"}, {"gen": {}})), \
                 mock.patch.object(import_doa4_costumes, "run_parallel", return_value=[("gen02", None, None, None, None, "boom")]):
                rc = import_doa4_costumes.import_doa4(tmp, tmp, mods, jobs=1)
            self.assertEqual(rc, 1)
            self.assertEqual(installed.read_bytes(), b"X")


if __name__ == "__main__":
    unittest.main()
