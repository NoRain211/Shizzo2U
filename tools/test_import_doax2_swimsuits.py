# SPDX-License-Identifier: GPL-3.0-or-later
"""Synthetic tests for the Dead or Alive Xtreme 2 swimsuit importer."""
import contextlib
import io
from pathlib import Path
import struct
import tempfile
import unittest
from unittest import mock

import costume_doax2 as doax2
from costume_format import np
import import_doax2_swimsuits as importer


def make_cat(lists, padding=0):
    """A CAT whose lists maps a body shape to its words, before the -1 end."""
    data, table = b"", [0] * 7
    for shape, words in lists.items():
        table[shape] = 24 + len(data)
        data += struct.pack(f">{len(words) + 1}i", *words, -1)
    return b"CAT\0" + bytes(20) + data + b"\xff" * padding + struct.pack(">7I", *table) + bytes(16)


def make_accessory_cat(placements):
    """An accessory CAT whose placements are each slot's [(object, bone, 16 floats)]."""
    base, lists, table = 24 + 40, b"", []
    for entries in placements:
        table.append(base + len(lists))
        for obj, bone, matrix in entries:
            lists += struct.pack(">2I16f", obj, bone, *matrix)
        lists += struct.pack(">I", 0xFFFFFFFF)
    return b"CAT\0" + struct.pack(">I2I2I", 8, 0x01000B00, 24, 0, 0) + struct.pack(">10I", *table) + lists


