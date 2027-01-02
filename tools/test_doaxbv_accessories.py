# SPDX-License-Identifier: GPL-3.0-or-later
"""Synthetic tests of the DOAXBV accessory recipes; no disc data."""
import math
import struct
import unittest

import costume_doax2 as doax2

try:
    import numpy as np
except ImportError:
    np = None
else:
    import doaxbv_accessories as doaxbv


def make_item(records):
    """An .itm of [(type, bone, object, [(position, angles, scale)] per girl)]."""
    data, scales = b"", b""
    at = doaxbv.RECORD * len(records)
    for kind, bone, obj, girls in records:
        record = bytearray(doaxbv.RECORD)
        record[1], record[0xED], record[0xF1] = kind, bone, obj
        for slot, (position, angles, scale) in enumerate(girls):
            struct.pack_into("<4f3h", record, 12 + 24 * slot, *position, 0.0, *angles)
            struct.pack_into("<I", record, 0xCC + 4 * slot, at + len(scales))
            scales += struct.pack("<3f", *scale)
        data += record
    return data + scales


HEADER, OBJECT_SIZE = 0x2800, 0x130


def make_model(objects=1, low=0.0):
    """An XPR0 of equal objects: a strip over vertices 0, 2, 3 and 1 of five, down to y = `low`, and one 4x4 DXT1 texture."""
    size = 20 + 4 * objects + OBJECT_SIZE * objects
    first, indices, resource = 20 + 20 + 4 * objects, 0x2700, 12 + 8 + size
    data = bytearray(HEADER + 8 + 5 * 32)
    struct.pack_into("<4s2I", data, 0, b"XPR0", len(data), HEADER)
    struct.pack_into("<2I4s4I", data, 12, 0x80000000, size, b"MDL\0", objects, 1, 0, 1)
    for i in range(objects):
        at = first + OBJECT_SIZE * i
        struct.pack_into("<I", data, 40 + 4 * i, at)
        struct.pack_into("<4s3I", data, at, b"OBJ\0", 0, 4, 0)
        struct.pack_into("<4I", data, at + 0x20, 5, HEADER + 8, 4, indices)
        material = at + 0xA0
        struct.pack_into("<2I", data, material, 0x80000001, 0x90)
        struct.pack_into("<17f", data, material + 32, *[1.0] * 16, 50.0)
        struct.pack_into("<3I", data, material + 0x64, 1, 3, 0)
        struct.pack_into("<4I", data, material + 0x80, 32, 0, 2, 2)
    struct.pack_into("<5I", data, resource, 4 << 16, 0, 0, 12 << 8 | 1 << 16 | 2 << 20 | 2 << 24, 0)
    struct.pack_into("<I", data, resource + 20, 0xFFFFFFFF)
    struct.pack_into("<4H", data, indices, 0, 2, 3, 1)
    for i, (x, y) in enumerate(((0, 0), (1, 0), (0, low), (1, low), (9, 9))):
        struct.pack_into("<8f", data, HEADER + 8 + 32 * i, x, y, 0, 0, 0, 1, x, y)
    return bytes(data)


def read_recipe(chunks):
    """(texture locations, [(head, [(bone, matrix)], specular, blend, weights, index place, vertex place, kept vertices)])."""
    data, at = b"".join(chunks), 0

    def take(layout):
        nonlocal at
        values = struct.unpack_from("<" + layout, data, at)
        at += struct.calcsize("<" + layout)
        return values

    magic, version, size = take("4s2I")
    assert (magic, version) == (b"DXR1", 2)
    _dxc, _version, _bones, textures, parts, _hierarchy = struct.unpack_from("<4s5I", data, at)
    at += size
    assert take("I") == (textures,)
    places, out = [], []
    for _ in range(textures):
        take("7I")
        places.append(take("4I"))
        take("4I")
    assert take("I") == (parts,)
    for _ in range(parts):
        head = take("7I")
        bones = [(take("I")[0], np.array(take("16f")).reshape(4, 4)) for _ in range(head[6])]
        material = take("I17f3I")
        weights = take(f"{take('I')[0]}f")
        index_place = take("4I")
        kind, *place, _size, _stride, _fvf = take("7I")
        assert kind == 1
        out.append((head, bones, material[9:12], material[18], weights, index_place, tuple(place), take(f"{take('I')[0]}I")))
    assert at == len(data)
    return places, out


