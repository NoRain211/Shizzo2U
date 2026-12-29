# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for putting a stock head on a converted costume, on made-up data only."""
import struct
from types import SimpleNamespace
import unittest
from unittest import mock

try:
    import numpy as np
except ImportError:
    np = None

if np is not None:
    import costume_doa2_head as doa2_head
    from costume_doa2_head import HEAD, StockHead


def wall(x0, x1, y0, y1, z):
    """Two triangles."""
    a, b, c, d = (x0, y0, z), (x1, y0, z), (x0, y1, z), (x1, y1, z)
    return np.array([(a, b, c), (b, d, c)], float)


def strand(section, at, bone, names, links=1, anchor=None, second=None):
    """A strand record whose list of objects follows it."""
    section[at:at + 4] = bytes((links, bone, anchor or 0, 1))
    struct.pack_into("<I", section, at + 0x44, int(anchor is not None))
    struct.pack_into("<I", section, at + 0x4C, at + 0x70)
    struct.pack_into(f"<{len(names)}H", section, at + 0x70, *names)
    if second is not None:
        struct.pack_into("<I", section, at + 0x60, at + 0x88)
        struct.pack_into("<I", section, at + 0x88, at + 0x90)
        struct.pack_into("<2H", section, at + 0x90, 0xFFFE, second)


def names_of(section):
    return [(struct.unpack_from("<I", section, entry)[0],
             [struct.unpack_from(form, section, at)[0] for at, form in fields])
            for entry, _at, _bone, fields in doa2_head._records(section)]


