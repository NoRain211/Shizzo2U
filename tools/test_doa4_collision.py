#!/usr/bin/env python3
"""doa4_collision.py on a made-up S*_DAT.BIN: a sloping floor with a wall, a stall, a ledge and an open wall group."""

from __future__ import annotations

import struct
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import doa4_collision as collision  # noqa: E402


def _dat(vertices, triangles, corners, walls) -> bytes:
    tables = {
        0: b"".join(struct.pack(">3f4x", *v) for v in vertices),
        1: b"".join(struct.pack(">4H", *t) for t in triangles),
        3: b"".join(struct.pack(">3f", x, 0.0, z) for x, z in corners),
        4: b"".join(struct.pack(">3H6B", a, b, collision._yaw(corners[a], corners[b]), kind, 0, ident, group, other, 0)
                    for a, b, kind, ident, group, other in walls),
    }
    offsets, body = [40] * 10, b""
    for table, data in tables.items():
        offsets[table] = 40 + len(body)
        body += data
    return struct.pack(">4I", 16, 0, 0, 0) + struct.pack(">10I", *offsets) + body


# 8 m along x by 4 m along z, rising 1 m with x. Tag 6 on one half, 7 on the other.
_FLOOR = [(0.0, 0.0, 0.0), (8.0, 1.0, 0.0), (8.0, 1.0, 4.0), (0.0, 0.0, 4.0)]
_TRIANGLES = [(0, 1, 2, 0x600), (0, 2, 3, 0x700)]
_CORNERS = [(4.0, -1.0), (4.0, 5.0), (0.5, 0.5), (3.5, 0.5), (1.0, 3.0), (2.0, 3.0)]


def _level(walls: int, **more) -> collision.Level:
    return collision.Level(0, 4, 2, walls, (-1, 9, -1, 5), 512.0, **more)


def _walls(data: bytes, row) -> list:
    at = struct.unpack_from("<3I", data)[2]
    return [struct.unpack_from("<3HBB", data, at + 8 * i) for i in range(row["wall_count"])]


def _cell(data: bytes, row, x: float, z: float) -> tuple:
    i, j = round((x - row["min_x"]) / 0.25), round((z - row["min_z"]) / 0.25)
    value = struct.unpack_from("<H", data, 16 + 2 * (i * row["grid_h"] + j))[0]
    return value >> 12, (value & 0xFFF) / row["height_scale"] + row["base_y"]


