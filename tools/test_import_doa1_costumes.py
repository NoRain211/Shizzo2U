# SPDX-License-Identifier: GPL-3.0-or-later
import contextlib
import hashlib
import io
import json
import shutil
from pathlib import Path
import struct
import tempfile
import unittest
from unittest import mock

import costume_doa1
import costume_doa1_exe
import costume_doa1_physics
import costume_format
import import_doa1_costumes as importer

np = costume_format.np
KASUMI, HAYABUSA = 5, 4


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

    def plan(self, previous=None, only=None, include_duplicates=False):
        rows, stock = importer.select(only, include_duplicates)
        with contextlib.redirect_stdout(io.StringIO()) as output:
            plan = importer.plan_layout(rows, stock, self.mods, previous or {})
        self.assertEqual(len(set(plan.values())), len(plan))
        return plan, output.getvalue()

    def test_every_costume_has_exactly_one_place(self):
        stems = [stem for row in importer.ROWS for stem in row]
        stems += [*importer.STOCK_VARIANTS, *importer.STOCK_DUPLICATES]
        counted = {f"{code}{n:02d}" for code, (_id, count) in costume_doa1_exe.DOA1_FIGHTERS.items()
                   for n in range(count)}
        self.assertEqual(sorted(stems), sorted(counted))
        for stem, group in {**importer.STOCK_VARIANTS, **importer.STOCK_DUPLICATES}.items():
            self.assertLess(group, costume_format.FIGHTERS[importer.host_of(stem)][1])
        self.assertEqual(len(self.plan()[0]), 35)
        self.assertEqual(len(self.plan(include_duplicates=True)[0]), 53)

    def test_new_costumes_follow_other_mods(self):
        add_pair(self.mods, "other", KASUMI, "06")
        add_pair(self.mods, "other", 0, "s02_0")
        plan, _output = self.plan()
        self.assertEqual(plan["kas00"], "costumes/05/07")
        self.assertEqual(plan["kas01"], "costumes/05/07_1")
        self.assertEqual(plan["rai00"], "costumes/04/02")  # Raidou, on Hayabusa
        self.assertEqual(plan["zac04"], "costumes/00/s02_1")

    def test_a_second_import_keeps_positions(self):
        first, _output = self.plan()
        for rel in first.values():
            add_pair(self.mods, importer.MOD_NAME, int(rel.split("/")[1]), rel.split("/")[2])
        add_pair(self.mods, "later", KASUMI, "20")
        again, _output = self.plan(previous=first, include_duplicates=True)
        self.assertEqual({stem: again[stem] for stem in first}, first)
        self.assertEqual(again["zac03"], "costumes/00/s02_1")  # zac04 holds the first column

    def test_three_digit_slots_count_and_are_kept(self):
        for slot in range(110):
            add_pair(self.mods, "other", KASUMI, f"{slot:02d}")
        (self.mods / "other" / "costumes" / f"{KASUMI:02d}" / "110.cat").write_bytes(b"theirs")
        first, _output = self.plan()
        self.assertEqual((first["kas00"], first["kas01"]), ("costumes/05/111", "costumes/05/111_1"))
        manifest = self.mods / importer.MOD_NAME / importer.MANIFEST_REL
        manifest.parent.mkdir(parents=True)
        manifest.write_text(json.dumps({"stems": first}), encoding="utf-8")
        previous = importer.installed(self.mods / importer.MOD_NAME)
        self.assertEqual(previous, first)
        for rel in first.values():
            add_pair(self.mods, importer.MOD_NAME, int(rel.split("/")[1]), rel.split("/")[2])
        shutil.rmtree(self.mods / "other")
        self.assertEqual(self.plan(previous=previous)[0], first)

    def test_a_full_fighter_is_skipped_and_the_others_continue(self):
        for slot in range(costume_format.MAX_EXTRA_SLOTS - 2):
            add_pair(self.mods, "other", KASUMI, f"{slot:02d}")
        plan, output = self.plan()
        self.assertEqual([stem for stem in plan if importer.host_of(stem) == "kas"], ["kas00", "kas01"])
        self.assertIn("kas03: skipped, fighter 05 has no room", output)
        self.assertIn("jan00", plan)

    def test_only_selects_whole_rows_and_named_duplicates(self):
        plan, _output = self.plan(only=["KAS08", "tin02"])
        self.assertEqual(sorted(plan), ["kas07", "kas08", "tin02"])
        with self.assertRaisesRegex(ValueError, "nope"):
            importer.select(["nope"])


