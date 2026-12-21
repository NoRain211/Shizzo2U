# SPDX-License-Identifier: GPL-3.0-or-later
import json
import math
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
import costume_format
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


class Doa4MeshPhysicsTests(unittest.TestCase):
    @unittest.skipIf(costume_format.np is None, "numpy not installed")
    def test_stitch_preserves_authored_winding_with_inverted_seam_normals(self):
        np = costume_format.np
        # Outward CCW triangle in XY (+Z geometric normal), but 2 of 3 vertices carry
        # inverted (-Z) shading normals like leo03 OBJ 32's tucked waist ring.
        verts = np.array([
            [0.0, 0.0, 0.0, 0.0, 0.0, -1.0, 0.0, 0.0],
            [1.0, 0.0, 0.0, 0.0, 0.0, -1.0, 0.0, 0.0],
            [0.0, 1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0],
        ], dtype=np.float32)
        indices = np.array([0, 1, 2, -1, 0, 1, 2], dtype=np.int32)
        stitched = costume_doa4.stitch(verts, indices)
        self.assertEqual(costume_doa4.triangles(stitched), [(0, 1, 2), (0, 1, 2)])
        flipped = costume_doa4.stitch(verts, indices, flip=True)
        self.assertEqual(costume_doa4.triangles(flipped), [(1, 0, 2), (1, 0, 2)])

    @unittest.skipIf(costume_format.np is None, "numpy not installed")
    def test_pack_collider_uses_cap_uv_and_adapts_capsule_endpoints_and_radius(self):
        np = costume_format.np
        # Simulate chest compression (bone 0): Y compresses by 15% and shifts down near shoulders.
        def shift(bone, xyz):
            out = np.zeros_like(xyz)
            if bone == 0:
                out[:, 1] = -0.15 * np.maximum(xyz[:, 1], 0.0)
            return out

        model = SimpleNamespace(shift=shift, origins={0: np.zeros(3)})
        # shape=2, axis=0 (X-span): DOA2U pairs axis 0 with (Z, Y) = (v[1], v[2]).
        raw = bytes([0, 2, 0, 0]) + struct.pack(">6f", 0.0, -0.024, 0.26, 0.14, -0.15, 0.15)
        packed = costume_doa4_cloth._pack_collider(model, raw, 0)
        ax, cz, cy, rad, lo, hi = struct.unpack_from("<6f", packed, 4)
        self.assertEqual(ax, 0.0)
        self.assertAlmostEqual(cz, -0.024, places=5)
        self.assertAlmostEqual(cy, 0.26 * 0.85, places=5)
        self.assertAlmostEqual(rad, 0.14 * 0.85, places=5)
        self.assertAlmostEqual(lo, -0.15, places=5)
        self.assertAlmostEqual(hi, 0.15, places=5)

    @unittest.skipIf(costume_format.np is None, "numpy not installed")
    def test_kind2_yaw_limit_record_converted_to_p54(self):
        rows, cols = 2, 1
        rec_off = 32
        len_off = 160
        wid_off = len_off + cols * 4
        pts_off = wid_off + rows * 4 + 16
        ref_off = pts_off + (rows + 2 * rows * cols) * 16
        p54_off = ref_off + rows * cols * 4 + 8
        sec = bytearray(p54_off + 0x34 + 16)
        struct.pack_into(">II", sec, 0, 2 << 24, rec_off)
        struct.pack_into(">II", sec, 8, 0xFF << 24, 0)
        struct.pack_into(">4BHBB", sec, rec_off, 0, 1, 7, 0, 12, rows, cols)
        struct.pack_into(">I", sec, rec_off + 12, 0x180)
        struct.pack_into(">6I", sec, rec_off + 56, len_off, wid_off, 0, pts_off, ref_off, 0)
        struct.pack_into(">I", sec, rec_off + 0x58, p54_off)
        struct.pack_into(">f", sec, len_off, 0.04)
        for i in range(rows):
            struct.pack_into(">f", sec, wid_off + i * 4, 0.03)
        for k in range(rows * cols):
            struct.pack_into(">f", sec, pts_off + (rows + 2 * k + 1) * 16, 999.0)
            struct.pack_into(">I", sec, ref_off + k * 4, 0)
        # Big-endian DOA4 p54 record (jan00 shin tube limit): ax=1, min/max rad, raw b18, floats.
        struct.pack_into(">I5f", sec, p54_off, 1, 0.0, 0.0, 0.0, 0.04, 0.125)
        sec[p54_off + 0x18:p54_off + 0x1C] = bytes([3, 18, 0, 0])
        struct.pack_into(">6f", sec, p54_off + 0x1C, 0.5, 1.0, 1.0, -0.029, 0.0, 0.0)
        cat = b"CAT\0" + struct.pack(">5I", 0, 24, 24 + len(sec), 0, 0) + bytes(sec)
        recs = list(costume_doa4_cloth.records(cat, 0))
        model = SimpleNamespace(entries=recs, notes=[], cats=[(cat, 0)], shortened=[], shift=None, local=set())
        with mock.patch.object(costume_doa4_cloth, "vertex_indices", side_effect=lambda _m, _o, arr: arr):
            out = costume_doa4_cloth.physics_section(model)
        rec_out = struct.unpack_from("<II", out, 0)[1]
        p54_out = struct.unpack_from("<I", out, rec_out + 0x54)[0]
        self.assertGreater(p54_out, 0)
        self.assertEqual(struct.unpack_from("<I", out, p54_out)[0], 1)
        f04 = struct.unpack_from("<5f", out, p54_out + 4)
        self.assertAlmostEqual(f04[3], 0.04, places=5)
        self.assertAlmostEqual(f04[4], 0.125, places=5)
        self.assertEqual(list(out[p54_out + 0x18:p54_out + 0x1C]), [3, 18, 0, 0])
        f1c = struct.unpack_from("<6f", out, p54_out + 0x1C)
        self.assertAlmostEqual(f1c[0], 0.5, places=5)
        self.assertAlmostEqual(f1c[3], -0.029, places=5)

    def test_christie_passes_cos00_cat_as_joint_template(self):
        skel = bytes((i & 0xFF) for i in range(0x180))
        cat = bytearray(0x14 + 0x20 + 0x180)
        struct.pack_into("<5I", cat, 0, 0x20, 0x14, len(cat), len(cat), len(cat))
        struct.pack_into("<2I", cat, 0x14, 0x20, 8)
        cat[0x34:0x34 + 0x180] = skel
        seen_tasks = []

        def fake_parallel(_fn, tasks, _jobs):
            seen_tasks.extend(tasks)
            return [(t[0], b"XPR0", b"CAT0", b"", [], None) for t in tasks]

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            disc = root / "private" / "play-disc"
            cri_dir = root / "private" / "christie"
            cri_dir.mkdir(parents=True)
            (cri_dir / "cos00.cat").write_bytes(bytes(cat))
            with mock.patch.object(import_doa4_costumes, "require_numpy"), \
                 mock.patch.object(import_doa4_costumes, "collect_doa4_sources", return_value=({"cri01": (b"t", b"c")}, {"criaa": (b"t", b"c")})), \
                 mock.patch.object(import_doa4_costumes, "load_stock_host_data", return_value=({"kor": b"kor_cat"}, {"kor": {}})), \
                 mock.patch.object(import_doa4_costumes, "run_parallel", side_effect=fake_parallel):
                rc = import_doa4_costumes.import_doa4(root / "doa4.iso", disc, root / "mods", only=["cri01"], jobs=1)
        self.assertEqual(rc, 0)
        self.assertEqual(len(seen_tasks), 1)
        self.assertEqual(seen_tasks[0][5], b"kor_cat")
        self.assertIsNone(seen_tasks[0][8])
        self.assertEqual(seen_tasks[0][9], bytes(cat))

    @unittest.skipIf(costume_format.np is None, "numpy not installed")
    def test_shoulder_joints_use_bone_origin_pivots_while_keeping_other_anchors(self):
        np = costume_format.np
        # Build a minimal template CAT whose shoulder (8->0, 14->0) and neck (1->0)
        # joints all carry shifted DOA2U/DOA3 spline pivots in rows 6..9.
        def make_template_cat(pivots):
            sec = bytearray(4 * (len(pivots) + 1))
            for idx, (a, b, rows6_9) in enumerate(pivots):
                rec = len(sec)
                struct.pack_into("<I", sec, 4 * idx, rec)
                sec += bytes(12) + bytes(-len(sec) % 16)
                fb = len(sec)
                sec += np.eye(3, 4, dtype="<f4").repeat(2, axis=0).tobytes()
                sec += struct.pack("<16f", *rows6_9)
                ib = len(sec)
                sec += bytes(4)
                struct.pack_into("<2I4B", sec, rec, ib, fb, idx, a, b, 1)
            return struct.pack("<5I", 0x20, 20, 20, 20, 20) + bytes(sec)

        neck_piv = (0.0, 0.014, 0.012, 1.0, 0.0, 0.28, -0.02, 1.0, 0.0, 0.28, -0.02, 1.0, 0.0, 0.014, 0.012, 1.0)
        rsh_piv = (0.056, 0.0014, -0.0035, 1.0, 0.1296, 0.2264, -0.0438, 1.0,
                   0.1367, 0.2276, -0.0439, 1.0, 0.0489, 0.0002, -0.0034, 1.0)
        lsh_piv = (-0.056, 0.0014, -0.0035, 1.0, -0.1296, 0.2264, -0.0438, 1.0,
                   -0.1367, 0.2276, -0.0439, 1.0, -0.0489, 0.0002, -0.0034, 1.0)
        tmpl = make_template_cat([(1, 0, neck_piv), (8, 0, rsh_piv), (14, 0, lsh_piv)])

        origins = {
            0: np.array([0.0, 0.0, 0.0]),
            1: np.array([0.0, 0.31, -0.03]),
            8: np.array([0.145, 0.2367, -0.0413]),
            14: np.array([-0.145, 0.2367, -0.0413]),
        }
        verts = np.array([
            [0.025, 0.030, 0.005, 0.0, 1.0, 0.0, 0.0, 0.0],
            [-0.005, 0.035, -0.005, 0.0, 1.0, 0.0, 0.0, 0.0],
            [-0.025, 0.032, 0.002, 0.0, 1.0, 0.0, 0.0, 0.0],
        ], dtype=np.float32)
        weights = np.array([[1.0, 0.0], [0.5, 0.5], [0.0, 1.0]], dtype=np.float32)
        model = SimpleNamespace(
            joint={1: 0, 8: 1, 14: 2},
            origins=origins,
            vertices=[verts.copy(), verts.copy(), verts.copy()],
            mesh=[SimpleNamespace(weights=weights)] * 3,
        )
        sec = costume_doa4.joint_section(model, tmpl)
        cat = struct.pack("<5I", 0x20, 20, 20, 20, 20) + bytes(sec)
        joints = {a: (fb, ib) for _r, fb, ib, _obj, a, _b in costume_format.read_joints(cat)}

        # Neck (non-shoulder) keeps the template's spline pivot.
        neck_rows = np.frombuffer(cat, "<f4", 16, joints[1][0] + 96)
        self.assertTrue(np.allclose(neck_rows, neck_piv, atol=1e-6))

        # Both shoulders (8->0, 14->0) use bone-origin pivots (r6=r9=0, r7=r8=O_a)
        # so partial-weight rows stay centered on the shoulder bone origin.
        for bone in (8, 14):
            fb, ib = joints[bone]
            piv = np.frombuffer(cat, "<f4", 16, fb + 96).reshape(4, 4)
            o_a = origins[bone] - origins[0]
            self.assertTrue(np.allclose(piv[0], [0.0, 0.0, 0.0, 1.0], atol=1e-6))
            self.assertTrue(np.allclose(piv[1], [*o_a, 1.0], atol=1e-6))
            self.assertTrue(np.allclose(piv[2], [*o_a, 1.0], atol=1e-6))
            self.assertTrue(np.allclose(piv[3], [0.0, 0.0, 0.0, 1.0], atol=1e-6))
            # The w=8 vertex (row 12, after w=16 at row 10) stores its exact bone-a rest xyz.
            rows = np.frombuffer(cat, "<f4", (ib - fb) // 4, fb).reshape(-1, 4)
            self.assertTrue(np.allclose(rows[12, :3], verts[1, :3], atol=1e-6))


class Doa4LayoutTests(unittest.TestCase):
    def test_host_mapping(self):
        self.assertEqual(import_doa4_costumes.host_of_doa4("hyt01"), "ein")
        self.assertEqual(import_doa4_costumes.host_of_doa4("kas06"), "kas")
        self.assertIsNone(import_doa4_costumes.host_of_doa4("cri00"))
        self.assertIsNone(import_doa4_costumes.host_of_doa4("spa00"))
        self.assertIsNone(import_doa4_costumes.host_of_doa4("rtm04"))

    def test_layout_assigns_rows_variants_and_stock_variants(self):
        names = [
            "ein00", "ein03", "hyt00", "hyt01", "hyt03",
            "kas00", "kas02", "kas06",
            "kor00", "kor02", "kor05", "kor06", "kor07", "kor09",
            "tng00", "tng02",
            "aya04", "gen00",
            "cri00", "boy00",
        ]
        planned = import_doa4_costumes.plan_doa4_layout(names)
        by_name = {name: (host, stem.as_posix()) for name, host, stem in planned}

        # DOA4-only characters excluded.
        self.assertNotIn("cri00", by_name)
        self.assertNotIn("boy00", by_name)
        # Ein primary rows (ein03, hyt00, hyt01) + Hayate variant hyt03 -> hyt01_1 + stock variant ein00 -> s02_0.
        self.assertEqual(by_name["ein03"], ("ein", "costumes/03/00"))
        self.assertEqual(by_name["hyt00"], ("ein", "costumes/03/01"))
        self.assertEqual(by_name["hyt01"], ("ein", "costumes/03/02"))
        self.assertEqual(by_name["hyt03"], ("ein", "costumes/03/02_1"))
        self.assertEqual(by_name["ein00"], ("ein", "costumes/03/s02_0"))
        # Kasumi: kas02 primary row; kas00 (blue) and kas06 (black/gold) attach to stock group 0 without overwriting stock.
        self.assertEqual(by_name["kas02"], ("kas", "costumes/05/00"))
        self.assertEqual(by_name["kas00"], ("kas", "costumes/05/s00_0"))
        self.assertEqual(by_name["kas06"], ("kas", "costumes/05/s00_1"))
        # Hitomi: maid variants on kor02 and recolor on kor00.
        self.assertEqual(by_name["kor00"], ("kor", "costumes/21/00"))
        self.assertEqual(by_name["kor09"], ("kor", "costumes/21/00_1"))
        self.assertEqual(by_name["kor02"], ("kor", "costumes/21/01"))
        self.assertEqual(by_name["kor05"], ("kor", "costumes/21/01_1"))
        self.assertEqual(by_name["kor06"], ("kor", "costumes/21/01_2"))
        self.assertEqual(by_name["kor07"], ("kor", "costumes/21/01_3"))
        # Tengu: tng00 and tng02 attach to stock group 0 alongside DOA2U stock Tengu.
        self.assertEqual(by_name["tng00"], ("tng", "costumes/17/s00_0"))
        self.assertEqual(by_name["tng02"], ("tng", "costumes/17/s00_1"))
        # Columns clear DOA3 Booster Pack stock variants (doa3-ayaa0/1 on 13/s03_0..1, doa3-gena0 on 06/s00_0).
        self.assertEqual(by_name["aya04"], ("aya", "costumes/13/s03_2"))
        self.assertEqual(by_name["gen00"], ("gen", "costumes/06/s00_1"))

    def test_stock_variants_are_valid_unique_and_disjoint_from_doa3_booster(self):
        import import_doa3_costumes

        seen = {}
        for name, (sg, col) in import_doa3_costumes.BOOSTER_STOCK_VARIANTS.items():
            host = costume_format.host_of_doa3(name.removeprefix("doa3-"))
            cid, stock_groups = FIGHTERS[host]
            self.assertTrue(0 <= sg < stock_groups, name)
            self.assertTrue(0 <= col < 8, name)
            seen[(cid, sg, col)] = name
        for name, (sg, col) in import_doa4_costumes.STOCK_VARIANT_OF.items():
            host = import_doa4_costumes.host_of_doa4(name)
            self.assertIsNotNone(host, name)
            cid, stock_groups = FIGHTERS[host]
            self.assertTrue(0 <= sg < stock_groups, name)
            self.assertTrue(0 <= col < 8, name)
            key = (cid, sg, col)
            self.assertNotIn(key, seen, f"{name} collides with {seen.get(key)} at {key}")
            seen[key] = name

    def test_stock_variants_share_rows_with_installed_packs(self):
        occupied = {(9, "s00_0"), (6, "s02_0"), (6, "s02_1")}
        occupied.update((12, f"s00_{i}") for i in range(3))
        occupied.update((7, f"s05_{i}") for i in range(5))
        occupied.update((5, f"s00_{i}") for i in range(1, 4))
        expected = {
            "bas02": "09/s00_1", "gen01": "06/s02_2", "hel00": "07/s05_5",
            "kas00": "05/s00_0", "kas06": "05/s00_4", "lei06": "12/s00_3",
        }
        planned = import_doa4_costumes.plan_doa4_layout(expected, existing_active_keys=occupied)
        self.assertEqual({name: path.relative_to("costumes").as_posix() for name, _, path in planned}, expected)

    def test_stock_fallback_reserves_sibling_and_hair_columns_and_stops_at_eight(self):
        occupied = {(5, "s00_0"), (5, "s00_2h1")}
        for names in (["kas00"], ["kas00", "kas06"]):
            planned = import_doa4_costumes.plan_doa4_layout(names, existing_active_keys=occupied)
            self.assertEqual(planned[0][2].name, "s00_3")
        occupied.add((5, "s00_1"))
        planned = import_doa4_costumes.plan_doa4_layout(["kas00", "kas06"], existing_active_keys=occupied)
        self.assertEqual([path.name for _, _, path in planned], ["s00_3", "s00_4"])
        occupied.update((5, f"s00_{i}") for i in range(3, 8))
        with self.assertRaisesRegex(ValueError, "no free variant column"):
            import_doa4_costumes.plan_doa4_layout(["kas00"], existing_active_keys=occupied)

    def test_layout_offsets_primary_slots_past_existing_mods(self):
        planned = import_doa4_costumes.plan_doa4_layout(
            ["gen02", "kor02", "kor05", "kas00", "kas06"],
            existing_next_slots={6: 2, 21: 3},
        )
        by_name = {name: stem.as_posix() for name, _host, stem in planned}
        # Primary rows start after existing mods; variants follow their shifted parent;
        # stock variants (sGG_C) stay fixed on their stock group.
        self.assertEqual(by_name["gen02"], "costumes/06/02")
        self.assertEqual(by_name["kor02"], "costumes/21/03")
        self.assertEqual(by_name["kor05"], "costumes/21/03_1")
        self.assertEqual(by_name["kas00"], "costumes/05/s00_0")
        self.assertEqual(by_name["kas06"], "costumes/05/s00_1")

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

    def test_texture_rejects_truncated_payload_before_tiled_addresses(self):
        # Craft an 8192x8192 DXT5 TX2D header on a tiny buffer and confirm it
        # fails before tiled_addresses() allocates giant index arrays.
        hsize = 4 + 16 + 32
        blob = bytearray(12 + hsize + 64)
        struct.pack_into(">4sIII", blob, 0, b"XPR2", hsize, 64, 1)
        struct.pack_into(">4sIII", blob, 16, b"TX2D", 20, 32, 0)
        flags = (1 << 31) | ((8192 // 32) << 22)
        loc = 20 | 0x40  # DXT5 + tiled
        dims = 8191 | (8191 << 13)
        swizzle = 0xD10
        struct.pack_into(">4I", blob, 12 + 20 + 16, flags, loc, dims, swizzle)
        xpr = x360.Xpr2.from_bytes("big", bytes(blob))
        with mock.patch.object(x360, "require_numpy"), \
             mock.patch.object(x360, "tiled_addresses", side_effect=AssertionError("should not allocate")):
            with self.assertRaisesRegex(ValueError, "truncated TX2D"):
                x360.texture(xpr, 0)

    def test_fe_grid_continuation_uses_grid_layout_not_chain_layout(self):
        # Build a DOA4 Section-B with a primary kind-2 grid (1x1) followed by a
        # 0xFE continuation that is an oversized 29x25 grid (must be dropped by
        # grid_fits, NOT parsed as a chain at off+0x50).
        sec = bytearray(256)
        # Directory: [kind=2, off=32], [kind=0xFE, off=128], [kind=0xFF, 0]
        struct.pack_into(">II", sec, 0, 2 << 24, 32)
        struct.pack_into(">II", sec, 8, 0xFE << 24, 128)
        struct.pack_into(">II", sec, 16, 0xFF << 24, 0)
        # Primary grid at 32: obj=0 at +4, pins=1 at +6, height=1 at +7, flags=0 at +12
        struct.pack_into(">HBB", sec, 32 + 4, 0, 1, 1)
        # Continuation grid at 128: obj=1 at +4, rows=29 at +6, cols=25 at +7 (too large)
        struct.pack_into(">HBB", sec, 128 + 4, 1, 29, 25)
        cat = b"CAT\0" + struct.pack(">5I", 0, 24, 24 + len(sec), 0, 0) + bytes(sec)
        recs = list(costume_doa4_cloth.records(cat, 0))
        self.assertEqual([(r[0], r[2], r[4]) for r in recs], [(2, 0, 2), (0xFE, 1, 2)])
        model = SimpleNamespace(entries=recs, notes=[])
        kept = costume_doa4_cloth._filter_physics_entries(model)
        self.assertEqual(len(kept), 1)
        self.assertEqual(kept[0][0], 2)
        self.assertIn("dropped 29x25 grid", model.notes)

    @unittest.skipIf(costume_format.np is None, "numpy not installed")
    def test_shadow_fallback_preserves_low_normals_and_supplied_shadows(self):
        np = costume_format.np
        meshes = [SimpleNamespace(vertices=np.zeros((1, 8)), materials=[]) for _ in range(3)]
        meshes[1].vertices[0, 3] = 1
        with mock.patch.object(x360, "meshes", return_value=meshes), \
             mock.patch.object(x360, "world_matrices", return_value=[np.eye(4)] * 3), \
             mock.patch.object(x360, "lists", return_value=({0: 0}, {}, {1: 1}, {2: 2})), \
             mock.patch.object(x360, "commands", return_value=[]), \
             mock.patch.object(x360, "hierarchy", return_value=[]), \
             mock.patch.object(costume_doa4, "records", return_value=[]):
            model = costume_doa4.Costume(SimpleNamespace(name="test"), b"")
        self.assertEqual(list(model.shadow.values()), [0, 1, 2] + [0] * 12)
        self.assertEqual(model.vertices[1][0, 3:6].tolist(), [1, 0, 0])
        self.assertEqual(model.vertices[2][0, 3:6].tolist(), [0, 1, 0])

    @unittest.skipIf(costume_format.np is None, "numpy not installed")
    def test_kind2_angle_table_copies_all_rows_not_columns(self):
        # A kind-2 grid with rows=6 > cols=2 must copy all 6 angle_table entries
        # (matching DOA2.xbe 0x4cad0's rows loop), not truncate to cols=2.
        rows, cols = 6, 2
        rec_off = 32
        len_off = 160
        wid_off = len_off + cols * 4
        ang_off = wid_off + rows * 4
        pts_off = ang_off + rows * 4 + 16
        # 6 pins + (6*2 = 12) cells of (1 vertex node + 1 separator) = 30 vec4s
        ref_off = pts_off + (rows + 2 * rows * cols) * 16
        sec = bytearray(ref_off + rows * cols * 4 + 16)
        struct.pack_into(">II", sec, 0, 2 << 24, rec_off)
        struct.pack_into(">II", sec, 8, 0xFF << 24, 0)
        struct.pack_into(">4BHBB", sec, rec_off, 0, 1, 2, 0, 0, rows, cols)
        struct.pack_into(">I", sec, rec_off + 12, 0x80)
        struct.pack_into(">6I", sec, rec_off + 56, len_off, wid_off, ang_off, pts_off, ref_off, 0)
        for i in range(cols):
            struct.pack_into(">f", sec, len_off + i * 4, 0.04 + 0.01 * i)
        for i in range(rows):
            struct.pack_into(">f", sec, wid_off + i * 4, 0.03 + 0.001 * i)
            struct.pack_into(">I", sec, ang_off + i * 4, 0x1000 * (i + 1))
        for k in range(rows * cols):
            struct.pack_into(">f", sec, pts_off + (rows + 2 * k + 1) * 16, 999.0)
            struct.pack_into(">I", sec, ref_off + k * 4, 0)
        cat = b"CAT\0" + struct.pack(">5I", 0, 24, 24 + len(sec), 0, 0) + bytes(sec)
        recs = list(costume_doa4_cloth.records(cat, 0))
        model = SimpleNamespace(entries=recs, notes=[], cats=[(cat, 0)], shortened=[], shift=None, local=set())
        with mock.patch.object(costume_doa4_cloth, "vertex_indices", side_effect=lambda _m, _o, arr: arr):
            out = costume_doa4_cloth.physics_section(model)
        rec_out = struct.unpack_from("<II", out, 0)[1]
        lt_out, wt_out, at_out = struct.unpack_from("<3I", out, rec_out + 52)
        self.assertGreater(lt_out, 0)
        self.assertEqual(at_out - wt_out, rows * 4)
        self.assertEqual(out[wt_out:at_out], b"".join(
            struct.pack("<f", 0.03 + 0.001 * i) for i in range(rows)
        ))
        self.assertEqual(
            list(struct.unpack_from(f"<{rows}I", out, at_out)),
            [0x1000 * (i + 1) for i in range(rows)],
        )

    def test_layout_enforces_shared_48_pair_limit_across_variants(self):
        # 46 existing pairs for Hitomi (21): kor02 + kor05 fit (48), adding kor06 or stock variant kor03 overflows.
        with self.assertRaisesRegex(ValueError, "48 extra costume pairs"):
            import_doa4_costumes.plan_doa4_layout(
                ["kor02", "kor05", "kor06"],
                existing_next_slots={21: 46},
                existing_pair_counts={21: 46},
            )
        with self.assertRaisesRegex(ValueError, "48 extra costume pairs"):
            import_doa4_costumes.plan_doa4_layout(
                ["kor02", "kor05", "kor03"],
                existing_next_slots={21: 46},
                existing_pair_counts={21: 46},
            )
        # 45 existing pairs: primary kor02 + variant kor05 + stock variant kor03 reach 48 exactly.
        planned = import_doa4_costumes.plan_doa4_layout(
            ["kor02", "kor05", "kor03"],
            existing_next_slots={21: 45},
            existing_pair_counts={21: 45},
        )
        self.assertEqual(
            {name: stem.as_posix() for name, _, stem in planned},
            {"kor02": "costumes/21/45", "kor05": "costumes/21/45_1", "kor03": "costumes/21/s00_0"},
        )

    def test_import_doa4_replaces_legacy_rNN_with_stock_variant_on_reimport(self):
        cat = b"CAT\0" + bytes(20) + bytes([0x90, 1, 0, 0, 0])
        with tempfile.TemporaryDirectory() as tmp:
            mods = Path(tmp) / "mods"
            old_dir = mods / "kas00" / "costumes" / "05"
            old_dir.mkdir(parents=True)
            (old_dir / "r00.xpr").write_bytes(b"OLD_X")
            (old_dir / "r00.cat").write_bytes(b"OLD_C")
            (old_dir / "r00.mcl").write_bytes(b"OLD_M")
            with mock.patch.object(import_doa4_costumes, "require_numpy"), \
                 mock.patch.object(import_doa4_costumes, "collect_doa4_sources", return_value=({"kas00": (b"t", cat)}, {})), \
                 mock.patch.object(import_doa4_costumes, "load_stock_host_data", return_value=({"kas": b"tc"}, {"kas": {}})), \
                 mock.patch.object(import_doa4_costumes, "run_parallel", return_value=[("kas00", b"NEW_X", b"NEW_C", b"NEW_M", [], None)]):
                rc = import_doa4_costumes.import_doa4(tmp, tmp, mods, jobs=1)
            self.assertEqual(rc, 0)
            self.assertFalse((old_dir / "r00.xpr").exists())
            self.assertFalse((old_dir / "r00.cat").exists())
            self.assertFalse((old_dir / "r00.mcl").exists())
            self.assertEqual((old_dir / "s00_0.xpr").read_bytes(), b"NEW_X")
            self.assertEqual((old_dir / "s00_0.cat").read_bytes(), b"NEW_C")
            self.assertEqual((old_dir / "s00_0.mcl").read_bytes(), b"NEW_M")

    def test_import_doa4_only_variant_pulls_missing_primary_and_blocks_orphan_on_failure(self):
        cat = b"CAT\0" + bytes(20) + bytes([0x90, 1, 0, 0, 0])
        bodies = {"kor02": (b"t", cat), "kor05": (b"t", cat)}
        with tempfile.TemporaryDirectory() as tmp:
            mods = Path(tmp) / "mods"
            # On clean install, --only kor05 must include primary kor02.
            seen_tasks = []

            def fake_parallel(_fn, tasks, _jobs):
                seen_tasks.extend(t[0] for t in tasks)
                return [(t[0], b"X", b"C", b"", [], None) for t in tasks]

            with mock.patch.object(import_doa4_costumes, "require_numpy"), \
                 mock.patch.object(import_doa4_costumes, "collect_doa4_sources", return_value=(bodies, {})), \
                 mock.patch.object(import_doa4_costumes, "load_stock_host_data", return_value=({"kor": b"tc"}, {"kor": {}})), \
                 mock.patch.object(import_doa4_costumes, "run_parallel", side_effect=fake_parallel):
                rc = import_doa4_costumes.import_doa4(tmp, tmp, mods, only=["kor05"], jobs=1)
            self.assertEqual(rc, 0)
            self.assertEqual(seen_tasks, ["kor02", "kor05"])
            self.assertTrue((mods / "kor02" / "costumes" / "21" / "00.xpr").is_file())
            self.assertTrue((mods / "kor05" / "costumes" / "21" / "00_1.xpr").is_file())

        with tempfile.TemporaryDirectory() as tmp:
            mods = Path(tmp) / "mods"
            # If primary kor02 fails conversion, variant kor05 must not be published as an orphan.
            results = [
                ("kor02", None, None, None, None, "primary boom"),
                ("kor05", b"X", b"C", b"", [], None),
            ]
            with mock.patch.object(import_doa4_costumes, "require_numpy"), \
                 mock.patch.object(import_doa4_costumes, "collect_doa4_sources", return_value=(bodies, {})), \
                 mock.patch.object(import_doa4_costumes, "load_stock_host_data", return_value=({"kor": b"tc"}, {"kor": {}})), \
                 mock.patch.object(import_doa4_costumes, "run_parallel", return_value=results):
                rc = import_doa4_costumes.import_doa4(tmp, tmp, mods, jobs=1)
            self.assertEqual(rc, 1)
            self.assertFalse((mods / "kor05").exists())

    def test_import_doa4_missing_head_fails_only_affected_costume(self):
        # gen02 includes bone 1 (no head needed); kas02 omits bone 1 (needs kasaa, missing).
        ok_cat = b"CAT\0" + bytes(20) + bytes([0x90, 1, 0, 0, 0])
        needs_head_cat = b"CAT\0" + bytes(20) + bytes([0x90, 0, 0, 0, 0])
        bodies = {"gen02": (b"t", ok_cat), "kas02": (b"t", needs_head_cat)}
        with tempfile.TemporaryDirectory() as tmp:
            mods = Path(tmp) / "mods"
            with mock.patch.object(import_doa4_costumes, "require_numpy"), \
                 mock.patch.object(import_doa4_costumes, "collect_doa4_sources", return_value=(bodies, {})), \
                 mock.patch.object(import_doa4_costumes, "load_stock_host_data", return_value=({"gen": b"tc", "kas": b"tc"}, {"gen": {}, "kas": {}})), \
                 mock.patch.object(import_doa4_costumes, "convert_doa4_costume", return_value=(b"X", b"C", b"", [])):
                rc = import_doa4_costumes.import_doa4(tmp, tmp, mods, jobs=1)
            self.assertEqual(rc, 1)
            self.assertEqual((mods / "gen02" / "costumes" / "06" / "00.xpr").read_bytes(), b"X")
            self.assertFalse((mods / "kas02").exists())

    def test_publish_mod_dir_preserves_old_pair_on_write_failure(self):
        with tempfile.TemporaryDirectory() as tmp:
            mods = Path(tmp) / "mods"
            rel = Path("costumes", "06", "00")
            import_doa4_costumes._publish_mod_dir(mods, "gen02", rel, b"OLD_XPR", b"OLD_CAT", b"")
            orig_write = costume_format.write_if_changed

            def fail_on_cat(path, data):
                if Path(path).suffix == ".cat":
                    raise OSError("disk full")
                return orig_write(path, data)

            with mock.patch.object(costume_format, "write_if_changed", side_effect=fail_on_cat):
                with self.assertRaises(OSError):
                    import_doa4_costumes._publish_mod_dir(mods, "gen02", rel, b"NEW_XPR", b"NEW_CAT", b"")
            # Old matching pair remains untouched and no staging dir is left behind.
            self.assertEqual((mods / "gen02" / rel).with_suffix(".xpr").read_bytes(), b"OLD_XPR")
            self.assertEqual((mods / "gen02" / rel).with_suffix(".cat").read_bytes(), b"OLD_CAT")
            self.assertEqual([p.name for p in mods.iterdir()], ["gen02"])

    def test_make_cat_shortens_physics_before_morph_room_check(self):
        # First call (max_links=16) exceeds both physics pool and CAT room;
        # second call (max_links=15) fits pool and leaves enough room for morphs.
        def fake_physics(model):
            if model.max_links >= 16:
                # 51 chains of 16 links -> 51 * 16 * 0x40 = 52224 > 51200,
                # plus large dummy body that would blow CAT_LIMIT if not shortened first.
                head = bytearray(8 * 52 + 52)
                for i in range(51):
                    struct.pack_into("<II", head, 8 * i, 1, 8 * 52 + i)
                    head[8 * 52 + i] = 16
                struct.pack_into("<I", head, 8 * 51, 0xFF)
                return bytes(head) + bytes(costume_doa4.CAT_LIMIT)
            model.shortened.append("16>15")
            return struct.pack("<I", 0xFF)

        model = SimpleNamespace(
            high={}, low={}, extra={1: [], 9: []},
            shadow={b: 0 for b in range(15)}, notes=[], shortened=[],
        )
        with mock.patch.object(costume_doa4, "apa_block", return_value=b"\0" * 4), \
             mock.patch.object(costume_doa4, "physics_section", side_effect=fake_physics), \
             mock.patch.object(costume_doa4, "joint_section", return_value=b""), \
             mock.patch.object(costume_doa4, "morph_sets", return_value=[]), \
             mock.patch.object(costume_doa4, "_pack_doa4_apv", return_value=b"\0" * 16):
            cat = costume_doa4.make_cat(model, struct.pack("<I", 0x20))
        self.assertLessEqual(len(cat), costume_doa4.CAT_LIMIT)
        self.assertEqual(model.max_links, 15)
        self.assertIn("chains 16>15", model.notes)

    @unittest.skipIf(costume_format.np is None, "numpy not installed")
    def test_weld_morph_vertices_preserves_draws_and_every_pose(self):
        np = costume_format.np
        vertices = np.zeros((7, 8), dtype=np.float32)
        vertices[3, 6] = 1  # UV seam
        vertices[4, 3] = 1  # normal seam
        vertices[6, 0] = 1  # outside the morph
        poses = np.zeros((2, 6, 6), dtype=np.float32)
        poses[1, 2, 0] = 1
        poses[1, 5, 3] = 1
        indices = np.array([0, 2, 3, -1, 1, 4, 5, 6])
        mat = SimpleNamespace(indices=indices.copy())
        model = SimpleNamespace(vertices=[vertices], mesh=[SimpleNamespace(materials=[mat])],
                                cats=[], entries=[], joint={})
        sets = [(0x80000000, np.arange(6), poses)]
        self.assertEqual(costume_doa4._weld_morph_vertices(model, sets), 1)
        mesh, vi, values = sets[0]
        self.assertEqual(mesh, 0x80000000)
        self.assertEqual(mat.indices.tolist(), [0, 1, 2, -1, 0, 3, 4, 5])
        np.testing.assert_array_equal(model.vertices[0][mat.indices], vertices[indices])
        restored = np.zeros((2, 6, 6), dtype=np.float32)
        restored[:, vi] = values
        np.testing.assert_array_equal(restored[:, [0, 0, 1, 2, 3, 4]], poses)

    @unittest.skipIf(costume_format.np is None, "numpy not installed")
    def test_weld_skips_meshes_with_other_vertex_references(self):
        np = costume_format.np
        model = SimpleNamespace(cats=[], entries=[(1, 0, 1)], joint={0: 0})
        sets = [(obj, np.arange(2), np.zeros((2, 2, 3))) for obj in (0, 1, 2, 2)]
        self.assertEqual(costume_doa4._weld_morph_vertices(model, sets), 0)
        model.cats = [(bytes(20) + struct.pack(">I", 24), 0)]
        self.assertEqual(costume_doa4._weld_morph_vertices(model, sets[-1:]), 0)

    def test_halve_texture_mentions_pillow_version_on_compressed_size_mismatch(self):
        class FakeImg:
            def resize(self, *_args, **_kwargs):
                return self

            def save(self, buf, *_args, **_kwargs):
                # Emulate older Pillow writing uncompressed 4x4 RGBA (64 bytes) instead of DXT5 (16 bytes).
                buf.write(bytes(128 + 64))

        fake_image_mod = SimpleNamespace(
            frombytes=lambda *_a, **_kw: FakeImg(),
            Resampling=SimpleNamespace(LANCZOS=1),
        )
        fake_pil = SimpleNamespace(Image=fake_image_mod)
        with mock.patch.dict("sys.modules", {"PIL": fake_pil, "PIL.Image": fake_image_mod}):
            with self.assertRaisesRegex(ValueError, r"Pillow>=11\.2\.1"):
                costume_doa4._halve_texture((15, 8, 8, bytes(64)))

    def test_layout_uses_free_rows_below_47_and_resolves_loose_variant_against_installed_primary(self):
        # Row 47 occupied alone -> kas02 allocates free row 00 while honoring 48-pair budget.
        planned = import_doa4_costumes.plan_doa4_layout(
            ["kas02"],
            existing_next_slots={5: 48},
            existing_occupied_slots={5: {47}},
            existing_pair_counts={5: 1},
        )
        self.assertEqual(planned[0][2].as_posix(), "costumes/05/00")

        # Loose folder containing only kor05 resolves against installed kor02 primary at 21/03.
        cat = b"CAT\0" + bytes(20) + bytes([0x90, 1, 0, 0, 0])
        with tempfile.TemporaryDirectory() as tmp:
            mods = Path(tmp) / "mods"
            p = mods / "kor02" / "costumes" / "21" / "03.xpr"
            p.parent.mkdir(parents=True)
            p.write_bytes(b"P_X")
            p.with_suffix(".cat").write_bytes(b"P_C")
            with mock.patch.object(import_doa4_costumes, "require_numpy"), \
                 mock.patch.object(import_doa4_costumes, "collect_doa4_sources", return_value=({"kor05": (b"t", cat)}, {})), \
                 mock.patch.object(import_doa4_costumes, "load_stock_host_data", return_value=({"kor": b"tc"}, {"kor": {}})), \
                 mock.patch.object(import_doa4_costumes, "run_parallel", return_value=[("kor05", b"VX", b"VC", b"", [], None)]):
                rc = import_doa4_costumes.import_doa4(tmp, tmp, mods, jobs=1)
            self.assertEqual(rc, 0)
            self.assertEqual((mods / "kor05" / "costumes" / "21" / "03_1.xpr").read_bytes(), b"VX")

    def test_import_doa4_applies_only_before_capacity_check(self):
        cat = b"CAT\0" + bytes(20) + bytes([0x90, 1, 0, 0, 0])
        bodies = {"kor02": (b"t", cat), "kor05": (b"t", cat)}
        with tempfile.TemporaryDirectory() as tmp:
            mods = Path(tmp) / "mods"
            # 47 existing Hitomi pairs (00..46): 1 pair remains, so --only kor02 must succeed
            # even though kor05 is also in the source!
            for s in range(47):
                p = mods / "full" / "costumes" / "21" / f"{s:02d}.xpr"
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_bytes(b"X")
                p.with_suffix(".cat").write_bytes(b"C")
            with mock.patch.object(import_doa4_costumes, "require_numpy"), \
                 mock.patch.object(import_doa4_costumes, "collect_doa4_sources", return_value=(bodies, {})), \
                 mock.patch.object(import_doa4_costumes, "load_stock_host_data", return_value=({"kor": b"tc"}, {"kor": {}})), \
                 mock.patch.object(import_doa4_costumes, "run_parallel", return_value=[("kor02", b"X2", b"C2", b"", [], None)]):
                rc = import_doa4_costumes.import_doa4(tmp, tmp, mods, only=["kor02"], jobs=1)
            self.assertEqual(rc, 0)
            self.assertEqual((mods / "kor02" / "costumes" / "21" / "47.xpr").read_bytes(), b"X2")

    def test_morph_sets_handles_one_sided_hand_mpp_slots(self):
        if costume_format.np is None:
            self.skipTest("numpy not installed")
        np = costume_format.np
        # Left-hand-only MPP (slot 0 missing, slot 1 present): slot 0 uses static fallback,
        # slot 1 gets 0x80000000 mirror bit and negated X coordinates.
        model = SimpleNamespace(
            name="gen02",
            high={11: 10, 5: 11, 1: 12, 0: 13},
            vertices={
                10: np.array([[1.0, 2.0, 3.0, 0.0, 1.0, 0.0, 0.0, 0.0]], dtype=np.float32),
                11: np.array([[1.0, 2.0, 3.0, 0.0, 1.0, 0.0, 0.0, 0.0]], dtype=np.float32),
            },
            notes=[],
        )
        fake_apv = [(0, 0, None, [None, None], None, None), (0, 1, None, [None, None], None, None)]
        src_poses = np.array([[[2.0, 3.0, 4.0, 0.5, 0.0, 0.0]]], dtype=np.float32)

        def fake_info(_m, slot):
            return (0, 0, 11) if slot == 1 else None

        with mock.patch.object(costume_doa4, "apv_sets", return_value=fake_apv), \
             mock.patch.object(costume_doa4, "mpp_info", side_effect=fake_info), \
             mock.patch.object(costume_doa4, "pose_keys", return_value=[0, 0]), \
             mock.patch.object(costume_doa4, "mpp", return_value=(np.array([0]), np.array([0]), src_poses)):
            sets = costume_doa4.morph_sets(model, b"")
        self.assertEqual(len(sets), 2)
        self.assertEqual(sets[0][0], 10)
        self.assertEqual(sets[1][0], 11 | 0x80000000)
        self.assertTrue(np.allclose(sets[1][2][0, 0], [-2.0, 3.0, 4.0, -0.5, 0.0, 0.0]))

    def test_preserved_rows_reserved_first_mismatched_parent_rejected_and_trailing_restart_skipped(self):
        # kor02 preserved at 21/00 + new kor00 (sorts first): kor02 keeps 00, kor00 gets 01.
        planned = import_doa4_costumes.plan_doa4_layout(
            ["kor00", "kor02"],
            preserve_primary_slots={"kor02": (21, 0)},
        )
        self.assertEqual(
            {name: rel.as_posix() for name, _, rel in planned},
            {"kor00": "costumes/21/01", "kor02": "costumes/21/00"},
        )

        # Installed mods/kor02 belonging to Kasumi (05) must NOT be accepted as Hitomi (21) parent.
        with self.assertRaisesRegex(ValueError, "fighter 05"):
            import_doa4_costumes.plan_doa4_layout(
                ["kor05"],
                existing_mod_slots={"kor02": (5, 3)},
            )

        if costume_format.np is not None:
            np = costume_format.np
            verts = np.array([
                [0.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0],
                [1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0],
                [0.0, 1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0],
            ], dtype=np.float32)
            # Trailing -1 (0xFFFF restart) produces an empty tail span that stitch() must skip.
            stitched = costume_doa4.stitch(verts, np.array([0, 1, 2, -1], dtype=np.int32))
            self.assertEqual(len(costume_doa4.triangles(stitched)), 1)

    def test_christie_doa4_layout_tag8_skeleton_and_receipt(self):
        self.assertIsNone(import_doa4_costumes.host_of_doa4("cri00"))
        self.assertEqual(import_doa4_costumes.host_of_doa4("cri00", include_christie=True), "cri")
        planned = import_doa4_costumes.plan_doa4_layout(
            ["cri00", "cri01", "cri04", "cri05", "cri06", "kas06"],
            include_christie=True,
        )
        by_name = {name: (host, stem.as_posix()) for name, host, stem in planned}
        self.assertEqual(by_name["cri00"], ("cri", "costumes/20/00"))
        self.assertEqual(by_name["cri01"], ("cri", "costumes/20/01"))
        self.assertEqual(by_name["cri04"], ("cri", "costumes/20/02"))
        self.assertEqual(by_name["cri05"], ("cri", "costumes/20/03"))
        self.assertEqual(by_name["cri06"], ("cri", "costumes/20/04"))
        self.assertEqual(by_name["kas06"], ("kas", "costumes/05/s00_1"))

        # tag8_skeleton extracts the 0x180-byte tag-8 block from a synthetic 0x20 CAT.
        skel = bytes((i & 0xFF) for i in range(0x180))
        cat = bytearray(0x14 + 0x20 + 0x180)
        struct.pack_into("<5I", cat, 0, 0x20, 0x14, len(cat), len(cat), len(cat))
        struct.pack_into("<2I", cat, 0x14, 0x20, 8)
        cat[0x34:0x34 + 0x180] = skel
        self.assertEqual(costume_doa4.tag8_skeleton(bytes(cat)), skel)

        # End-to-end import_doa4 with private/christie/cos00.cat loads Christie and writes receipt.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            disc = root / "private" / "play-disc"
            cri_dir = root / "private" / "christie"
            cri_dir.mkdir(parents=True)
            (cri_dir / "cos00.cat").write_bytes(bytes(cat))
            out_dir = root / "mods"
            fake_sources = ({"cri00": (b"t", b"c"), "kas06": (b"t", b"c")}, {"criaa": (b"t", b"c")})
            fake_results = [
                ("cri00", b"XPR0", b"CAT0", b"", [], None),
                ("kas06", b"XPR0", b"CAT0", b"", [], None),
            ]
            with mock.patch.object(import_doa4_costumes, "require_numpy"), \
                 mock.patch.object(import_doa4_costumes, "collect_doa4_sources", return_value=fake_sources) as coll, \
                 mock.patch.object(import_doa4_costumes, "load_stock_host_data", return_value=({"kor": b"k", "kas": b"k"}, {"kor": {}, "kas": {}})) as load_stock, \
                 mock.patch.object(import_doa4_costumes, "run_parallel", return_value=fake_results):
                rc = import_doa4_costumes.import_doa4(root / "doa4.iso", disc, out_dir, jobs=1)
            self.assertEqual(rc, 0)
            coll.assert_called_once_with(root / "doa4.iso", include_christie=True)
            self.assertEqual(set(load_stock.call_args.args[1]), {"kor", "kas"})
            self.assertTrue((out_dir / "cri00" / "costumes" / "20" / "00.xpr").is_file())
            receipt = json.loads((out_dir / import_doa4_costumes.RECEIPT_NAME).read_text(encoding="utf-8"))
            self.assertEqual(receipt, {"christie": True, "layout": import_doa4_costumes.RECEIPT_LAYOUT})

    def test_hand_normal_comparison_sparse_tips_recolor_conflicts_and_early_only_filter(self):
        # Standalone recolors retain their exact parent and column.
        with self.assertRaisesRegex(ValueError, "conflicts with another active mod"):
            import_doa4_costumes.plan_doa4_layout(
                ["kor05"],
                existing_mod_slots={"kor02": (21, 3)},
                existing_active_keys={(21, "03_1")},
            )

        # Non-canonical single-digit installed primary (3.xpr) does not satisfy canonical 03 dependency.
        with tempfile.TemporaryDirectory() as tmp:
            mods = Path(tmp) / "mods"
            bad = mods / "kor02" / "costumes" / "21" / "3.xpr"
            bad.parent.mkdir(parents=True)
            bad.write_bytes(b"X")
            bad.with_suffix(".cat").write_bytes(b"C")
            self.assertNotIn("kor02", costume_format.find_mod_primary_slots(mods))

            # --only filters before reading payloads from a loose folder (corrupt/unreadable sibling untouched).
            src = Path(tmp) / "src"
            src.mkdir()
            (src / "gen02.tpr").write_bytes(b"GOOD_T")
            (src / "gen02.cat").write_bytes(b"GOOD_C")
            (src / "genaa.tpr").write_bytes(b"HEAD_T")
            (src / "genaa.cat").write_bytes(b"HEAD_C")
            (src / "kas02.tpr").write_bytes(b"BAD_T")
            (src / "kas02.cat").write_bytes(b"BAD_C")
            orig_read = Path.read_bytes

            def guarded_read(p):
                if p.stem.lower().startswith("kas"):
                    raise OSError("unselected file should not be read")
                return orig_read(p)

            with mock.patch.object(Path, "read_bytes", guarded_read):
                bodies, heads = import_doa4_costumes.collect_doa4_sources(src, only={"gen02"})
            self.assertEqual(set(bodies), {"gen02"})
            self.assertEqual(set(heads), {"genaa"})

        if costume_format.np is not None:
            np = costume_format.np
            # Sparse hand with only 2 vertices still produces a finite 12-float descriptor.
            rest = np.array([[0.1, 0.0, 0.0], [0.2, 0.0, 0.05]], dtype=np.float32)
            pose = np.array([[0.1, 0.02, 0.0], [0.2, 0.04, 0.05]], dtype=np.float32)
            desc = costume_doa4.hand_motion(pose, rest)
            self.assertEqual(desc.shape, (12,))
            self.assertTrue(np.isfinite(desc).all())

            # Two 6-channel hand MPPs matching in position but differing in pose-1 normals do NOT share APV values.
            rposes = np.array([
                [[1.0, 2.0, 3.0, 0.0, 1.0, 0.0]],
                [[1.0, 2.5, 3.0, 0.0, 1.0, 0.0]],
            ], dtype=np.float32)
            lposes = np.array([
                [[-1.0, 2.0, 3.0, 0.0, 1.0, 0.0]],
                [[-1.0, 2.5, 3.0, 0.0, 0.0, 1.0]],  # normal differs at pose 1
            ], dtype=np.float32)
            model = SimpleNamespace(high={11: 10, 5: 11})

            def fake_mpp(_m, slot):
                return (np.array([0]), np.array([0]), rposes if slot == 0 else lposes)

            with mock.patch.object(costume_doa4, "mpp", side_effect=fake_mpp):
                out = list(costume_doa4.hand_sets(model, [0, 1]))
            self.assertEqual(len(out), 2)
            self.assertFalse(np.allclose(out[0][2], out[1][2]))

    def test_pr571_both_hands_merge_exact_conflicts_lazy_head_and_christie_skip(self):
        # 1. Exact destination key checks on preserved and new primaries.
        # Variant 03_1 alone does NOT block preserving primary 03.
        planned = import_doa4_costumes.plan_doa4_layout(
            ["kor02"],
            preserve_primary_slots={"kor02": (21, 3)},
            existing_occupied_slots={21: {3}},
            existing_active_keys={(21, "03_1")},
        )
        self.assertEqual(planned[0][2].as_posix(), "costumes/21/03")
        # Exact primary key 03 in another mod blocks preserving primary 03 instead of silently moving it.
        with self.assertRaisesRegex(ValueError, "conflicts with another active mod"):
            import_doa4_costumes.plan_doa4_layout(
                ["kor02"],
                preserve_primary_slots={"kor02": (21, 3)},
                existing_active_keys={(21, "03")},
            )
        # Stray active key 00 (e.g. .cat only, not in occupied) is skipped when allocating a new primary.
        planned_new = import_doa4_costumes.plan_doa4_layout(
            ["kor02"],
            existing_active_keys={(21, "00")},
        )
        self.assertEqual(planned_new[0][2].as_posix(), "costumes/21/01")

        # 2. Separate head is not read when selected body already has bone 1 in its high list.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "src"
            src.mkdir()
            (src / "gen02.tpr").write_bytes(b"BODY_T")
            (src / "gen02.cat").write_bytes(b"BODY_C")
            (src / "genaa.tpr").write_bytes(b"HEAD_T")
            (src / "genaa.cat").write_bytes(b"HEAD_C")
            orig_read = Path.read_bytes

            def fail_head(p):
                if p.stem.lower() == "genaa":
                    raise OSError("unneeded head should not be read")
                return orig_read(p)

            with mock.patch.object(import_doa4_costumes.x360, "lists", return_value=({1: 0}, {}, {})), \
                 mock.patch.object(Path, "read_bytes", fail_head):
                bodies, heads = import_doa4_costumes.collect_doa4_sources(src, only={"gen02"})
            self.assertEqual(set(bodies), {"gen02"})
            self.assertEqual(heads, {})

            # 3. Non-Christie --only skips truncated private/christie/cos00.cat; Christie --only still validates it.
            disc = root / "private" / "play-disc"
            cri_dir = root / "private" / "christie"
            cri_dir.mkdir(parents=True)
            (cri_dir / "cos00.cat").write_bytes(b"BAD")
            out_dir = root / "mods"
            with mock.patch.object(import_doa4_costumes, "require_numpy"), \
                 mock.patch.object(import_doa4_costumes, "collect_doa4_sources", return_value=({"gen02": (b"t", b"c")}, {})), \
                 mock.patch.object(import_doa4_costumes, "load_stock_host_data", return_value=({"gen": b"g"}, {"gen": {}})), \
                 mock.patch.object(import_doa4_costumes, "run_parallel", return_value=[("gen02", b"X", b"C", b"", [], None)]):
                rc = import_doa4_costumes.import_doa4(root / "doa4.iso", disc, out_dir, only=["gen02"], jobs=1)
            self.assertEqual(rc, 0)
            with mock.patch.object(import_doa4_costumes, "require_numpy"):
                with self.assertRaises(ValueError):
                    import_doa4_costumes.import_doa4(root / "doa4.iso", disc, out_dir, only=["cri00"], jobs=1)

        # 4. drop_hand_pose groups and ranks poses using both hands.
        if costume_format.np is not None:
            np = costume_format.np
            right = np.array([
                [[1.0, 0.0, 0.0]],
                [[1.0, 10.0, 0.0]],
                [[1.0, 10.0, 0.0]],
                [[1.0, 11.0, 0.0]],
            ], dtype=np.float32)
            left = np.array([
                [[1.0, 0.0, 0.0]],
                [[1.0, 100.0, 0.0]],
                [[1.0, 200.0, 0.0]],
                [[1.0, 210.0, 0.0]],
            ], dtype=np.float32)
            sets = [(0, np.array([0]), right.copy()), (1, np.array([0]), left.copy())]
            self.assertTrue(costume_doa4.drop_hand_pose(sets))
            # Key 3 (R=11, L=210) must merge into key 2 (R=10, L=200), NOT key 1 (R=10, L=100).
            self.assertTrue(np.allclose(sets[1][2][3], left[2]))

            # 5. _halve_texture performs a true 2x2 box downsample for uncompressed ARGB (fmt == 6).
            row0 = np.array([[0, 0, 0, 0], [0, 0, 0, 0], [100, 100, 100, 100], [100, 100, 100, 100]], dtype="u1")
            row1 = np.array([[20, 20, 20, 20], [20, 20, 20, 20], [200, 200, 200, 200], [200, 200, 200, 200]], dtype="u1")
            img4x2 = np.stack([row0, row1], axis=0)  # (h=2, w=4, 4)
            fmt, w, h, halved = costume_doa4._halve_texture((6, 4, 2, img4x2.tobytes()))
            self.assertEqual((fmt, w, h), (6, 2, 1))
            got = np.frombuffer(halved, "u1").reshape(1, 2, 4)
            self.assertEqual(got[0, 0].tolist(), [10, 10, 10, 10])
            self.assertEqual(got[0, 1].tolist(), [150, 150, 150, 150])

            # 6. quantize returns 0 (not NaN/garbage) for all-zero weight rows.
            import costume_doa4_rig
            q = costume_doa4_rig.quantize(np.array([[0.0, 0.0, 0.0], [0.25, 0.75, 0.0]], dtype=np.float32))
            self.assertEqual(q.tolist(), [0, 12])

        # 7. _remove_stale_costumes preserves unrelated files in a colliding mod folder.
        with tempfile.TemporaryDirectory() as tmp:
            out_dir = Path(tmp) / "mods"
            mod_dir = out_dir / "kas00"
            (mod_dir / "costumes" / "00").mkdir(parents=True)
            (mod_dir / "costumes" / "00" / "r00.xpr").write_bytes(b"OLD")
            (mod_dir / "README.txt").write_text("user notes", encoding="utf-8")
            import_doa4_costumes._remove_stale_costumes(out_dir, "kas00")
            self.assertFalse((mod_dir / "costumes" / "00" / "r00.xpr").exists())
            self.assertTrue((mod_dir / "README.txt").exists())

        # 8. pose_keys handles Kasumi slot 1 without KeyError.
        class _DummyKas:
            name = "kas06"
            body_cat = b""

        with mock.patch.object(costume_doa4, "mpp_info", return_value=(0, 0, 0, 0, 5)), \
             mock.patch.object(costume_doa4, "pose_tables", return_value=[([(1, 1)], {}), ([], {}), ([], {})]):
            keys = costume_doa4.pose_keys(_DummyKas(), b"", 1, 3)
        self.assertEqual(len(keys), 3)
        self.assertEqual(keys[0], 0)

    def test_tengu_tag10_effect_pack_roundtrip_and_limits(self):
        if costume_format.np is None:
            self.skipTest("numpy not installed")
        np = costume_format.np

        # Build a synthetic stock template CAT (with tag 0x10) and XPR0 carrying
        # a slot-1 24B/vtx wind cone (with 0x888 sentinel stage) and a slot-0 32B/vtx quad.
        tag10_ids = [0, 1, 0, 0, 0, 0, 0, 1, 1, 1, 1, 0, 0, 0]
        cat_section = bytearray(0x40)
        struct.pack_into("<2I", cat_section, 0, 2, 0xFFFFFFFF)
        struct.pack_into("<2I", cat_section, 8, 0x40, 0x10)
        cat_section.extend(bytes(tag10_ids))
        cat_section += bytes(-len(cat_section) % 4)
        sec_end = 20 + len(cat_section)
        tmpl_cat = struct.pack("<5I", 0x20, 20, sec_end, sec_end, sec_end) + cat_section

        self.assertEqual(costume_doa4.tag10_objects(tmpl_cat), tag10_ids)
        self.assertIsNone(costume_doa4.tag10_objects(struct.pack("<5I", 0x20, 20, 28, 28, 28) + bytes(8)))
        self.assertEqual(costume_doa4.load_stock_effect_packs(Path("unused"), {"kas": b"not-tag10"}), {})

        vb0 = b"".join(struct.pack("<3fI2f", float(k), 1.0, 0.0, 0x20202020, 0.25 * k, 0.5) for k in range(3))
        vb1 = b"".join(struct.pack("<8f", float(k), 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 1.0) for k in range(4))
        tex0 = bytes(range(16))  # 4x4 DXT5 (fmt=15, 16 bytes)
        tex1 = bytes(range(16, 32))

        def build_stock_obj(slot_idx, nv, idx_seq, tex_stages, tail_word0):
            mats = bytearray()
            mats += struct.pack("<4I", 0x80000001, 0x80 + 16 * len(tex_stages), 0, 0)
            mats += struct.pack("<4f", 0.0, 0.0, 0.0, 1.0)
            mats += struct.pack("<17f3I", *([1.0] * 12 + [0.0] * 5), len(tex_stages), 0, 0xFF000000)
            for st in tex_stages:
                mats += struct.pack("<4I", *st)
            mats += struct.pack("<4I", tail_word0, 0, len(idx_seq) - 2, 2)
            head = bytearray(0xA0)
            struct.pack_into("<4s3I", head, 0, b"OBJ\0", 0, 4, len(idx_seq))
            struct.pack_into("<4f", head, 16, 0.0, 0.0, 0.0, 2.5)
            idx_rel = len(head) + len(mats) + 8
            struct.pack_into("<4I", head, 0x20 + 16 * slot_idx, nv, 0, len(idx_seq), idx_rel)
            return head + mats + struct.pack("<II", 0, 0x12345678) + np.asarray(idx_seq, "<u2").tobytes()

        raw_o0 = build_stock_obj(1, 3, [0, 1, 2], [(0, 0, 1, 0x400), (0x888, 0, 0xA, 0)], (1 << 16) | 24)
        raw_o1 = build_stock_obj(0, 4, [0, 1, 2, 3], [(1, 0, 1, 0x400)], 32)
        blob = bytearray(0x28 + 2 * 4)
        struct.pack_into("<4s3I", blob, 0, b"XPR0", 0, 0, 0x80000000)
        struct.pack_into("<4s4I", blob, 20, b"MDL\0", 2, 2, 0, 2)
        data = bytearray()
        directory = bytearray()
        fix = []
        for idx, (raw_o, slot_idx, vb) in enumerate(((raw_o0, 1, vb0), (raw_o1, 0, vb1))):
            at = len(blob)
            struct.pack_into("<I", blob, 0x28 + 4 * idx, at)
            o_buf = bytearray(raw_o)
            slot_pos = 0x20 + 16 * slot_idx
            struct.pack_into("<I", o_buf, slot_pos + 4, len(data))
            struct.pack_into("<I", o_buf, slot_pos + 12, at + costume_format.u32(o_buf, slot_pos + 12))
            fix.append(at + slot_pos + 4)
            directory += struct.pack("<3I", 0x800001, len(data), 0)
            data += vb
            blob += o_buf
        blob += bytes(-len(blob) % 4)
        struct.pack_into("<I", blob, 16, len(blob) - 20)
        fmt_4x4_dxt5 = 0x10029 | (15 << 8) | (2 << 20) | (2 << 24)
        for raw_t in (tex0, tex1):
            data += bytes(-len(data) % 128)
            directory += struct.pack("<5I", 0x40001, len(data), 0, fmt_4x4_dxt5, 0)
            data += raw_t
        blob += directory + b"\xff" * 4
        blob += bytes(-len(blob) % 2048)
        data += bytes(-len(data) % 2048)
        for p in fix:
            struct.pack_into("<I", blob, p, costume_format.u32(blob, p) + len(blob))
        struct.pack_into("<II", blob, 4, len(blob) + len(data), len(blob))
        tmpl_xpr = bytes(blob + data)

        pack = costume_doa4.stock_effect_pack(tmpl_cat, tmpl_xpr)
        self.assertIsNotNone(pack)
        self.assertEqual(len(pack.objects), 2)
        self.assertEqual(len(pack.textures), 2)
        self.assertEqual(pack.tag10_local, tuple(tag10_ids))

        # Attach to a minimal converted DOA4 model and verify XPR + CAT outputs.
        verts = np.array([
            [0.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0],
            [1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 1.0, 0.0],
            [0.0, 1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 1.0],
        ], dtype="<f4")
        mat = SimpleNamespace(
            indices=np.array([0, 1, 2], dtype=np.int32),
            texture=0,
            blend=False,
            cull=0,
            colors=[1.0] * 12 + [0.0],
        )
        model = SimpleNamespace(
            name="tng00",
            base=1,
            mesh=[SimpleNamespace(materials=[mat])],
            vertices=[verts],
            world=[np.eye(4)],
            bone={0: 0},
            textures={(0, 0): (15, 4, 4, bytes(16))},
            high={0: 0},
            low={0: 0},
            shadow={b: 0 for b in range(15)},
            extra={1: [], 9: []},
            notes=[],
            shortened=[],
            reduced=[],
            effect_pack=pack,
        )
        out_xpr = costume_doa4.make_xpr(model)
        res, _mdl, _mdlsize, objs = costume_format.parse_xpr(out_xpr)
        hdr = costume_format.u32(out_xpr, 8)
        vbs = [costume_format.u32(out_xpr, p + 4) for k, p, _ in res if k == 0]
        texs = [p for k, p, _ in res if k == 4]
        self.assertEqual(len(objs), 3)
        self.assertEqual(len(vbs), 3)
        self.assertEqual(len(texs), 3)
        # Effect OBJ 1 (slot 1, 24B/vtx) preserves VB bytes, remaps tex 0 -> 1, keeps 0x888 sentinel.
        n1, at1, c1, p1 = objs[1].slots[1]
        self.assertEqual((n1, c1), (3, 3))
        self.assertEqual(at1, hdr + vbs[1])
        self.assertEqual(out_xpr[at1:at1 + len(vb0)], vb0)
        self.assertEqual([t[0] for t in objs[1].mats[0].tex], [1, 0x888])
        self.assertEqual(np.frombuffer(out_xpr, "<u2", c1, p1).tolist(), [0, 1, 2])
        # Effect OBJ 2 (slot 0, 32B/vtx) preserves VB bytes and remaps tex 1 -> 2.
        n2, at2, c2, p2 = objs[2].slots[0]
        self.assertEqual((n2, c2), (4, 4))
        self.assertEqual(at2, hdr + vbs[2])
        self.assertEqual(out_xpr[at2:at2 + len(vb1)], vb1)
        self.assertEqual([t[0] for t in objs[2].mats[0].tex], [2])

        # make_cat emits tag 0x10 shifted by len(model.mesh) == 1, and rejects >128 slot indices.
        with mock.patch.object(costume_doa4, "apa_block", return_value=b"\x00" * 16), \
             mock.patch.object(costume_doa4, "physics_section", return_value=b"\x00" * 16), \
             mock.patch.object(costume_doa4, "physics_pool_bytes", return_value=0), \
             mock.patch.object(costume_doa4, "joint_section", return_value=b"\x00" * 4), \
             mock.patch.object(costume_doa4, "morph_sets", return_value=[]), \
             mock.patch.object(costume_doa4, "_fit_morphs", return_value=b""):
            out_cat = costume_doa4.make_cat(model, tmpl_cat)
            self.assertEqual(costume_doa4.tag10_objects(out_cat), [1 + i for i in tag10_ids])
            model.mesh = [SimpleNamespace(materials=[mat])] * 127
            with self.assertRaisesRegex(ValueError, "128-object"):
                costume_doa4.make_cat(model, tmpl_cat)

    def _make_mat_override_cat(self, records, *, include_apa=True, terminator=0xFFFF, prefix=b""):
        sec_a = bytearray(24)
        if include_apa:
            sec_a += b"\x00apa\x00\x00\x00\x03" + bytes(12)
        sec_a += prefix
        for tag, floats in records:
            sec_a += struct.pack(">HHIHH13f", 3, 3, tag, 0xFFFF, 15, *floats)
        sec_a += struct.pack(">H", terminator) + bytes(62)
        cat = bytearray(sec_a)
        struct.pack_into(">4sIIIII", cat, 0, b"CAT\0", len(sec_a), len(sec_a), 0, 0, 0)
        return bytes(cat)

    def test_material_overrides_parses_section_a_and_rejects_malformed(self):
        first = (0.1, 0.2, 0.3, 0.0, 0.4, 0.5, 0.6, 0.0, 0.7, 0.8, 0.9, 0.0, 2.0)
        second = (0.8, 0.2, 0.1, 0.0, 1.0, 1.0, 1.0, 0.0, 2.1, 0.0, 0.3, 0.0, 3.0)
        # Include an aligned false 0x00030003 match before the real table and a high tag byte.
        cat = self._make_mat_override_cat(
            [(0xFF4D001A, first), (0x0033334D, first), (0x004D001A, second)],
            prefix=b"\x00\x03\x00\x03" + bytes(8),
        )
        parsed = x360.material_overrides(cat)
        self.assertEqual(set(parsed), {0x004D001A, 0x0033334D})
        for got, exp in zip(parsed[0x004D001A], second, strict=True):
            self.assertAlmostEqual(got, exp, places=6)

        # Missing terminator, non-finite float, or non-DOA4 CAT returns {}.
        self.assertEqual(x360.material_overrides(self._make_mat_override_cat([(0x004D001A, first)], terminator=0)), {})
        bad = list(first)
        bad[0] = float("nan")
        self.assertEqual(x360.material_overrides(self._make_mat_override_cat([(0x004D001A, tuple(bad))])), {})
        self.assertEqual(x360.material_overrides(b"NOTC" + bytes(128)), {})

    @unittest.skipIf(costume_format.np is None, "numpy not installed")
    def test_helena_bow_material_override_is_isolated_to_bow(self):
        np = costume_format.np
        verts = np.array([
            [0.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0],
            [0.1, 0.0, 0.0, 0.0, 0.0, 1.0, 1.0, 0.0],
            [0.0, 0.1, 0.0, 0.0, 0.0, 1.0, 0.0, 1.0],
        ], dtype=np.float32)
        bow_colors = (1.0, 1.0, 1.0, 0.0, 0.35, 0.35, 0.35, 0.0, 0.1, 0.0, 0.3, 0.0, 10.0)
        skin_colors = (1.0, 1.0, 1.0, 0.0, 0.5, 0.5, 0.5, 0.0, 0.3, 0.2, 0.2, 0.0, 15.0)
        mats = [
            x360.Material(np.array([0, 1, 2], dtype=np.int32), 0, skin_colors, False, True),
            x360.Material(np.array([0, 1, 2], dtype=np.int32), 1, bow_colors, False, True),
            x360.Material(np.array([0, 1, 2], dtype=np.int32), None, bow_colors, False, True),
        ]
        tex_ids = {(0, 0): 0, (0, 1): 1}
        override = (1.25, 0.65, 0.15, 0.0, 0.9, 0.9, -0.0, 0.0, 0.9, 1.1, 4.8, 0.0, 3.0)

        def build(name, bone_id, bow_ov):
            model = SimpleNamespace(
                name=name,
                base=10,
                bone={0: bone_id},
                vertices=[verts],
                mesh=[SimpleNamespace(materials=mats)],
                world=[np.eye(4)],
                helena_bow_override=bow_ov,
            )
            blob = costume_doa4.object_data(model, 0, 0, 0, tex_ids)
            return costume_format.regular_mats(blob, 0xA0, len(blob))

        # Helena head (bone 1): only textured 0xFF4D001A bow material gets override;
        # skin and untextured materials keep default conversion, ambient -0.0 becomes +0.0.
        hel_mats = build("hel06", 1, override)
        self.assertEqual((hel_mats[0].w68, hel_mats[0].w6c), (3, 0xFF33334D))
        self.assertEqual(hel_mats[0].colors[4:7], (1.0, 1.0, 1.0))
        self.assertEqual((hel_mats[1].w68, hel_mats[1].w6c), (3, 0xFF4D001A))
        self.assertAlmostEqual(hel_mats[1].colors[0], 1.25, places=6)
        self.assertAlmostEqual(hel_mats[1].colors[4], 0.9, places=6)
        self.assertEqual(math.copysign(1.0, hel_mats[1].colors[6]), 1.0)
        self.assertAlmostEqual(hel_mats[1].colors[10], 4.8, places=6)
        self.assertEqual((hel_mats[1].colors[3], hel_mats[1].colors[7], hel_mats[1].colors[11]), (1.0, 1.0, 1.0))
        self.assertEqual(hel_mats[1].colors[12:16], (0.0, 0.0, 0.0, 0.0))
        self.assertAlmostEqual(hel_mats[1].colors[16], 3.0, places=6)
        self.assertEqual(hel_mats[2].colors[4:7], (1.0, 1.0, 1.0))
        self.assertAlmostEqual(hel_mats[2].colors[16], 10.0, places=6)

        # Power 0 zeros specular RGB just like the default material path.
        zero_pow = (*override[:12], 0.0)
        zp_mats = build("hel06", 1, zero_pow)
        self.assertEqual(zp_mats[1].colors[8:11], (0.0, 0.0, 0.0))
        self.assertEqual(zp_mats[1].colors[16], 0.0)

        # Non-head bone or no override stays untouched.
        for other_name, other_bone, other_ov in (("hel06", 0, override), ("kas00", 1, None)):
            other_mats = build(other_name, other_bone, other_ov)
            self.assertEqual(other_mats[1].colors[4:7], (1.0, 1.0, 1.0))
            self.assertAlmostEqual(other_mats[1].colors[16], 10.0, places=6)

    @unittest.skipIf(costume_format.np is None, "numpy not installed")
    def test_helena_costume_prefers_head_cat_and_falls_back_to_body_cat(self):
        head_ov = (0.8, 0.2, 0.1, 0.0, 1.0, 1.0, 1.0, 0.0, 2.1, 0.0, 0.3, 0.0, 3.0)
        body_ov = (0.3, 0.2, 0.1, 0.0, 1.0, 1.0, 1.0, 0.0, 5.1, 5.0, 5.3, 0.0, 2.0)
        head_cat = self._make_mat_override_cat([(0x004D001A, head_ov)])
        body_cat = self._make_mat_override_cat([(0x004D001A, body_ov)])
        empty_cat = self._make_mat_override_cat([])
        body = SimpleNamespace(name="hel03")
        with mock.patch.object(x360, "meshes", return_value=[]), \
             mock.patch.object(x360, "lists", return_value=({0: 0, 1: 0}, {}, {}, {})), \
             mock.patch.object(x360, "world_matrices", return_value={0: costume_format.np.eye(4)}), \
             mock.patch.object(x360, "commands", return_value=[]), \
             mock.patch.object(x360, "hierarchy", return_value=[]), \
             mock.patch.object(costume_doa4, "records", return_value=[]):
            c_head = costume_doa4.Costume(body, body_cat, head=None, head_cat=head_cat)
            c_body = costume_doa4.Costume(body, body_cat, head=None, head_cat=empty_cat)
            c_skip_head = costume_doa4.Costume(body, body_cat, head=None, head_cat=head_cat, head_bow_override=False)
            c_skip_none = costume_doa4.Costume(body, empty_cat, head=None, head_cat=head_cat, head_bow_override=False)
            c_other = costume_doa4.Costume(SimpleNamespace(name="kas00"), body_cat, head=None, head_cat=head_cat)
        self.assertAlmostEqual(c_head.helena_bow_override[0], 0.8, places=6)
        self.assertAlmostEqual(c_body.helena_bow_override[0], 0.3, places=6)
        self.assertAlmostEqual(c_skip_head.helena_bow_override[0], 0.3, places=6)
        self.assertIsNone(c_skip_none.helena_bow_override)
        self.assertIsNone(c_other.helena_bow_override)

    def test_collect_and_import_route_helena_head_cat_variants(self):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "src"
            src.mkdir()
            body_cat = b"CAT\x00" + bytes(20) + b"\x02\x90\x00\x00\x00\x00"
            head_cat_aa = b"CAT-helAA"
            head_cat_ab = b"CAT-helAB"
            head_cat_ad = b"CAT-helAD"
            (src / "hel01.tpr").write_bytes(b"body1")
            (src / "hel01.cat").write_bytes(body_cat)
            (src / "helAA.tpr").write_bytes(b"head-tpr")
            (src / "helAA.cat").write_bytes(head_cat_aa)
            (src / "helAB.cat").write_bytes(head_cat_ab)
            (src / "helAD.cat").write_bytes(head_cat_ad)
            with mock.patch.object(import_doa4_costumes, "_body_needs_head", return_value=True):
                bodies, heads = import_doa4_costumes.collect_doa4_sources(src, only={"hel01"})
            self.assertEqual(set(bodies), {"hel01"})
            self.assertEqual(heads["helaa"], (b"head-tpr", head_cat_aa))
            self.assertEqual(heads["helab"], (b"head-tpr", head_cat_ab))
            self.assertEqual(heads["helad"], (b"head-tpr", head_cat_ad))

            seen = []
            def fake_convert(name, _bt, _bc, head_tpr, head_cat, *_a, head_bow_override=True, **_kw):
                seen.append((name, head_tpr, head_cat, head_bow_override))
                return b"xpr", b"cat", b"", []

            out = Path(tmp) / "mods"
            disc = Path(tmp) / "disc"
            with mock.patch.object(import_doa4_costumes, "require_numpy"), \
                 mock.patch.object(import_doa4_costumes, "collect_doa4_sources", return_value=(bodies, heads)), \
                 mock.patch.object(import_doa4_costumes, "load_stock_host_data", return_value=({"hel": b"tmpl"}, {"hel": {}})), \
                 mock.patch.object(import_doa4_costumes, "load_stock_effect_packs", return_value={}), \
                 mock.patch.object(import_doa4_costumes, "convert_doa4_costume", side_effect=fake_convert), \
                 mock.patch.object(import_doa4_costumes, "run_parallel", side_effect=lambda fn, tasks, _j: [fn(t) for t in tasks]), \
                 mock.patch.object(x360, "lists", return_value=({}, {}, {}, {})):
                rc = import_doa4_costumes.import_doa4(src, disc, out, only={"hel01"}, jobs=1)
            self.assertEqual(rc, 0)
            self.assertEqual(seen, [("hel01", b"head-tpr", head_cat_ab, True)])

            # When helAB.cat is absent, hel01 uses helAA for geometry only (head_bow_override=False).
            seen.clear()
            heads_missing_variant = {"helaa": (b"head-tpr", head_cat_aa)}
            with mock.patch.object(import_doa4_costumes, "require_numpy"), \
                 mock.patch.object(import_doa4_costumes, "collect_doa4_sources", return_value=(bodies, heads_missing_variant)), \
                 mock.patch.object(import_doa4_costumes, "load_stock_host_data", return_value=({"hel": b"tmpl"}, {"hel": {}})), \
                 mock.patch.object(import_doa4_costumes, "load_stock_effect_packs", return_value={}), \
                 mock.patch.object(import_doa4_costumes, "convert_doa4_costume", side_effect=fake_convert), \
                 mock.patch.object(import_doa4_costumes, "run_parallel", side_effect=lambda fn, tasks, _j: [fn(t) for t in tasks]), \
                 mock.patch.object(x360, "lists", return_value=({}, {}, {}, {})):
                rc = import_doa4_costumes.import_doa4(src, disc, out, only={"hel01"}, jobs=1)
            self.assertEqual(rc, 0)
            self.assertEqual(seen, [("hel01", b"head-tpr", head_cat_aa, False)])

    def test_collect_doa4_sources_afs_reads_helena_head_cat_variants(self):
        archives = {
            "chrone.afs": [],
            "chrtwo.afs": [("hel01.tpr", b"b1-tpr"), ("hel01.cat", b"b1-cat")],
            "chrthree.afs": [
                ("helAA.tpr", b"aa-tpr"),
                ("helAA.cat", b"aa-cat"),
                ("helAB.cat", b"ab-cat"),
                ("helAE.cat", b"ae-cat"),
            ],
        }

        class FakeAfs:
            def __init__(self, entries):
                self.names = [n for n, _ in entries]
                self._data = [d for _, d in entries]

            def __enter__(self):
                return self

            def __exit__(self, *_a):
                return False

            def iter_pairs(self, ext1, ext2):
                by = {}
                for i, n in enumerate(self.names):
                    stem, _, ext = n.lower().rpartition(".")
                    by.setdefault(stem, {})[ext] = i
                for stem, m in by.items():
                    if ext1 in m and ext2 in m:
                        yield stem, m[ext1], m[ext2]

            def read(self, idx):
                return self._data[idx]

        fake_source = mock.MagicMock()
        with mock.patch.object(import_doa4_costumes, "open_source", return_value=fake_source), \
             mock.patch.object(import_doa4_costumes, "detect", return_value="doa4"), \
             mock.patch.object(import_doa4_costumes, "_body_needs_head", return_value=True), \
             mock.patch.object(
                 import_doa4_costumes.AfsReader,
                 "open_disc",
                 side_effect=lambda _src, arc: FakeAfs(archives[arc]),
             ):
            bodies, heads = import_doa4_costumes.collect_doa4_sources("fake.iso", only={"hel01"})
        self.assertEqual(bodies, {"hel01": (b"b1-tpr", b"b1-cat")})
        self.assertEqual(heads["helaa"], (b"aa-tpr", b"aa-cat"))
        self.assertEqual(heads["helab"], (b"aa-tpr", b"ab-cat"))
        self.assertEqual(heads["helae"], (b"aa-tpr", b"ae-cat"))
        self.assertNotIn("helac", heads)


if __name__ == "__main__":
    unittest.main()
