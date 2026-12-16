# SPDX-License-Identifier: GPL-3.0-or-later
from pathlib import Path
import struct
import tempfile
import unittest
from unittest import mock

import costume_doa3
import costume_doa3_physics
import costume_format
from disc_source import Folder
import import_doa3_costumes


def _make_afs(entries_with_names, pre_entry_names=False):
    """Build a synthetic AFS archive with optional pre-entry name-table pointer."""
    count = len(entries_with_names)
    table_bytes = 8 + 8 * (count + 1)
    first_off = (table_bytes + 2047) & ~2047
    if pre_entry_names and first_off - table_bytes < 8:
        first_off += 2048
    out = bytearray(first_off)
    out[0:4] = b"AFS\0"
    struct.pack_into("<I", out, 4, count)
    offsets = []
    for _name, payload in entries_with_names:
        off = len(out)
        offsets.append((off, len(payload)))
        out.extend(payload)
        pad = (-len(out)) % 2048
        out.extend(bytes(pad))
    for i, (off, ln) in enumerate(offsets):
        struct.pack_into("<II", out, 8 + 8 * i, off, ln)
    names_off = len(out)
    names_blob = bytearray(48 * count)
    for i, (name, payload) in enumerate(entries_with_names):
        enc = name.encode("latin1")[:32]
        names_blob[48 * i:48 * i + len(enc)] = enc
        struct.pack_into("<I", names_blob, 48 * i + 44, len(payload))
    out.extend(names_blob)
    if pre_entry_names:
        struct.pack_into("<II", out, offsets[0][0] - 8, names_off, len(names_blob))
    else:
        struct.pack_into("<II", out, 8 + 8 * count, names_off, len(names_blob))
    return bytes(out)