@unittest.skipIf(np is None, "needs numpy")
class Accessories(unittest.TestCase):
    FIT = ((0.0, 0.1, 0.0), (0, 0, 0), (1.0, 1.0, 1.0))
    NONE = (doaxbv.UNPLACED if np is not None else (), (0, 0, 0), (1.0, 1.0, 1.0))

    def test_a_placement_scales_then_turns_then_moves(self):
        quarter = 0x4000
        girls = [self.FIT] * 8
        girls[1] = ((1.0, 2.0, 3.0), (quarter, 0, quarter), (2.0, 3.0, 4.0))
        (bone, obj, placed), = doaxbv.placements(make_item([(1, 10, 2, girls)]))
        self.assertEqual((bone, obj), (10, 2))
        self.assertEqual(list(placed), list(doax2.WEARERS[:8]))
        # x: doubled, turned about z to y; y: tripled, about x to z; z: about x to -y, then about z to x.
        turned = np.array([[0, 2, 0, 0], [0, 0, 3, 0], [4, 0, 0, 0], [1, 2, 3, 1]], np.float32)
        np.testing.assert_allclose(placed["vks"], turned, atol=1e-5)

    def test_records_chain_and_hairstyles_use_the_first(self):
        pair = make_item([(0x81, 3, 0, [self.FIT] * 8), (1, 9, 1, [self.FIT] * 8)])
        self.assertEqual([r[:2] for r in doaxbv.placements(pair)], [(3, 0), (9, 1)])
        loose = make_item([(0x82, 1, 0, [self.FIT] * 8), (1, 1, 0, [self.FIT] * 8)])
        self.assertEqual(len(doaxbv.placements(loose)), 1)  # a dangling part has no placement of its own
        styles = make_item([(0x7F, 1, 0, [self.FIT] * 8), (1, 1, 5, [self.FIT] * 8)])
        self.assertEqual([r[1] for r in doaxbv.placements(styles)], [0])
        with self.assertRaises((ValueError, struct.error)):
            doaxbv.placements(pair[:doaxbv.RECORD + 4])

    def test_a_girl_without_a_placement_is_marked(self):
        (_bone, _obj, placed), = doaxbv.placements(make_item([(1, 1, 0, [self.FIT] + [self.NONE] * 7)]))
        self.assertEqual([code for code, matrix in placed.items() if matrix is not None], ["vtn"])

    def test_broken_numbers_are_refused(self):
        bad = ((math.nan, 0.0, 0.0), (0, 0, 0), (1.0, 1.0, 1.0))
        with self.assertRaises(ValueError):
            doaxbv.placements(make_item([(1, 1, 0, [bad] * 8)]))

    def recipe(self, kind, records, low=0.0, code="vks"):
        return read_recipe(doaxbv.recipe(doaxbv.Model(make_model(low=low), 0, 7), records, kind, code,
                                         lambda _code: (make_model(objects=29), 1, 50)))

    def test_a_recipe_names_disc_places_and_keeps_the_used_vertices(self):
        records = doaxbv.placements(make_item([(1, 10, 0, [self.FIT] * 8)]))
        textures, (part,) = self.recipe("wri", records)
        self.assertEqual(textures, [(0, 7, HEADER, 8)])
        head, ((bone, matrix),), specular, blend, weights, indices, vertices, kept = part
        self.assertEqual(head, (32, 0x112, 6, 4, 0, 19, 1))  # a blended, depth-writing strip of cloth
        self.assertEqual((bone, blend, weights, kept), (10, 1, (), (0, 1, 2, 3)))
        np.testing.assert_allclose(matrix[3], (0, 0.1, 0, 1))
        np.testing.assert_allclose(specular, [doax2.SPECULAR] * 3)
        self.assertEqual((indices, vertices), ((0, 7, 0x2700, 8), (0, 7, HEADER + 8)))

    def test_head_pieces_move_to_doa2us_head(self):
        records = doaxbv.placements(make_item([(1, 1, 0, [self.FIT] * 8)]))
        _textures, (part,) = self.recipe("fac", records)
        np.testing.assert_allclose(part[1][0][1][3, :3], (0, 0.1 + 0.0669, 0.0179), atol=1e-6)

    def test_ears_made_for_one_girl_fit_the_others_alike(self):
        records = doaxbv.placements(make_item([(1, 1, 0, [self.FIT] + [self.NONE] * 7)]))
        _textures, (part,) = self.recipe("hea", records)
        np.testing.assert_allclose(part[1][0][1][3, 1], 0.1 + 0.0669, atol=1e-6)

    def test_only_heels_bring_raised_feet(self):
        records = doaxbv.placements(make_item([(1, 3, 0, [((0, 0, 0), (0, 0, 0), (1.0, 1.0, 1.0))] * 8)]))
        self.assertEqual(len(self.recipe("ank", records, low=-0.10)[1]), 1)
        textures, parts = self.recipe("ank", records, low=-0.13)
        self.assertEqual(textures[1][:2], (1, 50))
        ankles, feet = parts[1:3], parts[3:]
        self.assertEqual([[bone for bone, _m in p[1]] for p in ankles + feet], [[3, 7], [9, 13], [3], [9]])
        for part in ankles + feet:
            self.assertFalse(part[0][5] & doax2.CLOTH)  # skin, which the runtime takes for her feet
            self.assertEqual((part[0][4], part[6][:2]), (1, (1, 50)))
        self.assertEqual((ankles[0][0][:2], ankles[0][4]), ((36, 0x116), (1.0,) * 4))
        self.assertAlmostEqual(ankles[0][1][1][1][3, 1], -doaxbv.SHINS["vks"], places=5)

    def test_a_model_past_its_buffers_is_refused(self):
        for at, value in ((0x2700, 5), (12 + 8 + 24 + OBJECT_SIZE + 12, 6 << 8), (40 + 4 + 0x20, 999)):
            data = bytearray(make_model())
            struct.pack_into("<I" if at != 0x2700 else "<H", data, at, value)
            with self.subTest(at=at), self.assertRaises(ValueError):
                doaxbv.Model(bytes(data), 0, 7).parts(0)


if __name__ == "__main__":
    unittest.main()