@unittest.skipIf(np is None, "numpy is not installed")
class StockHeadTest(unittest.TestCase):
    def test_only_the_heads_physics_stays_and_gets_new_numbers(self):
        section = bytearray(0x800)
        records = [(1, 0x100), (0xFE, 0x100), (1, 0x200), (1, 0x300), (3, 0x400), (0xFA, 0x410), (0xFA, 0x420), (0xFF, 0)]
        for k, record in enumerate(records):
            struct.pack_into("<2I", section, 8 * k, *record)
        strand(section, 0x100, HEAD, (0xFFFE, 30), anchor=30, second=31)  # hair and its see-through copy
        strand(section, 0x200, 0, (0xFFFE, 7))  # on the chest
        strand(section, 0x300, HEAD, (34, 35, 34, 36), links=4)  # one object per link
        struct.pack_into("<H2B", section, 0x400, 31, 1, HEAD)
        struct.pack_into("<3H", section, 0x410, 0, 30, 40)
        struct.pack_into("<3H", section, 0x420, 0, 7, 8)
        self.assertEqual(names_of(section)[0], (1, [30, 30, 31]))
        head = StockHead.__new__(StockHead)
        head.section = bytes(section)
        new = head._physics({i: 100 + i for i in (30, 31, 34, 35, 36, 40)})
        self.assertEqual(names_of(new), [(1, [130, 130, 131]), (0xFE, [130, 130, 131]), (1, [134, 135, 134, 136]),
                                         (3, [131]), (0xFA, [130, 140])])

    def test_hair_goes_under_a_hat_but_not_far(self):
        hat = wall(-1, 1, -1, 1, 0.10)
        point = np.array([(0, 0, z) for z in (0.05, 0.0995, 0.12, 0.15, 0.25)], float)
        share = doa2_head.cover(np.zeros((5, 3)), point, hat)
        self.assertEqual(share[0], 1)  # already inside
        np.testing.assert_allclose((point * share[:, None])[1:4, 2], 0.098, atol=1e-9)
        self.assertEqual(share[4], 1)  # hangs outside
        # Between two layers only what nearly fits moves.
        share = doa2_head.cover(np.zeros((5, 3)), point, np.concatenate([hat, hat + (0, 0, 0.10)]))
        np.testing.assert_allclose((point * share[:, None])[:4, 2], (0.05, 0.098, 0.098, 0.15), atol=1e-9)

    def test_nearest_on_a_surface(self):
        tri, corner, on, gap = doa2_head.nearest_on(np.array([(.25, .5, .3), (2, 0, 0), (.5, -1, 0)], float),
                                                    np.array([[(0, 0, 0), (1, 0, 0), (0, 1, 0)]], float))
        np.testing.assert_allclose(on, [(.25, .5, 0), (1, 0, 0), (.5, 0, 0)], atol=1e-12)
        np.testing.assert_allclose(gap, (.3, 1, 1))
        np.testing.assert_allclose(corner, [(.25, .25, .5), (0, 1, 0), (.5, .5, 0)], atol=1e-12)
        self.assertEqual(tri.tolist(), [0, 0, 0])

    def test_skin_ends_under_the_neck(self):
        # The stock neck is a wall from y -0.02 up; the costume's skin a wall 3 mm before it from y -0.12 up.
        def rows(points):
            return np.hstack([points, np.tile((0., 0, 1), (len(points), 1))])

        ys = np.array([-.12, -.09, -.06, -.03, -.01, .01, .04, .05])
        place = np.array([(x, y, .003) for y in ys for x in (-.02, .02)])
        faces = np.array([f for k in range(len(ys) - 1) for f in ((2 * k, 2 * k + 1, 2 * k + 2),
                                                                 (2 * k + 1, 2 * k + 3, 2 * k + 2))])
        # Thin cloth lies 1 mm on that skin, and a necklace hangs 3 cm before it.
        skin, count = np.arange(3 * len(faces)) < len(faces), len(place)
        place = np.concatenate([place, place + (0, 0, .001), place + (0, 0, .03)])
        faces = np.concatenate([faces, faces + count, faces + 2 * count])
        surface = SimpleNamespace(local=rows(place), bones=np.eye(15)[np.zeros(len(place), int)], faces=faces,
                                  look=np.zeros(len(faces), int), order=np.arange(len(faces)), loose=np.zeros(len(place)))
        head = StockHead.__new__(StockHead)
        head.xpr, head.joint, head.near, head.source = b"", 5, {HEAD: 6}, {5: 5, 6: 6}
        neck = np.array([(x, y, 0) for y in (-.02, .06) for x in (-.05, .05)])
        head.vertices = {5: rows(neck), 6: rows(np.array([(-.05, -.12, .02), (.05, -.12, .02), (0, .1, .02)]))}
        head.share = np.array([1., 1, 0, 0])
        head._skin = lambda number: (np.zeros((0, 3), int), None)  # the head's one triangle is hair
        with mock.patch.object(doa2_head, "_triangles", lambda xpr, obj: [(None, np.array([(0, 1, 2), (1, 3, 2)]))]):
            with mock.patch.object(head, "_match_seam", create=True) as match:
                head._join_neck(surface, skin, np.zeros(3))
        match.assert_called_once()
        z, cloth, necklace = surface.local[::2, 2].reshape(3, -1)
        self.assertTrue((cloth[4:6] > 0).all())  # still before the stock neck
        self.assertTrue((cloth > z).all())
        np.testing.assert_allclose(surface.bones[count + 8], surface.bones[8], atol=1e-9)
        np.testing.assert_allclose(necklace, .033, atol=1e-9)
        np.testing.assert_allclose(z[4:], -doa2_head.NECK_OVERLAP, atol=1e-9)
        self.assertEqual(z[0], .003)  # far below, all is as it was
        self.assertTrue((np.diff(z) <= 1e-9).all())
        np.testing.assert_allclose(surface.bones[8, [0, HEAD]], (.875, .125), atol=1e-9)  # bends like the neck
        mine = surface.faces[surface.faces.max(1) < count]
        self.assertEqual(mine.max(), 9)  # what the neck hides is gone
        self.assertEqual(len(surface.faces), len(surface.look))

    def test_paint_covers_the_triangles_and_their_neighbors(self):
        uv = np.array([(.3, .3), (.45, .3), (.3, .45)])  # inside block 5 of 4x4
        out = doa2_head.paint_blocks(16, 16, uv, np.array([(0, 1, 2)]), np.full((3, 3), 1.2))
        want = np.ones(16)
        want[[1, 4, 5, 6, 9]] = 1.2
        np.testing.assert_allclose(out, np.repeat(want[:, None], 3, 1))

    def test_the_seam_takes_the_stock_color_and_lets_go_below(self):
        # A flat gray skin of 100 down from a neck of 120, one texture block to each 3 cm.
        count = 8
        place = np.array([(x, -.03 * k, 0) for k in range(count) for x in (0, .03)])
        faces = np.array([f for k in range(count - 1) for f in ((2 * k, 2 * k + 1, 2 * k + 2), (2 * k + 1, 2 * k + 3, 2 * k + 2))])
        uv = np.array([(x / .06 + .25, (k + .5) / count) for k in range(count) for x in (0, .03)])
        look = SimpleNamespace(model=0, texture=4, tint=np.ones(3), skin=True)
        surface = SimpleNamespace(local=np.hstack([place, place]), faces=faces, look=np.zeros(len(faces), int), looks=[look],
                                  models=[SimpleNamespace(texture=lambda number: b"")], uv=uv, paint={})
        head = StockHead.__new__(StockHead)
        head.joint, head.near, head.vertices = 5, {HEAD: 6}, {5: np.hstack([place, place]), 6: np.hstack([place, place])}
        head._skin = lambda number: (faces, np.full((len(faces), 3), 120.))
        under = np.arange(len(place)) < 2
        gaps = np.linalg.norm(place[:, None] - place[None, under], axis=2)
        with mock.patch.object(doa2_head, "read_dds", lambda data: ("DXT1", 8, 4 * count, b"")), \
                mock.patch.object(doa2_head, "_texels", lambda *a: np.full((len(a[-1]), 4), 100.)):
            head._match_seam(surface, np.ones(len(faces), bool), np.arange(len(place)), place, under, gaps.argmin(1), gaps.min(1))
        rows = surface.paint[0, 4].reshape(count, 2, 3)[:, :, 0].max(1)
        self.assertGreater(rows[0], 1.1)
        self.assertTrue((np.diff(rows) <= 1e-9).all())
        np.testing.assert_allclose(rows[5:], 1)

    def test_the_stock_neck_loses_its_collar(self):
        strips = np.array([0, 1, 2, 3, 4, 5, 6, 7], "<u2").tobytes()  # two triangles of skin, two of cloth
        draws = [SimpleNamespace(tail=(32, 0, 2, 5)), SimpleNamespace(tail=(32, 4, 2, 5))]
        head = StockHead.__new__(StockHead)
        head.xpr, head.cat, head.objects, head.joint = b"head" + strips, b"", [5], 5
        head.source = {5: SimpleNamespace(slots=[(8, 0, 8, 4)], mats=draws)}
        head._skin = lambda number: (np.array([(0, 1, 2), (1, 2, 3)]), None)
        with mock.patch.object(doa2_head, "stock_effect_pack", lambda cat, xpr, objects: bytes(xpr)):
            head._bare_neck()
        self.assertEqual(np.frombuffer(head.pack, "<u2", 8, 4).tolist(), [0, 1, 2, 3, 4, 4, 4, 4])
        self.assertEqual([len(faces) for _, faces in doa2_head._triangles(head.xpr, head.source[5])], [2, 0])

    def test_every_fighter_has_a_skin_color(self):
        from import_doa5_costumes import CHARACTERS, host_of
        self.assertEqual({host_of(fighter) for fighter in CHARACTERS.values()}, set(doa2_head.SKIN))

    def test_the_joints_own_positions_move_along(self):
        # One weight, with vertices 0 and 2 at one place and vertex 1 at another.
        words = struct.pack("<9I", 8, 0, 64, 0xFFFFFFFF, 32, 0xFFFFFFFF, 0xFFFFFFFF, 0, 0)
        head = StockHead.__new__(StockHead)
        head.ring = bytearray(16 * 14), words
        struct.pack_into("<3f", head.ring[0], 16 * 12, 1, 1, 1)
        head._move_ring(np.array([(0, 0, .5), (.25, 0, 0), (0, 0, .5)]))
        self.assertEqual(struct.unpack_from("<3f", head.ring[0], 160), (0, 0, .5))
        self.assertEqual(struct.unpack_from("<3f", head.ring[0], 192), (1.25, 1, 1))
        share, end = doa2_head._parent_share(words, 0, 3)
        self.assertEqual((share.tolist(), end), ([.5] * 3, 32))


if __name__ == "__main__":
    unittest.main()
