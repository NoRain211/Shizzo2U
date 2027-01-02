# SPDX-License-Identifier: GPL-3.0-or-later
import contextlib
import io
import json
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


def _reference_keystream(seed, word_count, new):
    """DOA2U's cipher written out in full, to check the stdlib-backed one against."""
    mt = [seed & 0xFFFFFFFF]
    for i in range(1, 624):
        prev = mt[-1]
        mt.append(((1812433253 * (prev ^ (prev >> 30)) + i) if new else 69069 * prev) & 0xFFFFFFFF)
    out = bytearray()
    for n in range(word_count):
        i = n % 624
        if i == 0:
            for k in range(624):
                y = (mt[k] & 0x80000000) | (mt[(k + 1) % 624] & 0x7FFFFFFF)
                mt[k] = mt[(k + 397) % 624] ^ (y >> 1) ^ (0x9908B0DF if y & 1 else 0)
        v = mt[i]
        v ^= v >> 11
        v ^= (v << 7) & 0x9D2C5680
        v ^= (v << 15) & 0xEFC60000
        v ^= v >> 18
        out += ((v + 0x31415926) & 0xFFFFFFFF).to_bytes(4, "little")
    return bytes(out)


class DecryptionTests(unittest.TestCase):
    def test_keystream_and_xor_match_the_full_cipher(self):
        backends = [None] if costume_format.np is None else [costume_format.np, None]
        for new in (True, False):
            for seed in (0, 1, 0x12345678, 0xFFFFFFFF):
                # Byte sizes, then enough words to cross the 624-word twist twice.
                for size in (0, 1, 3, 4, 7, 2500, 3000, 5003):
                    plain = bytes(i * 7 & 0xFF for i in range(size))
                    words = size // 4
                    stream = _reference_keystream(seed, words, new)
                    expected = bytes(a ^ b for a, b in zip(plain, stream)) + plain[4 * words:]
                    for backend in backends:
                        with self.subTest(new=new, seed=seed, size=size, numpy=backend is not None), \
                                mock.patch.object(costume_format, "np", backend):
                            self.assertEqual(costume_format._mt_keystream_bytes(seed, words, new), stream)
                            self.assertEqual(costume_format.doa2u_xor(plain, seed, new), expected)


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
            for bad in ("", ".", "..", ".hidden", "_disabled", "../private", "a/b", "a\\b", "C:foo"):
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

        # Grid byte +5 is rows (<= 28 = 0x1c) and byte +6 is columns (<= 24 = 0x18), matching DOA2.xbe 0x4cad0.
        self.assertTrue(costume_format.grid_fits(28, 24, 0))
        self.assertTrue(costume_format.grid_fits(28, 12, 128))
        self.assertFalse(costume_format.grid_fits(29, 24, 0))
        self.assertFalse(costume_format.grid_fits(24, 25, 0))
        asym = bytearray(cat)
        asym[0x20 + rec2 + 5] = 28
        asym[0x20 + rec2 + 6] = 24
        asym_expected = (10 + 16) * 0x40 + (28 * 0x1C + 24 * 4 + 28 * 25 * 0x40)
        self.assertEqual(costume_format.check_physics_limits(bytes(asym)), asym_expected)
        asym[0x20 + rec2 + 5] = 24
        asym[0x20 + rec2 + 6] = 25
        with self.assertRaises(ValueError):
            costume_format.check_physics_limits(bytes(asym))

    @unittest.skipIf(costume_format.np is None, "numpy not installed")
    def test_object_frames_does_not_rotate_shadow_prisms(self):
        # Build a minimal DOA3 section-A .cat with HIGH (0xFE), LOW (0xF9), and SHADOW (0xF8)
        # lists using distinct object indices (0..14, 15..29, 30..44).
        high = bytes([costume_doa3.HIGH]) + bytes(range(0, 15))
        low = bytes([costume_doa3.LOW]) + bytes(range(15, 30))
        shadow = bytes([costume_doa3.SHADOW]) + bytes(range(30, 45))
        body = high + low + shadow + b"\xff"
        sec_a = bytearray(0x20)
        struct.pack_into("<6I", sec_a, 0, 0, 0, 0x20, 1, 0, 0)
        sec_a += body
        cat = struct.pack("<5I", 1, 0x14, 0, 0, 0) + bytes(sec_a)
        frames, W, groups = costume_doa3.object_frames(cat)
        self.assertEqual(groups[costume_doa3.SHADOW], list(range(30, 45)))
        # HIGH and LOW limbs receive W[bone], while dedicated SHADOW prisms stay unrotated.
        for bone in (4, 6, 7, 8, 10, 12, 13, 14):
            self.assertIn(bone, frames)
            self.assertIn(15 + bone, frames)
            self.assertNotIn(30 + bone, frames)
            self.assertFalse(costume_format.np.allclose(W[bone], costume_format.np.eye(3)))

    def test_resolve_material_colors_ordered_kinds_and_unaffected_objects(self):
        from types import SimpleNamespace

        def make_colors(diff, spec):
            return (*diff, 1.0, *diff, 1.0, *spec, 0.0, 0.0, 0.0, 0.0, 0.0, 20.0)

        skin_spec = (0.39, 0.271, 0.249)
        cloth_spec = (0.2, 0.2, 0.2)
        metal_spec = (0.8, 0.8, 0.8)
        white = (1.0, 1.0, 1.0)
        alt_skin = make_colors((0.92, 0.84, 0.72), (0.5, 0.47, 0.55))
        face_only = make_colors((0.95, 0.86, 0.75), (0.45, 0.41, 0.44))
        chained_skin = make_colors((0.88, 0.78, 0.66), (0.52, 0.49, 0.57))
        alt_cloth = make_colors((0.1, 0.5, 0.1), (0.3, 0.3, 0.3))
        orig_cloth = make_colors(white, cloth_spec)
        orig_metal = make_colors(white, metal_spec)

        objs = [
            SimpleNamespace(index=0, mats=[SimpleNamespace(colors=make_colors(white, skin_spec))]),
            SimpleNamespace(index=1, mats=[
                SimpleNamespace(colors=make_colors(white, skin_spec)),
                SimpleNamespace(colors=orig_cloth),
                SimpleNamespace(colors=orig_cloth),
            ]),
            SimpleNamespace(index=3, mats=[SimpleNamespace(colors=orig_metal)]),
            SimpleNamespace(index=8, mats=[
                SimpleNamespace(colors=make_colors(white, skin_spec)),
                SimpleNamespace(colors=orig_cloth),
            ]),
        ]
        overrides = [
            (3, 1, 0, 0, alt_skin),       # propagates across objs 0, 1, 8 by skin_spec
            (1, 0, 0, 0, face_only),      # refines (0,0) only and changes its current specular
            (3, 1, 0, 0, chained_skin),   # matches current alt_skin specular on (1,0) & (8,0), skips (0,0)
            (2, 1, 1, 0, alt_cloth),      # patches (1,1) & (1,2) only; leaves (8,1) untouched
            (3, 1, 99, 0, orig_metal),    # out-of-range mat on valid obj safely skipped
            (2, 99, 0, 0, orig_metal),    # out-of-range obj safely skipped
        ]
        resolved = costume_doa3.resolve_material_colors(objs, overrides)
        self.assertEqual(resolved[(0, 0)], face_only)
        self.assertEqual(resolved[(1, 0)], chained_skin)
        self.assertEqual(resolved[(8, 0)], chained_skin)
        self.assertEqual(resolved[(1, 1)], alt_cloth)
        self.assertEqual(resolved[(1, 2)], alt_cloth)
        self.assertEqual(resolved[(8, 1)], orig_cloth)
        self.assertEqual(resolved[(3, 0)], orig_metal)

    @unittest.skipIf(costume_format.np is None, "numpy not installed")
    def test_read_material_overrides_and_convert_xpr_propagation(self):
        def make_colors(diff, spec):
            return (*diff, 1.0, *diff, 1.0, *spec, 0.0, 0.0, 0.0, 0.0, 0.0, 20.0)

        skin_spec = (0.39, 0.271, 0.249)
        metal_spec = (0.8, 0.7, 0.6)
        orig_skin = make_colors((1.0, 1.0, 1.0), skin_spec)
        orig_metal = make_colors((0.9, 0.9, 0.9), metal_spec)
        alt_skin = make_colors((0.92, 0.84, 0.72), (0.5, 0.47, 0.55))
        torso_override = make_colors((0.85, 0.75, 0.65), (0.4, 0.35, 0.3))

        # Build a minimal DOA3 section-A .cat with duplicate (0, 0) records (kind 3 then kind 1).
        sec_a = bytearray(0x28)
        struct.pack_into("<8I", sec_a, 0, 0, 0, 0x24, 3, 0x28, 4, 0x28 + 2 * 0x4C + 4, 0)
        sec_a[0x24] = 0xFF
        sec_a += struct.pack("<4H17f", 3, 0, 0, 0, *alt_skin)
        sec_a += struct.pack("<4H17f", 1, 0, 0, 0, *torso_override)
        sec_a += b"\xff\0\0\0"
        sec_a += b"\x00" * 8
        cat = struct.pack("<5I", 1, 0x14, 0, 0, 0) + bytes(sec_a)
        overrides = costume_doa3.read_material_overrides(cat)
        self.assertEqual([(k, o, m) for k, o, m, _f, _c in overrides], [(3, 0, 0), (1, 0, 0)])

        bad_sec_a = bytearray(sec_a)
        struct.pack_into("<H", bad_sec_a, 0x28, 4)
        with self.assertRaisesRegex(ValueError, "invalid material record"):
            costume_doa3.read_material_overrides(struct.pack("<5I", 1, 0x14, 0, 0, 0) + bytes(bad_sec_a))

        # Build a minimal 3-object compact DOA3 XPR0: obj 0 & 1 share skin_spec, obj 2 is unaffected.
        header_size = 0x800
        tri_verts = struct.pack(
            "<24f",
            0.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0,
            1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 1.0, 0.0,
            0.0, 1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 1.0,
        )
        obj_colors = [orig_skin, orig_skin, orig_metal]
        blob = bytearray(0x34)
        blob[0:4] = b"XPR0"
        struct.pack_into("<II", blob, 0x0C, 0x80000000, 0)
        blob[0x14:0x18] = b"MDL\0"
        struct.pack_into("<4I", blob, 0x18, len(obj_colors), 0, 1, 0)
        offs = []
        for idx, col in enumerate(obj_colors):
            obj_off = len(blob)
            offs.append(obj_off)
            vo = header_size + idx * len(tri_verts)
            io = obj_off + 0x60 + 0x84
            head = bytearray(0x60)
            head[0:4] = b"OBJ\0"
            struct.pack_into("<4I", head, 0x10, 3, vo, 3, io)
            struct.pack_into("<4f", head, 0x50, 0.0, 0.0, 0.0, 1.0)
            mat = bytearray(0x84)
            # Regular hair, its no-depth-write overlay, and a culled opaque overlay.
            flags, cull = [(1, 0), (0x20001, 0), (0x20000, 1)][idx]
            struct.pack_into("<4I", mat, 0, 0x80000000, 0x84 // 4, flags, cull)
            struct.pack_into("<4f", mat, 0x10, 0.0, 0.0, 0.0, 1.0)
            struct.pack_into("<I17f", mat, 0x20, 0, *col)
            struct.pack_into("<3I", mat, 0x68, 0, 1, 0)
            struct.pack_into("<4I", mat, 0x74, 0, 0, 1, 0)
            blob += head + mat + struct.pack("<3HH", 0, 1, 2, 0)
        for idx, off in enumerate(offs):
            struct.pack_into("<I", blob, 0x28 + 4 * idx, off)
        struct.pack_into("<I", blob, 0x10, len(blob) - 0x14)
        blob += struct.pack("<I", 0xFFFFFFFF)
        blob += b"\0" * (header_size - len(blob))
        data = tri_verts * len(obj_colors)
        struct.pack_into("<II", blob, 4, header_size + len(data), header_size)

        out_xpr = costume_doa3.convert_xpr(bytes(blob) + data, {}, overrides)
        out_objs = costume_format.parse_xpr(out_xpr)[3]
        self.assertEqual([(o.mats[0].id & 1, o.mats[0].wc) for o in out_objs], [(1, 0), (1, 8), (0, 9)])
        expected = [torso_override, alt_skin, orig_metal]
        self.assertEqual(len(out_objs), len(expected))
        for ob, exp in zip(out_objs, expected):
            exp_colors = list(exp)
            exp_colors[11] = 1.0
            self.assertEqual(len(ob.mats), 1)
            for got, want in zip(ob.mats[0].colors, exp_colors):
                self.assertAlmostEqual(got, want, places=6)
            spec32 = struct.unpack("<3f", struct.pack("<3f", *exp[8:11]))
            self.assertEqual(ob.mats[0].w6c, costume_format.rgba8(spec32) | 0xFF000000)

    @unittest.skipIf(costume_format.np is None, "numpy not installed")
    def test_doa3_skin_colors_normalize_to_stock_doa2u_skin(self):
        def make_colors(diff, amb, spec, power):
            return (*diff, 1.0, *amb, 1.0, *spec, 0.0, 0.0, 0.0, 0.0, 0.0, power)

        def make_compact_xpr(obj_defs):
            header_size = 0x800
            tri_verts = struct.pack(
                "<24f",
                0.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0,
                1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 1.0, 0.0,
                0.0, 1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 1.0,
            )
            blob = bytearray(0x28 + 4 * len(obj_defs))
            blob[0:4] = b"XPR0"
            struct.pack_into("<II", blob, 0x0C, 0x80000000, 0)
            blob[0x14:0x18] = b"MDL\0"
            struct.pack_into("<4I", blob, 0x18, len(obj_defs), 0, 1, 0)
            offs = []
            for idx, (col, w8) in enumerate(obj_defs):
                offs.append(len(blob))
                vo = header_size + idx * len(tri_verts)
                io = len(blob) + 0x60 + 0x84
                head = bytearray(0x60)
                head[0:4] = b"OBJ\0"
                struct.pack_into("<4I", head, 0x10, 3, vo, 3, io)
                struct.pack_into("<4f", head, 0x50, 0.0, 0.0, 0.0, 1.0)
                mat = bytearray(0x84)
                struct.pack_into("<4I", mat, 0, 0x80000000, 0x84 // 4, w8, 0)
                struct.pack_into("<4f", mat, 0x10, 0.0, 0.0, 0.0, 1.0)
                struct.pack_into("<I17f", mat, 0x20, 0, *col)
                struct.pack_into("<3I", mat, 0x68, 0, 1, 0)
                struct.pack_into("<4I", mat, 0x74, 0, 0, 1, 0)
                blob += head + mat + struct.pack("<3HH", 0, 1, 2, 0)
            for idx, off in enumerate(offs):
                struct.pack_into("<I", blob, 0x28 + 4 * idx, off)
            struct.pack_into("<I", blob, 0x10, len(blob) - 0x14)
            blob += struct.pack("<I", 0xFFFFFFFF)
            blob += b"\0" * (header_size - len(blob))
            data = tri_verts * len(obj_defs)
            struct.pack_into("<II", blob, 4, header_size + len(data), header_size)
            return bytes(blob) + data

        def make_regular_stock(head_col, w6c):
            header_size = 0x800
            blob = bytearray(0x2C)
            blob[0:4] = b"XPR0"
            struct.pack_into("<II", blob, 0x0C, 0x80000000, 0)
            blob[0x14:0x18] = b"MDL\0"
            struct.pack_into("<4I", blob, 0x18, 1, 0, 1, 0)
            obj_off = len(blob)
            struct.pack_into("<I", blob, 0x28, obj_off)
            head = bytearray(0xA0)
            head[0:4] = b"OBJ\0"
            struct.pack_into("<3I", head, 4, 0, 4, 3)
            struct.pack_into("<4I", head, 0x20, 3, header_size, 3, obj_off + 0xA0 + 0x80 + 8)
            mat = bytearray(0x80)
            struct.pack_into("<4I", mat, 0, 0x80000000, 0x80, 0, 0)
            struct.pack_into("<17f", mat, 0x20, *head_col)
            struct.pack_into("<3I", mat, 0x64, 0, 3, w6c)
            struct.pack_into("<4I", mat, 0x70, 0x20, 0, 1, 2)
            blob += head + mat + struct.pack("<II3H", 0, 0x12345678, 0, 1, 2)
            struct.pack_into("<I", blob, 0x10, len(blob) - 0x14)
            blob += struct.pack("<I", 0xFFFFFFFF)
            blob += b"\0" * (header_size - len(blob))
            struct.pack_into("<II", blob, 4, header_size + 96, header_size)
            sec_a = struct.pack("<II", 0x10, 1) + b"\0" * 8 + bytes((1, 1, 0, 0))
            cat = struct.pack("<5I", 1, 0x14, 0, 0, 0) + sec_a
            return bytes(blob) + b"\0" * 96, cat

        stock_skin = make_colors((1.0, 1.0, 1.0), (1.0, 1.0, 1.0), (0.15, 0.10, 0.10), 10.0)
        stock_xpr, stock_cat = make_regular_stock(stock_skin, 0xFF191926)
        got_stock = costume_doa3._stock_skin_colors(stock_xpr, stock_cat)
        self.assertIsNotNone(got_stock)
        for got, want in zip(got_stock, stock_skin):
            self.assertAlmostEqual(got, want, places=6)
        # Non-0xFF191926 stock templates (e.g. Ryu mask / Ein) are ignored.
        other_xpr, other_cat = make_regular_stock(stock_skin, 0xFF7F99B2)
        self.assertIsNone(costume_doa3._stock_skin_colors(other_xpr, other_cat))

        raw_skin = make_colors((1.0, 1.0, 1.0), (1.0, 1.0, 1.0), (0.30, 0.20, 0.20), 10.0)
        doa3_skin_ovr = make_colors((1.0, 1.0, 1.0), (0.95, 0.90, 0.90), (0.66, 0.70, 0.74), 13.0)
        raw_metal = make_colors((1.0, 1.0, 1.0), (1.0, 1.0, 1.0), (0.50, 0.45, 0.45), 10.0)
        metal_ovr = make_colors((0.70, 0.70, 0.70), (0.70, 0.70, 0.70), (1.50, 1.45, 1.50), 20.0)
        # obj 0 = head skin, obj 1 = leg skin, obj 2 = blended overlay sharing raw spec, obj 3 = metal.
        src = make_compact_xpr([(raw_skin, 0), (raw_skin, 0), (raw_skin, 1), (raw_metal, 0)])
        src_objs = costume_format.parse_xpr(src)[3]
        groups = {costume_doa3.HIGH: [0, 0, 1]}
        overrides = [(3, 0, 0, 0, doa3_skin_ovr), (3, 3, 0, 0, metal_ovr)]

        targets = costume_doa3._doa3_skin_color_targets(
            src_objs, groups, costume_doa3.resolve_material_colors(src_objs, overrides), stock_skin
        )
        self.assertEqual(targets, {(0, 0), (1, 0)})
        out_xpr = costume_doa3.convert_xpr(
            src, {}, overrides, skin_colors=stock_skin, skin_targets=targets
        )
        out_objs = costume_format.parse_xpr(out_xpr)[3]
        # Head and leg skin use stock DOA2U skin colors AND truncated tag 0xFF191926
        # (rounded rgba8 would emit 0xFF1A1A26 and miss DOA2.xbe's 0x5cfa0 override).
        for idx in (0, 1):
            self.assertEqual(out_objs[idx].mats[0].w6c, 0xFF191926)
            for got, want in zip(out_objs[idx].mats[0].colors, (*stock_skin[:11], 1.0, *stock_skin[12:])):
                self.assertAlmostEqual(got, want, places=6)
        # Blended overlay and metal retain their DOA3 override colors.
        self.assertAlmostEqual(out_objs[2].mats[0].colors[8], 0.66, places=6)
        self.assertAlmostEqual(out_objs[3].mats[0].colors[8], 1.50, places=6)

        # Tinted skin diffuse (e.g. Tina) is left untouched to avoid a face-vs-body seam.
        tinted_skin = make_colors((0.92, 0.84, 0.72), (0.98, 0.90, 0.80), (0.60, 0.60, 0.60), 14.0)
        tinted_ov = [(3, 0, 0, 0, tinted_skin)]
        self.assertEqual(
            costume_doa3._doa3_skin_color_targets(
                src_objs, groups, costume_doa3.resolve_material_colors(src_objs, tinted_ov), stock_skin
            ),
            set(),
        )
        # Non-head material sharing raw specular but tinted via per-material override is excluded.
        mixed_ov = [(3, 0, 0, 0, doa3_skin_ovr), (1, 1, 0, 0, tinted_skin)]
        self.assertEqual(
            costume_doa3._doa3_skin_color_targets(
                src_objs, groups, costume_doa3.resolve_material_colors(src_objs, mixed_ov), stock_skin
            ),
            {(0, 0)},
        )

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
                p.with_suffix(".cat").write_bytes(b"CAT0")
            # Incomplete XPR-only file reserves filename slot (02) but does NOT count
            # toward extra_pair_counts_in or find_mod_primary_slots.
            incomplete = mods / "partial" / "costumes" / "08" / "02.xpr"
            incomplete.parent.mkdir(parents=True, exist_ok=True)
            incomplete.write_bytes(b"XPR0")
            self.assertEqual(costume_format.next_slots_in(mods, ignore_mods=("doa3-old",)), {8: 3})
            self.assertEqual(costume_format.extra_pair_counts_in(mods, ignore_mods=("doa3-old",)), {8: 3})
            primary = costume_format.find_mod_primary_slots(mods)
            self.assertEqual(primary["leo01"], (8, 0))
            self.assertEqual(primary["leo03"], (8, 1))
            self.assertNotIn("partial", primary)
            self.assertNotIn("_disabled", primary)


class Doa3SkeletonAdaptationTests(unittest.TestCase):
    def test_adapt_doa3_skeleton_aligns_neck_mesh_morph_and_collider(self):
        if costume_format.np is None:
            self.skipTest("numpy not installed")
        np = costume_format.np
        import costume_doa4_rig

        # Build a minimal plain DOA2U XPR0 with 2 objects:
        #   OBJ 0: bone 0 (chest) with 3 vertices spanning y in [0.0, 0.326]
        #   OBJ 1: J(1->0) neck joint with w=0 (head) and w=16 (chest) vertices at old neck offset 0.326
        old_neck_y = 0.326
        target_neck_y = 0.300
        v0 = np.array([
            [0.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0],
            [0.0, old_neck_y, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0],
            [0.1, old_neck_y, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0],
        ], dtype=np.float32)
        v1 = np.array([
            [0.0, 0.02, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0],   # w=0 head side
            [0.0, -0.02, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0],  # w=16 chest side (in bone 0: 0.326 - 0.02 = 0.306)
            [0.02, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0],   # w=8 mid-neck
        ], dtype=np.float32)
        objs_v = [v0, v1]
        blob = bytearray(0x28 + len(objs_v) * 4)
        struct.pack_into("<4s3I", blob, 0, b"XPR0", 0, 0, 0x80000000)
        struct.pack_into("<4s4I", blob, 20, b"MDL\0", len(objs_v), 0, 0, len(objs_v))
        directory, data, fix = bytearray(), bytearray(), []
        for i, v in enumerate(objs_v):
            struct.pack_into("<I", blob, 0x28 + 4 * i, len(blob))
            fix.append(len(blob) + 0x24)
            head = bytearray(0xA0)
            struct.pack_into("<4s3I", head, 0, b"OBJ\0", 0, 4, 3)
            mat = struct.pack("<4I4f17f3I4I", 0x80000000, 0x80, 0, 1,
                              0, 0, 0, 1, *([1.0] * 17), 0, 3, 0xFFFFFFFF, 32, 0, 1, 2)
            struct.pack_into("<4I", head, 32, len(v), len(data), 3, len(blob) + len(head) + len(mat) + 8)
            blob += head + mat + struct.pack("<II3H", 0, 0x12345678, 0, 1, 2)
            blob += bytes(-len(blob) % 4)
            directory += struct.pack("<3I", 0x800001, len(data), 0)
            data += v.tobytes()
        struct.pack_into("<I", blob, 16, len(blob) - 20)
        blob += directory + b"\xff" * 4
        blob += bytes(-len(blob) % 2048)
        data += bytes(-len(data) % 2048)
        for p in fix:
            struct.pack_into("<I", blob, p, costume_format.u32(blob, p) + len(blob))
        struct.pack_into("<II", blob, 4, len(blob) + len(data), len(blob))
        xpr = bytes(blob) + bytes(data)

        # Build matching 0x20 CAT: Section A (tag 1: bone 0 -> OBJ 0), Section B (bone 0 capsule),
        # Section C (chest APV morph on OBJ 0), Section D (neck joint J(1->0) on OBJ 1).
        sec_a = bytearray(0x40)
        t1 = bytes([1, 0, 0, 0])
        struct.pack_into("<2I2I", sec_a, 0, 2, 0xFFFFFFFF, 0x40, 1)
        sec_a += t1 + bytes(-len(t1) % 4)

        # Section B: one kind-1 chain with one bone-0 axis=0 capsule collider.
        sec_b = bytearray(16)
        rec_off = 16
        col_off = rec_off + 0x64
        struct.pack_into("<II", sec_b, 0, 1, rec_off)
        struct.pack_into("<I", sec_b, 8, 0xFF)
        chain_rec = bytearray(0x64)
        chain_rec[0] = 1
        chain_rec[1] = 0
        struct.pack_into("<I", chain_rec, 0x48, col_off)
        col_rec = bytes([0, 2, 0, 0]) + struct.pack("<6f", 0.0, -0.02, 0.26, 0.14, -0.10, 0.10)
        col_end = bytes([0, 0xFF, 0, 0]) + bytes(24)
        sec_b += chain_rec + col_rec + col_end

        # Section C: chest APV morph on OBJ 0 vertex 1 (top of chest).
        apv = costume_format.pack_apv_section([
            (0, np.array([1]), [v0[[1], :3], v0[[1], :3] + np.array([[0.0, 0.0, 0.01]], np.float32)],
             np.array([1]), [v0[[1], 3:6], np.array([[1., 0., 0.]], np.float32)]),
            (0x80000000, np.array([1]), [v0[[1], :3]], np.array([1]), [v0[[1], 3:6]]),
        ])
        apv += bytes(-len(apv) % 4)

        # Section D: neck joint J(1->0) on OBJ 1 with w=16 (vert 1) and w=8 (vert 2).
        sec_d = bytearray(8)
        r_off = 8
        struct.pack_into("<I", sec_d, 0, r_off)
        sec_d += bytes(12)
        sec_d += bytes(-len(sec_d) % 16)
        fb = len(sec_d)
        r6 = np.array([0.0, 0.01, 0.0, 1.0], np.float32)
        r7 = np.array([0.0, old_neck_y - 0.01, 0.0, 1.0], np.float32)
        rows = np.zeros((14, 4), np.float32)
        rows[:6] = np.eye(3, 4, dtype=np.float32).repeat(2, axis=0)
        rows[6], rows[7], rows[8], rows[9] = r6, r7, r7, r6
        delta_old = np.array([0.0, -old_neck_y, 0.0], np.float32)
        rows[10, :3] = v1[1, :3] - delta_old
        rows[10, 3] = 1.0
        rows[11, :3] = v1[1, 3:6]
        rows[12, :3] = v1[2, :3] - 0.5 * r6[:3] - 0.5 * (r7[:3] + delta_old)
        rows[12, 3] = 1.0
        rows[13, :3] = v1[2, 3:6]
        sec_d += rows.tobytes()
        ib = len(sec_d)
        struct.pack_into("<2I4B", sec_d, r_off, ib, fb, 1, 1, 0, 1)
        sec_d += struct.pack("<8I", 16, 32, 0xFFFFFFFF, 0xFFFFFFFF, 8, 64, 0xFFFFFFFF, 0xFFFFFFFF) + bytes(4)

        at_b = 20 + len(sec_a)
        at_c = at_b + len(sec_b)
        at_d = at_c + len(apv)
        cat = struct.pack("<5I", 0x20, 20, at_b, at_c, at_d) + bytes(sec_a) + bytes(sec_b) + apv + bytes(sec_d)

        target_offsets = {a: np.zeros(3) for a in costume_doa4_rig.PARENT}
        target_offsets[1] = np.array([0.0, target_neck_y, 0.0])
        target_offsets[8] = np.array([0.2, 0.25, 0.0])
        target_offsets[14] = np.array([-0.2, 0.25, 0.0])
        target_offsets[0] = np.array([0.0, 0.25, 0.0])

        out_xpr, out_cat = costume_doa3_physics.adapt_doa3_skeleton(xpr, cat, target_offsets)

        # Neck joint offset now measures target_neck_y (0.300) instead of old_neck_y (0.326).
        meas = dict(costume_doa4_rig.measure_stock_offsets(out_cat, out_xpr))
        self.assertAlmostEqual(float(meas[1][1]), target_neck_y, places=4)
        # Given source offsets replace the measured ones; these leave nothing to stretch.
        self.assertEqual(costume_doa3_physics.adapt_doa3_skeleton(
            xpr, cat, target_offsets, source_offsets=target_offsets), (xpr, cat))

        # Chest top vertex (OBJ 0 vert 1) moved down from 0.326 to 0.300, and APV morph stayed in sync.
        objs = costume_format.parse_xpr(out_xpr)[3]
        v0_out = np.frombuffer(out_xpr, "<f4", 3 * 8, objs[0].slots[0][1]).reshape(3, 8)
        self.assertAlmostEqual(float(v0_out[1, 1]), target_neck_y, places=4)
        apv_out = costume_format.apv_sets(out_cat)
        self.assertTrue(np.array_equal(apv_out[0][3][0], v0_out[[1], :3]))
        self.assertAlmostEqual(float(apv_out[0][3][1][0, 2] - apv_out[0][3][0][0, 2]), 0.01, places=5)

        # Bone-0 capsule collider shifted down along Y (v[2]) without touching Z (v[1]).
        b_out = costume_format.u32(out_cat, 8)
        ax, cz, cy, rad, lo, hi = struct.unpack_from("<6f", out_cat, b_out + col_off + 4)
        self.assertEqual(ax, 0.0)
        self.assertAlmostEqual(cz, -0.02, places=5)
        self.assertLess(cy, 0.26)
        self.assertLess(rad, 0.14)
        np.testing.assert_array_equal(v0_out[:, 3:6], v0[:, 3:6])

        # An off-axis neck adjustment tilts the chest and the joint triangles.
        target_offsets[1][2] = 0.03
        tilted, tilted_cat = costume_doa3_physics.adapt_doa3_skeleton(xpr, cat, target_offsets)
        for obj in objs:
            verts = np.frombuffer(tilted, "<f4", 3 * 8, obj.slots[0][1]).reshape(3, 8)
            a, b, c = verts[:, :3]
            # The two strips have opposite winding but both start with +Z normals.
            face = np.cross(c - a, b - a) if obj.index == 0 else np.cross(b - a, c - a)
            face /= np.linalg.norm(face)
            np.testing.assert_allclose(verts[:, 3:6], np.tile(face, (3, 1)), atol=1e-6)
            if obj.index == 0:
                regular, mirror = costume_format.apv_sets(tilted_cat)
                np.testing.assert_array_equal(regular[5][0], verts[[1], 3:6])
                np.testing.assert_array_equal(mirror[5][0], verts[[1], 3:6] * [-1, 1, 1])
                self.assertAlmostEqual(float(regular[5][1][0] @ face), 0.0, places=6)
            else:
                joint_at = costume_format.u32(tilted_cat, 16) + fb
                joint = np.frombuffer(tilted_cat, "<f4", 14 * 4, joint_at).reshape(14, 4)
                np.testing.assert_allclose(joint[[11, 13], :3], verts[[1, 2], 3:6], atol=1e-6)

    @unittest.skipIf(costume_format.np is None, "numpy not installed")
    def test_shift_head_bone_moves_bound_extra_meshes_once(self):
        # Draw the head and list four extra objects, including a rigid accessory.
        sec_a = bytearray(0x30)
        struct.pack_into("<4I", sec_a, 0, 0x20, 1, 0x24, 7)
        sec_a[0x20:0x24] = bytes([1, 1, 1, 0])
        sec_a[0x24:0x29] = bytes([2, 3, 4, 5, 0xFE])
        phys = bytearray(0x110)
        struct.pack_into("<9I", phys, 0, 1, 0x30, 2, 0x90, 3, 0xF0, 0xFF, 0, 0)
        phys[0x31] = 1
        phys[0x32] = 4
        struct.pack_into("<III", phys, 0x30 + 0x44, 1, 0, 0x80)
        struct.pack_into("<HH", phys, 0x80, 0xFFFF, 2)
        phys[0x92] = 1
        phys[0x94:0x98] = bytes([3, 1, 1, 0xFF])
        struct.pack_into("<HBB", phys, 0xF0, 4, 0, 1)
        b = 20 + len(sec_a)
        end = b + len(phys)
        cat = bytearray(struct.pack("<5I", 0x20, 20, b, end, end) + sec_a + phys + bytes(4))
        lift = costume_format.np.array([0.0, 0.5, -0.25])
        with mock.patch.object(costume_doa3_physics, "parse_xpr", return_value=([], None, 0, range(6))), \
             mock.patch.object(costume_doa3_physics, "read_joints", return_value=[]), \
             mock.patch.object(costume_doa3_physics, "_transform_xpr_obj") as transform:
            costume_doa3_physics._shift_head_bone(bytearray(), cat, lift)
        self.assertCountEqual([call.args[1] for call in transform.call_args_list], [1, 2, 3])
        self.assertEqual(struct.unpack_from("<3f", cat, b + 0xF4), tuple(lift))

    def test_adapt_doa3_physics_reuses_root_mean_for_shared_p40_and_isolates_offset_errors(self):
        if costume_format.np is None:
            self.skipTest("numpy not installed")
        np = costume_format.np

        # Two kind-2 records sharing p40 (bone 0, root Y=0.15) with distinct p54 records (axis 1).
        rec0 = 24
        rec1 = rec0 + 0x60
        p40 = rec1 + 0x60
        p54_0 = p40 + 16
        p54_1 = p54_0 + 0x34
        sec_b = bytearray(p54_1 + 0x34)
        struct.pack_into("<II", sec_b, 0, 2, rec0)
        struct.pack_into("<II", sec_b, 8, 2, rec1)
        struct.pack_into("<I", sec_b, 16, 0xFF)
        for rec, p54 in ((rec0, p54_0), (rec1, p54_1)):
            sec_b[rec + 2] = 0
            sec_b[rec + 5] = 1
            sec_b[rec + 6] = 1
            sec_b[rec + 7] = 0xFF
            struct.pack_into("<I", sec_b, rec + 0x8, 0x100)
            struct.pack_into("<I", sec_b, rec + 0x40, p40)
            struct.pack_into("<I", sec_b, rec + 0x54, p54)
            struct.pack_into("<I2f", sec_b, p54, 1, 0.0, 0.0)
        struct.pack_into("<4f", sec_b, p40, 0.0, 0.15, 0.0, 1.0)
        at_b = 20
        out_cat = bytearray(struct.pack("<5I", 0x20, 20, at_b, at_b + len(sec_b), at_b + len(sec_b)) + bytes(sec_b))

        def move_pt(bone, xyz):
            arr = np.asarray(xyz, float).copy()
            pts = arr.reshape(-1, 3)
            if bone == 0:
                pts[:, 2] += (pts[:, 1] / 0.30) * 0.01
            return pts.reshape(arr.shape)

        costume_doa3_physics._adapt_doa3_physics(out_cat, move_pt)
        # Shared p40 shifted once (Z += 0.005); both p54 yaw centers shifted by Z = +0.005.
        self.assertAlmostEqual(struct.unpack_from("<3f", out_cat, at_b + p40)[2], 0.005, places=6)
        self.assertAlmostEqual(struct.unpack_from("<2f", out_cat, at_b + p54_0 + 4)[1], 0.005, places=6)
        self.assertAlmostEqual(struct.unpack_from("<2f", out_cat, at_b + p54_1 + 4)[1], 0.005, places=6)

        # _load_stock_offsets keeps valid hosts even if one host fails joint measurement.
        with tempfile.TemporaryDirectory() as tmp:
            hdd2 = Path(tmp) / "DOA2" / "datahdd2.afs"
            hdd2.parent.mkdir(parents=True)
            hdd2.write_bytes(b"AFS\0")

            def fake_load(_disc, hosts):
                h = hosts[0]
                if h == "bad":
                    raise ValueError("missing joints")
                return {h: b""}, {h: {1: np.zeros(3)}}

            with mock.patch.object(import_doa3_costumes, "load_stock_host_data", side_effect=fake_load):
                got = import_doa3_costumes._load_stock_offsets(tmp, ["bad", "ein"])
        self.assertEqual(list(got.keys()), ["ein"])

    @staticmethod
    def _kind5_cat(bone, first, last, payload):
        if len(payload) != last - first:
            raise ValueError("payload size must match kind-5 span")
        rec_off, at_b = 16, 20
        sec_b = bytearray(last)
        struct.pack_into("<II", sec_b, 0, 5, rec_off)
        struct.pack_into("<I", sec_b, 8, 0xFF)
        sec_b[rec_off] = bone
        struct.pack_into("<I", sec_b, rec_off + 0x1C, first)
        struct.pack_into("<I", sec_b, rec_off + 0x24, last)
        sec_b[first:last] = payload
        at_c = at_b + len(sec_b)
        return bytearray(struct.pack("<5I", 0x20, 20, at_b, at_c, at_c) + bytes(sec_b))

    @unittest.skipIf(costume_format.np is None, "numpy not installed")
    def test_kind5_physics_transforms_skip_misaligned_buffers(self):
        np = costume_format.np
        first = 56
        nodes = struct.pack("<4f4f", 0.0, 0.25, 0.5, 1.0, 999.0, 0.0, 0.0, 0.0)
        delta = np.array([0.5, -0.5, 1.0])

        moved = self._kind5_cat(2, first, first + 32, nodes)
        costume_doa3_physics._adapt_doa3_physics(moved, lambda _bone, xyz: np.asarray(xyz, float) + delta)
        self.assertEqual(struct.unpack_from("<3f", moved, 20 + first), (0.5, -0.25, 1.5))
        self.assertEqual(struct.unpack_from("<3f", moved, 20 + first + 16), (999.0, 0.0, 0.0))

        misaligned = self._kind5_cat(2, first, first + 19, nodes[:19])
        before = bytes(misaligned)
        costume_doa3_physics._adapt_doa3_physics(misaligned, lambda _bone, xyz: np.asarray(xyz, float) + delta)
        self.assertEqual(bytes(misaligned), before)

        head = self._kind5_cat(1, first, first + 32, nodes)
        costume_doa3_physics._shift_bone1_physics(head, delta)
        self.assertEqual(struct.unpack_from("<3f", head, 20 + first), (0.5, -0.25, 1.5))
        self.assertEqual(struct.unpack_from("<3f", head, 20 + first + 16), (999.0, 0.0, 0.0))

        head_bad = self._kind5_cat(1, first, first + 19, nodes[:19])
        before = bytes(head_bad)
        costume_doa3_physics._shift_bone1_physics(head_bad, delta)
        self.assertEqual(bytes(head_bad), before)


class BoosterLayoutTests(unittest.TestCase):
    def test_a_missing_package_is_no_failure_of_the_disc(self):
        with tempfile.TemporaryDirectory() as out, mock.patch.object(costume_format, "np", None), \
                contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(import_doa3_costumes.main(["--doa3", "doa3.iso", "--out", out]),
                             import_doa3_costumes.PACKAGES_EXIT)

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

    def test_afs_reader_rejects_out_of_bounds_fallback_name_pointer(self):
        # Craft an AFS with 1 entry whose offset exceeds archive size and main name pointer == 0.
        blob = bytearray(64)
        blob[0:4] = b"AFS\0"
        struct.pack_into("<I", blob, 4, 1)
        struct.pack_into("<II", blob, 8, 4096, 16)  # entry 0 offset > len(blob)
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / "bad.afs"
            p.write_bytes(bytes(blob))
            with self.assertRaisesRegex(ValueError, "exceeds archive size"):
                costume_format.AfsReader.open_file(p)

    def test_doa3_section_b_recovery_is_linear_on_long_unterminated_region(self):
        # 64 KiB of valid-looking (kind=1, off=16) records with no 0xFF terminator.
        c = 0x10100
        body = bytearray(c + 16)
        struct.pack_into("<3I", body, 0x14, 0, 0, 0x14)
        body[0x14 + 0x14] = 0xFF
        body[0x14 + 0x18] = 0xFF
        for off in range(0x80, c - 8, 8):
            struct.pack_into("<II", body, off, 1, 16)
        # Must complete linearly (counting u32 reads) and fall back to exact start 0x80.
        orig_u32 = costume_format.u32
        reads = 0

        def counted_u32(data, offset):
            nonlocal reads
            reads += 1
            return orig_u32(data, offset)

        with mock.patch.object(costume_format, "u32", side_effect=counted_u32):
            res = costume_format._doa3_section_b(bytes(body), c)
        self.assertEqual(res, 0x80)
        records = (c - 0x80) // 8
        self.assertLessEqual(reads, 6 * records + 64)

    def test_allocate_primary_slot_reuses_gaps_when_max_slot_is_last(self):
        last = costume_format.MAX_EXTRA_SLOTS - 1
        with tempfile.TemporaryDirectory() as tmp:
            mods = Path(tmp)
            p = mods / "manual" / "costumes" / "05" / f"{last:02d}.xpr"
            p.parent.mkdir(parents=True)
            p.write_bytes(b"XPR0")
            next_s = costume_format.next_slots_in(mods)
            occ = costume_format.occupied_slots_in(mods)
            self.assertEqual(next_s, {5: last + 1})
            self.assertEqual(costume_format.allocate_primary_slot(next_s, occ, 5), 0)
            self.assertEqual(costume_format.allocate_primary_slot(next_s, occ, 5), 1)

    def test_plan_booster_and_import_pairs_enforce_shared_pair_budget(self):
        limit = costume_format.MAX_EXTRA_SLOTS
        # One pair below the limit (primaries + 00_1); baya0 + baya1 needs 2 -> ValueError.
        with self.assertRaisesRegex(ValueError, f"{limit} extra costume pairs"):
            import_doa3_costumes.plan_booster_layout(
                ["baya0", "baya1"],
                existing_next_slots={8: limit - 2},
                existing_occupied_slots={8: set(range(limit - 2))},
                existing_pair_counts={8: limit - 1},
            )

        with tempfile.TemporaryDirectory() as tmp:
            mods = Path(tmp) / "mods"
            # limit - 1 primaries + 1 color variant (00_1) = limit existing pairs for Kasumi (05).
            for slot in range(limit - 1):
                p = mods / "full" / "costumes" / "05" / f"{slot:02d}.xpr"
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_bytes(b"XPR0")
                p.with_suffix(".cat").write_bytes(b"CAT0")
            v = mods / "full" / "costumes" / "05" / "00_1.xpr"
            v.write_bytes(b"XPR0")
            v.with_suffix(".cat").write_bytes(b"CAT0")
            pairs = [("kas05", "kas", b"sx", b"sc")]
            with mock.patch.object(import_doa3_costumes, "require_numpy"), \
                 mock.patch.object(import_doa3_costumes, "load_stock_templates", return_value={"kas": (b"tx", b"tc")}), \
                 mock.patch.object(import_doa3_costumes, "run_parallel", return_value=[("kas05", b"OUTX", b"OUTC", None)]):
                rc = import_doa3_costumes.import_pairs(pairs, "extra", tmp, mods, jobs=1)
            self.assertEqual(rc, 1)
            self.assertFalse((mods / "extra").exists())

    @unittest.skipIf(costume_format.np is None, "numpy not installed")
    def test_face_set_masks_extra_brow_vertices_when_matching_blink(self):
        np = costume_format.np
        # 4 eyelid vertices matching template tpos[0], 1 authored outer-lid vertex (> tol away)
        # that moves with blink, plus 6 distant eyebrow vertices (> tol away) that stay stationary
        # during blink (deltas[0]) and move during brow furrow (deltas[1]).
        lid_rest = np.array([
            [0.010, 0.000, 0.0],
            [0.020, 0.000, 0.0],
            [0.030, 0.000, 0.0],
            [0.040, 0.000, 0.0],
        ], dtype=np.float32)
        outer_lid_rest = np.array([
            [0.045, 0.004, 0.0],
        ], dtype=np.float32)
        brow_rest = np.array([
            [0.010, 0.012, 0.0],
            [0.016, 0.012, 0.0],
            [0.022, 0.012, 0.0],
            [0.028, 0.012, 0.0],
            [0.034, 0.012, 0.0],
            [0.040, 0.012, 0.0],
        ], dtype=np.float32)
        rest = np.vstack([lid_rest, outer_lid_rest, brow_rest])
        verts = np.zeros((len(rest), 8), dtype=np.float32)
        verts[:, 0:3] = rest

        blink_delta = np.zeros_like(rest)
        blink_delta[:5, 1] = -0.020
        furrow_delta = np.zeros_like(rest)
        furrow_delta[5:, 1] = -0.015

        # Template blink has a distinct magnitude (-0.014 vs authored -0.020) so template
        # fallback cannot accidentally satisfy assertions meant to prove authored deltas[0] won.
        template_blink = np.zeros_like(lid_rest)
        template_blink[:, 1] = -0.014
        tpos = [
            lid_rest.copy(),
            lid_rest + template_blink,
        ]
        groups = [[i] for i in range(len(rest))]
        ch = [
            np.round(rest * 32768.0).astype(np.int32),
            np.round(blink_delta * 32768.0).astype(np.int32),
            np.round(furrow_delta * 32768.0).astype(np.int32),
        ]
        vi, pos = costume_doa3.face_set(tpos, (groups, ch), verts, np.eye(3))
        # Blink must select authored deltas[0] (all 5 eyelid vertices move by -0.020, brows stay put).
        self.assertEqual(vi.tolist(), [0, 1, 2, 3, 4])
        self.assertTrue(np.allclose(pos[1] - pos[0], blink_delta[:5], atol=1e-4))

    @unittest.skipIf(costume_format.np is None, "numpy not installed")
    def test_face_set_blink_fallback_transfers_template_only_within_tol(self):
        np = costume_format.np
        lid_rest = np.array([
            [0.010, 0.000, 0.0],
            [0.020, 0.000, 0.0],
            [0.030, 0.000, 0.0],
            [0.040, 0.000, 0.0],
        ], dtype=np.float32)
        brow_rest = np.array([
            [0.010, 0.012, 0.0],
            [0.020, 0.012, 0.0],
            [0.030, 0.012, 0.0],
            [0.040, 0.012, 0.0],
        ], dtype=np.float32)
        rest = np.vstack([lid_rest, brow_rest])
        verts = np.zeros((len(rest), 8), dtype=np.float32)
        verts[:, 0:3] = rest

        # Only a brow-furrow delta exists; no authored blink matches template_blink (cos == 0 < 0.9).
        furrow_delta = np.zeros_like(rest)
        furrow_delta[4:, 1] = -0.015
        template_blink = np.zeros_like(lid_rest)
        template_blink[:, 1] = -0.014
        tpos = [
            lid_rest.copy(),
            lid_rest + template_blink,
        ]
        groups = [[i] for i in range(len(rest))]
        ch = [
            np.round(rest * 32768.0).astype(np.int32),
            np.round(furrow_delta * 32768.0).astype(np.int32),
        ]
        vi, pos = costume_doa3.face_set(tpos, (groups, ch), verts, np.eye(3))
        self.assertEqual(vi.tolist(), [0, 1, 2, 3])
        self.assertTrue(np.allclose(pos[1] - pos[0], template_blink, atol=1e-4))

    def test_shift_head_bone_translates_shared_apv_payload_only_once(self):
        if costume_format.np is None:
            self.skipTest("numpy not installed")
        np = costume_format.np
        # Build a minimal CAT with Section A draw list (tag 1: bone 1 -> obj 0),
        # empty Section B, Section C APV where head mesh 0 has 3 shapes sharing the
        # exact same rest payload AND non-head mesh 1 also shares that payload,
        # and empty Section D.
        sec_a = bytearray(32)
        struct.pack_into("<II", sec_a, 0, 16, 1)  # tag 1 at +16
        sec_a[16:20] = bytes([1, 1, 0, 0])  # draw bone 1 -> obj 0, terminator 0
        sec_b = struct.pack("<I", 0xFF)
        shared = np.array([[1.0, 2.0, 3.0], [4.0, 5.0, 6.0]], dtype=np.float32)
        apv = costume_format.pack_apv_section([
            (0, np.array([0, 1]), [shared, shared, shared], np.zeros(0, int), []),
            (1, np.array([0, 1]), [shared, shared], np.zeros(0, int), []),
        ])
        apv += bytes(-len(apv) % 4)
        at_b = 20 + len(sec_a)
        at_c = at_b + len(sec_b)
        at_d = at_c + len(apv)
        cat = bytearray(struct.pack("<5I", 0x20, 20, at_b, at_c, at_d) + sec_a + sec_b + apv + struct.pack("<I", 0))

        lift = np.array([0.0, 0.5, -0.25], dtype=np.float64)
        with mock.patch.object(costume_doa3_physics, "parse_xpr", return_value=([], None, 0, [])), \
             mock.patch.object(costume_doa3_physics, "read_joints", return_value=[]):
            costume_doa3_physics._shift_head_bone(bytearray(), cat, lift)

        parsed = costume_format.apv_sets(bytes(cat))
        head_ps = parsed[0][3]
        other_ps = parsed[1][3]
        expected_head = shared + lift.astype(np.float32)
        for s in head_ps:
            self.assertTrue(np.allclose(s, expected_head), f"expected {expected_head}, got {s}")
        for s in other_ps:
            self.assertTrue(np.allclose(s, shared), f"non-head payload mutated: {s}")

    def test_import_pairs_preserves_unowned_files_unselected_stems_and_old_pair_on_error(self):
        with tempfile.TemporaryDirectory() as tmp:
            mods = Path(tmp) / "mods"
            # Pre-existing unrelated file inside mods/pack must never be deleted.
            unrelated = mods / "pack" / "DOA2" / "intro.sfd"
            unrelated.parent.mkdir(parents=True)
            unrelated.write_bytes(b"MOVIE")

            # Initial full import of kas05 + kas06.
            pairs2 = [("kas05", "kas", b"x5", b"c5"), ("kas06", "kas", b"x6", b"c6")]
            with mock.patch.object(import_doa3_costumes, "require_numpy"), \
                 mock.patch.object(import_doa3_costumes, "load_stock_templates", return_value={"kas": (b"tx", b"tc")}), \
                 mock.patch.object(import_doa3_costumes, "run_parallel", return_value=[
                     ("kas05", b"X5_V1", b"C5_V1", None),
                     ("kas06", b"X6_V1", b"C6_V1", None),
                 ]):
                rc = import_doa3_costumes.import_pairs(pairs2, "pack", tmp, mods, jobs=1)
            self.assertEqual(rc, 0)
            self.assertEqual(unrelated.read_bytes(), b"MOVIE")
            self.assertEqual((mods / "pack" / "costumes" / "05" / "00.xpr").read_bytes(), b"X5_V1")
            self.assertEqual((mods / "pack" / "costumes" / "05" / "01.xpr").read_bytes(), b"X6_V1")

            # Filtered (--only kas05) update must update kas05 in-place and keep kas06 + intro.sfd!
            with mock.patch.object(import_doa3_costumes, "require_numpy"), \
                 mock.patch.object(import_doa3_costumes, "load_stock_templates", return_value={"kas": (b"tx", b"tc")}), \
                 mock.patch.object(import_doa3_costumes, "run_parallel", return_value=[
                     ("kas05", b"X5_V2", b"C5_V2", None),
                 ]):
                rc = import_doa3_costumes.import_pairs([pairs2[0]], "pack", tmp, mods, jobs=1, partial=True)
            self.assertEqual(rc, 0)
            self.assertEqual(unrelated.read_bytes(), b"MOVIE")
            self.assertEqual((mods / "pack" / "costumes" / "05" / "00.xpr").read_bytes(), b"X5_V2")
            self.assertEqual((mods / "pack" / "costumes" / "05" / "01.xpr").read_bytes(), b"X6_V1")

            # Mid-write OSError during staged publish must preserve the old matching V2 pair.
            orig_write = costume_format.write_if_changed

            def fail_cat(path, data):
                if Path(path).suffix == ".cat":
                    raise OSError("disk full")
                return orig_write(path, data)

            with mock.patch.object(costume_format, "write_if_changed", side_effect=fail_cat):
                with self.assertRaises(OSError):
                    costume_format.publish_mod_files(
                        mods, "pack",
                        {Path("costumes/05/00.xpr"): b"X5_V3", Path("costumes/05/00.cat"): b"C5_V3"},
                    )
            self.assertEqual((mods / "pack" / "costumes" / "05" / "00.xpr").read_bytes(), b"X5_V2")
            self.assertEqual((mods / "pack" / "costumes" / "05" / "00.cat").read_bytes(), b"C5_V2")

            # Overlapping --folder and output mod dir must be rejected before modifying anything.
            with self.assertRaisesRegex(ValueError, "overlaps"):
                import_doa3_costumes._reject_path_overlap(mods / "pack", mods / "pack")

    def test_import_booster_pulls_missing_primary_preserves_slot_and_blocks_orphan(self):
        with tempfile.TemporaryDirectory() as tmp:
            disc = Path(tmp) / "disc"
            (disc / "DOA2").mkdir(parents=True)
            (disc / "DOA2" / "datadvd.afs").write_bytes(
                _make_afs([
                    ("baya0.xpr", b"X0"), ("baya0.cat", b"C0"),
                    ("baya1.xpr", b"X1"), ("baya1.cat", b"C1"),
                ])
            )
            mods = Path(tmp) / "mods"
            seen = []

            def fake_parallel(_fn, tasks, _jobs):
                seen.extend(t[0] for t in tasks)
                return [(t[0], b"OUTX", b"OUTC", None) for t in tasks]

            # Clean install with --only baya1 must auto-include primary doa3-baya0.
            with mock.patch.object(import_doa3_costumes, "require_numpy"), \
                 mock.patch.object(import_doa3_costumes, "load_stock_templates", return_value={"leo": (b"tx", b"tc")}), \
                 mock.patch.object(import_doa3_costumes, "run_parallel", side_effect=fake_parallel):
                rc = import_doa3_costumes.import_booster(disc, mods, only=["baya1"], jobs=1)
            self.assertEqual(rc, 0)
            self.assertEqual(seen, ["doa3-baya0", "doa3-baya1"])
            self.assertTrue((mods / "doa3-baya0" / "costumes" / "08" / "00.xpr").is_file())
            self.assertTrue((mods / "doa3-baya1" / "costumes" / "08" / "00_1.xpr").is_file())

            # Add another mod at 08/01, then --only baya0 must keep doa3-baya0 at 08/00 so baya1 stays bound!
            other = mods / "other" / "costumes" / "08" / "01.xpr"
            other.parent.mkdir(parents=True)
            other.write_bytes(b"OTHER")
            with mock.patch.object(import_doa3_costumes, "require_numpy"), \
                 mock.patch.object(import_doa3_costumes, "load_stock_templates", return_value={"leo": (b"tx", b"tc")}), \
                 mock.patch.object(import_doa3_costumes, "run_parallel", return_value=[("doa3-baya0", b"NEWX", b"NEWC", None)]):
                rc = import_doa3_costumes.import_booster(disc, mods, only=["baya0"], jobs=1)
            self.assertEqual(rc, 0)
            self.assertEqual((mods / "doa3-baya0" / "costumes" / "08" / "00.xpr").read_bytes(), b"NEWX")
            self.assertFalse((mods / "doa3-baya0" / "costumes" / "08" / "02.xpr").exists())

            # Fresh dir where doa3-baya0 fails conversion must NOT publish orphaned doa3-baya1.
            mods2 = Path(tmp) / "mods2"
            with mock.patch.object(import_doa3_costumes, "require_numpy"), \
                 mock.patch.object(import_doa3_costumes, "load_stock_templates", return_value={"leo": (b"tx", b"tc")}), \
                 mock.patch.object(import_doa3_costumes, "run_parallel", return_value=[
                     ("doa3-baya0", None, None, "primary boom"),
                     ("doa3-baya1", b"OUTX", b"OUTC", None),
                 ]):
                rc = import_doa3_costumes.import_booster(disc, mods2, jobs=1)
            self.assertEqual(rc, 1)
            self.assertFalse((mods2 / "doa3-baya1").exists())

    def test_publish_mod_files_recovers_on_keyboard_interrupt_and_keeps_unrestored_backup(self):
        with tempfile.TemporaryDirectory() as tmp:
            mods = Path(tmp) / "mods"
            rel_x = Path("costumes/05/00.xpr")
            rel_c = Path("costumes/05/00.cat")
            costume_format.publish_mod_files(mods, "pack", {rel_x: b"OLD_X", rel_c: b"OLD_C"})

            # KeyboardInterrupt mid-swap must restore BOTH original files and re-raise.
            real_replace = costume_format.os.replace
            calls = [0]

            def interrupt_on_fourth(src, dst):
                calls[0] += 1
                if calls[0] == 4:
                    raise KeyboardInterrupt("ctrl-c")
                return real_replace(src, dst)

            with mock.patch.object(costume_format.os, "replace", side_effect=interrupt_on_fourth):
                with self.assertRaises(KeyboardInterrupt):
                    costume_format.publish_mod_files(mods, "pack", {rel_x: b"NEW_X", rel_c: b"NEW_C"})
            self.assertEqual((mods / "pack" / rel_x).read_bytes(), b"OLD_X")
            self.assertEqual((mods / "pack" / rel_c).read_bytes(), b"OLD_C")

            # If restore ALSO fails, backup_dir must be retained on disk for recovery.
            calls[0] = 0

            def fail_swap_and_restore(src, dst):
                calls[0] += 1
                if calls[0] >= 3:
                    raise OSError("io error")
                return real_replace(src, dst)

            with mock.patch.object(costume_format.os, "replace", side_effect=fail_swap_and_restore):
                with self.assertRaises(OSError):
                    costume_format.publish_mod_files(mods, "pack", {rel_x: b"NEW_X", rel_c: b"NEW_C"})
            backups = [p for p in mods.iterdir() if p.name.startswith(".backup-pack-")]
            self.assertEqual(len(backups), 1)
            self.assertEqual((backups[0] / rel_x).read_bytes(), b"OLD_X")

    def test_import_pairs_reserves_reused_slots_before_new_stems_and_rejects_dupes(self):
        with tempfile.TemporaryDirectory() as tmp:
            mods = Path(tmp) / "mods"
            # Install kas06 first so it owns 05/00.
            with mock.patch.object(import_doa3_costumes, "require_numpy"), \
                 mock.patch.object(import_doa3_costumes, "load_stock_templates", return_value={"kas": (b"tx", b"tc")}), \
                 mock.patch.object(import_doa3_costumes, "run_parallel", return_value=[("kas06", b"X6_V1", b"C6_V1", None)]):
                rc = import_doa3_costumes.import_pairs([("kas06", "kas", b"x6", b"c6")], "pack", tmp, mods, jobs=1)
            self.assertEqual(rc, 0)
            self.assertEqual((mods / "pack" / "costumes" / "05" / "00.xpr").read_bytes(), b"X6_V1")

            # Filtered --only kas05 kas06 (sorted: kas05 before kas06) must keep kas06 at 05/00 and give kas05 05/01.
            pairs = [("kas05", "kas", b"x5", b"c5"), ("kas06", "kas", b"x6", b"c6")]
            with mock.patch.object(import_doa3_costumes, "require_numpy"), \
                 mock.patch.object(import_doa3_costumes, "load_stock_templates", return_value={"kas": (b"tx", b"tc")}), \
                 mock.patch.object(import_doa3_costumes, "run_parallel", return_value=[
                     ("kas05", b"X5_V2", b"C5_V2", None),
                     ("kas06", b"X6_V2", b"C6_V2", None),
                 ]):
                rc = import_doa3_costumes.import_pairs(pairs, "pack", tmp, mods, jobs=1, partial=True)
            self.assertEqual(rc, 0)
            self.assertEqual((mods / "pack" / "costumes" / "05" / "00.xpr").read_bytes(), b"X6_V2")
            self.assertEqual((mods / "pack" / "costumes" / "05" / "01.xpr").read_bytes(), b"X5_V2")

            # Duplicate stems across subdirectories must be rejected upfront.
            src = Path(tmp) / "src"
            for sub in ("a", "b"):
                p = src / sub / "kas05.xpr"
                p.parent.mkdir(parents=True)
                p.write_bytes(b"X")
                p.with_suffix(".cat").write_bytes(b"C")
            with self.assertRaisesRegex(ValueError, "duplicate costume stem"):
                import_doa3_costumes.collect_folder_pairs(src)

    def test_collider_list_ignores_partial_tail(self):
        self.assertEqual(list(costume_doa3_physics._iter_collider_offsets(bytes(28 + 27), [0])), [0])

    @unittest.skipIf(costume_format.np is None, "numpy not installed")
    def test_short_or_invalid_kind5_records_are_skipped(self):
        header = struct.pack("<5I", 0, 0, 20, 0, 0)
        for size, first, last in [(1, 0, 0), (64, 56, 48), (64, 64, 96), (64, 56, 75)]:
            with self.subTest(size=size, first=first, last=last):
                section = bytearray(struct.pack("<4I", 5, 16, 0xff, 0) + bytes(size))
                section[16] = 1
                if size >= 0x28:
                    struct.pack_into("<I4xI", section, 16 + 0x1c, first, last)
                turned = {1: -costume_format.np.eye(3)}
                self.assertEqual(costume_doa3_physics.convert_physics(header + section, turned), section)

    @unittest.skipIf(costume_format.np is None, "numpy not installed")
    def test_kind5_rotates_normal_bias_with_its_nodes(self):
        np = costume_format.np
        # Record at 16, one node row at 64, chain header at 80 and one bias row at 92.
        section = bytearray(struct.pack("<4I", 5, 16, 0xFF, 0) + bytes(100))
        section[16] = 6
        struct.pack_into("<I4x2I", section, 16 + 0x1C, 64, 80, 80)
        struct.pack_into("<4f", section, 64, 1.0, 2.0, 3.0, 0.0)
        struct.pack_into("<3I", section, 80, 1, 0, 92)
        struct.pack_into("<HH3fI", section, 92, 0, 0, 4.0, 5.0, 6.0, 0)
        struct.pack_into("<H", section, 112, 0xFFFF)
        turn = np.array([[0.0, -1.0, 0.0], [1.0, 0.0, 0.0], [0.0, 0.0, 1.0]])
        out = costume_doa3_physics.convert_physics(struct.pack("<5I", 0, 0, 20, 0, 0) + section, {6: turn})
        self.assertEqual(struct.unpack_from("<3f", out, 64), (-2.0, 1.0, 3.0))
        self.assertEqual(struct.unpack_from("<3f", out, 96), (-5.0, 4.0, 6.0))

    def test_weightless_parts_get_land_gravity(self):
        def strand(bone, gravity, scale, axis=0.0):
            return struct.pack("<4B16f", 7, bone, 0, 1, 0.016, gravity, 0.4, 0.8, 1.0, 2.0, 3.0, 0,
                               0, axis, 0, 0, scale, 0.1, 0.7, 0.04)

        def item(throw, gravity):
            return struct.pack("<4B6f", 1, 3, 0, 40, 1.0, throw, gravity, 0.35, 0.075, 0.035) + bytes(24)

        def cat(*records):
            table, body = b"", b""
            for kind, record in records:
                table += struct.pack("<2I", kind, 8 * len(records) + 8 + len(body))
                body += record
            return struct.pack("<5I", 0x20, 0, 20, 0, 0) + table + struct.pack("<2I", 0xFF, 0) + body

        hair, land = strand(1, 0.007, 0.4, axis=-0.03), costume_doa3_physics.ITEM_GRAVITY
        tie = bytearray(strand(2, 0.0, 0.0))
        tie[8:0x14], tie[0x34:0x44] = costume_doa3_physics.TIE_FORCES, costume_doa3_physics.TIE_LIMITS
        blade, empty = strand(3, 0.0, 0.7), item(0.0, 0.0)
        out = costume_doa3_physics.add_land_gravity(
            cat((1, strand(1, 0.0, 0.0)), (1, strand(2, 0.0, 0.0)), (1, blade), (0, empty), (0, item(0.3, 0.0))),
            cat((1, hair)))
        self.assertEqual(out, cat((1, hair), (1, bytes(tie)), (1, blade), (0, empty), (0, item(0.3, land))))
        self.assertEqual(costume_doa3_physics.add_land_gravity(out, cat((1, blade))), out)

    def test_strand_that_bends_a_knock_off_item_is_dropped(self):
        def cat(*table):
            strands = b"".join(struct.pack("<4B2f", 3, 3, 0, 3, 0.096, 0.01) + bytes(0x40) + struct.pack("<I2h", at + 0x50, -2, obj)
                               for at, obj in ((0x40, 14), (0x94, 15)))
            item = struct.pack("<4B6f", 1, 3, 0, 40, 1.0, 0.3, 0.0023, 0.35, 0.075, 0.035) + bytes(22) + struct.pack("<H", 14)
            physics = struct.pack("<8I", *table).ljust(0x40, b"\0") + strands + item
            return struct.pack("<5I", 0x20, 0, 20, 0, 0) + physics

        blade, other, item, end = (1, 0x40), (1, 0x94), (0, 0xE8), (0xFF, 0)
        for table, kept in (
            ((*blade, *other, *item, *end), (*other, *item, *end, *end)),
            # Alternates of the row before them: a dropped one, and one whose first row is dropped.
            ((*other, 0xFE, 0x40, *item, *end), (*other, *item, *end, *end)),
            ((*blade, 0xFE, 0x94, *item, *end), (*other, *item, *end, *end)),
        ):
            self.assertEqual(costume_doa3_physics.add_land_gravity(cat(*table), cat(*end * 4)), cat(*kept))

    def test_folder_pairs_match_mixed_case_within_one_directory(self):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp)
            (src / "KAS05.XPR").write_bytes(b"x")
            (src / "kas05.CaT").write_bytes(b"c")
            (src / "KAS06.XPR").write_bytes(b"other")
            (src / "nested").mkdir()
            (src / "nested" / "KAS06.CAT").write_bytes(b"unrelated")
            self.assertEqual(import_doa3_costumes.collect_folder_pairs(src), [("kas05", "kas", b"x", b"c")])

    def test_import_booster_filters_before_capacity_and_protects_manifestless_and_full_refresh(self):
        with tempfile.TemporaryDirectory() as tmp:
            disc = Path(tmp) / "disc"
            (disc / "DOA2").mkdir(parents=True)
            (disc / "DOA2" / "datadvd.afs").write_bytes(
                _make_afs([
                    ("ayaa0.xpr", b"XA"), ("ayaa0.cat", b"CA"),
                    ("baya0.xpr", b"X0"), ("baya0.cat", b"C0"),
                    ("baya1.xpr", b"X1"), ("baya1.cat", b"C1"),
                ])
            )
            mods = Path(tmp) / "mods"
            # Fill Leon (08) to the pair limit; --only ayaa0 (Ayane 13) must still succeed!
            for s in range(costume_format.MAX_EXTRA_SLOTS):
                p = mods / "full-leo" / "costumes" / "08" / f"{s:02d}.xpr"
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_bytes(b"X")
                p.with_suffix(".cat").write_bytes(b"C")
            with mock.patch.object(import_doa3_costumes, "require_numpy"), \
                 mock.patch.object(import_doa3_costumes, "load_stock_templates", return_value={"aya": (b"tx", b"tc")}), \
                 mock.patch.object(import_doa3_costumes, "run_parallel", return_value=[("doa3-ayaa0", b"OA", b"OC", None)]):
                rc = import_doa3_costumes.import_booster(disc, mods, only=["ayaa0"], jobs=1)
            self.assertEqual(rc, 0)
            self.assertEqual((mods / "doa3-ayaa0" / "costumes" / "13" / "s03_0.xpr").read_bytes(), b"OA")

            # Manifestless manual folder doa3-baya0/costumes/08/00 must stay counted and not overwritten!
            mods2 = Path(tmp) / "mods2"
            manual = mods2 / "doa3-baya0" / "costumes" / "08" / "00.xpr"
            manual.parent.mkdir(parents=True)
            manual.write_bytes(b"MANUAL_X")
            manual.with_suffix(".cat").write_bytes(b"MANUAL_C")
            with mock.patch.object(import_doa3_costumes, "require_numpy"), \
                 mock.patch.object(import_doa3_costumes, "load_stock_templates", return_value={"leo": (b"tx", b"tc")}), \
                 mock.patch.object(import_doa3_costumes, "run_parallel", return_value=[("doa3-baya0", b"NEW_X", b"NEW_C", None)]):
                rc = import_doa3_costumes.import_booster(disc, mods2, only=["baya0"], jobs=1)
            self.assertEqual(rc, 0)
            # Manual 08/00 stayed intact; importer wrote into free slot 08/01 instead of clobbering 08/00!
            self.assertEqual(manual.read_bytes(), b"MANUAL_X")
            self.assertEqual((mods2 / "doa3-baya0" / "costumes" / "08" / "01.xpr").read_bytes(), b"NEW_X")

            # Full refresh preserves doa3-baya0 at 08/00 when another mod is at 08/01 and baya1 fails.
            mods3 = Path(tmp) / "mods3"
            with mock.patch.object(import_doa3_costumes, "require_numpy"), \
                 mock.patch.object(import_doa3_costumes, "load_stock_templates", return_value={"aya": (b"tx", b"tc"), "leo": (b"tx", b"tc")}), \
                 mock.patch.object(import_doa3_costumes, "run_parallel", side_effect=lambda _f, ts, _j: [(t[0], b"V1X", b"V1C", None) for t in ts]):
                rc = import_doa3_costumes.import_booster(disc, mods3, jobs=1)
            self.assertEqual(rc, 0)
            other = mods3 / "other" / "costumes" / "08" / "01.xpr"
            other.parent.mkdir(parents=True)
            other.write_bytes(b"OX")
            other.with_suffix(".cat").write_bytes(b"OC")
            with mock.patch.object(import_doa3_costumes, "require_numpy"), \
                 mock.patch.object(import_doa3_costumes, "load_stock_templates", return_value={"aya": (b"tx", b"tc"), "leo": (b"tx", b"tc")}), \
                 mock.patch.object(import_doa3_costumes, "run_parallel", return_value=[
                     ("doa3-ayaa0", b"V2X", b"V2C", None),
                     ("doa3-baya0", b"V2X", b"V2C", None),
                     ("doa3-baya1", None, None, "variant boom"),
                 ]):
                rc = import_doa3_costumes.import_booster(disc, mods3, jobs=1)
            self.assertEqual(rc, 1)
            self.assertEqual((mods3 / "doa3-baya0" / "costumes" / "08" / "00.xpr").read_bytes(), b"V2X")
            self.assertEqual((mods3 / "doa3-baya1" / "costumes" / "08" / "00_1.xpr").read_bytes(), b"V1X")

    def test_default_booster_refresh_keeps_opted_in_duplicates(self):
        with tempfile.TemporaryDirectory() as tmp:
            disc = Path(tmp) / "disc"
            (disc / "DOA2").mkdir(parents=True)
            stems = ("ayaa0", "kasa0", "kora0")
            (disc / "DOA2" / "datadvd.afs").write_bytes(
                _make_afs([(f"{s}.{ext}", b"D") for s in stems for ext in ("xpr", "cat")])
            )
            mods = Path(tmp) / "mods"

            def files():
                return {p.relative_to(mods).as_posix() for p in mods.rglob("*") if p.is_file()}

            with mock.patch.object(import_doa3_costumes, "require_numpy"), \
                 mock.patch.object(import_doa3_costumes, "load_stock_templates",
                                   return_value=dict.fromkeys(("aya", "kas", "kor"), (b"tx", b"tc"))), \
                 mock.patch.object(import_doa3_costumes, "run_parallel",
                                   side_effect=lambda _f, ts, _j: [(t[0], b"X", b"C", None) for t in ts]):
                self.assertEqual(
                    import_doa3_costumes.import_booster(disc, mods, jobs=1, include_duplicates=True), 0)
                before = files()
                self.assertIn("doa3-kasa0/costumes/05/s05_1.xpr", before)
                self.assertTrue(any(f.startswith("doa3-kora0/") for f in before))
                self.assertEqual(import_doa3_costumes.import_booster(disc, mods, jobs=1), 0)
                self.assertEqual(files(), before)
                # A broken duplicate is cleaned up instead of failing the install check forever.
                (mods / "doa3-kasa0/costumes/05/s05_1.cat").unlink()
                self.assertEqual(import_doa3_costumes.import_booster(disc, mods, jobs=1), 0)
            self.assertEqual(files(), {f for f in before if not f.startswith("doa3-kasa0/")})

    def test_split_mod_pair_count_non_leon_leo03_manifest_primary_and_interrupt_during_restore(self):
        with tempfile.TemporaryDirectory() as tmp:
            mods = Path(tmp) / "mods"
            # Split-mod complete pair (XPR in mod_a, CAT in mod_b) counts toward extra_pair_counts_in.
            ax = mods / "mod_a" / "costumes" / "05" / "00.xpr"
            ax.parent.mkdir(parents=True)
            ax.write_bytes(b"X")
            bc = mods / "mod_b" / "costumes" / "05" / "00.cat"
            bc.parent.mkdir(parents=True)
            bc.write_bytes(b"C")
            self.assertEqual(costume_format.extra_pair_counts_in(mods), {5: 1})

            # KeyboardInterrupt DURING restore must keep backup_dir with unrestored originals.
            rel_x = Path("costumes/05/00.xpr")
            rel_c = Path("costumes/05/00.cat")
            costume_format.publish_mod_files(mods, "pack", {rel_x: b"OLD_X", rel_c: b"OLD_C"})
            real_replace = costume_format.os.replace
            calls = [0]

            def fail_then_interrupt_restore(src, dst):
                calls[0] += 1
                if calls[0] == 3:
                    raise OSError("swap failed")
                if calls[0] == 4:
                    raise KeyboardInterrupt("ctrl-c during restore")
                return real_replace(src, dst)

            with mock.patch.object(costume_format.os, "replace", side_effect=fail_then_interrupt_restore):
                with self.assertRaises(KeyboardInterrupt):
                    costume_format.publish_mod_files(mods, "pack", {rel_x: b"NEW_X", rel_c: b"NEW_C"})
            backups = [p for p in mods.iterdir() if p.name.startswith(".backup-pack-")]
            self.assertEqual(len(backups), 1)
            self.assertTrue((backups[0] / rel_x).is_file() or (backups[0] / rel_c).is_file())

            # Non-Leon mod named leo03 (Kasumi char 05) must NOT trigger DOA4 leo03 rule.
            planned = import_doa3_costumes.plan_booster_layout(
                ["baya0", "baya1"],
                existing_mod_slots={"leo03": (5, 0)},
            )
            by_name = {mod: (host, rel.as_posix()) for mod, host, rel, _raw in planned}
            self.assertEqual(by_name["doa3-baya0"], ("leo", "costumes/08/00"))
            self.assertEqual(by_name["doa3-baya1"], ("leo", "costumes/08/00_1"))

            # When doa3-baya0 has a manual 08/00 AND manifest-owned 08/01, --only baya1 binds to 08/01_1.
            disc = Path(tmp) / "disc"
            (disc / "DOA2").mkdir(parents=True)
            (disc / "DOA2" / "datadvd.afs").write_bytes(
                _make_afs([
                    ("baya0.xpr", b"X0"), ("baya0.cat", b"C0"),
                    ("baya1.xpr", b"X1"), ("baya1.cat", b"C1"),
                ])
            )
            mods2 = Path(tmp) / "mods2"
            manual = mods2 / "doa3-baya0" / "costumes" / "08" / "00.xpr"
            manual.parent.mkdir(parents=True)
            manual.write_bytes(b"MAN_X")
            manual.with_suffix(".cat").write_bytes(b"MAN_C")
            with mock.patch.object(import_doa3_costumes, "require_numpy"), \
                 mock.patch.object(import_doa3_costumes, "load_stock_templates", return_value={"leo": (b"tx", b"tc")}), \
                 mock.patch.object(import_doa3_costumes, "run_parallel", return_value=[("doa3-baya0", b"B0X", b"B0C", None)]):
                self.assertEqual(import_doa3_costumes.import_booster(disc, mods2, only=["baya0"], jobs=1), 0)
            with mock.patch.object(import_doa3_costumes, "require_numpy"), \
                 mock.patch.object(import_doa3_costumes, "load_stock_templates", return_value={"leo": (b"tx", b"tc")}), \
                 mock.patch.object(import_doa3_costumes, "run_parallel", return_value=[("doa3-baya1", b"B1X", b"B1C", None)]):
                self.assertEqual(import_doa3_costumes.import_booster(disc, mods2, only=["baya1"], jobs=1), 0)
            self.assertEqual(manual.read_bytes(), b"MAN_X")
            self.assertEqual((mods2 / "doa3-baya1" / "costumes" / "08" / "01_1.xpr").read_bytes(), b"B1X")

    def test_afs_corrupt_names_truncated_headers_compact_bounds_and_discoverable_budget(self):
        # Corrupt AFS name-table offset beyond EOF raises ValueError instead of empty import.
        bad_afs = bytearray(struct.pack("<4sI", b"AFS\0", 1))
        bad_afs += struct.pack("<II", 0x20, 4)
        bad_afs += struct.pack("<II", 0x9999, 48)
        bad_afs += b"\0" * 16
        with self.assertRaisesRegex(ValueError, "name table"):
            costume_format.AfsReader(io.BytesIO(bad_afs), 0, len(bad_afs))

        # Truncated DOA2U XPR/CAT raise ValueError rather than struct.error.
        with self.assertRaisesRegex(ValueError, "truncated DOA2U XPR"):
            costume_format.decrypt_doa2u_xpr(b"XPR0")
        with self.assertRaisesRegex(ValueError, "truncated DOA2U CAT"):
            costume_format.decrypt_doa2u_cat(b"\x20\0\0\0")

        # Compact material with size 0x74 and ntex=1 overflows before strip count -> ValueError.
        mat = bytearray(0xA0)
        struct.pack_into("<I", mat, 0, 0x80000000)
        struct.pack_into("<I", mat, 4, 0x74 // 4)
        struct.pack_into("<I", mat, 0x68, 1)
        with self.assertRaisesRegex(ValueError, "overflows declared size"):
            costume_format.compact_mats(bytes(mat), 0, len(mat))

        # Undiscoverable filenames (junk, 099, out-of-range 160) do not consume the runtime pair budget.
        with tempfile.TemporaryDirectory() as tmp:
            mods = Path(tmp)
            for stem in ("00", "junk", "s03_0", "099", "100", "160"):
                p = mods / "m1" / "costumes" / "05" / f"{stem}.xpr"
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_bytes(b"X")
                p.with_suffix(".cat").write_bytes(b"C")
            self.assertEqual(costume_format.extra_pair_counts_in(mods), {5: 3})

        # Booster variant conflict and contested preserved primary with installed dependent variant rejected.
        with self.assertRaisesRegex(ValueError, "conflicts with another active mod"):
            import_doa3_costumes.plan_booster_layout(
                ["ayaa0"],
                existing_active_keys={(13, "s03_0")},
            )
        with self.assertRaisesRegex(ValueError, "dependent variant"):
            import_doa3_costumes.plan_booster_layout(
                ["baya0"],
                existing_occupied_slots={8: {0, 2}},
                preserve_primary_slots={"doa3-baya0": (8, 2)},
                existing_active_keys={(8, "02"), (8, "02_1")},
            )

    def test_import_pairs_full_refresh_preserves_keys_and_partial_repairs_cat_only_or_merged(self):
        with tempfile.TemporaryDirectory() as tmp:
            mods = Path(tmp) / "mods"
            with mock.patch.object(import_doa3_costumes, "require_numpy"), \
                 mock.patch.object(import_doa3_costumes, "load_stock_templates", return_value={"kas": (b"tx", b"tc")}), \
                 mock.patch.object(import_doa3_costumes, "run_parallel",
                                   return_value=[("kas06", b"X6", b"C6", None), ("kas07", b"X7", b"C7", None)]):
                self.assertEqual(
                    import_doa3_costumes.import_pairs(
                        [("kas06", "kas", b"x", b"c"), ("kas07", "kas", b"x", b"c")], "pack", tmp, mods, jobs=1
                    ),
                    0,
                )
            # Full refresh adding kas05 keeps kas06 at 00 and kas07 at 01, giving kas05 slot 02.
            with mock.patch.object(import_doa3_costumes, "require_numpy"), \
                 mock.patch.object(import_doa3_costumes, "load_stock_templates", return_value={"kas": (b"tx", b"tc")}), \
                 mock.patch.object(import_doa3_costumes, "run_parallel",
                                   return_value=[("kas05", b"X5", b"C5", None), ("kas06", b"X6b", b"C6b", None), ("kas07", b"X7b", b"C7b", None)]):
                self.assertEqual(
                    import_doa3_costumes.import_pairs(
                        [("kas05", "kas", b"x", b"c"), ("kas06", "kas", b"x", b"c"), ("kas07", "kas", b"x", b"c")],
                        "pack", tmp, mods, jobs=1,
                    ),
                    0,
                )
            self.assertEqual((mods / "pack" / "costumes" / "05" / "00.xpr").read_bytes(), b"X6b")
            self.assertEqual((mods / "pack" / "costumes" / "05" / "01.xpr").read_bytes(), b"X7b")
            self.assertEqual((mods / "pack" / "costumes" / "05" / "02.xpr").read_bytes(), b"X5")

            # Deleting 00.xpr (leaving only 00.cat) and repairing kas06 via partial update reuses slot 00 in place.
            (mods / "pack" / "costumes" / "05" / "00.xpr").unlink()
            with mock.patch.object(import_doa3_costumes, "require_numpy"), \
                 mock.patch.object(import_doa3_costumes, "load_stock_templates", return_value={"kas": (b"tx", b"tc")}), \
                 mock.patch.object(import_doa3_costumes, "run_parallel", return_value=[("kas06", b"X6r", b"C6r", None)]):
                self.assertEqual(
                    import_doa3_costumes.import_pairs(
                        [("kas06", "kas", b"x", b"c")], "pack", tmp, mods, jobs=1, partial=True
                    ),
                    0,
                )
            self.assertEqual((mods / "pack" / "costumes" / "05" / "00.xpr").read_bytes(), b"X6r")
            self.assertFalse((mods / "pack" / "costumes" / "05" / "03.xpr").exists())

    def test_mixed_case_costume_paths_discovered(self):
        with tempfile.TemporaryDirectory() as tmp:
            mods = Path(tmp) / "mods"
            slot_dir = mods / "MixedPack" / "Costumes" / "05"
            slot_dir.mkdir(parents=True)
            (slot_dir / "00.XPR").write_bytes(b"x")
            (slot_dir / "00.CAT").write_bytes(b"c")
            self.assertEqual(costume_format.occupied_slots_in(mods), {5: {0}})
            self.assertEqual(costume_format.active_costume_pairs_in(mods), {5: {"00"}})
            self.assertEqual(costume_format.active_costume_keys_in(mods), {(5, "00")})
            self.assertEqual(costume_format.find_mod_primary_slots(mods), {"mixedpack": (5, 0)})

    def test_booster_include_duplicates_maps_kasumi_sailors_to_stock_variants(self):
        planned = import_doa3_costumes.plan_booster_layout(
            ["kasa0", "kasa1", "kora0"],
            include_duplicates=True,
            existing_active_keys={(5, "s04_0"), (5, "s05_0")},
        )
        by_name = {mod: (host, rel.as_posix()) for mod, host, rel, _raw in planned}
        self.assertEqual(by_name["doa3-kasa0"], ("kas", "costumes/05/s05_1"))
        self.assertEqual(by_name["doa3-kasa1"], ("kas", "costumes/05/s04_1"))
        self.assertEqual(by_name["doa3-kora0"], ("kor", "costumes/21/00"))

    def test_disc_layout_default_catalog_groups_variants_hairstyles_and_stock_rows(self):
        # Full Japan 3.1 / Europe 3.2 loadfile.afs stems (including story-only & booster dupes).
        jp_stems = [
            "aya00", "aya01", "aya02", "aya03", "aya04",
            "bas00", "bas01", "bas02", "bas03", "bas04",
            "bay01", "bay02", "bay03", "bay04", "bay05",
            "kas00", "kas01", "kas02", "kas03", "kas04", "kas05",
            "kas06", "kas07", "kas08", "kas10",
            "kas11", "kas12", "kas13", "kas14", "kas15", "kas16",
            "gen00", "gen01", "hik00", "hik03", "jan00", "jan01", "jan02", "jan03", "jan04",
            "kor00", "kor02", "kor04", "kor05", "kor07", "kor09",
            "ryu00", "ryu01", "ryu02", "ryu03", "sam00", "sam01", "zac00", "zac01",
            "kte00", "kte01", "kte02",
            "nin00", "nin01", "nin02", "nin03",
            "tin00", "tin01", "tin02", "tin03",
            "gok00", "sui00",
        ]
        planned = import_doa3_costumes.plan_doa3_disc_layout(jp_stems)
        by_stem = {stem: (host, rel.as_posix()) for stem, host, rel in planned}
        self.assertEqual(by_stem, {
            "kas08": ("kas", "costumes/05/00"),
            "kas07": ("kas", "costumes/05/00h1"),
            "kas06": ("kas", "costumes/05/00h2"),
            "tin01": ("tin", "costumes/01/00"),
            "tin02": ("tin", "costumes/01/00_1"),
            "aya02": ("aya", "costumes/13/00"),
            "aya00": ("aya", "costumes/13/s01_0"),
            "aya01": ("aya", "costumes/13/s01_1"),
            "kte00": ("ein", "costumes/03/00"),
            "nin00": ("ein", "costumes/03/01"),
            "nin01": ("ein", "costumes/03/02"),
            "nin02": ("ein", "costumes/03/03"),
            "nin03": ("ein", "costumes/03/04"),
            "bas00": ("bas", "costumes/09/00"),
            "bas01": ("bas", "costumes/09/01"),
            "bas02": ("bas", "costumes/09/02"),
            "bay01": ("leo", "costumes/08/00"),
            "bay02": ("leo", "costumes/08/01"),
            "bay03": ("leo", "costumes/08/02"),
            "gen01": ("gen", "costumes/06/00"),
            "hik03": ("hel", "costumes/07/00"),
            "jan00": ("jan", "costumes/02/00"),
            "jan02": ("jan", "costumes/02/00_1"),
            "jan01": ("jan", "costumes/02/01"),
            "jan03": ("jan", "costumes/02/01_1"),
            "kor07": ("kor", "costumes/21/00"),
            "ryu00": ("ryu", "costumes/04/00"),
            "ryu01": ("ryu", "costumes/04/01"),
            "ryu02": ("ryu", "costumes/04/01_1"),
            "sam01": ("bay", "costumes/24/00"),
            "zac01": ("zac", "costumes/00/00"),
        })
        # Dependency order: parents precede variants and hairstyles in ascending hair index.
        order = [stem for stem, _h, _r in planned]
        self.assertLess(order.index("tin01"), order.index("tin02"))
        self.assertLess(order.index("kas08"), order.index("kas07"))
        self.assertLess(order.index("kas07"), order.index("kas06"))

        # USA 3.0 disc (no kas11..kas16, no Booster dupes) yields the same catalog but for hik03 and nin03.
        usa_stems = [s for s in jp_stems if s not in ("aya03", "aya04", "tin03", "hik03", "nin03",
                                                      "kas11", "kas12", "kas13", "kas14", "kas15", "kas16")]
        self.assertEqual(import_doa3_costumes.plan_doa3_disc_layout(usa_stems),
                         [p for p in planned if p[0] not in ("hik03", "nin03")])

    def test_disc_layout_include_duplicates_handles_usa_vs_jp_and_shares_stock_rows(self):
        usa_stems = [
            "aya00", "aya01", "aya02", "kte00", "tin01", "tin02",
            "kas00", "kas01", "kas02", "kas03", "kas04", "kas05", "kas06", "kas07", "kas08", "kas10",
        ]
        jp_stems = usa_stems + ["kas11", "kas12", "kas13", "kas14", "kas15", "kas16"]

        # Simulate DOA4 + community pack occupying Ayane s01_0..1 and Kasumi s00_0..4, s01_0, s04_0, s05_0.
        occupied_keys = {
            (13, "s01_0"), (13, "s01_1"),
            (5, "s00_0"), (5, "s00_1"), (5, "s00_1h1"), (5, "s00_2"), (5, "s00_3"), (5, "s00_4"),
            (5, "s01_0"), (5, "s04_0"), (5, "s05_0"),
        }
        planned_usa = import_doa3_costumes.plan_doa3_disc_layout(
            usa_stems, include_duplicates=True, existing_active_keys=occupied_keys
        )
        by_usa = {s: r.as_posix() for s, _h, r in planned_usa}
        self.assertEqual(by_usa["aya00"], "costumes/13/s01_2")
        self.assertEqual(by_usa["aya01"], "costumes/13/s01_3")
        self.assertEqual(by_usa["kas03"], "costumes/05/s00_5")
        self.assertEqual(by_usa["kas02"], "costumes/05/s00_5h1")
        self.assertEqual(by_usa["kas00"], "costumes/05/s00_5h2")
        self.assertEqual(by_usa["kas05"], "costumes/05/s01_1")
        self.assertEqual(by_usa["kas04"], "costumes/05/s01_1h1")
        self.assertEqual(by_usa["kas01"], "costumes/05/s01_1h2")
        self.assertNotIn("kas10", by_usa)
        self.assertNotIn("kas12", by_usa)

        planned_jp = import_doa3_costumes.plan_doa3_disc_layout(
            jp_stems, include_duplicates=True, existing_active_keys=occupied_keys
        )
        by_jp = {s: r.as_posix() for s, _h, r in planned_jp}
        self.assertEqual(by_jp["kas12"], "costumes/05/s05_1")
        self.assertEqual(by_jp["kas13"], "costumes/05/s05_1h1")
        self.assertEqual(by_jp["kas11"], "costumes/05/s05_1h2")
        self.assertEqual(by_jp["kas15"], "costumes/05/s04_1")
        self.assertEqual(by_jp["kas16"], "costumes/05/s04_1h1")
        self.assertEqual(by_jp["kas14"], "costumes/05/s04_1h2")

    def test_disc_stock_variants_disjoint_from_booster_and_doa4(self):
        import import_doa4_costumes

        seen = {}
        for name, (sg, col) in import_doa3_costumes.BOOSTER_STOCK_VARIANTS.items():
            host = costume_format.host_of_doa3(name.removeprefix("doa3-"))
            cid, stock_groups = costume_format.FIGHTERS[host]
            self.assertTrue(0 <= sg < stock_groups, name)
            self.assertTrue(0 <= col < 8, name)
            seen[(cid, sg, col)] = name
        for name, (sg, col) in import_doa4_costumes.STOCK_VARIANT_OF.items():
            host = import_doa4_costumes.host_of_doa4(name)
            cid, stock_groups = costume_format.FIGHTERS[host]
            seen[(cid, sg, col)] = f"doa4:{name}"
        for stem, (sg, col) in import_doa3_costumes.DISC_STOCK_VARIANTS.items():
            host = costume_format.host_of_doa3(stem)
            self.assertIsNotNone(host, stem)
            cid, stock_groups = costume_format.FIGHTERS[host]
            self.assertTrue(0 <= sg < stock_groups, stem)
            self.assertTrue(0 <= col < 8, stem)
            key = (cid, sg, col)
            self.assertNotIn(key, seen, f"doa3-disc:{stem} collides with {seen.get(key)} at {key}")
            seen[key] = f"doa3-disc:{stem}"

    def _make_disc_dir(self, folder, stems):
        folder.mkdir()
        (folder / "bgm.afs").write_bytes(b"AFS\0")
        (folder / "voice.afs").write_bytes(b"AFS\0")
        entries = []
        for stem in stems:
            entries.append((f"{stem}.xpr", f"X_{stem}".encode()))
            entries.append((f"{stem}.cat", f"C_{stem}".encode()))
        (folder / "loadfile.afs").write_bytes(_make_afs(entries))

    def _write_legacy_mod(self, mods, stems_map):
        mod_dir = mods / "doa3-disc"
        for rel in stems_map.values():
            p = mod_dir / rel
            p.parent.mkdir(parents=True, exist_ok=True)
            p.with_suffix(".xpr").write_bytes(b"OLD_X")
            p.with_suffix(".cat").write_bytes(b"OLD_C")
        (mod_dir / "costumes" / "._doa3_manifest.json").write_text(
            json.dumps({"stems": stems_map}) + "\n", encoding="utf-8"
        )

    def _fake_disc_convert(self, seen):
        def fake_parallel(_fn, tasks, _jobs):
            seen.clear()
            seen.extend(t[0] for t in tasks)
            return [(t[0], f"OX_{t[0]}".encode(), f"OC_{t[0]}".encode(), None) for t in tasks]
        return fake_parallel

    def test_disc_only_refresh_migrates_legacy_flat_hair_dependencies(self):
        with tempfile.TemporaryDirectory() as tmp:
            doa3_dir = Path(tmp) / "doa3"
            self._make_disc_dir(doa3_dir, ("kas08", "kas07", "kas06"))
            mods = Path(tmp) / "mods"
            legacy = {
                "kas08": "costumes/05/00",
                "kas07": "costumes/05/01",
                "kas06": "costumes/05/02",
            }
            self._write_legacy_mod(mods, legacy)
            mod_dir = mods / "doa3-disc"
            receipt = mods / import_doa3_costumes.DOA3_DISC_RECEIPT
            receipt.write_text(json.dumps({"layout": import_doa3_costumes.DOA3_DISC_LAYOUT + 1}) + "\n")
            seen = []
            with mock.patch.object(import_doa3_costumes, "require_numpy"), \
                 mock.patch.object(import_doa3_costumes, "load_stock_templates", return_value={"kas": (b"tx", b"tc")}), \
                 mock.patch.object(import_doa3_costumes, "run_parallel", side_effect=self._fake_disc_convert(seen)):
                rc = import_doa3_costumes.import_doa3_disc(doa3_dir, tmp, mods, only=["kas06"], jobs=1)
            self.assertEqual(rc, 0)
            # Valid base kas08 stays in place; misplaced kas07 is pulled to group under it.
            self.assertEqual(seen, ["kas07", "kas06"])
            self.assertFalse(receipt.exists())
            self.assertEqual((mod_dir / "costumes/05/00.xpr").read_bytes(), b"OLD_X")
            self.assertEqual((mod_dir / "costumes/05/00h1.xpr").read_bytes(), b"OX_kas07")
            self.assertEqual((mod_dir / "costumes/05/00h2.xpr").read_bytes(), b"OX_kas06")
            self.assertFalse((mod_dir / "costumes/05/01.xpr").exists())
            self.assertFalse((mod_dir / "costumes/05/02.xpr").exists())
            manifest = json.loads((mod_dir / "costumes/._doa3_manifest.json").read_text(encoding="utf-8"))
            self.assertEqual(manifest["stems"], {
                "kas08": "costumes/05/00",
                "kas07": "costumes/05/00h1",
                "kas06": "costumes/05/00h2",
            })

            # Correctly grouped predecessors are retained without re-conversion.
            with mock.patch.object(import_doa3_costumes, "require_numpy"), \
                 mock.patch.object(import_doa3_costumes, "load_stock_templates", return_value={"kas": (b"tx", b"tc")}), \
                 mock.patch.object(import_doa3_costumes, "run_parallel", side_effect=self._fake_disc_convert(seen)):
                rc = import_doa3_costumes.import_doa3_disc(doa3_dir, tmp, mods, only=["kas06"], jobs=1)
            self.assertEqual(rc, 0)
            self.assertEqual(seen, ["kas06"])

    def test_disc_only_refresh_migrates_legacy_stock_parent_and_hairs(self):
        with tempfile.TemporaryDirectory() as tmp:
            doa3_dir = Path(tmp) / "doa3"
            self._make_disc_dir(doa3_dir, ("kas03", "kas02", "kas00"))
            mods = Path(tmp) / "mods"
            legacy = {
                "kas03": "costumes/05/00",
                "kas02": "costumes/05/01",
                "kas00": "costumes/05/02",
            }
            self._write_legacy_mod(mods, legacy)
            mod_dir = mods / "doa3-disc"
            seen = []
            with mock.patch.object(import_doa3_costumes, "require_numpy"), \
                 mock.patch.object(import_doa3_costumes, "load_stock_templates", return_value={"kas": (b"tx", b"tc")}), \
                 mock.patch.object(import_doa3_costumes, "run_parallel", side_effect=self._fake_disc_convert(seen)):
                rc = import_doa3_costumes.import_doa3_disc(doa3_dir, tmp, mods, only=["kas00"], jobs=1)
            self.assertEqual(rc, 0)
            self.assertEqual(seen, ["kas03", "kas02", "kas00"])
            self.assertEqual((mod_dir / "costumes/05/s00_2.xpr").read_bytes(), b"OX_kas03")
            self.assertEqual((mod_dir / "costumes/05/s00_2h1.xpr").read_bytes(), b"OX_kas02")
            self.assertEqual((mod_dir / "costumes/05/s00_2h2.xpr").read_bytes(), b"OX_kas00")
            for old in ("00", "01", "02"):
                self.assertFalse((mod_dir / f"costumes/05/{old}.xpr").exists())
            manifest = json.loads((mod_dir / "costumes/._doa3_manifest.json").read_text(encoding="utf-8"))
            self.assertEqual(manifest["stems"], {
                "kas03": "costumes/05/s00_2",
                "kas02": "costumes/05/s00_2h1",
                "kas00": "costumes/05/s00_2h2",
            })

            with mock.patch.object(import_doa3_costumes, "require_numpy"), \
                 mock.patch.object(import_doa3_costumes, "load_stock_templates", return_value={"kas": (b"tx", b"tc")}), \
                 mock.patch.object(import_doa3_costumes, "run_parallel", side_effect=self._fake_disc_convert(seen)):
                rc = import_doa3_costumes.import_doa3_disc(doa3_dir, tmp, mods, only=["kas00"], jobs=1)
            self.assertEqual(rc, 0)
            self.assertEqual(seen, ["kas00"])

    def test_disc_full_refresh_rejects_dependency_missing_from_source(self):
        with tempfile.TemporaryDirectory() as tmp:
            complete_dir = Path(tmp) / "complete"
            self._make_disc_dir(complete_dir, ("kas08", "kas07", "kas06"))
            mods = Path(tmp) / "mods"
            seen = []
            with mock.patch.object(import_doa3_costumes, "require_numpy"), \
                 mock.patch.object(import_doa3_costumes, "load_stock_templates", return_value={"kas": (b"tx", b"tc")}), \
                 mock.patch.object(import_doa3_costumes, "run_parallel", side_effect=self._fake_disc_convert(seen)):
                rc = import_doa3_costumes.import_doa3_disc(complete_dir, tmp, mods, jobs=1)
            self.assertEqual(rc, 0)
            mod_dir = mods / "doa3-disc"
            receipt = mods / import_doa3_costumes.DOA3_DISC_RECEIPT
            saved_receipt = receipt.read_text(encoding="utf-8")

            # A full refresh without kas07 must not rely on the installed kas07 that publication removes.
            incomplete_dir = Path(tmp) / "incomplete"
            self._make_disc_dir(incomplete_dir, ("kas08", "kas06"))
            with mock.patch.object(import_doa3_costumes, "require_numpy"), \
                 mock.patch.object(import_doa3_costumes, "load_stock_templates", return_value={"kas": (b"tx", b"tc")}), \
                 mock.patch.object(import_doa3_costumes, "run_parallel", side_effect=self._fake_disc_convert(seen)):
                with self.assertRaisesRegex(ValueError, "requires hairstyle kas07"):
                    import_doa3_costumes.import_doa3_disc(incomplete_dir, tmp, mods, jobs=1)
            for rel in ("00", "00h1", "00h2"):
                self.assertTrue((mod_dir / f"costumes/05/{rel}.xpr").is_file())
                self.assertTrue((mod_dir / f"costumes/05/{rel}.cat").is_file())
            self.assertEqual(receipt.read_text(encoding="utf-8"), saved_receipt)

    def test_disc_full_refresh_rolls_back_if_receipt_swap_fails(self):
        with tempfile.TemporaryDirectory() as tmp:
            doa3_dir = Path(tmp) / "doa3"
            self._make_disc_dir(doa3_dir, ("kas08", "kas07", "kas06"))
            mods = Path(tmp) / "mods"
            receipt = mods / import_doa3_costumes.DOA3_DISC_RECEIPT
            self._write_legacy_mod(mods, {"kas08": "costumes/05/00"})
            receipt.write_bytes(b"old receipt")
            mod = mods / "doa3-disc"
            manifest = mod / "costumes/._doa3_manifest.json"
            previous = manifest.read_bytes()
            replace = costume_format.os.replace

            def deny_receipt(src, dst):
                if dst == receipt and src.parent.name.startswith(".staging-"):
                    raise OSError("receipt denied")
                return replace(src, dst)

            with mock.patch.object(import_doa3_costumes, "require_numpy"), \
                 mock.patch.object(import_doa3_costumes, "load_stock_templates", return_value={"kas": (b"tx", b"tc")}), \
                 mock.patch.object(import_doa3_costumes, "run_parallel", side_effect=self._fake_disc_convert([])), \
                 mock.patch.object(costume_format.os, "replace", side_effect=deny_receipt):
                with self.assertRaisesRegex(OSError, "receipt denied"):
                    import_doa3_costumes.import_doa3_disc(doa3_dir, tmp, mods, jobs=1)
            self.assertEqual(receipt.read_bytes(), b"old receipt")
            self.assertEqual(manifest.read_bytes(), previous)
            self.assertEqual((mod / "costumes/05/00.xpr").read_bytes(), b"OLD_X")
            self.assertFalse((mod / "costumes/05/00h2.xpr").exists())

    def test_import_doa3_disc_only_pulls_predecessors_preserves_slots_and_writes_receipt(self):
        with tempfile.TemporaryDirectory() as tmp:
            doa3_dir = Path(tmp) / "doa3"
            doa3_dir.mkdir()
            (doa3_dir / "bgm.afs").write_bytes(b"AFS\0")
            (doa3_dir / "voice.afs").write_bytes(b"AFS\0")
            entries = []
            for s in ("aya00", "aya01", "aya02", "kas06", "kas07", "kas08", "kte00", "tin01", "tin02"):
                entries.append((f"{s}.xpr", f"X_{s}".encode()))
                entries.append((f"{s}.cat", f"C_{s}".encode()))
            (doa3_dir / "loadfile.afs").write_bytes(_make_afs(entries))
            mods = Path(tmp) / "mods"

            # --only kas06 on clean mods/ auto-pulls kas08 and kas07 so h2 is never orphaned.
            seen = []

            def fake_parallel(_fn, tasks, _jobs):
                seen.clear()
                seen.extend(t[0] for t in tasks)
                return [(t[0], f"OX_{t[0]}".encode(), f"OC_{t[0]}".encode(), None) for t in tasks]

            with mock.patch.object(import_doa3_costumes, "require_numpy"), \
                 mock.patch.object(import_doa3_costumes, "load_stock_templates", return_value={"kas": (b"tx", b"tc")}), \
                 mock.patch.object(import_doa3_costumes, "run_parallel", side_effect=fake_parallel):
                rc = import_doa3_costumes.import_doa3_disc(doa3_dir, tmp, mods, only=["kas06"], jobs=1)
            self.assertEqual(rc, 0)
            self.assertEqual(seen, ["kas08", "kas07", "kas06"])
            self.assertEqual((mods / "doa3-disc" / "costumes" / "05" / "00.xpr").read_bytes(), b"OX_kas08")
            self.assertEqual((mods / "doa3-disc" / "costumes" / "05" / "00h1.xpr").read_bytes(), b"OX_kas07")
            self.assertEqual((mods / "doa3-disc" / "costumes" / "05" / "00h2.xpr").read_bytes(), b"OX_kas06")
            self.assertFalse((mods / import_doa3_costumes.DOA3_DISC_RECEIPT).exists())

            # Partial refresh of primary kas08 keeps slot 05/00 in place despite 00h1/00h2 existing.
            with mock.patch.object(import_doa3_costumes, "require_numpy"), \
                 mock.patch.object(import_doa3_costumes, "load_stock_templates", return_value={"kas": (b"tx", b"tc")}), \
                 mock.patch.object(import_doa3_costumes, "run_parallel", return_value=[("kas08", b"V2_X", b"V2_C", None)]):
                rc = import_doa3_costumes.import_doa3_disc(doa3_dir, tmp, mods, only=["kas08"], jobs=1)
            self.assertEqual(rc, 0)
            self.assertEqual((mods / "doa3-disc" / "costumes" / "05" / "00.xpr").read_bytes(), b"V2_X")
            self.assertFalse((mods / "doa3-disc" / "costumes" / "05" / "01.xpr").exists())

            # Full import converts all 9 curated costumes, preserves 05/00, and writes the receipt.
            tmpls = {h: (b"tx", b"tc") for h in ("aya", "ein", "kas", "tin")}
            with mock.patch.object(import_doa3_costumes, "require_numpy"), \
                 mock.patch.object(import_doa3_costumes, "load_stock_templates", return_value=tmpls), \
                 mock.patch.object(import_doa3_costumes, "run_parallel", side_effect=fake_parallel):
                rc = import_doa3_costumes.import_doa3_disc(doa3_dir, tmp, mods, jobs=1)
            self.assertEqual(rc, 0)
            self.assertTrue((mods / "doa3-disc" / "costumes" / "01" / "00.xpr").is_file())
            self.assertTrue((mods / "doa3-disc" / "costumes" / "01" / "00_1.xpr").is_file())
            self.assertTrue((mods / "doa3-disc" / "costumes" / "13" / "00.xpr").is_file())
            self.assertTrue((mods / "doa3-disc" / "costumes" / "13" / "s01_0.xpr").is_file())
            self.assertTrue((mods / "doa3-disc" / "costumes" / "13" / "s01_1.xpr").is_file())
            self.assertTrue((mods / "doa3-disc" / "costumes" / "03" / "00.xpr").is_file())
            receipt = mods / import_doa3_costumes.DOA3_DISC_RECEIPT
            self.assertTrue(receipt.is_file())
            self.assertIn(f'"layout": {import_doa3_costumes.DOA3_DISC_LAYOUT}', receipt.read_text(encoding="utf-8"))

            # Partial refresh of primary tin01 keeps 01/00 in place while 01/00_1 stays intact.
            with mock.patch.object(import_doa3_costumes, "require_numpy"), \
                 mock.patch.object(import_doa3_costumes, "load_stock_templates", return_value={"tin": (b"tx", b"tc")}), \
                 mock.patch.object(import_doa3_costumes, "run_parallel", return_value=[("tin01", b"T1_V2", b"T1_C2", None)]):
                rc = import_doa3_costumes.import_doa3_disc(doa3_dir, tmp, mods, only=["tin01"], jobs=1)
            self.assertEqual(rc, 0)
            self.assertEqual((mods / "doa3-disc" / "costumes" / "01" / "00.xpr").read_bytes(), b"T1_V2")
            self.assertTrue(receipt.is_file())
            self.assertTrue((mods / "doa3-disc" / "costumes" / "01" / "00_1.xpr").is_file())
            self.assertFalse((mods / "doa3-disc" / "costumes" / "01" / "01.xpr").exists())

    def test_import_doa3_disc_runs_convert_worker_with_stock_offsets(self):
        with tempfile.TemporaryDirectory() as tmp:
            doa3_dir = Path(tmp) / "doa3"
            doa3_dir.mkdir()
            (doa3_dir / "bgm.afs").write_bytes(b"AFS\0")
            (doa3_dir / "voice.afs").write_bytes(b"AFS\0")
            (doa3_dir / "loadfile.afs").write_bytes(_make_afs([
                ("kas08.xpr", b"X_kas08"),
                ("kas08.cat", b"C_kas08"),
            ]))
            mods = Path(tmp) / "mods"
            seen_offsets = []

            def fake_convert(src_xpr, src_cat, stock_xpr, stock_cat, *, allow_big_xpr=False, stock_offsets=None):
                seen_offsets.append((allow_big_xpr, stock_offsets))
                return b"OUT_X", b"OUT_C"

            sentinel_offsets = {"joint": (1.0, 2.0, 3.0)}
            with mock.patch.object(import_doa3_costumes, "require_numpy"), \
                 mock.patch.object(import_doa3_costumes, "load_stock_templates", return_value={"kas": (b"tx", b"tc")}), \
                 mock.patch.object(import_doa3_costumes, "_load_stock_offsets", return_value={"kas": sentinel_offsets}), \
                 mock.patch.object(import_doa3_costumes, "add_land_gravity", return_value=b"LAND_C") as add_land_gravity, \
                 mock.patch.object(import_doa3_costumes, "convert_doa3_pair", side_effect=fake_convert):
                rc = import_doa3_costumes.import_doa3_disc(doa3_dir, tmp, mods, jobs=1)
            self.assertEqual(rc, 0)
            self.assertEqual(seen_offsets, [(True, sentinel_offsets)])
            self.assertEqual((mods / "doa3-disc" / "costumes" / "05" / "00.xpr").read_bytes(), b"OUT_X")
            self.assertEqual((mods / "doa3-disc" / "costumes" / "05" / "00.cat").read_bytes(), b"LAND_C")
            add_land_gravity.assert_called_once_with(b"OUT_C", b"tc")
            import json
            receipt = json.loads((mods / import_doa3_costumes.DOA3_DISC_RECEIPT).read_text(encoding="utf-8"))
            self.assertEqual(receipt["layout"], import_doa3_costumes.DOA3_DISC_LAYOUT)
            self.assertNotIn("include_duplicates", receipt)

    def test_disc_include_duplicates_recorded_in_receipt_and_serialized_across_writers(self):
        import threading

        with tempfile.TemporaryDirectory() as tmp:
            doa3_dir = Path(tmp) / "doa3"
            self._make_disc_dir(doa3_dir, ("kas08", "kas07", "kas06", "kas03", "kas02", "kas00"))
            mods = Path(tmp) / "mods"
            tmpls = {"kas": (b"tx", b"tc")}
            with mock.patch.object(import_doa3_costumes, "require_numpy"), \
                 mock.patch.object(import_doa3_costumes, "load_stock_templates", return_value=tmpls), \
                 mock.patch.object(import_doa3_costumes, "run_parallel", side_effect=self._fake_disc_convert([])):
                rc = import_doa3_costumes.import_doa3_disc(
                    doa3_dir, tmp, mods, jobs=1, include_duplicates=True
                )
            self.assertEqual(rc, 0)
            receipt_path = mods / import_doa3_costumes.DOA3_DISC_RECEIPT
            receipt = json.loads(receipt_path.read_text(encoding="utf-8"))
            self.assertEqual(receipt, {"layout": import_doa3_costumes.DOA3_DISC_LAYOUT, "include_duplicates": True})

            # A partial --only refresh on a current-layout --include-duplicates install keeps the receipt.
            with mock.patch.object(import_doa3_costumes, "require_numpy"), \
                 mock.patch.object(import_doa3_costumes, "load_stock_templates", return_value=tmpls), \
                 mock.patch.object(import_doa3_costumes, "run_parallel", side_effect=self._fake_disc_convert([])):
                rc = import_doa3_costumes.import_doa3_disc(doa3_dir, tmp, mods, only=["kas08"], jobs=1)
            self.assertEqual(rc, 0)
            self.assertTrue(receipt_path.is_file())

            # Concurrent writers serialize via _mod_write_lock so a second import cannot
            # read a stale manifest and leave orphaned duplicate files on disk.
            entered = threading.Event()
            release = threading.Event()
            events = []

            def locked_parallel(_fn, tasks, _jobs):
                stems = [t[0] for t in tasks]
                events.append(("start", len(stems)))
                if len(events) == 1:
                    entered.set()
                    release.wait(timeout=5.0)
                events.append(("end", len(stems)))
                return [(t[0], f"OX_{t[0]}".encode(), f"OC_{t[0]}".encode(), None) for t in tasks]

            results = []
            with mock.patch.object(import_doa3_costumes, "require_numpy"), \
                 mock.patch.object(import_doa3_costumes, "load_stock_templates", return_value=tmpls), \
                 mock.patch.object(import_doa3_costumes, "run_parallel", side_effect=locked_parallel):
                t1 = threading.Thread(
                    target=lambda: results.append(
                        import_doa3_costumes.import_doa3_disc(doa3_dir, tmp, mods, jobs=1, include_duplicates=True)
                    )
                )
                t2 = threading.Thread(
                    target=lambda: results.append(
                        import_doa3_costumes.import_doa3_disc(doa3_dir, tmp, mods, jobs=1, include_duplicates=False)
                    )
                )
                t1.start()
                self.assertTrue(entered.wait(timeout=5.0))
                t2.start()
                # t2 must block on _mod_write_lock until t1 releases and finishes publishing.
                self.assertEqual(len(events), 1)
                release.set()
                t1.join(timeout=5.0)
                t2.join(timeout=5.0)
            self.assertEqual(results, [0, 0])
            self.assertEqual(events[0][0], "start")
            self.assertEqual(events[1][0], "end")
            self.assertEqual(events[2][0], "start")
            self.assertEqual(events[3][0], "end")
            # Final default-only writer saw t1's manifest and cleaned up every duplicate file.
            mod_dir = mods / "doa3-disc"
            manifest = json.loads((mod_dir / "costumes/._doa3_manifest.json").read_text(encoding="utf-8"))
            self.assertEqual(set(manifest["stems"]), {"kas08", "kas07", "kas06"})
            self.assertFalse((mod_dir / "costumes/05/s00_2.xpr").exists())
            self.assertFalse((mod_dir / "costumes/05/s00_2h1.xpr").exists())
            self.assertFalse((mod_dir / "costumes/05/s00_2h2.xpr").exists())


if __name__ == "__main__":
    unittest.main()
