# SPDX-License-Identifier: GPL-3.0-or-later
import hashlib
import os
import struct
import tempfile
import unittest

import christie_bank as bank
import christie_model as model
import import_christie as importer
from disc_source import Folder
from test_import_soundtrack import xbe_image


def afs(files):
    """An AFS archive of {name: bytes} with its name table at the end."""
    at, table, body = 0x800, b"", b""
    for data in files.values():
        table += struct.pack("<II", at + len(body), len(data))
        body += data
    names = b"".join(name.encode().ljust(48, b"\0") for name in files)
    head = b"AFS\0" + struct.pack("<I", len(files)) + table + struct.pack("<II", at + len(body), len(names))
    return head.ljust(at, b"\0") + body + names


class BankTests(unittest.TestCase):
    def test_move_rows_renumber_without_gaps_around_the_inserted_row(self):
        kept = [i for i in range(400) if i not in bank.DROPPED]
        rows = [bank.move(i) for i in kept]
        self.assertEqual(rows, [j for j in range(len(kept) + 1) if j != bank.INSERTED])
        self.assertTrue(all(bank.move(i) is None for i in bank.DROPPED))
        self.assertEqual([bank.unmove(j) for j in rows], kept)
        self.assertIsNone(bank.unmove(bank.INSERTED))
        self.assertEqual((bank.move(0x2001), bank.move(0xffff)), (0x2001, 0xffff))  # common motions, none

    def test_throw_links_keep_one_fighters_rows_renumbered(self):
        def row(character, move, next_move, tail=b"\0" * 4 + bytes(range(1, 9))):
            return bytes([character, 0]) + struct.pack("<HH", move, next_move) + b"\0\0" + tail
        table = row(14, 0x169, 0x16b) + row(20, 0x16e, 0x164) + row(20, 0x194, 0x197)
        self.assertEqual(bank.throw_links(table, 20), row(20, 0x161, 0x157) + row(20, 0x187, 0x18a))

    def test_launch_rows_keep_theirs_or_take_the_closest_with_the_same_drag(self):
        def row(angle, speed, drag=0):
            return struct.pack("<ifB3x", angle, speed, drag)
        rows2 = row(0x2000, 0.1) + row(0x3000, 0.05) + row(0x1000, 0.07, 1) + row(0x1500, 0.2)
        rows3 = row(0x2000, 0.1) + row(0x1000, 0.07, 1) + row(0x3000, 0.05) + row(0x1100, 0.07)
        # The last is nearest row 2, which drags differently.
        self.assertEqual(bank.launch_map(rows2, rows3), {0: 0, 1: 2, 2: 1, 3: 0})

    def test_afs_archive_starts_each_entry_on_a_sector(self):
        archive = importer.afs_archive([b"a" * 0x801, b"bc"])
        self.assertEqual(archive[:4], b"AFS\0")
        self.assertEqual(struct.unpack_from("<5I", archive, 4), (2, 0x800, 0x801, 0x1800, 2))
        self.assertEqual((archive[0x800:0x1001], archive[0x1800:]), (b"a" * 0x801, b"bc" + b"\0" * 0x7fe))

    def test_a_camera_script_takes_the_other_games_values(self):
        words = lambda *w: struct.pack(f"<{len(w)}I", *w)
        template = words(0x1000d, 0x10014, 0x20001, 1, 0x10009, 0, 0x30002, 2, 3, 0x10009, 0)
        script3 = words(0x1000c, 0x1000c, 0x1000f, 0x20001, 7, 0x1000a, 0x30002, 8, 9, 0x1000a, 0x10000, 0x20001, 5)
        self.assertEqual(importer.camera_script(template, script3),
                         words(0x1000d, 0x10014, 0x20001, 7, 0x10009, 0, 0x30002, 8, 9, 0x10009, 0))
        with self.assertRaises(ValueError):
            importer.camera_script(template, words(0x1000f, 0x30001, 7, 7))

    def test_collision_rows_are_renumbered(self):
        def row(move):
            return struct.pack("<HHff4B", move, 0, 3.0, 0.3, 1, 0, 0, 0)
        self.assertEqual(bank.collision_rows(row(0x16e) + row(0xcc) + row(0x8e)), row(0x161) + row(0x89))

    def test_throw_cameras_translate_ops_renumber_moves_and_copy_edge_throws(self):
        words = lambda *w: struct.pack(f"<{len(w)}I", *w)
        # Script 0 links alt script 1 (op 0x0b -> 0x0c) and channel 0 stream 0 (op 0x0c -> 0x0d).
        scr0 = words(0x3000b, 4, 1, 0x30009, 1, 0, 0x3000c, 0, 0, 0x2000e, 0x3c, 0x1000f)
        scr1 = words(0x10000, 0x3000c, 1, 0, 0x1000f)
        st0 = words(0x20001, 0, 0x20009, 10, 0x1000a)
        st1 = words(0x1000a)
        img = bytearray(0x400)
        addrs = (0x100, 0x180, 0x200, 0x240)
        for addr, blob in zip(addrs, (scr0, scr1, st0, st1)):
            img[addr:addr + len(blob)] = blob
        # Five tables at 0x40..0x80: scripts [0x100, 0x180], ch0 [0x200], ch1 [0x240], ch2 [], ch3 [].
        struct.pack_into("<2I", img, 0x40, 0x100, 0x180)
        struct.pack_into("<I", img, 0x50, 0x200)
        struct.pack_into("<I", img, 0x60, 0x240)
        rows3 = (struct.pack("<HHfHHHH", 0, 0x15e, 3.5, 3, 0, 0, 0x10)
                 + struct.pack("<HHfHHHH", 0, 0x15e, -3.5, 5, 0, 0x64, 0))
        out = bank.throw_cameras(bytes(img), rows3, [0x40 + 0x10 * min(i, 3) for i in range(5)], edge_moves=(0x1aa, 0x1ac))
        nrows, nscr, n0, n1, n2, n3 = struct.unpack_from("<6I", out, 0)
        self.assertEqual((nrows, nscr, n0, n1, n2, n3), (4, 2, 1, 1, 0, 0))
        rows2 = [struct.unpack_from("<HHfhhHHHH", out, 24 + 20 * i) for i in range(4)]
        self.assertEqual([r[1] for r in rows2], [0x151, 0x1aa, 0x151, 0x1aa])
        self.assertEqual(rows2[0], (0, 0x151, 3.5, -1, -1, 3, 0, 0, 0x10))
        self.assertEqual(rows2[2], (0, 0x151, -3.5, -1, -1, 5, 0, 0x64, 0))
        offs = struct.unpack_from("<4I", out, 24 + 4 * 20)
        payload = out[24 + 4 * 20 + 16:]
        self.assertEqual(payload[offs[0]:offs[1]],
                         words(0x3000c, 4, 1, 0x3000a, 1, 0, 0x3000d, 0, 0, 0x20013, 0x3c, 0x10014))
        self.assertEqual(payload[offs[1]:offs[2]], words(0x10000, 0x3000d, 1, 0, 0x10014))
        self.assertEqual(payload[offs[2]:offs[3]], words(0x20001, 0, 0x20008, 10, 0x10009))
        self.assertEqual(payload[offs[3]:], words(0x10009))

    def test_common_scripts_adds_only_missing_doa3_scripts(self):
        # Build a tiny fake BIN whose section 8 references common reactions 0x2001 (present) and 0x2002 (dropped).
        hdr = [0] * 33
        hdr[8] = 132
        sec8 = struct.pack("<H14x", 0x2001) + struct.pack("<H14x", 0x2002)
        bin2 = struct.pack("<33I", *hdr) + sec8

        def script_file(entries):
            head = bytearray(4 + 4 * 0x400)
            struct.pack_into("<I", head, 0, 4)
            body = bytearray(struct.pack("<H", 0xffff))   # empty script at offset 0x1004
            for i in range(0x400):
                struct.pack_into("<I", head, 4 + 4 * i, len(head))
            for idx, data in entries.items():
                struct.pack_into("<I", head, 4 + 4 * idx, len(head) + len(body))
                body += data
            return bytes(head + body)

        s1_2 = struct.pack("<3H", 0, 1, 0xffff)
        s1_3 = struct.pack("<4H", 0, 1, 9, 0xffff)
        s2_3 = struct.pack("<4H", 0, 2, 7, 0xffff)
        out = bank.common_scripts(bin2, script_file({1: s1_2}), script_file({1: s1_3, 2: s2_3}))
        p1, p2 = struct.unpack_from("<2I", out, 4 + 4 * 1)
        self.assertEqual(out[p1:p1 + len(s1_2)], s1_2)    # DOA2U's existing script is kept
        self.assertEqual(out[p2:p2 + len(s2_3)], s2_3)    # dropped DOA3 script is appended

    def test_a_dropped_motion_plays_the_default_and_its_data_goes(self):
        def record(first):
            return struct.pack("<44I", first, *[0] * 43)
        mot = struct.pack("<4I", 16, 192, 16, 0) + record(368) + record(376) + b"AAAAAAAA" + b"BBBBBBBB"

        def played(m):
            """Each motion's first channel."""
            index, size = bank.mot_parts(m)
            return [m[bank.u32(m, r):][:size[bank.u32(m, r)]] for r in index]
        self.assertEqual(played(mot), [b"AAAAAAAA", b"BBBBBBBB", b"AAAAAAAA"])
        self.assertEqual(played(bank.convert_mot(mot, set())), played(mot))
        out = bank.convert_mot(mot, {1})
        self.assertEqual(played(out), [b"AAAAAAAA"] * 3)
        self.assertNotIn(b"BBBB", out)