@unittest.skipIf(np is None, "numpy not installed")
class ImportTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.mods = Path(temp.name, "mods")
        self.disc = Path(temp.name, "disc")
        self.disc.mkdir()
        (self.disc / "Doa1.xbe").write_bytes(b"synthetic")
        self.mod = self.mods / importer.MOD_NAME

    def run_import(self, convert=None, **options):
        def fake(task):
            _disc, _host, stems = task
            return {stem: (b"xpr " + stem.encode(), b"cat " + stem.encode()) for stem in stems}

        with mock.patch.object(importer, "read_costumes", lambda _data: importer_stems()), \
                mock.patch.object(importer, "_convert_host", convert or fake), \
                contextlib.redirect_stdout(io.StringIO()):
            return importer.import_costumes(self.disc, self.mods, **options)

    def files(self):
        return {p.relative_to(self.mod).as_posix(): p.read_bytes() for p in self.mod.rglob("*") if p.is_file()}

    def test_import_publishes_pairs_and_manifest(self):
        self.assertEqual(self.run_import(), 0)
        files = self.files()
        stems = json.loads(files["costumes/._doa1_manifest.json"])["stems"]
        self.assertEqual(len(files), 2 * 35 + 1)
        for stem, rel in stems.items():
            self.assertEqual(files[rel + ".xpr"], b"xpr " + stem.encode())
            self.assertEqual(files[rel + ".cat"], b"cat " + stem.encode())

        self.run_import(include_duplicates=True)
        self.assertEqual(len(self.files()), 2 * 53 + 1)
        add_pair(self.mods, importer.MOD_NAME, KASUMI, "30")  # the player's own file
        self.run_import()
        added = {"costumes/05/30.xpr": b"theirs", "costumes/05/30.cat": b"theirs"}
        self.assertEqual(self.files(), {**files, **added})

        self.run_import(only=["tin02"])
        self.assertEqual(json.loads(self.files()["costumes/._doa1_manifest.json"])["stems"],
                         {**stems, "tin02": "costumes/01/s10_0"})

    def test_a_players_lone_cat_keeps_its_slot(self):
        folder = self.mod / "costumes" / "05"
        folder.mkdir(parents=True)

        def stems():
            return json.loads(self.files()["costumes/._doa1_manifest.json"])["stems"]

        # New rows pass over a CAT without an XPR, on the row itself or on a Left/Right column.
        for name in ("00.cat", "01_1.cat"):
            (folder / name).write_bytes(b"theirs")
        self.run_import()
        first = stems()
        self.assertEqual((first["kas00"], first["kas01"]), ("costumes/05/02", "costumes/05/02_1"))

        # So does a row an earlier import placed, when a player's CAT now sits on a column it needs.
        (self.mod / (first["kas01"] + ".xpr")).unlink()
        manifest = self.mod / importer.MANIFEST_REL
        manifest.write_text(json.dumps({"stems": {k: v for k, v in first.items() if k != "kas01"}}))
        (folder / "02_1.cat").write_bytes(b"theirs")
        self.run_import()
        again = stems()
        self.assertNotIn(again["kas00"], ("costumes/05/00", "costumes/05/01", "costumes/05/02"))
        self.assertEqual(again["kas01"], again["kas00"] + "_1")
        self.assertEqual(again["kas03"], first["kas03"])
        for name in ("00.cat", "01_1.cat", "02_1.cat"):
            self.assertEqual((folder / name).read_bytes(), b"theirs")
        self.assertFalse((folder / "02.xpr").exists())

    def test_a_failed_conversion_changes_nothing(self):
        self.run_import()
        before = self.files()

        def broken(_task):
            raise ValueError("kas00: broken")

        with self.assertRaisesRegex(ValueError, "kas00"):
            self.run_import(convert=broken, include_duplicates=True)
        self.assertEqual(self.files(), before)

    def test_main_reports_a_missing_disc(self):
        with contextlib.redirect_stderr(io.StringIO()) as errors:
            self.assertEqual(importer.main(["--disc", str(self.mods), "--out", str(self.mods)]), 1)
        self.assertIn("Doa1.xbe not found", errors.getvalue())