def make_afs(names):
    """An AFS of empty entries."""
    count = len(names)
    first = max(2048, ((16 + 8 * count + 2047) // 2048) * 2048)
    table = b"".join(struct.pack("<2I", first, 0) for _ in names)
    records = b"".join(name.encode().ljust(48, b"\0") for name in names)
    head = b"AFS\0" + struct.pack("<I", count) + table + struct.pack("<2I", first, len(records))
    return head.ljust(first, b"\0") + records


class FakeDisc:
    def __init__(self, files):
        self.files = files

    def open_file(self, name):
        data = self.files[name]
        return io.BytesIO(data), 0, len(data)


@unittest.skipIf(np is None, "NumPy is not installed")
class ConverterTests(unittest.TestCase):
    def test_draw_lists_by_body_shape(self):
        lists = {1: [0, 5, doax2.HEEL_FOOT, 5, 9, 2, 7], 3: [0, 6]}
        want = {1: [(0, 5, None), (5, 9, doax2.HEEL_FOOT), (2, 7, None)], 3: [(0, 6, None)]}
        for padding in (0, 8):  # some discs' lists are aligned
            self.assertEqual(doax2.draw_lists(make_cat(lists, padding)), want)
        # Exclusive CATs like vks_sk_f_m can point another shape at an empty -1 list and end in 0xFFFFFFFF.
        cat = b"CAT\0" + bytes(20) + struct.pack(">5i", 0, 5, 2, 7, -1) + struct.pack(">i", -1) \
            + struct.pack(">5I3I", 24, 44, 0, 0, 0, 0, 0xFFFFFFFF, 0xFFFFFFFF)
        self.assertEqual(doax2.draw_lists(cat), {0: [(0, 5, None), (2, 7, None)]})
        # A draw list whose leading words look like valid offsets (distinct or repeated)
        # must not be mistaken for the table, and a 5-slot table ending at EOF must work.
        for tricky in ({0: [0, 5, 2, 7], 1: [0, 24, 0, 32, 0, 33, 2, 34]},
                       {0: [0, 5, 2, 7], 1: [0, 24, 0, 24, 0, 33, 2, 34]}):
            want_tricky = {s: [(w[i], w[i + 1], None) for i in range(0, len(w), 2)] for s, w in tricky.items()}
            self.assertEqual(doax2.draw_lists(make_cat(tricky)), want_tricky)
        eof_cat = b"CAT\0" + bytes(20) + struct.pack(">5i", 0, 5, 2, 7, -1) + struct.pack(">5I", 24, 0, 0, 0, 0)
        self.assertEqual(doax2.draw_lists(eof_cat), {0: [(0, 5, None), (2, 7, None)]})
        for data in (b"XXX\0" + bytes(64), b"CAT\0" + bytes(64)):
            with self.assertRaises(ValueError):
                doax2.draw_lists(data)

    def test_triangle_strips_keep_their_winding_across_restarts(self):
        strip = np.array([0, 1, 2, 3, 0xFFFF, 4, 5, 6, 6, 7], np.int64)
        self.assertEqual(doax2._triangles(strip).tolist(), [0, 1, 2, 2, 1, 3, 4, 5, 6])

    def test_packed_normals(self):
        words = np.array([1023, 1023 << 11, 511 << 22, 0x401, 0x400, 0x400 << 11, 0x200 << 22], ">u4")
        np.testing.assert_allclose(
            doax2._hend3n(words),
            [[1, 0, 0], [0, 1, 0], [0, 0, 1], [-1, 0, 0], [-1, 0, 0], [0, -1, 0], [0, 0, -1]],
            atol=1e-6,
        )

    def test_vertices_normalize_weights_and_refuse_bad_ones(self):
        elements = [(0, 0, "f3", "pos", 0), (0, 12, "f2", "weight", 0), (0, 20, "hend3n", "nrm", 0),
                    (0, 24, "h2", "uv", 0), (1, 0, "f3", "pos", 1)]

        def rows(first, second, **options):
            vertex = struct.pack(">5fI2e", 1, 2, 3, first, second, 1023, 0.5, 0.25)
            return doax2._vertices(mock.Mock(d=vertex), 0, 1, len(vertex), elements, 2, **options)

        np.testing.assert_allclose(rows(0.9, 0.3), [[1, 2, 3, 0.75, 1, 0, 0, 0.5, 0.25]], atol=1e-6)
        np.testing.assert_allclose(rows(0.9, 0.3, rigid=True), [[1, 2, 3, 1, 0, 0, 0.5, 0.25]], atol=1e-6)
        for weights in ((-0.5, 1.5), (0.1, 0.1), (float("nan"), 1)):
            with self.assertRaises(ValueError):
                rows(*weights)
        for bad_stride in (0, 16):
            with self.assertRaisesRegex(ValueError, "stride"):
                doax2._vertices(mock.Mock(d=bytes(32)), 0, 1, bad_stride, elements, 2)

    def test_all_doa2u_fighters_and_doax2_owners_are_covered(self):
        self.assertEqual({girl[0] for girl in doax2.GIRLS.values()},
                         {"kasumi", "ayane", "tina", "helena", "leifang", "hitomi", "christie"})
        self.assertEqual(set(doax2.OWNERS), {"vks", "vay", "vco", "vtn", "vhe", "vle", "vht", "vcr", "vls"})
        with mock.patch.object(doax2, "Xpr"), \
                mock.patch.object(doax2, "Model", return_value=mock.Mock(parts=[b"part"], covered_bones={0, 2})):
            self.assertIsNone(doax2.suit(b"", make_cat({1: [0, 5, 2, 6]}), 3, {}, 0, 0))
            suit = doax2.suit(b"", make_cat({3: [0, 5, 2, 6]}), 3, {}, 0, 0)
            self.assertEqual(suit.physics, bytes(16))  # no skirts, chains, cloth or ropes
        for covered in ({0}, {2}, set()):
            model = mock.Mock(parts=[b"part"], covered_bones=covered)
            with mock.patch.object(doax2, "Xpr"), mock.patch.object(doax2, "Model", return_value=model):
                suit = doax2.suit(b"", make_cat({3: [0, 5, 2, 6]}), 3, {}, 0, 0)
                self.assertIs(suit, model)
                self.assertEqual(suit.physics, bytes(16))
        with mock.patch.object(doax2, "Xpr"), \
                mock.patch.object(doax2, "Model", return_value=mock.Mock(parts=[], covered_bones=set())):
            self.assertIsNone(doax2.suit(b"", make_cat({3: [0, 5, 2, 6]}), 3, {}, 0, 0))


    def test_a_forearm_follows_only_its_bone_and_an_upper_arm_its_half_twist_bone(self):
        rest = {node: np.array([x, 0, 0], np.float32) for node, x in ((11, 0.25), (12, 0.5), (18, 0.0))}
        for own_bone, obj, palette, want in ((4, 11, (12, 18, 11), [4]), (4, 11, (11, 18), [4, 30]), (8, 18, (18,), [30])):
            data = bytearray(512)
            struct.pack_into(">3I", data, 0x34, obj, 0, len(palette) if len(palette) > 1 else 0)
            struct.pack_into(f">{len(palette)}h", data, 0x90, *palette)
            struct.pack_into(">9I", data, 256, 0, 0, 0, 0, 0, 3, 1, 64, 0)  # a material: stages at 64, colours at 0
            struct.pack_into(">3H", data, 400, 0, 1, 2)
            model = doax2.Model.__new__(doax2.Model)
            model.xpr, model.cloth, model.hands, model.parts, model.covered_bones = mock.Mock(d=bytes(data)), False, {}, [], set()
            model.bone, model.vertices, model.placed, model.first_part, model.shape = {}, {}, {}, 20, None
            model.xpr.of.return_value = [None]
            model.geometry, model.info = mock.Mock(offs={obj: 0}), mock.Mock(offs={obj: 0})
            model.vertex_buffers, model.index_buffers = [(0, 512)], [(400, 6)]
            model.rest, model.skeleton = rest, {4: rest[11], 5: rest[12], 8: rest[18]}
            model._texture = lambda number: 0
            rows = np.arange(4 * (8 + len(want) - 1), dtype=np.float32).reshape(4, -1)
            with mock.patch.object(doax2, "Chunk", return_value=mock.Mock(offs=[256])), \
                    mock.patch.object(doax2, "decls", return_value=[(0, 0, 4, 0, 32, [])]), \
                    mock.patch.object(doax2, "_vertices", return_value=rows) as vertices:
                model.add_object(own_bone, obj)
            self.assertEqual(vertices.call_args.args[-1], len(palette) == 3)
            count, = struct.unpack_from("<I", model.parts[0], 28)
            self.assertEqual([struct.unpack_from("<I", model.parts[0], 32 + 68 * i)[0] for i in range(count)], want)
            # Physics finds the disc's vertices 0 to 2 in the part, and that no triangle uses the last.
            self.assertEqual(sorted(model.placed[obj]), [0, 1, 2])
            self.assertEqual({part for places in model.placed[obj].values() for part, _ in places}, {20})
            self.assertEqual((model.bone[obj], len(model.vertices[obj])), (own_bone, 4))

    def test_object_rejects_oversized_bone_palette_and_index_budget_before_allocating(self):
        data = bytearray(512)
        struct.pack_into(">3I", data, 0x34, 11, 0, 1_000_000)
        model = doax2.Model.__new__(doax2.Model)
        model.xpr, model.cloth, model.hands, model.parts, model.covered_bones = mock.Mock(d=bytes(data)), False, {}, [], set()
        model.bone, model.vertices, model.placed, model.first_part, model.shape = {}, {}, {}, 20, None
        model.geometry, model.info = mock.Mock(offs={11: 0}), mock.Mock(offs={11: 0})
        with mock.patch.object(doax2, "Chunk", return_value=mock.Mock(offs=[])):
            with self.assertRaisesRegex(ValueError, "1000000 bones"):
                model.add_object(4, 11)

        # Over-budget material strip length fails before np.frombuffer / _triangles run.
        data = bytearray(512)
        struct.pack_into(">3I", data, 0x34, 11, 0, 0)
        over = doax2.MAX_MATERIAL_INDICES + 1
        struct.pack_into(">9I", data, 256, 0, 0, 0, 0, 0, over, 1, 64, 0)
        model.xpr = mock.Mock(d=bytes(data))
        model.xpr.of.return_value = [None]
        model.vertex_buffers, model.index_buffers = [(0, 512)], [(0, 2 * over)]
        model.rest, model.skeleton = {11: np.zeros(3, np.float32)}, {4: np.zeros(3, np.float32)}
        model.total_indices = 0
        with mock.patch.object(doax2, "Chunk", return_value=mock.Mock(offs=[256])), \
                mock.patch.object(doax2, "decls", return_value=[(0, 0, 4, 0, 32, [])]), \
                mock.patch.object(doax2, "_triangles") as triangles:
            with self.assertRaisesRegex(ValueError, "strip indices"):
                model.add_object(4, 11)
        triangles.assert_not_called()

        # Aggregate model index budget also rejects before allocating.
        struct.pack_into(">9I", data, 256, 0, 0, 0, 0, 0, 10, 1, 64, 0)
        model.xpr = mock.Mock(d=bytes(data))
        model.xpr.of.return_value = [None]
        model.total_indices = doax2.MAX_MODEL_INDICES - 5
        with mock.patch.object(doax2, "Chunk", return_value=mock.Mock(offs=[256])), \
                mock.patch.object(doax2, "decls", return_value=[(0, 0, 4, 0, 32, [])]), \
                mock.patch.object(doax2, "_triangles") as triangles:
            with self.assertRaisesRegex(ValueError, "strip indices"):
                model.add_object(4, 11)
        triangles.assert_not_called()

    def test_breast_morphs_extract_canonicalize_and_pack_sparse(self):
        # Build a minimal ObjGeo + GeoDecl chunk with 7 streams (base + 6 morph targets) for 4 vertices.
        # Vertices 0 and 2 move; vertex 1 is static; vertex 3 is unused by any triangle.
        base_pos = np.array([
            [-0.06, 0.08, 0.14],
            [0.00, 0.00, -0.08],
            [0.06, 0.08, 0.14],
            [0.00, 0.20, 0.00],
        ], np.float32)
        # Raw stream deltas: streams 1..6 = (+X, +Z, -Z, -X, +Y, -Y) on shape 0; shape 1 swaps stream 1 & 4.
        raw_deltas = [
            np.array([[0.02, 0, 0], [0, 0, 0], [0.02, 0, 0], [0, 0, 0]], np.float32),   # stream 1
            np.array([[0, 0, 0.015], [0, 0, 0], [0, 0, 0.015], [0, 0, 0]], np.float32), # stream 2 (+Z)
            np.array([[0, 0, -0.01], [0, 0, 0], [0, 0, -0.01], [0, 0, 0]], np.float32), # stream 3 (-Z)
            np.array([[-0.03, 0, 0], [0, 0, 0], [-0.03, 0, 0], [0, 0, 0]], np.float32), # stream 4
            np.array([[0, 0.05, 0], [0, 0, 0], [0, 0.05, 0], [0, 0, 0]], np.float32),   # stream 5 (+Y)
            np.array([[0, -0.04, 0], [0, 0, 0], [0, -0.04, 0], [0, 0, 0]], np.float32), # stream 6 (-Y)
        ]
        # Construct ObjGeo at 0x0, GeoDecl at 0x60, Decl0 at 0xA0, streams table at 0xC0,
        # material at 0x200, MdlInfo at 0x300, IBUF at 0x400, VBUFs 0..6 at 0x500..
        buf = bytearray(0x1000)
        # ObjGeo chunk header (tab[0]=0x40 mat table, tab[2]=0x60 GeoDecl)
        buf[0:8] = b"ObjGeo\0\0"
        struct.pack_into(">5I", buf, 8, 0, 0x30, 0x280, 1, 1)
        struct.pack_into(">4I", buf, 0x20, 0x40, 0, 0x60, 0)
        struct.pack_into(">I", buf, 0x40, 0x200)
        # GeoDecl chunk header at 0x60 (tab[0]=0x30 -> offset 0x40 -> decl at 0xA0)
        buf[0x60:0x68] = b"GeoDecl\0"
        struct.pack_into(">5I", buf, 0x68, 0, 0x30, 0x100, 1, 1)
        struct.pack_into(">4I", buf, 0x80, 0x30, 0, 0, 0)
        struct.pack_into(">I", buf, 0x90, 0x40)
        # Decl0 at 0xA0: tail=0x40 (streams at 0xE0), nstreams=7, ibuf=0, icount=3, nel=0, vcount=4
        struct.pack_into(">6I", buf, 0xA0, 0x40, 7, 0, 3, 0, 4)
        buf[0xD0 + 1] = 0xFF  # end of vertex elements
        for s in range(7):
            struct.pack_into(">2I", buf, 0xE0 + 16 * s, s, 32 if s == 0 else 12)
        # Material at 0x200: source=0, first=0, length=3, stages=1, stage_at=0x40, colors_at=0x60
        struct.pack_into(">9I", buf, 0x200, 0, 0, 0, 0, 0, 3, 1, 0x40, 0x60)
        # MdlInfo at 0x300: ident=0, flags=0, count=0
        struct.pack_into(">3I", buf, 0x334, 0, 0, 0)
        # IBUF at 0x400: triangle (0, 1, 2)
        struct.pack_into(">3H", buf, 0x400, 0, 1, 2)
        vbufs = [(0x500, 4 * 32)]
        for s, delta in enumerate(raw_deltas, start=1):
            at = 0x600 + (s - 1) * 0x40
            vbufs.append((at, 4 * 12))
            buf[at:at + 4 * 12] = (base_pos + delta).astype(">f4").tobytes()

        for shape, expect_px, expect_nx in ((0, 0.02, -0.03), (1, -0.03, 0.02)):
            model = doax2.Model.__new__(doax2.Model)
            model.xpr, model.cloth, model.hands, model.parts, model.covered_bones = mock.Mock(d=bytes(buf)), True, {}, [], set()
            model.bone, model.vertices, model.placed, model.first_part, model.shape = {}, {}, {}, 0, shape
            model.xpr.of.return_value = [None]
            model.geometry, model.info = mock.Mock(offs={0: 0}), mock.Mock(offs={0: 0x300})
            model.vertex_buffers, model.index_buffers = vbufs, [(0x400, 6)]
            model.rest, model.skeleton = {0: np.zeros(3, np.float32)}, {0: np.zeros(3, np.float32)}
            model._texture = lambda number: 0
            rows = np.hstack([base_pos, np.zeros((4, 5), np.float32)])
            with mock.patch.object(doax2, "_vertices", return_value=rows):
                model.add_object(0, 0)
            part = model.parts[0]
            stride, _fvf, _prim, nv, _ni, _tex, flags, worlds = struct.unpack_from("<8I", part, 0)
            self.assertEqual((stride, nv, worlds), (32, 3, 1))
            self.assertTrue(flags & doax2.BREAST_MORPH)
            # Breast morph payload follows head(32) + world(68) + mat(72) + alpha(12) = 184.
            scale, count = struct.unpack_from("<fI", part, 184)
            self.assertAlmostEqual(scale, 0.05, places=6)
            self.assertEqual(count, 2)  # only the 2 moving vertices of the 3 kept
            inv = scale / 32767.0
            for m in range(count):
                vtx = struct.unpack_from("<I", part, 192 + 40 * m)[0]
                raw = struct.unpack_from("<18h", part, 196 + 40 * m)
                self.assertLess(vtx, nv)
                self.assertAlmostEqual(raw[0] * inv, expect_px, places=4)  # +X slot
                self.assertAlmostEqual(raw[3] * inv, expect_nx, places=4)  # -X slot
                self.assertAlmostEqual(raw[7] * inv, 0.05, places=4)       # +Y slot
                self.assertAlmostEqual(raw[10] * inv, -0.04, places=4)     # -Y slot
                self.assertAlmostEqual(raw[14] * inv, 0.015, places=4)     # +Z slot
                self.assertAlmostEqual(raw[17] * inv, -0.01, places=4)     # -Z slot


    def test_accessory_placements_by_girl(self):
        def at(x):
            return [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, x, 0, 0, 1]

        slots = [[(0, 1, at(slot / 10))] for slot in range(10)]
        slots[3] = [(1, 1, at(0.3)), (2, 1, at(0.5))]
        lists = doax2.accessory_lists(make_accessory_cat(slots), "hea")
        self.assertEqual(tuple(lists), doax2.WEARERS)
        self.assertEqual([(obj, bone) for obj, bone, _matrix in lists["vle"]], [(1, 1), (2, 1)])
        self.assertAlmostEqual(float(lists["vco"][0][2][3, 0]), 0.8, places=6)

        def broken(entry):
            return make_accessory_cat([[entry]] * 10)

        good = make_accessory_cat(slots)
        for cat in (b"XXX\0" + good[4:], good[:60], good[:100], bytes(4), broken((0, 5, at(0))),
                    broken((0, 1, at(float("nan")))), broken((0, 1, at(1e6))), broken((0, 1, [1] * 16)),
                    make_accessory_cat([[]] * 10), make_accessory_cat([[(0, 1, at(0))] * 5] * 10),
                    b"CAT\0" + struct.pack(">I2I", 8, 0, 0)):
            with self.assertRaises(ValueError):
                doax2.accessory_lists(cat, "hea")
        with self.assertRaises(ValueError):
            doax2.accessory_lists(good, "wri")  # a head bone cannot carry wristwear

    def test_accessory_images_differ_only_in_their_placements(self):
        def part(points):  # a one-bone part as Model._object writes it
            rows = np.zeros((len(points), 8), "<f4")
            rows[:, :3] = points
            return struct.pack("<8I", 32, 0x112, 4, len(points), 0, 0, 16, 1) + bytes(68 + 72 + 12) + rows.tobytes()

        matrix = [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0.01, 0, 1]
        glasses = [(-0.07, 0.05, 0.1), (0.07, 0.05, 0.1), (0, 0.05, 0.12)]
        hat = [(-0.09, 0.2, 0), (0.09, 0.2, 0), (0, 0.24, 0)]
        heel = [(0, -0.15, 0), (0.05, -0.09, 0), (0, -0.09, 0.1)]
        shoe = [(0, -0.1, 0), (0.05, -0.09, 0), (0, -0.09, 0.1)]
        covered = {3, 9}

        def feet(code, first_texture):
            return mock.Mock(textures=[f"{code}{first_texture}".encode()], parts=[b"foot"], covered_bones=covered)

        for points, kind, bone, scale in ((shoe, "ank", 3, 1), (heel, "ank", 3, 1), (glasses, "fac", 1, 1),
                                          (hat, "hea", 1, doax2.HAT_SCALE), (hat, "wri", 4, 1)):
            class Model:
                def __init__(self, *_args, **_options):
                    self.textures, self.parts = [b"tex"], []

                def add_object(self, _bone, _obj, points=points):
                    self.parts.append(part(points))

            with mock.patch.object(doax2, "Xpr") as xpr, mock.patch.object(doax2, "Model", Model):
                xpr.return_value.chunks.return_value = {"MdlGeo": mock.Mock(offs=[0])}
                images = doax2.accessory(b"", make_accessory_cat([[(0, bone, matrix)]] * 10), kind, feet)
                covered = {3}
                if points is heel:
                    with self.assertRaisesRegex(ValueError, "no feet"):
                        doax2.accessory(b"", make_accessory_cat([[(0, bone, matrix)]] * 10), kind, feet)
                covered = {3, 9}
                with self.assertRaisesRegex(ValueError, "missing object"):
                    doax2.accessory(b"", make_accessory_cat([[(1, bone, matrix)]] * 10), kind, feet)
            self.assertEqual(set(images), set(doax2.GIRLS))
            if points is heel:  # her own raised feet follow the shoes, with their texture after the shoes'
                for code, chunks in images.items():
                    self.assertEqual(struct.unpack_from("<4s5I", chunks[0])[3:5], (2, 2))
                    self.assertEqual((chunks[2], chunks[-1]), (f"{code}1".encode(), b"foot"))
                continue
            for code, chunks in images.items():
                magic, version, _hier, textures, parts, _ = struct.unpack("<4s5I", chunks[0])
                self.assertEqual((magic, version, textures, parts, len(chunks)), (b"DXC1", 5, 1, 1, 5))
                self.assertEqual(chunks[2] + chunks[4], images["vks"][2] + images["vks"][4])  # stored once
                self.assertEqual(struct.unpack_from("<I", chunks[3])[0], bone)
                placed = np.frombuffer(chunks[3], "<f4", 16, 4).reshape(4, 4)
                self.assertAlmostEqual(float(placed[0, 0]), scale, places=6)
                up = 0.01 + (doax2.FACES[code][0] / 100 if bone == 1 else 0)
                self.assertAlmostEqual(float(placed[3, 1]), up if scale == 1 else 0.125 + (up - 0.125) * scale, places=6)


class PackTests(unittest.TestCase):
    def test_accessories_are_numbered_by_kind_and_place(self):
        names = ["acc_hea_a_m"] * 2 + ["acc_ank_a_m"] * 2 + ["other"] * 2 + ["acc_hea_b_m"] * 2 + ["acc_wri_a_m", "acc_wri_b_m"]
        opened = mock.patch.object(importer.AfsReader, "open_disc",
                                   lambda source, name: importer.AfsReader(*source.open_file(name)[:1]))
        with opened:
            self.assertEqual(importer.list_accessories(FakeDisc({"itm.afs": make_afs(names)})), [
                (2000, "itm.afs", 0, "Headwear 1"), (3501, "itm.afs", 2, "Footwear 1"), (2003, "itm.afs", 6, "Headwear 2")])
            with self.assertRaisesRegex(ValueError, "more than"):
                importer.list_accessories(FakeDisc({"itm.afs": make_afs(["acc_fac_a_m"] * 2 * (importer.KIND_IDS + 1))}))
        with mock.patch.object(importer.AfsReader, "open_disc", side_effect=FileNotFoundError), \
                self.assertRaisesRegex(ValueError, "itm.afs"):
            importer.list_accessories(None)

    def test_suits_are_numbered_by_their_place_on_the_disc(self):
        pair = lambda stem: [stem, stem]
        disc = FakeDisc({
            "werone.afs": make_afs(pair("dmy_aa_a_m") + pair("vtn_sp_e_m") + pair("vks_sp_a_m")
                                   + pair("vay_sp_a_m") + pair("vco_sp_a_m") + pair("vtn_sp_e_m")),
            "wertwo.afs": make_afs(pair("vls_on_y_m") + ["vhe_on_a_m", "other"] + pair("vcr_cm_c_m")),
        })
        with mock.patch.object(importer.AfsReader, "open_disc",
                               lambda source, name: importer.AfsReader(*source.open_file(name)[:1])):
            suits = importer.list_suits(disc)
        self.assertEqual(suits, [
            (1001, "werone.afs", 2, "SP-E 1 Tina (DOAX2)"),
            (1002, "werone.afs", 4, "SP-A 1 Kasumi (DOAX2)"),
            (1003, "werone.afs", 6, "SP-A 1 Ayane (DOAX2)"),
            (1004, "werone.afs", 8, "SP-A 1 Kokoro (DOAX2)"),
            (1005, "werone.afs", 10, "SP-E 2 Tina (DOAX2)"),
            (1500, "wertwo.afs", 0, "ON-Y 1 Lisa (DOAX2)"),
            (1502, "wertwo.afs", 4, "CM-C 1 Christie (DOAX2)"),
        ])

    def test_pack_stores_equal_chunks_once(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "private" / "suits.pack"
            converted = [((1001, "", 0, "B"), {"vtn": [b"head", b"body"], "vhe": [b"head", b"hips"]}, []),
                         ((1000, "", 0, "A"), {"vtn": [b"head", b"suit"]}, ["Helena: damaged"])]
            out, err = io.StringIO(), io.StringIO()
            with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
                self.assertEqual(importer.write_pack(path, iter(converted)), 3)
            self.assertEqual(out.getvalue(), "Skipped A: Helena: damaged\n")
            self.assertIn("Kasumi", err.getvalue())
            data = path.read_bytes()
            girls, suits, chunks, refs = struct.unpack_from("<4I", data, 8)
            self.assertEqual((data[:8], girls, suits, chunks, refs), (importer.PACK_HEAD, 7, 3, 4, 6))
            self.assertEqual(struct.unpack_from("<16s2f", data, 24)[0].rstrip(b"\0"), b"kasumi")
            records = [struct.unpack_from("<2I48s2I", data, 24 + 24 * girls + 64 * i) for i in range(suits)]
            codes = list(doax2.GIRLS)
            self.assertEqual([(girl, number, name.rstrip(b"\0")) for girl, number, name, _first, _count in records],
                             [(codes.index("vhe"), 1001, b"B"), (codes.index("vtn"), 1000, b"A"), (codes.index("vtn"), 1001, b"B")])
            at = 24 + 24 * girls + 64 * suits
            numbers = struct.unpack_from(f"<{refs}I", data, at)
            places = [struct.unpack_from("<2I", data, at + 4 * refs + 8 * i) for i in range(chunks)]
            blob = data[at + 4 * refs + 8 * chunks:]
            images = [b"".join(blob[places[n][0]:sum(places[n])] for n in numbers[first:first + count])
                      for *_suit, first, count in records]
            self.assertEqual(images, [b"headhips", b"headsuit", b"headbody"])
            self.assertEqual(blob, b"headbodyhipssuit")
            with self.assertRaises(ValueError):
                importer.write_pack(path, iter([]))
            self.assertEqual(path.read_bytes(), data)
            self.assertEqual([p.name for p in path.parent.iterdir()], [path.name])

            # An error while closing/flushing the staging file removes it and keeps the existing pack.
            real_fdopen = importer.os.fdopen

            class FailingClose:
                def __init__(self, f):
                    self._f = f

                def __enter__(self):
                    return self._f

                def __exit__(self, exc_type, exc, tb):
                    self._f.close()
                    raise OSError("disk full on close")

            with mock.patch.object(importer.os, "fdopen", lambda fd, mode: FailingClose(real_fdopen(fd, mode))), \
                    contextlib.redirect_stderr(io.StringIO()):
                with self.assertRaisesRegex(OSError, "disk full"):
                    importer.write_pack(path, iter(converted))
            self.assertEqual(path.read_bytes(), data)
            self.assertEqual([p.name for p in path.parent.iterdir()], [path.name])

    def test_image_chunks_refuses_a_suit_made_for_another_body(self):
        body = mock.Mock(textures=[b"t0", b"t1"], parts=[b"b0"], hand_offsets=[])
        suit = mock.Mock(first_texture=2, first_part=1, textures=[b"s0"], parts=[b"p0"], physics=b"moves")
        with mock.patch.object(doax2, "header", return_value=b"head"):
            self.assertEqual(doax2.image_chunks(body, suit, {}),
                             [b"head", b"t0", b"t1", b"s0", b"b0", b"p0", bytes(8 + 2 * 68 + 4), b"moves"])
        for textures, parts in ((1, 1), (2, 0)):
            suit.first_texture, suit.first_part = textures, parts
            with self.assertRaisesRegex(ValueError, "does not follow its body"):
                doax2.image_chunks(body, suit, {})

    def test_suits_reject_archive_overflow(self):
        names = ["vtn_sp_e_m", "vtn_sp_e_m"] * (importer.ARCHIVE_IDS + 1)
        disc = FakeDisc({"werone.afs": make_afs(names), "wertwo.afs": make_afs(["vtn_sp_e_m", "vtn_sp_e_m"])})
        with mock.patch.object(importer.AfsReader, "open_disc",
                               lambda source, name: importer.AfsReader(*source.open_file(name)[:1])):
            with self.assertRaisesRegex(ValueError, "more than"):
                importer.list_suits(disc)

    def test_a_running_game_keeps_its_pack(self):
        with mock.patch.object(importer, "refuse_if_running", return_value=True), \
                mock.patch.object(importer, "import_doax2") as run:
            self.assertEqual(importer.main(["disc.iso"]), importer.RUNNING_EXIT)
        run.assert_not_called()

    def test_missing_hand_morph_or_broken_pool_exits_cleanly_without_replacing_pack(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            disc = root / "doax2"
            disc.mkdir()
            (disc / "chr.afs").write_bytes(make_afs(["other.bin"]))
            (disc / "werone.afs").write_bytes(make_afs(["vtn_sp_e_m", "vtn_sp_e_m"]))
            (disc / "wertwo.afs").write_bytes(make_afs(["vls_on_y_m", "vls_on_y_m"]))
            pack = root / "doax2-suits.pack"
            pack.write_bytes(b"existing-pack")
            out, err = io.StringIO(), io.StringIO()
            with mock.patch.object(importer, "refuse_if_running", return_value=False), \
                    contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
                code = importer.main([str(disc), "--out", str(pack), "--jobs", "1"])
            self.assertEqual(code, 1)
            self.assertIn("hand_vacance.bin", err.getvalue())
            self.assertEqual(pack.read_bytes(), b"existing-pack")

            err = io.StringIO()
            with mock.patch.object(importer, "refuse_if_running", return_value=False), \
                    mock.patch.object(importer, "import_doax2", side_effect=importer.BrokenProcessPool("worker died")), \
                    contextlib.redirect_stderr(err):
                self.assertEqual(importer.main([str(disc), "--out", str(pack)]), 1)
            self.assertIn("worker died", err.getvalue())
            self.assertEqual(pack.read_bytes(), b"existing-pack")

    def test_standalone_publish_discards_staging_when_game_starts_mid_conversion(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            pack = root / "private" / importer.PACK_NAME
            pack.parent.mkdir(parents=True)
            pack.write_bytes(b"old-pack")
            converted = [((1000, "", 0, "A"), {"vtn": [b"head", b"suit"]}, [])]

            @contextlib.contextmanager
            def started_guard(_root):
                yield False

            err = io.StringIO()
            with mock.patch.object(importer, "ROOT", root), \
                    mock.patch.object(importer, "refuse_if_running", return_value=False), \
                    mock.patch.object(importer, "costume_publish_guard", started_guard), \
                    mock.patch.object(importer, "import_doax2",
                                      lambda _src, out, _jobs, accessories_out, guard_root=None: importer.write_pack(
                                          out, iter(converted), guard_root=guard_root) and 0), \
                    contextlib.redirect_stderr(err):
                code = importer.main(["disc.iso", "--out", str(pack)])
            self.assertEqual(code, importer.RUNNING_EXIT)
            self.assertEqual(pack.read_bytes(), b"old-pack")
            self.assertEqual([p.name for p in pack.parent.iterdir()], [pack.name])

    def test_one_file_cannot_hold_both_packs(self):
        err = io.StringIO()
        with mock.patch.object(importer, "refuse_if_running", return_value=False), contextlib.redirect_stderr(err):
            self.assertEqual(importer.main(["disc.iso", "--out", f"private/../{importer.ACCESSORY_PACK_NAME}",
                                            "--accessories-out", importer.ACCESSORY_PACK_NAME]), 1)
        self.assertIn("different output files", err.getvalue())


if __name__ == "__main__":
    unittest.main()