class ModelTests(unittest.TestCase):
    def test_turned_bones_swap_axes_and_resting_ones_do_not(self):
        self.assertEqual(model.turn((1.0, 2.0, 3.0), 0), (1.0, 2.0, 3.0))
        self.assertEqual(model.turn((1.0, 2.0, 3.0), 4), (-3.0, 2.0, 1.0))
        for bone, matrix in model.C.items():       # every one is a rotation
            self.assertEqual(sorted(abs(v) for row in matrix for v in row), [0] * 6 + [1] * 3, bone)
            self.assertEqual(model.turn(model.turn(model.turn(model.turn((1.0, 2.0, 3.0), 4), 4), 4), 4), (1.0, 2.0, 3.0))

    def test_collision_shapes_follow_their_bone(self):
        sphere = bytes((4, 3, 0, 0)) + struct.pack("<6f", 1, 2, 3, 0.5, 0, 0)
        self.assertEqual(model.convert_collision(sphere), bytes((4, 3, 0, 0)) + struct.pack("<6f", -3, 2, 1, 0.5, 0, 0))
        capsule = bytes((4, 2, 0, 0)) + struct.pack("<6f", 0, 5, 6, 0.5, -1, 2)   # along x, at y 5, z 6
        self.assertEqual(model.convert_collision(capsule),                         # x -> z: along z, at x -6, y 5
            bytes((4, 2, 0, 0)) + struct.pack("<6f", 2, -6, 5, 0.5, -1, 2))
        self.assertEqual(model.convert_collision(bytes((15, 2, 0, 0)) + capsule[4:]), bytes((17, 2, 0, 0)) + capsule[4:])
        with self.assertRaises(ValueError):
            model.convert_collision(bytes((4, 1, 0, 0)) + bytes(24))

    def test_swizzle_interleaves_x_then_y_and_keeps_the_long_side(self):
        self.assertEqual([model.swizzled(x, y, 4, 4) for y in range(2) for x in range(4)], [0, 1, 4, 5, 2, 3, 6, 7])
        self.assertEqual([model.swizzled(x, 0, 8, 2) for x in range(8)], [0, 1, 4, 5, 8, 9, 12, 13])

    def test_a_palette_sprite_reads_through_its_palette(self):
        texture = struct.pack("<5I", 0x40001, 0, 0, 2 << 24 | 2 << 20 | 0x0b << 8, 0)
        palette = struct.pack("<3I", 0x30001, 16, 0)
        head = 12 + len(texture) + len(palette) + 4
        xpr = b"XPR0" + struct.pack("<2I", 0, head) + texture + palette + bytes([0xff] * 4)
        xpr += bytes(range(16)) + struct.pack("<256I", *[0xff000000 | 0x010101 * i for i in range(256)])
        w, h, texels = model.sprite_texture(xpr, 0)
        self.assertEqual((w, h, texels[:4]), (4, 4, [0xff000000, 0xff010101, 0xff040404, 0xff050505]))
        with self.assertRaises(ValueError):
            model.sprite_texture(xpr, 1)

    def test_a_face_keeps_its_frame_and_takes_the_icon_inside(self):
        frame = (64, 64, [0 if y >= 51 else 0xffc0c0c0 if min(x, 63 - x, y, 50 - y) < 2 else 0xff102030
                          for y in range(64) for x in range(64)])
        icon = (2, 2, [0xffff0000] * 4)
        face = model.life_bar_face(icon, frame, (64, 51, 0, 0))
        self.assertEqual((face[0], face[64 * 25 + 32], face[64 * 25 + 63], face[64 * 60]),
                         (0xffc0c0c0, 0xffff0000, 0xffc0c0c0, 0))
        self.assertEqual(face[64 * 3 + 3], 0xffff0000)              # a corner keeps the frame only where it is grey
        self.assertEqual(model.resize((2, 1, [0xff000000, 0xff0000ff]), 4, 1)[2][1:3], [0xff000040, 0xff0000bf])

    def test_face_targets_become_frames_that_codes_name(self):
        def channel(targets):            # two groups: vertices 3 and 5 share one, vertex 7 has the other
            groups = struct.pack("<4h", 2, 3, 5, 1) + struct.pack("<2h", 7, 0)
            base = struct.pack("<6h", 32767, 0, 0, 0, 0, 0)
            deltas = [struct.pack("<6h", 0, 32767 * (j + 1) // 10, 0, 0, 0, 0) for j in range(targets)]
            head = 12 + 4 * targets
            offs, at = [], head + len(groups) + len(base)
            for d in deltas:
                offs.append(at)
                at += len(d)
            return struct.pack("<i2I", targets, head, head + len(groups)) + struct.pack(
                "<%dI" % targets, *offs) + groups + base + b"".join(deltas)
        eyes, mouth = channel(1), channel(5)
        table = struct.pack("<I4i", 4, 20, -1, 20 + len(eyes), -1) + eyes + mouth
        lnk = b"LNK\0" + b"0100" + struct.pack("<4I", 1, 0x10, 0x20, 0) + bytes(8) + table
        tables = {0xfe: [0, 1] + [None] * 13}
        apv, maps = model.face(lnk, tables, [10, 10])
        rec = struct.unpack_from("<7I", apv, struct.unpack_from("<I", apv, 8 + 4 * 3)[0])   # the mouth
        frames, obj, count, _, table_at, listed, _ = rec
        self.assertEqual((apv[:4], frames, obj, count), (b"apv\0", 6, 1, 3))
        self.assertEqual(struct.unpack_from("<3I", apv, listed), (96, 160, 224))
        frame2 = struct.unpack_from("<I", apv, table_at + 16)[0]     # frame 2 is target 3: y 0.4
        self.assertEqual([round(v, 3) for v in struct.unpack_from("<6f", apv, frame2)], [1, 0.4, 0, 1, 0.4, 0])
        self.assertEqual(maps[2][4], (4, 3))
        blob = model.apa_blob(0x40, maps)
        self.assertEqual(struct.unpack_from("<I", blob, 8 + 4 * 1)[0], 0x40 + 20 + 16)
        self.assertEqual(model.face(b"", tables, [10, 10]), (None, None))

    def test_the_body_table_moves_the_eyes_to_their_slots(self):
        table = model.body_table(bytes(range(0x100)) + bytes(range(0x10)))
        self.assertEqual((len(table), table[:0xf0], table[0x110:0x120], table[0x150:0x160]),
            (0x180, bytes(range(0xf0)), bytes(range(0xf0, 0x100)), bytes(range(0x10))))


class ImporterTests(unittest.TestCase):
    def test_archive_entries_are_found_by_name_and_by_content(self):
        with tempfile.TemporaryDirectory() as disc:
            with open(os.path.join(disc, "loadfile.afs"), "wb") as file:
                file.write(afs({"A.BIN": b"first", "b.mot": b"other", "c.mot": b"third"}))
            archive = importer.Afs(Folder(disc), "loadfile.afs")
            self.assertEqual((archive.names, archive.named("a.bin")), (["a.bin", "b.mot", "c.mot"], b"first"))
            self.assertEqual(archive.matching(5, hashlib.sha256(b"third").hexdigest()), b"third")
            for lookup in (lambda: archive.matching(5, "0" * 64), lambda: archive.named("d.bin"),
                           lambda: importer.Afs(Folder(disc), "missing.afs")):
                with self.assertRaises(ValueError):
                    lookup()

    def test_another_executable_is_refused(self):
        loaded = importer.image(xbe_image({0: b"table"}, base=0x10000))
        self.assertEqual(loaded[0x10400:0x10405], b"table")
        for wrong in (loaded, bytes(0x300000)):
            with self.assertRaises(ValueError):
                importer.doa3_tables(wrong)
        with self.assertRaises(ValueError):
            importer.image(b"not an executable")

    def test_it_stops_without_the_built_disc(self):
        with tempfile.TemporaryDirectory() as empty, self.assertRaises(SystemExit) as stop:
            importer.main([empty, "--disc", empty, "--out", os.path.join(empty, "out")])
        self.assertIn("build the game first", str(stop.exception))
        self.assertFalse(os.path.exists(os.path.join(empty, "out")))


if __name__ == "__main__":
    unittest.main()
