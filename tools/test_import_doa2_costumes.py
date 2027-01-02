# SPDX-License-Identifier: GPL-3.0-or-later
import contextlib
import hashlib
import io
import json
from pathlib import Path
import struct
import tempfile
import unittest
from unittest import mock

import costume_doa2ps2 as ps2
import costume_format
from costume_doa3 import lnk_entries, lnk_tables, read_lists, read_material_overrides
import import_doa2_costumes as importer

np = costume_format.np
KASUMI = 5


def disc_image(files):
    """An ISO 9660 volume holding `files` in its root directory."""
    sectors, directory, lba = {}, b"", 20
    for name, data in files.items():
        name = name.encode() + b";1"
        directory += struct.pack("<BxI4xI4x14xB", 33 + len(name), lba, len(data), len(name)) + name
        sectors[lba] = data
        lba += -(-len(data) // 2048) + 1
    volume = bytearray(2048)
    volume[1:6] = b"CD001"
    struct.pack_into("<I4xI", volume, 158, 18, 2048)
    out = bytearray(lba * 2048)
    for at, data in {16: volume, 18: directory, **sectors}.items():
        out[at * 2048:at * 2048 + len(data)] = data
    return bytes(out)


class DiscTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.path = Path(temp.name, "game.iso")
        exe = bytearray(ps2.FILE_TABLE + 16 * 2)
        names = b"host0:dat/a/one.psp\0host0:dat/a/two.dat\0"
        exe[0x100:0x100 + len(names)] = names
        struct.pack_into("<4I", exe, ps2.FILE_TABLE, 0x100 + ps2.LOAD_BASE, 0, 0x114 + ps2.LOAD_BASE, 0)
        struct.pack_into("<4I", exe, ps2.FILE_TABLE + 16, 3, 2048, 4, 4096)
        self.files = {ps2.EXECUTABLE: bytes(exe), ps2.ARCHIVE: b"ONE".ljust(2048, b"\0") + b"TWO!".ljust(2048, b"\0")}
        for name, value in (("FILE_COUNT", 2), ("EXECUTABLE_SHA256", hashlib.sha256(exe).hexdigest())):
            patch = mock.patch.object(ps2, name, value)
            patch.start()
            self.addCleanup(patch.stop)

    def test_reads_archive_files_by_name(self):
        self.path.write_bytes(disc_image(self.files))
        with ps2.HardcoreDisc(self.path) as disc:
            self.assertEqual((disc.read("one.psp"), disc.read("two.dat")), (b"ONE", b"TWO!"))

    def test_refuses_other_discs_and_damaged_ones(self):
        other = {**self.files, ps2.EXECUTABLE: self.files[ps2.EXECUTABLE] + b"x"}
        for image, message in ((disc_image(other), "is not Dead or Alive 2: Hardcore"),
                               (disc_image({"SLPM_1": b""}), "is not Dead or Alive 2: Hardcore"),
                               (b"text", "is not Dead or Alive 2: Hardcore"),
                               (disc_image(self.files)[:-3000], "cut off")):
            self.path.write_bytes(image)
            with self.assertRaisesRegex(ValueError, message):
                ps2.HardcoreDisc(self.path)

    def test_main_reports_a_wrong_disc_and_writes_nothing(self):
        self.path.write_bytes(b"text")
        out = self.path.parent / "mods"
        with contextlib.redirect_stderr(io.StringIO()) as errors:
            self.assertEqual(importer.main([str(self.path), "--out", str(out)]), 1)
        self.assertIn("SLUS-20071", errors.getvalue())
        self.assertFalse(out.exists())


def model_file(strips, texture=0):
    """A .psp of one object. Vertices are (x, y, z, turns); each faces +z."""
    packet = b""
    for strip in strips:
        packet += struct.pack("<4I", 0x8000 | len(strip), ps2.STRIP_TAG, 0x412, 0)
        for x, y, z, turns in strip:
            raw = struct.unpack("<I", struct.pack("<f", y))[0] & ~1 | turns
            packet += struct.pack("<fI10f", x, raw, z, 1, 0, 0, 1, 1, x, y, 1, 0)
    packet = struct.pack("<4I", len(strips), 0, 0, 0) + bytes(16 + 16) + struct.pack("<4f", 255, 51, 0, 20) + packet
    block = struct.pack("<I11xB", 1 + len(packet) // 16, 0) + bytes(15) + bytes([ps2.UNPACK_V4_32]) + packet
    chunk = struct.pack("<4I4f", 0x80000000, 0, 0, 0, 0, 0, 0, 1)
    chunk += struct.pack("<iIII", texture, 0, 0x400, 1 + len(block) // 16) + block
    mesh = bytes(16) + struct.pack("<4f", 0, 0, 0, 9) + chunk + bytes(16)
    return struct.pack("<5I12x", 0x18, 32 + len(mesh), 36 + len(mesh), 1, 1) + mesh + struct.pack("<I3H6x", 32, 8, 8, 1)


@unittest.skipIf(np is None, "numpy not installed")
class ConvertTests(unittest.TestCase):
    def mesh(self, count=4):
        verts = np.zeros((count, 8), "<f4")
        verts[:, 0] = range(count)
        return ps2.Mesh(verts, {48 * i: i for i in range(count)}, (0, 0, 0, 1), [])

    def test_a_flagged_vertex_turns_the_strip(self):
        self.assertEqual(ps2._plain_strips(5, [0, 0, 0, 0]), [[5, 6, 7, 8]])
        # Vertex 7 turns: after (6, 7, 8) comes (6, 8, 9) instead of (7, 8, 9).
        self.assertEqual(ps2._plain_strips(5, [0, 0, 1, 0, 0]), [[5, 6, 7, 8], [6, 8, 9]])

    def test_reads_a_model_and_merges_repeated_vertices(self):
        a, b, c, d = (0, 0, 0, 0), (1, 0, 0, 1), (0, 1, 0, 0), (-1, 1, 0, 0)
        (mesh,), table = ps2.read_model(model_file([[a, b, c, d], [c, b, d]]))
        self.assertEqual((len(mesh.verts), len(mesh.offsets), table), (4, 7, [(8, 8, 1)]))
        points = [[tuple(mesh.verts[i, :2].tolist()) for i in strip] for strip in mesh.chunks[0].strips]
        self.assertEqual(points, [[(0, 0), (1, 0), (0, 1)], [(0, 0), (0, 1), (-1, 1)], [(0, 1), (1, 0), (-1, 1)]])
        self.assertEqual((mesh.chunks[0].specular, mesh.bound), ((255, 51, 0, 20), (0, 0, 0, 9)))

    def test_writes_a_model_the_doa3_importer_reads(self):
        meshes, _table = ps2.read_model(model_file([[(0, 0, 0, 0), (1, 0, 0, 0), (0, 1, 0, 0)]]))
        image = np.arange(8 * 8 * 4, dtype="u1").reshape(8, 8, 4)
        xpr = ps2.build_xpr(meshes, [image])
        resources, _mdl, _size, (obj,) = costume_format.parse_xpr(xpr)
        self.assertTrue(obj.compact)
        count, at, indices, index_at = obj.slots[0]
        np.testing.assert_array_equal(np.frombuffer(xpr, "<f4", 8 * count, at).reshape(-1, 8), meshes[0].verts)
        self.assertEqual((indices, obj.mats[0].strips), (3, [(6, 0, 1, 2)]))
        np.testing.assert_allclose(obj.mats[0].colors[8:11], (1, 0.2, 0))
        texture = next(p for kind, p, _s in resources if kind == 4)
        texels = costume_format.u32(xpr, 8) + costume_format.u32(xpr, texture + 4)
        # Swizzled BGRA: the second texel is x=1, the third y=1.
        self.assertEqual([xpr[texels + 4 * i:texels + 4 * i + 4] for i in (1, 2)],
                         [bytes(image[0, 1][[2, 1, 0, 3]]), bytes(image[1, 0][[2, 1, 0, 3]])])

    def test_shapes_keep_their_points_and_hands_their_poses(self):
        rows = [np.array([[k, 2, 3], [4, 5, 6]], "<i2") for k in range(3)]
        section = ps2._shape_section({ps2.LEFT_HAND: ([[0, 2], [1]], rows)}, "kas")
        cat = struct.pack("<5I", 1, 20, 20, 20, 20) + section
        (groups, moves), = lnk_entries(cat).values()
        self.assertEqual([g.tolist() for g in groups], [[0, 2], [1]])
        self.assertEqual([m[0, 0] for m in moves], [0, 1, 2])
        _eyes, _mouth, left, right = lnk_tables(cat)
        self.assertEqual((left[11], right[11]), ([10, 11, 12], [11, 12, 13]))

    def test_lists_and_colours_survive_the_cat(self):
        joints = struct.pack("<2I", 8, 0) + struct.pack("<2I4B4x", 0x18 + 0, 0x18, 0, 1, 0, 0) + struct.pack("<2I", 0, 0)
        dat = struct.pack("<2I8x", 16, 16 + len(joints)) + joints + struct.pack("<2I", ps2.END, 0)
        colour = (3, 0, 1, 0, (*[0.5] * 16, 20.0))
        cat = ps2.build_cat(dat, {}, [self.mesh()], {ps2.BODY: [0, 1], ps2.SHADOW: [2]}, [colour], "kas")
        self.assertEqual(read_lists(cat), {0xFE: [0, 1], 0xF8: [2]})
        self.assertEqual(read_material_overrides(cat), [colour])

    def test_joints_name_vertices_and_end_lists_as_doa3_does(self):
        floats, index = 0x20, 0x20 + 16 * 12
        # Weight 16 with one list naming vertex 2 twice, then the end.
        block = struct.pack("<7I", 16, 96, 144, 0, 0, 0, 0)
        mesh = self.mesh()
        mesh.offsets[144] = 2
        joints = struct.pack("<2I", 16, 0) + bytes(8) + struct.pack("<2I4Bf", index, floats, 0, 1, 0, 0, 1) + bytes(192) + block
        section = ps2._joint_section(struct.pack("<2I", 8, 0) + joints, [mesh])
        cat = struct.pack("<5I", 1, 20, 20, 20, 20) + section
        (_r, first, last, *owner), = costume_format.read_joints(cat)
        self.assertEqual((last - first, owner), (192, [0, 1, 0]))
        self.assertEqual(struct.unpack_from("<5I", cat, last), (16, 64, 0xFFFFFFFF, 0xFFFFFFFF, 0))

    def physics(self, records):
        """(converted section, [(kind, offset)]) of [(kind, function of the record's offset)]."""
        out = bytearray(8 * len(records) + 8)
        for i, (kind, build) in enumerate(records):
            struct.pack_into("<2I", out, 8 * i, kind, len(out))
            out += build(len(out))
        struct.pack_into("<I", out, 8 * len(records), ps2.END)
        section, entries, at = ps2.convert_physics(bytes(out), [self.mesh()]), [], 0
        while costume_format.u32(section, at) != ps2.END:
            entries.append(struct.unpack_from("<2I", section, at))
            at += 8
        return section, entries

    def test_chains_bend_the_same_points(self):
        def chain(at):
            ids, points, order, balls = at + 0x70, at + 0x80, at + 0xB0, at + 0xC0
            record = struct.pack("<4B4f12x", 1, 1, 0, 1, 0.1, 0.2, 0.3, 0.4)
            record += struct.pack("<8f4f", 1, 2, 3, 0, 4, 5, 6, 0, 7, 8, 9, 10)
            record += struct.pack("<8I", 0, balls, ids, points, order, 0, 0, 0)
            record += struct.pack("<2H12x", 0xFFFE, 0) + struct.pack("<12f", *[0.5] * 8, *[999.0] * 4)
            return record + struct.pack("<4I", 48 | 1, 96, 144, 0) + struct.pack("<4B6f4B", 1, 2, 0, 0, *range(6), 0, 255, 0, 0)

        section, ((kind, at), (again, same)) = self.physics([(ps2.CHAIN, chain), (ps2.ALTERNATE, chain)])
        self.assertEqual((kind, again, same), (ps2.CHAIN, ps2.ALTERNATE, at))  # equal records share one copy
        np.testing.assert_allclose(struct.unpack_from("<16f", section, at + 4),
                                   (0.1, 0.2, 0.3, 0.4, 1, 2, 3, 0, 4, 5, 6, 0, 7, 8, 9, 10), rtol=1e-6)
        balls, ids, points, order = struct.unpack_from("<4I", section, at + 0x48)
        self.assertEqual(struct.unpack_from("<2H", section, ids), (0xFFFE, 0))
        self.assertEqual(section[balls + 28:balls + 32], bytes((0, 255, 0, 0)))
        self.assertEqual(struct.unpack_from("<9f", section, points)[8], 999)
        self.assertEqual(struct.unpack_from("<3I", section, order), (32 | 1, 64, 96))

    def test_grids_keep_their_strands(self):
        def grid(at):
            record = struct.pack("<8B10f", 1, 2, 0, 0, 2, 1, 255, 0x50, *range(10)) + bytes(0xE0 - 0x30)
            record += struct.pack("<8I", at + 0x100, at + 0x120, 0, 0, 0, 0, 0, 0)
            return record + struct.pack("<8f", *range(8)) + struct.pack("<2I", 48, 144)

        section, ((_kind, at),) = self.physics([(ps2.GRID, grid)])
        self.assertEqual(struct.unpack_from("<8BI", section, at), (1, 1, 2, 0, 0, 2, 1, 255, ps2.ALWAYS_PULL))
        roots, order = struct.unpack_from("<2I", section, at + 0x40)
        self.assertEqual(struct.unpack_from("<8f", section, roots), tuple(range(8)))
        self.assertEqual(struct.unpack_from("<2I", section, order), (32, 96))

    def test_the_neck_is_not_stretched_to_the_host(self):
        convert = mock.Mock(return_value=(b"", b""))
        with mock.patch.multiple(ps2, read_draw_lists=mock.Mock(return_value=({ps2.BODY: []}, [])),
                                 read_model=mock.Mock(return_value=([], [])), read_textures=mock.Mock(),
                                 read_shapes=mock.Mock(), build_cat=mock.Mock(), build_xpr=mock.Mock(),
                                 _seat_hidden_eyes=mock.Mock(), convert_doa3_pair=convert):
            ps2.convert_hardcore_costume(mock.Mock(), "kas10", b"", b"", {0: "waist", 1: "neck", 8: "shoulder"})
        self.assertEqual(convert.call_args.kwargs["stock_offsets"], {0: "waist", 8: "shoulder"})

    def test_fixed_items_become_accessories(self):
        def item(_at, loose=0):
            return struct.pack("<2B2xI46xH", 0, 1, loose, 13)

        section, ((kind, at),) = self.physics([(ps2.ITEM, item)])
        self.assertEqual((kind, struct.unpack_from("<H2B", section, at)), (ps2.ACCESSORY, (13, 2, 1)))
        with self.assertRaisesRegex(ValueError, "fall off"):
            self.physics([(ps2.ITEM, lambda at: item(at, 1))])


class ImportTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.mods = Path(temp.name, "mods")

    def run_import(self, **options):
        def fake(task):
            return {stem: (b"xpr " + stem.encode(), b"cat " + stem.encode()) for stem in task[3]}

        with mock.patch.object(importer, "HardcoreDisc", lambda _path: contextlib.nullcontext()), \
                mock.patch.object(importer, "_convert_host", fake), \
                mock.patch.object(importer, "require_numpy"), \
                contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(importer.import_costumes("disc.iso", "disc", self.mods, **options), 0)
        mod = self.mods / importer.MOD_NAME
        return {p.relative_to(mod).as_posix(): p.read_bytes() for p in mod.rglob("*") if p.is_file()}

    def test_every_costume_is_known(self):
        self.assertEqual(sorted(stem for row in importer.ROWS for stem in row), sorted(ps2.COSTUMES))

    def test_import_follows_other_mods_and_repeats_in_place(self):
        other = self.mods / "other" / "costumes" / f"{KASUMI:02d}"
        other.mkdir(parents=True)
        for suffix in (".xpr", ".cat"):
            (other / f"03{suffix}").write_bytes(b"theirs")
        files = self.run_import()
        stems = json.loads(files["costumes/._doa2hc_manifest.json"])["stems"]
        self.assertEqual((stems["kas06"], stems["kas13"], stems["kas09"]),
                         ("costumes/05/04", "costumes/05/04_1", "costumes/05/05"))
        self.assertEqual(len(files), 2 * 9 + 1)
        self.assertEqual(files["costumes/05/04_1.xpr"], b"xpr kas13")
        self.assertEqual(self.run_import(), files)
        self.assertEqual(self.run_import(only=["lei05"]), files)

    def test_a_damaged_costume_names_the_disc(self):
        with mock.patch.multiple(importer, load_stock_host_data=mock.Mock(return_value=({"kas": b""}, {"kas": {}})),
                                 AfsReader=mock.MagicMock(), decrypt_doa2u=mock.Mock(), HardcoreDisc=mock.MagicMock(),
                                 resolve_disc_file=mock.Mock(),
                                 convert_hardcore_costume=mock.Mock(side_effect=KeyError(192))):
            with self.assertRaisesRegex(ValueError, "kas06: 192; disc.iso may be damaged"):
                importer._convert_host((Path("disc"), "disc.iso", "kas", ["kas06"]))

    def test_unknown_costumes_are_refused(self):
        with self.assertRaisesRegex(ValueError, "kas00"):
            importer.select(["kas00"])


if __name__ == "__main__":
    unittest.main()
