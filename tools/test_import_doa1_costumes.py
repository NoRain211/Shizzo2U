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

import build_game
import costume_doa1
import costume_doa1_exe
import costume_doa1_joints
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

    def test_a_full_fighter_keeps_the_costumes_it_has(self):
        self.run_import(only=["kas06"])
        before = self.files()
        last = f"{costume_format.MAX_EXTRA_SLOTS - 1:02d}"
        for slot in range(1, costume_format.MAX_EXTRA_SLOTS):
            add_pair(self.mods, "other", KASUMI, f"{slot:02d}")
        self.run_import()
        after = self.files()
        for name in ("costumes/05/00.xpr", "costumes/05/00.cat"):
            self.assertEqual(after[name], before[name])
        # It moves to the last free slot when another mod takes its own.
        add_pair(self.mods, "other", KASUMI, "00")
        for suffix in (".xpr", ".cat"):
            (self.mods / "other/costumes/05" / f"{last}{suffix}").unlink()
        self.run_import()
        self.assertEqual(self.files()[f"costumes/05/{last}.xpr"], before["costumes/05/00.xpr"])
        # And stays when other mods hold more than the game loads.
        add_pair(self.mods, "other", KASUMI, "00_1")
        self.run_import()
        self.assertEqual(self.files()[f"costumes/05/{last}.xpr"], before["costumes/05/00.xpr"])
        # Or have taken every slot, its own too, and it still counts toward the limit.
        (self.mods / "other/costumes/05/00_1.xpr").unlink()
        (self.mods / "other/costumes/05" / f"{last}.cat").write_bytes(b"cat")
        self.run_import(include_duplicates=True)
        after = self.files()
        self.assertEqual(after[f"costumes/05/{last}.xpr"], before["costumes/05/00.xpr"])
        self.assertFalse([name for name in after if name.startswith("costumes/05/s")])

    def test_setup_converts_older_imports_again(self):
        self.run_import(only=["kas06", "tin02"])
        manifest = self.mod / importer.MANIFEST_REL
        root = self.mods.parent
        for path in ("tools/import_doa1_costumes.py", "private/play-disc/Doa1.xbe"):
            (root / path).parent.mkdir(parents=True, exist_ok=True)
            (root / path).touch()
        with mock.patch.object(build_game, "ROOT", root), contextlib.redirect_stdout(io.StringIO()), \
                mock.patch.object(build_game, "run_costume_import", return_value=0) as run:
            build_game.update_doa1u_costumes()
            run.assert_not_called()
            stems = json.loads(manifest.read_text())["stems"]
            manifest.write_text(json.dumps({"stems": {**stems, "--out=elsewhere": stems["kas06"], "kas99": stems["kas06"]}}))
            build_game.update_doa1u_costumes()
        self.assertEqual(run.call_args.args[2][-3:], ["--only", "kas06", "tin02"])
        # A partial import leaves the others as they were; a whole one brings all up to date.
        self.run_import(only=["kas06"])
        self.assertEqual(importer.installed_layout(self.mod), 0)
        self.run_import(only=["kas06", "tin02"])
        self.assertEqual(importer.installed_layout(self.mod), importer.LAYOUT)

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

    def test_a_skirt_collides_with_both_legs_of_its_costume(self):
        physics = costume_doa1_physics
        angles = np.linspace(0, 2 * np.pi, 8, endpoint=False)
        ring = np.column_stack((np.cos(angles), 0 * angles, np.sin(angles)))
        leg = np.concatenate([ring * 0.08 + (0.01, y, 0) for y in (0.0, -0.2, -0.4)])
        legs = physics.leg_capsules({bone: leg for bone in (6, 12)})
        np.testing.assert_allclose(legs[0], (6, 0.01, 0, 0.08, -0.4, physics.HIP_REACH), atol=1e-9)
        # No stock chain to borrow from, and a strand at rest inside the left leg's surface.
        skirt = np.array([[0.17, y, 0.0] for y in (-0.05, -0.1, -0.15)])
        bones = [costume_doa1_exe.Node(i, np.zeros(3)) for i in range(3)]
        costume = costume_doa1_exe.Costume(
            "tst00", "tst", bones, {}, None, [], (2, 2, [(np.array([0.17, 0.0, 0.0]), [[0], [1], [2]])]))
        section, _placed = physics.physics_section(costume, lambda _obj: skirt, {2: np.eye(3)})
        cat = struct.pack("<8I", 0x20, 0, 0x20, 0x20 + len(section), 0x20 + len(section), 0, 0, 0) + section
        offsets = {bone: np.zeros(3) for bone in physics.PARENT}
        offsets[6], offsets[12] = np.array([0.09, 0.0, 0.0]), np.array([-0.09, 0.0, 0.0])
        out = physics.section_b(physics.borrow_colliders(cat, [], offsets, legs) + bytes(16))
        at = costume_format.u32(out, physics.chain_offsets(out)[0] + 0x48)
        self.assertEqual([out[at], out[at + 28], out[at + 57]], [6, 12, 0xFF])
        x, z, radius = np.array([costume_format.f32s(out, at + 28 * k + 8, 3) for k in range(2)]).T
        # The leg's surface next to the strand stays put, and its middle moves away from the strand.
        np.testing.assert_allclose(radius, physics.LEG_DEPTH + np.array([0.08 * 1.15, 0.08 * 1.4]), atol=1e-6)
        np.testing.assert_allclose((x, z), (np.full(2, 0.01 - physics.LEG_DEPTH), (0, 0)), atol=1e-6)

    def test_a_split_skirt_keeps_its_shape_and_doubles_its_strands(self):
        physics = costume_doa1_physics
        # Three strands of two links around the front of a waist, and the waistband above them.
        columns = np.array([[-0.1, 0.0], [0.0, 0.1], [0.1, 0.0]])
        verts = np.zeros((9, 8), "f4")
        for row in range(3):
            verts[3 * row:3 * row + 3, 0], verts[3 * row:3 * row + 3, 2] = columns.T * (1 + 0.2 * row)
            verts[3 * row:3 * row + 3, 1] = -0.1 * row
        verts[:, 5] = 1
        strip = np.array([[3 * r + c, 3 * r + 3 + c, 3 * r + 1 + c, 3 * r + 1 + c, 3 * r + 3 + c, 3 * r + 4 + c]
                          for r in range(2) for c in range(2)]).reshape(-1, 3)
        # The same cloth again from behind: its vertices lie on the first ones.
        verts, strip = np.vstack([verts, verts]), np.vstack([strip, strip[:, ::-1] + 9])
        verts[9:, 5] = -1
        mesh = costume_doa1._Mesh(verts, [(bytearray(0x80), costume_doa1_joints.strip_of(strip))])

        def area():
            a, b, c = (mesh.verts[costume_doa1_joints.triangles(mesh.strips[0][1])[:, k], :3] for k in range(3))
            return np.linalg.norm(np.cross(b - a, c - a), axis=1).sum()

        before, strands = area(), [(verts[c, :3].astype(float), [[3 + c, 12 + c], [6 + c, 15 + c]]) for c in range(3)]
        for count in (5, 9):
            strands = physics.split_skirt(mesh, strands)
            self.assertEqual([len(rows) for _root, rows in strands], [2] * count)
            self.assertAlmostEqual(area(), before, places=6)
        root, rows = strands[3]
        np.testing.assert_allclose(root, (-0.05, 0, 0.05), atol=1e-7)  # halfway between the first two
        np.testing.assert_allclose(mesh.verts[rows[1][0], :3], (-0.07, -0.2, 0.07), atol=1e-6)
        # Every vertex below the waistband moves with exactly one strand.
        moved = sorted(vertex for _root, rows in strands for row in rows for vertex in row)
        self.assertEqual(moved, [*range(3, 9), *range(12, len(mesh.verts))])

    def test_portable_drops_the_bits_that_differ_between_processors(self):
        value = 0.1234567891234
        self.assertEqual(costume_doa1_physics.portable(value), costume_doa1_physics.portable(np.nextafter(value, 1)))
        self.assertFalse(np.signbit(costume_doa1_physics.portable(-1e-17)))


