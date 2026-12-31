# SPDX-License-Identifier: GPL-3.0-or-later
"""Unit tests for tools/convert_doa4_stage.py using synthetic DOA4 fixtures."""

from __future__ import annotations

import base64
import json
import math
import struct
import sys
import unittest
from pathlib import Path
from unittest import mock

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
        for code in conv.ARENAS.keys() - conv.doa4_collision.AREAS.keys():
            outline, wall_types = conv.collision_outline_and_types(code)
            data = conv.build_heightmap(code)
            area = conv.build_manifest(code, None, [])["areas"][0]
            _, vertices, walls, end = struct.unpack_from("<4I", data, 16)
            self.assertEqual(end + 16, len(data))
            self.assertEqual(struct.unpack_from("<H", data, 40)[0], 0xF000)
            column, row = round(-area["min_x"] / 0.25), round(-area["min_z"] / 0.25)
            height = struct.unpack_from("<H", data, 40 + (column * area["grid_h"] + row) * 2)[0]
            self.assertAlmostEqual(height / 1024 + area["base_y"], 0, places=3)
            self.assertEqual((walls - vertices) // 12, len(outline) + 4 * len(conv.COLLISION_BOXES.get(code, ())))
            self.assertEqual((end - walls) // 8, area["wall_count"])
            for i, (x, z) in enumerate(outline):
                vx, y, vz = struct.unpack_from("<3f", data, 16 + vertices + 12 * i)
                self.assertAlmostEqual(vx, x, places=5)
                self.assertAlmostEqual(vz, z, places=5)
                self.assertGreater(y, 1)
                edge = struct.unpack_from("<3HBB", data, 16 + walls + 8 * i)
                self.assertEqual((edge[0], edge[1], edge[3:]), (i, (i + 1) % len(outline), (wall_types[i], 0)))
                if code == "AQU":
                    self.assertEqual(edge[2], (0xC000, 0, 0x4000, 0x8000)[i])
        # Audited DOA4 collision types: RAY 24-gon danger walls, NY revolving wall,
        # AQU wall-less plain stops, POL balustrades between open edges.
        ray_out, ray_types = conv.collision_outline_and_types("RAY")
        self.assertEqual(len(ray_out), 24)
        self.assertEqual(set(ray_types), {conv.DANGER_WALL_TYPE})
        ray_area = conv.build_manifest("RAY", None, [])["areas"][0]
        self.assertTrue(ray_area["danger_slam"])
        self.assertEqual((ray_area["danger_floor"], "danger_throws" in ray_area), (3.6, False))
        rows = [[5, 32, 208, 256, 432]]
        vault = conv.build_manifest("CP", None, [], areas=[{"wall_runs": {}}], vault=rows)
        self.assertEqual((vault["effects"]["vault"]["motions"], len(vault["effects"]["vault"]["rails"])), (rows, 3))
        self.assertEqual(vault["areas"], [{}])  # the runtime does not read the runs
        self.assertNotIn("vault", conv.build_manifest("CP", None, [])["effects"])
        # What stands in a rail inside the arena, as a sign and a lamp post, hides by one box a body high; a car's length does not.
        rail = {(-4.6, 0.4, -6.4), (-4.2, 1.3, 0.5), (-7.0, 9.0, -3.0)}
        board = {(-4.5, 0.6, -6.3), (-4.3, 1.2, 0.4)}
        pieces = conv._fade_effects([rail, {(-3.0, 0.0, -6.4), (0.0, 2.0, 0.5)}, board], conv.ARENAS["CP"],
                                    rails=conv.doa4_vault.RAILS["CP"])["fade"]["pieces"]
        self.assertEqual([piece["model_index"] for piece in pieces], [0, 2])
        self.assertEqual([set(piece["vertices"]) for piece in pieces],
                         [{(x, y, z) for x in (-4.6, -4.2) for y in (0.0, 2.0) for z in (-6.4, 0.5)}] * 2)
        self.assertIn(conv.DANGER_WALL_TYPE + conv.CAMERA_WALL, conv.collision_outline_and_types("NY")[1])
        self.assertEqual(set(conv.collision_outline_and_types("AQU")[1]), {conv.PLAIN_STOP_TYPE})
        pol_out, pol_types = conv.collision_outline_and_types("POL")
        for (ax, _), (bx, _), wall in zip(pol_out, pol_out[1:] + pol_out[:1], pol_types):
            self.assertEqual(wall, conv.WALL_TYPE if min(abs(ax), abs(bx)) > 8 and ax * bx > 0 else conv.PLAIN_STOP_TYPE)

    def test_the_opera_floor_has_the_steps_that_are_drawn(self) -> None:
        def square(x0, x1, z0, z1, y):
            return [((x0, y, z0), (x1, y, z0), (x1, y, z1)), ((x0, y, z0), (x1, y, z1), (x0, y, z1))]

        grid = conv.COLLISION_GRIDS["POL"]
        ground = square(-9, 9, -6, 11, 0.0) + square(-9, 9, 4, 11, 0.125) + square(-9, 9, -6, 11, 5.0) + square(-9, 9, -6, 11, -2.0)
        data = conv.build_heightmap("POL", ground)

        def cell_at(x: float, z: float) -> int:
            at = round((x - grid.min_x) * 4) * grid.height + round((z - grid.min_z) * 4)
            return struct.unpack_from("<H", data, 40 + 2 * at)[0]

        self.assertEqual((cell_at(0, 0), cell_at(0, 8)), (0, 128))  # not the balcony over it nor the mirror below
        self.assertEqual(cell_at(9.25, 7), 128)  # nothing is drawn here
        self.assertEqual(cell_at(10, 11.25), 0xF000 | 128)  # or the floor would sink beside the wall

    def test_temple_hall_hides_its_walls_past_doa4s_own(self) -> None:
        self.assertNotIn("TS2", conv.COLLISION_WALLS)
        area = {"wall_count": 3, "wall_runs": {}, "corners": [(-9.0, 0.0), (0.0, 4.0), (9.0, 0.0)]}
        shape = {(x, y, z) for x in (-9.5, -9.2) for y in (0, 3) for z in (-0.5, 0.5)}
        pieces = [conv.build_manifest("TS2", None, [shape], areas=areas)["effects"]["fade"]["pieces"][0]
                  for areas in ([dict(area)], [{**area, "corners": [(0.0, 0.0)]}])]
        far, near = (min(x for x, _, _ in piece["vertices"]) for piece in pieces)
        self.assertLess(far, near - 1)

    def test_manifest(self) -> None:
        stage = conv.build_manifest("POL", None, [{(0, 0, 0), (1, 1, 1)}] * 3)
        self.assertEqual([m["model_index"] for m in stage["models"]], [0, 1, 2])
        # The fighters' ramp has as much fog as DOA4's where DOA4 has its middle: 35% at 15 m.
        fog = stage["lighting"]["fog"]
        self.assertAlmostEqual((15 - fog["near"]) / (fog["far"] - fog["near"]), 0.35, places=4)
        self.assertAlmostEqual(fog["color"][0], 145 / 255 * 105 / 115, places=3)
        self.assertEqual(conv.build_manifest("DS", None, [])["lighting"]["fog"], {"mode": 0})
        self.assertEqual(stage["shadow_intensity"], 0.0)
        self.assertEqual(conv.build_manifest("RAY", None, [])["shadow_intensity"], 0.25)
        area = stage["areas"][0]
        self.assertEqual(area["wall_count"], len(conv.COLLISION_WALLS["POL"]))
        self.assertEqual(area["max_x"], area["min_x"] + (area["grid_w"] - 1) * area["cell_size"])
        self.assertEqual(conv.build_manifest("DS", "Name", [])["name"], "Name")
        self.assertNotIn("effects", conv.build_manifest("AQU", None, []))

    def test_manifest_glow(self) -> None:
        for code in ("CP", "POL", "TS2", "RAY"):
            glow = conv.build_manifest(code, None, [])["lighting"]["glow"]
            self.assertEqual(set(glow), {"threshold", "gain", "radius"})
            for key in ("threshold", "gain"):
                self.assertEqual(len(glow[key]), 3)
                self.assertTrue(all(c > 0 for c in glow[key]))
            self.assertGreater(glow["radius"], 0)
        for code in ("NY", "KYR", "AQU", "DS"):
            self.assertNotIn("glow", conv.build_manifest(code, None, [])["lighting"])

    def test_a_room_holds_the_camera(self) -> None:
        for code in conv.DOA4_STAGE_META:
            effects = conv.build_manifest(code, None, []).get("effects", {})
            self.assertEqual("room" in effects, code in ("KYR", "NY"))
            # Odd types stop the camera (0x33bc0), even ones let it through.
            self.assertEqual({t & 1 for t in conv.collision_outline_and_types(code)[1]}, {int("room" in effects)})

    def test_hiding_planes_stand_outside_the_walls(self) -> None:
        shape = {(x, y, z) for x in (-6.2, -6.0) for y in (0, 3) for z in (-0.5, 0.5)}
        outline = ((-4, -4), (-4, 4), (4, 4), (4, -4))
        for walls, plane in (((), -4.5), (((-5.0, 0.0),), -5.5)):
            piece, = conv._fade_effects([shape], outline, walls=walls)["fade"]["pieces"]
            self.assertEqual({v[0] for v in piece["vertices"]}, {plane})

    def test_room_walls_hide_together(self) -> None:
        # West wall, its door behind it, the floor, a lamp, a low table, the next room's floor, a corner
        # pillar. The arena is x -2..3, z -3.5..2.5.
        bounds = [(-2.2, -2.04, 0, 3, -1.5, 6.8), (-3.8, -2.1, 0, 3, -1.5, 12), (-2.1, 3.1, -0.1, 0, -3.6, 2.6),
                  (0.2, 0.6, 2.0, 3.0, -0.7, -0.3), (0.4, 2.3, 0, 0.5, -3.2, -1.4),
                  (-4, -2, -0.1, 0, -2, 2), (-3, -2.5, 0, 3, 2.6, 3.1)]
        shapes = [{(x, y, z) for x in b[:2] for y in b[2:4] for z in b[4:]} for b in bounds]
        pieces = conv.build_manifest("KYR", None, shapes)["effects"]["fade"]["pieces"]
        self.assertEqual([p["model_index"] for p in pieces], [0, 1, 3, 6])
        self.assertEqual(pieces[0]["vertices"], pieces[1]["vertices"])
        self.assertEqual({v[0] for v in pieces[0]["vertices"]}, {-2.5})
        self.assertEqual({v[1] for v in pieces[2]["vertices"]}, {2.0, 3.0})
        self.assertEqual(len(pieces[3]["triangles"]), 4)  # the west wall and the north one
        for piece in pieces:
            self.assertLess(max(max(t) for t in piece["triangles"]), len(piece["vertices"]))

    def test_the_tops_of_low_things_hide_with_their_sides(self) -> None:
        for y, floor in ((0.0, True), (0.25, True), (0.4, False)):
            self.assertEqual(conv._is_floor((0, y, 0), (1, y, 0), (0, y, 1)), floor)
        self.assertFalse(conv._is_floor((0, 0, 0), (1, 0, 0), (0, 0.2, 0)))

    def test_a_room_in_one_object_is_cut_into_walls(self) -> None:
        # Kyoto Room's arena, x -2..3, z -3.5..2.5: one strip is the floor, then the west wall, then the east one.
        points = [(-2, 0, -3), (-2, 0, 2), (3, 0, -3), (3, 0, 2), (-2, 3, -3), (-2, 3, 2), (3, 3, -3), (3, 3, 2)]
        vb = b"".join(struct.pack("<8f", *point, *[0] * 5) for point in points)
        strips = [[0, 1, 2, 3], [0, 4, 1, 5], [2, 3, 6, 7]]
        ib = conv._stitch_strips(strips)
        room = [vb, ib, [conv._Submesh(0, len(ib) // 2 - 2, 9)], conv._vb_bounds(vb), 0]
        outline = conv.ARENAS["KYR"]

        def triangles(cand):
            indices, found = struct.unpack(f"<{len(cand[1]) // 2}H", cand[1]), []
            for part in cand[2]:
                for i in range(part.start, part.start + part.count):
                    tri = [struct.unpack_from("<3f", cand[0], n * 32) for n in indices[i : i + 3]]
                    if len(set(tri)) == 3:
                        if (i - part.start) % 2:
                            tri.reverse()
                        turn = tri.index(min(tri))  # the same order means the same side faces out
                        found.append(tuple(tri[turn:] + tri[:turn]))
            return found

        cut = conv._split_walls([room], outline)
        self.assertEqual([len(triangles(cand)) for cand in cut], [2, 2, 2])
        self.assertEqual(sorted(t for cand in cut for t in triangles(cand)), sorted(triangles(room)))
        self.assertEqual([part.diffuse for cand in cut for part in cand[2]], [9] * 3)
        shapes = [{point for tri in triangles(cand) for point in tri} for cand in cut]
        pieces = conv._fade_effects(shapes, outline)["fade"]["pieces"]
        self.assertEqual([(p["model_index"], p["vertices"][0][0]) for p in pieces], [(1, -2.5), (2, 3.5)])
        # The same parts of a second object join the first one's walls. A prop stays whole.
        prop = [struct.pack("<24f", *[0] * 24), struct.pack("<3H", 0, 1, 2), [conv._Submesh(0, 1, 9)], (0,) * 6, 0]
        again = conv._split_walls([room, room, prop], outline)
        self.assertEqual([len(triangles(cand)) for cand in again[:4]], [2, 4, 4, 2])
        self.assertEqual(again[4], prop)

    def test_convert_synthetic_xpr2_to_xpr0(self) -> None:
        hdr_only = inspect_tests._make_synthetic_xpr2()
        # Include the complete 512x256 DXT5 base level at offset 0x2000.
        # Put 1 vertex at VBUF offset 0x4000 (FLOAT3 pos=(11,2,3), DEC3N, FLOAT16_2 uv=(0.5, 0.25))
        data_sec = bytearray(0x22000)
        struct.pack_into(">3fI2e", data_sec, 0x4000, 11.0, 2.0, 3.0, 1023 << 11, 0.5, 0.25)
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
        self.assertAlmostEqual(v0[0], 11.0, places=3)
        self.assertAlmostEqual(v0[1], 2.0, places=3)
        self.assertAlmostEqual(v0[2], 3.0, places=3)
        self.assertAlmostEqual(v0[4], 1.0, places=3)
        self.assertAlmostEqual(v0[6], 0.5, places=3)
        self.assertAlmostEqual(v0[7], 0.25, places=3)

        # A stage whose fight is not at its origin moves under the arena.
        moved, stats = conv.convert_xpr2_to_doa2u_xpr0(tp_buf, stage_code="CP")
        x, y, z = struct.unpack_from("<3f", moved, stats["xpr0_header_size"])
        self.assertEqual((round(x, 3), round(y, 3), round(z, 3)), (6.6, 1.9, 3.0))

    def test_floor_diffuse_uv_alpha_and_mip(self) -> None:
        header = bytearray(inspect_tests._make_synthetic_xpr2(floor=True))
        struct.pack_into(">I", header, header.index(b"ObjGeo") + 0x50 + 0x30, 36)  # no mask in the last slot
        data = bytearray(0x22000)
        struct.pack_into(">f", data, 0x4000, 9.0)  # away from the start spot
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

        with self.assertRaises(ValueError):
            conv.convert_xpr2_to_doa2u_xpr0(tp[:len(header) + 0x7000])

    def test_scenery_is_placed_and_actors_dropped(self) -> None:
        # Object 2 stands alone, moved and turned a quarter about Y; 0 and 1 are an actor's joints.
        turned = (0, 0, -1, 0, 0, 1, 0, 0, 1, 0, 0, 0, 5, 6, 7, 1)
        nodes = [(conv.IDENTITY, 0, -1, 1), (conv.IDENTITY, 1, 0, 0), (turned, 2, -1, 0)]
        hie = bytearray(0x30 + 12 + len(nodes) * 0x50)
        hie[:3] = b"Hie"
        struct.pack_into(">I", hie, 0x14, len(nodes))
        struct.pack_into(">I", hie, 0x20, 0x30)
        for i, (matrix, *links) in enumerate(nodes):
            struct.pack_into(">I", hie, 0x30 + i * 4, 0x3C + i * 0x50)
            struct.pack_into(">16f3h", hie, 0x3C + i * 0x50, *matrix, *links)
        placed = conv._placed_objects(b"XPR2" + hie)
        self.assertEqual(placed, {2: turned})
        moved = conv._place_vertices(struct.pack("<8f", 1, 2, 3, 1, 0, 0, 0.5, 0.25), 32, True, placed[2])
        self.assertEqual(struct.unpack("<8f", moved), (8, 8, 6, 0, 0, -1, 0.5, 0.25))

    def test_glows_are_additive(self) -> None:
        def record(destination_factor):
            draw = bytearray(0x100)
            struct.pack_into(">4I", draw, 0x10, destination_factor, 3, 1, 0xC0)
            struct.pack_into(">3I", draw, 0x50, 1, 6, destination_factor)
            return draw

        obj = bytearray(0x40)
        obj[:6] = b"ObjGeo"
        struct.pack_into(">I", obj, 0x14, 2)
        struct.pack_into(">I", obj, 0x20, 0x30)
        struct.pack_into(">2I", obj, 0x30, 0x40, 0x140)
        mdl = bytearray(0x40)
        mdl[:6] = b"MdlGeo"
        struct.pack_into(">I", mdl, 0x14, 1)
        struct.pack_into(">I", mdl, 0x20, 0x30)
        struct.pack_into(">I", mdl, 0x30, 0x40)
        mdl += obj + record(1) + record(7)
        header = struct.pack(">4s3I4s3I", b"XPR2", 0, 0, 1, b"USER", 0x14, len(mdl), 0)
        parts = conv._extract_mdlgeo_submeshes(header + mdl)[0, 0]
        self.assertEqual([(part.start, part.blend, part.flags & conv.ADDITIVE) for part in parts],
                         [(1, True, conv.ADDITIVE), (7, True, 0)])

    def test_props_on_the_start_spot_are_loose(self) -> None:
        def stream(*points):
            # The last vertex is at the origin, and the strip does not use it.
            vertices = b"".join(struct.pack("<8f", *point, *[0] * 5) for point in (*points, (0, 0, 0)))
            return [(vertices, struct.pack("<3H", 0, 1, 2), 32)]

        self.assertTrue(conv._is_loose_prop(stream((-1, 0, 0), (1, 0.01, 0.5), (0, 0, 1))))  # debris
        self.assertTrue(conv._is_loose_prop(stream((-3, -3, -3), (3, 3, 3), (3, -3, 3))))  # a hollow globe
        self.assertTrue(conv._is_loose_prop(stream((0, 0, 0), (0, 8, 0), (0, 8, -8))))  # a standing sprite
        self.assertFalse(conv._is_loose_prop(stream((-9, 0, -5), (9, 0, 5), (5, 3, 9))))  # floor and wall
        self.assertFalse(conv._is_loose_prop(stream((-0.5, 3, 0), (0.5, 4, 0), (0, 3, 1))))  # a lamp overhead

    def test_prelit_color_and_layer(self) -> None:
        header = inspect_tests._make_synthetic_xpr2(lightmap=True)
        data = bytearray(0x22000)
        struct.pack_into(">f", data, 0x4000, 9.0)  # away from the start spot
        struct.pack_into(">I4e", data, 0x400C, 0xFF684321, 0.25, 0.5, 0.75, 1)
        struct.pack_into(">3H", data, 0x5000, 0, 1, 2)
        xpr, stats = conv.convert_xpr2_to_doa2u_xpr0(header + data)
        self.assertEqual(stats["textures"], 2)
        self.assertEqual(struct.unpack_from("<I4f", xpr, stats["xpr0_header_size"] + 12),
                         (0xFF684321, 0.25, 0.5, 0.75, 1))
        obj = struct.unpack_from("<I", xpr, 40)[0]
        self.assertEqual(struct.unpack_from("<4I", xpr, obj + 0x50), (64, 0, 3, obj + 0x148))
        sub = obj + 0xA0
        self.assertEqual(struct.unpack_from("<II", xpr, sub + 0x64), (2, conv.STAGE_MATERIAL_FLAG))
        self.assertEqual(struct.unpack_from("<4I", xpr, sub + 0x70), (0, conv.UNFOGGED, 1, 3 << 8))
        # A layer that blends (mode 0), read with the second UV set.
        self.assertEqual(struct.unpack_from("<4I", xpr, sub + 0x80), (1, conv.LAYER | 1 << 4 | conv.SECOND_UV, 1, 3 << 8))
        self.assertEqual(struct.unpack_from("<4I", xpr, sub + 0x90), (0x30020, 0, 1, 2))

    def test_fog_switch_flag(self) -> None:
        header = bytearray(inspect_tests._make_synthetic_xpr2())
        data = bytearray(0x22000)
        struct.pack_into(">f", data, 0x4000, 9.0)
        struct.pack_into(">3H", data, 0x5000, 0, 1, 2)
        flags = []
        for fog in (0, 1):
            struct.pack_into(">I", header, header.index(b"ObjGeo") + 0x50 + 0x34, fog)
            xpr, _ = conv.convert_xpr2_to_doa2u_xpr0(bytes(header) + data)
            obj = struct.unpack_from("<I", xpr, 40)[0]
            flags.append(struct.unpack_from("<I", xpr, obj + 0xA0 + 0x74)[0] & conv.UNFOGGED)
        self.assertEqual(flags, [conv.UNFOGGED, 0])

    def test_shader_35_opacity_map_and_normal_uvs(self) -> None:
        header = bytearray(inspect_tests._make_synthetic_xpr2(floor=True, lightmap=True))
        sub = header.index(b"ObjGeo") + 0x50
        decl = header.index(b"GeoDecl")
        struct.pack_into(">I", header, sub + 0x48, 0)  # slot 0: opacity (UV 0)
        struct.pack_into(">I", header, sub + 0x88, 1)  # slot 1: diffuse (UV 1)
        struct.pack_into(">HHIBBBB", header, decl + 0x7C, 0, 12, 0x002A2190, 0, 3, 0, 0)
        header[decl + 0x88 + 10] = 0
        header[decl + 0x94 + 10] = 1
        data = bytearray(0x22000)
        struct.pack_into(">f", data, 0x4000, 9.0)
        struct.pack_into(">I4e", data, 0x400C, 1023 << 11, 0.125, 0.375, 0.75, 0.25)
        struct.pack_into(">3H", data, 0x5000, 0, 1, 2)
        xpr, stats = conv.convert_xpr2_to_doa2u_xpr0(bytes(header) + data)
        self.assertEqual(stats["textures"], 2)
        # Opacity UV0 lands in the normals; diffuse UV1 is the mesh's UV0.
        self.assertEqual(struct.unpack_from("<5f", xpr, stats["xpr0_header_size"] + 12), (0.125, 0.375, 0.0, 0.75, 0.25))
        obj = struct.unpack_from("<I", xpr, 40)[0]
        block = obj + 0xA0
        self.assertEqual(struct.unpack_from("<I", xpr, block)[0], 0x80000001)
        self.assertEqual(struct.unpack_from("<I", xpr, block + 0x64)[0], 2)
        self.assertEqual(struct.unpack_from("<I", xpr, block + 0x70)[0], 1)
        self.assertEqual(struct.unpack_from("<4I", xpr, block + 0x80), (0, conv.OPACITY, 1, 3 << 8))

    def test_water_sheet_mirror_and_ripples(self) -> None:
        header = bytearray(inspect_tests._make_synthetic_xpr2(lightmap=True))
        sub = header.index(b"ObjGeo") + 0x50
        struct.pack_into(">2I", header, sub + 0x30, 0, 1)  # lit and fogged before the override
        data = bytearray(0x22000)
        struct.pack_into(">f", data, 0x4000, 9.0)
        struct.pack_into(">3H", data, 0x5000, 0, 1, 2)
        with mock.patch.dict(conv.WET_ROADS, {"WET": (0, (0, 1))}):
            xpr, _ = conv.convert_xpr2_to_doa2u_xpr0(bytes(header) + data, stage_code="WET")
        obj = struct.unpack_from("<I", xpr, 40)[0]
        block = obj + 0xA0
        self.assertEqual(struct.unpack_from("<I", xpr, block + 0x64)[0], 3)
        self.assertEqual(struct.unpack_from("<4I", xpr, block + 0x70), (0, conv.MIRROR | conv.UNFOGGED, 1, 3 << 8))
        self.assertEqual(struct.unpack_from("<4I", xpr, block + 0x80), (0, conv.RIPPLE, 1, 3 << 8))
        self.assertEqual(struct.unpack_from("<4I", xpr, block + 0x90), (1, conv.RIPPLE, 1, 3 << 8))
        self.assertEqual(conv.WET_ROADS["CP"], (0x183, range(122, 146)))

    def test_sea_keeps_its_signed_normals(self) -> None:
        header = bytearray(inspect_tests._make_synthetic_xpr2(lightmap=True))
        data = bytearray(0x22000)
        struct.pack_into(">f", data, 0x4000, 9.0)
        struct.pack_into(">3H", data, 0x5000, 0, 1, 2)
        sea = conv.SEAS["MK2"]._replace(object=0, reflection=1, bumps=range(0, 1), under=())
        with mock.patch.dict(conv.SEAS, {"SEA": sea}):
            xpr, _ = conv.convert_xpr2_to_doa2u_xpr0(bytes(header) + data, stage_code="SEA")
        block = struct.unpack_from("<I", xpr, 40)[0] + 0xA0
        values = struct.unpack_from("<17f", xpr, block + 0x20)
        for got, want in zip(values, (*sea.light, 1.0, 0.9, 0.7, 0.2, 1.0, *sea.color, 1.0, 0.0, 0.0, 0.0, 0.0, 50.0)):
            self.assertAlmostEqual(got, want, places=5)
        self.assertEqual(struct.unpack_from("<2I", xpr, block + 0x70),
                         (1, conv.SEA | conv.UNFOGGED | conv.MIRROR | 250 << conv.SCROLL_SHIFT))
        self.assertEqual(struct.unpack_from("<2I", xpr, block + 0x80), (0, conv.RIPPLE))
        self.assertEqual(conv.X360_TO_XBOX_D3DFMT[conv.X360_FMT_8_8], (conv.XBOX_D3DFMT_V8U8, 1, 2))

    def test_wet_sand_and_foam(self) -> None:
        header = bytearray(inspect_tests._make_synthetic_xpr2(lightmap=True))
        data = bytearray(0x22000)
        struct.pack_into(">f", data, 0x4000, 9.0)
        struct.pack_into(">3H", data, 0x5000, 0, 1, 2)
        extract = conv._extract_mdlgeo_submeshes

        def with_mirror(*args):
            maps = (conv._Map(0, conv.LAYER, 0, mode=2), conv._Map(0, conv.LAYER, 0, mode=1), conv._Map(0, conv.LAYER, 0))
            return {key: [part._replace(maps=maps) for part in parts] for key, parts in extract(*args).items()}

        sea = conv.SEAS["MK2"]._replace(object=9, reflection=0, under=())
        with mock.patch.dict(conv.SEAS, {"SEA": sea}), mock.patch.object(conv, "_extract_mdlgeo_submeshes", with_mirror):
            xpr, _ = conv.convert_xpr2_to_doa2u_xpr0(bytes(header) + data, stage_code="SEA")
        block = struct.unpack_from("<I", xpr, 40)[0] + 0xA0
        self.assertEqual(struct.unpack_from("<I", xpr, block + 0x64)[0], 2)
        self.assertEqual(struct.unpack_from("<I", xpr, block + 0x74)[0] & conv.WET, conv.WET)
        self.assertEqual(struct.unpack_from("<2I", xpr, block + 0x80), (0, conv.LAYER))

        foam = (0, 0, 0)
        for frames, flag in ((foam, conv.FOAM), ((0, 0), 0)):
            with mock.patch.object(conv, "_FOAM", foam), \
                    mock.patch.dict(conv.ANIMATED_TEXTURES, {"FOM": {0: {0: (frames, 2, 0)}}}):
                xpr, _ = conv.convert_xpr2_to_doa2u_xpr0(bytes(header) + data, stage_code="FOM")
            block = struct.unpack_from("<I", xpr, 40)[0] + 0xA0
            self.assertEqual(struct.unpack_from("<I", xpr, block + 0x74)[0] & conv.FOAM, flag)

    def test_lit_surface_with_a_mask_or_a_reflection(self) -> None:
        header = bytearray(inspect_tests._make_synthetic_xpr2(floor=True, lightmap=True))
        sub = header.index(b"ObjGeo") + 0x50
        decl = header.index(b"GeoDecl")
        struct.pack_into(">HHIBBBB", header, decl + 0x7C, 0, 12, 0x002A2190, 0, 3, 0, 0)
        data = bytearray(0x22000)
        struct.pack_into(">f", data, 0x4000, 9.0)  # away from the start spot
        struct.pack_into(">I4e", data, 0x400C, 1023 << 11, 0.25, 0.5, 0.75, 1)
        struct.pack_into(">3H", data, 0x5000, 0, 1, 2)
        # shader, stream (one UV set or two), vertex, second texture's use
        for shader, stream, vertex, use in ((42, 0x40, (0, 1, 0, 0.25, 0.5, 0.75, 1), conv.MASK | conv.SECOND_UV),
                                            (12, 0x20, (0, 1, 0, 0.25, 0.5), 3)):
            struct.pack_into(">I", header, sub + 0x30, shader)
            xpr, stats = conv.convert_xpr2_to_doa2u_xpr0(header + data)
            self.assertEqual(stats["textures"], 2)
            self.assertEqual(struct.unpack_from(f"<{len(vertex)}f", xpr, stats["xpr0_header_size"] + 12), vertex)
            obj = struct.unpack_from("<I", xpr, 40)[0]
            self.assertEqual(struct.unpack_from("<I", xpr, obj + stream)[0], 64)
            block = obj + 0xA0
            self.assertEqual(struct.unpack_from("<I", xpr, block + 0x68)[0], conv.STAGE_MATERIAL_FLAG)
            self.assertEqual(struct.unpack_from("<I", xpr, block + 0x74)[0] & conv.LIT, conv.LIT)
            self.assertEqual(struct.unpack_from("<I", xpr, block + 0x84)[0], use)

    def test_casino_signs_and_cars(self) -> None:
        objects = sorted(conv.CAR_OBJECTS["CP"].union(*(book[1] for book in conv.FLIPBOOKS["CP"]))
                         .union(conv.RAIN_OBJECTS["CP"]))
        movers = {obj: [i + 1] for i, obj in enumerate(objects)}
        shapes = [{(-1.4, 0, 9), (1.4, 0, 9)}] + [{(0, 1, 0), (0, 2, 5)}] * len(movers)
        stage = conv.build_manifest("CP", None, shapes, movers)
        self.assertEqual(stage["models"], [{"model_index": 0}])
        books = stage["effects"]["flipbooks"]
        self.assertLessEqual(len(books), 24)  # custom_stage_bundle.h, CUSTOM_FLIPBOOK_MAX
        self.assertLessEqual(max(len(book["frames"]) for book in books), 64)
        self.assertEqual((books[0]["period"], books[0]["frames"]), (40, (movers[0x124][0], movers[0x123][0])))
        self.assertEqual(books[0]["instances"][0]["pos"], [-4.4, -0.1, 0.0])
        for car, picture in ((0, 0x15A), (2, 0x181)):  # the writing on the doors
            self.assertIn(movers[picture][0], stage["effects"]["traffic"]["vehicles"][car]["models"])
        self.assertNotIn("scene", books[0])
        self.assertNotIn("mirror", books[0])
        self.assertEqual({b["frames"][0] for b in books if b.get("mirror") is False},
                         {movers[0x108][0], movers[0x109][0]})
        self.assertEqual({b["frames"][0] for b in books if b.get("scene") is False},
                         {movers[0x10A][0], movers[0x15F][0], movers[0x17B][0]})
        self.assertFalse(any(b.get("scene") is False and b.get("mirror") is False for b in books))
        traffic = stage["effects"]["traffic"]
        self.assertEqual(sum(car["count"] for car in traffic["vehicles"]), 16)
        for car in traffic["vehicles"]:
            self.assertEqual(car["hit_damage"], 30)
            self.assertEqual((car["hit_low"][2], car["hit_high"][2]), (-3.0, 3.0))
        self.assertEqual([car["siren"] for car in traffic["vehicles"]], [True, False, False, False])
        for i, lane in enumerate(traffic["lanes"]):
            first, last, other = lane[1]["swerve"]  # to the lane beside it, which goes the same way
            self.assertGreaterEqual(lane[1]["frames"], last + traffic["swerve"]["advance"])
            self.assertEqual(traffic["lanes"][other][1]["swerve"], (first, last, i))
            self.assertAlmostEqual(abs(traffic["lanes"][other][1]["from"][0] - lane[1]["from"][0]), 3.75)
            self.assertEqual(traffic["lanes"][other][1]["to"][2], lane[1]["to"][2])
            for before, after in zip(lane, lane[1:]):
                self.assertEqual(before["to"], after["from"])
            # The road is about 0.05 to 0.1 over DOA4's zero, and the arena's floor is 0.1 over it.
            bottom = lane[1]["from"][1] + traffic["vehicles"][0]["wheels"][0][1] - 0.3
            self.assertAlmostEqual(bottom, -0.03, delta=0.05)
        rain = stage["effects"]["rain"]
        self.assertEqual(len(rain["lanes"]), 2)
        self.assertEqual([len(l["stations"]) for l in rain["lanes"]], [12, 12])
        self.assertEqual(len(rain["fixed"]), 14)
        self.assertEqual((rain["lanes"][0]["cylinder_model"], rain["lanes"][0]["sheet_model"]),
                         (movers[0x151][0], movers[0x152][0]))
        self.assertAlmostEqual(rain["lanes"][0]["stations"][0][0], 0.4, places=4)
        self.assertAlmostEqual(rain["lanes"][0]["stations"][0][1], 2.5, places=4)

    def test_strip_restart_stitching(self) -> None:
        raw = struct.pack(">9H", 0, 1, 2, 3, 0xFFFF, 4, 5, 6, 7)
        le = conv.convert_index_buffer(raw, max_vertex=8)
        idxs = struct.unpack(f"<{len(le)//2}H", le)
        self.assertNotIn(0xFFFF, idxs)
        self.assertEqual(idxs, (0, 1, 2, 3, 3, 4, 4, 5, 6, 7))

    def test_ray_lighting_and_scripts(self) -> None:
        lighting = conv.DOA4_LIGHTING["RAY"]
        scenery = lighting["scenery"]
        self.assertEqual(len(scenery["keyframes"]), 4)
        self.assertEqual(sum(kf["hold"] + kf["blend"] for kf in scenery["keyframes"]), 2760)
        self.assertEqual(scenery["lights"][1]["spin"], [-256, 256])
        self.assertEqual(scenery["lights"][2]["spin"], [-256, 256])
        self.assertEqual(scenery["lights"][1]["pitch"], 0xF400)
        self.assertEqual(scenery["lights"][2]["pitch"], 0x7400)
        self.assertEqual(len(scenery["rigs"]), 1)
        self.assertTrue(scenery["rigs"][0]["swap_ground_rb"])
        self.assertEqual((len(scenery["rigs"][0]["pulse"]), scenery["rigs"][0]["pulse"][-1]), (45, 1.0))
        self.assertEqual(lighting["lights"][3]["orbit"], {"center": (0.0, 3.0, 0.0), "radius": 5.0, "period": 240})

        # Verify RAY manifest builds spinning flipbooks and dual projectors cleanly without traffic.
        movers = {193: [1, 2], 203: [3], 153: [4], 141: [5], 146: [6]}
        shapes = [{(0, 0, 0), (1, 1, 1)}] + [{(0, 5, 0), (1, 6, 1)}] * 6
        stage = conv.build_manifest("RAY", None, shapes, movers)
        self.assertEqual(stage["models"], [{"model_index": 0}])
        self.assertNotIn("traffic", stage["effects"])
        books = stage["effects"]["flipbooks"]
        self.assertEqual([(b["frames"], b["spin"]) for b in books],
                         [((1,), (0.0, 0.1, 0.0)), ((2,), (0.0, 0.1, 0.0)), ((3,), (0.0, 0.1, 0.0)),
                          ((4,), (0.0, 0.1, 0.0)), ((5,), (0.0, -0.1, 0.0))])
        proj = stage["effects"]["projectors"]
        self.assertEqual(proj["model_index"], 6)
        self.assertEqual(proj["sequences"], ((0, 75), (75, 75), (150, 75)))
        self.assertEqual(len(proj["lights"]), 2)
        self.assertNotIn(146, conv.SKIP_OBJECTS["RAY"])
        self.assertIn(105, conv.SKIP_OBJECTS["RAY"])
        self.assertIn(196, conv.SKIP_OBJECTS["RAY"])

        # Verify animated texture helper and negative scroll packing into OBJ subblock records.
        sub = conv._Submesh(0, 2, 10, maps=(conv._Map(20, conv.LAYER, 1, mode=1, scroll=-64),),
                            flags=conv.LIT | (1 << conv.RIG_SHIFT) | ((-512 & 0xFFFF) << conv.SCROLL_SHIFT))
        anim_sub = conv._apply_animated_textures(sub, {0: ((30, 31), 2, 0), 1: ((40, 41, 42), 4, 3)})
        self.assertEqual(anim_sub.diffuse, 30)
        self.assertEqual([(m.texture, m.role, m.step, m.phase) for m in anim_sub.maps],
                         [(30, conv.ANIM0, 2, 0), (31, conv.ANIM0, 2, 0),
                          (40, conv.ANIM1, 4, 3), (41, conv.ANIM1, 4, 3), (42, conv.ANIM1, 4, 3)])
        vb = struct.pack("<32f", *(float(i // 8 if i % 8 == 0 else 0) for i in range(32)))
        ib = struct.pack("<4H", 0, 1, 2, 3)
        body, _, _ = conv._build_doa2u_obj_block(vb, ib, [sub._replace(diffuse=0, maps=(sub.maps[0]._replace(texture=1),))], 0)
        self.assertEqual(struct.unpack_from("<I", body, 0xA0 + 0x74)[0],
                         conv.LIT | (1 << conv.RIG_SHIFT) | ((-512 & 0xFFFF) << conv.SCROLL_SHIFT))
        self.assertEqual(struct.unpack_from("<I", body, 0xA0 + 0x84)[0],
                         conv.LAYER | (2 << 4) | conv.SECOND_UV | ((-64 & 0xFFFF) << 16))

    def test_multi_subblock_obj_layout(self) -> None:
        indices_le = struct.pack("<8H", 0, 1, 2, 3, 4, 5, 6, 7)
        body, patch_off, idx_off = conv._build_doa2u_obj_block(
            le_vb=struct.pack("<64f", *(float(i // 8 if i % 8 == 0 else 0) for i in range(64))),
            indices_le=indices_le,
            subblocks=[conv._Submesh(0, 2, 5, cull=True),
                       conv._Submesh(4, 2, 7, blend=True)],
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

    def test_split_under_floor_moves_below_y0_blends_ahead_of_floor(self) -> None:
        # One blended mesh with a mirrored crystal triangle below y=0 and an upper triangle above y=0,
        # plus an opacity floor at y=0.
        pts = [(0.0, -2.0, 0.0), (1.0, -2.0, 0.0), (0.0, -1.0, 0.0),
               (0.0, 3.0, 0.0), (1.0, 3.0, 0.0), (0.0, 4.0, 0.0)]
        vb = b"".join(struct.pack("<8f", *p, 0.0, 1.0, 0.0, 0.0, 0.0) for p in pts)
        ib = conv._stitch_strips([[0, 1, 2], [3, 4, 5]])
        crystal = [vb, ib, [conv._Submesh(0, len(ib) // 2 - 2, 7, blend=True)], conv._vb_bounds(vb), 0]
        floor_vb = b"".join(struct.pack("<8f", x, 0.0, z, 0.0, 0.0, 0.0, 0.0, 0.0)
                            for x, z in ((-2, -2), (2, -2), (-2, 2)))
        floor_part = conv._Submesh(0, 1, 8, maps=(conv._Map(9, conv.OPACITY, 0),), blend=True)
        floor = [floor_vb, struct.pack("<3H", 0, 1, 2), [floor_part], conv._vb_bounds(floor_vb), 0]

        split = conv._split_under_floor([floor, crystal])
        # Crystal comes ahead of floor, split into under_floor=True and under_floor=False parts.
        self.assertEqual(split[-1], floor)
        self.assertEqual([p.under_floor for p in split[0][2]], [True, False])
        body, _, _ = conv._build_doa2u_obj_block(split[0][0], split[0][1], split[0][2], 0)
        # First subblock (under_floor=True): type 0x80000001, render flags bit 8 (no z-write).
        self.assertEqual(struct.unpack_from("<I", body, 0xA0)[0], 0x80000001)
        self.assertEqual(struct.unpack_from("<I", body, 0xAC)[0] & 8, 8)
        # Second subblock (under_floor=False): normal sorted alpha 0x80000103.
        self.assertEqual(struct.unpack_from("<I", body, 0x130)[0], 0x80000103)

    def test_aqu_tiled_grid_and_dust_manifest(self) -> None:
        movers = {2: [1], 1: [2], -2: [3], -4: [4]}
        shapes = [{(0, 0, 0), (1, 1, 1)}] * 6
        stage = conv.build_manifest("AQU", None, shapes, movers, dust_model=5)
        # 1 static + 121 inner obj-2 placements + outer 4x4/2x2/1x1 tiles covering [-128, +128] m.
        inner = [m for m in stage["models"] if m["model_index"] == 1]
        outer = [m for m in stage["models"] if m["model_index"] in (2, 3, 4)]
        self.assertEqual(len(inner), 121)
        self.assertGreater(len(outer), 100)
        particles = stage["effects"]["particles"]
        self.assertEqual(particles["cloud_model"], 5)
        self.assertAlmostEqual(particles["scale_factor"], 0.35, places=3)
        scenery = stage["lighting"]["scenery"]
        self.assertEqual([light["type"] for light in scenery["lights"]], ["point"])
        self.assertEqual(scenery["fog"]["far_color"], [0, 0, 0])
        self.assertIn(0, conv.SKIP_OBJECTS["AQU"])
        self.assertLessEqual({47, 48}, conv.SKIP_OBJECTS["NY"])

    def test_ray_wall_burst(self) -> None:
        self.assertFalse(conv._RAY_BURST & conv.SKIP_OBJECTS["RAY"])
        objs = sorted(conv._stage_moving_objects("RAY") - {conv._RAY_LIGHTNING}) + [-200 - i for i in range(8)]
        movers = {obj: [i + 1] for i, obj in enumerate(objs)}
        burst = conv.build_manifest("RAY", None, [{(0, 0, 0), (1, 1, 1)}] * (len(objs) + 1), movers)["effects"]["wall_burst"]
        self.assertEqual(len(burst["arc_models"]), 8)
        self.assertEqual(burst["shard_models"], [movers[obj][0] for obj in range(114, 120)])

    def test_debris_lies_on_its_flat_side(self) -> None:
        points = [(x, y, z) for x in (2.0, 2.1) for y in (0.0, 1.0) for z in (0.0, 0.5)]  # thin along x
        vb = b"".join(struct.pack("<8f", *p, 1, 0, 0, 0, 0) for p in points)
        cand = [vb, struct.pack("<3H", 0, 1, 2), [conv._Submesh(0, 1, 5)], conv._vb_bounds(vb), 0]
        lying = conv._lying_matrix(cand)
        x0, x1, y0, y1, z0, z1 = conv._placed_copy(cand, lying)[3]
        self.assertAlmostEqual(y0, 0.0, places=5)
        self.assertAlmostEqual(y1, 0.1, places=5)
        self.assertAlmostEqual(x0 + x1, 0.0, places=5)
        self.assertAlmostEqual(z0 + z1, 0.0, places=5)
        for got, want in zip(conv._mat4_mul(lying, conv._upright(lying)), conv.IDENTITY):
            self.assertAlmostEqual(got, want, places=5)

    def test_turns_as_quaternions(self) -> None:
        def rows(x, y, z, w):  # as custom_stage_actors.c builds them
            return (1 - 2 * (y * y + z * z), 2 * (x * y + z * w), 2 * (x * z - y * w), 2 * (x * y - z * w), 1 - 2 * (x * x + z * z),
                    2 * (y * z + x * w), 2 * (x * z + y * w), 2 * (y * z - x * w), 1 - 2 * (x * x + y * y))

        angles = (0.3, -1.1, 2.4)
        matrix = conv._euler_xyz_mat4(*angles)
        clip = conv._actor_clip(struct.pack(">2I", 2, 24) + struct.pack(">6f", 0.5, 1.0, -0.25, *angles) * 2, 1)
        keys = struct.unpack("<14h", base64.b64decode(clip["keys"]))
        self.assertEqual(keys[:3], (1024, 2048, -512))
        for turn in (conv._quaternion(matrix), [v / 32767 for v in keys[3:7]]):
            for got, want in zip(rows(*turn), (*matrix[0:3], *matrix[4:7], *matrix[8:11])):
                self.assertAlmostEqual(got, want, places=3)

    def test_seaside_market_fades_and_falls(self) -> None:
        def item_objects(item) -> set:
            return {shard.obj for shard in conv._breakable_shards(item)}

        for code in ("MK", "MK2"):
            groups, breakables = conv.FADE_GROUPS[code], conv.BREAKABLES[code]
            keys = [conv._FADE_GROUP_MODELS - i for i in range(len(groups))]
            keys += [conv._BREAKABLE_MODELS - i for i in range(2 * len(breakables))] + [conv._GULL_MODELS - i for i in range(39)]
            keys += [conv._SHARD_MODELS - obj for item in breakables for obj in item_objects(item)]
            keys += [conv._LOOSE_MODELS - obj for obj in conv._loose_objects(code)]
            keys += conv.SEAS[code].mirrored
            keys += sorted(conv._PENNANT_OBJECTS) if code == "MK" else []
            movers = {key: [i + 1] for i, key in enumerate(dict.fromkeys(keys))}
            flags = conv.FLAGS[code]
            for i, kind in enumerate(flags):  # the cloths and the poses
                first = sum(map(len, movers.values())) + 1
                count = conv._FLAG_POSES + (len(kind.places) if kind.volume else 1)
                movers[conv._FLAG_MODELS - i] = list(range(first, first + count))
            lying = {obj: conv.IDENTITY for item in breakables for obj in item_objects(item)}
            volumes = [([(0, 0, 0), (1, 0, 0), (0, 1, 0)], [(0, 1, 2)])] * 57
            runs = {item.wall: (2 * i, 2) for i, item in enumerate(breakables)}
            runs.update({wall: (30, 1) for wall in (0x00, 0x07, 0x12, *range(0x100, 0x104))})
            runs.update({wall: (31, 1) for wall in (0x09, 0x8E)})
            areas = [{"subarea_index": 0, "wall_count": 40, "wall_runs": runs}]
            m = conv.build_manifest(code, None, [{(0, 0, 0)}] * (sum(map(len, movers.values())) + 1), movers, areas=areas, fade_volumes=volumes, lying=lying)
            self.assertEqual(m["areas"], [{"subarea_index": 0, "wall_count": 40}])
            still = [i + 1 for i, group in enumerate(groups) if not group.sway]
            self.assertEqual(sorted(model["model_index"] for model in m["models"]), [0, *still])
            effects = m["effects"]
            pieces = effects["fade"]["pieces"]
            self.assertEqual(len(pieces), sum(1 for group in groups if group.volumes or group.palms) + len(breakables) + 2 * (code == "MK"))
            faded = {piece["model_index"] for piece in pieces}
            for book in effects["flipbooks"]:
                self.assertLessEqual({i["fade_model"] for i in book["instances"] if "fade_model" in i}, faded)
            for item, prop in zip(breakables, effects["props"]):
                self.assertEqual(prop["walls"], [*runs[item.wall], 0x12, 40])
                self.assertIn(prop["fade_model"], faded)
            self.assertLessEqual(sum(len(base64.b64decode(prop["shards"])) // 36 for prop in effects["props"]), 2048)  # CUSTOM_PROP_SHARD_MAX
            for item in breakables:
                for i, shard in enumerate(conv._breakable_shards(item)):
                    self.assertLessEqual(shard.parent, i)
                    self.assertLess(max(map(abs, (*shard.launch, *shard.spread))), 0.5)
            loose = effects["loose"]
            self.assertEqual([len(group["items"]) for group in loose["balloons"]], [24, 24, 0, 0] if code == "MK" else [86])
            self.assertLessEqual({group["fade_model"] for group in loose["balloons"] if group["items"]}, faded)
            self.assertEqual(len(loose.get("palms", ())), 4 if code == "MK2" else 0)
            waving = [book for book in effects["flipbooks"] if "blend_into" in book]
            self.assertEqual([len(book["instances"]) for book in waving], [1] * 4 if code == "MK" else [8, 6])
            self.assertEqual(len({book["blend_into"] for book in waving}), len(waving))
            for book in waving:
                self.assertEqual(len(book["frames"]), conv._FLAG_POSES)
                self.assertNotIn(book["blend_into"], book["frames"])
            pennants = [book for book in effects["flipbooks"] if book.get("wobble_period") == [120, 0, 0]]
            if code == "MK":  # two from each of 8 points of 4 ropes, hanging: their second row points up
                self.assertEqual([len(book["instances"]) for book in pennants], [16] * 4)
                for hung in (i for book in pennants for i in book["instances"]):
                    up = conv._euler_xyz_mat4(*map(math.radians, hung["rot"]))[4:7]
                    self.assertGreater(up[1], 0.85)
            hidden = [book["frames"] for book in effects["flipbooks"] if book.get("scene") is False]
            self.assertEqual(hidden, [movers[obj] for obj in conv.SEAS[code].mirrored])
            self.assertEqual(effects.get("mirror_y"), -17.5 if code == "MK2" else None)
            for piece in pieces:
                self.assertLess(max(k for triangle in piece["triangles"] for k in triangle), len(piece["vertices"]))
            # Every area that a fall leads to has a way in.
            entered = {way["to"] for level in conv.doa4_collision.AREAS[code] for way in level.next}
            self.assertEqual(entered, {way["from_area"] for way in m["transitions"]})
            by_area = {way["from_area"]: way for way in m["transitions"]}
            if code == "MK":
                # Area 3 (awning) must not shift fighters/camera on slot swap; area 2 keeps normal stairs drops unshifted.
                self.assertNotIn("land", by_area[3])
                self.assertEqual(by_area[2]["land"], [-8.5, 3.0, -27.0, -21.5])
            else:
                # Area 4 (beach) carries the open-sand landing strip for awning bounces and railing ledge throws.
                self.assertEqual(by_area[4]["mode_override"], 0)
                self.assertEqual(by_area[4]["land"], [9.5, 29.5, -26.2, -26.0])
                self.assertEqual(by_area[4]["posts"], [10.0, 16.5, 22.5, 27.5])
        self.assertEqual(len(m.get("starts", ())), 0)

    def test_fade_volumes(self) -> None:
        volume = bytearray(0x24 + 36 + 16)
        struct.pack_into(">I", volume, 0xC, 0x24 + 36)
        struct.pack_into(">I9f", volume, 0x20, 3, *range(9))
        struct.pack_into(">4I", volume, 0x24 + 36, 1, 0, 1, 2)
        block = b"\0XVP" + bytes(12) + struct.pack(">2I", 1, 0x18) + bytes(volume)
        dat = struct.pack(">8I", 32, 32, 32, 32, 0, 0, 0, 0) + block  # the table ends early
        self.assertEqual(conv._fade_volumes(dat, "MK2"), [([(0, 1, 2), (3, 4, 5), (6, 7, 8)], [(0, 1, 2)])])

    def test_joined_parts_keep_their_triangles(self) -> None:
        vb = b"".join(struct.pack("<8f", n, 0, 0, 0, 1, 0, 0, 0) for n in range(3))
        cand = [vb, struct.pack("<3H", 0, 1, 2), [conv._Submesh(0, 1, 5)], None, 0]
        turned = conv._placed_copy(cand, conv._euler_xyz_mat4(0.0, 0.0, 0.0, 10.0))
        (whole,) = conv._join([cand, turned])
        self.assertEqual(struct.unpack("<6H", whole[1]), (0, 1, 2, 3, 4, 5))
        self.assertEqual([part.start for part in whole[2]], [0, 3])
        self.assertEqual(struct.unpack_from("<f", whole[0], 5 * 32)[0], 12.0)

    def test_ts2_and_ny_scripted_manifests(self) -> None:
        # TS2: smoke plumes, candles, chandeliers, banners, side bells, dust.
        ts2_objs = sorted(conv._TS2_MOVING | {125})
        ts2_movers = {obj: [i + 1] for i, obj in enumerate(ts2_objs)}
        ts2_shapes = [{(-6.5, 1.0, 1.0), (-7.0, 2.0, 2.0)}] + [{(0, 0, 0), (1, 1, 1)}] * (len(ts2_movers) + 1)
        ts2 = conv.build_manifest("TS2", None, ts2_shapes, ts2_movers, dust_model=len(ts2_shapes) - 1)
        fx = ts2["effects"]
        self.assertLessEqual(len(fx["flipbooks"]), 64)
        self.assertEqual(len(fx["props"]), 2)
        bells = [p["fade_model"] for p in fx["props"]]  # each bell hides by itself
        self.assertEqual(len(set(bells)), 2)
        self.assertTrue(set(bells) <= {p["model_index"] for p in fx["fade"]["pieces"]})
        self.assertTrue(all(p["kind"] == "swing" for p in fx["props"]))
        self.assertIn("particles", fx)

        # NY: mirror room (scene: false), lanterns/glows, blinds/tassels, 24 breakable screens, flames, light_sway, dust.
        ny_objs = sorted(conv._NY_MOVING - {190}) + [-100 - fi for fi in range(len(conv._NY_FLAME_TEXS))]
        ny_movers = {obj: [i + 1] for i, obj in enumerate(ny_objs)}
        ny_shapes = [{(0, 0, 0), (1, 1, 1)}] * (len(ny_movers) + 2)
        ny = conv.build_manifest("NY", None, ny_shapes, ny_movers, dust_model=len(ny_shapes) - 1)
        nfx = ny["effects"]
        self.assertLessEqual(len(nfx["flipbooks"]), 64)
        self.assertTrue(any(b.get("scene") is False for b in nfx["flipbooks"]))
        doors = [prop for prop in nfx["props"] if prop["kind"] == "door"]
        self.assertEqual([prop["models"] for prop in doors], [ny_movers[0], ny_movers[1]])
        self.assertEqual([prop.get("sound") for prop in doors], [*conv.doa4_stage_sounds.EVENTS["NY"], None])
        self.assertTrue(all(len(prop["turn"]) <= 64 and prop["turn"][-1] == 180 for prop in doors))
        screens = [prop for prop in nfx["props"] if prop["kind"] == "break"]
        self.assertEqual(len(nfx["props"]), len(doors) + 24)
        self.assertEqual({p["fade_model"] for p in screens}, {p["model_index"] for p in nfx["fade"]["pieces"]})
        # Each screen opens the four sides of the box it stands in.
        data = conv.build_heightmap("NY")
        _, vertices, walls, _ = struct.unpack_from("<4I", data, 16)
        for prop in screens:
            first, count, wall_type, total = prop["walls"]
            self.assertEqual((count, total), (4, ny["areas"][0]["wall_count"]))
            corners = []
            for n in range(first, first + 4):
                a, _, _, kind, _ = struct.unpack_from("<3HBB", data, 16 + walls + 8 * n)
                self.assertEqual(kind, wall_type)
                corners.append(struct.unpack_from("<3f", data, 16 + vertices + 12 * a))
            for axis in (0, 2):
                sides = [corner[axis] for corner in corners]
                self.assertTrue(min(sides) - 0.03 <= prop["pos"][axis] <= max(sides) + 0.03)
            # The game tests walls in cells of zone 0xf alone, and a runner is through a thin box in one update.
            x, z = ((min(c[axis] for c in corners) + max(c[axis] for c in corners)) / 2 for axis in (0, 2))
            grid = conv.COLLISION_GRIDS["NY"]
            cell = int((x - grid.min_x) / 0.25) * grid.height + int((z - grid.min_z) / 0.25)
            self.assertEqual(struct.unpack_from("<H", data, 40 + 2 * cell)[0] >> 12, 0xF)
            self.assertGreaterEqual(min(max(c[axis] for c in corners) - min(c[axis] for c in corners) for axis in (0, 2)), 0.499)
        self.assertEqual(len(ny["lighting"]["scenery"]["light_sway"]), 4)
        self.assertIn("particles", nfx)

    def test_ny_veranda(self) -> None:
        # Models of objects 7 (the garden, always), 222-224 (beams inside), 1 (the wall's outer side), 146 (a pillar), 71 (the pond) and
        # a hill's copy for it.
        objects = [7, 222, 1, 146, 223, 224, 71, conv._NY_REFLECTED - 10]
        volumes = [([(k, 0, 0), (k + 1, 0, 0), (k, 1, 0)], [(0, 1, 2)]) for k in range(67)]
        ny = conv.build_manifest("NY", None, [{(0, 0, 0)}] * 8, {1: [2], objects[7]: [7]}, fade_volumes=volumes, model_objects=objects)
        room, veranda = ny["areas"]
        self.assertTrue(room["danger_through"] and veranda["danger_through"])
        self.assertEqual((room["next"], veranda["next"]), ([{"to": 1}], [{"to": 0}]))
        self.assertEqual(veranda["mirror_y"], conv.SEAS["NY"].mirror_y)
        self.assertGreater(veranda["ceiling"], ny["effects"]["room"]["ceiling"])
        self.assertEqual(len(veranda["fighter_lights"]), 4)
        self.assertNotIn("fighter_lights", room)
        self.assertEqual(ny["area_models"], [[1, 4, 5], [2, 6, 7]])
        self.assertEqual([book["frames"] for book in ny["effects"]["flipbooks"] if book.get("scene") is False], [[7]])
        # Both come out on the floor of the area that the way leads to.
        data = conv.build_areas("NY")
        for way in ny["transitions"]:
            outline = conv.collision_outline_and_types(conv.STAGE_AREAS["NY"][way["from_area"]])[0]
            edges = list(zip(outline, outline[1:] + outline[:1]))
            for x0, x1, z0, z1 in (way["land"], way["follow"]):
                for corner in ((x0, z0), (x1, z0), (x0, z1), (x1, z1)):
                    self.assertTrue(conv._point_in_polygon(*corner, edges))
        for area, at in zip(ny["areas"], struct.unpack_from("<2I", data)):
            _, _, walls, end = struct.unpack_from("<4I", data, at)
            self.assertEqual((end - walls) // 8, area["wall_count"])
            self.assertIn(conv.DANGER_WALL_TYPE + conv.CAMERA_WALL, [data[at + walls + 8 * i + 6] for i in range(area["wall_count"])])
        # DOA4's own fade volumes, of which some never hide whole.
        pieces = {piece["model_index"]: piece for piece in ny["effects"]["fade"]["pieces"]}
        self.assertEqual({model: (piece["vertices"][0][0], piece.get("min_alpha", 0)) for model, piece in pieces.items()},
                         {1: (47, 0.2), 3: (17, 0), 4: (48, 0.2), 5: (49, 0.2)})

    def test_cross_quad_and_floor_blend_block(self) -> None:
        vb = b"".join(struct.pack("<8f", x, y, 0.321, 0, 0, 1, 0, 0)
                      for x, y in ((-0.5, -0.5), (-0.5, 0.5), (0.5, -0.5), (0.5, 0.5)))
        ib = struct.pack("<4H", 0, 1, 2, 3)
        crossed = conv._cross_quad_candidate([vb, ib, [conv._Submesh(0, 2, 56, blend=True, cull=True)], (0,) * 6, 0], -0.321)
        self.assertEqual(len(crossed[0]) // 32, 8)
        self.assertFalse(crossed[2][0].cull)
        self.assertAlmostEqual(crossed[3][4], -0.5, places=3)
        self.assertAlmostEqual(crossed[3][5], 0.5, places=3)
        body, _, _ = conv._build_doa2u_obj_block(vb, ib, [conv._Submesh(0, 2, 695, blend=True, floor_blend=True)], 0)
        self.assertEqual(struct.unpack_from("<I", body, 0xA0)[0], 0x80000001)
        self.assertEqual(struct.unpack_from("<I", body, 0xAC)[0] & 8, 0)  # floor writes depth
    def test_doa4_thumbnail_extraction_and_manifest(self) -> None:
        # Synthetic XPR2 with 1 paletted texture pair: 256x256 linear GPUTEXTUREFORMAT_8
        # + 256x1 linear GPUTEXTUREFORMAT_8_8_8_8 palette.
        hdr_sz = 0x800
        # Two TX2D resource headers (16B table + 40B each)
        res_tbl = struct.pack(">4sIII", b"TX2D", 0x30, 40, 0x80) + struct.pack(">4sIII", b"TX2D", 0x58, 40, 0x84)
        # d[4] tiled=0, d[5] = data_offset | fmt_code, d[6] = (w-1) | ((h-1)<<13)
        tx_idx = struct.pack(">10I", 0, 0, 0, 0, 0, 0x00000002, (255) | (255 << 13), 0, 0, 0)
        tx_pal = struct.pack(">10I", 0, 0, 0, 0, 0, 0x00010006, (255) | (0 << 13), 0, 0, 0)
        hdr = bytearray(12 + hdr_sz)
        struct.pack_into(">4sIII", hdr, 0, b"XPR2", hdr_sz, 0x10400, 2)
        hdr[16 : 16 + len(res_tbl)] = res_tbl
        hdr[12 + 0x30 : 12 + 0x30 + 40] = tx_idx
        hdr[12 + 0x58 : 12 + 0x58 + 40] = tx_pal
        data = bytearray(0x10400)
        # Index 1 = red inside the cropped box (x=12..146, y=96..191), index 2 = blue outside it.
        for y in range(96, 192):
            for x in range(160):
                data[y * 256 + x] = 1 if 12 <= x < 147 else 2
        struct.pack_into(">I", data, 0x10000 + 4, 0xFFE01020)  # ARGB red
        struct.pack_into(">I", data, 0x10000 + 8, 0xFF1020F0)  # ARGB blue
        xpr2 = bytes(hdr + data)

        png_4 = conv.extract_doa4_thumbnail(xpr2, 0, 96, widescreen=False)
        png_16 = conv.extract_doa4_thumbnail(xpr2, 0, 96, widescreen=True)
        for png, exp_w in ((png_4, 135), (png_16, 180)):
            self.assertEqual(png[:8], b"\x89PNG\r\n\x1a\n")
            w, h = struct.unpack_from(">II", png, 16)
            self.assertEqual((w, h), (exp_w, 96))
        # Decompress IDAT of 4:3 PNG and verify cropped red interior (no blue corner pixels).
        import zlib
        idat_len = struct.unpack_from(">I", png_4, 33)[0]
        raw_rows = zlib.decompress(png_4[41 : 41 + idat_len])
        self.assertEqual(raw_rows[1:5], bytes((224, 16, 32, 255)))

        # Manifest keeps thumbnail_stage_id fallback and adds thumbnail_4x3 / thumbnail_16x9 only when given.
        m_plain = conv.build_manifest("KYR", None, [])
        self.assertNotIn("thumbnail_4x3", m_plain)
        self.assertNotIn("thumbnail_16x9", m_plain)
        self.assertEqual(m_plain["thumbnail_stage_id"], 8)
        m_pic = conv.build_manifest("CP", None, [], thumbnails=("thumb_4x3.png", "thumb_16x9.png"))
        self.assertEqual(m_pic["thumbnail_4x3"], "thumb_4x3.png")
        self.assertEqual(m_pic["thumbnail_16x9"], "thumb_16x9.png")
        self.assertEqual(set(conv.DOA4_STAGE_THUMBNAILS), {"RAY", "CP", "NY", "AQU", "MK"})

    def test_spectators_and_monkeys_are_actors(self) -> None:
        # Two-bone rigid chain: root at y=1.0 rotated +90 deg around Y, child offset (0, 0.5, 1.0) unrotated.
        tree = [(0, -1, (0.0, 0.0, 0.0)), (1, 0, (0.0, 0.5, 1.0))]
        mats = conv._eval_actor_bones(tree, (0.0, 1.0, 0.0, 0.0, math.pi / 2, 0.0, 0.0, 0.0, 0.0))
        # Child origin (0, 0.5, 1.0) rotated +90 around Y in row-vector D3D lands at (+1.0, 1.5, 0.0).
        for got, want in zip(mats[1][12:15], (1.0, 1.5, 0.0)):
            self.assertAlmostEqual(got, want, places=5)

        frames = {2: 380, 3: 480, 4: 510, 5: 724, 6: 681, 8: 620, 9: 780, 11: 600, 17: 535}  # the longest of them
        for code, people in (("CP", 28), ("RAY", 53), ("TS2", 20)):
            entries = range(20)
            blobs = [struct.pack(">2I", frames.get(entry, 220), 36) + bytes(36 * frames.get(entry, 220)) for entry in entries]
            offsets = [80 + sum(map(len, blobs[:entry])) for entry in entries]
            dat = struct.pack(">20I", *offsets) + b"".join(blobs)
            roots = conv._spectator_roots(code)
            trees = {root: [(root, -1, (0.0, 0.0, 0.0)), (root + 1, root, (0.0, 0.5, 0.0))] for root in roots}
            movers = {conv._ACTOR_MODELS - obj: [obj + 1] for root in roots for obj in (root, root + 1)}
            shapes = [{(-4.0, 0.0, 0.0), (4.0, 3.0, 0.0)}] + [{(0.0, 0.0, 0.0)}] * (max(roots) + 2)
            with mock.patch.object(conv, "_ts2_scripts", return_value=([], [], [])), \
                    mock.patch.object(conv, "_rain", return_value={}), mock.patch.object(conv, "_projectors", return_value={}), \
                    mock.patch.object(conv, "_traffic", return_value={}), mock.patch.object(conv, "FLIPBOOKS", {}):
                stage = conv.build_manifest(code, None, shapes, movers, actors=conv._spectators(code, movers, trees, dat))
            self.assertFalse({model["model_index"] for model in stage["models"]} & {i for own in movers.values() for i in own})
            actors = json.loads(json.dumps(stage["effects"]["actors"]))
            self.assertEqual(sum(len(crowd["members"]) for crowd in actors["crowds"]) + len(actors["hoppers"]), people)
            self.assertEqual(set(actors), {"rigs", "clips", "crowds", "hoppers"})
            # custom_stage_actors.h: CUSTOM_ACTOR_RIG_MAX, CUSTOM_CROWD_MAX, CUSTOM_CROWD_MEMBER_MAX, CUSTOM_ACTOR_KEY_VALUES
            self.assertLessEqual(len(actors["rigs"]), 8)
            self.assertLessEqual(len(actors["crowds"]), 16)
            self.assertLessEqual(max(len(crowd["members"]) for crowd in actors["crowds"]), 16)
            bones = 16 if code == "TS2" else 15
            keys = sum(len(base64.b64decode(clip["keys"])) // 2 // 11 * (3 + 4 * bones) for clip in actors["clips"])
            self.assertLessEqual(keys, 0x28000)
            for crowd in actors["crowds"]:
                self.assertTrue(("spin" in crowd) != ("clear" in crowd))
                self.assertLess(max(crowd["clips"]), len(actors["clips"]))
                self.assertNotIn("joints", crowd)

    def test_only_the_dimmed_texture_gets_darker_colors(self):
        vb = b"".join(struct.pack("<3f4B4f", i, 0, 0, 200, 100, 40, 255, 0, 0, 0, 0) for i in range(6))
        parts = [conv._Submesh(0, 1, 57), conv._Submesh(3, 1, 55)]
        out = conv._dimmed(vb, struct.pack("<6H", *range(6)), parts, {57: 0.5})
        colors = [tuple(out[i * 32 + 12 : i * 32 + 16]) for i in range(6)]
        self.assertEqual(colors, [(100, 50, 20, 255)] * 3 + [(200, 100, 40, 255)] * 3)
        self.assertEqual(out[:12] + out[16:32], vb[:12] + vb[16:32])


class TestImportedStages(unittest.TestCase):
    def test_all_makes_a_folder_for_each_stage_id(self):
        with mock.patch.object(conv, "convert_iso_stage") as convert, mock.patch("builtins.print"):
            self.assertEqual(conv.main(["doa4.iso", "--all", "--out", "stages"]), 0)
        folders = [call.args[2].name for call in convert.call_args_list]
        self.assertEqual(len(folders), 8)  # CUSTOM_STAGE_MAX in recomp-runtime/custom_stage_bundle.h
        self.assertIn(conv.DOA4_STAGE_META["MK"]["partner"], folders)


if __name__ == "__main__":
    unittest.main()
