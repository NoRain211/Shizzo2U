# SPDX-License-Identifier: GPL-3.0-or-later
import contextlib
import io
import json
import math
from pathlib import Path
import shutil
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
    @unittest.skipIf(costume_format.np is None, "numpy not installed")
    def test_matmul_rounds_every_step(self):
        # A fused multiply-add, as some CPUs' matrix kernels use, would keep the 2**-60.
        np = costume_format.np
        near = 1 + 2.0**-30
        self.assertEqual(costume_format.matmul(np.array([[near, -1.0]]), np.array([[near], [1 + 2.0**-29]]))[0, 0], 0)
        a, b = np.arange(12.0).reshape(3, 4), np.arange(8.0).reshape(4, 2)
        np.testing.assert_array_equal(costume_format.matmul(a, b), a @ b)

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

    @staticmethod
    def _template_cat(pivots):
        np = costume_format.np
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

    @staticmethod
    def _grid_shoulder(sign=1.0, scale=1.0):
        """Triangle-soup shoulder patch with weight 0..16 columns and interior 0/16 vertices."""
        np = costume_format.np
        cols_w = (0, 0, *range(1, 16), 16, 16)
        xs = np.linspace(0.0, 0.09, len(cols_w)) * scale
        ys = np.array([0.0, 0.04, 0.08])
        coords = {}
        for r, y in enumerate(ys):
            for c, x in enumerate(xs):
                coords[(r, c)] = np.array([sign * x, y, 0.01 * ((r + c) % 3)])
        verts, raw = [], []
        n = len(xs)

        def emit(i):
            r, c = divmod(i, n)
            pos = coords[(r, c)]
            verts.append([*pos, 0.0, 0.0, 1.0, 0.0, 0.0])
            w = cols_w[c] / 16.0
            raw.append([1.0 - w, w])

        for r in range(len(ys) - 1):
            for c in range(n - 1):
                a, b = r * n + c, r * n + c + 1
                d, e = (r + 1) * n + c, (r + 1) * n + c + 1
                for tri in ((a, b, e), (a, e, d)):
                    for i in tri:
                        emit(i)
        indices = []
        for k in range(0, len(verts), 3):
            indices += [k, k + 1, k + 2, -1]

        def boundary_mean(target):
            pts = [
                coords[(r, c)] for r in range(len(ys)) for c in range(n)
                if (r in (0, len(ys) - 1) or c in (0, n - 1)) and cols_w[c] == target
            ]
            return np.unique(np.round(pts, 6), axis=0).mean(0)

        return (
            np.array(verts, dtype=np.float32),
            np.array(raw, dtype=np.float32),
            np.array(indices, dtype=np.int32),
            boundary_mean(0),
            boundary_mean(16),
            coords,
        )

    @staticmethod
    def _doa2_shoulder_pose(points, weights, pivot, offset_a, rot_a):
        """Exact DOA2.xbe section-D joint bend for a single shoulder pose."""
        np = costume_format.np
        r6, r7, r8, r9 = [pivot[i, :3].astype(float) for i in range(4)]
        R = rot_a.T
        t = -(offset_a @ R)
        out = np.asarray(points, dtype=float).copy()
        for k, (p, w) in enumerate(zip(points, weights)):
            if w == 16:
                out[k] = (p + offset_a) @ R + t
                continue
            if w == 0:
                continue
            s = w / 16.0
            w0, w1, w2 = (1 - s) * (1 - 2 * s), s * (2 * s - 1), 4 * s * (1 - s)
            A = np.zeros((3, 3))
            for i in range(3):
                a = np.eye(3)[i]
                b = R[i]
                mid = a + b
                length = np.linalg.norm(mid)
                if length:
                    mid /= length
                A[i] = w0 * a + w1 * b + w2 * mid

            def unit(x):
                length = np.linalg.norm(x)
                return x / length if length else x

            def reject(a, b):
                bb = b @ b
                return a - b * ((a @ b) / bb) if bb and (a @ b) else a

            A[2] = unit(A[2])
            A[1] = unit(reject(A[1], A[2]))
            A[0] = unit(reject(reject(A[0], A[2]), A[1]))
            origin = w0 * r6 + w1 * (r7 @ R + t) + w2 * 0.5 * ((r8 @ R + t) + r9)
            rest_offset = (1 - s) * r6 + s * (r7 - offset_a)
            out[k] = (p - rest_offset) @ A + origin
        return out

    @unittest.skipIf(costume_format.np is None, "numpy not installed")
    def test_shoulder_joints_use_stock_boundary_centroid_pivots(self):
        np = costume_format.np
        neck_piv = (0.0, 0.014, 0.012, 1.0, 0.0, 0.28, -0.02, 1.0, 0.0, 0.28, -0.02, 1.0, 0.0, 0.014, 0.012, 1.0)
        # Deliberately unrelated stock-template anchors: shoulders must ignore them.
        rsh_piv = (0.056, 0.0014, -0.0035, 1.0, 0.1296, 0.2264, -0.0438, 1.0,
                   0.1367, 0.2276, -0.0439, 1.0, 0.0489, 0.0002, -0.0034, 1.0)
        lsh_piv = (-0.056, 0.0014, -0.0035, 1.0, -0.1296, 0.2264, -0.0438, 1.0,
                   -0.1367, 0.2276, -0.0439, 1.0, -0.0489, 0.0002, -0.0034, 1.0)
        tmpl = self._template_cat([(1, 0, neck_piv), (8, 0, rsh_piv), (14, 0, lsh_piv)])

        origins = {
            0: np.array([0.0, 0.0, 0.0]),
            1: np.array([0.0, 0.31, -0.03]),
            8: np.array([0.145, 0.2367, -0.0413]),
            14: np.array([-0.145, 0.2367, -0.0413]),
        }
        neck_v = np.array([
            [0.025, 0.030, 0.005, 0.0, 1.0, 0.0, 0.0, 0.0],
            [-0.005, 0.035, -0.005, 0.0, 1.0, 0.0, 0.0, 0.0],
            [-0.025, 0.032, 0.002, 0.0, 1.0, 0.0, 0.0, 0.0],
        ], dtype=np.float32)
        neck_w = np.array([[1.0, 0.0], [0.5, 0.5], [0.0, 1.0]], dtype=np.float32)
        rgrid = self._grid_shoulder(1.0, 1.0)
        lgrid = self._grid_shoulder(-1.0, 1.0)
        model = SimpleNamespace(
            joint={1: 0, 8: 1, 14: 2},
            origins=origins,
            vertices=[neck_v, rgrid[0], lgrid[0]],
            mesh=[
                SimpleNamespace(weights=neck_w),
                SimpleNamespace(weights=rgrid[1], materials=[SimpleNamespace(indices=rgrid[2])]),
                SimpleNamespace(weights=lgrid[1], materials=[SimpleNamespace(indices=lgrid[2])]),
            ],
        )
        sec = costume_doa4.joint_section(model, tmpl)
        cat = struct.pack("<5I", 0x20, 20, 20, 20, 20) + bytes(sec)
        joints = {a: (fb, ib, obj) for _r, fb, ib, obj, a, _b in costume_format.read_joints(cat)}

        # Neck (non-shoulder) keeps the template's spline anchor.
        neck_rows = np.frombuffer(cat, "<f4", 16, joints[1][0] + 96)
        self.assertTrue(np.allclose(neck_rows, neck_piv, atol=1e-6))

        for bone, grid in ((8, rgrid), (14, lgrid)):
            fb, ib, obj = joints[bone]
            rows = np.frombuffer(cat, "<f4", (ib - fb) // 4, fb).reshape(-1, 4)
            pivot = rows[6:10]
            p0, p1 = grid[3].astype(float), grid[4].astype(float)
            delta = origins[0] - origins[bone]
            span = 0.2 * (p0 - p1)
            expected = np.vstack([p0, p1 - delta, p1 - delta + span, p0 - span])
            self.assertTrue(np.allclose(pivot[:, :3], expected, atol=1e-6))
            self.assertTrue(np.allclose(pivot[:, 3], 1.0, atol=1e-7))
            # DOA2U invariant: rest pose stays exact for the frame's rows 6..9.
            self.assertTrue(np.allclose(pivot[0, :3] + pivot[1, :3], pivot[2, :3] + pivot[3, :3], atol=1e-6))
            self.assertTrue(np.allclose(pivot[2, :3] - pivot[1, :3], span, atol=1e-6))
            self.assertTrue(np.allclose(pivot[0, :3] - pivot[3, :3], span, atol=1e-6))
            # Every ring row reconstructs the source vertex through DOA2.xbe's rest math.
            p = ib
            row = 10
            while costume_format.u32(cat, p):
                w = costume_format.u32(cat, p)
                p += 4
                while costume_format.u32(cat, p) != 0xFFFFFFFF:
                    ids = []
                    while costume_format.u32(cat, p) != 0xFFFFFFFF:
                        ids.append(costume_format.u32(cat, p) // 32)
                        p += 4
                    t = w / 16
                    for idx in ids:
                        xyz = rows[row, :3] + t * delta
                        if w < 16:
                            xyz = xyz + (1 - t) * rows[6, :3] + t * rows[7, :3]
                        self.assertTrue(np.allclose(xyz, model.vertices[obj][idx, :3], atol=1e-5))
                    row += 2
                    p += 4
                p += 4
            self.assertEqual(row, len(rows))

    @unittest.skipIf(costume_format.np is None, "numpy not installed")
    def test_shoulder_pivots_adapt_to_bare_and_sleeved_meshes_and_protect_caps(self):
        np = costume_format.np
        neck_piv = (0.0, 0.014, 0.012, 1.0, 0.0, 0.28, -0.02, 1.0, 0.0, 0.28, -0.02, 1.0, 0.0, 0.014, 0.012, 1.0)
        rsh_piv = (0.056, 0.0014, -0.0035, 1.0, 0.1296, 0.2264, -0.0438, 1.0,
                   0.1367, 0.2276, -0.0439, 1.0, 0.0489, 0.0002, -0.0034, 1.0)
        lsh_piv = (-0.056, 0.0014, -0.0035, 1.0, -0.1296, 0.2264, -0.0438, 1.0,
                   -0.1367, 0.2276, -0.0439, 1.0, -0.0489, 0.0002, -0.0034, 1.0)
        tmpl = self._template_cat([(1, 0, neck_piv), (8, 0, rsh_piv), (14, 0, lsh_piv)])
        origins = {
            0: np.array([0.0, 0.0, 0.0]),
            1: np.array([0.0, 0.31, -0.03]),
            8: np.array([0.145, 0.2367, -0.0413]),
            14: np.array([-0.145, 0.2367, -0.0413]),
        }
        neck_w = np.array([[1.0, 0.0], [0.5, 0.5], [0.0, 1.0]], dtype=np.float32)
        neck_v = np.zeros((3, 8), dtype=np.float32)

        results = {}
        for label, scale in (("bare", 0.6), ("sleeved", 1.4)):
            rgrid = self._grid_shoulder(1.0, scale)
            lgrid = self._grid_shoulder(-1.0, scale)
            model = SimpleNamespace(
                joint={1: 0, 8: 1, 14: 2},
                origins=origins,
                vertices=[neck_v, rgrid[0], lgrid[0]],
                mesh=[
                    SimpleNamespace(weights=neck_w),
                    SimpleNamespace(weights=rgrid[1], materials=[SimpleNamespace(indices=rgrid[2])]),
                    SimpleNamespace(weights=lgrid[1], materials=[SimpleNamespace(indices=lgrid[2])]),
                ],
            )
            cat = struct.pack("<5I", 0x20, 20, 20, 20, 20) + bytes(costume_doa4.joint_section(model, tmpl))
            joints = {a: (fb, ib) for _r, fb, ib, _obj, a, _b in costume_format.read_joints(cat)}
            fb, ib = joints[8]
            rows = np.frombuffer(cat, "<f4", (ib - fb) // 4, fb).reshape(-1, 4)
            pivot = rows[6:10, :3].astype(float)
            self.assertTrue(np.allclose(pivot[0], rgrid[3], atol=1e-6))
            self.assertTrue(np.allclose(pivot[1] + (origins[0] - origins[8]), rgrid[4], atol=1e-6))
            self.assertFalse(np.allclose(pivot[:2], np.array(rsh_piv).reshape(4, 4)[:2, :3]))
            results[label] = (rgrid, pivot)
        # The mesh-derived span follows the shoulder width instead of a fixed anchor.
        self.assertLess(
            np.linalg.norm(results["bare"][1][0] - results["bare"][1][1]),
            np.linalg.norm(results["sleeved"][1][0] - results["sleeved"][1][1]),
        )

        # PR #623's Christie C7/C8 case: a bad far-out stock template anchor
        # pulled the bare shoulder cap down when the arm lowered. The boundary
        # centroid pivot stays with the mesh and keeps the cap from sagging.
        rgrid, pivot = results["bare"]
        cap_pos = rgrid[5][(2, 9)]  # top-center weight-8 vertex (column 9)
        offset_a = origins[8] - origins[0]
        rot = np.array([[np.cos(np.radians(-70)), np.sin(np.radians(-70)), 0.0],
                        [-np.sin(np.radians(-70)), np.cos(np.radians(-70)), 0.0],
                        [0.0, 0.0, 1.0]])
        template_pivot = np.array(rsh_piv).reshape(4, 4)[:, :3]
        origin_pivot = np.vstack([np.zeros(3), offset_a, offset_a, np.zeros(3)])
        cap = np.asarray([cap_pos], float)
        cap_formula = self._doa2_shoulder_pose(cap, [8], pivot, offset_a, rot)[0]
        cap_template = self._doa2_shoulder_pose(cap, [8], template_pivot, offset_a, rot)[0]
        cap_origin = self._doa2_shoulder_pose(cap, [8], origin_pivot, offset_a, rot)[0]
        self.assertGreater(cap_formula[1], cap_template[1])
        self.assertLess(cap_formula[1], cap_origin[1])
        self.assertGreater(cap_formula[1] - cap_template[1], 0.005)

    @unittest.skipIf(costume_format.np is None, "numpy not installed")
    def test_shoulder_pivot_falls_back_to_bone_origin_without_boundary_rings(self):
        np = costume_format.np
        rsh_piv = (0.056, 0.0014, -0.0035, 1.0, 0.1296, 0.2264, -0.0438, 1.0,
                   0.1367, 0.2276, -0.0439, 1.0, 0.0489, 0.0002, -0.0034, 1.0)
        lsh_piv = (-0.056, 0.0014, -0.0035, 1.0, -0.1296, 0.2264, -0.0438, 1.0,
                   -0.1367, 0.2276, -0.0439, 1.0, -0.0489, 0.0002, -0.0034, 1.0)
        tmpl = self._template_cat([(8, 0, rsh_piv), (14, 0, lsh_piv)])
        origins = {
            0: np.array([0.0, 0.0, 0.0]),
            8: np.array([0.145, 0.2367, -0.0413]),
            14: np.array([-0.145, 0.2367, -0.0413]),
        }
        verts = np.array([
            [0.025, 0.030, 0.005, 0.0, 1.0, 0.0, 0.0, 0.0],
            [-0.005, 0.035, -0.005, 0.0, 1.0, 0.0, 0.0, 0.0],
            [-0.025, 0.032, 0.002, 0.0, 1.0, 0.0, 0.0, 0.0],
        ], dtype=np.float32)
        # Only weight-8 vertices (no weight-0/16 boundary rings to build pivots from).
        weights = np.full((3, 2), [0.5, 0.5], dtype=np.float32)
        model = SimpleNamespace(
            joint={8: 0, 14: 1},
            origins=origins,
            vertices=[verts.copy(), verts.copy()],
            mesh=[SimpleNamespace(weights=weights), SimpleNamespace(weights=weights)],
        )
        cat = struct.pack("<5I", 0x20, 20, 20, 20, 20) + bytes(costume_doa4.joint_section(model, tmpl))
        joints = {a: (fb, ib) for _r, fb, ib, _obj, a, _b in costume_format.read_joints(cat)}
        for bone in (8, 14):
            fb, ib = joints[bone]
            piv = np.frombuffer(cat, "<f4", 16, fb + 96).reshape(4, 4)
            o_a = origins[bone] - origins[0]
            self.assertTrue(np.allclose(piv[0], [0.0, 0.0, 0.0, 1.0], atol=1e-6))
            self.assertTrue(np.allclose(piv[1], [*o_a, 1.0], atol=1e-6))
            self.assertTrue(np.allclose(piv[2], [*o_a, 1.0], atol=1e-6))
            self.assertTrue(np.allclose(piv[3], [0.0, 0.0, 0.0, 1.0], atol=1e-6))

    @unittest.skipIf(costume_format.np is None, "numpy not installed")
    def test_mesh_boundary_excludes_unused_vertices_and_flattens_2d_inverse(self):
        np = costume_format.np
        # Triangle [0, 1, 2] has weight 8; vertices 3 and 4 are unused duplicates at
        # drawn corners with weights 0 and 16. Vertex 5 is a drawn UV-seam duplicate of 0.
        verts = np.array([
            [0.0, 0.0, 0.0, 0, 1, 0, 0, 0],
            [1.0, 0.0, 0.0, 0, 1, 0, 0, 0],
            [0.0, 1.0, 0.0, 0, 1, 0, 0, 0],
            [0.0, 0.0, 0.0, 0, 1, 0, 0, 0],  # unused copy of corner 0
            [1.0, 0.0, 0.0, 0, 1, 0, 0, 0],  # unused copy of corner 1
        ], dtype=np.float32)
        mesh = SimpleNamespace(materials=[SimpleNamespace(indices=np.array([0, 1, 2], dtype=np.int32))])
        mask = costume_doa4._mesh_boundary(verts, mesh)
        self.assertEqual(mask.tolist(), [True, True, True, False, False])
        weights = np.array([8, 8, 8, 0, 16], dtype=np.int64)
        self.assertIsNone(costume_doa4._shoulder_pivot(verts, weights, mesh, np.zeros(3)))

        # Referenced UV-seam duplicate sharing a boundary position stays in the mask.
        verts_seam = np.vstack([verts[:3], [[1.0, 1.0, 0.0, 0, 1, 0, 0, 0]], [[0.0, 0.0, 0.0, 0, 1, 0, 1, 0]]])
        mesh_seam = SimpleNamespace(materials=[
            SimpleNamespace(indices=np.array([0, 1, 2, -1, 4, 2, 3], dtype=np.int32))
        ])
        seam_mask = costume_doa4._mesh_boundary(verts_seam, mesh_seam)
        self.assertTrue(seam_mask[4])

        # NumPy 2.0.0 returned shape (N, 1) from np.unique(..., axis=0, return_inverse=True).
        real_unique = np.unique
        def unique_2d(ar, *args, **kwargs):
            out = real_unique(ar, *args, **kwargs)
            if kwargs.get("return_inverse") and kwargs.get("axis") == 0:
                return out[0], out[1].reshape(-1, 1)
            return out
        with mock.patch.object(np, "unique", side_effect=unique_2d):
            mask_2d = costume_doa4._mesh_boundary(verts, mesh)
        self.assertEqual(mask_2d.tolist(), [True, True, True, False, False])

        # Collapsed seam triangles (v3 == v0) must not inflate boundary edge counts.
        verts_col = np.array([
            [0.0, 0.0, 0.0, 0, 1, 0, 0, 0],
            [1.0, 0.0, 0.0, 0, 1, 0, 0, 0],
            [0.0, 1.0, 0.0, 0, 1, 0, 0, 0],
            [0.0, 0.0, 0.0, 0, 1, 0, 1, 0],  # seam duplicate of v0
        ], dtype=np.float32)
        mesh_col = SimpleNamespace(materials=[SimpleNamespace(
            indices=np.array([0, 1, 2, -1, 0, 3, 1, -1, 0, 3, 2], dtype=np.int32)
        )])
        col_mask = costume_doa4._mesh_boundary(verts_col, mesh_col)
        self.assertTrue(col_mask[0])
        self.assertTrue(col_mask[1])
        self.assertTrue(col_mask[2])
        weights_col = np.array([0, 16, 16, 0], dtype=np.int64)
        self.assertIsNotNone(costume_doa4._shoulder_pivot(verts_col, weights_col, mesh_col, np.zeros(3)))


class Doa4LayoutTests(unittest.TestCase):
    def test_a_missing_package_is_no_failure_of_the_disc(self):
        with tempfile.TemporaryDirectory() as out, mock.patch.object(costume_format, "np", None), \
                contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(import_doa4_costumes.main(["doa4.iso", "--out", out]),
                             import_doa4_costumes.PACKAGES_EXIT)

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

    def test_installed_sibling_releases_its_preferred_column(self):
        occupied = {(5, f"s00_{i}") for i in (0, 3, 4, 5, 6, 7)}
        for names in (["kas00"], ["kas00", "kas06"]):
            planned = import_doa4_costumes.plan_doa4_layout(
                names, existing_active_keys=occupied if "kas06" in names else occupied | {(5, "s00_2")},
                preserve_stock_slots={"kas06": (5, 0, 2)},
            )
            self.assertEqual(planned[0][2].name, "s00_1")

    def test_installed_stock_variants_keep_columns_against_reuse_and_occupancy(self):
        # Occupied Kasumi s00_0/s00_1 from other packs, with kas06 installed at
        # s00_2: reimporting both keeps kas06 on s00_2 and gives kas00 s00_3.
        planned = import_doa4_costumes.plan_doa4_layout(
            ["kas00", "kas06"],
            existing_active_keys={(5, "s00_0"), (5, "s00_1")},
            preserve_stock_slots={"kas06": (5, 0, 2)},
        )
        self.assertEqual(
            {name: path.name for name, _, path in planned},
            {"kas00": "s00_3", "kas06": "s00_2"},
        )
        # Preferred columns freeing up do not move an installed stock variant.
        planned = import_doa4_costumes.plan_doa4_layout(
            ["kas06"],
            preserve_stock_slots={"kas06": (5, 0, 2)},
        )
        self.assertEqual(planned[0][2].name, "s00_2")
        # A preserved column currently occupied by another mod is skipped,
        # including its hairstyle stems, so the variant falls back safely.
        for occupied in ("s00_2", "s00_2h1"):
            planned = import_doa4_costumes.plan_doa4_layout(
                ["kas06"],
                existing_active_keys={(5, occupied)},
                preserve_stock_slots={"kas06": (5, 0, 2)},
            )
            self.assertEqual(planned[0][2].name, "s00_1")

    def test_find_mod_stock_slots_requires_complete_canonical_base_pair(self):
        with tempfile.TemporaryDirectory() as tmp:
            mods = Path(tmp)
            def put(mod, rel, data):
                p = mods / mod / "costumes" / "05" / rel
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_bytes(data)
            for ext in (".xpr", ".cat"):
                put("kas00", f"s00_0{ext}", b"P")
                put("kas06", f"s00_2h1{ext}", b"H")
            put("kas01", "s00_1.xpr", b"X")  # incomplete pair
            put("kas02", "s00_3.xpr", b"X")
            put("kas02", "s00_3.cat", b"C")
            put("kas03", "s99_0.xpr", b"X")
            put("kas03", "s99_0.cat", b"C")
            self.assertEqual(
                costume_format.find_mod_stock_slots(mods),
                {"kas00": (5, 0, 0), "kas02": (5, 0, 3)},
            )

    def test_import_doa4_full_reimport_keeps_installed_stock_columns(self):
        cat = b"CAT\0" + bytes(20) + bytes([0x90, 1, 0, 0, 0])
        with tempfile.TemporaryDirectory() as tmp:
            mods = Path(tmp) / "mods"
            for mod, stem in (("other0", "s00_0"), ("other1", "s00_1"), ("kas06", "s00_2")):
                d = mods / mod / "costumes" / "05"
                d.mkdir(parents=True, exist_ok=True)
                (d / f"{stem}.xpr").write_bytes(f"OLD_{mod}".encode())
                (d / f"{stem}.cat").write_bytes(b"OLD_C")
            (mods / "kas06/costumes" / costume_format.DOA4_MANIFEST).write_text(
                json.dumps({"stems": {"kas06": "costumes/05/s00_2"}}), encoding="utf-8")
            bodies = {"kas00": (b"t", cat), "kas06": (b"t", cat)}

            def fake_parallel(_fn, tasks, _jobs):
                return [(t[0], b"NEW_" + t[0].encode(), b"NEW_C", b"", [], None) for t in tasks]

            with mock.patch.object(import_doa4_costumes, "require_numpy"), \
                 mock.patch.object(import_doa4_costumes, "collect_doa4_sources", return_value=(bodies, {})), \
                 mock.patch.object(import_doa4_costumes, "load_stock_host_data", return_value=({"kas": b"tc"}, {"kas": {}})), \
                 mock.patch.object(import_doa4_costumes, "run_parallel", side_effect=fake_parallel):
                rc = import_doa4_costumes.import_doa4(tmp, tmp, mods, jobs=1)
            self.assertEqual(rc, 0)
            self.assertEqual((mods / "kas06" / "costumes" / "05" / "s00_2.xpr").read_bytes(), b"NEW_kas06")
            self.assertEqual((mods / "kas00" / "costumes" / "05" / "s00_3.xpr").read_bytes(), b"NEW_kas00")
            self.assertFalse((mods / "kas00" / "costumes" / "05" / "s00_2.xpr").exists())
            self.assertEqual((mods / "other0" / "costumes" / "05" / "s00_0.xpr").read_bytes(), b"OLD_other0")
            self.assertEqual((mods / "other1" / "costumes" / "05" / "s00_1.xpr").read_bytes(), b"OLD_other1")

            # Removing the other packs must not move either installed variant back
            # to earlier columns (saved m:s00_2 / m:s00_3 picks stay valid).
            for mod in ("other0", "other1"):
                for p in list((mods / mod).rglob("*")):
                    if p.is_file():
                        p.unlink()
            def fake_again(_fn, tasks, _jobs):
                return [(t[0], b"AGAIN_" + t[0].encode(), b"AGAIN_C", b"", [], None) for t in tasks]
            with mock.patch.object(import_doa4_costumes, "require_numpy"), \
                 mock.patch.object(import_doa4_costumes, "collect_doa4_sources", return_value=(bodies, {})), \
                 mock.patch.object(import_doa4_costumes, "load_stock_host_data", return_value=({"kas": b"tc"}, {"kas": {}})), \
                 mock.patch.object(import_doa4_costumes, "run_parallel", side_effect=fake_again):
                rc = import_doa4_costumes.import_doa4(tmp, tmp, mods, jobs=1)
            self.assertEqual(rc, 0)
            self.assertEqual((mods / "kas06" / "costumes" / "05" / "s00_2.xpr").read_bytes(), b"AGAIN_kas06")
            self.assertEqual((mods / "kas00" / "costumes" / "05" / "s00_3.xpr").read_bytes(), b"AGAIN_kas00")
            for mod in ("kas00", "kas06"):
                for stem in ("s00_0", "s00_1"):
                    self.assertFalse((mods / mod / "costumes" / "05" / f"{stem}.xpr").exists())

    def test_import_doa4_failed_stock_variant_keeps_old_column_unclaimed(self):
        cat = b"CAT\0" + bytes(20) + bytes([0x90, 1, 0, 0, 0])
        with tempfile.TemporaryDirectory() as tmp:
            mods = Path(tmp) / "mods"
            for mod, stem in (("other0", "s00_0"), ("other1", "s00_1"), ("kas06", "s00_2")):
                d = mods / mod / "costumes" / "05"
                d.mkdir(parents=True, exist_ok=True)
                (d / f"{stem}.xpr").write_bytes(f"OLD_{mod}".encode())
                (d / f"{stem}.cat").write_bytes(b"OLD_C")
            bodies = {"kas00": (b"t", cat), "kas06": (b"t", cat)}

            def fake_parallel(_fn, tasks, _jobs):
                out = []
                for task in tasks:
                    if task[0] == "kas06":
                        out.append(("kas06", None, None, None, None, "boom"))
                    else:
                        out.append((task[0], b"NEW_X", b"NEW_C", b"", [], None))
                return out

            with mock.patch.object(import_doa4_costumes, "require_numpy"), \
                 mock.patch.object(import_doa4_costumes, "collect_doa4_sources", return_value=(bodies, {})), \
                 mock.patch.object(import_doa4_costumes, "load_stock_host_data", return_value=({"kas": b"tc"}, {"kas": {}})), \
                 mock.patch.object(import_doa4_costumes, "run_parallel", side_effect=fake_parallel):
                rc = import_doa4_costumes.import_doa4(tmp, tmp, mods, jobs=1)
            self.assertEqual(rc, 1)
            self.assertEqual((mods / "kas00" / "costumes" / "05" / "s00_3.xpr").read_bytes(), b"NEW_X")
            self.assertEqual((mods / "kas06" / "costumes" / "05" / "s00_2.xpr").read_bytes(), b"OLD_kas06")
            self.assertFalse((mods / "kas00" / "costumes" / "05" / "s00_2.xpr").exists())
            self.assertEqual(
                costume_format.active_costume_keys_in(mods),
                {(5, "s00_0"), (5, "s00_1"), (5, "s00_2"), (5, "s00_3")},
            )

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
    def test_stock_shadow_prisms_extracts_exact_host_meshes(self):
        np = costume_format.np
        # Minimal 0x20 CAT carrying a 15-bone tag-5 table pointing to OBJ 0 for all bones.
        cat = bytearray(0x28 + 17)
        struct.pack_into("<I", cat, 0, 0x20)
        struct.pack_into("<2I", cat, 0x14, 0x14, 5)
        cat[0x28:0x28 + 17] = bytes([0xF0] + [0] * 15 + [0xFE])
        verts = np.array([
            [-0.08, -0.14, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0],
            [0.08, -0.14, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0],
            [0.0, 1.02, -1.0, 0.0, 0.0, -1.0, 0.0, 0.0],
        ], dtype=np.float32)
        indices = np.array([0, 1, 2], dtype=np.uint16)
        fake_mat = SimpleNamespace(tex=[], tail=(32, 0, 1, 2))
        fake_obj = SimpleNamespace(compact=False, mats=[fake_mat], slots=[(3, 0, 3, verts.nbytes)])
        xpr = verts.tobytes() + indices.tobytes()
        with mock.patch.object(costume_doa4, "parse_xpr", return_value=(None, 0, 0, [fake_obj])):
            prisms = costume_doa4.stock_shadow_prisms(bytes(cat), xpr)
        self.assertEqual(set(prisms), set(range(15)))
        for bone in range(15):
            mesh, out_verts = prisms[bone]
            np.testing.assert_array_equal(out_verts, verts)
            self.assertEqual(mesh.materials[0].indices.tolist(), [0, 1, 2])
            self.assertIsNone(mesh.materials[0].texture)
            self.assertFalse(mesh.materials[0].blend)
            self.assertFalse(mesh.materials[0].cull)
        self.assertIsNone(costume_doa4.stock_shadow_prisms(b"not-a-cat", xpr))

    @unittest.skipIf(costume_format.np is None, "numpy not installed")
    def test_replace_shadow_prisms_reuses_dedicated_slots_and_preserves_shared_meshes(self):
        np = costume_format.np
        sentinel = np.full((1, 8), 42.0, dtype=np.float32)
        neg_world = np.diag([-1.0, 1.0, 1.0, 1.0]).astype(np.float32)
        prisms = {
            b: (SimpleNamespace(materials=[]), np.full((2, 8), float(b), dtype=np.float32))
            for b in range(15)
        }
        # Objects 0..1 are shared high/low meshes; objects 2..14 are dedicated DOA4 shadows.
        model = SimpleNamespace(
            high={0: 0},
            low={1: 1},
            joint={},
            extra={1: [], 9: []},
            entries=[],
            cats=[],
            origins={8: np.array([0.145, 0.2, 0.0]), 14: np.array([-0.145, 0.2, 0.0])},
            shadow={0: 0, 1: 1, **{b: b for b in range(2, 15)}},
            bone={i: i for i in range(15)},
            mesh=[SimpleNamespace(materials=[]) for _ in range(15)],
            vertices=[sentinel.copy() for _ in range(15)],
            world=[neg_world.copy() for _ in range(15)],
        )
        costume_doa4.replace_shadow_prisms(model, prisms)
        # Shared high/low meshes (0 and 1) must NOT be clobbered; 2 new prism slots are appended.
        self.assertEqual(len(model.mesh), 17)
        np.testing.assert_array_equal(model.vertices[0], sentinel)
        np.testing.assert_array_equal(model.vertices[1], sentinel)
        # Dedicated shadow slots 2..14 are reused in-place with identity world matrices and exact vertices.
        for b in range(2, 15):
            self.assertEqual(model.shadow[b], b)
            np.testing.assert_array_equal(model.world[b], np.eye(4, dtype=np.float32))
            np.testing.assert_array_equal(model.vertices[b], prisms[b][1])
        self.assertEqual({model.shadow[0], model.shadow[1]}, {15, 16})
        self.assertEqual(len(set(model.shadow.values())), 15)

    @unittest.skipIf(costume_format.np is None, "numpy not installed")
    def test_pruned_physics_chain_remaps_target_and_anchor_objects(self):
        np = costume_format.np
        src = bytearray(136)
        struct.pack_into(">4B", src, 0, 1, 0, 4, 1)  # anchor local OBJ 4
        struct.pack_into(">I", src, 0x44, (1 << 24) | 48)
        struct.pack_into(">II", src, 0x50, 100, 132)
        struct.pack_into(">f", src, 116, 999)
        model = SimpleNamespace(
            entries=[(1, 0, 2, src, 65535)],
            cats=[], notes=[], local=set(), shortened=[], shift=None,
            base=3, orig_base=6,
            obj_map=[None, None, 0, None, 1, 2, 3, None],
            obj_source=[(0, 2), (0, 4), (0, 5), (1, 0)],
        )
        seen = []
        def indices(_model, obj, refs):
            seen.append((obj, refs.tolist()))
            return np.array([1])
        with mock.patch.object(costume_doa4_cloth, "vertex_indices", side_effect=indices):
            out = costume_doa4_cloth.physics_section(model)
        record, = struct.unpack_from("<I", out, 4)
        tag, obj = struct.unpack_from("<HH", out, struct.unpack_from("<I", out, record + 0x4C)[0])
        self.assertEqual((tag, obj), (65535, 2))
        self.assertEqual(out[record + 2], 1)  # anchor remapped from OBJ 4 to OBJ 1
        self.assertEqual(seen[0][0], 2)
        self.assertEqual(seen[1], (1, [(1 << 24) | 48]))

        # Head-range target (pruned OBJ 3 = original OBJ 6) anchors to local head OBJ 1
        # (original OBJ 7 = pruned OBJ 4), using orig_base rather than post-prune base.
        head_src = bytearray(136)
        struct.pack_into(">4B", head_src, 0, 1, 0, 1, 1)  # local head OBJ 1 -> orig OBJ 7
        struct.pack_into(">I", head_src, 0x44, (1 << 24) | 48)
        struct.pack_into(">II", head_src, 0x50, 100, 132)
        struct.pack_into(">f", head_src, 116, 999)
        head_model = SimpleNamespace(
            entries=[(1, 0, 3, head_src, 65535)],
            cats=[], notes=[], local=set(), shortened=[], shift=None,
            base=3, orig_base=6,
            obj_map=[None, None, 0, None, 1, 2, 3, 4],
            obj_source=[(0, 2), (0, 4), (0, 5), (1, 0), (1, 1)],
        )
        seen.clear()
        with mock.patch.object(costume_doa4_cloth, "vertex_indices", side_effect=indices):
            head_out = costume_doa4_cloth.physics_section(head_model)
        head_rec, = struct.unpack_from("<I", head_out, 4)
        self.assertEqual(head_out[head_rec + 2], 4)
        self.assertEqual(seen[1], (4, [(1 << 24) | 48]))

    @unittest.skipIf(costume_format.np is None, "numpy not installed")
    def test_chain_root_uses_anchor_object_vertex_layout(self):
        # The chain writes OBJ 3 but follows a vertex in OBJ 2's second declaration.
        src = bytearray(136)
        struct.pack_into(">4B", src, 0, 1, 0, 2, 1)
        struct.pack_into(">I", src, 0x44, (1 << 24) | 48)
        struct.pack_into(">II", src, 0x50, 100, 132)
        struct.pack_into(">f", src, 116, 999)
        model = SimpleNamespace(entries=[(1, 0, 3, src, 65535)], cats=[], notes=[],
                                local=set(), shift=None, base=4)

        def indices(_model, obj, refs):
            if obj == 3:
                return refs
            self.assertEqual(obj, 2)
            self.assertEqual(refs.tolist(), [(1 << 24) | 48])
            return costume_format.np.array([7])

        with mock.patch.object(costume_doa4_cloth, "vertex_indices", side_effect=indices):
            out = costume_doa4_cloth.physics_section(model)
        record, = struct.unpack_from("<I", out, 4)
        self.assertEqual(struct.unpack_from("<I", out, record + 0x44)[0], 7 * 32)

        # A nonzero reference following an empty declaration can flatten to
        # vertex zero, which the game treats as no vertex attachment.
        struct.pack_into(">I", src, 0x44, 1 << 24)
        with mock.patch.object(costume_doa4_cloth, "vertex_indices", return_value=costume_format.np.array([0])):
            with self.assertRaisesRegex(ValueError, "reserved offset zero"):
                costume_doa4_cloth.physics_section(model)

    @unittest.skipIf(costume_format.np is None, "numpy not installed")
    def test_jann_lee_hair_material_tag_specular_and_back_to_back_cull(self):
        np = costume_format.np
        # Three front-sheet verts (+Z normal) and three coincident back-sheet verts (-Z normal),
        # plus three non-paired verts for single-sided hair and skin materials.
        verts = np.array([
            [0.0, 0.0, 0.0,  0.0, 0.0,  1.0, 0.0, 0.0],
            [0.1, 0.0, 0.0,  0.0, 0.0,  1.0, 1.0, 0.0],
            [0.0, 0.1, 0.0,  0.0, 0.0,  1.0, 0.0, 1.0],
            [0.0, 0.0, 0.0,  0.0, 0.0, -1.0, 0.0, 0.0],
            [0.0, 0.1, 0.0,  0.0, 0.0, -1.0, 0.0, 1.0],
            [0.1, 0.0, 0.0,  0.0, 0.0, -1.0, 1.0, 0.0],
            [0.5, 0.0, 0.0,  0.0, 0.0,  1.0, 0.0, 0.0],
            [0.6, 0.0, 0.0,  0.0, 0.0,  1.0, 1.0, 0.0],
            [0.5, 0.1, 0.0,  0.0, 0.0,  1.0, 0.0, 1.0],
        ], dtype=np.float32)
        hair_colors = (1.0, 1.0, 1.0, 0.0, 0.5, 0.5, 0.5, 0.0, 0.3, 0.0, 0.0, 0.0, 20.0)
        skin_colors = (1.0, 1.0, 1.0, 0.0, 0.5, 0.5, 0.5, 0.0, 0.3, 0.2, 0.2, 0.0, 15.0)
        mats = [
            x360.Material(np.array([6, 7, 8], dtype=np.int32), 0, skin_colors, False, True),
            x360.Material(np.array([6, 7, 8], dtype=np.int32), 1, hair_colors, True, False),
            x360.Material(np.array([0, 1, 2, -1, 3, 4, 5], dtype=np.int32), 2, hair_colors, True, False),
        ]
        tex_ids = {(0, 0): 0, (0, 1): 1, (0, 2): 2}

        def build(name, bone_id):
            model = SimpleNamespace(
                name=name,
                base=10,
                bone={0: bone_id},
                vertices=[verts],
                mesh=[SimpleNamespace(materials=mats)],
                world=[np.eye(4)],
            )
            blob = costume_doa4.object_data(model, 0, 0, 0, tex_ids)
            return costume_format.regular_mats(blob, 0xA0, len(blob))

        # Jann Lee head (bone 1): skin stays 0xff33334d; single-sided hair keeps cull=0 with
        # 0xff00004c + specular (w68=3); back-to-back hair cards also enable cull=1.
        jan_mats = build("jan00", 1)
        self.assertEqual((jan_mats[0].wc, jan_mats[0].w68, jan_mats[0].w6c), (1, 3, 0xFF33334D))
        self.assertEqual((jan_mats[1].wc, jan_mats[1].w68, jan_mats[1].w6c), (0, 3, 0xFF00004C))
        self.assertEqual((jan_mats[2].wc, jan_mats[2].w68, jan_mats[2].w6c), (1, 3, 0xFF00004C))

        # Non-head bones on Jann Lee and other fighters keep default conversion unchanged.
        for other_name, other_bone in (("jan00", 0), ("leo00", 1)):
            other_mats = build(other_name, other_bone)
            self.assertEqual((other_mats[0].wc, other_mats[0].w68, other_mats[0].w6c), (1, 3, 0xFF33334D))
            self.assertEqual((other_mats[1].wc, other_mats[1].w68, other_mats[1].w6c), (0, 1, 0xFF00004D))
            self.assertEqual((other_mats[2].wc, other_mats[2].w68, other_mats[2].w6c), (0, 1, 0xFF00004D))

    @unittest.skipIf(costume_format.np is None, "numpy not installed")
    def test_ayane_shared_head_draws_rear_hair_before_fringe(self):
        np = costume_format.np
        # Centroid depths measured on ayaaa, in source order: skin, lashes, three
        # fringe cards, inner then outer rear hair, headband.
        depths = (0.09, 0.094, 0.068, 0.094, 0.114, 0.011, -0.014, 0.026)
        blends = (False, True, True, True, True, True, True, False)

        def order(name, separate_head=True):
            verts = np.zeros((3 * len(depths), 8), dtype=np.float32)
            verts[:, 2] = np.repeat(depths, 3)
            mats = [
                x360.Material(np.array([3 * k, 3 * k + 1, -1, 3 * k + 2]), None, (k,), blend, False)
                for k, blend in enumerate(blends)
            ]
            mesh = SimpleNamespace(vertices=verts, materials=mats)
            body = SimpleNamespace(vertices=np.zeros((1, 8)), materials=[])
            meshes = [[body], [mesh]] if separate_head else [[mesh]]
            lists = [({}, {1: 0}, {}, {}), ({1: 0}, {}, {}, {})] if separate_head else [({1: 0}, {}, {}, {})]
            with mock.patch.object(x360, "meshes", side_effect=meshes), \
                 mock.patch.object(x360, "world_matrices", return_value=[np.eye(4)]), \
                 mock.patch.object(x360, "lists", side_effect=lists), \
                 mock.patch.object(x360, "commands", return_value=[]), \
                 mock.patch.object(x360, "hierarchy", return_value=[]), \
                 mock.patch.object(costume_doa4, "records", return_value=[]):
                head = SimpleNamespace(name=f"{name[:3]}aa") if separate_head else None
                costume_doa4.Costume(SimpleNamespace(name=name), b"", head, b"")
            return [mat.colors[0] for mat in mesh.materials]

        source = list(range(len(depths)))
        self.assertEqual(order("aya00"), [0, 5, 6, 7, 1, 2, 3, 4])
        self.assertEqual(order("aya05", separate_head=False), source)
        self.assertEqual(order("kas00"), source)

    @unittest.skipIf(costume_format.np is None, "numpy not installed")
    def test_back_to_back_sheets_counts_only_opposing_vertices(self):
        np = costume_format.np
        # Three paired +/-Z positions (6 paired verts) plus 2 unpaired +X verts sharing
        # positions 0 and 1: only 6/8 (75%) have an opposite-normal partner, so cull stays 0.
        verts = np.array([
            [0.0, 0.0, 0.0,  0.0, 0.0,  1.0, 0.0, 0.0],
            [0.1, 0.0, 0.0,  0.0, 0.0,  1.0, 1.0, 0.0],
            [0.0, 0.1, 0.0,  0.0, 0.0,  1.0, 0.0, 1.0],
            [0.0, 0.0, 0.0,  0.0, 0.0, -1.0, 0.0, 0.0],
            [0.0, 0.1, 0.0,  0.0, 0.0, -1.0, 0.0, 1.0],
            [0.1, 0.0, 0.0,  0.0, 0.0, -1.0, 1.0, 0.0],
            [0.0, 0.0, 0.0,  1.0, 0.0,  0.0, 0.0, 0.0],
            [0.1, 0.0, 0.0,  1.0, 0.0,  0.0, 1.0, 0.0],
        ], dtype=np.float32)
        indices = np.array([0, 1, 2, -1, 3, 4, 5, -1, 6, 7, 2], dtype=np.int32)
        self.assertFalse(costume_doa4._is_back_to_back_sheets(verts, [0, 1, 2, 3, 4, 5, 6, 7]))
        hair_colors = (1.0, 1.0, 1.0, 0.0, 0.5, 0.5, 0.5, 0.0, 0.3, 0.0, 0.0, 0.0, 20.0)
        mat = x360.Material(indices, 0, hair_colors, True, False)
        model = SimpleNamespace(
            name="jan00",
            base=10,
            bone={0: 1},
            vertices=[verts],
            mesh=[SimpleNamespace(materials=[mat])],
            world=[np.eye(4)],
        )
        blob = costume_doa4.object_data(model, 0, 0, 0, {(0, 0): 0})
        out_mats = costume_format.regular_mats(blob, 0xA0, len(blob))
        self.assertEqual((out_mats[0].wc, out_mats[0].w68, out_mats[0].w6c), (0, 3, 0xFF00004C))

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

    def test_layout_enforces_shared_pair_limit_across_variants(self):
        limit = costume_format.MAX_EXTRA_SLOTS
        # limit - 2 existing pairs for Hitomi (21): kor02 + kor05 fit, adding kor06 or stock variant kor03 overflows.
        with self.assertRaisesRegex(ValueError, f"{limit} extra costume pairs"):
            import_doa4_costumes.plan_doa4_layout(
                ["kor02", "kor05", "kor06"],
                existing_next_slots={21: limit - 2},
                existing_pair_counts={21: limit - 2},
            )
        with self.assertRaisesRegex(ValueError, f"{limit} extra costume pairs"):
            import_doa4_costumes.plan_doa4_layout(
                ["kor02", "kor05", "kor03"],
                existing_next_slots={21: limit - 2},
                existing_pair_counts={21: limit - 2},
            )
        # limit - 3 existing pairs: primary kor02 + variant kor05 + stock variant kor03 reach the limit exactly.
        planned = import_doa4_costumes.plan_doa4_layout(
            ["kor02", "kor05", "kor03"],
            existing_next_slots={21: limit - 3},
            existing_pair_counts={21: limit - 3},
        )
        self.assertEqual(
            {name: stem.as_posix() for name, _, stem in planned},
            {"kor02": f"costumes/21/{limit - 3}", "kor05": f"costumes/21/{limit - 3}_1", "kor03": "costumes/21/s00_0"},
        )

    def test_plans_hairstyles_up_to_the_first_that_is_missing(self):
        cat = b"CAT\0" + bytes(20) + bytes([0x90, 0, 0, 0, 0])  # no bone 1: wears a separate head
        whole = b"CAT\0" + bytes(20) + bytes([0x90, 1, 0, 0, 0])
        bodies = {"kas00": (b"", cat), "kas02": (b"", whole), "lei01": (b"", cat)}
        planned = import_doa4_costumes.plan_doa4_layout(bodies)
        heads = dict.fromkeys(("kasaa", "kasba", "kasca", "kasda", "leiaa", "leiba"), (b"", b""))
        plan = import_doa4_costumes.plan_doa4_hair
        self.assertEqual(sorted(plan(planned, bodies, heads, (), {})), [
            ("kas00", 1, "kasca"), ("kas00", 2, "kasda"), ("kas00", 3, "kasba"), ("lei01", 1, "leiba")])
        kas00 = next(rel.name for name, _host, rel in planned if name == "kas00")
        other = {(5, f"{kas00}h2")}
        self.assertEqual([h[1] for h in plan(planned, bodies, heads, other, {}) if h[0] == "kas00"], [1])
        ours = {"kas00": {f"costumes/05/{kas00}h2"}}  # installed, with one file replaced by another mod
        self.assertEqual([h[1] for h in plan(planned, bodies, heads, other, ours) if h[0] == "kas00"], [1, 2, 3])
        del heads["kasda"]
        self.assertEqual({h[1] for h in plan(planned, bodies, heads, (), {})}, {1})

    def test_import_doa4_installs_hairstyles_beside_the_costume(self):
        body = b"CAT\0" + bytes(20) + bytes([0x90, 0, 0, 0, 0])
        with tempfile.TemporaryDirectory() as tmp:
            src, mods = Path(tmp) / "src", Path(tmp) / "mods"
            src.mkdir()
            for stem in ("kas00", "kasAA", "kasBA", "kasCA", "kasDA"):
                (src / f"{stem}.tpr").write_bytes(stem.lower().encode())
                (src / f"{stem}.cat").write_bytes(body)

            def run(fail=()):
                def convert(name, _body, _cat, head, *_a, **_kw):
                    if name in fail:
                        raise ValueError("bad head")
                    return head, b"cat", b"mcl" if name == "kas00" else b"", []
                with mock.patch.object(import_doa4_costumes, "require_numpy"), \
                     mock.patch.object(import_doa4_costumes, "load_stock_host_data", return_value=({"kas": b"tc"}, {"kas": {}})), \
                     mock.patch.object(import_doa4_costumes, "load_stock_shadow_prisms", return_value={}), \
                     mock.patch.object(import_doa4_costumes, "load_stock_effect_packs", return_value={}), \
                     mock.patch.object(import_doa4_costumes, "convert_doa4_costume", side_effect=convert), \
                     mock.patch.object(import_doa4_costumes, "run_parallel", side_effect=lambda fn, tasks, _j: [fn(t) for t in tasks]), \
                     contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                    self.assertEqual(import_doa4_costumes.import_doa4(src, tmp, mods, jobs=1), 0)
                folder = mods / "kas00" / "costumes"
                return ({p.name: p.read_bytes() for p in (folder / "05").glob("*.xpr")},
                        json.loads((folder / "._doa4_manifest.json").read_text(encoding="utf-8"))["stems"])

            # Without a manifest only the files of an import from before it had one go.
            folder = mods / "kas00/costumes/05"
            folder.mkdir(parents=True)
            for name in ("r00.xpr", "r00.cat", "s00_0.xpr", "s00_0.cat"):
                (folder / name).write_bytes(b"mine")
            files, _stems = run()
            self.assertNotIn("r00.xpr", files)
            self.assertEqual(files["s00_0.xpr"], b"mine")
            self.assertIn(b"kasaa", files.values())
            shutil.rmtree(mods / "kas00")
            files, stems = run()
            self.assertEqual(files, {"s00_0.xpr": b"kasaa", "s00_0h1.xpr": b"kasca",
                                     "s00_0h2.xpr": b"kasda", "s00_0h3.xpr": b"kasba"})
            self.assertEqual(stems, {"kas00": "costumes/05/s00_0", "kas00h1": "costumes/05/s00_0h1",
                                     "kas00h2": "costumes/05/s00_0h2", "kas00h3": "costumes/05/s00_0h3"})
            # Neither a costume import nor this one counts them, and the column stays the costume's.
            self.assertEqual(costume_format.extra_pair_counts_in(mods), {5: 1})
            # One that another mod retextures stays, also where only theirs has the file.
            (mods / "mine/costumes/05").mkdir(parents=True)
            (mods / "mine/costumes/05/s00_0h1.xpr").write_bytes(b"mine")
            self.assertEqual(run(), (files, stems))
            (mods / "kas00/costumes/05/s00_0h1.xpr").unlink()
            self.assertEqual(costume_format.extra_pair_counts_in(mods), {5: 2})
            self.assertEqual(run(), (files, stems))
            # Half of one is not completed: no slot was reserved for it.
            (mods / "kas00/costumes/05/s00_0h1.cat").unlink()
            self.assertEqual(sorted(run()[1]), ["kas00"])
            shutil.rmtree(mods / "mine")
            self.assertEqual(run(), (files, stems))
            # A player's own costume in the folder keeps its slot, and the import its column.
            (mods / "kas00/costumes/05/00.xpr").write_bytes(b"mine")
            (mods / "kas00/costumes/05/00.cat").write_bytes(b"mine")
            self.assertEqual(costume_format.find_mod_primary_slots(mods), {})
            files, again = run()
            self.assertEqual((files.pop("00.xpr"), len(files), again), (b"mine", 4, stems))
            (mods / "kas00/costumes/05/00.xpr").unlink()
            # So does a hairstyle of theirs, which ends the import's.
            manifest = mods / "kas00/costumes/._doa4_manifest.json"
            manifest.write_text(json.dumps({"stems": {"kas00": stems["kas00"], "kas00h1": stems["kas00h1"]}}), encoding="utf-8")
            (mods / "kas00/costumes/05/s00_0h2.xpr").write_bytes(b"mine")
            files, again = run()
            self.assertEqual((files["s00_0h2.xpr"], sorted(again)), (b"mine", ["kas00", "kas00h1"]))
            manifest.write_text(json.dumps({"stems": stems}), encoding="utf-8")
            # A hairstyle that will not convert leaves out only itself and those after it.
            files, stems = run(fail={"kas00h2"})
            self.assertEqual(sorted(files), ["s00_0.xpr", "s00_0h1.xpr"])
            self.assertEqual(sorted(stems), ["kas00", "kas00h1"])
            # An import in a renamed folder keeps its column too.
            (mods / "kas00/costumes").rename(mods / "kas00/Costumes")
            self.assertEqual(run(fail={"kas00h2"}), (files, stems))

    def test_reimport_keeps_a_players_own_files_in_the_costume_folder(self):
        with tempfile.TemporaryDirectory() as tmp:
            mods = Path(tmp)
            folder = mods / "kas00/costumes/05"

            def publish(stem):
                import_doa4_costumes._publish_mod_dir(
                    mods, "kas00", Path("costumes/05") / stem, b"x", b"c", b"", [(b"x", b"c", b"m"), (b"x", b"c", b"")])

            publish("s00_0")
            for name in ("09h1", "s00_1h1"):
                (folder / f"{name}.xpr").write_bytes(b"mine")
                (folder / f"{name}.cat").write_bytes(b"mine")
            publish("s00_1")  # its own hairstyles stop at the player's
            self.assertEqual(sorted(p.name for p in folder.glob("*.xpr")), ["09h1.xpr", "s00_1.xpr", "s00_1h1.xpr"])
            self.assertEqual((folder / "s00_1h1.xpr").read_bytes(), b"mine")
            self.assertEqual(list(folder.glob("*.mcl")), [])
            # The costume's slot is the import's, though the player's is lower.
            publish("08")
            for ext in ("xpr", "cat"):
                (folder / f"00.{ext}").write_bytes(b"mine")
            self.assertEqual(costume_format.find_mod_primary_slots(mods), {"kas00": (5, 8)})
            for ext in ("xpr", "cat"):
                (folder / f"00.{ext}").unlink()
            # Nor is one replaced by the costume itself.
            with self.assertRaises(OSError):
                publish("09h1")
            import_doa4_costumes._remove_stale_costumes(mods, "kas00")
            import_doa4_costumes._remove_stale_costumes(mods, "kas00")  # a second time too
            self.assertEqual(sorted(p.stem for p in folder.iterdir()), ["09h1", "09h1", "s00_1h1", "s00_1h1"])
            self.assertEqual(costume_format.doa4_listed_stems(mods / "kas00/costumes"), set())
            # Also when the import's own files were already deleted.
            publish("s00_2")
            for path in folder.glob("s00_2*"):
                path.unlink()
            import_doa4_costumes._remove_stale_costumes(mods, "kas00")
            self.assertEqual(costume_format.doa4_listed_stems(mods / "kas00/costumes"), set())

    def test_pair_counts_leave_out_only_hairstyles_the_import_owns(self):
        with tempfile.TemporaryDirectory() as tmp:
            mods = Path(tmp)
            import_doa4_costumes._publish_mod_dir(
                mods, "kas00", Path("costumes/05/s00_0"), b"x", b"c", b"", [(b"x", b"c", b"")] * 3)
            self.assertEqual(costume_format.extra_pair_counts_in(mods), {5: 1})
            (mods / "kas00/costumes").rename(mods / "kas00/Costumes")  # the game finds it in any case
            self.assertEqual(costume_format.extra_pair_counts_in(mods), {5: 1})
            (mods / "kas00/Costumes").rename(mods / "kas00/costumes")
            (mods / "kas00/costumes/05/00h1.xpr").write_bytes(b"x")  # a player's own, in the import's folder
            (mods / "kas00/costumes/05/00h1.cat").write_bytes(b"c")
            (mods / "mine/costumes/05").mkdir(parents=True)
            (mods / "mine/costumes/05/s00_0h2.cat").write_bytes(b"c")  # replaces half of one
            self.assertEqual(costume_format.active_costume_pairs_in(mods), {5: {"s00_0", "00h1"}})
            (mods / "mine/costumes/05/s00_0h1.cat").write_bytes(b"c")  # now no DOA4 one is before it
            self.assertEqual(costume_format.active_costume_pairs_in(mods),
                             {5: {"s00_0", "00h1", "s00_0h1", "s00_0h2"}})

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
            manifest = json.loads((mods / "kas00" / "costumes" / "._doa4_manifest.json").read_text(encoding="utf-8"))
            self.assertEqual(manifest, {"stems": {"kas00": "costumes/05/s00_0"}})

    def test_import_doa4_partial_source_keeps_the_old_receipt(self):
        def run(source, mods, names):
            hosts = {n[:3] for n in names}
            with mock.patch.object(import_doa4_costumes, "require_numpy"), \
                 mock.patch.object(import_doa4_costumes, "collect_doa4_sources",
                                   return_value=({n: (b"t", b"c") for n in names}, {})), \
                 mock.patch.object(import_doa4_costumes, "load_stock_host_data",
                                   return_value=({h: b"tc" for h in hosts}, {h: {} for h in hosts})), \
                 mock.patch.object(import_doa4_costumes, "run_parallel",
                                   return_value=[(n, b"X", b"C", b"", [], None) for n in names]):
                self.assertEqual(import_doa4_costumes.import_doa4(source, mods, mods, jobs=1), 0)

        with tempfile.TemporaryDirectory() as tmp:
            mods = Path(tmp) / "mods"
            receipt = mods / import_doa4_costumes.RECEIPT_NAME
            loose = Path(tmp) / "loose"
            loose.mkdir()
            (loose / "kas00.tpr").touch()
            # Christie cannot be converted without her base costume, and other mods are not DOA4 costumes.
            for name in ("cri00", "doa3-kasa0"):
                other = mods / name / "costumes" / "20" / "00.xpr"
                other.parent.mkdir(parents=True)
                other.touch()
            old = json.dumps({"christie": False, "layout": import_doa4_costumes.RECEIPT_LAYOUT - 1})
            new = {"christie": False, "layout": import_doa4_costumes.RECEIPT_LAYOUT}
            # Installs from before the importer's manifest count too.
            run(loose, mods, ["kas00", "kor02"])
            (mods / "kor02" / import_doa4_costumes.MANIFEST_REL).unlink()
            receipt.write_text(old, encoding="utf-8")
            run(loose, mods, ["kas00"])
            self.assertEqual(receipt.read_text(encoding="utf-8"), old)
            run(loose, mods, ["kas00", "kor02"])
            self.assertEqual(json.loads(receipt.read_text(encoding="utf-8")), new)
            # A disc import completes even when a loose costume is not on the disc.
            receipt.write_text(old, encoding="utf-8")
            run(Path(tmp) / "doa4.iso", mods, ["kas00"])
            self.assertEqual(json.loads(receipt.read_text(encoding="utf-8")), new)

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

    def test_import_doa4_invalid_stock_effect_table_fails_only_affected_host(self):
        ok_cat = b"CAT\0" + bytes(20) + bytes([0x90, 1, 0, 0, 0])
        # The effect table starts past the end of this synthetic CAT.
        bad_tng = struct.pack("<5I", 0x20, 20, 28, 28, 28) + struct.pack("<2I", 64, 16)
        bodies = {"gen02": (b"t", ok_cat), "tng00": (b"t", ok_cat)}
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            mods = root / "mods"
            with mock.patch.object(import_doa4_costumes, "require_numpy"), \
                 mock.patch.object(import_doa4_costumes, "collect_doa4_sources", return_value=(bodies, {})), \
                 mock.patch.object(import_doa4_costumes, "load_stock_host_data",
                                   return_value=({"gen": b"tc", "tng": bad_tng}, {"gen": {}, "tng": {}})), \
                 mock.patch.object(import_doa4_costumes, "convert_doa4_costume", return_value=(b"X", b"C", b"", [])):
                errors = io.StringIO()
                with contextlib.redirect_stderr(errors):
                    rc = import_doa4_costumes.import_doa4(root / "doa4.iso", root, mods, jobs=1)
            self.assertEqual(rc, 1)
            self.assertEqual((mods / "gen02" / "costumes" / "06" / "00.xpr").read_bytes(), b"X")
            self.assertFalse((mods / "tng00").exists())
            self.assertFalse((mods / import_doa4_costumes.RECEIPT_NAME).exists())
            self.assertIn("tng00: ERROR", errors.getvalue())
            self.assertIn("truncated tag-0x10 effect table in CAT", errors.getvalue())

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
            mesh=[], high={}, low={}, extra={1: [], 9: []},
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

    def test_object_limit_enforced_without_effect_pack(self):
        model = SimpleNamespace(mesh=[None] * 128, effect_pack=None)
        costume_doa4.check_object_limit(model)
        model.mesh = [None] * 129
        with self.assertRaisesRegex(ValueError, "128-object"):
            costume_doa4.check_object_limit(model)
        model.high, model.low = {}, {}
        model.shadow = {b: 0 for b in range(15)}
        model.extra, model.notes, model.shortened = {1: [], 9: []}, [], []
        with self.assertRaisesRegex(ValueError, "128-object"):
            costume_doa4.make_cat(model, struct.pack("<I", 0x20))

    def test_prune_unused_objects_compacts_middle_holes_and_remaps_references(self):
        src = bytearray(0x48)
        src[2] = 2
        struct.pack_into(">I", src, 0x44, 0x20)
        head_src = bytearray(0x48)
        struct.pack_into(">I", head_src, 0x44, 0x20)
        model = SimpleNamespace(
            mesh=[f"m{i}" for i in range(8)],
            vertices=[f"v{i}" for i in range(8)],
            world=[f"w{i}" for i in range(8)],
            high={0: 4, 1: 0},
            low={0: 0, 1: 2},
            shadow={b: 4 for b in range(15)},
            joint={1: 2},
            extra={1: [(0, 5)], 9: []},
            bone={i: i % 3 for i in range(8)},
            local={5},
            entries=[(1, 0, 5, src, 65535), (1, 0, 6, head_src, 65535)],
            base=6,
            notes=[],
        )
        with mock.patch.object(costume_doa4, "low_maps", return_value=[(4, 0, b"")]), \
             mock.patch.object(costume_doa4, "mcl_objects", return_value={6}):
            self.assertEqual(costume_doa4.prune_unused_objects(model), 3)
        self.assertEqual(model.mesh, ["m0", "m2", "m4", "m5", "m6"])
        self.assertEqual(model.vertices, ["v0", "v2", "v4", "v5", "v6"])
        self.assertEqual(model.world, ["w0", "w2", "w4", "w5", "w6"])
        self.assertEqual(model.base, 4)
        self.assertEqual(model.orig_base, 6)
        self.assertEqual(model.obj_map, [0, None, 1, None, 2, 3, 4, None])
        self.assertEqual(model.obj_source, [(0, 0), (0, 2), (0, 4), (0, 5), (1, 0)])
        self.assertEqual(model.high, {0: 2, 1: 0})
        self.assertEqual(model.low, {0: 0, 1: 1})
        self.assertEqual(model.shadow, {b: 2 for b in range(15)})
        self.assertEqual(model.joint, {1: 1})
        self.assertEqual(model.extra, {1: [(0, 3)], 9: []})
        self.assertEqual(model.bone, {0: 0, 1: 2, 2: 1, 3: 2, 4: 0})
        self.assertEqual(model.local, {3})
        self.assertEqual([(e[2], e[4]) for e in model.entries], [(3, 65535), (4, 65535)])
        self.assertEqual(costume_format.remap_model_object(model, 5), 3)
        self.assertIn("3 unreferenced objects removed", model.notes)
        with mock.patch.object(costume_doa4, "low_maps", return_value=[(4, 0, b"")]), \
             mock.patch.object(costume_doa4, "mcl_objects", return_value={6}):
            self.assertEqual(costume_doa4.prune_unused_objects(model), 0)
        unknown = SimpleNamespace(
            mesh=[f"m{i}" for i in range(4)], vertices=[], world=[], high={0: 0},
            low={}, shadow={}, joint={}, extra={1: [], 9: []}, bone={}, local=set(),
            entries=[], base=4, notes=[],
        )
        with mock.patch.object(costume_doa4, "low_maps", return_value=[]), \
             mock.patch.object(costume_doa4, "mcl_objects", return_value=None):
            self.assertEqual(costume_doa4.prune_unused_objects(unknown), 0)

        # MPP-only morph targets are retained even when no draw/physics/MCL list names them.
        mpp_only = SimpleNamespace(
            mesh=[f"m{i}" for i in range(4)],
            vertices=[f"v{i}" for i in range(4)],
            world=[f"w{i}" for i in range(4)],
            high={0: 0}, low={0: 0}, shadow={0: 0}, joint={},
            extra={1: [], 9: []}, bone={0: 0}, local=set(), entries=[],
            cats=[(b"fake", 0)], base=4, notes=[],
        )
        with mock.patch.object(costume_doa4, "low_maps", return_value=[]), \
             mock.patch.object(costume_doa4, "mcl_objects", return_value=set()), \
             mock.patch.object(costume_doa4, "mpp_info",
                               side_effect=lambda _m, s: (b"fake", 0, 2, 0, 1) if s == 0 else None):
            self.assertEqual(costume_doa4.prune_unused_objects(mpp_only), 2)
        self.assertEqual(mpp_only.mesh, ["m0", "m2"])
        self.assertEqual(mpp_only.obj_map, [0, None, 1, None])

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

    def test_layout_uses_free_rows_below_last_and_resolves_loose_variant_against_installed_primary(self):
        last = costume_format.MAX_EXTRA_SLOTS - 1
        # Last row occupied alone -> kas02 allocates free row 00 while honoring the pair budget.
        planned = import_doa4_costumes.plan_doa4_layout(
            ["kas02"],
            existing_next_slots={5: last + 1},
            existing_occupied_slots={5: {last}},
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
            # One pair below the limit for Hitomi: 1 pair remains, so --only kor02 must succeed
            # even though kor05 is also in the source!
            last = costume_format.MAX_EXTRA_SLOTS - 1
            for s in range(last):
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
            self.assertEqual((mods / "kor02" / "costumes" / "21" / f"{last}.xpr").read_bytes(), b"X2")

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

    def test_pose_tables_reads_zero_source_and_fixed_stride_transition_chains(self):
        # Build a minimal DOA2U 0x20 CAT with an APA block whose table 0 has:
        # - src_shape = 0 (previously skipped because src_shape was read as count=0)
        # - a 1-in-between entry (5, 1, 6, 0) followed by five 2-in-between entries
        #   (previously misaligned by stepping 2+1=3 and truncated at 4).
        sec_a = bytearray(0x18)
        apa_off = len(sec_a)
        struct.pack_into("<2I", sec_a, 0, apa_off, 6)
        sec_a += b"apa\0" + struct.pack("<II", 1, 0)  # placeholder table ptr
        pairs_off = len(sec_a)
        pairs = [(0, 0), (1, 1), (6, 5), (3, 7), (13, 10), (14, 13), (16, 16)]
        for c, s in pairs:
            sec_a += bytes((c, s))
        sec_a += bytes(-len(sec_a) % 4)
        trans_rows_off = len(sec_a)
        rows = [
            (1, 2, 2, 3),
            (5, 1, 6, 0),
            (7, 2, 8, 9),
            (10, 2, 11, 12),
            (13, 2, 14, 15),
            (16, 2, 17, 18),
        ]
        for row in rows:
            sec_a += bytes(row)
        sec_a += b"\xff\x00\x00\x00"
        trans_hdr_off = len(sec_a)
        sec_a += struct.pack("<2I", 0, trans_rows_off)  # src_shape=0!
        tab_off = len(sec_a)
        sec_a += struct.pack("<5I", len(pairs), pairs_off, 1, trans_hdr_off, 0)
        struct.pack_into("<I", sec_a, apa_off + 8, tab_off)
        cat = struct.pack("<5I", 0x20, 0x14, 0x14 + len(sec_a), 0, 0x14 + len(sec_a)) + bytes(sec_a)
        parsed_pairs, parsed_chains = costume_format.pose_tables(cat)[0]
        self.assertEqual(parsed_pairs, pairs)
        self.assertEqual(parsed_chains, {
            1: [2, 3], 5: [6], 7: [8, 9], 10: [11, 12], 13: [14, 15], 16: [17, 18],
        })

    @unittest.skipIf(costume_format.np is None, "numpy not installed")
    def test_hand_pose_keys_uses_doa4_apa_and_thumb_aware_fallback(self):
        np = costume_format.np
        # Build a synthetic DOA4 body_cat with APA[0]:
        # code 0->0, code 1->1 (fist, chain 2,3), code 6->4 (chop, chain 5,6),
        # code 10->7 (splayed, chain 8,9), code 14->10 (thumbs up, chain 11,12).
        # Give the missing code a raised thumb. Fingertips alone would tie and select fist (1).
        buf = bytearray(b"CAT\0" + bytes(20))
        apa_start = len(buf)
        buf += b"\x00apa" + struct.pack(">II", 1, 0)
        pairs_off = len(buf)
        doa4_pairs = [(0, 0), (1, 1), (6, 4), (10, 7), (14, 10)]
        for c, s in doa4_pairs:
            buf += bytes((c, s))
        buf += bytes(-len(buf) % 4)
        rows_off = len(buf)
        for row in [(1, 2, 2, 3), (4, 2, 5, 6), (7, 2, 8, 9), (10, 2, 11, 12)]:
            buf += bytes(row)
        buf += b"\xff\x00\x00\x00"
        thdr_off = len(buf)
        buf += struct.pack(">2I", 0, rows_off)
        tab_off = len(buf)
        buf += struct.pack(">4I", len(doa4_pairs), pairs_off, 1, thdr_off)
        struct.pack_into(">I", buf, apa_start + 8, tab_off)

        # Synthetic hand vertices: wrist, 4 fingertips at x=-0.20, thumb at x=-0.10 z=+0.08.
        rest = np.array([
            [-0.02, 0.0, 0.0],
            [-0.10, 0.0, -0.04],
            [-0.10, 0.0, +0.08],  # thumb
            [-0.20, 0.0, -0.04],
            [-0.20, 0.0, -0.01],
            [-0.20, 0.0, +0.02],
            [-0.20, 0.0, +0.05],
        ], dtype=np.float32)
        fist = rest.copy()
        fist[3:, 0] += 0.09  # curl fingertips
        fist[2, 2] -= 0.03   # tuck thumb
        thumbs_up = rest.copy()
        thumbs_up[3:, 0] += 0.09  # same curled fingertips as fist
        thumbs_up[2, 2] += 0.06   # thumb sticking straight out!
        chop = rest.copy()
        chop[3:, 0] -= 0.01
        splayed = rest.copy()
        splayed[2, 2] += 0.04

        doa4_poses = np.stack([rest] * 13)
        doa4_poses[1] = fist
        doa4_poses[4] = chop
        doa4_poses[7] = splayed
        doa4_poses[10] = thumbs_up

        # Template has codes: 0->0, 1->1 (chain 2,3), 10->4, 6->5 (chain 6), 8->7 (missing)
        tmpl_table = [(0, 0), (1, 1), (10, 4), (6, 5), (8, 7)]
        tmpl_chains = {1: [2, 3], 5: [6]}
        stock_poses = [rest, fist, rest, rest, splayed, chop, rest, thumbs_up]

        model = SimpleNamespace(name="test", body_cat=bytes(buf))
        with mock.patch.object(costume_doa4, "mpp_info", return_value=(None, 0, 0, 0, 13)), \
             mock.patch.object(costume_doa4, "pose_tables", return_value=[(tmpl_table, tmpl_chains)]), \
             mock.patch.object(costume_doa4, "apv_sets", return_value=[(0, 0, None, stock_poses, None, None)]), \
             mock.patch.object(costume_doa4, "mpp", return_value=(np.arange(len(rest)), np.arange(len(rest)), doa4_poses)):
            keys = costume_doa4.pose_keys(model, b"", 0, 8)
        self.assertEqual(keys, [0, 1, 2, 3, 7, 4, 5, 10])

    @unittest.skipIf(costume_format.np is None, "numpy not installed")
    def test_hand_pose_keys_rejects_mismatched_authored_apa_code(self):
        np = costume_format.np
        # DOA4 APA[0] has code 0->0, code 1->1 (fist, chain 2,3), code 10->4 (flat/splayed,
        # chain 5,6), code 6->7 (chop, chain 8,9), and code 13->10 (authored special pose).
        buf = bytearray(b"CAT\0" + bytes(20))
        apa_start = len(buf)
        buf += b"\x00apa" + struct.pack(">II", 1, 0)
        pairs_off = len(buf)
        doa4_pairs = [(0, 0), (1, 1), (10, 4), (6, 7), (13, 10)]
        for c, s in doa4_pairs:
            buf += bytes((c, s))
        buf += bytes(-len(buf) % 4)
        rows_off = len(buf)
        for row in [(1, 2, 2, 3), (4, 2, 5, 6), (7, 2, 8, 9)]:
            buf += bytes(row)
        buf += b"\xff\x00\x00\x00"
        thdr_off = len(buf)
        buf += struct.pack(">2I", 0, rows_off)
        tab_off = len(buf)
        buf += struct.pack(">4I", len(doa4_pairs), pairs_off, 1, thdr_off)
        struct.pack_into(">I", buf, apa_start + 8, tab_off)

        rest = np.array([
            [-0.02, 0.0, 0.0],
            [-0.10, 0.0, -0.04],
            [-0.10, 0.0, +0.05],   # thumb
            [-0.16, 0.0, -0.02],
            [-0.16, 0.0, -0.005],
            [-0.16, 0.0, +0.01],
            [-0.16, 0.0, +0.025],
        ], dtype=np.float32)
        fist = rest.copy()
        fist[3:, 0] += 0.08
        fist[3:, 1] -= 0.01
        fist[2, 2] -= 0.02
        relaxed_curl = rest.copy()
        relaxed_curl[3:, 0] += 0.025
        relaxed_curl[3:, 1] -= 0.025
        splayed = rest.copy()
        splayed[3:, 0] -= 0.01
        splayed[3:, 1] += 0.015
        splayed[3:, 2] += np.array([-0.02, -0.005, +0.01, +0.025], dtype=np.float32)
        splayed[2, 2] += 0.04
        chop = rest.copy()
        chop[3:, 0] -= 0.01
        chop[3:, 1] += 0.01
        # Slightly different authored pose (small delta) must keep its APA code.
        special_stock = chop.copy()
        special_stock[3:, 1] += 0.003
        special_doa4 = chop.copy()
        special_doa4[3:, 1] += 0.008

        doa4_poses = np.stack([rest] * 11)
        doa4_poses[1] = fist
        doa4_poses[2] = relaxed_curl  # fist in-between matches DOA2U relaxed code 10
        doa4_poses[3] = 0.5 * (relaxed_curl + fist)
        doa4_poses[4] = splayed       # DOA4 re-authored code 10 to flat/splayed
        doa4_poses[7] = chop
        doa4_poses[10] = special_doa4

        # Template: 0->0, 1->1 (chain 2,3), 10->4 (relaxed curl), 6->5 (chain 6), 13->7.
        tmpl_table = [(0, 0), (1, 1), (10, 4), (6, 5), (13, 7)]
        tmpl_chains = {1: [2, 3], 5: [6]}
        stock_poses = [rest, fist, relaxed_curl, 0.5 * (relaxed_curl + fist), relaxed_curl, chop, rest, special_stock]

        model = SimpleNamespace(name="kor00", body_cat=bytes(buf))
        with mock.patch.object(costume_doa4, "mpp_info", return_value=(None, 0, 0, 0, 11)), \
             mock.patch.object(costume_doa4, "pose_tables", return_value=[(tmpl_table, tmpl_chains)]), \
             mock.patch.object(costume_doa4, "apv_sets", return_value=[(0, 0, None, stock_poses, None, None)]), \
             mock.patch.object(costume_doa4, "mpp", return_value=(np.arange(len(rest)), np.arange(len(rest)), doa4_poses)):
            keys = costume_doa4.pose_keys(model, b"", 0, 8)
        # Code 10 (dst=4) rejects DOA4's splayed pose 4 and picks relaxed pose 2;
        # fist (1), chop (7), and slightly shifted authored code 13 (10) stay on their APA codes.
        self.assertEqual(keys, [0, 1, 2, 3, 2, 7, 8, 10])

        # If the right hand has more poses than the left hand (e.g. left has 10, right has 11),
        # candidates must stay within the shared count (< 10) so hand_sets never indexes out of range.
        doa4_poses_asym = np.concatenate([doa4_poses, [relaxed_curl]], axis=0)  # pose 11 matches relaxed_curl
        def asym_info(_model, slot):
            return (None, 0, 0, 0, 12 if slot == 0 else 10)
        with mock.patch.object(costume_doa4, "mpp_info", side_effect=asym_info), \
             mock.patch.object(costume_doa4, "pose_tables", return_value=[(tmpl_table, tmpl_chains)]), \
             mock.patch.object(costume_doa4, "apv_sets", return_value=[(0, 0, None, stock_poses, None, None)]), \
             mock.patch.object(costume_doa4, "mpp", return_value=(np.arange(len(rest)), np.arange(len(rest)), doa4_poses_asym)):
            asym_keys = costume_doa4.pose_keys(model, b"", 0, 8)
        self.assertTrue(all(k < 10 for k in asym_keys), asym_keys)
        self.assertEqual(asym_keys[4], 2)

    @unittest.skipIf(costume_format.np is None, "numpy not installed")
    def test_hand_sets_shares_positions_across_normal_seams_and_weld_per_object(self):
        np = costume_format.np
        # Two vertices at the exact same 3D position with opposite normals (hard seam),
        # plus one fallback normal mismatch on pose 1: positions must still align and share.
        rposes = np.array([
            [[-0.1, 0.0, 0.0, 0.0, 1.0, 0.0], [-0.1, 0.0, 0.0, 0.0, -1.0, 0.0]],
            [[-0.2, 0.1, 0.0, 1.0, 0.0, 0.0], [-0.2, 0.1, 0.0, 0.0, -1.0, 0.0]],
        ], dtype=np.float32)
        lposes = np.array([
            [[0.1, 0.0, 0.0, 0.0, -1.0, 0.0], [0.1, 0.0, 0.0, 0.0, 1.0, 0.0]],
            [[0.2, 0.1, 0.0, 0.0, -1.0, 0.0], [0.2, 0.1, 0.0, 1.0, 0.0, 0.0]],  # fallback +X normal
        ], dtype=np.float32)
        model = SimpleNamespace(high={11: 10, 5: 11})

        def fake_mpp(_m, slot):
            return (np.array([0, 1]), np.array([0, 1]), rposes if slot == 0 else lposes)

        with mock.patch.object(costume_doa4, "mpp", side_effect=fake_mpp):
            out = list(costume_doa4.hand_sets(model, [0, 1]))
        # Positions match byte-for-byte after alignment; differing pose-1 normals stay distinct.
        np.testing.assert_array_equal(out[0][2][:, :, :3], out[1][2][:, :, :3])
        self.assertFalse(np.allclose(out[0][2][:, :, 3:], out[1][2][:, :, 3:]))

        # Per-object welding: a valid MULTI_CLOTH layer on obj 5 still allows welding unprotected obj 3.
        mc_off = 32
        layer_off = 64
        wr_off = 128
        cat = bytearray(256)
        struct.pack_into(">I", cat, 20, mc_off)
        cat[mc_off:mc_off + 11] = b"MULTI_CLOTH"
        struct.pack_into(">2I", cat, mc_off + 24, 1, 32)  # cnt=1, tbl=32 -> mc_off+32 = 64
        struct.pack_into(">I", cat, mc_off + 32, layer_off)  # layer at mc_off+64 = 96
        struct.pack_into(">I", cat, mc_off + layer_off + 24 + 6 * 4, wr_off - layer_off)
        struct.pack_into(">6I", cat, mc_off + wr_off + 24, 5, 0, 0, 1, 0, 0)  # targets obj 5

        verts3 = np.zeros((3, 8), dtype=np.float32)
        verts3[2, 0] = 1.0
        verts5 = np.zeros((3, 8), dtype=np.float32)
        mats = {i: SimpleNamespace(indices=np.array([0, 1, 2])) for i in range(6)}
        wmodel = SimpleNamespace(
            cats=[(bytes(cat), 0)],
            entries=[],
            joint={},
            base=6,
            vertices=[np.zeros((1, 8), np.float32)] * 3 + [verts3, np.zeros((1, 8), np.float32), verts5],
            mesh=[SimpleNamespace(materials=[mats[i]]) for i in range(6)],
        )
        poses = np.zeros((2, 2, 3), dtype=np.float32)
        wsets = [
            (3, np.array([0, 1]), poses.copy()),
            (5, np.array([0, 1]), poses.copy()),
        ]
        removed = costume_doa4._weld_morph_vertices(wmodel, wsets)
        self.assertEqual(removed, 1)  # obj 3 welded (2 -> 1), obj 5 protected by MULTI_CLOTH
        self.assertEqual(len(wsets[0][1]), 1)
        self.assertEqual(len(wsets[1][1]), 2)

    @unittest.skipIf(costume_format.np is None, "numpy not installed")
    def test_fit_morphs_keeps_thumb_pose_distinct_when_merging_after_pruning(self):
        np = costume_format.np
        # Wrist (0) and palm (1) are static and stripped first by _fit_morphs;
        # without unpruned hand_refs, thumb (2) falls outside the normalized x band
        # so thumbs_up (4) ties fist (1) at distance 0.0 and gets merged away.
        rest = np.array([
            [-0.02, 0.0,  0.00],  # wrist (static)
            [-0.10, 0.0, -0.04],  # palm (static)
            [-0.10, 0.0,  0.08],  # thumb
            [-0.20, 0.0, -0.04],
            [-0.20, 0.0, -0.01],
            [-0.20, 0.0,  0.02],
            [-0.20, 0.0,  0.05],
        ], dtype=np.float32)
        fist = rest.copy()
        fist[3:, 0] += 0.09
        fist[2, 2] -= 0.02
        fist_mid = 0.25 * rest + 0.75 * fist
        open_h = rest.copy()
        open_h[3:, 0] -= 0.06
        thumbs_up = rest.copy()
        thumbs_up[3:, 0] += 0.09
        thumbs_up[2, 2] += 0.06
        poses = np.stack([rest, fist, fist_mid, open_h, thumbs_up])
        vi = np.arange(len(rest))
        # Build sets with 5 poses plus dummy eyes/mouth sets (as in real DOA4 costumes);
        # pick room just below 5 distinct poses so exactly 1 merge runs.
        face_dummy = np.zeros((5, 1, 3), dtype=np.float32)
        full_sets = [
            (0, vi, poses.copy()),
            (1 | 0x80000000, vi, poses.copy()),
            (2, np.array([0]), face_dummy.copy()),
            (3, np.array([0]), face_dummy.copy()),
        ]
        moving = np.array([2, 3, 4, 5, 6])
        pruned_sets = [
            (0, moving, poses[:, moving].copy()),
            (1 | 0x80000000, moving, poses[:, moving].copy()),
            (2, np.array([0]), face_dummy.copy()),
            (3, np.array([0]), face_dummy.copy()),
        ]
        room = len(costume_doa4._pack_doa4_apv(pruned_sets)) - 1
        notes = []
        with mock.patch.object(costume_doa4, "pose_tables", return_value=[([], {})]):
            apv = costume_doa4._fit_morphs(full_sets, b"", room, notes)
        self.assertIn("1 hand poses merged", notes)
        cat = struct.pack("<5I", 0x20, 20, 20, 20, 20 + len(apv)) + apv
        parsed = costume_format.apv_sets(cat)
        merged_r = parsed[0][3]
        merged_l = parsed[1][3]
        # fist_mid (2) merges into fist (1); thumbs_up (4) stays distinct from fist (1).
        self.assertFalse(np.array_equal(merged_r[4], merged_r[1]))
        self.assertTrue(np.array_equal(merged_r[2], merged_r[1]))
        for s in range(5):
            np.testing.assert_array_equal(merged_r[s], merged_l[s])

        # Second check: verify drop_hand_pose updates refs when gone < to across consecutive merges.
        order = [0, 3, 2, 1, 4]  # 0=rest, 1=open, 2=fist_mid, 3=fist, 4=thumbs_up
        r_ord = poses[order].copy()
        r_ord[1, 3:, 0] = rest[3:, 0] - 0.03  # dist(rest, open)=0.333 < dist(fist, thumbs_up)=0.444
        refs_ord = (r_ord.copy(), r_ord.copy())
        sets_ord = [(0, moving, r_ord[:, moving].copy()), (1 | 0x80000000, moving, r_ord[:, moving].copy())]
        self.assertTrue(costume_doa4.drop_hand_pose(sets_ord, refs=refs_ord))
        self.assertTrue(costume_doa4.drop_hand_pose(sets_ord, refs=refs_ord))
        # After 2 merges (5 -> 3 unique poses), thumbs_up (4) remains distinct from fist (3).
        self.assertFalse(np.array_equal(sets_ord[0][2][4], sets_ord[0][2][3]))
        np.testing.assert_array_equal(sets_ord[0][2], sets_ord[1][2])
        # Every pose sharing bytes in sets_ord also shares the same ref geometry.
        for s in range(5):
            for t in range(s + 1, 5):
                if np.array_equal(sets_ord[0][2][s], sets_ord[0][2][t]):
                    np.testing.assert_array_equal(refs_ord[0][s], refs_ord[0][t])

        # Third check: shared hand in-betweens must sync hand_refs when chain index < dst.
        # Pose 1 is an in-between of dst=3 (fist) placed near rest; without syncing
        # hand_refs[k][1] = hand_refs[k][3], group [1, 3] is measured by old pose 1
        # and mistakenly merges fist (3) into rest (0) instead of merging fist_mid (2) into fist (3).
        near_rest = 0.9 * rest + 0.1 * open_h
        chain_poses = np.stack([rest, near_rest, fist_mid, fist, open_h, thumbs_up])
        chain_face = np.zeros((6, 1, 3), dtype=np.float32)
        chain_sets = [
            (0, vi, chain_poses.copy()),
            (1 | 0x80000000, vi, chain_poses.copy()),
            (2, np.array([0]), chain_face.copy()),
            (3, np.array([0]), chain_face.copy()),
        ]
        # Room just below 5 distinct poses (after pose 1 is collapsed onto dst=3) forces 1 merge.
        post_chain = chain_poses.copy()
        post_chain[1] = post_chain[3]
        post_chain_sets = [
            (0, moving, post_chain[:, moving].copy()),
            (1 | 0x80000000, moving, post_chain[:, moving].copy()),
            (2, np.array([0]), chain_face.copy()),
            (3, np.array([0]), chain_face.copy()),
        ]
        chain_room = len(costume_doa4._pack_doa4_apv(post_chain_sets)) - 1
        chain_notes = []
        with mock.patch.object(costume_doa4, "pose_tables", return_value=[([], {3: [1]})]):
            chain_apv = costume_doa4._fit_morphs(chain_sets, b"", chain_room, chain_notes)
        self.assertIn("shared hand in-betweens", chain_notes)
        self.assertIn("1 hand poses merged", chain_notes)
        chain_cat = struct.pack("<5I", 0x20, 20, 20, 20, 20 + len(chain_apv)) + chain_apv
        chain_r = costume_format.apv_sets(chain_cat)[0][3]
        self.assertTrue(np.array_equal(chain_r[1], chain_r[3]))
        self.assertTrue(np.array_equal(chain_r[2], chain_r[3]))
        self.assertFalse(np.array_equal(chain_r[3], chain_r[0]))
        self.assertFalse(np.array_equal(chain_r[5], chain_r[3]))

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
            # Sparse hand with only 2 vertices still produces a finite 15-float descriptor.
            rest = np.array([[0.1, 0.0, 0.0], [0.2, 0.0, 0.05]], dtype=np.float32)
            pose = np.array([[0.1, 0.02, 0.0], [0.2, 0.04, 0.05]], dtype=np.float32)
            desc = costume_doa4.hand_motion(pose, rest)
            self.assertEqual(desc.shape, (15,))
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

    def test_material_overrides_skips_rejected_chains_without_rescanning_and_recovers_shifted_table(self):
        vals = (0.2, 0.3, 0.4, 0.0, 0.5, 0.6, 0.7, 0.0, 0.8, 0.9, 1.0, 0.0, 4.0)
        bad_vals = (float("nan"), *vals[1:])
        rec = struct.pack(">HHIHH13f", 3, 3, 0x00112233, 0xFFFF, 15, *vals)
        bad_rec = struct.pack(">HHIHH13f", 3, 3, 0x00112233, 0xFFFF, 15, *bad_vals)

        # Long unterminated chain before a real table: each failed 0x40 record is visited once.
        unterminated_prefix = rec * 200 + bytes(4)
        cat = self._make_mat_override_cat([(0x004D001A, vals)], prefix=unterminated_prefix)
        with mock.patch.object(x360, "u32s", wraps=x360.u32s) as spy:
            parsed = x360.material_overrides(cat)
        self.assertEqual(set(parsed), {0x004D001A})
        self.assertEqual(spy.call_count, 1 + 200 + 1)

        # Chain ending in a non-finite record: every visited 0x40 record is rejected once.
        nan_prefix = rec * 99 + bad_rec + bytes(4)
        nan_cat = self._make_mat_override_cat([], prefix=nan_prefix, terminator=0)
        with mock.patch.object(x360, "u32s", wraps=x360.u32s) as spy:
            self.assertEqual(x360.material_overrides(nan_cat), {})
        self.assertEqual(spy.call_count, 1 + 100)

        # A false 0x00030003 marker 4 bytes before the real table (inside the first candidate's
        # 0x40 span) must still recover because search advances by 4 rather than jumping to q.
        shifted_cat = self._make_mat_override_cat([(0x004D001A, vals)], prefix=b"\x00\x03\x00\x03")
        self.assertEqual(set(x360.material_overrides(shifted_cat)), {0x004D001A})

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

    @unittest.skipIf(costume_format.np is None, "numpy not installed")
    def test_leg_joints_use_continuous_xyzb1_and_skip_section_d(self):
        np = costume_format.np
        origins = {
            0: np.zeros(3, dtype=np.float32),
            2: np.array([0.0, 0.0, 0.0], dtype=np.float32),
            6: np.array([0.08, -0.02, -0.02], dtype=np.float32),
            7: np.array([0.08, -0.42, -0.02], dtype=np.float32),
            8: np.array([0.14, 0.23, -0.04], dtype=np.float32),
        }
        verts = np.array([
            [0.01, -0.05, -0.05, 0.0, 0.0, -1.0, 0.2, 0.3],
            [0.01, -0.15, -0.05, 0.0, 0.0, -1.0, 0.2, 0.5],
            [0.01, -0.30, -0.05, 0.0, 0.0, -1.0, 0.2, 0.8],
        ], dtype=np.float32)
        leg_w = np.array([
            [0.123, 0.877],
            [0.517, 0.483],
            [0.931, 0.069],
        ], dtype=np.float32)
        knee_w = np.array([
            [0.10, 0.70, 0.20],
            [0.55, 0.35, 0.10],
            [0.95, 0.05, 0.00],
        ], dtype=np.float32)
        arm_w = np.full((3, 2), [0.5, 0.5], dtype=np.float32)
        mat = costume_doa4.x360.Material(
            indices=np.array([0, 1, 2], dtype=np.int32),
            texture=None,
            colors=(1.0,) * 12 + (0.0,),
            blend=False,
            cull=False,
        )
        model = SimpleNamespace(
            name="kas01",
            high={0: 0},
            low={0: 0},
            shadow={b: 0 for b in range(15)},
            extra={1: [], 9: []},
            joint={6: 1, 7: 2, 8: 0},
            origins=origins,
            world=[np.eye(4, dtype=np.float32)] * 3,
            bone={0: 8, 1: 6, 2: 7},
            vertices=[verts.copy(), verts.copy(), verts.copy()],
            mesh=[
                costume_doa4.x360.Mesh(verts.copy(), arm_w, (8, 0), [mat]),
                costume_doa4.x360.Mesh(verts.copy(), leg_w, (6, 2), [mat]),
                costume_doa4.x360.Mesh(verts.copy(), knee_w, (7, 6, 2), [mat]),
            ],
            textures={},
            base=3,
            entries=[],
            cats=[],
            notes=[],
            shortened=[],
        )
        tmpl = struct.pack("<5I", 0x20, 20, 20, 20, 20) + bytes(4)  # no section D joints
        with mock.patch.object(costume_doa4, "morph_sets", return_value=[]), \
             mock.patch.object(costume_doa4, "physics_section", return_value=b"\0\0\0\0"), \
             mock.patch.object(costume_doa4, "physics_pool_bytes", return_value=0), \
             mock.patch.object(costume_doa4, "apa_block", return_value=b"\0" * 16), \
             mock.patch.object(costume_doa4, "check_physics_limits"), \
             mock.patch.object(costume_doa4, "pose_tables", return_value=[]), \
             mock.patch.object(costume_doa4, "apv_sets", return_value=[]):
            cat = costume_doa4.make_cat(model, tmpl)
            xpr = costume_doa4.make_xpr(model)
            costume_doa4.verify_converted(model, tmpl, xpr, cat)
        objs = costume_format.parse_xpr(xpr)[3]
        self.assertEqual([ob.nw for ob in objs], [0, 1, 1])
        v_thigh = np.frombuffer(xpr, "<f4", 3 * 9, objs[1].slots[0][1]).reshape(3, 9)
        self.assertTrue(np.allclose(v_thigh[:, 3], [0.123, 0.517, 0.931], atol=1e-6))
        self.assertTrue(np.array_equal(v_thigh[:, :3], verts[:, :3]))
        self.assertTrue(np.array_equal(v_thigh[:, 4:9], verts[:, 3:8]))
        v_knee = np.frombuffer(xpr, "<f4", 3 * 9, objs[2].slots[0][1]).reshape(3, 9)
        self.assertTrue(np.allclose(v_knee[:, 3], [0.20, 0.60, 0.95], atol=1e-6))
        dlists = costume_doa4.draws(cat)
        self.assertEqual([e for e in dlists[1] if e[0] == 2], [(2, 6, 1), (2, 8, 2)])
        self.assertEqual([a for _r, _fb, _ib, _obj, a, _b in costume_format.read_joints(cat)], [8])

    @unittest.skipIf(costume_format.np is None, "numpy not installed")
    def test_doa4_female_skin_matches_doa2u_override_key(self):
        np = costume_format.np
        verts = np.array([
            [0.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0],
            [0.1, 0.0, 0.0, 0.0, 0.0, 1.0, 1.0, 0.0],
            [0.0, 0.1, 0.0, 0.0, 0.0, 1.0, 0.0, 1.0],
        ], dtype=np.float32)
        tri = np.array([0, 1, 2], dtype=np.int32)
        skin_col = (1.0, 1.0, 1.0, 0.0, 0.5, 0.5, 0.5, 0.0, 0.3, 0.2, 0.2, 0.0, 15.0)
        tinted_col = (0.9, 0.85, 0.8, 0.0, 0.5, 0.5, 0.5, 0.0, 0.3, 0.2, 0.2, 0.0, 15.0)
        cloth_col = (1.0, 1.0, 1.0, 0.0, 0.5, 0.5, 0.5, 0.0, 0.574, 0.51, 0.477, 0.0, 17.7)
        zero_pow_col = (1.0, 1.0, 1.0, 0.0, 0.5, 0.5, 0.5, 0.0, 0.3, 0.2, 0.2, 0.0, 0.0)
        head_mats = [
            x360.Material(tri, 0, skin_col, True, True),   # blended: skipped when detecting skin
            x360.Material(tri, 1, skin_col, False, True),  # first opaque untinted skin
        ]
        leg_mats = [
            x360.Material(tri, 2, skin_col, False, True),      # bare leg skin -> 0xFF191926
            x360.Material(tri, 3, cloth_col, False, True),     # sock/cloth -> untouched
            x360.Material(tri, 4, tinted_col, False, True),    # tinted diffuse -> untouched
            x360.Material(tri, 5, skin_col, True, True),       # blended lace -> untouched
            x360.Material(tri, None, skin_col, False, True),   # untextured -> untouched
            x360.Material(tri, 6, zero_pow_col, False, True),  # power 0 -> untouched
        ]
        tex_ids = {(0, t): t for t in range(7)}
        model = SimpleNamespace(
            name="kas03",
            base=10,
            high={1: 0, 5: 1},
            bone={0: 1, 1: 5},
            vertices=[verts, verts],
            mesh=[SimpleNamespace(materials=head_mats), SimpleNamespace(materials=leg_mats)],
            world=[np.eye(4), np.eye(4)],
        )
        self.assertEqual(costume_doa4._doa4_skin_spec(model), (0.3, 0.2, 0.2))
        model.skin_spec = costume_doa4._doa4_skin_spec(model)

        # Head opaque skin gets 0xFF191926 + stock skin colors; blended hair/lash stays untouched.
        h_blob = costume_doa4.object_data(model, 0, 0, 0, tex_ids)
        h_out = costume_format.regular_mats(h_blob, 0xA0, len(h_blob))
        self.assertEqual(h_out[0].w6c, 0xFF33334D)
        self.assertEqual(h_out[1].w6c, 0xFF191926)
        np.testing.assert_allclose(h_out[1].colors, costume_doa4._DOA2U_SKIN_COLORS, rtol=0, atol=1e-6)

        # Leg opaque untinted skin gets 0xFF191926; cloth, tinted, blended, untextured, pow-0 stay untouched.
        l_blob = costume_doa4.object_data(model, 1, 0, 0, tex_ids)
        l_out = costume_format.regular_mats(l_blob, 0xA0, len(l_blob))
        self.assertEqual(l_out[0].w6c, 0xFF191926)
        np.testing.assert_allclose(l_out[0].colors, costume_doa4._DOA2U_SKIN_COLORS, rtol=0, atol=1e-6)
        self.assertNotEqual(l_out[1].w6c, 0xFF191926)
        self.assertEqual(l_out[2].w6c, 0xFF33334D)
        self.assertAlmostEqual(l_out[2].colors[0], 0.9, places=6)
        self.assertEqual(l_out[3].w6c, 0xFF33334D)
        self.assertEqual(l_out[4].w6c, 0xFF33334D)
        self.assertEqual(l_out[5].w6c, 0xFF000000)

        # Tinted bone-1 skin disables detection so face/body stay matched.
        tinted_head = SimpleNamespace(
            high={1: 0},
            mesh=[SimpleNamespace(materials=[x360.Material(tri, 0, tinted_col, False, True)])],
        )
        self.assertIsNone(costume_doa4._doa4_skin_spec(tinted_head))

    @unittest.skipIf(costume_format.np is None, "numpy not installed")
    def test_convert_doa4_costume_enables_skin_match_only_for_female_hosts(self):
        self.assertEqual(
            costume_doa4._DOA2U_SKIN_HOSTS,
            frozenset({"aya", "hel", "kas", "kor", "lei", "tin"}),
        )
        seen = {}
        for host in ("kas", "jan", "cri"):
            fake_model = SimpleNamespace(
                high={1: 0},
                origins={},
                mesh=[SimpleNamespace(materials=[
                    x360.Material(
                        costume_format.np.array([0, 1, 2], dtype=costume_format.np.int32),
                        0,
                        (1.0, 1.0, 1.0, 0.0, 0.5, 0.5, 0.5, 0.0, 0.3, 0.2, 0.2, 0.0, 15.0),
                        False,
                        True,
                    )
                ])],
                reduced=[],
                notes=[],
            )
            with mock.patch.object(costume_doa4.x360.Xpr2, "from_bytes", return_value=mock.MagicMock()), \
                 mock.patch.object(costume_doa4, "Costume", return_value=fake_model), \
                 mock.patch.object(costume_doa4, "prune_unused_objects"), \
                 mock.patch.object(costume_doa4, "adapt_skeleton"), \
                 mock.patch.object(costume_doa4, "compare_skeleton", return_value={0: costume_format.np.zeros(3)}), \
                 mock.patch.object(costume_doa4, "fit_textures"), \
                 mock.patch.object(costume_doa4, "make_cat", return_value=b"cat"), \
                 mock.patch.object(costume_doa4, "make_xpr", return_value=b"xpr"), \
                 mock.patch.object(costume_doa4, "verify_converted"), \
                 mock.patch.object(costume_doa4, "make_mcl", return_value=b""):
                costume_doa4.convert_doa4_costume(
                    f"{host}00",
                    b"btpr",
                    b"bcat",
                    None,
                    None,
                    host,
                    b"tmpl",
                    {},
                    christie_skeleton=(bytes(0x180) if host == "cri" else None),
                )
            seen[host] = getattr(fake_model, "skin_spec", None)
        self.assertEqual(seen["kas"], (0.3, 0.2, 0.2))
        self.assertIsNone(seen["jan"])
        self.assertIsNone(seen["cri"])


if __name__ == "__main__":
    unittest.main()
