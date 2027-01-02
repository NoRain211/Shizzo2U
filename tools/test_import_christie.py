# SPDX-License-Identifier: GPL-3.0-or-later
import contextlib
import hashlib
import io
import os
import struct
import tempfile
import unittest
from unittest import mock

import christie_bank as bank
import christie_doa4 as doa4
import christie_model as model
import christie_tables as tables
import import_christie as importer
from disc_source import Folder
from game_process import RUNNING_EXIT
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
        self.assertEqual(tables.throw_links(table, 20), row(20, 0x161, 0x157) + row(20, 0x187, 0x18a))

    def test_launch_rows_keep_exact_matches_and_append_missing_once(self):
        def row(angle, speed, drag=0):
            return struct.pack("<ifB3x", angle, speed, drag)
        rows2 = row(0x2000, 0.1) + row(0x3000, 0.05) + row(0x1000, 0.07, 1) + row(0x1500, 0.2)
        rows3 = row(0x2000, 0.1) + row(0x1000, 0.07, 1) + row(0x3000, 0.05) + row(0x1100, 0.07)
        tables = bank.Tables.__new__(bank.Tables)
        tables.launch_rows = bank.launch_map(rows2, rows3)
        tables.launches3 = rows3
        tables.extra_launches = bytearray()
        self.assertEqual(tables.launch_rows, {0: 0, 1: 2, 2: 1})
        record = bytes(12) + bytes([3, 4, 5, 6])
        for _ in range(2):
            self.assertEqual(tables.launch(record), bytes(12) + bytes([0xd6, 4, 5, 6]))
        self.assertEqual(tables.extra_launches, rows3[-12:])
        with self.assertRaises(ValueError):
            tables.launch(bytes(12) + bytes([4]))

    def test_extra_sounds_relocate_offsets_and_keep_sample_headers(self):
        sample = struct.pack("<IH26x", 4, 0x69) + b"test"
        source = struct.pack("<II", 1, 8) + sample
        bank3 = struct.pack("<III", 2, 12, 0) + sample
        new = tables.extra_sounds(bank3, [(source, 0)])
        self.assertEqual(new, struct.pack("<4I", 3, 16, 0, 52) + sample * 2)
        with self.assertRaises(ValueError):
            tables.extra_sounds(bank3, [(source[:-1], 0)])

    def test_dummy_keeps_script_indices_and_converts_moves_and_labels(self):
        image = bytearray(0x270000)
        for p, n in zip((0x259c78, 0x259cac, 0x26c930, 0x26c964), (6, 7, 0x14f, 0x151)):
            bank.put16(image, p, n)
        image[0x259d54] = 2
        struct.pack_into("<I", image, 0x259cf0, 64)
        struct.pack_into("<4I", image, 64, 0x14, 80, 0x51, 80)
        image[80:84] = b"pp2k"
        self.assertEqual(tables.dummy_actions(image, 0, 0),
                         struct.pack("<4HI16s", 6, 7, 0x142, 0x144, 0x14, "PP2K".encode("utf-16le")))

    def test_pose_lists_translate_conditions_and_both_tag_orders(self):
        image = bytearray(0x3e4000)
        for base, count in ((0x2cc4e8, 4), (0x2cc9c0, 14), (0x2cccc0, 9), (0x2ccf80, 9)):
            struct.pack_into("<I", image, base, base - 64)
            for i in range(count - 1):
                struct.pack_into("<HH", image, base - 64 + i * 4, 0xe6, 0xe3)
            struct.pack_into("<HH", image, base - 64 + (count - 1) * 4, 255, 65535)
        struct.pack_into("<I", image, 0x3e3d48, 32)
        for i in range(10):
            struct.pack_into("<HHf4H", image, 32 + i * 16, 0, 0xef, 0, 12, 65535, 120, 0)
        image[192] = 2
        for offset, base, helena, christie in ((256, 0x2cd318, 0xf2, 0xee), (512, 0x2cd720, 0xf5, 0xef)):
            for lead, partner in ((0, 7), (7, 0)):
                struct.pack_into("<I", image, base + 4 * lead, offset + lead * 16)
                pair = (christie, helena) if lead else (helena, christie)
                struct.pack_into("<4Hff", image, offset + lead * 16, partner, *pair, 0, 0.5, -0.5)
        poses = tables.pose_lists(image, 0, 0)
        self.assertEqual(len(poses), 428)
        self.assertEqual(struct.unpack_from("<HH", poses), (0x86, 0xd6))
        self.assertEqual(struct.unpack_from("<HHfhh4H", poses, 144), (0, 0xe2, 0, -1, -1, 12, 65535, 120, 0))
        for i, pair in enumerate(((7, 0x1c1, 0xe1), (0, 0xe1, 0x1c1), (7, 0x1c2, 0xe2), (0, 0xe2, 0x1c2))):
            self.assertEqual(struct.unpack_from("<4Hff", poses, 364 + 16 * i), (*pair, 0, 0.5, -0.5))

    def test_win_cameras_extract_all_poses_and_pad_orbit_limit(self):
        for delta, table_base in ((0, 0x3ec608), (1, 0x3ed060)):
            image = bytearray(0x3ed100)
            rec_base = 0x100
            var_base = rec_base + 9 * 76
            sub_base = var_base + 9 * 4
            arr_base = sub_base + 9 * 8
            desc_base = arr_base + 9 * 4
            for i in range(9):
                rec_ptr = rec_base + i * 76
                struct.pack_into(
                    "<iifffffffiifffffffI", image, rec_ptr,
                    1820, -1000 * i, 0.0, 45.0, 4.5, 0.0, 0.0, 0.0, 0.0,
                    -2366, 500 * i, 0.0, 25.0, 1.5, 0.0, -0.1, 0.0, 1.0,
                    150 + 10 * i,
                )
                struct.pack_into("<I", image, var_base + i * 4, rec_ptr)
                struct.pack_into("<IH", image, sub_base + i * 8, var_base + i * 4, 1)
                struct.pack_into("<I", image, arr_base + i * 4, sub_base + i * 8)
            struct.pack_into("<IH", image, desc_base, arr_base, 9)
            struct.pack_into("<I", image, table_base + 4 * 20, desc_base)
            blob = tables.win_cameras(image, delta, 20)
            self.assertEqual(len(blob), 9 * 80)
            for i in range(9):
                vals = struct.unpack_from("<iifffffffiifffffffII", blob, i * 80)
                self.assertEqual(vals[0], 1820)
                self.assertEqual(vals[1], -1000 * i)
                self.assertAlmostEqual(vals[12], 25.0)
                self.assertAlmostEqual(vals[13], 1.5)
                self.assertEqual(vals[18], 150 + 10 * i)
                self.assertEqual(vals[19], 0)
            # Non-positive duration is rejected.
            struct.pack_into("<i", image, rec_base + 72, 0)
            with self.assertRaisesRegex(ValueError, "duration"):
                tables.win_cameras(image, delta, 20)
            struct.pack_into("<i", image, rec_base + 72, 150)
            # Wrong variant count is rejected.
            struct.pack_into("<H", image, sub_base + 4, 2)
            with self.assertRaisesRegex(ValueError, "variants"):
                tables.win_cameras(image, delta, 20)
            struct.pack_into("<H", image, sub_base + 4, 1)
            # Wrong pose count is rejected.
            struct.pack_into("<H", image, desc_base + 4, 5)
            with self.assertRaisesRegex(ValueError, "count"):
                tables.win_cameras(image, delta, 20)

    def test_helena_tag_poses_append_moves_scripts_and_only_the_two_motions(self):
        moves = 0x100
        sec6 = moves + 450 * 8
        frames = sec6 + 48 + 4
        scripts = frames + 449 * 12
        stock = bytearray(scripts + 4096)
        for section, offset in ((0, moves), (6, sec6), (20, frames), (21, scripts)):
            struct.pack_into("<I", stock, 4 * section, offset)
        stock[sec6 - 8:sec6] = b"sentinel"
        dmg_off = sec6 + 48
        struct.pack_into("<f4sI4sfI", stock, sec6, 0.8, b"\0" * 4, dmg_off, b"\0" * 4, 5.0, 0)
        struct.pack_into("<f4sI4sfI", stock, sec6 + 24, 0.0, b"\0" * 4, 0xffffffff, b"\0" * 4, 0.0, 0)
        stock[dmg_off:dmg_off + 2] = b"\x28\xff"
        source = stock.copy()
        source_s6 = len(source)
        source += struct.pack("<f4sI4sfI", 0.9, b"\0" * 4, source_s6 + 24, b"\0" * 4, 5.0, 0) + bytes([30, 40, 0xff])
        struct.pack_into("<I", source, 4 * 6, source_s6)
        empty_scr = len(source)
        source += struct.pack("<H", 0xffff)
        scr_297 = len(source)
        source += struct.pack("<3H", 3, 0x8225, 0xffff)
        scr_2cb = len(source)
        source += struct.pack("<5H", 3, 0x58, 3, 0x1c00, 0xffff)
        scr_2cd = len(source)
        source += struct.pack("<3H", 3, 0x1f01, 0xffff)
        for i in range(1024):
            off = {0x297: scr_297, 0x2cb: scr_2cb, 0x2cd: scr_2cd}.get(i, empty_scr)
            struct.pack_into("<I", source, scripts + 4 * i, off)
        for action, motion in ((0xf2, 0x29a), (0xf5, 0x297)):
            struct.pack_into("<H", source, moves + 8 * action, motion)
            source[frames + 12 * action] = action
        for idx, (action, motion) in enumerate(tables.HELENA_TAG_THROW):
            struct.pack_into("<HBBBBBB", source, moves + 8 * action, motion, 0, 4 if idx == 0 else 10 if idx == 1 else 0xd, 0 if idx < 2 else 0, 0, 0, 0)
            source[frames + 12 * action] = idx + 1
        mot = bytes(4004)
        patch = bytearray(416)
        struct.pack_into("<4I", patch, 0, 0x297, 32, 0x29a, 224)
        struct.pack_into("<I", patch, 32, 24)
        struct.pack_into("<I", patch, 224 + 43 * 4, 208)
        b, m = tables.helena_poses(stock, mot, source, patch, {3: 1}, {0x58: None, 0x1c00: 0x1c00})
        h = bank.header(b)
        self.assertEqual(b[h[0]:h[0] + 449 * 8], stock[moves:sec6 - 8])
        self.assertEqual([bank.u16(b, h[0] + i * 8) for i in (449, 450, 451, 452, 453)],
                         [0x29a, 0x297, 0x2cb, 0x2cc, 0x2cd])
        self.assertEqual((b[h[0] + 451 * 8 + 4], b[h[0] + 452 * 8 + 4]), (1, 1))
        self.assertEqual(b[h[0] + 454 * 8:h[20]], b"sentinel")
        self.assertEqual(b[h[20] + 449 * 12::12], bytes([0xf2, 0xf5, 1, 2, 3]))
        dmg1 = bank.u32(b, h[6] + 24 + 8)
        self.assertEqual(b[dmg1:dmg1 + 3], bytes([30, 40, 0xff]))
        self.assertEqual(bank.u32(b, h[6] + 48 + 8), 0xffffffff)
        self.assertEqual(struct.unpack_from("<3H", b, bank.u32(b, scripts + 4 * 0x297)), (3, 0x831d, 0xffff))
        self.assertEqual(struct.unpack_from("<3H", b, bank.u32(b, scripts + 4 * 0x2cb)), (3, 0x1c00, 0xffff))
        self.assertEqual(struct.unpack_from("<3H", b, bank.u32(b, scripts + 4 * 0x2cd)), (3, 0x1801, 0xffff))
        self.assertEqual(len(m), len(mot) + 400)
        for motion, record, k, channel in ((0x297, 32, 0, 24), (0x29a, 224, 43, 208)):
            pos = bank.u32(m, motion * 4)
            self.assertEqual(pos, len(mot) + record)
            self.assertEqual(bank.u32(m, pos + k * 4), len(mot) + channel)
            self.assertEqual(bank.u32(m, pos + 4), 0)
        with self.assertRaisesRegex(ValueError, "unmapped Helena tag throw sound"):
            tables.helena_poses(stock, mot, source, patch, {3: 1}, {0x1c00: 0x1c00})
        with self.assertRaisesRegex(ValueError, "overlap"):
            tables.helena_poses(stock, bytes(0x120000), source, patch, {3: 1}, {0x58: None, 0x1c00: 0x1c00})

    def test_rumble_matches_strike_damage_and_keeps_effect_pairs(self):
        x = bytearray(0x695a00)
        struct.pack_into("<I", x, 0x468698, 32)
        x[0x4686d4] = 2
        struct.pack_into("<10H", x, 32, 0xe6, 1, 2, 3, 4, 0xe7, 5, 6, 7, 8)
        v = bytearray(2300)
        struct.pack_into("<III", v, 0, 132, 132 + 8 * 232, 2100)
        struct.pack_into("<BB6xBB", v, 132 + 8 * 230 + 3, 3, 0, 3, 1)
        v[2135], v[2171] = 10, 30
        converted = bytearray(v)
        converted[2135] = 27
        converted[132 + 8 * 231 + 3] = 13
        self.assertEqual(tables.rumble_rows(x, [(0, v)], converted), struct.pack("<5H", 0xe6, 5, 6, 7, 8))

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
        self.assertEqual(tables.collision_rows(row(0x16e) + row(0xcc) + row(0x8e)), row(0x161) + row(0x89))

    def test_throw_cameras_translate_ops_and_renumber_moves(self):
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
        out = tables.throw_cameras(bytes(img), rows3, [0x40 + 0x10 * min(i, 3) for i in range(5)])
        nrows, nscr, n0, n1, n2, n3 = struct.unpack_from("<6I", out, 0)
        self.assertEqual((nrows, nscr, n0, n1, n2, n3), (2, 2, 1, 1, 0, 0))
        rows2 = [struct.unpack_from("<HHfhhHHHH", out, 24 + 20 * i) for i in range(2)]
        self.assertEqual([r[1] for r in rows2], [0x151, 0x151])
        self.assertEqual(rows2[0], (0, 0x151, 3.5, -1, -1, 3, 0, 0, 0x10))
        self.assertEqual(rows2[1], (0, 0x151, -3.5, -1, -1, 5, 0, 0x64, 0))
        offs = struct.unpack_from("<4I", out, 24 + 2 * 20)
        payload = out[24 + 2 * 20 + 16:]
        self.assertEqual(payload[offs[0]:offs[1]],
                         words(0x3000c, 4, 1, 0x3000a, 1, 0, 0x3000d, 0, 0, 0x20013, 0x3c, 0x10014))
        self.assertEqual(payload[offs[1]:offs[2]], words(0x10000, 0x3000d, 1, 0, 0x10014))
        self.assertEqual(payload[offs[2]:offs[3]], words(0x20001, 0, 0x20008, 10, 0x10009))
        self.assertEqual(payload[offs[3]:], words(0x10009))
        # move_map overrides Christie's move() renumbering for fighter-specific rows (Helena 0x1c1 -> 0x1c3).
        mapped = tables.throw_cameras(
            bytes(img), struct.pack("<HHfHHHH", 0, 0x1c1, 0.0, 3, 1, 0, 0),
            [0x40 + 0x10 * min(i, 3) for i in range(5)], move_map={0x1c1: 0x1c3})
        self.assertEqual(struct.unpack_from("<6I", mapped, 0), (1, 1, 0, 1, 0, 0))
        self.assertEqual(struct.unpack_from("<HH", mapped, 24), (0, 0x1c3))

    def test_sound_map_ignores_fighter_bank_cues_when_voting_common_sfx(self):
        def fake_bin(cues):
            hdr = [0] * bank.SECTIONS
            hdr[21] = 4 * bank.SECTIONS
            table = bytearray(4 * 1024)
            body = bytearray(struct.pack("<H", 0xffff))
            empty_off = hdr[21] + len(table)
            for i in range(1024):
                struct.pack_into("<I", table, 4 * i, empty_off)
            for idx, cue in cues.items():
                struct.pack_into("<I", table, 4 * idx, empty_off + len(body))
                body += struct.pack("<3H", 3, cue, 0xffff)
            return struct.pack(f"<{bank.SECTIONS}I", *hdr) + bytes(table) + bytes(body)

        shared = [
            (fake_bin({0: 0x56, 1: 0x56, 2: 0x1201}), fake_bin({0: 0x1a21, 1: 0x1a21, 2: 0x1301})),
            (fake_bin({0: 0x56}), fake_bin({0: 0x17})),
        ]
        self.assertEqual(bank.sound_map(shared, {3: 1}), {0x56: 0x17, 0x1201: 0x1301})

    def test_drop_command_records_removes_only_matching_moves_from_groups(self):
        # Three minimal DOA2U command records (read backwards): [u16 move, ACCEPT2, op 0x1c].
        buf = bytearray(32)
        h1 = len(buf)
        buf += bytes(16)            # room for 3 section 1 group pointers + terminator
        recs = []
        for mv in (0xe6, 0xe7, 0x131):
            at = len(buf)
            buf += struct.pack("<HBB", mv, bank.ACCEPT2, bank.NOP2)
            recs.append(at + 3)
        # g0 = [A, B, C, 0] and g1 = g0 + 4 = [B, C, 0] share a suffix; g2 = [C, 0] is unchanged.
        g0 = len(buf)
        buf += struct.pack("<4I", recs[0], recs[1], recs[2], 0)
        g1 = g0 + 4
        g2 = len(buf)
        buf += struct.pack("<2I", recs[2], 0)
        groups = [g0, g1, g2]
        struct.pack_into("<4I", buf, h1, *groups, 0)
        dropped = bank.drop_command_records(buf, h1, groups, set(recs), (0xe6, 0xe7))
        self.assertEqual(dropped, 2)
        p0, p1, p2 = struct.unpack_from("<3I", buf, h1)
        self.assertEqual(groups, [p0, p1, p2])
        self.assertEqual(struct.unpack_from("<2I", buf, p0), (recs[2], 0))
        self.assertEqual(struct.unpack_from("<2I", buf, p1), (recs[2], 0))
        self.assertEqual(p2, g2)
        self.assertEqual(struct.unpack_from("<2I", buf, p2), (recs[2], 0))

    def test_tag_throw_command_records_walk_as_66pkh_and_4pkh(self):
        rec66 = struct.pack("<H", 0x14f) + bank.TAG_THROW_66PKH
        ops66, acc66 = bank.walk(rec66, len(rec66) - 1, bank.ACCEPT2, bank.ARGS)
        self.assertEqual(bank.u16(rec66, acc66 - 2), 0x14f)
        self.assertEqual((rec66[ops66[0]], rec66[ops66[1]], rec66[ops66[-1]], len(ops66)), (0x26, 6, bank.HELD, 7))

        rec4 = struct.pack("<H", 0x150) + bank.TAG_THROW_4PKH
        ops4, acc4 = bank.walk(rec4, len(rec4) - 1, bank.ACCEPT2, bank.ARGS)
        self.assertEqual(bank.u16(rec4, acc4 - 2), 0x150)
        self.assertEqual((rec4[ops4[0]], rec4[ops4[1]], rec4[ops4[-1]], len(ops4)), (0x2a, 6, 4, 6))

    def test_pose_subtitles_decode_six_languages_and_both_continue_rows(self):
        image = bytearray(0x310000)
        cont = 0x30b4c0
        for table, first, partner in ((0x30afd8, 0xad, 0xf5), (0x30c7e8, 0xac, 0xf2)):
            for character in (20, 7):
                start = table - (0x800 if character == 20 else 0x400)
                struct.pack_into("<I", image, table + 4 * character, start)
                actions = list(range(first, first + 9)) if character == 20 else [0xab, partner]
                for i, action in enumerate(actions + [0xffff]):
                    struct.pack_into("<6IHH", image, start + i * 28, *([32] * 6), action, 1)
        image[32:37] = b"@+3.\0"
        texts = ["テスト", "test", "café", "über", "città", "¡sí!"]
        ptrs = []
        at = 64
        for lang, text in enumerate(texts):
            raw = text.encode("cp932" if lang == 0 else "cp1252") + b"\0"
            ptrs.append(at)
            image[at:at + len(raw)] = raw
            at += len(raw)
        struct.pack_into("<6I", image, cont, *ptrs)
        image[at:at + 5] = b"next\0"
        struct.pack_into("<6I", image, cont + 24, *([at] * 6))
        blob = tables.pose_subtitles(image, cont, 20)
        self.assertEqual([bank.u16(blob, i * 28 + 24) for i in (0, 9, 10, 19, 20, 21)],
                         [0xa8, 0x1c2, 0xa7, 0x1c1, 0x8319, 0x831a])
        row20 = struct.unpack_from("<6I", blob, 20 * 28)
        decoded = []
        for off in row20:
            end = blob.find(b"\0\0", off)
            while end != -1 and (end - off) % 2:
                end = blob.find(b"\0\0", end + 1)
            decoded.append(blob[off:end].decode("utf-16le"))
        self.assertEqual(decoded, texts)
        for i in range(22):
            if i == 20:
                continue
            for off in struct.unpack_from("<6I", blob, i * 28):
                self.assertEqual(blob[off:off + 10].decode("utf-16le"), "next\0" if i == 21 else "@+3.\0")
        bank.put16(image, bank.u32(image, 0x30afd8 + 7 * 4) + 28 + 24, 0xffff)
        with self.assertRaisesRegex(ValueError, "Helena"):
            tables.pose_subtitles(image, cont, 20)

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

    def test_reaction_map_matches_diverged_end_entry(self):
        rec2 = struct.pack("<HBB8xB3x", 0x2212, 0x9a, 9, 0x19)
        rec3 = struct.pack("<HBB8xB3x", 0x2212, 0xc9, 9, 0x19)
        x2 = bytearray(bank.T2 + 16 * bank.N2)
        for i in range(bank.N2):
            struct.pack_into("<H14x", x2, bank.T2 + 16 * i, 0x100 + i)
        x2[bank.T2 + 16 * 5:bank.T2 + 16 * 6] = rec2
        table3 = bytearray(16 * bank.N3)
        for i in range(bank.N3):
            struct.pack_into("<H14x", table3, 16 * i, 0x800 + i)
        table3[16 * 7:16 * 8] = rec3
        mapped, _ = bank.reaction_map(bytes(x2), bytes(table3))
        self.assertEqual(mapped[0x1e + 7], 0x1e + 5)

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

    def test_doa4_slope_throws_append_rows_scripts_sec6_motions_and_edges(self):
        # Minimal DOA2U BIN: 2 base moves + terminator in sec0, 2 rows in sec20, 1 row + sentinel in sec6, 1024 sec21 ptrs.
        hdr2 = [0] * bank.SECTIONS
        out2 = bytearray(4 * bank.SECTIONS)
        hdr2[0] = len(out2)
        out2 += struct.pack("<HBBBBBB", 1, 0, 0, 0, 0, 0, 0) * 2 + struct.pack("<HBBBBBB", 0x2000, 0, 0xff, 0xff, 0, 0, 0)
        hdr2[6] = len(out2)
        out2 += struct.pack("<f4sI4sfI", 0.9, b"\0" * 4, 0x10, b"\0" * 4, 5.0, 0)
        out2 += struct.pack("<f4sI4sfI", 0.0, b"\0" * 4, 0xffffffff, b"\0" * 4, 0.0, 0)
        hdr2[20] = len(out2)
        out2 += struct.pack("<6H", 10, 0, 0, 0, 0, 0) * 2
        hdr2[21] = len(out2)
        empty_scr = hdr2[21] + 4 * 1024
        out2 += struct.pack("<1024I", *([empty_scr] * 1024)) + struct.pack("<H", 0xffff)
        for i, off in enumerate(hdr2):
            struct.pack_into("<I", out2, 4 * i, off)

        # Minimal DOA2U MOT with 0x200 slots, all pointing at default record (1 channel).
        n_mots = 0x200
        def_rec = 4 * (n_mots + 1)
        def_ch = def_rec + 44 * 4
        mot2 = (struct.pack(f"<{n_mots + 1}I", *([def_rec] * n_mots), 0) +
                struct.pack("<44I", def_ch, *([0] * 43)) + struct.pack("<2H", 0x1111, 0x2222))

        # Minimal big-endian DOA4 BIN holding the 10 DOA4_SLOPE_MOVES rows (up to 0x23e), 5 sec6 rows, and 10 scripts.
        hdr4 = [0] * doa4.DOA4_SECTIONS
        out4 = bytearray(4 * doa4.DOA4_SECTIONS)
        hdr4[0] = len(out4)
        n4 = max(doa4.DOA4_SLOPE_MOVES) + 1
        sec0_4 = bytearray(10 * n4)
        sec20_4 = bytearray(16 * n4)
        s6_for = [0, 0, 1, 1, 2, 2, 3, 3, 4, 4]
        mot_ids = [0x1ee, 0x1ef, 0x1ec, 0x1ed, 0x1f0, 0x1f1, 0x1f2, 0x1f3, 0x1e6, 0x1e7]
        for idx, (mv4, mot_id, s6i) in enumerate(zip(doa4.DOA4_SLOPE_MOVES, mot_ids, s6_for)):
            cls = 4 if idx % 2 == 0 else 10
            struct.pack_into(">HHBBI", sec0_4, 10 * mv4, mot_id, 0, cls, s6i, 0)
            struct.pack_into(">8H", sec20_4, 16 * mv4, 30 + idx, 0, 0, 4 if cls == 4 else 0, 0, 0, 30 + idx, 0)
        out4 += sec0_4
        hdr4[6] = len(out4)
        dmg_lists = [b"\x28\xff", b"\x28\xff", b"\x01\x01\xff", b"\x14\xff", b"\x28\xff"]
        dmg_base = hdr4[6] + 24 * 5
        at_dmg = dmg_base
        for dmg in dmg_lists:
            out4 += struct.pack(">f4sI4sfI", 0.9, b"\0" * 4, at_dmg, b"\0" * 4, 5.0, 0)
            at_dmg += len(dmg)
        out4 += b"".join(dmg_lists)
        hdr4[20] = len(out4)
        out4 += sec20_4
        hdr4[21] = len(out4)
        scr4_table = bytearray(4 * 1024)
        scr4_body = bytearray()
        empty4 = hdr4[21] + len(scr4_table)
        scr4_body += struct.pack(">H", 0xffff)
        for i in range(1024):
            struct.pack_into(">I", scr4_table, 4 * i, empty4)
        # Script for 0x1ee exercises stripping 0x91(7) and mapping 0x1029 -> 0x1805 and 0x0065 -> 0x0017;
        # script for 0x1e7 exercises stripping 0x89(0, 5) and mapping 0x0008 -> 0x003f.
        for mot_id in mot_ids:
            struct.pack_into(">I", scr4_table, 4 * mot_id, empty4 + len(scr4_body))
            if mot_id == 0x1ee:
                scr4_body += struct.pack(">8H", 0x91, 7, 3, 0x1029, 3, 0x65, 0x4f, 0xffff)
            elif mot_id == 0x1e7:
                scr4_body += struct.pack(">7H", 0x89, 0, 5, 3, 0x8, 0x81, 0xffff)
            else:
                scr4_body += struct.pack(">3H", 3, 0x4, 0xffff)
        out4 += scr4_table + scr4_body
        for i, off in enumerate(hdr4):
            struct.pack_into(">I", out4, 4 * i, off)

        # Minimal big-endian DOA4 MOT with distinct 16-bit channel words for each of the 10 motions.
        mot4_idx = [0] * (n_mots + 1)
        mot4_body = bytearray()
        base4 = 4 * (n_mots + 1)
        def4 = base4
        mot4_body += struct.pack(">44I", *([0] * 44))
        for i in range(n_mots):
            mot4_idx[i] = def4
        for mot_id in mot_ids:
            rec_off = base4 + len(mot4_body)
            ch_off = rec_off + 44 * 4
            mot4_idx[mot_id] = rec_off
            mot4_body += struct.pack(">44I", ch_off, *([0] * 43))
            mot4_body += struct.pack(">2H", 0xaa00 | (mot_id & 0xff), 0x1234)
        mot4 = struct.pack(f">{n_mots + 1}I", *mot4_idx) + bytes(mot4_body)

        bin_out, mot_out, edges = doa4.doa4_slope_throws(bytes(out2), mot2, bytes(out4), mot4, {3: 1}, character=20)
        h_out = bank.header(bin_out)
        # 10 appended sec0 rows at indices 2..11 + terminator at 12.
        self.assertEqual(struct.unpack_from("<HBBBBBB", bin_out, h_out[0] + 8 * 2), (0x1ee, 0, 4, 1, 0, 0, 0))
        self.assertEqual(struct.unpack_from("<HBBBBBB", bin_out, h_out[0] + 8 * 9), (0x1f3, 7, 10, 4, 0, 0, 0))
        self.assertEqual(struct.unpack_from("<HBBBBBB", bin_out, h_out[0] + 8 * 11), (0x1e7, 7, 10, 5, 0, 0, 0))
        self.assertEqual(struct.unpack_from("<H", bin_out, h_out[0] + 8 * 12)[0], 0x2000)
        # Rebuilt sec6 has 1 original + 5 new rows + 0xffffffff sentinel, with valid damage lists.
        dmg_off = bank.u32(bin_out, h_out[6] + 24 * 3 + 8)
        self.assertEqual(bin_out[dmg_off:dmg_off + 3], b"\x01\x01\xff")
        self.assertEqual(bank.u32(bin_out, h_out[6] + 24 * 6 + 8), 0xffffffff)
        # Translated scripts stripped 0x91/0x89 and remapped sound cues.
        scr_1ee = bank.u32(bin_out, h_out[21] + 4 * 0x1ee)
        self.assertEqual(struct.unpack_from("<6H", bin_out, scr_1ee), (3, 0x1805, 3, 0x17, 0x4f, 0xffff))
        scr_1e7 = bank.u32(bin_out, h_out[21] + 4 * 0x1e7)
        self.assertEqual(struct.unpack_from("<4H", bin_out, scr_1e7), (3, 0x3f, 0x81, 0xffff))
        # Spliced MOT swapped BE channel words to LE at each slot.
        idx_out, _ = bank.mot_parts(mot_out)
        ch_1ee = bank.u32(mot_out, idx_out[0x1ee])
        self.assertEqual(struct.unpack_from("<2H", mot_out, ch_1ee), (0xaaee, 0x1234))
        # edges.bin has two 28-byte 4-phase rows for e1 (2) and e2 (4) -> fall (6) -> land (8) / fup (10).
        self.assertEqual(len(edges), 56)
        r0 = struct.unpack_from("<6H3fB3x", edges, 0)
        r1 = struct.unpack_from("<6H3fB3x", edges, 28)
        self.assertEqual(r0[:6], (20, 0x7f, 2, 6, 8, 10))
        self.assertEqual(r1[:6], (20, 0x7f, 4, 6, 8, 10))
        self.assertEqual((r0[6], r1[6]), (-1.5, 3.0))

    def test_scale_hold_damage_patches_sec7_in_place_and_rejects_bad_rows(self):
        h = [0] * bank.SECTIONS
        out = bytearray(4 * bank.SECTIONS)
        h[7] = len(out)
        # 3 sec7 rows + sentinel, followed by distinct 0xff-terminated damage lists.
        dmg_base = h[7] + 24 * 4
        out += struct.pack("<f4sI4sfI", 0.0, b"\0" * 4, dmg_base, b"\0" * 4, 0.0, 0)
        out += struct.pack("<f4sI4sfI", 0.0, b"\0" * 4, dmg_base + 2, b"\0" * 4, 0.0, 0)
        out += struct.pack("<f4sI4sfI", 0.0, b"\0" * 4, dmg_base + 4, b"\0" * 4, 0.0, 0)
        out += struct.pack("<f4sI4sfI", 0.0, b"\0" * 4, 0xffffffff, b"\0" * 4, 0.0, 0)
        out += bytes([25, 0xff, 45, 0xff, 20, 25, 0xff])

        patched = bank.scale_hold_damage(out, h, {1: (58,), 2: (28, 30)})
        self.assertEqual(patched, 2)
        self.assertEqual(bytes(out[dmg_base:]), bytes([25, 0xff, 58, 0xff, 28, 30, 0xff]))

        with self.assertRaises(ValueError):
            bank.scale_hold_damage(out, h, {1: (28, 30)})  # length mismatch
        with self.assertRaises(ValueError):
            bank.scale_hold_damage(out, h, {3: (58,)})     # out of range
        # Aliased dmg_off between two rows must be refused.
        struct.pack_into("<I", out, h[7] + 24 * 2 + 8, dmg_base + 2)
        with self.assertRaises(ValueError):
            bank.scale_hold_damage(out, h, {1: (58,)})
        # Overlapping suffix bytes between two distinct dmg_off pointers must also be refused.
        struct.pack_into("<I", out, h[7] + 24 * 2 + 8, dmg_base + 4)
        struct.pack_into("<I", out, h[7] + 24 * 1 + 8, dmg_base + 5)
        with self.assertRaises(ValueError):
            bank.scale_hold_damage(out, h, {1: (30,)})
        with self.assertRaises(ValueError):
            bank.scale_hold_damage(out, h, {2: (28, 30)})

    def test_command_list_converts_pages_holds_analog_and_drops_sidesteps(self):
        img = bytearray(0x100)

        def put_cstr(s, enc="ascii"):
            if s is None:
                return 0
            at = len(img)
            img.extend(s.encode(enc) + b"\x00")
            return at

        def put_seq(moves):
            if len(img) & 1:
                img.append(0)
            at = len(img)
            img.extend(struct.pack(f"<{1 + len(moves)}H", 0xffff, *moves))
            return at + 2 * len(moves)

        def make_entry(en, jp, sit, inp, alt, seqs=()):
            mvs = [put_seq(s) for s in seqs] + [0] * (6 - len(seqs))
            return struct.pack(
                "<11IB3x",
                put_cstr(en), put_cstr(jp, "cp932"), sit, put_cstr(inp), put_cstr(alt),
                *mvs[:6], 0,
            )

        # Page 0: crouching 0x36 -> 0x31 with P! -> 強P, running 0x31 -> 0x39, and dropped 2P+KPP.
        p0_rows = b"".join([
            make_entry("Dokuja-Bunsho", "毒蛇分掌", 0x36, "46P", "P!", [(0x14e,)]),
            make_entry("Jakei-Sototsu", "蛇形歩双突", 0x00, "2P+KPP", "2P!PP", [(0x149,)]),
            make_entry("Kacchi-Shu", "滑地襲", 0x31, "2_K", None, [(0x140,)]),
        ])
        # Page 5 (DOA2U page 4): Mid Kick Hold 0x0e and Anti-air Kick Hold 0x14 rewrite 4F -> 6F.
        p5_rows = b"".join([
            make_entry("Ryutsui-Ren-Kyaku", "龍墜連脚", 0x0e, "4F", None, [(0x182,)]),
            make_entry("Suisha-Rakushu", "水車落蹴撃", 0x14, "4F", None, [(0x18e,)]),
        ])
        # Page 6 (DOA2U page 5): Ground attack 8P+K (sit 0x0a) stays!
        p6_rows = make_entry("Toku-Jasen", "騰空蛇穿手", 0x0a, "8P+K", "8F+P+K", [(0xb5,)])
        # Page 7 (DOA2U page 6): 3P+K stays; Jakeiho 8P+K + unnamed continuation PP are dropped; Appeal stays.
        p7_rows = b"".join([
            make_entry("Zenten-Shin", "前転身", 0x00, "3P+K", "3P!", [(0xf0,)]),
            make_entry("Jakeiho", "蛇形歩", 0x00, "8P+K", "8P!", [(0xf3,), (0xf4,)]),
            make_entry(None, None, 0x00, "PP", None),
            make_entry("Appeal", "アピール", 0x00, "464F+P+K", None, [(0xec,)]),
        ])

        running_labels = ["テスト走行", "Run EN", "café", "über", "città", "¡sí!"]
        lang_tbls = []
        for lang, label in enumerate(running_labels):
            str_va = put_cstr(label, "cp932" if lang == 0 else "cp1252")
            while len(img) % 4:
                img.append(0)
            lang_tbls.append(len(img))
            slots = [0] * 7
            slots[tables.COMMAND_SIT_RUNNING_SLOT] = str_va
            img.extend(struct.pack("<7I", *slots))
        while len(img) % 4:
            img.append(0)
        sit_tables = len(img)
        img.extend(struct.pack("<6I", *lang_tbls))

        while len(img) % 4:
            img.append(0)
        page_addrs = [0] * 8
        for idx, blob in ((0, p0_rows), (5, p5_rows), (6, p6_rows), (7, p7_rows)):
            page_addrs[idx] = len(img)
            img.extend(blob)
        pages_ptr = len(img)
        img.extend(struct.pack("<8I", *page_addrs))
        counts_ptr = len(img)
        img.extend(struct.pack("<8I", 3, 0, 0, 0, 0, 2, 1, 4))

        with self.assertRaisesRegex(ValueError, "sit_tables"):
            tables.command_list(bytes(img), pages_ptr, counts_ptr)

        out = tables.command_list(bytes(img), pages_ptr, counts_ptr, sit_tables=sit_tables)
        counts = list(out[:7])
        flags = out[7]
        page_offs = struct.unpack_from("<7I", out, 8)
        title_off = struct.unpack_from("<I", out, 36)[0]
        running_offs = struct.unpack_from("<6I", out, 40)
        self.assertEqual(counts, [2, 0, 0, 0, 2, 1, 2])
        self.assertEqual(flags, 1)
        self.assertEqual(page_offs[0], tables.COMMAND_LIST_HEADER_RUNNING)
        self.assertEqual(page_offs[1:4], (0, 0, 0))

        def rd_wstr(off):
            if not off:
                return None
            chars, pos = [], off
            while True:
                c = struct.unpack_from("<H", out, pos)[0]
                if c == 0:
                    return "".join(chars)
                chars.append(chr(c))
                pos += 2

        self.assertEqual(rd_wstr(title_off), "CHRISTIE")
        self.assertEqual([rd_wstr(o) for o in running_offs], running_labels)
        # Page 0[0]: Dokuja-Bunsho sit 0x36->0x31, alt P!->強P, move 0x14e->0x141.
        e0 = struct.unpack_from("<11IB", out, page_offs[0])
        self.assertEqual((rd_wstr(e0[0]), rd_wstr(e0[1]), e0[2], rd_wstr(e0[3]), rd_wstr(e0[4])),
                         ("Dokuja-Bunsho", "毒蛇分掌", 0x31, "46P", "強P"))
        self.assertEqual(struct.unpack_from("<2H", out, e0[5] - 2), (0xffff, bank.move(0x14e)))
        # Page 0[1]: Kacchi-Shu sit 0x31->0x39 (2P+KPP was dropped).
        e1 = struct.unpack_from("<11IB", out, page_offs[0] + 48)
        self.assertEqual((rd_wstr(e1[0]), e1[2], rd_wstr(e1[3])), ("Kacchi-Shu", tables.COMMAND_SIT_RUNNING, "2_K"))
        # Page 4 (DOA3 page 5): both kick holds rewritten 4F -> 6F.
        h0 = struct.unpack_from("<11IB", out, page_offs[4])
        h1 = struct.unpack_from("<11IB", out, page_offs[4] + 48)
        self.assertEqual((rd_wstr(h0[3]), rd_wstr(h1[3])), ("6F", "6F"))
        # Page 5 (DOA3 page 6): Ground attack 8P+K kept with sit 0x0a.
        g0 = struct.unpack_from("<11IB", out, page_offs[5])
        self.assertEqual((rd_wstr(g0[0]), g0[2], rd_wstr(g0[3]), rd_wstr(g0[4])),
                         ("Toku-Jasen", 0x0a, "8P+K", "8F+P+K"))
        # Page 6 (DOA3 page 7): Zenten-Shin and Appeal kept; Jakeiho 8P+K and 2P+K dropped.
        s0 = struct.unpack_from("<11IB", out, page_offs[6])
        s1 = struct.unpack_from("<11IB", out, page_offs[6] + 48)
        self.assertEqual((rd_wstr(s0[0]), rd_wstr(s0[4])), ("Zenten-Shin", "3強P"))
        self.assertEqual(rd_wstr(s1[0]), "Appeal")

        # Without running entries or sit_tables, legacy 40-byte header (flags = 0) still works.
        no_run_counts = len(img)
        img.extend(struct.pack("<8I", 2, 0, 0, 0, 0, 0, 0, 0))
        legacy = tables.command_list(bytes(img), pages_ptr, no_run_counts)
        self.assertEqual((legacy[0], legacy[7], struct.unpack_from("<I", legacy, 8)[0]),
                         (1, 0, tables.COMMAND_LIST_HEADER))