def importer_stems():
    return {stem: stem for group in (*importer.ROWS, importer.STOCK_VARIANTS, importer.STOCK_DUPLICATES)
            for stem in group}


@unittest.skipIf(np is None, "numpy not installed")
class ExecutableTests(unittest.TestCase):
    def test_reads_by_address_and_refuses_another_file(self):
        base, headers = 0x10000, 0x200
        data = bytearray(0x400)
        struct.pack_into("<I", data, 0x104, base)
        struct.pack_into("<2I", data, 0x11C, 1, base + headers)
        struct.pack_into("<4I", data, headers + 4, 0x20000, 0x100, 0x300, 8)
        struct.pack_into("<2I", data, 0x300, 7, 9)
        data = bytes(data)
        with self.assertRaisesRegex(ValueError, "not the unmodified file"):
            costume_doa1_exe.Exe(data)
        with mock.patch.object(costume_doa1_exe, "XBE_SHA256", hashlib.sha256(data).hexdigest()):
            exe = costume_doa1_exe.Exe(data)
        self.assertEqual(exe.read("4I", 0x20000), (7, 9, 0, 0))  # past the stored bytes: zeros
        with self.assertRaises(ValueError):
            exe.raw(0x200FC, 8)


@unittest.skipIf(np is None, "numpy not installed")
class PhysicsTests(unittest.TestCase):
    def costume(self, limits):
        links = [costume_doa1_exe.Link(3 + i, np.array(at), limits)
                 for i, at in enumerate(([0.0, 0.1, -0.1], [0.0, -0.1, 0.0], [0.0, -0.1, 0.0]))]
        chain = costume_doa1_exe.Chain(1, links, None, stiffness=40, gravity=0.004, bias=np.array([0, 0, 0.002]))
        bones = [costume_doa1_exe.Node(i, np.zeros(3)) for i in range(2)]
        return costume_doa1_exe.Costume("tst00", "tst", bones, {}, None, [chain], None)

    def test_a_chain_comes_to_rest_in_its_doa1_pose(self):
        frame = np.array([[0.0, 0, 1], [0, 1, 0], [-1, 0, 0]])
        mesh = np.array([[0.0, 0, 0], [0.0, -0.1, 0]])
        for limits in ((-1, -1, -1, -1), (0, 0, 0, 0)):
            costume = self.costume(limits)
            chain = costume.chains[0]
            section, placed = costume_doa1_physics.physics_section(costume, lambda _obj: mesh, {1: frame})
            at, = costume_doa1_physics.chain_offsets(section)
            links = costume_doa1_physics.settle(section, at)
            pose = costume_doa1_physics.rest_pose(chain)
            np.testing.assert_allclose(costume_format.f32s(section, at + 0x14, 3), frame @ chain.links[0].pos,
                                       atol=1e-6)
            joints = np.cumsum(links, axis=0) - links
            for i, (link, (rotation, joint)) in enumerate(zip(chain.links, pose)):
                np.testing.assert_allclose(joints[i], frame @ joint, atol=1e-4)
                # The game draws a link at its joint, turned onto its direction.
                turn, shift = placed[link.obj]
                drawn = costume_doa1_physics.link_frame(links[i]) @ (mesh @ turn.T + shift).T
                np.testing.assert_allclose(drawn.T + joints[i], (mesh @ rotation.T + joint) @ frame.T, atol=1e-4)
        np.testing.assert_allclose(links[:, 1], -0.1, atol=1e-6)  # no freedom: straight down

    def test_borrowed_colliders_clear_the_rest_pose(self):
        capsule = struct.pack("<4B6f", 1, 2, 0, 0, 0, 0, 0, 0.10, -1, 1)
        fit = costume_doa1_physics._fit_collider
        near, inside = np.array([[0.0, 0.08, 0.0]]), np.array([[0.0, 0.02, 0.0]])
        self.assertAlmostEqual(struct.unpack_from("<f", fit(capsule, near), 16)[0], 0.0784, places=6)
        self.assertEqual(fit(capsule, near * 2), capsule)
        self.assertIsNone(fit(capsule, inside))

    def test_portable_drops_the_bits_that_differ_between_processors(self):
        value = 0.1234567891234
        self.assertEqual(costume_doa1_physics.portable(value), costume_doa1_physics.portable(np.nextafter(value, 1)))
        self.assertFalse(np.signbit(costume_doa1_physics.portable(-1e-17)))