class TestDoa4Collision(unittest.TestCase):
    def test_floor_and_what_a_fighter_reaches(self) -> None:
        dat = _dat(_FLOOR, _TRIANGLES, _CORNERS, [(0, 1, 0x12, 1, 0, 0)])
        data, row = collision.build_level(dat, _level(1, starts=((1.0, 1.0),)))
        self.assertAlmostEqual(_cell(data, row, 2.0, 2.0)[1], 0.25, places=2)
        self.assertEqual(_cell(data, row, 2.0, 2.0)[0], 0)
        self.assertLess(row["max_x"], 5.0)  # the other side of the wall is left out
        zone, height = _cell(data, row, row["max_x"], 2.0)
        self.assertEqual(zone, collision.OUTSIDE)
        self.assertAlmostEqual(height, 0.5, delta=0.05)  # and holds the height beside it
        wide = collision.build_level(dat, _level(1, starts=((1.0, 1.0),), spare=4))
        self.assertEqual(wide[1]["max_x"], row["max_x"] + 0.5)
        self.assertAlmostEqual(_cell(*wide, wide[1]["max_x"], 2.0)[1], 0.5, delta=0.05)
        (a, b, yaw, kind, _), = _walls(data, row)
        self.assertEqual(kind, 0x12)
        self.assertEqual(yaw, collision._yaw(_CORNERS[0], _CORNERS[1]))
        self.assertEqual(set(row["corners"]), set(_CORNERS[:2]))

    def test_walls_by_type_and_group(self) -> None:
        walls = [(2, 3, 0x26, 9, 0, 0), (4, 5, collision.STALL_FRONT, 3, 2, 0), (0, 1, 0x10, 4, 3, 3), (0, 1, 5, 7, 0, 0)]
        data, row = collision.build_level(_dat(_FLOOR, _TRIANGLES, _CORNERS, walls), _level(4))
        # The stall's front comes first; a wall of a closed group is there once it opens; type 5 stops nobody.
        self.assertEqual([wall[3] for wall in _walls(data, row)], [0x12, 0x10, collision.DROP_EDGE])
        self.assertEqual(row["wall_runs"], {3: (0, 1), 4: (1, 1), 9: (2, 1)})

    def test_a_shifted_stage_with_a_danger_wall(self) -> None:
        dat = _dat(_FLOOR, _TRIANGLES, _CORNERS, [(0, 1, 0x27, 1, 0, 0)])
        level = collision.Level(0, 4, 2, 1, (-5, 5, -1, 5), 512.0, origin=(4.0, 0.5, 0.0))
        data, row = collision.build_level(dat, level)
        self.assertAlmostEqual(_cell(data, row, -2.0, 2.0)[1], 0.25 - 0.5, places=2)
        self.assertEqual(_walls(data, row)[0][3], collision.DANGER)
        self.assertEqual(struct.unpack_from("<f", data, struct.unpack_from("<2I", data)[1])[0], 0.0)
        self.assertTrue(row["danger_walls"] and row["danger_slam"] and row["danger_throws"])
        # Each cell that a thin wall inside touches is out, at the floor's own height.
        data, row = collision.build_level(dat, level._replace(solids=((-1.9, -1.6, 1.0, 2.0),)))
        self.assertEqual([_cell(data, row, x, 1.5)[0] for x in (-2.25, -2.0, -1.75, -1.5)],
                         [0, collision.OUTSIDE, collision.OUTSIDE, 0])
        self.assertAlmostEqual(_cell(data, row, -1.75, 1.5)[1], 2.25 / 8 - 0.5, places=2)
        self.assertNotIn("danger_walls", collision.build_level(dat, _level(0))[1])

    def test_a_wall_id_has_one_run(self) -> None:
        walls = [(2, 3, 0x12, 9, 0, 0), (4, 5, 0x12, 3, 0, 0), (0, 1, 0x10, 9, 0, 0), (1, 0, collision.STALL_FRONT, 9, 0, 0)]
        _, row = collision.build_level(_dat(_FLOOR, _TRIANGLES, _CORNERS, walls), _level(4))
        self.assertEqual(row["wall_runs"], {9: (0, 1), 3: (1, 1)})  # a stall's own front, not the plain wall further on

    def test_a_slope_goes_on_beside_its_floor(self) -> None:
        level = _level(0, zones={6: 6, 7: 7}, downhill=(-1.0, 0.0), allow_fall=True)
        data, row = collision.build_level(_dat(_FLOOR, _TRIANGLES, _CORNERS, []), level)
        self.assertTrue(row["allow_fall"])
        for z in (row["min_z"], row["max_z"]):
            zone, height = _cell(data, row, 4.0, z)
            self.assertIn(zone, (6, 7))
            self.assertAlmostEqual(height, 0.5, delta=0.01)
        zone, height = _cell(data, row, -1.0, 2.0)  # past the bottom
        self.assertIn(zone, (6, 7))
        self.assertAlmostEqual(height, 0.0, delta=0.05)
        self.assertEqual(_cell(data, row, 9.0, 2.0)[0], collision.OUTSIDE)

    def test_beside_a_slope_the_floor_goes_up_to_the_ground_that_is_seen(self) -> None:
        level = _level(0, downhill=(-1.0, 0.0), allow_fall=True)
        bank, roof = ([(3.0, y, 3.9), (5.0, y, 3.9), (4.0, y, 5.5)] for y in (1.0, 4.0))
        data, row = collision.build_level(_dat(_FLOOR, _TRIANGLES, _CORNERS, []), level, [bank, roof])
        for z, height in ((3.75, 0.5), (4.25, 0.75), (4.5, 1.0), (5.0, 1.0), (-0.5, 0.5)):
            self.assertAlmostEqual(_cell(data, row, 4.0, z)[1], height, delta=0.01)

    def test_areas_share_a_level(self) -> None:
        level = _level(0, next=({"to": 4},))
        data, rows = collision.build_collision(_dat(_FLOOR, _TRIANGLES, _CORNERS, []), (level, level))
        self.assertEqual([row["subarea_index"] for row in rows], [0, 0])
        self.assertEqual(rows[1]["next"], [{"to": 4}])
        self.assertEqual(struct.unpack_from("<I", data)[0], 16)

    def test_a_slope_keeps_a_body_on_its_floor(self) -> None:
        chunk = collision._Chunk([(3.0, 0.0, 0.0), (-2.0, 0.0, 0.0), (-2.0, -6.0, -9.0), (9.0, -6.0, -9.0)],
                                 [(0, 1, 2, 0x2100), (0, 2, 3, 0x700)], [], [])
        slope = _level(0)._replace(zones={7: 7}, downhill=(0.0, -1.0))
        self.assertEqual(collision._lane(chunk, slope), (1.0, 0.0, -1.0, 2.0))
        self.assertIsNone(collision._lane(chunk, slope._replace(downhill=None)))
        self.assertIsNone(collision._lane(chunk, slope._replace(zones={7: 7, 0x21: 0})))

    def test_a_height_too_large_for_the_scale(self) -> None:
        with self.assertRaisesRegex(ValueError, "does not fit"):
            collision.build_level(_dat(_FLOOR, _TRIANGLES, _CORNERS, []), _level(0)._replace(height_scale=8192.0))

    def test_seaside_market_awning_covers_north_railing(self) -> None:
        awning = collision.AREAS["MK2"][3]
        self.assertTrue(awning.allow_fall)
        self.assertGreater(awning.bounce_damage, 0)
        # Railing #49 sits at z=-9.65; the awning grid must extend north of it.
        self.assertGreaterEqual(awning.box[3], -9)
        # DOA4's body comes down in the middle of the cloth.
        self.assertEqual(awning.bounce_z, -17.0)


if __name__ == "__main__":
    unittest.main()
