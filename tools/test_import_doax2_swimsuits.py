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


def make_cat(lists, padding=0, tail=(0, 0)):
    """A CAT whose lists maps a body shape to its words, before the -1 end."""
    data, table = b"", [0] * 5
    for shape, words in lists.items():
        table[shape] = 24 + len(data)
        data += struct.pack(f">{len(words) + 1}i", *words, -1)
    return b"CAT\0" + bytes(20) + data + b"\xff" * padding + struct.pack(">7I", *table, *tail) + bytes(16)


def make_afs(names):
    """An AFS of empty entries."""
    count, first = len(names), 2048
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
        lists = {1: [0, 5, doax2.SPLIT_FOOT, 5, 9, 2, 7], 3: [0, 6]}
        want = {1: [(0, 5, None), (5, 9, doax2.SPLIT_FOOT), (2, 7, None)], 3: [(0, 6, None)]}
        for padding in (0, 8):  # some discs' lists are aligned
            self.assertEqual(doax2.draw_lists(make_cat(lists, padding)), want)
        # Empty shape lists are omitted, and trailing 0xFFFFFFFF padding after the 5-shape table is ignored.
        self.assertEqual(doax2.draw_lists(make_cat({0: [0, 5], 1: []}, tail=(0, 0xFFFFFFFF))), {0: [(0, 5, None)]})
        for data in (b"XXX\0" + bytes(64), b"CAT\0" + bytes(64)):
            with self.assertRaises(ValueError):
                doax2.draw_lists(data)

    def test_triangle_strips_keep_their_winding_across_restarts(self):
        strip = np.array([0, 1, 2, 3, 0xFFFF, 4, 5, 6, 6, 7], np.int64)
        self.assertEqual(doax2._triangles(strip).tolist(), [0, 1, 2, 2, 1, 3, 4, 5, 6])

    def test_packed_normals(self):
        words = np.array([1023, 1023 << 11, 511 << 22, 0x401], ">u4")
        np.testing.assert_allclose(doax2._hend3n(words), [[1, 0, 0], [0, 1, 0], [0, 0, 1], [-1, 0, 0]], atol=1e-6)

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

    def test_all_seven_doa2u_fighters_and_all_nine_doax2_owners_are_included(self):
        self.assertEqual({girl[0] for girl in doax2.GIRLS.values()},
                         {"kasumi", "ayane", "tina", "helena", "leifang", "hitomi", "christie"})
        self.assertEqual(set(doax2.OWNERS), {"vks", "vay", "vtn", "vhe", "vle", "vht", "vcr", "vls", "vco"})
        with mock.patch.object(doax2, "Xpr"), mock.patch.object(doax2, "Model", return_value=mock.Mock(parts=[b"p"])) as model:
            self.assertIsNone(doax2.suit(b"", make_cat({1: [0, 5, 2, 6]}), 3, {}, 0))
            self.assertIsNotNone(doax2.suit(b"", make_cat({3: [0, 5, 2, 6]}), 3, {}, 0))
            model.return_value.parts = []
            self.assertIsNone(doax2.suit(b"", make_cat({3: [0, 5, 2, 6]}), 3, {}, 0))

    def test_a_forearm_follows_only_its_bone_and_an_upper_arm_its_half_twist_bone(self):
        rest = {node: np.array([x, 0, 0], np.float32) for node, x in ((11, 0.25), (12, 0.5), (18, 0.0))}
        for own_bone, obj, palette, want in ((4, 11, (12, 18, 11), [4]), (4, 11, (11, 18), [4, 30]), (8, 18, (18,), [30])):
            data = bytearray(512)
            struct.pack_into(">3I", data, 0x34, obj, 0, len(palette) if len(palette) > 1 else 0)
            struct.pack_into(f">{len(palette)}h", data, 0x90, *palette)
            struct.pack_into(">9I", data, 256, 0, 0, 0, 0, 0, 3, 1, 64, 0)  # a material: stages at 64, colours at 0
            struct.pack_into(">3H", data, 400, 0, 1, 2)
            model = doax2.Model.__new__(doax2.Model)
            model.xpr, model.cloth, model.hands, model.parts = mock.Mock(d=bytes(data)), False, {}, []
            model.xpr.of.return_value = [None]
            model.geometry, model.info = mock.Mock(offs={obj: 0}), mock.Mock(offs={obj: 0})
            model.vertex_buffers, model.index_buffers = [(0, 512)], [(400, 6)]
            model.rest, model.skeleton = rest, {4: rest[11], 5: rest[12], 8: rest[18]}
            model._texture = lambda number: 0
            rows = np.arange(4 * (8 + len(want) - 1), dtype=np.float32).reshape(4, -1)
            with mock.patch.object(doax2, "Chunk", return_value=mock.Mock(offs=[256])), \
                    mock.patch.object(doax2, "decls", return_value=[(0, 0, 4, 0, 32, [])]), \
                    mock.patch.object(doax2, "_vertices", return_value=rows) as vertices:
                model._object(own_bone, obj)
            self.assertEqual(vertices.call_args.args[-1], len(palette) == 3)
            count, = struct.unpack_from("<I", model.parts[0], 28)
            self.assertEqual([struct.unpack_from("<I", model.parts[0], 32 + 68 * i)[0] for i in range(count)], want)