@unittest.skipIf(np is None, "numpy not installed")
class JointTests(unittest.TestCase):
    KNEE, HIP = 7, 6

    def tube(self, top, bottom, radius=0.05):
        """An open six-sided limb from `top` to `bottom`."""
        angles = np.linspace(0, 2 * np.pi, 6, endpoint=False)
        ring = np.column_stack((radius * np.cos(angles), 0 * angles, radius * np.sin(angles)))
        verts = np.zeros((12, 8), "f4")
        verts[:6, :3], verts[6:, :3] = ring + (0, top, 0), ring + (0, bottom, 0)
        verts[:, 3:6] = np.tile(ring / radius, (2, 1))
        corners = [t for k in range(6) for t in ((k, (k + 1) % 6, k + 6), ((k + 1) % 6, (k + 1) % 6 + 6, k + 6))]
        return costume_doa1._Mesh(verts, [(bytearray(b"skin"), costume_doa1_joints.strip_of(corners))])

    def bend(self, bridges=None, waist_bottom=-0.05):
        self.offsets = {bone: np.zeros(3) for bone in costume_doa1_physics.PARENT}
        for bone, side in ((6, 1), (12, -1)):
            self.offsets[bone] = np.array([side * 0.08, 0.0, 0.0])
        for bone in (7, 13, 3, 9):
            self.offsets[bone] = np.array([0.0, -0.4, 0.0])
        for bone, side in ((4, 1), (10, -1)):
            self.offsets[bone] = np.array([side * 0.2, 0, 0])
        limbs = {bone: self.tube(0.5, 0.4) for bone in range(15)}  # out of every joint's reach
        limbs[2] = self.tube(0.1, waist_bottom, 0.16)
        limbs[self.HIP], limbs[self.KNEE] = self.tube(0.02, -0.42), self.tube(0.02, -0.38)
        self.before = {bone: mesh.verts.copy() for bone, mesh in limbs.items()}
        joints = costume_doa1_joints.bend_joints(limbs, self.offsets, bridges or {})
        return limbs, {bone: rest for bone, *rest in joints}

    def test_triangles_and_strips_keep_the_winding(self):
        corners = [(0, 1, 2), (2, 1, 3), (5, 4, 0)]
        strip = costume_doa1_joints.strip_of(corners)
        self.assertEqual([tuple(np.roll(t, -list(t).index(c[0]))) for t, c in
                          zip(costume_doa1_joints.triangles(strip), corners)], corners)
        self.assertEqual(costume_doa1_joints.triangles([0, 1, 2, 3])[1].tolist(), [3, 2, 1])

    def test_a_knee_bends_and_the_limbs_keep_their_vertices(self):
        limbs, joints = self.bend()
        verts, strips, weights = joints[self.KNEE]
        reach = costume_doa1_joints.REACH * 0.4
        np.testing.assert_array_equal(
            weights, np.floor(16 * np.clip((reach + verts[:, 1].astype(float)) / (2 * reach), 0, 1) + 0.5))
        self.assertEqual((weights.min(), weights.max()), (0, 16))
        self.assertEqual({bytes(record) for record, _strip in strips}, {b"skin"})
        for bone in (self.HIP, self.KNEE):
            np.testing.assert_array_equal(limbs[bone].verts[:12], self.before[bone])
        # What stays rigid begins exactly where the joint mesh ends.
        kept = limbs[self.KNEE].verts[limbs[self.KNEE].strips[0][1], 1]
        self.assertAlmostEqual(float(kept.max()), -reach, places=6)
        self.assertAlmostEqual(float(verts[:, 1].min()), -reach, places=6)

    def test_a_bridge_is_cut_where_its_limb_is(self):
        # An edge of the thigh's lower ring to the shin's upper one, sharing both with the limbs.
        corners = [(self.HIP, 6), (self.HIP, 7), (self.KNEE, 0)]
        _limbs, joints = self.bend({self.KNEE: [(bytearray(b"seam"), corners, np.zeros((3, 2)))]})
        verts, strips, weights = joints[self.KNEE]
        points = {}
        for record, strip in strips:
            points.setdefault(bytes(record), set()).update(
                (*np.round(verts[v, :3], 5).tolist(), int(weights[v])) for v in strip)
        a, b, c = self.before[self.HIP][6, :3], self.before[self.HIP][7, :3], self.before[self.KNEE][0, :3]
        for point in (a + (0, 0.4, 0), b + (0, 0.4, 0), c):
            self.assertTrue(any(np.allclose(point, seam[:3], atol=1e-5) for seam in points[b"seam"]))
        self.assertGreater(len(points[b"seam"]), 3)
        shared = {p[:3]: p[3] for p in points[b"skin"]}
        for *at, weight in points[b"seam"]:
            self.assertEqual(shared.get(tuple(at), weight), weight)

    def test_only_a_long_shirt_follows_the_thighs(self):
        _limbs, short = self.bend()
        _limbs, long = self.bend(waist_bottom=-0.15)
        self.assertNotIn(12, short)
        for bone in (6, 12):
            verts, _strips, weights = long[bone]
            inner = np.abs(verts[:, 0] + self.offsets[bone][0]) < 1e-6
            low = verts[:, 1] < -0.1
            self.assertTrue((weights[inner] == 16).all())  # the middle stays with the waist
            self.assertEqual(weights[low & ~inner].min(), 0)

    def test_the_section_stores_blended_vertices_around_the_joint(self):
        verts = np.zeros((3, 8), "f4")
        verts[:, 1], verts[:, 5] = (0.03, 0.0, -0.03), 1
        section = costume_doa1_joints.joint_section(
            [(30, self.KNEE, np.array([0, -0.4, 0]), verts, np.array([16, 8, 0]))])
        record, end = struct.unpack_from("<2I", section)
        self.assertEqual(end, 0)
        index, floats, *owner = struct.unpack_from("<2I4B", section, record)
        self.assertEqual((owner, floats % 16), ([30, self.KNEE, self.HIP, 1], 0))
        none = 0xFFFFFFFF
        self.assertEqual(struct.unpack_from("<9I", section, index), (16, 0, none, none, 8, 32, none, none, 0))
        rows = np.frombuffer(section, "<f4", 16, floats + 160).reshape(4, 4)
        np.testing.assert_allclose(rows[0], (0, -0.37, 0, 1), atol=1e-6)  # in the parent's space
        np.testing.assert_allclose(rows[2], (0, 0, 0, 1), atol=1e-6)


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

    def test_stage_light_reaches_every_mesh(self):
        mesh = self.mesh(0.0)
        opaque, blended = (bytearray(0x80) for _ in range(2))
        struct.pack_into("<I", blended, 0, 0x80000001)
        for record, kind in ((opaque, 2), (blended, 3)):
            struct.pack_into("<I", record, costume_doa1.MAT_TEXTURES, 1)
            struct.pack_into("<I", record, costume_doa1.MAT_STAGES + costume_doa1.STAGE_KIND, kind)
        mesh.strips = [(opaque, np.arange(3)), (blended, np.arange(3))]
        costume_doa1._light([mesh])
        self.assertEqual([costume_format.u32(record, costume_doa1.MAT_STAGES + costume_doa1.STAGE_KIND)
                          for record in (opaque, blended)], [0, 1])

    def test_smooth_normals_agree_where_polygons_meet(self):
        # A ridge along Y whose sides have vertices of their own; the last vertex has no triangle.
        verts = np.zeros((7, 8), "f4")
        verts[:, :3] = [(-1, 0, 0), (0, 0, 1), (0, 1, 1), (1, 0, 0), (0, 1, 1), (0, 0, 1), (5, 5, 5)]
        verts[:, 3] = 1
        mesh = costume_doa1._Mesh(verts, [(bytearray(0x80), np.array([0, 1, 2])), (bytearray(0x80), np.array([3, 4, 5]))])
        costume_doa1._smooth_normals(mesh)
        half = 0.5 ** 0.5
        np.testing.assert_allclose(verts[:, 3:6], [(-half, 0, half), (0, 0, 1), (0, 0, 1), (half, 0, half),
                                                   (0, 0, 1), (0, 0, 1), (1, 0, 0)], atol=1e-6)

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
