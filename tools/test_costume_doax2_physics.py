# SPDX-License-Identifier: GPL-3.0-or-later
"""Synthetic tests for Dead or Alive Xtreme 2 ribbons, skirts and cloth."""
import struct
import unittest
from unittest import mock

import costume_doa4_cloth
import costume_doax2_physics as physics
from costume_format import np

END = struct.pack(">4f", physics.END, 0, 0, 0)


def collider(bone, kind, *values):
    return struct.pack(">2B2x6f", bone, kind, *values)


def point(*at):
    return struct.pack(">4f", *at, 0)


def record(kind, body):
    """A tdpack's section holding one record, whose pointers `body` makes from where it starts."""
    return struct.pack(">B3xI", kind, 16) + b"\xff" * 8 + body(16)


def make_cat(sections, header=physics.RECORDS):
    """A CAT whose pack has a section for each body shape in `sections`."""
    out, table = bytearray(b"CAT\0" + bytes(28) + b"tdpack".ljust(0x40, b"\0")), []
    for shape in range(5):
        table.append(len(out) - 32 if shape in sections else 0)
        out += sections.get(shape, b"")
    struct.pack_into(">I", out, header, 32)
    struct.pack_into(">5I", out, 32 + 0x24, *table)
    struct.pack_into(">I", out, 32 + 0x20, 0x24)
    return bytes(out)


class Model:
    """Objects of four vertices, each its own place in part 40 + object."""

    def __init__(self):
        self.placed, self.vertices, self.bone, self.added = {}, {}, {}, []

    def add_object(self, bone, obj):
        self.added.append((bone, obj))
        self.bone[obj] = bone
        self.vertices[obj] = np.array([[0, -0.1 * i, 0] for i in range(4)], np.float32)
        self.placed[obj] = {i: [(40 + obj, i)] for i in range(4)}