class PackTests(unittest.TestCase):
    def test_suits_are_numbered_by_their_place_on_the_disc(self):
        pair = lambda stem: [stem, stem]
        disc = FakeDisc({
            "werone.afs": make_afs(pair("dmy_aa_a_m") + pair("vtn_sp_e_m") + pair("vks_sp_a_m") + pair("vay_sp_a_m")
                                   + pair("vco_sp_a_m") + pair("vtn_sp_e_m")),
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
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                self.assertEqual(importer.write_pack(path, iter(converted)), 3)
            self.assertEqual(out.getvalue(), "Skipped A: Helena: damaged\n")
            data = path.read_bytes()
            girls, suits, chunks, refs = struct.unpack_from("<4I", data, 8)
            self.assertEqual((data[:8], girls, suits, chunks, refs), (importer.PACK_HEAD, 7, 3, 4, 6))
            self.assertEqual(struct.unpack_from("<16s2f", data, 24)[0].rstrip(b"\0"), b"kasumi")
            records = [struct.unpack_from("<2I48s2I", data, 24 + 24 * girls + 64 * i) for i in range(suits)]
            self.assertEqual([(girl, number, name.rstrip(b"\0")) for girl, number, name, _first, _count in records],
                             [(2, 1000, b"A"), (2, 1001, b"B"), (3, 1001, b"B")])
            at = 24 + 24 * girls + 64 * suits
            numbers = struct.unpack_from(f"<{refs}I", data, at)
            places = [struct.unpack_from("<2I", data, at + 4 * refs + 8 * i) for i in range(chunks)]
            blob = data[at + 4 * refs + 8 * chunks:]
            images = [b"".join(blob[places[n][0]:sum(places[n])] for n in numbers[first:first + count])
                      for *_suit, first, count in records]
            self.assertEqual(images, [b"headsuit", b"headbody", b"headhips"])
            self.assertEqual(blob, b"headbodyhipssuit")
            with self.assertRaises(ValueError):
                importer.write_pack(path, iter([]))
            self.assertEqual(path.read_bytes(), data)
            self.assertEqual([p.name for p in path.parent.iterdir()], [path.name])

    def test_a_running_game_keeps_its_pack(self):
        with mock.patch.object(importer, "refuse_if_running", return_value=True), \
                mock.patch.object(importer, "import_doax2") as run:
            self.assertEqual(importer.main(["disc.iso"]), importer.RUNNING_EXIT)
        run.assert_not_called()


if __name__ == "__main__":
    unittest.main()