@unittest.skipIf(np is None, "numpy not installed")
class ConverterTests(unittest.TestCase):
    def mesh(self, x):
        verts = np.zeros((3, 8), "f4")
        verts[:, 0] = x
        verts[:, 1] = (0.0, 0.1, 0.2)
        return costume_doa1._Mesh(verts, [(bytearray(0x80), np.arange(3))])

    def test_turned_matches_the_matrix_product(self):
        points = np.array([[1.0, 2, 3], [4, 5, 6]], "f4")
        turn = np.array([[0.36, 0.48, -0.8], [-0.8, 0.6, 0], [0.48, 0.64, 0.6]])
        np.testing.assert_allclose(costume_doa1._turned(points, turn), points @ turn.T, atol=1e-6)

    def test_head_and_its_chains_move_without_the_neck(self):
        meshes = [self.mesh(0.0), self.mesh(0.0)]
        section = bytearray(0x10 + 2 * 0x64)
        struct.pack_into("<6I", section, 0, 1, 0x18, 1, 0x7C, 0xFF, 0)
        section = section + bytes(8)
        section[0x18:0x1A], section[0x7C:0x7E] = bytes((1, costume_doa1.HEAD)), bytes((1, costume_doa1.CHEST))
        moved = costume_doa1._hold_head(meshes, {1}, bytes(section), np.array([0, -0.03, 0]))
        self.assertAlmostEqual(float(meshes[1].verts[0, 1]), -0.03, places=6)
        self.assertEqual(float(meshes[0].verts[0, 1]), 0.0)
        self.assertAlmostEqual(costume_format.f32s(moved, 0x18 + 0x14, 3)[1], -0.03, places=6)
        self.assertEqual(costume_format.f32s(moved, 0x7C + 0x14, 3)[1], 0.0)

    def test_each_hand_shape_shows_one_doa1_hand(self):
        # Stock shapes 1 to 3 are a fist, a flat hand and a pose DOA1U has no hand for.
        poses = ([(1, 1), (6, 2), (3, 3)], {})
        for fighter, hands, flat in (("kas", {0: 0, 1: 1, 4: 2}, 2), ("gen", {0: 0, 1: 1, 3: 2}, 2),
                                     ("kas", {0: 0, 1: 1, 3: 2}, 0)):
            meshes = [self.mesh(0.0), self.mesh(1.0), self.mesh(2.0)]
            obj, index, shapes, _ni, _normals = costume_doa1._hand_set(meshes, hands, fighter, False, 4, poses)
            self.assertEqual((obj, len(index), len(meshes[0].verts)), (0, 9, 9))
            np.testing.assert_array_equal(shapes[0], meshes[0].verts[:, :3])
            shown = []
            for shape in shapes:
                spread = [np.ptp(shape[3 * i:3 * i + 3, 1]) > 0 for i in range(3)]
                self.assertEqual(sum(spread), 1)  # the other hands collapse to a point
                shown.append(spread.index(True))
            self.assertEqual(shown, [0, 1, flat, 0])


if __name__ == "__main__":
    unittest.main()