class CostumeFormatTests(unittest.TestCase):
    def test_afs_reader_standard_and_pre_entry_name_table(self):
        items = [("kas00.xpr", b"XPR0hello"), ("kas00.cat", b"CATdata1234")]
        for pre in (False, True):
            blob = _make_afs(items, pre_entry_names=pre)
            with tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp) / "test.afs"
                path.write_bytes(blob)
                with costume_format.AfsReader.open_file(path) as afs:
                    self.assertEqual(afs.names, ["kas00.xpr", "kas00.cat"])
                    self.assertEqual(afs.find("KAS00.CAT"), 1)
                    self.assertEqual(afs.read_named("kas00.xpr"), b"XPR0hello")
                    self.assertEqual(afs.read_named("KAS00.CAT"), b"CATdata1234")
                    self.assertEqual(list(afs.iter_pairs("xpr", "cat")), [("kas00", 0, 1)])
                with costume_format.AfsReader.open_disc(Folder(tmp), "TEST.AFS") as afs:
                    self.assertEqual(afs.read_named("kas00.xpr"), b"XPR0hello")

    def test_pack_apv_section_round_trip(self):
        if costume_format.np is None:
            self.skipTest("numpy not installed")
        np = costume_format.np
        vi = np.array([2, 5], dtype=int)
        p0 = np.array([[1.0, 2.0, 3.0], [4.0, 5.0, 6.0]], dtype=np.float32)
        p1 = np.array([[1.5, 2.5, 3.5], [4.5, 5.5, 6.5]], dtype=np.float32)
        ni = np.array([2], dtype=int)
        n0 = np.array([[0.0, 1.0, 0.0]], dtype=np.float32)
        n1 = np.array([[0.0, 0.0, 1.0]], dtype=np.float32)
        apv = costume_format.pack_apv_section([
            (7, vi, [p0, p1], ni, [n0, n1]),
            (8 | 0x80000000, vi, [p0, p0], np.zeros(0, int), []),
        ])
        cat = struct.pack("<5I", 0x20, 20, 20, 20, 20 + len(apv)) + apv
        parsed = costume_format.apv_sets(cat)
        self.assertEqual(len(parsed), 2)
        mesh0, mir0, pi0, ps0, ni0, ns0 = parsed[0]
        self.assertEqual((mesh0, mir0), (7, 0))
        self.assertTrue(np.array_equal(pi0, vi))
        self.assertTrue(np.array_equal(ps0[1], p1))
        self.assertTrue(np.array_equal(ni0, ni))
        self.assertTrue(np.array_equal(ns0[1], n1))
        mesh1, mir1, _pi1, ps1, ni1, _ns1 = parsed[1]
        self.assertEqual((mesh1, mir1), (8, 1))
        self.assertEqual(len(ni1), 0)
        self.assertTrue(np.array_equal(ps1[0], ps1[1]))

    def test_safe_mod_dir_rejects_traversal_and_special_names(self):
        with tempfile.TemporaryDirectory() as tmp:
            for bad in ("", ".", "..", "../private", "a/b", "a\\b", "C:foo"):
                with self.assertRaises(ValueError):
                    costume_format.safe_mod_dir(tmp, bad)
            self.assertEqual(costume_format.safe_mod_dir(tmp, "doa3-pack"), Path(tmp) / "doa3-pack")

    def test_doa2u_xpr_and_cat_decrypt_round_trip(self):
        # Plain XPR0 passes through unchanged.
        header = 64
        body = bytes(range(20, 84))
        plain_xpr = b"XPR0" + struct.pack("<II", 12 + len(body), header) + body
        self.assertEqual(costume_format.decrypt_doa2u_xpr(plain_xpr), plain_xpr)

        # Scrambled XPR0 (seed in magic word) decrypts back to plain XPR0.
        key = 0x12345678
        scrambled_magic = struct.pack("<I", 0x30525058 ^ key)
        scrambled_xpr = (
            scrambled_magic
            + plain_xpr[4:12]
            + costume_format.doa2u_xor(plain_xpr[12:], key)
        )
        self.assertEqual(costume_format.decrypt_doa2u("kas00.xpr", scrambled_xpr), plain_xpr)

        # Scrambled CAT (key in word 0 XOR 0x20) decrypts back to plain 0x20 CAT.
        payload = bytes(range(1, 33))
        sec_a = 20
        plain_cat = struct.pack("<5I", 32, sec_a, sec_a, sec_a, len(payload)) + payload
        cat_key = 0x5A5A1234
        scrambled_cat = (
            struct.pack("<I", 0x20 ^ cat_key)
            + plain_cat[4:0x14]
            + costume_format.doa2u_xor(payload, cat_key)
        )
        self.assertEqual(costume_format.decrypt_doa2u("kas00.cat", scrambled_cat), plain_cat)
        self.assertEqual(costume_format.decrypt_doa2u_cat(plain_cat), plain_cat)

    def test_physics_pool_and_limits(self):
        # Build a synthetic DOA2U CAT with 2 kind-1 chains (10 links and 16 links) and 1 kind-2 grid (4x5).
        # Directory at offset 0x20: 3 records (24 bytes) + 0xFF terminator (4 bytes) = 28 bytes (padded to 32).
        phys = bytearray(32)
        rec0 = len(phys)
        phys.extend(bytes([10]) + bytes(15))
        rec1 = len(phys)
        phys.extend(bytes([16]) + bytes(15))
        rec2 = len(phys)
        grid_rec = bytearray(16)
        grid_rec[5] = 4
        grid_rec[6] = 5
        phys.extend(grid_rec)
        struct.pack_into("<II", phys, 0, 1, rec0)
        struct.pack_into("<II", phys, 8, 1, rec1)
        struct.pack_into("<II", phys, 16, 2, rec2)
        struct.pack_into("<I", phys, 24, 0xFF)
        cat_magic, sec_a, sec_b = 32, 20, 32
        cat_end = sec_b + len(phys)
        cat = struct.pack("<5I", cat_magic, sec_a, sec_b, cat_end, cat_end) + bytes(12) + bytes(phys)

        expected = (10 + 16) * 0x40 + (4 * 0x1C + 5 * 4 + 4 * 6 * 0x40)
        self.assertEqual(costume_format.physics_pool_bytes(cat), expected)
        self.assertEqual(costume_format.check_physics_limits(cat), expected)

        # Exceeding 16 links is rejected.
        bad = bytearray(cat)
        bad[0x20 + rec1] = 17
        with self.assertRaises(ValueError):
            costume_format.check_physics_limits(bytes(bad))

    def test_plain_doa3_cat_recovers_xor_and_obfuscated_headers(self):
        # Build a minimal valid plain DOA3 CAT body:
        # 0x14: section A (list at +0x14 -> 0xFF, mat table empty at +0x18 -> 0xFF)
        # 0x80: section B (empty physics -> 0xFF)
        # 0x90: section C ("LNK\00100" + 8 bytes)
        # 0xA0: section D (1 valid joint offset entry pointing at +8, with float/index offsets)
        body = bytearray(0x140)
        # Section A at 0x14
        struct.pack_into("<3I", body, 0x14, 0, 0, 0x14)
        body[0x14 + 0x14] = 0xFF
        body[0x14 + 0x18] = 0xFF
        # Section B at 0x80
        struct.pack_into("<I", body, 0x80, 0xFF)
        # Section C at 0x90
        body[0x90:0x98] = b"LNK\x000100"
        # Section D at 0xA0: offset table [8, 0], record at 0xA8: (ib=0x80, fb=0x14, obj=0, a=1, b=0)
        struct.pack_into("<II", body, 0xA0, 8, 0)
        struct.pack_into("<IIBBBB", body, 0xA8, 0x80, 0x14, 0, 1, 0, 0)
        sec_a, sec_b, sec_c, sec_d = 20, 128, 144, 160
        plain = struct.pack("<5I", 1, sec_a, sec_b, sec_c, sec_d) + bytes(body[sec_a:])
        self.assertEqual(costume_format.plain_doa3_cat(plain), plain)

        # Standard DOA3 XOR-keyed header (loadfile.afs).
        seed = 0x12345680
        key = seed >> 5
        enc = []
        for off in (sec_a, sec_b, sec_c, sec_d):
            enc.append(off ^ key)
            key = key * 5 // 7
        xor_cat = struct.pack("<5I", seed, *enc) + bytes(body[sec_a:])
        self.assertEqual(costume_format.plain_doa3_cat(xor_cat), plain)

        # Mod-pack obfuscated 5-word header over plain body.
        obf_cat = struct.pack("<5I", 0x99999999, 0xAAAAAAAA, 0xBBBBBBBB, 0xCCCCCCCC, 0xDDDDDDDD) + bytes(body[sec_a:])
        recovered = costume_format.plain_doa3_cat(obf_cat)
        self.assertEqual(struct.unpack_from("<5I", recovered, 0), (1, sec_a, sec_b, sec_c, sec_d))

    def test_host_mapping_and_slot_scanning(self):
        self.assertEqual(costume_format.host_of_doa3("hika0"), "hel")
        self.assertEqual(costume_format.host_of_doa3("baya1"), "leo")
        self.assertEqual(costume_format.host_of_doa3("sama0"), "bay")
        self.assertEqual(costume_format.host_of_doa3("nina0"), "ein")
        self.assertEqual(costume_format.host_of_doa3("kte00"), "ein")
        self.assertEqual(costume_format.host_of_doa3("alp00"), "kas")
        self.assertIsNone(costume_format.host_of_doa3("goka0"))
        self.assertIsNone(costume_format.host_of_doa3("suia0"))

        with tempfile.TemporaryDirectory() as tmp:
            mods = Path(tmp)
            # Active mod using fighter 08 slots 00, 01 and stock variant s00_0 / replacement r00.
            for rel in (
                "leo01/costumes/08/00.xpr",
                "leo03/costumes/08/01.xpr",
                "leo03/costumes/08/s00_0.xpr",
                "leo03/costumes/08/r00.xpr",
                "_disabled/costumes/08/09.xpr",
                "doa3-old/costumes/08/05.xpr",
            ):
                p = mods / rel
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_bytes(b"XPR0")
            self.assertEqual(costume_format.next_slots_in(mods, ignore_mods=("doa3-old",)), {8: 2})
            primary = costume_format.find_mod_primary_slots(mods)
            self.assertEqual(primary["leo01"], (8, 0))
            self.assertEqual(primary["leo03"], (8, 1))
            self.assertNotIn("_disabled", primary)


