# SPDX-License-Identifier: GPL-3.0-or-later
"""Unit tests for tools/convert_doa4_stage.py using synthetic DOA4 fixtures."""

from __future__ import annotations

import struct
import sys
import unittest
from pathlib import Path

_TOOLS_DIR = Path(__file__).resolve().parent
if str(_TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(_TOOLS_DIR))

import convert_doa4_stage as conv  # noqa: E402
import test_inspect_doa4_stage as inspect_tests  # noqa: E402


class TestConvertDoa4Stage(unittest.TestCase):
    def test_endian_swap_and_hendec3n(self) -> None:
        self.assertEqual(conv.swap_x360_endian(b"\x01\x02\x03\x04", 1), b"\x02\x01\x04\x03")
        self.assertEqual(conv.swap_x360_endian(b"\x01\x02\x03\x04", 2), b"\x04\x03\x02\x01")
        # HENDEC3N: +1.0 on Y (1023 << 11)
        nx, ny, nz = conv.unpack_hendec3n(1023 << 11)
        self.assertAlmostEqual(nx, 0.0, places=3)
        self.assertAlmostEqual(ny, 1.0, places=3)
        self.assertAlmostEqual(nz, 0.0, places=3)

    def test_fitted_collision(self) -> None:
        for code, outline in conv.ARENAS.items():
            data = conv.build_flat_doa2u_heightmap(outline)
            _, vertices, walls, end = struct.unpack_from("<4I", data, 16)
            self.assertEqual(end + 16, len(data))
            self.assertEqual(struct.unpack_from("<H", data, 40)[0], 0xF000)
            self.assertEqual(struct.unpack_from("<H", data, 40 + (41 * 83 + 41) * 2)[0], 0)
            self.assertEqual((walls - vertices) // 12, len(outline))
            self.assertEqual((end - walls) // 8, len(outline))
            for i, (x, z) in enumerate(outline):
                vx, y, vz = struct.unpack_from("<3f", data, 16 + vertices + 12 * i)
                self.assertAlmostEqual(vx, x, places=5)
                self.assertAlmostEqual(vz, z, places=5)
                self.assertGreater(y, 1)
                edge = struct.unpack_from("<3HBB", data, 16 + walls + 8 * i)
                self.assertEqual((edge[0], edge[1], edge[3:]), (i, (i + 1) % len(outline), (0x12, 0)))
                if code == "AQU":
                    self.assertEqual(edge[2], (0xC000, 0, 0x4000, 0x8000)[i])

    def test_manifest(self) -> None:
        stage = conv.build_manifest("POL", None, [(0, 1, 0, 1, 0, 1)] * 3)
        self.assertEqual([m["model_index"] for m in stage["models"]], [0, 1, 2])
        self.assertEqual(stage["lighting"]["fog"], {"mode": 0})
        area = stage["areas"][0]
        self.assertEqual(area["wall_count"], len(conv.ARENAS["POL"]))
        self.assertEqual(area["max_x"], area["min_x"] + (area["grid_w"] - 1) * area["cell_size"])
        self.assertEqual(conv.build_manifest("DS", "Name", [])["name"], "Name")
        self.assertNotIn("effects", stage)

    def test_room_walls_hide_together(self) -> None:
        # West wall, its door behind it, the floor, a lamp, a low table. The arena is x -2..3, z -3.5..2.5.
        bounds = [(-2.2, -2.04, 0, 3, -1.5, 6.8), (-3.8, -2.1, 0, 3, -1.5, 12), (-2.1, 3.1, -0.1, 0, -3.6, 2.6),
                  (0.2, 0.6, 2.0, 3.0, -0.7, -0.3), (0.4, 2.3, 0, 0.5, -3.2, -1.4)]
        pieces = conv.build_manifest("KYR", None, bounds)["effects"]["fade"]["pieces"]
        self.assertEqual([p["model_index"] for p in pieces], [0, 1, 3])
        self.assertEqual(pieces[0]["vertices"], pieces[1]["vertices"])
        self.assertEqual({v[0] for v in pieces[0]["vertices"]}, {-2})
        self.assertEqual({v[1] for v in pieces[2]["vertices"]}, {2.0, 3.0})
        for piece in pieces:
            self.assertLess(max(max(t) for t in piece["triangles"]), len(piece["vertices"]))

    def test_convert_synthetic_xpr2_to_xpr0(self) -> None:
        hdr_only = inspect_tests._make_synthetic_xpr2()
        # Include the complete 512x256 DXT5 base level at offset 0x2000.
        # Put 1 vertex at VBUF offset 0x4000 (FLOAT3 pos=(1,2,3), DEC3N, FLOAT16_2 uv=(0.5, 0.25))
        data_sec = bytearray(0x22000)
        struct.pack_into(">3fI2e", data_sec, 0x4000, 1.0, 2.0, 3.0, 1023 << 11, 0.5, 0.25)
        struct.pack_into(">3H", data_sec, 0x5000, 0, 1, 2)
        tp_buf = hdr_only + bytes(data_sec)

        xpr0, stats = conv.convert_xpr2_to_doa2u_xpr0(tp_buf)
        magic, total_sz, hdr_sz = struct.unpack_from("<4sII", xpr0, 0)
        self.assertEqual(magic, b"XPR0")
        self.assertEqual(total_sz, len(xpr0))
        self.assertEqual(hdr_sz % 0x800, 0)
        self.assertEqual(stats["objects"], 1)
        self.assertEqual(stats["textures"], 1)
        self.assertEqual(stats["total_vertices"], 64)

        # Verify UserData -> MDL\0 -> OBJ\0 -> 0x12345678 sentinel + LE indices
        utype, usz = struct.unpack_from("<II", xpr0, 12)
        self.assertEqual(utype, 0x80000000)
        self.assertEqual(xpr0[20:24], b"MDL\x00")
        obj_off = struct.unpack_from("<I", xpr0, 40)[0]
        self.assertEqual(xpr0[obj_off : obj_off + 4], b"OBJ\x00")
        self.assertEqual(struct.unpack_from("<I", xpr0, obj_off + 0x134)[0], 0x12345678)
        self.assertEqual(struct.unpack_from("<3H", xpr0, obj_off + 0x138), (0, 1, 2))

        # Verify first converted vertex at data section start (hdr_sz)
        v0 = struct.unpack_from("<8f", xpr0, hdr_sz)
        self.assertAlmostEqual(v0[0], 1.0, places=3)
        self.assertAlmostEqual(v0[1], 2.0, places=3)
        self.assertAlmostEqual(v0[2], 3.0, places=3)
        self.assertAlmostEqual(v0[4], 1.0, places=3)
        self.assertAlmostEqual(v0[6], 0.5, places=3)
        self.assertAlmostEqual(v0[7], 0.25, places=3)

    def test_floor_diffuse_uv_alpha_and_mip(self) -> None:
        header = inspect_tests._make_synthetic_xpr2(floor=True)
        data = bytearray(0x22000)
        struct.pack_into(">2e", data, 0x4010, 0.75, 0.25)
        struct.pack_into(">3H", data, 0x5000, 0, 1, 2)
        struct.pack_into(">H", data, 0x18000, 0x1234)
        tp = header + data
        xpr, stats = conv.convert_xpr2_to_doa2u_xpr0(tp)
        # Zero DXT1 blocks encode opaque black. Keep the draw and its texture.
        self.assertEqual((stats["subblocks"], stats["textures"]), (1, 1))
        vb = stats["xpr0_header_size"]
        self.assertEqual(struct.unpack_from("<2f", xpr, vb + 24), (0.75, 0.25))
        obj = struct.unpack_from("<I", xpr, 40)[0]
        self.assertEqual(struct.unpack_from("<I", xpr, obj + 0xA0 + 0x78)[0], 1)
        self.assertEqual(xpr[vb + 64 * 32 : vb + 64 * 32 + 8], bytes(8))
        texture = 20 + struct.unpack_from("<I", xpr, 16)[0] + 12
        self.assertEqual((struct.unpack_from("<I", xpr, texture + 12)[0] >> 16) & 15, 2)
        self.assertEqual(struct.unpack_from("<H", xpr, vb + 64 * 32 + 0x10000)[0], 0x1234)

        # Only the first authored mip fits, so sampling the black base would fail.
        small, _ = conv.convert_xpr2_to_doa2u_xpr0(tp, max_xpr_bytes=0x5000)
        self.assertEqual(len(small), 0x5000)
        self.assertEqual(struct.unpack_from("<H", small, vb + 64 * 32)[0], 0x1234)
        with self.assertRaises(ValueError):
            conv.convert_xpr2_to_doa2u_xpr0(tp, max_xpr_bytes=0x800)
        with self.assertRaises(ValueError):
            conv.convert_xpr2_to_doa2u_xpr0(tp[:len(header) + 0x7000])

    def test_prelit_color_and_lightmap(self) -> None:
        for floor in (False, True):
            header = inspect_tests._make_synthetic_xpr2(floor=floor, lightmap=True)
            data = bytearray(0x22000)
            struct.pack_into(">I4e", data, 0x400C, 0xFF684321, 0.25, 0.5, 0.75, 1)
            struct.pack_into(">3H", data, 0x5000, 0, 1, 2)
            xpr, stats = conv.convert_xpr2_to_doa2u_xpr0(header + data)
            self.assertEqual(stats["textures"], 2)
            self.assertEqual(struct.unpack_from("<I4f", xpr, stats["xpr0_header_size"] + 12),
                             (0xFF684321, 0.25, 0.5, 0.75, 1))
            obj = struct.unpack_from("<I", xpr, 40)[0]
            self.assertEqual(struct.unpack_from("<4I", xpr, obj + 0x50), (64, 0, 3, obj + 0x148))
            sub = obj + 0xA0
            self.assertEqual(struct.unpack_from("<II", xpr, sub + 0x64), (2, 0))
            self.assertEqual(struct.unpack_from("<4I", xpr, sub + 0x70), (0, 0, 1, 3 << 8))
            self.assertEqual(struct.unpack_from("<4I", xpr, sub + 0x80), (1, 0, 9, (5 << 24) | (3 << 8)))
            self.assertEqual(struct.unpack_from("<4I", xpr, sub + 0x90), (0x30020, 0, 1, 2))

    def test_lit_detail_and_reflection(self) -> None:
        header = bytearray(inspect_tests._make_synthetic_xpr2(floor=True, lightmap=True))
        sub = header.index(b"ObjGeo") + 0x50
        decl = header.index(b"GeoDecl")
        struct.pack_into(">I", header, sub + 0x30, 42)
        struct.pack_into(">I", header, sub + 0x48, 0)
        struct.pack_into(">HHIBBBB", header, decl + 0x7C, 0, 12, 0x002A2190, 0, 3, 0, 0)
        header[decl + 0x88 + 10] = 0
        data = bytearray(0x22000)
        struct.pack_into(">I4e", data, 0x400C, 1023 << 11, 0.25, 0.5, 0.75, 1)
        struct.pack_into(">3H", data, 0x5000, 0, 1, 2)
        xpr, stats = conv.convert_xpr2_to_doa2u_xpr0(header + data)
        self.assertEqual(stats["textures"], 2)
        self.assertEqual(struct.unpack_from("<7f", xpr, stats["xpr0_header_size"] + 12),
                         (0, 1, 0, 0.25, 0.5, 0.75, 1))
        obj = struct.unpack_from("<I", xpr, 40)[0]
        self.assertEqual(struct.unpack_from("<I", xpr, obj + 0x40)[0], 64)
        self.assertEqual(struct.unpack_from("<I", xpr, obj + 0xA0 + 0x68)[0], 1)
        header[decl + 0x94 + 10] = 1
        with self.assertRaisesRegex(ValueError, "lightmap"):
            conv.convert_xpr2_to_doa2u_xpr0(header + data)
        struct.pack_into(">I", header, sub + 0x30, 12)
        self.assertIsNone(conv._extract_mdlgeo_submeshes(header)[0, 0][0].light_uv)

    def test_strip_restart_stitching(self) -> None:
        raw = struct.pack(">9H", 0, 1, 2, 3, 0xFFFF, 4, 5, 6, 7)
        le = conv.convert_index_buffer(raw, max_vertex=8)
        idxs = struct.unpack(f"<{len(le)//2}H", le)
        self.assertNotIn(0xFFFF, idxs)
        self.assertEqual(idxs, (0, 1, 2, 3, 3, 4, 4, 5, 6, 7))

    def test_multi_subblock_obj_layout(self) -> None:
        indices_le = struct.pack("<8H", 0, 1, 2, 3, 4, 5, 6, 7)
        body, patch_off, idx_off = conv._build_doa2u_obj_block(
            le_vb=struct.pack("<64f", *(float(i // 8 if i % 8 == 0 else 0) for i in range(64))),
            indices_le=indices_le,
            subblocks=[conv._Submesh(0, 2, 5, 0, -1, None, cull=True),
                       conv._Submesh(4, 2, 7, 0, -1, None, blend=True)],
            binding=0,
        )
        # 0xA0 header + 2 * 0x90 textured sub-blocks + 8B terminator/sentinel = 0x1C8
        self.assertEqual(idx_off, 0x1C8)
        self.assertEqual(patch_off, 0x2C)
        # Sub-block 0 at +0xA0: tex=5, start=0, prims=2
        self.assertEqual(struct.unpack_from("<II", body, 0xA0), (0x80000000, 0x90))
        self.assertEqual(struct.unpack_from("<I", body, 0xA0 + 0x70)[0], 5)
        self.assertEqual(struct.unpack_from("<4I", body, 0xA0 + 0x80), (0x20, 0, 2, 2))
        # Sub-block 1 at +0x130: tex=7, start=4, prims=2
        self.assertEqual(struct.unpack_from("<II", body, 0x130), (0x80000103, 0x90))
        # Block 0 culls. Block 1 is sorted by its own sphere (vertices x = 4..7) and writes no depth.
        self.assertEqual(struct.unpack_from("<I4f", body, 0xAC), (1, 1.5, 0, 0, 1.5))
        self.assertEqual(struct.unpack_from("<I4f", body, 0x13C), (8, 5.5, 0, 0, 1.5))
        self.assertEqual(struct.unpack_from("<I", body, 0x130 + 0x70)[0], 7)
        self.assertEqual(struct.unpack_from("<4I", body, 0x130 + 0x80), (0x20, 4, 2, 2))
        # Terminator + sentinel + indices
        self.assertEqual(struct.unpack_from("<II", body, 0x1C0), (0, 0x12345678))
        self.assertEqual(struct.unpack_from("<8H", body, idx_off), (0, 1, 2, 3, 4, 5, 6, 7))


if __name__ == "__main__":
    unittest.main()
