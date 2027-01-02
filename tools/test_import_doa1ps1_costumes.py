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

import costume_doa1_physics as physics
import costume_doa1ps1 as ps1
import costume_format
import import_doa1_costumes
import import_doa1ps1_costumes as importer

np = costume_format.np
KASUMI = 5


def disc_image(files):
    """A MODE2/2352 track holding `files` in the root directory of an ISO 9660 volume."""
    sectors = {}

    def store(lba, data):
        for i in range(0, max(len(data), 1), 2048):
            sectors[lba + i // 2048] = data[i:i + 2048].ljust(2048, b"\0")

    directory, lba = b"", 20
    for name, data in files.items():
        name = name.encode() + b";1"
        record = struct.pack("<BxI4xI4x14xB", 33 + len(name), lba, len(data), len(name)) + name
        directory += record
        store(lba, data)
        lba += -(-len(data) // 2048) + 1
    volume = bytearray(2048)
    volume[1:6] = b"CD001"
    struct.pack_into("<I4xI", volume, 158, 18, 2048)
    store(16, bytes(volume))
    store(18, directory)
    return b"".join(b"\xEE" * 24 + sectors.get(i, bytes(2048)) + b"\xEE" * 280 for i in range(lba))


def tim(depth, colours, image, palette_at, image_at):
    """A TIM image: `colours` 16-bit values and rows of 16-bit words."""
    palette = struct.pack(f"<{len(colours)}H", *colours)
    words = np.array(image, "<u2")
    height, width = words.shape
    return (struct.pack("<2I", 0x10, 8 | depth)
            + struct.pack("<I4H", 12 + len(palette), *palette_at, len(colours), 1) + palette
            + struct.pack("<I4H", 12 + words.nbytes, *image_at, width, height) + words.tobytes())


class DiscTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.folder = Path(temp.name)
        self.pack = bytes(range(256)) * 20  # spans three sectors
        self.files = {"SYSTEM.CNF": b"BOOT = cdrom:\\SLUS_006.06;1\r\n", ps1.PACK_NAME: self.pack}

    def write(self, files, name="Game (Track 01).bin"):
        path = self.folder / name
        path.write_bytes(disc_image(files))
        return path

    def read(self, path):
        with mock.patch.object(ps1, "PACK_SHA256", hashlib.sha256(self.pack).hexdigest()):
            return ps1.read_pack(path)

    def test_reads_the_pack_through_the_cue_or_the_track(self):
        track = self.write(self.files)
        cue = self.folder / "Game.cue"
        cue.write_text('file "Game (Track 01).bin" BINARY\n  TRACK 01 MODE2/2352\n'
                       'FILE "Game (Track 02).bin" BINARY\n  TRACK 02 AUDIO\n', encoding="utf-8-sig")
        self.assertEqual(self.read(track), self.pack)
        self.assertEqual(self.read(cue), self.pack)

    def test_refuses_a_cue_without_its_track(self):
        cue = self.folder / "Game.cue"
        cue.write_text('FILE "gone.bin" BINARY\n')
        with self.assertRaisesRegex(FileNotFoundError, "gone.bin"):
            self.read(cue)
        cue.write_text("REM nothing\n")
        with self.assertRaisesRegex(ValueError, "names no track"):
            self.read(cue)

    def test_refuses_another_disc(self):
        other = {**self.files, "SYSTEM.CNF": b"BOOT = cdrom:\\SLES_000.00;1\r\n"}
        for path in (self.write(other, "other.bin"),
                     self.write({"SYSTEM.CNF": self.files["SYSTEM.CNF"]}, "nopack.bin")):
            with self.assertRaisesRegex(ValueError, "not Dead or Alive for PlayStation"):
                self.read(path)
        for size in (0, 100, 2352 * 40):
            path = self.folder / "junk.bin"
            path.write_bytes(b"\x01" * size)
            with self.assertRaisesRegex(ValueError, "choose the .cue file or the Track 01"):
                self.read(path)

    def test_refuses_a_damaged_pack(self):
        track = self.write({**self.files, ps1.PACK_NAME: self.pack[:-1] + b"\0"})
        with self.assertRaisesRegex(ValueError, "damaged or modified"):
            self.read(track)
        track.write_bytes(disc_image(self.files)[:2352 * 23])
        with self.assertRaises(ValueError):
            self.read(track)

    def test_pack_entries_are_found_by_disc_time(self):
        pack = bytearray(2048 * 80)
        struct.pack_into("<I3B", pack, 8, 5, 0x00, 0x01, 0x02)  # one second and two frames
        pack[2048 * 79:2048 * 79 + 5] = b"entry"
        self.assertEqual(ps1.pack_entry(bytes(pack), 1), b"entry")
        struct.pack_into("<I", pack, 8, 4096)
        with self.assertRaisesRegex(ValueError, "past the data pack"):
            ps1.pack_entry(bytes(pack), 1)
        with self.assertRaises(ValueError):
            ps1.pack_entry(bytes(pack), ps1.PACK_ENTRIES)

    def test_main_reports_a_wrong_disc_and_writes_nothing(self):
        track = self.write({"README.TXT": b"hello"})
        mods = self.folder / "mods"
        with contextlib.redirect_stderr(io.StringIO()) as errors:
            self.assertEqual(importer.main([str(track), "--disc", str(self.folder), "--out", str(mods)]), 1)
        self.assertIn("SLUS-00606", errors.getvalue())
        self.assertFalse(mods.exists())


@unittest.skipIf(np is None, "numpy not installed")
class TextureTests(unittest.TestCase):
    def test_decodes_both_depths(self):
        red, blue, clear_white = 31, 31 << 10, 0xFFFF
        small = tim(0, [0, red, blue, clear_white] + [0] * 12, [[0x3210]], (0, 500), (640, 0))
        large = tim(1, [0, red] + [0] * 254, [[0x0100], [0x0001]], (0, 501), (704, 0))
        video, tims = ps1.load_tims(small + large + bytes(8), 0)
        self.assertEqual([(t.x, t.width, t.height, t.depth) for t in tims], [(640, 1, 1, 0), (704, 1, 2, 1)])
        self.assertEqual(ps1.tim_texels(video, tims[0], (0, 500)).tolist(),
                         [[[0, 0, 0, 0], [255, 0, 0, 255], [0, 0, 255, 255], [255, 255, 255, 255]]])
        self.assertEqual(ps1.tim_texels(video, tims[0], (0, 500), 0)[0, :, 3].tolist(), [0, 255, 255, 128])
        self.assertEqual(ps1.tim_texels(video, tims[1], (0, 501))[:, :, 0].tolist(), [[0, 255], [255, 0]])

    def test_added_texels_cover_by_their_brightness(self):
        grey = 0x8000 | 15 | 15 << 5 | 15 << 10
        video, tims = ps1.load_tims(tim(0, [0, grey] + [0] * 14, [[0x0001]], (0, 500), (640, 0)), 0)
        self.assertEqual(ps1.tim_texels(video, tims[0], (0, 500), ps1.ADDED)[0, 0].tolist(), [255, 255, 255, 123])

    def test_face_parts_follow_the_costumes_scripts(self):
        base = ps1.FACE_CODE_BASE
        pack = bytearray(200)
        struct.pack_into("<I", pack, 4 * ps1.FACE_TABLE, base + 100)
        struct.pack_into("<3I", pack, 100, base + 112, 0, base + 130)         # parts, talking, faces
        pack[112:130] = bytes((4, 40, 40, 32, 0, 32, 20, 80, 8, 16, 40, 16, 20, 80, 8, 16, 40, 32))
        struct.pack_into("<2I", pack, 130, 0, base + 138)                     # costume 1
        struct.pack_into("<3I", pack, 138, base + 150, base + 153, base + 156)
        pack[150:159] = bytes((9, 255, 255, 9, 0, 1, 9, 255, 2))
        with mock.patch.object(ps1, "pack_entry", lambda _pack, _index: bytes(pack)):
            self.assertEqual(ps1.face_parts(b"", "kas01"), {
                "shut": (708, 40, 40, 32, 832, 32),
                "parted": (724, 80, 8, 16, 872, 16),
                "open": (724, 80, 8, 16, 872, 32)})

    def test_refuses_a_texture_outside_video_memory(self):
        with self.assertRaisesRegex(ValueError, "bad texture block"):
            ps1.load_tims(tim(0, [0] * 16, [[0, 0]], (0, 500), (1023, 0)), 0)
        with self.assertRaisesRegex(ValueError, "unsupported texture type"):
            ps1.load_tims(struct.pack("<2I", 0x10, 2), 0)

    def test_atlas_cells_stay_apart(self):
        sizes = [(64, 64), (256, 128), (64, 128), (32, 16), (128, 128)]
        width, height, places = ps1.pack_atlas(sizes)
        used = np.zeros((height, width), int)
        for (w, h), (x, y) in zip(sizes, places):
            self.assertTrue(x >= ps1.GUTTER and y >= ps1.GUTTER)
            self.assertTrue(x + w + ps1.GUTTER <= width and y + h + ps1.GUTTER <= height)
            used[y - ps1.GUTTER:y + h + ps1.GUTTER, x - ps1.GUTTER:x + w + ps1.GUTTER] += 1
        self.assertEqual(used.max(), 1)
        with self.assertRaisesRegex(ValueError, "do not fit"):
            ps1.pack_atlas([(1024, 512)])


@unittest.skipIf(np is None, "numpy not installed")
class ModelTests(unittest.TestCase):
    def model(self, kind=0x8018):
        """One object: a group of one flat triangle, see-through, on a 16-colour page at x = 640."""
        packet = bytearray(32)
        packet[7] = 0x26
        for corner, uv in enumerate(((1, 2), (3, 4), (5, 6))):
            packet[12 + 8 * corner:14 + 8 * corner] = bytes(uv)
        struct.pack_into("<H", packet, 14, 500 << 6 | 2)       # palette at (32, 500)
        struct.pack_into("<H", packet, 22, 1 << 5 | 10)        # additive, column 10
        group = struct.pack("<2H", 1, kind) + packet * 2 + struct.pack("<3I", 0, 8, 16)
        group += struct.pack("<4h", 0, -4096, 0, 0)
        points = struct.pack("<12h", 0, 0, 0, 0, 1000, 0, 0, 0, 0, 500, -250, 0)
        table = struct.pack("<2I", 1, 24)
        return struct.pack("<4I", 0x42, 0, 24 + len(group), 1) + table + group + points

    def test_reads_a_triangle(self):
        points, ((polygon,),) = ps1.read_objects(b"pad!" + self.model(), 4)
        np.testing.assert_allclose(points, [[0, 0, 0], [1, 0, 0], [0, -0.5, 0.25]])
        self.assertEqual((polygon.vertices, polygon.uv), ((0, 1, 2), [(1, 2), (3, 4), (5, 6)]))
        self.assertEqual((polygon.palette, polygon.blend), ((32, 500), ps1.ADDED))
        np.testing.assert_allclose(polygon.normals, [[0, 1, 0]] * 3)

    def test_refuses_unknown_data(self):
        with self.assertRaisesRegex(ValueError, "no PMD model"):
            ps1.read_objects(bytes(64), 0)
        with self.assertRaisesRegex(ValueError, "unknown primitive type 0x1234"):
            ps1.read_objects(self.model(0x1234), 0)

    def test_a_polygon_finds_the_texture_it_samples(self):
        _points, ((polygon,),) = ps1.read_objects(self.model(), 0)
        tims = [ps1.Tim(640, 0, 4, 16, 1, (0, 0)), ps1.Tim(704, 0, 4, 16, 0, (0, 0)), ps1.Tim(640, 0, 1, 16, 0, (0, 0))]
        found, uv = ps1._find_tim(tims, polygon)
        self.assertEqual((found, uv.tolist()), (2, [[1, 2], [3, 4], [3, 6]]))  # held inside a 4 texel wide texture
        with self.assertRaisesRegex(ValueError, "samples no texture"):
            ps1._find_tim(tims[:2], polygon)


@unittest.skipIf(np is None, "numpy not installed")
class ChainTests(unittest.TestCase):
    def test_reads_the_rest_angles_of_a_chain(self):
        links = struct.pack("<4h", -1252, -910, -2048, -682), struct.pack("<4h", 32, 220, 99, 0)
        records = struct.pack("<4B3h", 1, 0, 31, 0, 1020, -1024, -1365) + bytes(2)
        start = 12
        table = struct.pack("<3I", start, start + len(records), start + len(records) + 8)
        (bone, kind, rest, ((position, vertex, limits, slope),)), = ps1._chain_records(
            ps1.Memory(table + records + b"".join(links), 0), 0)
        self.assertEqual((bone, kind, rest), (0, 31, [-1024, -1365]))
        np.testing.assert_allclose(position, (0.032, 0.22, -0.099))
        self.assertEqual((vertex, limits, slope), (None, (-1252, -910, -2048, -682), None))

    def wing(self, side):
        """A wing on the back, 0.18 long, that may turn 30 degrees around X."""
        limits = (-20032, -14560, *sorted((side * 10912, side * 32768)))
        return ps1.Chain(0, [ps1.Link(1, np.array([side * 0.03, 0.2, -0.1]), limits)], None, 20, 0.025,
                         np.array([0, -0.003, 0.01]), (-16384, side * 21840, 1 / 8))

    def test_wings_rest_outwards_and_not_through_the_body(self):
        for side in (1, -1):
            (rotation, _joint), = physics.rest_pose(self.wing(side))
            x, _y, z = rotation @ (0, -0.18, 0)
            self.assertGreater(side * x, 0.1)
            self.assertLess(z, 0.03)

    def test_links_spring_back_to_the_link_before(self):
        chain = self.wing(1)
        free = (-ps1.FULL_TURN * 4096, ps1.FULL_TURN * 4096) * 2
        chain.links = [ps1.Link(i, np.array([0, -0.1, 0]), free) for i in range(3)]
        down = [rotation @ (0, -1, 0) for rotation, _joint in physics.rest_pose(chain)]
        self.assertLess(down[1][1], down[0][1])  # each hangs lower than the one it follows
        self.assertLess(down[2][1], down[1][1])

    def test_a_nearly_fixed_wing_is_held_firmly(self):
        chain = self.wing(1)
        bones = [ps1.Node(0, np.zeros(3))]
        mesh = np.array([[0.0, 0, 0], [0, -0.18, 0]])
        section, _placed = physics.physics_section(
            ps1.Costume("tst00", "ps1", bones, {}, None, [chain], None), lambda _obj: mesh, {0: np.eye(3)})
        at, = physics.chain_offsets(section)
        hold = np.linalg.norm(costume_format.f32s(section, at + 0x24, 3))
        self.assertGreater(hold, 0.18)
        self.assertGreater(costume_format.f32s(section, at + 0x40, 1)[0], 0.36)
        (rotation, _joint), = physics.rest_pose(chain)
        np.testing.assert_allclose(physics.settle(section, at)[0], rotation @ (0, -0.18, 0), atol=2e-3)


def add_pair(mods, mod, char_id, stem):
    folder = Path(mods, mod, "costumes", f"{char_id:02d}")
    folder.mkdir(parents=True, exist_ok=True)
    for suffix in (".xpr", ".cat"):
        (folder / (stem + suffix)).write_bytes(b"theirs")


class LayoutTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.mods = Path(temp.name)

    def plan(self, previous=None, only=None):
        with contextlib.redirect_stdout(io.StringIO()) as output:
            plan = importer.plan_layout(importer.select(only), {}, self.mods, previous or {}, importer.MOD_NAME)
        self.assertEqual(len(set(plan.values())), len(plan))
        return plan, output.getvalue()

    def test_every_row_names_costumes_once(self):
        stems = [stem for row in importer.ROWS for stem in row]
        self.assertEqual((len(importer.ROWS), len(stems), len(set(stems))), (21, 40, 40))
        for row in importer.ROWS:
            self.assertEqual({stem[:3] for stem in row}, {row[0][:3]})
            for stem in row:
                self.assertLess(int(stem[3:]), ps1.FIGHTERS[stem[:3]][2])
        self.assertEqual(import_doa1_costumes.host_of("rai02"), "ryu")
        self.assertEqual(len(self.plan()[0]), 40)

    def test_new_costumes_follow_other_mods_and_variants_share_a_slot(self):
        add_pair(self.mods, "other", KASUMI, "06")
        plan, _output = self.plan()
        self.assertEqual([plan[s] for s in ("kas03", "kas06", "kas10", "kas11", "kas12")],
                         ["costumes/05/07", "costumes/05/08", "costumes/05/09", "costumes/05/09_1", "costumes/05/10"])
        self.assertTrue(plan["rai02"].startswith("costumes/04/"))

    def test_a_second_import_keeps_positions(self):
        first, _output = self.plan()
        for rel in first.values():
            add_pair(self.mods, importer.MOD_NAME, int(rel.split("/")[1]), rel.split("/")[2])
        add_pair(self.mods, "later", KASUMI, "20")
        self.assertEqual(self.plan(previous=first)[0], first)

    def test_a_full_fighter_is_skipped_and_the_others_continue(self):
        for slot in range(costume_format.MAX_EXTRA_SLOTS - 1):
            add_pair(self.mods, "other", KASUMI, f"{slot:02d}")
        plan, output = self.plan()
        self.assertEqual([stem for stem in plan if stem.startswith("kas")], ["kas03"])
        self.assertIn("kas06: skipped, fighter 05 has no room", output)
        self.assertIn("lei13", plan)

    def test_only_selects_whole_rows(self):
        self.assertEqual(sorted(self.plan(only=["KAS11", "tin11"])[0]), ["kas10", "kas11", "tin11"])
        with self.assertRaisesRegex(ValueError, "kas00"):  # DOA1U has this one
            importer.select(["kas00"])


@unittest.skipIf(np is None, "numpy not installed")
class ImportTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.mods = Path(temp.name, "mods")
        self.mod = self.mods / importer.MOD_NAME

    def run_import(self, convert=None, **options):
        def fake(task):
            return {stem: (b"xpr " + stem.encode(), b"cat " + stem.encode()) for stem in task[3]}

        with mock.patch.object(importer, "read_pack", lambda _source: b""), \
                mock.patch.object(importer, "_convert_host", convert or fake), \
                contextlib.redirect_stdout(io.StringIO()):
            return importer.import_costumes("disc.cue", "disc", self.mods, **options)

    def files(self):
        return {p.relative_to(self.mod).as_posix(): p.read_bytes() for p in self.mod.rglob("*") if p.is_file()}

    def test_import_publishes_pairs_and_keeps_the_players_files(self):
        only = ["aya12", "kas13", "rai02"]
        self.assertEqual(self.run_import(only=only), 0)
        files = self.files()
        stems = json.loads(files["costumes/._doa1ps1_manifest.json"])["stems"]
        self.assertEqual((sorted(stems), len(files)), (["aya12", "aya13", "kas13", "rai02"], 2 * 4 + 1))
        for stem, rel in stems.items():
            self.assertEqual(files[rel + ".xpr"], b"xpr " + stem.encode())
            self.assertEqual(files[rel + ".cat"], b"cat " + stem.encode())

        add_pair(self.mods, importer.MOD_NAME, KASUMI, "30")  # the player's own file
        self.run_import(only=only)
        self.run_import(only=["kas13"])
        self.assertEqual(self.files(), {**files, "costumes/05/30.xpr": b"theirs", "costumes/05/30.cat": b"theirs"})

    def test_a_players_lone_cat_keeps_its_slot(self):
        folder = self.mod / "costumes" / "05"
        folder.mkdir(parents=True)
        (folder / "00.cat").write_bytes(b"theirs")
        self.run_import(only=["kas13"])
        self.assertEqual((folder / "00.cat").read_bytes(), b"theirs")
        self.assertEqual(importer.installed(self.mod, importer.MANIFEST_REL, {"kas13"}), {"kas13": "costumes/05/01"})

    def test_a_failed_conversion_changes_nothing(self):
        self.run_import(only=["kas13"])
        before = self.files()

        def broken(_task):
            raise ValueError("kas03: broken")

        with self.assertRaisesRegex(ValueError, "kas03"):
            self.run_import(convert=broken)
        self.assertEqual(self.files(), before)


if __name__ == "__main__":
    unittest.main()