class BoosterLayoutTests(unittest.TestCase):
    def test_booster_layout_with_doa4_leo03_present(self):
        stems = ["ayaa0", "ayaa1", "baya0", "baya1", "gena0", "gena1", "kasa0", "kora0", "goka0"]
        planned = import_doa3_costumes.plan_booster_layout(
            stems,
            existing_next_slots={6: 2, 8: 2},
            existing_mod_slots={"leo03": (8, 1)},
        )
        by_name = {mod: (host, rel.as_posix()) for mod, host, rel, _raw in planned}
        # Stock and DOA4 duplicates skipped; Christie (gok) ignored.
        self.assertNotIn("doa3-kasa0", by_name)
        self.assertNotIn("doa3-kora0", by_name)
        self.assertNotIn("doa3-baya0", by_name)
        self.assertNotIn("doa3-goka0", by_name)
        # Stock-attached variants and DOA4-paired gladiator variant.
        self.assertEqual(by_name["doa3-ayaa0"], ("aya", "costumes/13/s03_0"))
        self.assertEqual(by_name["doa3-ayaa1"], ("aya", "costumes/13/s03_1"))
        self.assertEqual(by_name["doa3-gena0"], ("gen", "costumes/06/s00_0"))
        self.assertEqual(by_name["doa3-gena1"], ("gen", "costumes/06/02"))
        self.assertEqual(by_name["doa3-baya1"], ("leo", "costumes/08/01_1"))

    def test_booster_layout_without_doa4_pairs_baya0_and_baya1(self):
        planned = import_doa3_costumes.plan_booster_layout(["baya0", "baya1"])
        by_name = {mod: (host, rel.as_posix()) for mod, host, rel, _raw in planned}
        self.assertEqual(by_name["doa3-baya0"], ("leo", "costumes/08/00"))
        self.assertEqual(by_name["doa3-baya1"], ("leo", "costumes/08/00_1"))

    def test_module_imports_cleanly_without_requiring_numpy(self):
        # Verify the converter modules can be imported cleanly in any Python environment.
        self.assertTrue(callable(costume_doa3.convert_doa3_pair))
        self.assertTrue(callable(costume_doa3_physics.convert_physics))

    def test_import_pairs_writes_slots_and_preserves_existing_mod_on_failure(self):
        with tempfile.TemporaryDirectory() as tmp:
            mods = Path(tmp) / "mods"
            existing = mods / "other" / "costumes" / "05" / "00.xpr"
            existing.parent.mkdir(parents=True)
            existing.write_bytes(b"XPR0")

            pairs = [("kas05", "kas", b"sx", b"sc")]
            with mock.patch.object(import_doa3_costumes, "require_numpy"), \
                 mock.patch.object(import_doa3_costumes, "load_stock_templates", return_value={"kas": (b"tx", b"tc")}), \
                 mock.patch.object(import_doa3_costumes, "run_parallel", return_value=[("kas05", b"OUTX", b"OUTC", None)]):
                rc = import_doa3_costumes.import_pairs(pairs, "pack", tmp, mods, jobs=1)
            self.assertEqual(rc, 0)
            installed = mods / "pack" / "costumes" / "05" / "01.xpr"
            self.assertEqual(installed.read_bytes(), b"OUTX")

            # A failed re-import must not delete the previously installed mod folder.
            with mock.patch.object(import_doa3_costumes, "require_numpy"), \
                 mock.patch.object(import_doa3_costumes, "load_stock_templates", return_value={"kas": (b"tx", b"tc")}), \
                 mock.patch.object(import_doa3_costumes, "run_parallel", return_value=[("kas05", None, None, "boom")]):
                rc = import_doa3_costumes.import_pairs(pairs, "pack", tmp, mods, jobs=1)
            self.assertEqual(rc, 1)
            self.assertEqual(installed.read_bytes(), b"OUTX")

            # Unsafe mod_name must fail before touching disk.
            with mock.patch.object(import_doa3_costumes, "require_numpy"):
                with self.assertRaises(ValueError):
                    import_doa3_costumes.import_pairs(pairs, "..", tmp, mods, jobs=1)
            self.assertTrue(existing.is_file())


if __name__ == "__main__":
    unittest.main()