@unittest.skipIf(np is None, "NumPy is not installed")
class PhysicsTests(unittest.TestCase):
    def setUp(self):
        patch = mock.patch.object(physics, "vertex_indices", lambda _model, _obj, refs: refs // 32)
        patch.start()
        self.addCleanup(patch.stop)

    def test_each_body_shape_has_its_own_section(self):
        cat = make_cat({0: b"first", 3: b"other"})
        self.assertTrue(physics.section(cat, physics.RECORDS, 3).startswith(b"other"))
        self.assertIsNone(physics.section(cat, physics.RECORDS, 1))
        self.assertIsNone(physics.section(cat, physics.CLOTH, 0))
        with self.assertRaisesRegex(ValueError, "physics pack"):
            physics.section(cat.replace(b"tdpack", b"xxpack"), physics.RECORDS, 0)
        self.assertEqual(physics.sections(b"CAT\0" + bytes(28), 0, Model()), bytes(16))  # a suit with none

    def test_colliders_take_doaxbv_shapes_and_thighs_their_bone(self):
        data = b"\0" * 4 + collider(2, 2, 1, 0, 0, 0.1, -0.2, 0.2) + collider(23, 4, 0, 0, 0, 1, 2, 3) \
            + collider(0x82, 7, 0.01, 0.02, 0.08, 0.06, 0, 0.4) + collider(0, 1, *[0] * 6) + b"\0\xff"
        found = [struct.unpack("<2I6f", raw) for raw in physics._colliders(data, 4, 8)]
        self.assertEqual([(bone, kind) for bone, kind, *_ in found], [(2, 3), (23, 5), (6, 8), (0, 2)])
        np.testing.assert_allclose(found[2][2:], (-0.02, 0.01, 0.06, 0.08, -0.4, 0), atol=1e-6)
        self.assertEqual(physics._colliders(data, 0, 8), [])
        with self.assertRaisesRegex(ValueError, "4 colliders"):
            physics._colliders(data, 4, 2)
        for bone, kind in ((40, 3), (6, 7), (0, 6)):
            with self.assertRaisesRegex(ValueError, f"collider {kind} on bone {bone}"):
                physics._colliders(b"\0" * 4 + collider(bone, kind, *[0] * 6) + b"\0\xff", 4, 8)

    def chain(self, tag, objects, points=b"", words=b""):
        def body(at):
            first = at + 0x58
            draw = struct.pack(">2H", tag, objects[0]) if tag == 0xFFFF else struct.pack(">2H", *objects)
            return struct.pack(">4B4f3f4x3f4x2f8x", 2, 9, 0, 0, 0.1, -0.01, 0.5, 0.8, 1, 2, 3, 4, 5, 6, 0.7, 0.2) \
                + struct.pack(">5I", 0, 0, first, first + 4, first + 4 + len(points)) + draw + points + words
        return record(1, body)

    def read_chain(self, data, model):
        out = physics.sections(make_cat({1: data}), 1, model)
        self.assertEqual(struct.unpack_from("<2I", out), (0, 1))
        bone, nodes, *floats, colliders = struct.unpack_from("<2I12fI", out, 8)
        at = 8 + 60 + 32 * physics.CHAIN_COLLIDERS
        count, = struct.unpack_from("<I", out, at)
        self.assertEqual(out[at + 4 + 24 * count:], bytes(8))  # then no cloth or ropes
        return (bone, nodes, colliders), floats, [struct.unpack_from("<3I3f", out, at + 4 + 24 * i) for i in range(count)]

    def test_a_chain_moves_a_meshes_vertices_the_draw_list_leaves_out(self):
        points = point(0.1, 0, 0) + point(0.2, 0, 0) + END + point(0.3, 0, 0) + END
        words = struct.pack(">4I", 0 | 1, 32, 64, 96)  # bit 0: the point places the next vertex too
        model = Model()
        head, floats, refs = self.read_chain(self.chain(0xFFFF, [6], points, words), model)
        self.assertEqual((head, model.added), ((9, 2, 0), [(9, 6)]))
        np.testing.assert_allclose(floats, (0.1, -0.01, 0.5, 0.8, 0.7, 0.2, 1, 2, 3, 4, 5, 6), atol=1e-6)
        self.assertEqual([ref[:3] for ref in refs], [(0, 46, 0), (0, 46, 1), (0, 46, 2), (1, 46, 3)])
        np.testing.assert_allclose([ref[3] for ref in refs], (0.1, 0.1, 0.2, 0.3), atol=1e-6)

    def test_a_chain_can_carry_an_object_on_each_link(self):
        model = Model()
        _, _, refs = self.read_chain(self.chain(3, [3, 5]), model)
        self.assertEqual(model.added, [(9, 3), (9, 5)])
        self.assertEqual([ref[:2] for ref in refs], [(0, 43)] * 4 + [(1, 45)] * 4)
        np.testing.assert_allclose([ref[4] for ref in refs], [0.1, 0, -0.1, -0.2] * 2, atol=1e-6)

    def test_a_cord_is_a_chain_tied_at_both_ends(self):
        def body(at, tag=0xFFFF):
            first = at + 0x78
            points = point(0.1, 0, 0) + END + point(0.2, 0, 0) + END + point(0.3, 0, 0) + END
            return struct.pack(">B3xB3x3f4xB3x3f4x", 2, 9, 1, 2, 3, 4, 5, 6, 7) \
                + struct.pack(">4f12x", 0.1, 0.005, 0.8, 0.3) + struct.pack(">3f4x3f4x", 0, -0.01, 0, 0, -0.02, 0) \
                + struct.pack(">4I", 0, first, first + 4, first + 4 + len(points)) + struct.pack(">2H", tag, 6) \
                + points + struct.pack(">3I", 0, 32, 64)
        model = Model()
        data = record(15, body)
        out = physics.sections(make_cat({1: data}), 1, model)
        self.assertEqual((struct.unpack_from("<4I", out), model.added), ((0, 1, 9, 3), [(9, 6)]))  # a link more than nodes
        np.testing.assert_allclose(struct.unpack_from("<9f", out, 16), (0.1, 0.005, 0, 0.8, 0.3, 0, 1, 2, 3), atol=1e-6)
        at = 8 + 60 + 32 * physics.CHAIN_COLLIDERS
        self.assertEqual([struct.unpack_from("<3I", out, at + 4 + 24 * i) for i in range(3)], [(i, 46, i) for i in range(3)])
        cloth, ropes, chain, far, *numbers = struct.unpack_from("<4I9f", out, at + 4 + 24 * 3)
        self.assertEqual((cloth, ropes, chain, far), (0, 1, 0, 4))
        np.testing.assert_allclose(numbers, (5, 6, 7, 0, -0.01, 0, 0, -0.02, 0), atol=1e-6)
        with self.assertRaisesRegex(ValueError, "unsupported DOAX2 cord"):
            physics.sections(make_cat({1: record(15, lambda at: body(at, tag=3))}), 1, Model())

    def test_a_fixed_object_is_placed_on_its_bone(self):
        def body(turn):
            return struct.pack(">H2B6f", 7, 2, 0, 0, 0.2, 0.04, turn, 0, 0)
        model = mock.Mock()
        self.assertEqual(physics.sections(make_cat({0: record(3, lambda _at: body(0))}), 0, model), bytes(16))
        (bone, obj, at), = [call.args for call in model.add_object.call_args_list]
        self.assertEqual((bone, obj), (0, 7))
        np.testing.assert_allclose(at, (0, 0.2, 0.04), atol=1e-6)
        with self.assertRaisesRegex(ValueError, "unsupported DOAX2 fixed object"):
            physics.sections(make_cat({0: record(3, lambda _at: body(1))}), 0, model)

    def test_a_skirt_keeps_its_grid(self):
        def body(at, axis=1):
            first = at + 0x60
            roots = point(0.1, 0, 0) + point(0, 0, 0.1)
            words = struct.pack(">4I", 0, 32, 64, 96)
            return struct.pack(">4BH3B3xI10f", 1, axis, 2, 0, 7, 2, 2, 0xFF, 0, 0.3, -0.01, 0.5, 0.8, 0.6, 0.8, 0.9, 0.1, 0, 0.02) \
                + struct.pack(">10I", 0, first, 0, first + 8, first + 40, 0, 0, 0, 0, 0) \
                + struct.pack(">2f", 0.25, 99) + roots + words
        model = Model()
        out = physics.sections(make_cat({0: record(2, body)}), 0, model)
        self.assertEqual(struct.unpack_from("<7I", out), (1, 2, 1, 1, 0, 2, 2))
        np.testing.assert_allclose(struct.unpack_from("<4f", out, 52), (0.3, 0.3, 0.25, 0.3), atol=1e-6)
        np.testing.assert_allclose(struct.unpack_from("<12f", out, 68),
                                   (0.1, 0, 0, 0, 0, 0.1, 0.6, -0.8, 0, 0, -0.8, 0.6), atol=1e-6)
        self.assertEqual(struct.unpack_from("<2I", out, 116), (0, 4))
        self.assertEqual([struct.unpack_from("<3I", out, 124 + 24 * i) for i in range(4)],
                         [(i, 47, i) for i in range(4)])
        self.assertEqual((model.added, out[220:]), ([(2, 7)], bytes(12)))
        with self.assertRaisesRegex(ValueError, "unsupported DOAX2 skirt"):
            physics.sections(make_cat({0: record(2, lambda at: body(at, axis=0))}), 0, Model())

    def test_a_cloth_capsule_can_end_on_another_bone(self):
        data = bytearray(8 + 0x70)
        struct.pack_into(">4I", data, 8, 9, 6, 0, 0x70)
        struct.pack_into(">3f", data, 8 + 0x30, 0, 0.1, 0)
        struct.pack_into(">3fxxxxIf", data, 8 + 0x50, 0, 0.05, 0, 2, 0.08)
        model = mock.Mock(skeleton={2: np.array([0, 1.0, 0]), 6: np.array([0.1, 0.9, 0])})
        (kind, bone, start, axis, _, radius), = costume_doa4_cloth._parse_mcl_colliders(model, bytes(data), 8)
        self.assertEqual((kind, bone), (1, 6))
        np.testing.assert_allclose((*start, *axis, radius), (0, 0.1, 0, -0.1, 0.05, 0, 0.08), atol=1e-6)
        model.skeleton = bytes(0x180)  # Christie's DOA4 costumes
        self.assertEqual(costume_doa4_cloth._parse_mcl_colliders(model, bytes(data), 8), [])

    def test_cloth_writes_name_the_parts_kept(self):
        cloth = b"MULTI_CLOTH".ljust(24, b"\0") + struct.pack(">3I", 1, 36, 0) + struct.pack(">I", 40) + b"layer"
        model, writes = Model(), []
        model.add_object(2, 1)
        model.placed[1][2] = []  # a vertex no triangle uses

        def pack(_model, data, base, is_head, spare, place, slack):
            self.assertEqual((data[:5], base, is_head, spare), (b"layer", 0, False, None))
            writes.extend(place([(1, 0, 32), (1, 1, 64), (1, 2, 96 | 0x80000000)]))
            return b"packed"

        with mock.patch.object(physics, "pack_mcl_layer", pack):
            out = physics.sections(make_cat({0: cloth}, physics.CLOTH), 0, model)
        self.assertEqual(writes, [(41, 0, 32), (41, 2, 96 | 0x80000000)])
        self.assertEqual(out, bytes(8) + struct.pack("<I", 22) + struct.pack("<4s3I", b"MCL0", 1, 1, 0) + b"packed" + bytes(4))
        with self.assertRaisesRegex(ValueError, "no MULTI_CLOTH"):
            physics.sections(make_cat({0: b"MULTI_CLOSE"}, physics.CLOTH), 0, model)


if __name__ == "__main__":
    unittest.main()