class ModelTests(unittest.TestCase):
    def test_turned_bones_swap_axes_and_resting_ones_do_not(self):
        self.assertEqual(model.turn((1.0, 2.0, 3.0), 0), (1.0, 2.0, 3.0))
        self.assertEqual(model.turn((1.0, 2.0, 3.0), 4), (-3.0, 2.0, 1.0))
        for bone, matrix in model.C.items():       # every one is a proper rotation (R^T R = I, det = +1)
            prod = [[sum(matrix[k][i] * matrix[k][j] for k in range(3)) for j in range(3)] for i in range(3)]
            self.assertEqual(prod, [[1, 0, 0], [0, 1, 0], [0, 0, 1]], bone)
            a, b, c = matrix
            det = (a[0] * (b[1] * c[2] - b[2] * c[1])
                   - a[1] * (b[0] * c[2] - b[2] * c[0])
                   + a[2] * (b[0] * c[1] - b[1] * c[0]))
            self.assertEqual(det, 1, bone)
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
    def test_only_installed_christie_remembers_the_doa3_source(self):
        with tempfile.TemporaryDirectory() as root, mock.patch.object(importer, "ROOT", root):
            os.mkdir(os.path.join(root, "tools"))
            open(os.path.join(root, "tools", "optional_discs.py"), "wb").close()
            open(os.path.join(root, "DOA2.xbe"), "wb").close()
            discs = mock.Mock()
            with mock.patch.dict("sys.modules", optional_discs=discs), \
                    mock.patch.object(importer, "convert", return_value=({}, {})), \
                    mock.patch.object(importer, "write_outputs"):
                importer.main([root, "--disc", root, "--out", os.path.join(root, "custom")])
                discs.remember_discs.assert_not_called()
                # A slope-throw rebuild reuses the saved disc: choosing it was not the player's doing.
                importer.main([root, "--disc", root, "--replacing", "none"])
                discs.remember_discs.assert_not_called()
                importer.main([root, "--disc", root])
                discs.remember_discs.assert_called_once_with(root, {"doa3": os.path.realpath(root)})

    def test_a_slope_throw_rebuild_gives_way_to_a_newer_import(self):
        import optional_discs

        rebuilt = {"christie.bin": b"rebuilt", "edges.bin": b"rebuilt"}
        for case, newer, expected in (
                ("nothing newer", None, rebuilt),
                ("newer files", {"christie.bin": b"newer"}, {"christie.bin": b"newer"}),
                ("the same files again", {"christie.bin": b"first"}, {"christie.bin": b"first"})):
            with self.subTest(case), tempfile.TemporaryDirectory() as root, mock.patch.object(importer, "ROOT", root):
                out = os.path.join(root, "private", "christie")
                os.makedirs(os.path.join(root, "tools"))
                for name in (os.path.join("tools", "import_christie.py"), "DOA2.xbe"):
                    open(os.path.join(root, name), "wb").close()
                core = {"voice.afs": b"voice", "cos00.xpr": b"costume"}
                importer.write_outputs(out, {"christie.bin": b"first", **core})
                os.utime(os.path.join(out, "christie.bin"), (1, 1))

                def convert(*_discs):  # the player's own import finishes while this one converts
                    if newer:
                        importer.write_outputs(out, newer)
                    return rebuilt, {}

                locked = []
                lock = optional_discs.christie_install_lock
                identity = optional_discs._christie_identity

                @contextlib.contextmanager
                def watched_lock(folder):
                    with lock(folder):
                        locked.append(True)
                        yield
                        locked.pop()

                def watched_identity(folder):
                    self.assertTrue(locked)  # an import halfway through its files has the lock
                    return identity(folder)

                output = io.StringIO()
                with mock.patch.object(importer, "convert", convert), \
                        mock.patch.object(optional_discs, "christie_install_lock", watched_lock), \
                        mock.patch.object(optional_discs, "_christie_identity", watched_identity), \
                        mock.patch.object(optional_discs, "_doa3_supports_christie", return_value=True), \
                        contextlib.redirect_stdout(output):
                    code = optional_discs._import_christie_slope_throws(
                        root, root, lambda command: importer.main(command[2:]), {"doa3": root}, disc_dir=root)
                self.assertEqual(code, 0)
                installed = {}
                for name in os.listdir(out):
                    with open(os.path.join(out, name), "rb") as file:
                        installed[name] = file.read()
                self.assertEqual(installed, {**core, **expected})
                if newer:
                    self.assertEqual(output.getvalue().count("\n"), 1)
                    self.assertIn("changed while", output.getvalue())

    def test_a_refresh_without_the_doa4_disc_keeps_only_current_slope_throws(self):
        import game_process
        import optional_discs

        lock = game_process.christie_install_lock
        throws = {"christie.bin": b"throws", "christie.mot": b"throws", "edges.bin": b"throws"}
        base = {"christie.bin": b"base", "christie.mot": b"base", "command_list.bin": b"new"}
        current = {name: hashlib.sha256(data).hexdigest() for name, data in throws.items()}
        for case, results, half_done, expected in (
                ("current", current, {}, {**throws, "command_list.bin": b"new"}),
                ("outdated", {**current, "christie.mot": "0" * 64}, {}, base),
                ("broken by another import first", current, {"christie.mot": b"half"}, base)):
            with self.subTest(case), tempfile.TemporaryDirectory() as root, mock.patch.object(importer, "ROOT", root):
                out = os.path.join(root, "private", "christie")
                os.makedirs(os.path.join(root, "tools"))
                for name in (os.path.join("tools", "import_christie.py"), "DOA2.xbe"):
                    open(os.path.join(root, name), "wb").close()
                importer.write_outputs(out, {**throws, "command_list.bin": b"old"})

                @contextlib.contextmanager
                def lock_after_another_import(folder):
                    with lock(folder):
                        importer.write_outputs(out, half_done)
                        yield

                with mock.patch.object(importer, "convert", return_value=(base, {})), \
                        mock.patch.object(importer, "RESULTS_DOA4", results), \
                        mock.patch.object(optional_discs, "_christie_disc_dir", return_value=root), \
                        mock.patch.object(game_process, "christie_install_lock", lock_after_another_import), \
                        contextlib.redirect_stdout(io.StringIO()):
                    code = optional_discs._import_christie(root, root, lambda command: importer.main(command[2:]))
                self.assertEqual(code, 0)
                installed = {}
                for name in os.listdir(out):
                    with open(os.path.join(out, name), "rb") as file:
                        installed[name] = file.read()
                self.assertEqual(installed, expected)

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

    def test_malformed_afs_raises_value_error(self):
        cases = (
            b"AFS\0" + struct.pack("<I", 0),                              # zero entries
            b"AFS\0" + struct.pack("<I", 999999),                         # huge count
            b"AFS\0" + struct.pack("<I", 2) + b"\0" * 4,                  # truncated table
            b"AFS\0" + struct.pack("<IIII", 1, 0x800, 4, 0) + b"\0" * 4,  # truncated names
        )
        with tempfile.TemporaryDirectory() as disc:
            for i, raw in enumerate(cases):
                name = f"bad{i}.afs"
                with open(os.path.join(disc, name), "wb") as file:
                    file.write(raw)
                with self.assertRaises(ValueError):
                    importer.Afs(Folder(disc), name)

    def test_write_outputs_replaces_files_and_removes_stale(self):
        with tempfile.TemporaryDirectory() as out:
            with open(os.path.join(out, "a.bin"), "wb") as file:
                file.write(b"old")
            with open(os.path.join(out, "edges.bin"), "wb") as file:
                file.write(b"stale")
            importer.write_outputs(out, {"a.bin": b"new", "b.bin": b"two"}, remove_stale=("edges.bin",))
            with open(os.path.join(out, "a.bin"), "rb") as file:
                self.assertEqual(file.read(), b"new")
            with open(os.path.join(out, "b.bin"), "rb") as file:
                self.assertEqual(file.read(), b"two")
            self.assertFalse(os.path.exists(os.path.join(out, "edges.bin")))

    def test_write_outputs_rolls_back_prior_files_when_replace_fails_mid_publish(self):
        with tempfile.TemporaryDirectory() as out:
            for name, content in (("a.bin", b"old-a"), ("b.bin", b"old-b"), ("edges.bin", b"old-edge")):
                with open(os.path.join(out, name), "wb") as file:
                    file.write(content)
            real_replace = os.replace

            def fail_on_b_publish(src, dst):
                if os.path.basename(dst) == "b.bin" and os.path.basename(src).endswith(".tmp"):
                    raise PermissionError("locked during swap")
                return real_replace(src, dst)

            with mock.patch("os.replace", side_effect=fail_on_b_publish):
                with self.assertRaises(PermissionError):
                    importer.write_outputs(
                        out,
                        {"a.bin": b"new-a", "c.bin": b"new-c", "b.bin": b"new-b"},
                        remove_stale=("edges.bin",),
                    )
            self.assertEqual(sorted(os.listdir(out)), ["a.bin", "b.bin", "edges.bin"])
            with open(os.path.join(out, "a.bin"), "rb") as file:
                self.assertEqual(file.read(), b"old-a")
            with open(os.path.join(out, "b.bin"), "rb") as file:
                self.assertEqual(file.read(), b"old-b")
            with open(os.path.join(out, "edges.bin"), "rb") as file:
                self.assertEqual(file.read(), b"old-edge")

            def fail_on_stale_backup(src, dst):
                if os.path.basename(src) == "edges.bin" and os.path.basename(dst).endswith(".bak"):
                    raise PermissionError("stale locked")
                return real_replace(src, dst)

            with mock.patch("os.replace", side_effect=fail_on_stale_backup):
                with self.assertRaises(PermissionError):
                    importer.write_outputs(
                        out,
                        {"a.bin": b"new-a", "c.bin": b"new-c"},
                        remove_stale=("edges.bin",),
                    )
            self.assertEqual(sorted(os.listdir(out)), ["a.bin", "b.bin", "edges.bin"])
            with open(os.path.join(out, "a.bin"), "rb") as file:
                self.assertEqual(file.read(), b"old-a")
            with open(os.path.join(out, "edges.bin"), "rb") as file:
                self.assertEqual(file.read(), b"old-edge")

    def test_write_outputs_keeps_marker_when_rollback_fails(self):
        with tempfile.TemporaryDirectory() as out:
            with open(os.path.join(out, "a.bin"), "wb") as file:
                file.write(b"old-a")
            with open(os.path.join(out, "b.bin"), "wb") as file:
                file.write(b"old-b")
            real_replace = os.replace

            def fail_publish_and_rollback(src, dst):
                if os.path.basename(dst) == "b.bin" and os.path.basename(src).endswith(".tmp"):
                    raise PermissionError("locked during swap")
                if os.path.basename(dst) == "a.bin" and os.path.basename(src).endswith(".bak"):
                    raise PermissionError("rollback failed")
                return real_replace(src, dst)

            with mock.patch("os.replace", side_effect=fail_publish_and_rollback):
                with self.assertRaises(PermissionError):
                    importer.write_outputs(out, {"a.bin": b"new-a", "b.bin": b"new-b"})
            self.assertTrue(os.path.isfile(os.path.join(out, importer.INSTALL_MARKER)))

    def test_write_outputs_preserves_preexisting_marker_on_staging_failure(self):
        with tempfile.TemporaryDirectory() as out:
            marker = os.path.join(out, importer.INSTALL_MARKER)
            with open(marker, "wb"):
                pass
            with mock.patch("tempfile.mkstemp", side_effect=OSError("disk full")):
                with self.assertRaises(OSError):
                    importer.write_outputs(out, {"a.bin": b"new-a"})
            self.assertTrue(os.path.isfile(marker))

    def test_main_refuses_install_output_when_game_is_running(self):
        with tempfile.TemporaryDirectory() as root:
            out = os.path.join(root, "private", "christie")
            with mock.patch.object(importer, "ROOT", root), \
                    mock.patch("game_process.refuse_if_running", return_value=True) as refuse:
                self.assertEqual(importer.main(["doa3.iso", "--out", out]), RUNNING_EXIT)
            refuse.assert_called_once_with(root)

    def test_main_rechecks_running_game_under_lock_before_writing_outputs(self):
        with tempfile.TemporaryDirectory() as root:
            disc = os.path.join(root, "private", "play-disc")
            os.makedirs(disc, exist_ok=True)
            with open(os.path.join(disc, "DOA2.xbe"), "wb") as file:
                file.write(b"XBEH")
            out = os.path.join(root, "private", "christie")
            fake_src = mock.MagicMock()
            # Game is idle at start, then starts during conversion before write_outputs runs.
            with mock.patch.object(importer, "ROOT", root), \
                    mock.patch("game_process.refuse_if_running", side_effect=[False, True]) as refuse, \
                    mock.patch.object(importer, "open_source", return_value=fake_src), \
                    mock.patch.object(importer, "convert", return_value=({"a.bin": b"data"}, {})), \
                    mock.patch.object(importer, "write_outputs") as write_out:
                self.assertEqual(importer.main(["doa3.iso", "--disc", disc, "--out", out]), RUNNING_EXIT)
            self.assertEqual(refuse.call_count, 2)
            write_out.assert_not_called()
            self.assertTrue(os.path.isfile(os.path.join(root, "private", ".christie.lock")))

    def test_another_executable_is_refused(self):
        loaded = importer.image(xbe_image({0: b"table"}, base=0x10000))
        self.assertEqual(loaded[0x10400:0x10405], b"table")
        for wrong in (loaded, bytes(0x300000)):
            with self.assertRaises(ValueError):
                importer.doa3_tables(wrong)
        with self.assertRaises(ValueError):
            importer.image(b"not an executable")

    def test_a_section_past_an_xbox_memory_is_refused_before_allocating(self):
        xbe = bytearray(xbe_image({0: b"table"}, base=0x10000))
        struct.pack_into("<I", xbe, 0x238 + 8, 0xfff00000)  # the second section's virtual size
        with mock.patch.object(importer, "bytearray", create=True, side_effect=AssertionError("allocated")), \
                self.assertRaises(ValueError):
            importer.image(bytes(xbe))

    def test_it_stops_without_the_built_disc(self):
        with tempfile.TemporaryDirectory() as empty, self.assertRaises(SystemExit) as stop:
            importer.main([empty, "--disc", empty, "--out", os.path.join(empty, "out")])
        self.assertIn("build the game first", str(stop.exception))
        self.assertFalse(os.path.exists(os.path.join(empty, "out")))

    def test_positional_and_flag_doa4_cannot_both_be_passed(self):
        with tempfile.TemporaryDirectory() as empty, self.assertRaises(SystemExit) as stop:
            importer.main([empty, empty, "--doa4", empty, "--disc", empty])
        self.assertEqual(stop.exception.code, 2)

    def test_patch_6fk_turns_front_and_sets_hit1_stun(self):
        hdr = [0] * bank.SECTIONS
        out = bytearray(4 * bank.SECTIONS)
        # Minimal sec 2 (1 hit slot with 0x80/0x84 front standing stumble reactions)
        hdr[2] = len(out)
        out += struct.pack("<12H", 0x80, 0x64, 0x3, 0x84, 0x64,
                           0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0x1a6, 0x1af) + bytes(12)
        # Minimal sec 21 (1024 script pointers; mot 0xed has op 0x21(5), 0x21(6), 0x28(0xb4), 0x45(0xb4, 0xa))
        hdr[21] = len(out)
        empty_scr = hdr[21] + 4 * 1024
        scr_off = empty_scr + 2
        ptrs = [empty_scr] * 1024
        ptrs[0xed] = scr_off
        out += struct.pack("<1024I", *ptrs)
        out += struct.pack("<H", 0xffff)
        out += struct.pack("<12H", 0x21, 5, 0x21, 6, 0x28, 0xb4, 0x1, 0x2a, 0x45, 0xb4, 0xa, 0xffff)
        for i, off in enumerate(hdr):
            struct.pack_into("<I", out, 4 * i, off)
        lengths = {0x1: 1, 0x21: 1, 0x28: 1, 0x45: 2}
        bank.patch_6fk(out, hdr, lengths, hit1_slot=0)
        ops = [(op, a) for _, op, a in bank.scripts(out, hdr, lengths)[scr_off]]
        self.assertEqual(
            ops, [(0x21, [5]), (0x21, [6]), (0x6666, []), (0x6666, []), (0x1, [0x2a]), (0x45, [0, 0xa])])
        self.assertEqual(bank.u16(out, hdr[2]), 0x40)
        self.assertEqual(bank.u16(out, hdr[2] + 6), 0x40)
        self.assertEqual(bank.u16(out, hdr[2] + 2), 0x64)

    def test_resolve_reaction_override_handles_per_column_and_scalar_maps(self):
        overrides = {0x88: {2: 0x1}, 0x22f: 0x40}
        self.assertIsNone(bank.resolve_reaction_override(None, 0x88, 2))
        self.assertEqual(bank.resolve_reaction_override(overrides, 0x88, 2), 0x1)
        self.assertIsNone(bank.resolve_reaction_override(overrides, 0x88, 0))
        self.assertEqual(bank.resolve_reaction_override(overrides, 0x22f, 5), 0x40)
        self.assertEqual(bank.resolve_reaction_override(overrides, 0x22f, 7), 0x40)
        self.assertIsNone(bank.resolve_reaction_override(overrides, 0x230, 0))

    def test_christie_reaction_overrides_cover_guard_breaks_and_ground_reactions(self):
        ov = importer.REACTION_OVERRIDES
        self.assertEqual(ov[0x88][2], 0x1)
        self.assertEqual(ov[0x8a][2], 0x1)
        self.assertEqual(ov[0x22f], {5: 0x40, 7: 0x40})
        self.assertEqual(ov[0x16a], {0: 0x14c, 1: 0x14e, 3: 0x14c, 4: 0x14e})
        self.assertEqual(ov[0x231][3], 0x82)
        self.assertEqual(ov[0x234], {10: 0x18c, 11: 0x18d})

    def test_extra_voice_cues_exclude_common_sfx_and_drop_0x58(self):
        self.assertTrue(all(cue >= 0x1000 for cue in importer.EXTRA_VOICE_CUES))
        self.assertEqual(importer.COMMON_SOUND_OVERRIDES, {0x4e: 0x4e, 0x58: None})

    def test_convert_bin_drops_none_mapped_sfx_without_touching_7k_voice(self):
        # Minimal DOA3 fighter BIN with a 4F hold record (required by convert_bin)
        # and a 7K-style script playing 0x1e, 0x1f0c, 0x18, 0x58, 0x4e.
        n_moves = 0x76
        hdr = [0] * bank.SECTIONS
        out = bytearray(4 * bank.SECTIONS)
        hdr[0] = len(out)
        out += bytes(8 * (n_moves + 1))
        hdr[1] = len(out)
        out += bytes(8)                             # 1 group pointer + 0 terminator
        rec_at = len(out)
        out += struct.pack("<HBBBB", 0x74, bank.ACCEPT3, bank.BACK, bank.HELD, bank.NOP2)
        grp_at = len(out)
        out += struct.pack("<2I", rec_at + 4, 0)
        struct.pack_into("<I", out, hdr[1], grp_at)
        for sec in (2, 3, 4, 5, 30, 32):
            hdr[sec] = len(out)
        out += bytes(4)
        hdr[8] = len(out)
        out += bytes(12) + b"\xff\0\0\0"
        hdr[20] = len(out)
        out += bytes(12 * n_moves)
        hdr[21] = len(out)
        empty_scr = hdr[21] + 4 * 1024
        scr_off = empty_scr + 2
        ptrs = [empty_scr] * 1024
        ptrs[0x50] = scr_off
        out += struct.pack("<1024I", *ptrs)
        out += struct.pack("<H", 0xffff)
        out += struct.pack("<11H", 3, 0x1e, 3, 0x1f0c, 3, 0x18, 3, 0x58, 3, 0x4e, 0xffff)
        for i, off in enumerate(hdr):
            struct.pack_into("<I", out, 4 * i, off)
        donor3 = bytearray(4 * 34)
        for i in range(34):
            struct.pack_into("<I", donor3, 4 * i, len(donor3))
        donor3_0 = len(donor3)
        struct.pack_into("<I", donor3, 0, donor3_0)
        donor3 += bytes(8 * (n_moves + 1))
        struct.pack_into("<I", donor3, 4 * 20, len(donor3))
        donor3 += bytes(12 * n_moves)
        donor2 = bytearray(donor3)
        tbl = bank.Tables.__new__(bank.Tables)
        tbl.donor3, tbl.donor2 = bytes(donor3), bytes(donor2)
        tbl.reactions = {}
        tbl.records3 = [bytes(12) + b"\xff\0\0\0"] * bank.N3
        tbl.launch_rows = {}
        tbl.launches3 = b""
        tbl.extra_launches = bytearray()
        tbl.lengths = {3: 1}
        tbl.sounds = {0x1e: 0x1e, 0x18: 0x18, **importer.COMMON_SOUND_OVERRIDES}
        tbl.notes = bank.Counter()

        converted = bank.convert_bin(bytes(out), tbl)
        h = bank.header(converted)
        ops = [(op, a) for _, op, a in bank.scripts(converted, h, tbl.lengths)[bank.u32(converted, h[21] + 4 * 0x50)]]
        self.assertEqual(ops, [(3, [0x1e]), (3, [0x180c]), (3, [0x18]), (0x6666, []), (0x6666, []), (3, [0x4e])])
        self.assertEqual(tbl.notes["sound cues removed"], 1)


if __name__ == "__main__":
    unittest.main()
