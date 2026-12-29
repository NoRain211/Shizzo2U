# SPDX-License-Identifier: GPL-3.0-or-later
import contextlib
import io
import json
import os
import struct
import subprocess
import tempfile
import unittest
from unittest import mock
from pathlib import Path
from types import SimpleNamespace

import import_soundtrack as soundtrack


def xdvdfs_image(path, files, base=0):
    """A tiny Xbox disc image: a root directory holding files {name: bytes} and SOUND/<name> for paths with '/'."""
    sector = soundtrack.SECTOR
    image = bytearray(base + 40 * sector)
    data_at = 36

    def directory(entries):
        """entries: [(name, sector, size, is_dir)] as a right-leaning tree."""
        table = bytearray()
        for i, (name, start, size, is_dir) in enumerate(entries):
            raw = name.encode()
            length = 14 + len(raw)
            length += (-length) % 4
            right = (len(table) + length) // 4 if i + 1 < len(entries) else 0
            table += struct.pack("<HHIIBB", 0, right, start, size, 0x10 if is_dir else 0x80, len(raw)) + raw
            table += b"\xff" * (length - 14 - len(raw))
        return bytes(table)

    root, sub = [], []
    for name, content in files.items():
        start = data_at
        data_at += (len(content) + sector - 1) // sector
        image[base + start * sector:base + start * sector + len(content)] = content
        if "/" in name:
            sub.append((name.split("/")[1], start, len(content), False))
        else:
            root.append((name, start, len(content), False))
    if sub:
        table = directory(sub)
        image[base + 34 * sector:base + 34 * sector + len(table)] = table
        root.append(("SOUND", 34, len(table), True))
    table = directory(root)
    image[base + 33 * sector:base + 33 * sector + len(table)] = table
    image[base + 32 * sector:base + 32 * sector + 28] = soundtrack.MAGIC + struct.pack("<II", 33, len(table))
    with open(path, "wb") as file:
        file.write(image)


def afs(entries):
    head = b"AFS\0" + struct.pack("<I", len(entries))
    offset, body, table = 2048, b"", b""
    for entry in entries:
        table += struct.pack("<II", offset, len(entry))
        body += entry + bytes((-len(entry)) % 2048)
        offset += len(entry) + (-len(entry)) % 2048
    head += table
    return head + bytes(2048 - len(head)) + body


def xbe_image(blobs, base=0x40000000):
    """An XBE whose data section holds blobs {offset in it: bytes}: a table's address
    is base + 0x400 + offset."""
    size = 0x400 + max(offset + len(blob) for offset, blob in blobs.items())
    data = bytearray(size)
    data[:4] = b"XBEH"
    struct.pack_into("<I", data, 0x104, base)
    struct.pack_into("<II", data, 0x11C, 2, base + 0x200)
    struct.pack_into("<IIIII", data, 0x200, 0, base, 0x400, 0, 0x400)
    struct.pack_into("<IIIII", data, 0x238, 0, base + 0x400, size - 0x400, 0x400, size - 0x400)
    for offset, blob in blobs.items():
        data[0x400 + offset:0x400 + offset + len(blob)] = blob
    return bytes(data)


def ctr_image(path, files, encrypted=False):
    """A tiny Nintendo 3DS card image whose RomFS holds files {"folder/name" or "name": bytes}."""
    def name(text):
        raw = text.encode("utf-16-le")
        return struct.pack("<I", len(raw)) + raw + bytes((-len(raw)) % 4)

    folders = sorted({n.split("/")[0] for n in files if "/" in n})
    dirs, dir_at = bytearray(), {}
    dirs += struct.pack("<5I", 0, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF) + name("")
    for folder in folders:
        dir_at[folder] = len(dirs)
        dirs += struct.pack("<5I", 0, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF) + name(folder)
    for i, folder in enumerate(folders):  # the root's children, each the next one's sibling
        struct.pack_into("<I", dirs, 8 if i == 0 else dir_at[folders[i - 1]] + 4, dir_at[folder])
    table, data, last = bytearray(), bytearray(), {}
    for path_in, content in files.items():
        folder, _, leaf = path_in.rpartition("/")
        owner = dir_at.get(folder, 0)
        if owner in last:
            struct.pack_into("<I", table, last[owner] + 4, len(table))
        else:
            struct.pack_into("<I", dirs, owner + 12, len(table))
        last[owner] = len(table)
        table += struct.pack("<IIQQI", owner, 0xFFFFFFFF, len(data), len(content), 0xFFFFFFFF) + name(leaf)
        data += content + bytes((-len(content)) % 16)
    level = struct.pack("<10I", 0x28, 0, 0, 0x28, len(dirs), 0, 0, 0x28 + len(dirs), len(table),
        0x28 + len(dirs) + len(table)) + dirs + table + data
    image = bytearray(0x6000 + len(level))
    image[0x100:0x104] = b"NCSD"
    struct.pack_into("<II", image, 0x120, 0x4000 // 0x200, (len(image) - 0x4000) // 0x200 + 1)
    image[0x4100:0x4104] = b"NCCH"
    image[0x418F] = 0 if encrypted else 4
    struct.pack_into("<I", image, 0x41B0, 0x1000 // 0x200)  # the RomFS, from the partition's start
    image[0x5000:0x5004] = b"IVFC"
    struct.pack_into("<I", image, 0x5008, 0x20)             # the master hash: level 3 is a page on
    image[0x6000:] = level
    with open(path, "wb") as file:
        file.write(image)


def cwav(channels, rate=32000, loop_start=None, coefficients=(0, 0)):
    """A BCWAV of DSP-ADPCM: channels is each one's [(predictor and scale byte, 14 nibbles)] frames."""
    frames = 14 * len(channels[0])
    info = bytearray(struct.pack("<BBHIII", 2, loop_start is not None, 0, rate, loop_start or 0, frames))
    info += bytes(4)                                   # to 0x1c of the block: the channel table
    table = struct.pack("<I", len(channels))
    per_channel, body = 0x14 + 0x2E, bytearray()
    for i in range(len(channels)):
        table += struct.pack("<HHI", 0x7100, 0, 4 + 8 * len(channels) + per_channel * i)
    block = bytearray()
    for frames_of in channels:
        block += struct.pack("<HHIHHII", 0x1F00, 0, len(body), 0x0300, 0, 0x14, 0)
        block += struct.pack("<16h", *(coefficients * 8)[:16]) + bytes(14)
        for head, nibbles in frames_of:
            body += bytes([head] + [(nibbles[k] & 15) << 4 | (nibbles[k + 1] & 15) for k in range(0, 14, 2)])
    info_block = b"INFO" + struct.pack("<I", 8 + len(info) + len(table) + len(block)) + info + table + block
    data_at = 0x40 + len(info_block)
    head = b"CWAV" + bytes(0x14) + struct.pack("<I", 0x40) + bytes(8) + struct.pack("<I", data_at) + bytes(0x18)
    return bytes(head + info_block + b"DATA" + struct.pack("<I", 8 + len(body)) + body)


def xws(streams):
    """A Team Ninja XWSFILE: a filler chunk, then the MSFBANK listing each stream's offset and size."""
    head = b"XWSFILE\0" + bytes(0x28) + b"CUEBANK\0" + bytes(8)
    bank = bytearray(b"MSFBANK\0" + bytes(12) + struct.pack("<I", len(streams)) + bytes(0x18))
    at = 0x30 + 8 * len(streams)
    for stream in streams:
        bank += struct.pack("<I", at)
        at += len(stream)
    for stream in streams:
        bank += struct.pack("<I", len(stream))
    return head + bytes(bank) + b"".join(streams)


class DimensionsTests(unittest.TestCase):
    def test_a_3ds_image_is_read_and_detected(self):
        with tempfile.TemporaryDirectory() as folder:
            image = os.path.join(folder, "game.cci")
            ctr_image(image, {"sound/bgm.ssw": b"bank", "sound/bgm.sso": b"cues", "sound/se.ssw": b"x" * 40,
                "banner.bin": b"banner"})
            source = soundtrack.open_source(image)
            try:
                self.assertIsInstance(source, soundtrack.Ctr)
                self.assertEqual(soundtrack.detect(source), "doad")
                self.assertEqual(source.read("Sound/BGM.ssw"), b"bank")
                self.assertEqual(source.read_at("sound/se.ssw", 38, 10), b"xx")
                self.assertEqual(source.list("sound"), ["bgm.sso", "bgm.ssw", "se.ssw"])
                self.assertEqual(source.list(""), ["banner.bin"])
                self.assertIsNone(source.read("sound/missing.ssw"))
            finally:
                source.close()
            ctr_image(image, {"sound/bgm.ssw": b"bank"}, encrypted=True)
            with self.assertRaisesRegex(ValueError, "encrypted"):
                soundtrack.open_source(image)
            # Cyclic RomFS file or directory chains fail cleanly instead of looping forever.
            ctr_image(image, {"sound/bgm.ssw": b"bank"})
            raw = bytearray(Path(image).read_bytes())
            _, _, _, dir_at, _, _, _, file_at, _, _ = struct.unpack_from("<10I", raw, 0x6000)
            struct.pack_into("<I", raw, 0x6000 + file_at + 4, 0)  # file 0's sibling points to itself
            Path(image).write_bytes(raw)
            with self.assertRaisesRegex(ValueError, "cycle"):
                soundtrack.open_source(image)
            ctr_image(image, {"sound/bgm.ssw": b"bank"})
            raw = bytearray(Path(image).read_bytes())
            _, _, _, dir_at, _, _, _, _, _, _ = struct.unpack_from("<10I", raw, 0x6000)
            child = struct.unpack_from("<I", raw, 0x6000 + dir_at + 8)[0]
            struct.pack_into("<I", raw, 0x6000 + dir_at + child + 4, child)  # dir sibling points to itself
            Path(image).write_bytes(raw)
            with self.assertRaisesRegex(ValueError, "cycle"):
                soundtrack.open_source(image)
            # An extracted RomFS is the same album; another game's files are not.
            os.makedirs(os.path.join(folder, "romfs", "sound"))
            for name in ("bgm.ssw", "bgm.sso"):
                Path(folder, "romfs", "sound", name).write_bytes(b"x")
            self.assertEqual(soundtrack.detect(soundtrack.open_source(os.path.join(folder, "romfs"))), "doad")
            os.remove(os.path.join(folder, "romfs", "sound", "bgm.sso"))
            self.assertIsNone(soundtrack.detect(soundtrack.open_source(os.path.join(folder, "romfs"))))

    def test_invalid_romfs_sizes_are_rejected_before_reading(self):
        with tempfile.TemporaryDirectory() as folder:
            image = Path(folder, "game.3ds")
            ctr_image(image, {"sound/bgm.ssw": b"bank"})
            raw = bytearray(image.read_bytes())
            file_at = struct.unpack_from("<I", raw, 0x6000 + 7 * 4)[0]
            for at in (0x6000 + 4 * 4, 0x6000 + file_at + 16, 0x6000 + file_at + 28):
                damaged = raw.copy()
                struct.pack_into("<I", damaged, at, 0xFFFFFFFF)
                image.write_bytes(damaged)
                with self.assertRaisesRegex(ValueError, "RomFS"):
                    soundtrack.open_source(image)

    def test_dsp_adpcm_decodes_to_stereo_pcm(self):
        samples = [1, -2, 3, 7, -8, 0, 0, 0, 0, 0, 0, 0, 0, 0]
        # Scale 4 and no prediction: each sample is its nibble times 16.
        pcm, rate, loop_start, frames, looped = soundtrack.cwav_pcm(cwav([[(0x04, samples)]], rate=22050))
        self.assertEqual((rate, loop_start, frames, looped), (22050, 0, 14, False))
        left = struct.unpack("<28h", pcm)[0::2]
        self.assertEqual(list(left), [16 * n for n in samples])
        self.assertEqual(pcm[0::4], pcm[2::4])  # one channel plays on both sides
        # The second predictor's first coefficient of 1.0 adds the sample before: a running sum.
        ones = [1] * 14
        pcm, _, loop_start, _, looped = soundtrack.cwav_pcm(
            cwav([[(0x10, ones)], [(0x00, ones)]], loop_start=5, coefficients=(0, 0, 2048, 0)))
        values = struct.unpack("<28h", pcm)
        self.assertEqual((loop_start, looped), (5, True))
        self.assertEqual(list(values[0::2]), list(range(1, 15)))
        self.assertEqual(list(values[1::2]), ones)
        with self.assertRaises(ValueError):
            soundtrack.cwav_pcm(b"RIFF" + bytes(64))
        # A tiny CWAV claiming a huge frame count is rejected before allocating PCM.
        huge = bytearray(cwav([[(0x00, [0] * 14)]]))
        info = struct.unpack_from("<I", huge, 0x18)[0]
        struct.pack_into("<I", huge, info + 8 + 12, 0x40000000)
        with self.assertRaisesRegex(ValueError, "truncated"):
            soundtrack.cwav_pcm(bytes(huge))

    def test_incomplete_or_empty_bank_is_not_an_album(self):
        for data in (xws([]), xws([])[:-30], xws([b"x"])[:-5]):
            with self.assertRaises(ValueError):
                soundtrack.xws_streams(data)

    def test_dimensions_bank_becomes_the_doad_album(self):
        tones = [(0x04, [1, -2, 3, 7, -8, 0, 0, 0, 0, 0, 0, 0, 0, 0])]
        bank = xws([cwav([tones, tones], loop_start=3), cwav([tones, tones])])
        source = mock.Mock()
        source.read.return_value = bank
        calls = []

        def fake_run(args, **kwargs):
            calls.append((args, kwargs.get("input")))
            Path(args[-1]).write_bytes(b"adx")
            return SimpleNamespace(returncode=0, stdout="", stderr="")

        with tempfile.TemporaryDirectory() as folder, \
                mock.patch.object(soundtrack.subprocess, "run", side_effect=fake_run):
            with self.assertRaises(SystemExit):
                soundtrack.import_doad(source, folder, None)
            os.makedirs(os.path.join(folder, "doad"))
            # A name the player gave a track in an earlier import stays.
            Path(folder, "doad", "tracks.txt").write_text("02.adx\t-2\t-2\tMine\n", encoding="utf-8")
            self.assertEqual(soundtrack.import_doad(source, folder, "encoder"), 2)
            lines = Path(folder, "doad", "tracks.txt").read_text(encoding="utf-8").splitlines()
        by_target = {os.path.basename(args[-1]): (args, data) for args, data in calls}
        self.assertEqual(by_target["01.adx"][0][:6], ["encoder", "--level", "-17.0", "3", "14", "-"])
        self.assertEqual(by_target["02.adx"][0][:6], ["encoder", "--level", "-17.0", "-2", "-2", "-"])
        self.assertTrue(by_target["01.adx"][1].startswith(b"RIFF") and len(by_target["01.adx"][1]) == 44 + 14 * 4)
        self.assertEqual(lines[:2], ["#title\tDead or Alive Dimensions", soundtrack.LEVEL_MARK])
        self.assertEqual(lines[3:], ["01.adx\t-1\t-1\tAlpha-152", "02.adx\t-2\t-2\tMine"])
        self.assertEqual(len(soundtrack.DOAD_TRACKS), 36)
        with self.assertRaises(ValueError):
            soundtrack.xws_streams(b"AFS\0" + bytes(64))

    def test_silent_dimensions_stream_is_encoded_without_levelling(self):
        # The encoder refuses to level silence, so a silent stream is written as it is, loop and all.
        silence = [(0x00, [0] * 14)]
        bank = xws([cwav([silence, silence], loop_start=2), cwav([silence, silence])])
        source = mock.Mock()
        source.read.return_value = bank
        calls = []

        def fake_run(args, **kwargs):
            if "--level" in args:
                raise subprocess.CalledProcessError(1, args, stderr="silent\n")
            calls.append(args)
            Path(args[-1]).write_bytes(b"adx")
            return SimpleNamespace(returncode=0, stdout="", stderr="")

        with tempfile.TemporaryDirectory() as folder, \
                mock.patch.object(soundtrack.subprocess, "run", side_effect=fake_run):
            self.assertEqual(soundtrack.import_doad(source, folder, "encoder"), 2)
            lines = Path(folder, "doad", "tracks.txt").read_text(encoding="utf-8").splitlines()
        by_target = {os.path.basename(args[-1]): args[:-1] for args in calls}
        self.assertEqual(by_target["01.adx"], ["encoder", "2", "14", "-"])
        self.assertEqual(by_target["02.adx"], ["encoder", "-"])
        self.assertEqual(lines[3:], ["01.adx\t-1\t-1\tAlpha-152",
            "02.adx\t-2\t-2\tTehu Tehu ~Dimensions Remix~"])


class NameTests(unittest.TestCase):
    def test_doa4_names(self):
        self.assertEqual(soundtrack.doa4_name("bgm_aya"), "Ayane")
        self.assertEqual(soundtrack.doa4_name("rmx_kas"), "Kasumi (Remix)")
        self.assertEqual(soundtrack.doa4_name("bgm_hel_doa2"), "Helena (DOA2)")
        self.assertEqual(soundtrack.doa4_name("bgm_select"), "Character Select")
        self.assertEqual(soundtrack.doa4_name("bgm_spa"), "Spartan-458")

    def test_group_names(self):
        self.assertEqual(soundtrack.group_name(["rmx_kas", "rmx_alp"]), "Kasumi / Alpha-152 (Remix)")
        self.assertEqual(soundtrack.group_name(["bgm_bas", "bgm_bas_doa2", "bgm_bas_doa3"]), "Bass")
        self.assertEqual(soundtrack.group_name(["bgm_select", "bgm_ups"]), "Character Select")

    def test_doax_names_follow_the_sound_test_order(self):
        self.assertEqual(len(soundtrack.DOAX_TRACKS), 23)
        self.assertEqual(soundtrack.DOAX_TRACKS[0], "Give me a reason - Aswad")
        self.assertEqual(soundtrack.DOAX_TRACKS[10], "How crazy are you? - Meja")
        self.assertEqual(soundtrack.DOAX_TRACKS[-1], "Bgm Shop0")

    def test_doa1u_and_movie_names_come_from_their_codes(self):
        code, name = next(iter(soundtrack.DOA1_CODES.items()))
        self.assertEqual(soundtrack.doa1u_name(f"{code}_sng.adx"), name)
        self.assertEqual(soundtrack.doa1u_name(f"{code}_lose.adx"), name + " (Lose)")
        self.assertEqual(soundtrack.doa1u_name(f"{code}_lose2.adx"), name + " (Lose 2)")
        self.assertEqual(soundtrack.doa1u_name("xyz_sng.adx"), "Xyz Sng")
        code, name = next(iter(soundtrack.DOA3_CODES.items()))
        self.assertEqual(soundtrack.movie_name(f"mv_{code}.sfd"), f"{name}'s Ending")
        self.assertEqual(soundtrack.movie_name("op_movie.sfd"), "Op Movie")
        self.assertEqual(soundtrack.movie_name("GAME_G4.sfd"), "Game G4")


class ImportFailureTests(unittest.TestCase):
    def test_cue_and_labels_cannot_inject_paths_or_records(self):
        self.assertEqual(soundtrack.safe_cue("x/../../bad\n\t"), "x_______bad__")
        self.assertLessEqual(len(soundtrack.safe_cue("x" * 200)), 48)
        with tempfile.TemporaryDirectory() as folder:
            soundtrack.write_tracks(folder, "Album\nInjected", [("01.adx", -1, -1, "Name\tOther\nRow")])
            lines = Path(folder, "tracks.txt").read_text().splitlines()
            self.assertEqual(len(lines), 3)
            self.assertEqual(len(lines[2].split("\t")), 4)
            with self.assertRaises(ValueError):
                soundtrack.write_tracks(folder, "Album", [("x/../bad.adx", -1, -1, "Name")])

    def test_failed_level_is_retried_and_no_completion_mark_is_written(self):
        with tempfile.TemporaryDirectory() as folder:
            soundtrack.write_tracks(folder, "Album", [("one.adx", -1, -1, "One"), ("two.adx", -1, -1, "Two")])
            for name in ("one.adx", "two.adx"): Path(folder, name).write_bytes(b"old")
            def encode(args, **kwargs):
                if args[-2].endswith("two.adx") and fail[0]:
                    return SimpleNamespace(returncode=1, stderr="disk full", stdout="")
                Path(args[-1]).write_bytes(b"levelled")
                return SimpleNamespace(returncode=0, stderr="", stdout="ok")
            fail = [True]
            with mock.patch.object(soundtrack.subprocess, "run", side_effect=encode):
                self.assertEqual(soundtrack.level_album(folder, "encoder"), 1)
                self.assertNotIn("#level", Path(folder, "tracks.txt").read_text())
                self.assertEqual(Path(folder, "two.adx").read_bytes(), b"old")
                fail[0] = False
                self.assertEqual(soundtrack.level_album(folder, "encoder"), 2)
                self.assertIn("#level", Path(folder, "tracks.txt").read_text())
                self.assertEqual(soundtrack.level_album(folder, "encoder"), 0)

    def test_a_failed_level_leaves_every_track_and_the_rerun_input_alone(self):
        with tempfile.TemporaryDirectory() as folder:
            soundtrack.write_tracks(folder, "Album", [("one.adx", -1, -1, "One"), ("two.adx", -1, -1, "Two")])
            originals = {"one.adx": b"original one", "two.adx": b"original two"}
            for name, content in originals.items():
                Path(folder, name).write_bytes(content)
            seen = []
            fail = [True]

            def encode(args, **kwargs):
                seen.append((os.path.basename(args[-2]), Path(args[-2]).read_bytes()))
                if fail[0] and args[-2].endswith("two.adx"):
                    return SimpleNamespace(returncode=1, stderr="disk full", stdout="")
                Path(args[-1]).write_bytes(b"levelled")
                return SimpleNamespace(returncode=0, stderr="", stdout="ok")

            with mock.patch.object(soundtrack.subprocess, "run", side_effect=encode):
                self.assertEqual(soundtrack.level_album(folder, "encoder"), 1)
            self.assertCountEqual(seen, [(name, originals[name]) for name in ("one.adx", "two.adx")])
            for name, content in originals.items():
                self.assertEqual(Path(folder, name).read_bytes(), content)
            self.assertEqual(sorted(path.name for path in Path(folder).iterdir()),
                             ["one.adx", "tracks.txt", "two.adx"])
            self.assertNotIn("#level", Path(folder, "tracks.txt").read_text())
            # The rerun levels the originals again, never a track that was already levelled.
            seen.clear()
            fail[0] = False
            with mock.patch.object(soundtrack.subprocess, "run", side_effect=encode):
                self.assertEqual(soundtrack.level_album(folder, "encoder"), 2)
            self.assertCountEqual(seen, [(name, originals[name]) for name in ("one.adx", "two.adx")])
            for name in originals:
                self.assertEqual(Path(folder, name).read_bytes(), b"levelled")
            self.assertIn("#level", Path(folder, "tracks.txt").read_text())

    def test_a_replace_cut_short_is_finished_by_the_rerun_not_levelled_again(self):
        with tempfile.TemporaryDirectory() as folder:
            soundtrack.write_tracks(folder, "Album", [("one.adx", -1, -1, "One"), ("two.adx", -1, -1, "Two")])
            for name in ("one.adx", "two.adx"):
                Path(folder, name).write_bytes(b"original")

            def encode(args, **kwargs):
                Path(args[-1]).write_bytes(b"levelled")
                return SimpleNamespace(returncode=0, stderr="", stdout="ok")

            replace = os.replace

            def locked(source, target):
                if source.endswith("two.adx.level"):
                    raise PermissionError("open elsewhere")
                replace(source, target)

            with mock.patch.object(soundtrack.subprocess, "run", side_effect=encode), \
                    mock.patch.object(soundtrack.os, "replace", side_effect=locked):
                self.assertEqual(soundtrack.level_album(folder, "encoder"), 2)  # said, not raised
            self.assertEqual(Path(folder, "one.adx").read_bytes(), b"levelled")
            self.assertEqual(Path(folder, "two.adx").read_bytes(), b"original")
            # A rerun while the track is still open says so and goes on to the other albums.
            with mock.patch.object(soundtrack.os, "replace", side_effect=locked):
                self.assertEqual(soundtrack.level_album(folder, "encoder"), 0)
            self.assertEqual(Path(folder, "two.adx").read_bytes(), b"original")
            self.assertIn("#level", Path(folder, "tracks.txt").read_text())
            with mock.patch.object(soundtrack.subprocess, "run") as run:
                self.assertEqual(soundtrack.level_album(folder, "encoder"), 0)
            run.assert_not_called()
            for name in ("one.adx", "two.adx"):
                self.assertEqual(Path(folder, name).read_bytes(), b"levelled")
            self.assertEqual(sorted(path.name for path in Path(folder).iterdir()),
                             ["one.adx", "tracks.txt", "two.adx"])

    def test_import_rejects_negative_wave_indices_and_sanitizes_cue_files(self):
        sound = b"KBDSbgm_stream" + bytes(100)
        source = mock.Mock()
        source.read.side_effect = lambda name: b"bank" if name.endswith(".xwb") else afs([sound])
        with tempfile.TemporaryDirectory() as folder, \
                mock.patch.object(soundtrack, "wave_bank", return_value=[(0, 4, 2, 48000, 1)]), \
                mock.patch.object(soundtrack, "cue_tracks", return_value=[("bad", -1, None, False), ("bgm_x/../evil\n", 0, None, False)]), \
                mock.patch.object(soundtrack, "decode", return_value=bytes(4)), \
                mock.patch.object(soundtrack, "import_movies"), \
                mock.patch.object(soundtrack, "level_album"), \
                mock.patch.object(soundtrack.subprocess, "run") as run:
            self.assertEqual(soundtrack.import_doa4(source, folder, "ffmpeg", None), 1)
            lines = Path(folder, "doa4", "tracks.txt").read_text().splitlines()
            self.assertEqual(len(lines), 3)
            self.assertTrue(lines[2].startswith("01_bgm_x____evil_.adx\t"))
            self.assertEqual(run.call_count, 1)

    def test_level_album_leaves_track_names_outside_the_album_alone(self):
        with tempfile.TemporaryDirectory() as base:
            folder = os.path.join(base, "album")
            os.makedirs(folder)
            outside = Path(base, "outside.adx")
            outside.write_bytes(b"outside")
            with mock.patch.object(soundtrack.subprocess, "run") as run:
                for name in ("../outside.adx", str(outside.resolve()), "sub/outside.adx", ".", ".."):
                    Path(folder, "tracks.txt").write_text(
                        f"#title\tAlbum\n{name}\t-1\t-1\tEscape\n", encoding="utf-8")
                    self.assertEqual(soundtrack.level_album(folder, "encoder"), 0)
                    # Nothing was levelled, so the album is not marked done for good.
                    self.assertNotIn("#level", Path(folder, "tracks.txt").read_text())
            run.assert_not_called()
            self.assertEqual(outside.read_bytes(), b"outside")

    def test_an_album_of_no_usable_rows_is_levelled_once_the_names_are_fixed(self):
        with tempfile.TemporaryDirectory() as folder:
            Path(folder, "one.adx").write_bytes(b"old")
            path = Path(folder, "tracks.txt")
            path.write_text("#title\tAlbum\nbad name.adx\t-1\t-1\tOne\n", encoding="utf-8")
            with mock.patch.object(soundtrack.subprocess, "run") as run:
                self.assertEqual(soundtrack.level_album(folder, "encoder"), 0)
            run.assert_not_called()
            self.assertNotIn("#level", path.read_text())
            path.write_text("#title\tAlbum\none.adx\t-1\t-1\tOne\n", encoding="utf-8")

            def encode(args, **kwargs):
                Path(args[-1]).write_bytes(b"levelled")
                return SimpleNamespace(returncode=0, stderr="", stdout="ok")

            with mock.patch.object(soundtrack.subprocess, "run", side_effect=encode) as run:
                self.assertEqual(soundtrack.level_album(folder, "encoder"), 1)
            self.assertIn("#level", path.read_text())
            self.assertEqual(Path(folder, "one.adx").read_bytes(), b"levelled")

    def test_level_album_hands_tracks_txt_loops_to_the_encoder(self):
        with tempfile.TemporaryDirectory() as folder:
            soundtrack.write_tracks(folder, "Album", [
                ("one.adx", 1000, 5000, "One"), ("two.adx", -2, -2, "Two"), ("three.adx", -1, -1, "Three")])
            for name in ("one.adx", "two.adx", "three.adx"):
                Path(folder, name).write_bytes(b"old")
            calls = []

            def encode(args, **kwargs):
                calls.append(args)
                Path(args[-1]).write_bytes(b"levelled")
                return SimpleNamespace(returncode=0, stderr="", stdout="ok")

            with mock.patch.object(soundtrack.subprocess, "run", side_effect=encode):
                self.assertEqual(soundtrack.level_album(folder, "encoder"), 3)
            by_track = {os.path.basename(args[-2]): args[:-2] for args in calls}
            # A loop only tracks.txt knows reaches the header; -2 keeps it absent; -1 leaves it to the file.
            self.assertEqual(by_track["one.adx"][3:5], ["1000", "5000"])
            self.assertEqual(by_track["two.adx"][3:5], ["-2", "-2"])
            self.assertEqual(by_track["three.adx"][3:5], [])
            text = Path(folder, "tracks.txt").read_text()
            # The levelled file's header now holds the loop, so the row stops naming it.
            self.assertIn("one.adx\t-1\t-1\tOne", text)
            self.assertIn("two.adx\t-2\t-2\tTwo", text)
            self.assertIn("three.adx\t-1\t-1\tThree", text)
            self.assertIn(f"#level\t{soundtrack.LEVEL_DB}\tloop", text)

    def test_an_album_levelled_before_loops_were_kept_only_takes_the_new_mark(self):
        with tempfile.TemporaryDirectory() as folder:
            soundtrack.write_tracks(folder, "Album", [("one.adx", -1, -1, "One"), ("two.adx", -2, -2, "Two")])
            for name in ("one.adx", "two.adx"):
                Path(folder, name).write_bytes(b"old")
            mark = Path(folder, "tracks.txt").read_text().replace(
                "#title\tAlbum", f"#title\tAlbum\n#level\t{soundtrack.LEVEL_DB}")
            Path(folder, "tracks.txt").write_text(mark, encoding="utf-8")
            with mock.patch.object(soundtrack.subprocess, "run") as run:
                self.assertEqual(soundtrack.level_album(folder, "encoder"), 0)
            run.assert_not_called()
            text = Path(folder, "tracks.txt").read_text()
            self.assertIn(f"#level\t{soundtrack.LEVEL_DB}\tloop", text)
            self.assertEqual(text.count("#level"), 1)
            self.assertEqual(Path(folder, "one.adx").read_bytes(), b"old")

    def test_an_album_levelled_before_loops_were_kept_is_relevelled_for_a_row_that_holds_one(self):
        with tempfile.TemporaryDirectory() as folder:
            soundtrack.write_tracks(folder, "Album", [("one.adx", 1000, 5000, "One")])
            Path(folder, "one.adx").write_bytes(b"old")
            mark = Path(folder, "tracks.txt").read_text().replace(
                "#title\tAlbum", f"#title\tAlbum\n#level\t{soundtrack.LEVEL_DB}")
            Path(folder, "tracks.txt").write_text(mark, encoding="utf-8")

            def encode(args, **kwargs):
                self.assertEqual(args[3:5], ["1000", "5000"])
                Path(args[-1]).write_bytes(b"levelled")
                return SimpleNamespace(returncode=0, stderr="", stdout="ok")

            with mock.patch.object(soundtrack.subprocess, "run", side_effect=encode) as run:
                self.assertEqual(soundtrack.level_album(folder, "encoder"), 1)
            self.assertEqual(run.call_count, 1)
            text = Path(folder, "tracks.txt").read_text()
            self.assertIn("one.adx\t-1\t-1\tOne", text)
            self.assertEqual(text.count("#level"), 1)
            self.assertEqual(Path(folder, "one.adx").read_bytes(), b"levelled")

    def test_a_failed_encoder_keeps_the_rows_loop_points(self):
        with tempfile.TemporaryDirectory() as folder:
            soundtrack.write_tracks(folder, "Album", [("one.adx", 1000, 5000, "One")])
            Path(folder, "one.adx").write_bytes(b"old")
            failed = SimpleNamespace(returncode=1,
                stderr="its loop 1000..5000 does not fit its 900 samples", stdout="")
            with mock.patch.object(soundtrack.subprocess, "run", return_value=failed):
                self.assertEqual(soundtrack.level_album(folder, "encoder"), 0)
            text = Path(folder, "tracks.txt").read_text()
            # The header does not hold it, so the row keeps naming the loop a rerun can retry.
            self.assertIn("one.adx\t1000\t5000\tOne", text)
            self.assertNotIn("#level", text)
            self.assertEqual(Path(folder, "one.adx").read_bytes(), b"old")

    def test_a_legacy_album_relevels_around_a_bad_row_name(self):
        with tempfile.TemporaryDirectory() as folder:
            soundtrack.write_tracks(folder, "Album", [("one.adx", 1000, 5000, "One")])
            Path(folder, "one.adx").write_bytes(b"old")
            path = Path(folder, "tracks.txt")
            path.write_text(path.read_text().replace(
                "#title\tAlbum", f"#title\tAlbum\n#level\t{soundtrack.LEVEL_DB}") +
                "bad name.adx\t-1\t-1\tBad\n", encoding="utf-8")

            def encode(args, **kwargs):
                self.assertEqual(args[3:5], ["1000", "5000"])
                Path(args[-1]).write_bytes(b"levelled")
                return SimpleNamespace(returncode=0, stderr="", stdout="ok")

            with mock.patch.object(soundtrack.subprocess, "run", side_effect=encode) as run:
                self.assertEqual(soundtrack.level_album(folder, "encoder"), 1)
            self.assertEqual(run.call_count, 1)
            text = path.read_text()
            self.assertIn("one.adx\t-1\t-1\tOne", text)
            self.assertIn("bad name.adx\t-1\t-1\tBad", text)
            self.assertIn(f"#level\t{soundtrack.LEVEL_DB}\tloop", text)

    def test_an_album_with_only_malformed_rows_is_not_marked(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder, "tracks.txt")
            path.write_text("#title\tAlbum\none.adx\t-1\tOne\n", encoding="utf-8")
            with mock.patch.object(soundtrack.subprocess, "run") as run:
                self.assertEqual(soundtrack.level_album(folder, "encoder"), 0)
            run.assert_not_called()
            self.assertNotIn("#level", path.read_text())

    def test_a_legacy_album_with_a_bad_row_name_only_takes_the_new_mark(self):
        with tempfile.TemporaryDirectory() as folder:
            soundtrack.write_tracks(folder, "Album", [("one.adx", -1, -1, "One")])
            Path(folder, "one.adx").write_bytes(b"old")
            path = Path(folder, "tracks.txt")
            path.write_text(path.read_text().replace(
                "#title\tAlbum", f"#title\tAlbum\n#level\t{soundtrack.LEVEL_DB}") +
                "bad name.adx\t-1\t-1\tBad\n", encoding="utf-8")
            with mock.patch.object(soundtrack.subprocess, "run") as run:
                self.assertEqual(soundtrack.level_album(folder, "encoder"), 0)
            run.assert_not_called()
            text = path.read_text()
            self.assertIn(f"#level\t{soundtrack.LEVEL_DB}\tloop", text)
            self.assertIn("bad name.adx\t-1\t-1\tBad", text)

    def test_only_a_missing_ffmpeg_is_reported_as_ffmpeg(self):
        source = mock.Mock()
        here = tempfile.gettempdir()
        ffmpeg = os.path.join(here, "ffmpeg.exe")
        encoder = os.path.join(here, "recomp_adx_encode.exe")
        scratch = os.path.join(here, "album", "01.adx.level")

        def message(error):
            with mock.patch.object(soundtrack.sys, "argv", ["import_soundtrack.py", "disc.iso"]), \
                    mock.patch.object(soundtrack, "open_source", return_value=source), \
                    mock.patch.object(soundtrack, "detect", return_value="doa4"), \
                    mock.patch.object(soundtrack, "find_ffmpeg", return_value=ffmpeg), \
                    mock.patch.object(soundtrack.subprocess, "run",
                                       return_value=SimpleNamespace(stdout=" ... xma1 ... ")), \
                    mock.patch.object(soundtrack, "import_doa4", side_effect=error):
                with self.assertRaises(SystemExit) as caught:
                    soundtrack.main()
            return str(caught.exception)

        said = message(FileNotFoundError(2, "No such file", ffmpeg))
        self.assertIn("ffmpeg was not found", said)
        self.assertIn("--ffmpeg", said)
        for path in (encoder, scratch):
            said = message(FileNotFoundError(2, "No such file", path))
            self.assertIn(path, said)
            self.assertNotIn("ffmpeg", said)

    def test_missing_ffmpeg_is_fetched_instead_of_failing_the_doa4_import(self):
        source = mock.Mock()
        fetched = os.path.join(tempfile.gettempdir(), "fetched-ffmpeg.exe")
        with mock.patch.object(soundtrack.sys, "argv", ["import_soundtrack.py", "disc.iso"]), \
                mock.patch.object(soundtrack, "open_source", return_value=source), \
                mock.patch.object(soundtrack, "detect", return_value="doa4"), \
                mock.patch.object(soundtrack, "find_ffmpeg", return_value=None), \
                mock.patch.object(soundtrack, "fetch_ffmpeg", return_value=fetched) as fetch, \
                mock.patch.object(soundtrack.subprocess, "run",
                                   return_value=SimpleNamespace(stdout=" ... xma1 ... ")), \
                mock.patch.object(soundtrack, "import_doa4") as doa4:
            self.assertEqual(soundtrack.main(), 0)
        fetch.assert_called_once_with(soundtrack.ROOT)
        doa4.assert_called_once()
        self.assertEqual(doa4.call_args.args[2], fetched)

    def test_a_failed_ffmpeg_fetch_is_reported_before_the_import(self):
        source = mock.Mock()
        with mock.patch.object(soundtrack.sys, "argv", ["import_soundtrack.py", "disc.iso"]), \
                mock.patch.object(soundtrack, "open_source", return_value=source), \
                mock.patch.object(soundtrack, "detect", return_value="doa4"), \
                mock.patch.object(soundtrack, "find_ffmpeg", return_value=None), \
                mock.patch.object(soundtrack, "fetch_ffmpeg",
                                   side_effect=FileNotFoundError(
                                       "ffmpeg was not found: none is bundled in tools/ffmpeg and none is on PATH.")), \
                mock.patch.object(soundtrack, "import_doa4") as doa4:
            with self.assertRaises(SystemExit) as caught:
                soundtrack.main()
        self.assertIn("ffmpeg was not found", str(caught.exception))
        doa4.assert_not_called()

    def test_an_ffmpeg_that_fails_its_probe_is_reported_before_the_import(self):
        for broken, message in ((subprocess.CalledProcessError(1, ["ffmpeg"]), "could not list its decoders"),
                                (PermissionError(13, "Permission denied"), "could not be run"),
                                (OSError(8, "Exec format error"), "could not be run")):
            with self.subTest(broken=type(broken).__name__),                     mock.patch.object(soundtrack.sys, "argv", ["import_soundtrack.py", "disc.iso", "--ffmpeg", "ffmpeg"]),                     mock.patch.object(soundtrack, "open_source", return_value=mock.Mock()),                     mock.patch.object(soundtrack, "detect", return_value="doa4"),                     mock.patch.object(soundtrack.subprocess, "run", side_effect=broken),                     mock.patch.object(soundtrack, "import_doa4") as doa4:
                with self.assertRaises(SystemExit) as caught:
                    soundtrack.main()
                self.assertIn(message, str(caught.exception))
                doa4.assert_not_called()

    def test_missing_encoder_when_levelling_reports_its_path(self):
        with tempfile.TemporaryDirectory() as out:
            os.makedirs(os.path.join(out, "doa3"))
            Path(out, "doa3", "tracks.txt").write_text(
                "#title\tAlbum\n01.adx\t-1\t-1\tOne\n", encoding="utf-8")
            encoder = os.path.join(out, "recomp_adx_encode.exe")
            with mock.patch.object(soundtrack.sys, "argv", ["import_soundtrack.py", "--level", "--out", out]), \
                    mock.patch.object(soundtrack, "find_encoder", return_value=encoder):
                with self.assertRaises(SystemExit) as caught:
                    soundtrack.main()
            self.assertIn(encoder, str(caught.exception))
            self.assertNotIn("ffmpeg", str(caught.exception))

    def test_failed_manifest_replace_keeps_previous_file(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder, "tracks.txt")
            path.write_text("old")
            with mock.patch.object(soundtrack.os, "replace", side_effect=OSError("disk full")):
                with self.assertRaises(OSError): soundtrack.atomic_text(str(path), "new")
            self.assertEqual(path.read_text(), "old")
            self.assertEqual(list(Path(folder).iterdir()), [path])


class DiscTests(unittest.TestCase):
    def test_cancelled_reimport_keeps_names_and_marks_album_incomplete(self):
        import optional_discs
        with tempfile.TemporaryDirectory() as tmp:
            disc = Path(tmp, "disc")
            disc.mkdir()
            (disc / "bgm.afs").write_bytes(afs([b"\x80\x00" + bytes(100)]))
            out = Path(tmp, "jukebox")
            album = out / "doa3"
            album.mkdir(parents=True)
            soundtrack.write_tracks(album, "DOA3", [("01.adx", -1, -1, "My Song")])
            with mock.patch.object(soundtrack, "import_movies", side_effect=KeyboardInterrupt):
                with self.assertRaises(KeyboardInterrupt):
                    soundtrack.import_doa3(soundtrack.Folder(str(disc)), out)
            self.assertFalse((album / "tracks.txt").exists())
            self.assertTrue(optional_discs.disc_partially_imported(tmp, "doa3"))
            self.assertEqual(soundtrack.import_doa3(soundtrack.Folder(str(disc)), out), 1)
            self.assertEqual(soundtrack.read_names(album)["01.adx"], "My Song")
            self.assertFalse((album / ".tracks.importing").exists())

    def test_reads_and_detects_discs(self):
        adx = b"\x80\x00\x00\x20" + bytes(100)
        with tempfile.TemporaryDirectory() as folder:
            path = os.path.join(folder, "doa3.iso")
            xdvdfs_image(path, {"bgm.afs": afs([adx, adx + b"x", b"\x77" * 16]), "voice.afs": b"AFS\0"})
            disc = soundtrack.Xdvdfs(path)
            try:
                self.assertEqual(soundtrack.detect(disc), "doa3")
                self.assertEqual(disc.read("BGM.AFS")[:3], b"AFS")
                self.assertIsNone(disc.find("SOUND/bgm_stream.xwb"))
                out = os.path.join(folder, "out")
                self.assertEqual(soundtrack.import_doa3(disc, out), 2)  # the 16-byte padding entry is left out
            finally:
                disc.close()
            with open(os.path.join(out, "doa3", "tracks.txt"), encoding="utf-8") as file:
                lines = file.read().splitlines()
            self.assertEqual(lines[0], "#title\tDead or Alive 3")
            self.assertEqual(lines[2], "01.adx\t-1\t-1\tKasumi")
            # Renamed tracks keep their names when the disc is imported again.
            with open(os.path.join(out, "doa3", "tracks.txt"), "w", encoding="utf-8") as file:
                file.write("\n".join(lines[:2] + ["01.adx\t-1\t-1\tMy Name"] + lines[3:]) + "\n")
            self.assertEqual(soundtrack.read_names(os.path.join(out, "doa3"))["01.adx"], "My Name")

    def test_sfd_audio(self):
        adx = b"\x80\x00\x00\x20" + bytes(100)
        pes = lambda sid, payload, head=b"\x0f": b"\0\0\1" + bytes([sid]) + struct.pack(">H", len(head) + len(payload)) + head + payload
        pack = b"\0\0\1\xba\x21" + bytes(7)  # MPEG-1 pack header
        movie = pack + pes(0xE0, b"video") + pes(0xC0, adx[:50], b"\xff\x21" + bytes(4)) + pack + pes(0xC0, adx[50:]) + b"\0\0\1\xb9"
        self.assertEqual(soundtrack.sfd_audio(movie), adx)
        self.assertIsNone(soundtrack.sfd_audio(pack + pes(0xE0, b"video")))

    def test_doa4_and_folders(self):
        with tempfile.TemporaryDirectory() as folder:
            path = os.path.join(folder, "doa4.iso")
            xdvdfs_image(path, {"snd.afs": b"AFS\0", "SOUND/bgm_stream.xwb": b"DNBW"})
            disc = soundtrack.Xdvdfs(path)
            try:
                self.assertEqual(soundtrack.detect(disc), "doa4")
            finally:
                disc.close()
            os.makedirs(os.path.join(folder, "x", "DOA2"))
            open(os.path.join(folder, "x", "DOA2", "bgm.afs"), "wb").close()
            self.assertEqual(soundtrack.detect(soundtrack.Folder(os.path.join(folder, "x"))), "doa2u")
            with self.assertRaises(ValueError):
                soundtrack.Xdvdfs(os.path.join(folder, "x", "DOA2", "bgm.afs"))

    def test_doax_has_its_own_album_and_is_not_doa3(self):
        adx = b"\x80\x00\x00\x20" + bytes(100)
        with tempfile.TemporaryDirectory() as folder:
            path = os.path.join(folder, "doax.iso")
            xdvdfs_image(path, {"bgm.afs": b"AFS\0", "voice.afs": b"AFS\0", "xtalkamp.bin": b"x"})
            image = soundtrack.Xdvdfs(path)
            try:
                self.assertEqual(soundtrack.detect(image), "doaxbv")
            finally:
                image.close()
            # Without xtalkamp.bin, datahdd.afs could be either game's: refused, not
            # filed as DOA3 or DOAXBV.
            other = Path(folder, "other")
            other.mkdir()
            for name in ("bgm.afs", "voice.afs", "datahdd.afs"):
                (other / name).write_bytes(b"AFS\0")
            self.assertIsNone(soundtrack.detect(soundtrack.Folder(str(other))))
            disc = Path(folder, "disc")
            disc.mkdir()
            (disc / "bgm.afs").write_bytes(afs([adx, adx + b"x", b"\x77" * 16]))
            (disc / "voice.afs").write_bytes(b"AFS\0")
            (disc / "xtalkamp.bin").write_bytes(b"x")
            (disc / "5_DOAX_OP1.sfd").write_bytes(movie_image(adx + b"z"))
            source = soundtrack.Folder(str(disc))
            self.assertEqual(soundtrack.detect(source), "doaxbv")
            out = os.path.join(folder, "out")
            self.assertEqual(soundtrack.import_doax(source, out), 3)  # two songs and a movie
            lines = Path(out, "doaxbv", "tracks.txt").read_text(encoding="utf-8").splitlines()
            self.assertEqual(lines[0], "#title\tDead or Alive Xtreme Beach Volleyball")
            self.assertEqual(lines[2], "01.adx\t-1\t-1\tGive me a reason - Aswad")
            self.assertEqual(lines[3], "02.adx\t-1\t-1\tIf it don't fit - B*Witched")
            self.assertEqual(lines[4], "m_5_doax_op1.adx\t-2\t-2\t5 Doax Op1")
            self.assertEqual(Path(out, "doaxbv", "01.adx").read_bytes(), adx)
            # A track renamed in tracks.txt keeps its name when the disc is imported again.
            tracks = Path(out, "doaxbv", "tracks.txt")
            renamed = tracks.read_text(encoding="utf-8").replace("Give me a reason - Aswad", "My Song")
            tracks.write_text(renamed, encoding="utf-8")
            self.assertEqual(soundtrack.import_doax(source, out), 3)
            again = tracks.read_text(encoding="utf-8").splitlines()
            self.assertEqual(again[2], "01.adx\t-1\t-1\tMy Song")
            self.assertEqual(again[3], "02.adx\t-1\t-1\tIf it don't fit - B*Witched")

    def test_doa2u_bgm_afs_is_not_imported_as_doa3(self):
        with tempfile.TemporaryDirectory() as folder:
            doa2 = os.path.join(folder, "DOA2")
            os.makedirs(doa2)
            Path(doa2, "bgm.afs").write_bytes(b"AFS\0" + bytes(20))
            Path(doa2, "voice.afs").write_bytes(b"AFS\0" + bytes(20))
            # Bare DOA2/bgm.afs, or its folder, is DOA2U's music, not DOA3's album. So is the
            # archive when DOA1/Sound sits beside it, one folder up.
            for given in (os.path.join(doa2, "bgm.afs"), doa2):
                source = soundtrack.open_source(given)
                try:
                    self.assertEqual(soundtrack.detect(source), "doa2u")
                finally:
                    source.close()
            os.makedirs(os.path.join(folder, "extraction", "DOA1", "Sound"))
            os.makedirs(os.path.join(folder, "extraction", "DOA2"))
            Path(folder, "extraction", "DOA2", "bgm.afs").write_bytes(b"AFS\0" + bytes(20))
            given = os.path.join(folder, "extraction", "DOA2", "bgm.afs")
            source = soundtrack.open_source(given)
            try:
                self.assertEqual(soundtrack.detect(source), "doa2u")
            finally:
                source.close()
            with mock.patch.object(soundtrack.sys, "argv", ["import_soundtrack.py", given]), \
                    mock.patch.object(soundtrack, "import_doa2u") as doa2u, \
                    mock.patch.object(soundtrack, "import_doa3") as doa3:
                self.assertEqual(soundtrack.main(), 0)
            doa2u.assert_called_once()
            doa3.assert_not_called()

    def test_folders_and_images_list_their_movie_folders(self):
        adx = b"\x80\x00\x00\x20" + bytes(100)
        with tempfile.TemporaryDirectory() as folder:
            path = os.path.join(folder, "disc.iso")
            xdvdfs_image(path, {"bgm.afs": afs([adx]), "SOUND/one.xwb": b"x"})
            disc = soundtrack.Xdvdfs(path)
            try:
                self.assertEqual(disc.list(""), ["bgm.afs"])
                self.assertEqual(disc.list("SOUND"), ["one.xwb"])
                self.assertEqual(disc.list("NOSUCH"), [])
            finally:
                disc.close()
            Path(folder, "movie").mkdir()
            Path(folder, "movie", "b.sfd").write_bytes(b"b")
            Path(folder, "movie", "A.sfd").write_bytes(b"a")
            Path(folder, "movie", "notes.txt").write_bytes(b"n")
            here = soundtrack.Folder(folder)
            self.assertEqual(here.list("movie"), ["A.sfd", "b.sfd", "notes.txt"])
            self.assertEqual(here.list("nosuch"), [])


def movie_image(payload):
    """A Sofdec movie holding one MPEG audio stream: a pack header, the stream, an end code."""
    pes = b"\0\0\1\xc0" + struct.pack(">H", 1 + len(payload)) + b"\x0f" + payload
    return b"\0\0\1\xba\x21" + bytes(7) + pes + b"\0\0\1\xb9"


class XbeTests(unittest.TestCase):
    BASE = 0x40000000
    # A base whose data section holds Doa1.xbe's music table at its own address.
    DOA1_BASE = 0x2DFC00

    def image(self, names, base=None, table=None):
        """An XBE with a pointer table and a name per entry after it."""
        base = self.BASE if base is None else base
        table = base + 0x400 if table is None else table
        entries, blobs, at = [], {table - (base + 0x400): b""}, 0x400
        for name in names:
            entries.append(base + 0x400 + at)
            blobs[at] = name.encode() + b"\0"
            at += 0x40
        blobs[table - (base + 0x400)] = struct.pack(f"<{len(entries) + 1}I", *entries, 0)
        return xbe_image(blobs, base)

    def test_music_table_lists_its_files_in_order(self):
        image = self.image(["aa_sng.adx", "bb_lose.adx"])
        self.assertEqual(soundtrack.xbe_music(image, self.BASE + 0x400), ["aa_sng.adx", "bb_lose.adx"])
        with self.assertRaises(ValueError):
            soundtrack.xbe_music(image, 0x10)  # outside the executable

    def test_doa1u_album_copies_the_executables_music(self):
        adx = b"\x80\x00\x00\x20" + bytes(100)
        with tempfile.TemporaryDirectory() as folder:
            sound = Path(folder, "DOA1", "Sound")
            sound.mkdir(parents=True)
            (sound / "aa_sng.adx").write_bytes(adx)
            (sound / "bb_lose.adx").write_bytes(adx + b"x")
            (sound / "zz_sng.adx").write_bytes(b"not an ADX")
            image = self.image(["aa_sng.adx", "bb_lose.adx", "zz_sng.adx", "../escape.adx"],
                               self.DOA1_BASE, soundtrack.DOA1_TABLE)
            Path(folder, "Doa1.xbe").write_bytes(image)
            out = os.path.join(folder, "out")
            self.assertEqual(soundtrack.import_doa1u(soundtrack.Folder(folder), out), 2)
            lines = Path(out, "doa1u", "tracks.txt").read_text(encoding="utf-8").splitlines()
            self.assertEqual(lines[0], "#title\tDead or Alive Ultimate")
            self.assertEqual(lines[2], "aa_sng.adx\t-1\t-1\tAa Sng")
            self.assertEqual(lines[3], "bb_lose.adx\t-1\t-1\tBb Lose")
            self.assertEqual(Path(out, "doa1u", "aa_sng.adx").read_bytes(), adx)
            self.assertFalse(Path(out, "doa1u", "zz_sng.adx").exists())

    def test_doa1u_album_without_the_executable_is_left_alone(self):
        with tempfile.TemporaryDirectory() as folder:
            out = Path(folder, "out")
            (out / "doa1u").mkdir(parents=True)
            (out / "doa1u" / "tracks.txt").write_text("old", encoding="utf-8")
            self.assertEqual(soundtrack.import_doa1u(soundtrack.Folder(folder), str(out)), 0)
            self.assertEqual((out / "doa1u" / "tracks.txt").read_text(encoding="utf-8"), "old")

    def test_movies_are_every_sfd_in_the_folder(self):
        adx = b"\x80\x00\x00\x20" + bytes(100)
        code, fighter = next(iter(soundtrack.DOA3_CODES.items()))
        ending = f"mv_{code}.sfd"
        with tempfile.TemporaryDirectory() as folder:
            movies = Path(folder, "movie")
            movies.mkdir()
            (movies / "late.sfd").write_bytes(movie_image(adx + b"x"))
            (movies / ending).write_bytes(movie_image(adx))
            (movies / "same.sfd").write_bytes(movie_image(adx))  # its audio is a repeat
            (movies / "DOA4 opening (v2).sfd").write_bytes(movie_image(adx + b"y"))
            (movies / "notes.txt").write_bytes(b"not a movie")
            out = Path(folder, "out")
            out.mkdir()
            tracks = []
            soundtrack.import_movies(soundtrack.Folder(folder), str(out), "movie", {}, tracks)
            # A name the disc chose is sanitised, so tracks.txt can list it.
            self.assertEqual([t[0] for t in tracks],
                             ["m_doa4_opening__v2_.adx", "m_late.adx", f"m_mv_{code}.adx"])
            self.assertEqual([t[3] for t in tracks], ["Doa4 opening (v2)", "Late", f"{fighter}'s Ending"])
            soundtrack.write_tracks(str(out), "Album", tracks)
            self.assertTrue(Path(out, "m_doa4_opening__v2_.adx").is_file())
            self.assertTrue(Path(out, f"m_mv_{code}.adx").is_file())

    def test_movies_whose_names_sanitise_alike_keep_their_own_audio(self):
        adx = b"\x80\x00\x00\x20" + bytes(100)
        with tempfile.TemporaryDirectory() as folder:
            movies = Path(folder, "movie")
            movies.mkdir()
            (movies / "a b.sfd").write_bytes(movie_image(adx + b"x"))
            (movies / "a_b.sfd").write_bytes(movie_image(adx + b"y"))
            out = Path(folder, "out")
            out.mkdir()
            tracks = []
            soundtrack.import_movies(soundtrack.Folder(folder), str(out), "movie", {}, tracks)
            # safe_cue turns the space into _, so the second movie needs a name of its own.
            self.assertEqual([t[0] for t in tracks], ["m_a_b.adx", "m_a_b_2.adx"])
            self.assertEqual([t[3] for t in tracks], ["A b", "A B"])
            self.assertEqual((out / "m_a_b.adx").read_bytes(), adx + b"x")
            self.assertEqual((out / "m_a_b_2.adx").read_bytes(), adx + b"y")

    def test_pipelined_afs_import_levels_tracks_and_keeps_originals_on_failure(self):
        adx = b"\x80\x00\x00\x20" + bytes(100)
        with tempfile.TemporaryDirectory() as folder:
            disc = Path(folder, "disc")
            disc.mkdir()
            (disc / "bgm.afs").write_bytes(afs([adx + b"1", adx + b"2"]))
            (disc / "voice.afs").write_bytes(b"AFS\0")
            (disc / "opening.sfd").write_bytes(movie_image(adx + b"m"))
            out = os.path.join(folder, "out")
            fail = [True]

            def encode(args, **kwargs):
                if fail[0] and args[-2].endswith("m_opening.adx"):
                    return SimpleNamespace(returncode=1, stderr="silent", stdout="")
                Path(args[-1]).write_bytes(b"levelled:" + Path(args[-2]).read_bytes())
                return SimpleNamespace(returncode=0, stderr="", stdout="-20.0 dB -> -17.0 dB (+3.0 dB)")

            with mock.patch.object(soundtrack.subprocess, "run", side_effect=encode):
                self.assertEqual(soundtrack.import_doa3(soundtrack.Folder(str(disc)), out, "encoder"), 3)
            album = Path(out, "doa3")
            self.assertNotIn("#level", (album / "tracks.txt").read_text(encoding="utf-8"))
            self.assertEqual((album / "01.adx").read_bytes(), adx + b"1")
            self.assertEqual((album / "m_opening.adx").read_bytes(), adx + b"m")
            self.assertEqual(sorted(p.name for p in album.iterdir()),
                             ["01.adx", "02.adx", "m_opening.adx", "tracks.txt"])

            fail[0] = False
            with mock.patch.object(soundtrack.subprocess, "run", side_effect=encode):
                self.assertEqual(soundtrack.import_doa3(soundtrack.Folder(str(disc)), out, "encoder"), 3)
            text = (album / "tracks.txt").read_text(encoding="utf-8")
            self.assertIn(soundtrack.LEVEL_MARK, text)
            self.assertEqual((album / "01.adx").read_bytes(), b"levelled:" + adx + b"1")
            self.assertEqual((album / "m_opening.adx").read_bytes(), b"levelled:" + adx + b"m")

    def test_doa4_sound_bank_is_found_without_reading_all_of_snd_afs(self):
        sound = b"KBDS" + bytes(16) + b"bgm_stream" + bytes(80)
        voice = b"DNBW" + bytes(65536)
        with tempfile.TemporaryDirectory() as folder:
            iso = os.path.join(folder, "doa4.iso")
            xdvdfs_image(iso, {"snd.afs": afs([voice, sound]), "SOUND/bgm_stream.xwb": b"DNBW"})
            disc = soundtrack.Xdvdfs(iso)
            try:
                disc_read_at = disc.read_at
                disc_bytes = [0]

                def count_disc_read(path, offset, length):
                    chunk = disc_read_at(path, offset, length)
                    disc_bytes[0] += len(chunk or b"")
                    return chunk

                with mock.patch.object(disc, "read", side_effect=AssertionError("must not read whole snd.afs")), \
                        mock.patch.object(disc, "read_at", side_effect=count_disc_read):
                    self.assertEqual(soundtrack.find_doa4_sound_bank(disc), sound)
                self.assertLess(disc_bytes[0], 4096)
            finally:
                disc.close()
            Path(folder, "snd.afs").write_bytes(afs([voice, sound]))
            extracted = soundtrack.Folder(folder)
            folder_read_at = extracted.read_at
            folder_bytes = [0]

            def count_folder_read(path, offset, length):
                chunk = folder_read_at(path, offset, length)
                folder_bytes[0] += len(chunk or b"")
                return chunk

            with mock.patch.object(extracted, "read", side_effect=AssertionError("must not read whole snd.afs")), \
                    mock.patch.object(extracted, "read_at", side_effect=count_folder_read):
                self.assertEqual(soundtrack.find_doa4_sound_bank(extracted), sound)
            self.assertLess(folder_bytes[0], 4096)

    def test_doa4_with_encoder_levels_bgm_in_one_pass_and_preserves_order(self):
        sound = b"KBDSbgm_stream" + bytes(100)
        source = mock.Mock()
        source.read.side_effect = lambda name: b"bank" if name.endswith(".xwb") else afs([sound])
        source.list.return_value = []
        calls = []

        def fake_run(args, **kwargs):
            calls.append((args, kwargs.get("input")))
            Path(args[-1]).write_bytes(b"adx")
            return SimpleNamespace(returncode=0, stdout="-12.0 dB -> -17.0 dB (-5.0 dB)\n", stderr="")

        with tempfile.TemporaryDirectory() as folder, \
                mock.patch.object(soundtrack, "wave_bank", return_value=[
                    (0, 4, 2, 48000, 100), (4, 4, 2, 48000, 200), (8, 4, 2, 48000, 50)]), \
                mock.patch.object(soundtrack, "cue_tracks", return_value=[
                    ("bgm_zac", 2, None, False), ("bgm_aya", 0, 1, True)]), \
                mock.patch.object(soundtrack, "decode", side_effect=lambda ff, raw, ch, rate, samples: b"\x01\x00" * (samples * 2)), \
                mock.patch.object(soundtrack.subprocess, "run", side_effect=fake_run):
            self.assertEqual(soundtrack.import_doa4(source, folder, "ffmpeg", "encoder"), 2)
            lines = Path(folder, "doa4", "tracks.txt").read_text(encoding="utf-8").splitlines()
        self.assertEqual(len(calls), 2)
        by_target = {os.path.basename(args[-1]): (args, data) for args, data in calls}
        self.assertEqual(by_target["01_bgm_aya.adx"][0][:6], ["encoder", "--level", "-17.0", "100", "300", "-"])
        self.assertTrue(by_target["01_bgm_aya.adx"][1].startswith(b"RIFF"))
        self.assertEqual(by_target["02_bgm_zac.adx"][0][:6], ["encoder", "--level", "-17.0", "-2", "-2", "-"])
        self.assertEqual(lines[1], soundtrack.LEVEL_MARK)
        self.assertEqual(lines[3], "01_bgm_aya.adx\t-1\t-1\tAyane")
        self.assertEqual(lines[4], "02_bgm_zac.adx\t-2\t-2\tZack")

    def test_pipelined_import_still_writes_tracks_txt_when_encoder_raises(self):
        adx = b"\x80\x00\x00\x20" + bytes(100)
        with tempfile.TemporaryDirectory() as folder:
            disc = Path(folder, "disc")
            disc.mkdir()
            (disc / "bgm.afs").write_bytes(afs([adx + b"1", adx + b"2"]))
            (disc / "voice.afs").write_bytes(b"AFS\0")
            out = os.path.join(folder, "out")
            missing = os.path.join(folder, "no-such-encoder.exe")
            with self.assertRaises(FileNotFoundError):
                soundtrack.import_doa3(soundtrack.Folder(str(disc)), out, missing)
            album = Path(out, "doa3")
            text = (album / "tracks.txt").read_text(encoding="utf-8")
            self.assertNotIn("#level", text)
            self.assertIn("01.adx\t-1\t-1\tKasumi", text)
            self.assertEqual(sorted(p.name for p in album.iterdir()),
                             ["01.adx", "02.adx", "tracks.txt"])

    def test_doa4_movie_failure_keeps_album_marked_so_bgm_is_not_relevelled(self):
        adx = b"\x80\x00\x00\x20" + bytes(100)
        sound = b"KBDSbgm_stream" + bytes(100)
        with tempfile.TemporaryDirectory() as folder:
            disc = Path(folder, "disc")
            (disc / "SOUND").mkdir(parents=True)
            (disc / "movie").mkdir()
            (disc / "snd.afs").write_bytes(afs([sound]))
            (disc / "SOUND" / "bgm_stream.xwb").write_bytes(b"bank")
            (disc / "movie" / "good.sfd").write_bytes(movie_image(adx + b"g"))
            (disc / "movie" / "silent.sfd").write_bytes(movie_image(adx + b"s"))

            def fake_run(args, **kwargs):
                if args[-2] == "-":
                    Path(args[-1]).write_bytes(b"bgm-levelled")
                    return SimpleNamespace(returncode=0, stdout="-12.0 dB -> -17.0 dB (-5.0 dB)\n", stderr="")
                if args[-2].endswith("m_silent.adx"):
                    return SimpleNamespace(returncode=1, stdout="", stderr="silent")
                Path(args[-1]).write_bytes(b"movie-levelled")
                return SimpleNamespace(returncode=0, stdout="-20.0 dB -> -17.0 dB (+3.0 dB)\n", stderr="")

            with mock.patch.object(soundtrack, "wave_bank", return_value=[(0, 4, 2, 48000, 100)]), \
                    mock.patch.object(soundtrack, "cue_tracks", return_value=[("bgm_aya", 0, None, False)]), \
                    mock.patch.object(soundtrack, "decode", return_value=bytes(400)), \
                    mock.patch.object(soundtrack.subprocess, "run", side_effect=fake_run):
                self.assertEqual(soundtrack.import_doa4(soundtrack.Folder(str(disc)), folder, "ffmpeg", "encoder"), 3)
            album = Path(folder, "doa4")
            text = (album / "tracks.txt").read_text(encoding="utf-8")
            self.assertIn(soundtrack.LEVEL_MARK, text)
            self.assertEqual((album / "01_bgm_aya.adx").read_bytes(), b"bgm-levelled")
            self.assertEqual((album / "m_good.adx").read_bytes(), b"movie-levelled")
            self.assertEqual((album / "m_silent.adx").read_bytes(), adx + b"s")
            self.assertEqual(sorted(p.name for p in album.iterdir()),
                             ["01_bgm_aya.adx", "m_good.adx", "m_silent.adx", "tracks.txt"])
            # A later --level run must not re-level the already-levelled BGM tracks.
            with mock.patch.object(soundtrack.subprocess, "run") as rerun:
                self.assertEqual(soundtrack.level_album(str(album), "encoder"), 0)
            rerun.assert_not_called()

    def test_doa3_jukebox_import_remembers_disc_and_syncs_costumes(self):
        import contextlib
        import io
        import json
        from test_optional_discs import fake_doa3_costume_import

        adx = b"\x80\x00\x00\x20" + bytes(100)
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder) / "install"
            (root / "tools").mkdir(parents=True)
            (root / "tools" / "import_doa3_costumes.py").write_text("# stub\n", encoding="utf-8")
            (root / "private" / "play-disc" / "DOA2").mkdir(parents=True)
            (root / "private" / "play-disc" / "DOA2.xbe").write_bytes(b"XBEH")
            (root / "private" / "play-disc" / "DOA2" / "datahdd2.afs").write_bytes(b"AFS\0")
            disc = Path(folder) / "doa3_disc"
            disc.mkdir()
            (disc / "bgm.afs").write_bytes(afs([adx + b"1"]))
            (disc / "voice.afs").write_bytes(b"AFS\0")
            (disc / "loadfile.afs").write_bytes(b"AFS\0")

            # 1. Writing to a non-install --out leaves private/launcher.json and mods/ untouched.
            other_out = Path(folder) / "other_jukebox"
            with mock.patch.object(soundtrack, "ROOT", str(root)), \
                    mock.patch.object(soundtrack, "find_encoder", return_value=None), \
                    mock.patch.object(soundtrack.subprocess, "call") as call, \
                    mock.patch.object(soundtrack.sys, "argv", ["import_soundtrack.py", str(disc), "--out", str(other_out)]):
                self.assertEqual(soundtrack.main(), 0)
            call.assert_not_called()
            self.assertFalse((root / "private" / "launcher.json").exists())

            with mock.patch.object(soundtrack, "ROOT", str(root)), \
                    mock.patch.object(soundtrack, "find_encoder", return_value=None), \
                    mock.patch.object(soundtrack.optional_discs, "remember_discs", side_effect=PermissionError), \
                    mock.patch.object(soundtrack.sys, "argv", ["import_soundtrack.py", str(disc), "--out", str(root / "jukebox")]), \
                    contextlib.redirect_stdout(io.StringIO()) as output:
                self.assertEqual(soundtrack.main(), 0)
            self.assertIn("soundtrack was still imported", output.getvalue())
            self.assertTrue((root / "jukebox" / "doa3" / "tracks.txt").is_file())

            # 2. In-game Jukebox import (game running): remembers doa3_source and defers costume write until restart.
            buf = io.StringIO()
            with mock.patch.object(soundtrack, "ROOT", str(root)), \
                    mock.patch.object(soundtrack, "find_encoder", return_value=None), \
                    mock.patch.dict(soundtrack.sys.modules, {"game_process": SimpleNamespace(game_running=lambda root: True)}), \
                    mock.patch.object(soundtrack.subprocess, "call") as call, \
                    mock.patch.object(soundtrack.sys, "argv", ["import_soundtrack.py", str(disc), "--out", str(root / "jukebox")]), \
                    contextlib.redirect_stdout(buf):
                self.assertEqual(soundtrack.main(), 0)
            call.assert_not_called()
            saved = json.loads((root / "private" / "launcher.json").read_text(encoding="utf-8"))
            self.assertEqual(saved["doa3_source"], str(disc.resolve()))
            self.assertIn("restart the game to load DOA3 costumes.", buf.getvalue())

            with mock.patch.object(soundtrack, "ROOT", str(root)), \
                    mock.patch.dict(soundtrack.sys.modules, {"game_process": None}), \
                    contextlib.redirect_stdout(io.StringIO()) as output:
                soundtrack._sync_doa3(disc)
            self.assertIn("soundtrack was still imported", output.getvalue())

            with mock.patch.object(soundtrack, "ROOT", str(root)), \
                    mock.patch.dict(soundtrack.sys.modules, {"game_process": SimpleNamespace(game_running=lambda root: True)}), \
                    mock.patch.object(soundtrack.optional_discs, "remembered_discs", return_value={}), \
                    contextlib.redirect_stdout(io.StringIO()) as output:
                soundtrack._sync_doa3(disc)
            self.assertIn("Import the disc again", output.getvalue())

            # 3. Offline Jukebox import (Launcher / CLI): runs DOA3 costume import immediately.
            buf = io.StringIO()
            with mock.patch.object(soundtrack, "ROOT", str(root)), \
                    mock.patch.object(soundtrack, "find_encoder", return_value=None), \
                    mock.patch.dict(soundtrack.sys.modules, {"game_process": SimpleNamespace(game_running=lambda root: False)}), \
                    mock.patch.object(soundtrack.subprocess, "call", side_effect=fake_doa3_costume_import) as call, \
                    mock.patch.object(soundtrack.sys, "argv", ["import_soundtrack.py", str(disc), "--out", str(root / "jukebox")]), \
                    contextlib.redirect_stdout(buf):
                self.assertEqual(soundtrack.main(), 0)
            call.assert_called_once()
            self.assertEqual(call.call_args.args[0][1:], [
                str(root / "tools" / "import_doa3_costumes.py"),
                "--doa3", str(disc.resolve()),
                "--disc", str(root / "private" / "play-disc"),
                "--out", str(root / "mods"),
            ])
            self.assertIn("DOA3 soundtrack and costumes imported.", buf.getvalue())


class JukeboxSyncTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.base = Path(self.tmp.name)
        self.root = self.base / "install"
        (self.root / "tools").mkdir(parents=True)
        (self.root / "tools" / "import_christie.py").write_text("# stub\n", encoding="utf-8")
        (self.root / "tools" / "import_doa4_costumes.py").write_text("# stub\n", encoding="utf-8")
        (self.root / "private" / "play-disc" / "DOA2").mkdir(parents=True)
        (self.root / "private" / "play-disc" / "DOA2.xbe").write_bytes(b"XBEH")
        (self.root / "private" / "play-disc" / "DOA2" / "datahdd2.afs").write_bytes(b"AFS\0")

    def make_doa4_disc(self, name="doa4_disc"):
        disc = self.base / name
        (disc / "SOUND").mkdir(parents=True)
        (disc / "SOUND" / "bgm_stream.xwb").write_bytes(b"DNBW")
        (disc / "snd.afs").write_bytes(b"AFS\0")
        return disc

    def make_doax_disc(self, name="doax_disc", *, archives=True):
        disc = self.base / name
        disc.mkdir(parents=True)
        (disc / "bgm.afs").write_bytes(b"AFS\0")
        (disc / "voice.afs").write_bytes(b"AFS\0")
        (disc / "xtalkamp.bin").write_bytes(b"x")
        if archives:
            (disc / "datahdd.afs").write_bytes(b"AFS\0\0\0\0\0")
            (disc / "datadvd.afs").write_bytes(b"AFS\0\0\0\0\0")
        return disc

    def make_christie_core(self):
        christie = self.root / "private" / "christie"
        christie.mkdir(parents=True, exist_ok=True)
        for name in ("christie.bin", "voice.afs", "cos00.xpr"):
            (christie / name).write_bytes(b"ok")
        return christie

    def fake_voice_import(self):
        def call(cmd):
            voices = self.root / "private" / "doa4-voice-all"
            sel = voices / "kas" / "selections"
            sel.mkdir(parents=True, exist_ok=True)
            (sel / "kas_HIT_LV1_01.wav").write_bytes(b"RIFF")
            expected = list(soundtrack.optional_discs._expected_doa4_fighters(self.root))
            (voices / ".import-complete").write_text(json.dumps({"fighters": expected}) + "\n", encoding="utf-8")
            return 0
        return call

    def test_doa4_voice_import_keeps_a_save_made_while_decoding(self):
        import contextlib
        import io
        import json
        import os
        import shutil

        root = self.root
        doa4 = self.make_doa4_disc()
        settings = root / "private" / "launcher.json"

        for before, saved_during, expected in ((None, None, True), (False, None, True),
                                               (True, False, False), (False, False, False)):
            with self.subTest(before=before, saved_during=saved_during):
                shutil.rmtree(root / "private" / "doa4-voice-all", ignore_errors=True)
                settings.write_text("{}" if before is None else json.dumps({"hitVoices": before}),
                                    encoding="utf-8")
                # Remember the disc up front, so the import itself leaves the file's stamp to this test.
                soundtrack.optional_discs.remember_discs(root, {"doa4": doa4.resolve()})

                def call(cmd):
                    if saved_during is not None:
                        stamp = settings.stat().st_mtime_ns + 1_000_000_000
                        data = json.loads(settings.read_text(encoding="utf-8"))
                        data["hitVoices"] = saved_during
                        settings.write_text(json.dumps(data), encoding="utf-8")
                        os.utime(settings, ns=(stamp, stamp))
                    return self.fake_voice_import()(cmd)

                with mock.patch.object(soundtrack, "ROOT", str(root)), \
                        mock.patch.object(soundtrack.optional_discs, "_doa4_costumes_available",
                                          return_value=False), \
                        mock.patch.object(soundtrack.optional_discs, "_has_christie_slope_throws",
                                          return_value=True), \
                        mock.patch.object(soundtrack.subprocess, "call", side_effect=call), \
                        contextlib.redirect_stdout(io.StringIO()) as out:
                    soundtrack._sync_doa4(str(doa4), soundtrack._settings_stamp(root))
                self.assertIs(json.loads(settings.read_text(encoding="utf-8"))["hitVoices"], expected)
                # The launchers turn Hit Voices on after an import, unless this line says otherwise.
                self.assertIn("DOA4 hit voices imported.", out.getvalue())
                self.assertEqual(soundtrack.HIT_VOICES_KEPT in out.getvalue(), saved_during is not None)

    def test_doa4_import_makes_the_stages(self):
        import contextlib
        import io
        discs = soundtrack.optional_discs
        for present, refresh, code, line in ((False, False, 0, "DOA4 stages imported."), (True, False, 0, None),
                                             (True, True, 0, "DOA4 stages imported."),
                                             (False, True, 1, "Warning: DOA4 stages import failed (1)."),
                                             (False, True, discs.RUNNING_EXIT,
                                              "DOA4 stages are imported when the game next starts.")):
            with self.subTest(present=present, refresh=refresh, code=code), \
                    mock.patch.object(discs, "_has_doa4_stages", return_value=present), \
                    mock.patch.object(discs, "_doa4_stages_available", return_value=True), \
                    mock.patch.object(discs, "_import_doa4_stages", return_value=code) as run, \
                    contextlib.redirect_stdout(io.StringIO()) as out:
                soundtrack._sync_doa4_stages("doa4.iso", refresh=refresh)
                self.assertEqual(run.called, line is not None)
                self.assertEqual(out.getvalue().splitlines()[1:], [line] if line else [])

    def test_doa4_import_keeps_a_hit_voices_save_made_during_the_album(self):
        import contextlib
        import io
        import os
        import shutil

        root = self.root
        doa4 = self.make_doa4_disc()
        settings = root / "private" / "launcher.json"
        remember = soundtrack.optional_discs.remember_discs

        for saved_during, first_save_fails, expected in ((None, False, True), (False, False, False),
                                                         (None, True, True), (False, True, False)):
            with self.subTest(saved_during=saved_during, first_save_fails=first_save_fails):
                shutil.rmtree(root / "private" / "doa4-voice-all", ignore_errors=True)
                # No disc is saved yet, so the import saves this one: not a choice of the player's.
                settings.write_text(json.dumps({"hitVoices": False}), encoding="utf-8")
                os.utime(settings, (1000, 1000))
                attempts = []

                def save(*args):
                    attempts.append(args)
                    if first_save_fails and len(attempts) == 1:
                        raise PermissionError("locked")
                    return remember(*args)

                def album(*_args):
                    if saved_during is not None:
                        data = json.loads(settings.read_text(encoding="utf-8"))
                        settings.write_text(json.dumps({**data, "hitVoices": saved_during}), encoding="utf-8")
                        os.utime(settings, (2000, 2000))
                    return 1

                with mock.patch.object(soundtrack, "ROOT", str(root)), \
                        mock.patch.object(soundtrack, "find_encoder", return_value=None), \
                        mock.patch.object(soundtrack, "resolve_ffmpeg", return_value="ffmpeg"), \
                        mock.patch.object(soundtrack, "import_doa4", side_effect=album), \
                        mock.patch.object(soundtrack.optional_discs, "remember_discs", save), \
                        mock.patch.object(soundtrack.optional_discs, "_doa4_costumes_available",
                                          return_value=False), \
                        mock.patch.object(soundtrack.optional_discs, "_has_christie_slope_throws",
                                          return_value=True), \
                        mock.patch.object(soundtrack.subprocess, "call", side_effect=self.fake_voice_import()), \
                        mock.patch.object(soundtrack.sys, "argv",
                                         ["import_soundtrack.py", str(doa4), "--out", str(root / "jukebox")]), \
                        contextlib.redirect_stdout(io.StringIO()) as out:
                    self.assertEqual(soundtrack.main(), 0)
                self.assertIs(json.loads(settings.read_text(encoding="utf-8"))["hitVoices"], expected)
                self.assertEqual(soundtrack.HIT_VOICES_KEPT in out.getvalue(), not expected)

    def test_doa4_music_from_a_second_disc_keeps_the_saved_ones_failure_and_a_hit_voices_save(self):
        import contextlib
        import io
        import os

        discs = soundtrack.optional_discs
        root = self.root
        second = self.make_doa4_disc()
        failed = root / discs.FAILED_DOA4["costumes"]
        settings = root / "private" / "launcher.json"
        self.fake_voice_import()([])  # the voices are there already

        def album(*_args):
            settings.write_text(json.dumps({"hitVoices": False}), encoding="utf-8")
            os.utime(settings, (2000, 2000))
            return 1

        for source, kept in ((self.base / "first.iso", True), (second, False)):
            with self.subTest(source=source):
                failed.write_text(f"{source.resolve()}\n", encoding="utf-8")
                with mock.patch.object(soundtrack, "ROOT", str(root)), \
                        mock.patch.object(soundtrack, "find_encoder", return_value=None), \
                        mock.patch.object(soundtrack, "resolve_ffmpeg", return_value="ffmpeg"), \
                        mock.patch.object(soundtrack, "import_doa4", side_effect=album), \
                        mock.patch.object(discs, "_doa4_costumes_available", return_value=False), \
                        mock.patch.object(discs, "_has_christie_slope_throws", return_value=True), \
                        mock.patch.object(soundtrack.sys, "argv",
                                         ["import_soundtrack.py", str(second), "--out", str(root / "jukebox")]), \
                        contextlib.redirect_stdout(io.StringIO()) as out:
                    self.assertEqual(soundtrack.main(), 0)
                self.assertEqual(failed.exists(), kept)
                self.assertIn(soundtrack.HIT_VOICES_KEPT, out.getvalue())

    def test_every_launcher_looks_for_the_kept_hit_voices_line(self):
        for name in ("launcher.cs", "launcher_sdl.cpp", "launcher_macos.swift"):
            text = (Path(soundtrack.__file__).parent / name).read_text(encoding="utf-8")
            self.assertIn(f'"{soundtrack.HIT_VOICES_KEPT}"', text, name)

    def test_doa4_jukebox_import_syncs_voices_costumes_and_slope_throws(self):
        import contextlib
        import io
        import json
        from test_optional_discs import fake_doa4_costume_import

        root = self.root
        doa4 = self.make_doa4_disc()
        doa3 = self.base / "doa3_disc"
        doa3.mkdir()
        (doa3 / "bgm.afs").write_bytes(b"AFS\0")
        (doa3 / "voice.afs").write_bytes(b"AFS\0")
        christie = self.make_christie_core()
        (root / "private" / "launcher.json").write_text(
            json.dumps({"doa3_source": str(doa3)}) + "\n", encoding="utf-8"
        )
        commands = []

        def call(cmd):
            commands.append(cmd)
            script = Path(cmd[1]).name
            if script == "import_doa4_voices.py":
                return self.fake_voice_import()(cmd)
            if script == "import_doa4_costumes.py":
                return fake_doa4_costume_import(cmd)
            if script == "import_christie.py":
                (christie / "edges.bin").write_bytes(b"edges")
                return 0
            raise AssertionError(f"unexpected command {cmd}")

        buf = io.StringIO()
        with mock.patch.object(soundtrack, "ROOT", str(root)), \
                mock.patch.object(soundtrack, "find_encoder", return_value=None), \
                mock.patch.object(soundtrack, "resolve_ffmpeg", return_value="ffmpeg"), \
                mock.patch.object(soundtrack, "import_doa4", return_value=1), \
                mock.patch.object(soundtrack.optional_discs, "_doa3_supports_christie", return_value=True), \
                mock.patch.dict(soundtrack.sys.modules,
                                {"game_process": SimpleNamespace(game_running=lambda root: False)}), \
                mock.patch.object(soundtrack.subprocess, "call", side_effect=call), \
                mock.patch.object(soundtrack.sys, "argv",
                                 ["import_soundtrack.py", str(doa4), "--out", str(root / "jukebox")]), \
                contextlib.redirect_stdout(buf):
            self.assertEqual(soundtrack.main(), 0)
        self.assertIn("DOA4 hit voices imported.", buf.getvalue())
        self.assertIn("DOA4 costumes imported.", buf.getvalue())
        self.assertIn("Christie DOA4 slope throws imported.", buf.getvalue())
        saved = json.loads((root / "private" / "launcher.json").read_text(encoding="utf-8"))
        self.assertEqual(saved["doa4_source"], str(doa4.resolve()))
        self.assertTrue(saved["hitVoices"])
        self.assertEqual([Path(command[1]).name for command in commands],
                         ["import_doa4_voices.py", "import_doa4_costumes.py", "import_christie.py"])
        self.assertEqual(commands[2][1:], [
            str(root / "tools" / "import_christie.py"), str(doa3.resolve()),
            "--doa4", str(doa4.resolve()), "--disc", str(root / "private" / "play-disc"),
            "--replacing", soundtrack.optional_discs._christie_identity(root),
        ])

        # A second import finds every asset already present and imports nothing again.
        commands.clear()
        with mock.patch.object(soundtrack, "ROOT", str(root)), \
                mock.patch.object(soundtrack, "find_encoder", return_value=None), \
                mock.patch.object(soundtrack, "resolve_ffmpeg", return_value="ffmpeg"), \
                mock.patch.object(soundtrack, "import_doa4", return_value=1), \
                mock.patch.dict(soundtrack.sys.modules,
                                {"game_process": SimpleNamespace(game_running=lambda root: False)}), \
                mock.patch.object(soundtrack.subprocess, "call", side_effect=call), \
                mock.patch.object(soundtrack.sys, "argv",
                                 ["import_soundtrack.py", str(doa4), "--out", str(root / "jukebox")]), \
                contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(soundtrack.main(), 0)
        self.assertEqual(commands, [])

    def test_doa4_sync_defers_mods_while_game_runs_and_without_a_build(self):
        import contextlib
        import io

        root = self.root
        doa4 = self.make_doa4_disc()
        self.make_christie_core()

        def run_main(running, call, extra=()):
            with contextlib.ExitStack() as stack:
                stack.enter_context(mock.patch.object(soundtrack, "ROOT", str(root)))
                stack.enter_context(mock.patch.object(soundtrack, "find_encoder", return_value=None))
                stack.enter_context(mock.patch.object(soundtrack, "resolve_ffmpeg", return_value="ffmpeg"))
                stack.enter_context(mock.patch.object(soundtrack, "import_doa4", return_value=1))
                stack.enter_context(mock.patch.dict(
                    soundtrack.sys.modules,
                    {"game_process": SimpleNamespace(game_running=lambda _root: running)}))
                stack.enter_context(mock.patch.object(
                    soundtrack.sys, "argv",
                    ["import_soundtrack.py", str(doa4), "--out", str(root / "jukebox")]))
                stack.enter_context(mock.patch.object(soundtrack.subprocess, "call", side_effect=call))
                for patcher in extra:
                    stack.enter_context(patcher)
                buf = io.StringIO()
                stack.enter_context(contextlib.redirect_stdout(buf))
                self.assertEqual(soundtrack.main(), 0)
                return buf.getvalue()

        calls = []

        def call(cmd):
            calls.append(cmd)
            return self.fake_voice_import()(cmd)

        output = run_main(True, call)
        self.assertEqual(len(calls), 1)
        self.assertEqual(Path(calls[0][1]).name, "import_doa4_voices.py")
        self.assertIn("restart the game to load DOA4 costumes and slope throws.", output)

        def no_call(cmd):
            raise AssertionError(f"unexpected command {cmd}")

        output = run_main(
            True, no_call,
            extra=(mock.patch.object(soundtrack.optional_discs, "remembered_discs", return_value={}),),
        )
        self.assertIn("Warning: DOA4 costumes and slope throws cannot use the saved disc on restart.", output)

        # Without a built disc, costumes and slope throws wait for the build.
        (root / "private" / "play-disc" / "DOA2" / "datahdd2.afs").unlink()
        output = run_main(False, no_call)
        self.assertIn("build the game to finish importing DOA4 costumes and slope throws.", output)

    def test_doa4_source_is_remembered_before_album_publishes(self):
        import contextlib
        import io
        import json

        root = self.root
        doa4 = self.make_doa4_disc()
        seen_before_publish = []

        def fake_import_doa4(*_args):
            settings_path = root / "private" / "launcher.json"
            if settings_path.is_file():
                seen_before_publish.append(json.loads(settings_path.read_text(encoding="utf-8")).get("doa4_source"))
            raise KeyboardInterrupt

        with mock.patch.object(soundtrack, "ROOT", str(root)), \
                mock.patch.object(soundtrack, "find_encoder", return_value=None), \
                mock.patch.object(soundtrack, "resolve_ffmpeg", return_value="ffmpeg"), \
                mock.patch.object(soundtrack, "import_doa4", side_effect=fake_import_doa4), \
                mock.patch.object(soundtrack.sys, "argv",
                                 ["import_soundtrack.py", str(doa4), "--out", str(root / "jukebox")]), \
                contextlib.redirect_stdout(io.StringIO()):
            with self.assertRaises(KeyboardInterrupt):
                soundtrack.main()
        self.assertEqual(seen_before_publish, [str(doa4.resolve())])

    def test_an_unfinished_doa4_import_keeps_the_disc_play_still_needs(self):
        import contextlib
        import io
        import json
        from test_optional_discs import fake_doa4_costume_import

        root = self.root
        first, second = self.make_doa4_disc("first"), self.make_doa4_disc("second")
        gone = self.base / "gone"
        settings = root / "private" / "launcher.json"
        imported = lambda *_args: 1

        def killed(*_args):
            raise KeyboardInterrupt

        cases = (
            # case, saved disc, album import, game running, costume import, the disc Play then uses
            ("cancelled album", first, killed, False, None, first),
            ("failed costumes", first, imported, False, lambda _cmd: 2, first),
            ("cancelled costumes", first, imported, False, killed, first),
            ("unstartable costumes", first, imported, False, mock.Mock(side_effect=OSError("blocked")), first),
            ("left for the next start", first, imported, True, None, second),
            ("refused for a game started meanwhile", first, imported, False,
             lambda _cmd: soundtrack.optional_discs.RUNNING_EXIT, second),
            ("finished", first, imported, False, fake_doa4_costume_import, second),
            ("cancelled, saved disc gone", gone, killed, False, None, second),
            ("failed costumes, saved disc gone", gone, imported, False, lambda _cmd: 2, second),
        )
        for case, saved, album, running, costumes, expected in cases:
            with self.subTest(case):
                (root / "mods" / soundtrack.optional_discs.DOA4_COSTUMES_RECEIPT).unlink(missing_ok=True)
                settings.write_text(json.dumps({"doa4_source": str(saved)}), encoding="utf-8")
                with mock.patch.object(soundtrack, "ROOT", str(root)), \
                        mock.patch.object(soundtrack, "find_encoder", return_value=None), \
                        mock.patch.object(soundtrack, "resolve_ffmpeg", return_value="ffmpeg"), \
                        mock.patch.object(soundtrack, "import_doa4", side_effect=album), \
                        mock.patch.object(soundtrack.optional_discs, "_has_doa4_voices", return_value=True), \
                        mock.patch.dict(soundtrack.sys.modules,
                                        {"game_process": SimpleNamespace(game_running=lambda _root: running)}), \
                        mock.patch.object(soundtrack.subprocess, "call", side_effect=costumes), \
                        mock.patch.object(soundtrack.sys, "argv",
                                         ["import_soundtrack.py", str(second), "--out", str(root / "jukebox")]), \
                        contextlib.redirect_stdout(io.StringIO()), contextlib.suppress(KeyboardInterrupt):
                    soundtrack.main()
                self.assertEqual(soundtrack.optional_discs.remembered_discs(root, needed=("doa4",)),
                                 {"doa4": expected.resolve()})

    def test_doa4_sync_reports_asset_failures_and_remember_errors(self):
        import contextlib
        import io

        root = self.root
        doa4 = self.make_doa4_disc()
        doa3 = self.base / "doa3_disc"
        doa3.mkdir()
        (doa3 / "bgm.afs").write_bytes(b"AFS\0")
        (doa3 / "voice.afs").write_bytes(b"AFS\0")
        (root / "private" / "launcher.json").write_text(
            json.dumps({"doa3_source": str(doa3)}) + "\n", encoding="utf-8"
        )
        self.make_christie_core()

        def failing(cmd):
            script = Path(cmd[1]).name
            if script == "import_doa4_voices.py":
                return 5
            if script == "import_doa4_costumes.py":
                return 2
            if script == "import_christie.py":
                return 3
            raise AssertionError(f"unexpected command {cmd}")

        def run_main(call, extra=()):
            with contextlib.ExitStack() as stack:
                stack.enter_context(mock.patch.object(soundtrack, "ROOT", str(root)))
                stack.enter_context(mock.patch.object(soundtrack, "find_encoder", return_value=None))
                stack.enter_context(mock.patch.object(soundtrack, "resolve_ffmpeg", return_value="ffmpeg"))
                stack.enter_context(mock.patch.object(soundtrack, "import_doa4", return_value=1))
                stack.enter_context(mock.patch.object(soundtrack.optional_discs, "_doa3_supports_christie", return_value=True))
                stack.enter_context(mock.patch.dict(
                    soundtrack.sys.modules,
                    {"game_process": SimpleNamespace(game_running=lambda _root: False)}))
                stack.enter_context(mock.patch.object(
                    soundtrack.sys, "argv",
                    ["import_soundtrack.py", str(doa4), "--out", str(root / "jukebox")]))
                stack.enter_context(mock.patch.object(soundtrack.subprocess, "call", side_effect=call))
                for patcher in extra:
                    stack.enter_context(patcher)
                buf = io.StringIO()
                stack.enter_context(contextlib.redirect_stdout(buf))
                self.assertEqual(soundtrack.main(), 0)
                return buf.getvalue()

        output = run_main(failing)
        self.assertIn("Warning: DOA4 hit voices import exited with 5; soundtrack was still imported.", output)
        self.assertIn("Warning: DOA4 costumes import exited with 2; soundtrack was still imported.", output)
        self.assertIn("Warning: DOA4 slope throws import exited with 3; soundtrack was still imported.", output)

        (root / "private" / "launcher.json").unlink()  # no saved disc, so this one must be saved first
        output = run_main(
            failing,
            extra=(mock.patch.object(soundtrack.optional_discs, "remember_discs",
                                     side_effect=PermissionError),),
        )
        self.assertIn("Warning: DOA4 extras import failed", output)
        self.assertIn("soundtrack was still imported", output)

    def test_doa4_sync_only_runs_for_install_disc_or_folder_sources(self):
        import contextlib
        import io

        root = self.root
        doa4 = self.make_doa4_disc()

        def run_main(argv):
            with mock.patch.object(soundtrack, "ROOT", str(root)), \
                    mock.patch.object(soundtrack, "find_encoder", return_value=None), \
                    mock.patch.object(soundtrack, "resolve_ffmpeg", return_value="ffmpeg"), \
                    mock.patch.object(soundtrack, "import_doa4", return_value=1), \
                    mock.patch.object(soundtrack.sys, "argv", argv), \
                    contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(soundtrack.main(), 0)

        # Passing a loose sound bank inside a real disc folder imports music only.
        run_main(["import_soundtrack.py", str(doa4 / "snd.afs"), "--out", str(root / "jukebox")])
        self.assertFalse((root / "private" / "launcher.json").exists())

        # A non-install --out never touches private/launcher.json or private assets.
        run_main(["import_soundtrack.py", str(doa4), "--out", str(self.base / "other_jukebox")])
        self.assertFalse((root / "private" / "launcher.json").exists())

        # --soundtrack-only skips extras sync (used by optional_discs.import_optional_assets).
        run_main(["import_soundtrack.py", "--soundtrack-only", str(doa4), "--out", str(root / "jukebox")])
        self.assertFalse((root / "private" / "launcher.json").exists())

    def test_doa4_sync_warns_when_slope_throws_skip_without_doa3_source(self):
        import contextlib
        import io

        root = self.root
        doa4 = self.make_doa4_disc()
        self.make_christie_core()
        # Pre-mark voices and costumes present so only Christie slope throws are needed,
        # without any remembered doa3_source.
        voices = root / "private" / "doa4-voice-all"
        (voices / "kas" / "selections").mkdir(parents=True)
        (voices / "kas" / "selections" / "kas_HIT_LV1_01.wav").write_bytes(b"RIFF")
        (voices / soundtrack.optional_discs.DOA4_VOICES_RECEIPT).write_text(
            json.dumps({"fighters": list(soundtrack.optional_discs._expected_doa4_fighters(root))}),
            encoding="utf-8",
        )
        (root / "mods").mkdir(parents=True, exist_ok=True)
        (root / "mods" / soundtrack.optional_discs.DOA4_COSTUMES_RECEIPT).write_text(
            json.dumps({"layout": soundtrack.optional_discs.DOA4_COSTUMES_LAYOUT, "christie": True}),
            encoding="utf-8",
        )
        buf = io.StringIO()
        with mock.patch.object(soundtrack, "ROOT", str(root)), \
                mock.patch.object(soundtrack, "find_encoder", return_value=None), \
                mock.patch.object(soundtrack, "resolve_ffmpeg", return_value="ffmpeg"), \
                mock.patch.object(soundtrack, "import_doa4", return_value=1), \
                mock.patch.dict(soundtrack.sys.modules,
                                {"game_process": SimpleNamespace(game_running=lambda _root: False)}), \
                mock.patch.object(soundtrack.sys, "argv",
                                 ["import_soundtrack.py", str(doa4), "--out", str(root / "jukebox")]), \
                contextlib.redirect_stdout(buf):
            self.assertEqual(soundtrack.main(), 0)
        self.assertNotIn("Christie DOA4 slope throws imported.", buf.getvalue())
        self.assertIn("Warning: DOA4 slope throws need a DOA3 Japan (3.1) or Europe (3.2) disc", buf.getvalue())

        # A newer Christie import that won over this one is no missing disc.
        def newer_import(*_args):
            (root / "private" / "christie" / "christie.bin").write_bytes(b"newer")
            return 0

        with mock.patch.object(soundtrack, "ROOT", str(root)), \
                mock.patch.dict(soundtrack.sys.modules,
                                {"game_process": SimpleNamespace(game_running=lambda _root: False)}), \
                mock.patch.object(soundtrack.optional_discs, "_import_christie_slope_throws", newer_import), \
                contextlib.redirect_stdout(io.StringIO()) as buf:
            soundtrack._sync_doa4(str(doa4), None)
        self.assertNotIn("Warning", buf.getvalue())

    def test_doaxbv_jukebox_import_remembers_disc_and_writes_swimsuit_path(self):
        import contextlib
        import io
        import json

        root = self.root
        disc = self.make_doax_disc()
        argv = ["import_soundtrack.py", str(disc), "--out", str(root / "jukebox")]
        with mock.patch.object(soundtrack, "ROOT", str(root)), \
                mock.patch.object(soundtrack, "find_encoder", return_value=None), \
                mock.patch.object(soundtrack, "import_doax", return_value=1), \
                mock.patch.object(soundtrack.sys, "argv", argv), \
                contextlib.redirect_stdout(io.StringIO()) as buf:
            self.assertEqual(soundtrack.main(), 0)
        saved = json.loads((root / "private" / "launcher.json").read_text(encoding="utf-8"))
        self.assertEqual(saved["doaxbv_source"], str(disc.resolve()))
        self.assertEqual((root / "private" / "doaxbv-path.txt").read_text(encoding="utf-8").strip(),
                         str(disc.resolve()))
        self.assertIn("swimsuits will use this disc", buf.getvalue())

        # A DOAXBV ISO is remembered and written to private/doaxbv-path.txt too.
        image = self.base / "beach.iso"
        image.write_bytes(b"iso")
        valid_iso = mock.Mock()
        valid_iso.find.side_effect = lambda name: (0, 8) if name in ("datahdd.afs", "datadvd.afs") else None
        valid_iso.read_at.return_value = b"AFS\0\0\0\0\0"
        argv = ["import_soundtrack.py", str(image), "--out", str(root / "jukebox")]
        with mock.patch.object(soundtrack, "ROOT", str(root)), \
                mock.patch.object(soundtrack, "find_encoder", return_value=None), \
                mock.patch.object(soundtrack, "open_source", return_value=valid_iso), \
                mock.patch.object(soundtrack, "detect", return_value="doaxbv"), \
                mock.patch.object(soundtrack, "import_doax", return_value=1), \
                mock.patch.object(soundtrack.sys, "argv", argv), \
                contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(soundtrack.main(), 0)
        self.assertEqual((root / "private" / "doaxbv-path.txt").read_text(encoding="utf-8").strip(),
                         str(image.resolve()))

        # An ISO missing readable swimsuit archives reports music-only and preserves the existing path.
        bad_iso = mock.Mock()
        bad_iso.find.side_effect = lambda name: (0, 8) if name == "datahdd.afs" else None
        bad_iso.read_at.return_value = b"AFS\0\0\0\0\0"
        bad_image = self.base / "music_only.iso"
        bad_image.write_bytes(b"iso")
        buf = io.StringIO()
        argv = ["import_soundtrack.py", str(bad_image), "--out", str(root / "jukebox")]
        with mock.patch.object(soundtrack, "ROOT", str(root)), \
                mock.patch.object(soundtrack, "find_encoder", return_value=None), \
                mock.patch.object(soundtrack, "open_source", return_value=bad_iso), \
                mock.patch.object(soundtrack, "detect", return_value="doaxbv"), \
                mock.patch.object(soundtrack, "import_doax", return_value=1), \
                mock.patch.object(soundtrack.sys, "argv", argv), \
                contextlib.redirect_stdout(buf):
            self.assertEqual(soundtrack.main(), 0)
        self.assertEqual((root / "private" / "doaxbv-path.txt").read_text(encoding="utf-8").strip(),
                         str(image.resolve()))
        self.assertIn("music only", buf.getvalue())
        settings = root / "private" / "launcher.json"
        self.assertEqual(json.loads(settings.read_text(encoding="utf-8"))["doaxbv_source"], str(bad_image.resolve()))

        # A Gameplay disc choice saved while import_doax runs is not overwritten, in either file.
        path_file = root / "private" / "doaxbv-path.txt"
        newer = self.base / "newer.iso"

        def choose_newer_during_import(*_args):
            path_file.write_text(str(newer) + "\n", encoding="utf-8")
            settings.write_text(json.dumps({"doaxbv_source": str(newer)}), encoding="utf-8")
            return 1

        for source, message in ((valid_iso, "kept the newer DOAXBV disc choice"), (bad_iso, "music only")):
            path_file.write_text("/older.iso\n", encoding="utf-8")
            buf = io.StringIO()
            argv = ["import_soundtrack.py", str(image), "--out", str(root / "jukebox")]
            with mock.patch.object(soundtrack, "ROOT", str(root)), \
                    mock.patch.object(soundtrack, "find_encoder", return_value=None), \
                    mock.patch.object(soundtrack, "open_source", return_value=source), \
                    mock.patch.object(soundtrack, "detect", return_value="doaxbv"), \
                    mock.patch.object(soundtrack, "import_doax", side_effect=choose_newer_during_import), \
                    mock.patch.object(soundtrack.sys, "argv", argv), \
                    contextlib.redirect_stdout(buf):
                self.assertEqual(soundtrack.main(), 0)
            self.assertEqual(path_file.read_text(encoding="utf-8").strip(), str(newer))
            self.assertEqual(json.loads(settings.read_text(encoding="utf-8"))["doaxbv_source"], str(newer))
            self.assertIn(message, buf.getvalue())

    def test_doaxbv_jukebox_import_does_not_clobber_path_for_loose_bank_or_partial_folder(self):
        import contextlib
        import io
        import json

        root = self.root
        disc = self.make_doax_disc()
        path_file = root / "private" / "doaxbv-path.txt"
        path_file.parent.mkdir(parents=True, exist_ok=True)
        path_file.write_text("/existing/doaxbv.iso\n", encoding="utf-8")

        argv = ["import_soundtrack.py", str(disc / "bgm.afs"), "--out", str(root / "jukebox")]
        with mock.patch.object(soundtrack, "ROOT", str(root)), \
                mock.patch.object(soundtrack, "find_encoder", return_value=None), \
                mock.patch.object(soundtrack, "import_doax", return_value=1), \
                mock.patch.object(soundtrack.sys, "argv", argv), \
                contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(soundtrack.main(), 0)
        self.assertEqual(path_file.read_text(encoding="utf-8"), "/existing/doaxbv.iso\n")
        self.assertFalse((root / "private" / "launcher.json").exists())

        # A folder without datahdd.afs/datadvd.afs is remembered but cannot be used by the swimsuits.
        partial = self.make_doax_disc("doax_partial", archives=False)
        argv = ["import_soundtrack.py", str(partial), "--out", str(root / "jukebox")]
        with mock.patch.object(soundtrack, "ROOT", str(root)), \
                mock.patch.object(soundtrack, "find_encoder", return_value=None), \
                mock.patch.object(soundtrack, "import_doax", return_value=1), \
                mock.patch.object(soundtrack.sys, "argv", argv), \
                contextlib.redirect_stdout(io.StringIO()) as buf:
            self.assertEqual(soundtrack.main(), 0)
        self.assertIn("DOAXBV soundtrack imported (music only)", buf.getvalue())
        self.assertEqual(path_file.read_text(encoding="utf-8"), "/existing/doaxbv.iso\n")
        saved = json.loads((root / "private" / "launcher.json").read_text(encoding="utf-8"))
        self.assertEqual(saved["doaxbv_source"], str(partial.resolve()))

    def test_doa3_unified_import_syncs_christie_and_costumes(self):
        import contextlib
        import io
        import json
        from test_optional_discs import fake_doa3_costume_import

        root = self.root
        (root / "tools" / "import_doa3_costumes.py").write_text("# stub\n", encoding="utf-8")
        adx = b"\x80\x00\x00\x20" + bytes(100)
        disc = self.base / "doa3_jp"
        disc.mkdir()
        (disc / "bgm.afs").write_bytes(afs([adx + b"1"]))
        (disc / "voice.afs").write_bytes(b"AFS\0")
        (disc / "loadfile.afs").write_bytes(b"AFS\0")
        (disc / "default.xbe").write_bytes(b"XBEH")

        # 1. US disc (no Christie): imports soundtrack + costumes and prints the region note.
        buf = io.StringIO()
        argv = ["import_soundtrack.py", str(disc), "--out", str(root / "jukebox")]
        with mock.patch.object(soundtrack, "ROOT", str(root)), \
                mock.patch.object(soundtrack, "find_encoder", return_value=None), \
                mock.patch.object(soundtrack.optional_discs, "_doa3_supports_christie", return_value=False), \
                mock.patch.dict(soundtrack.sys.modules, {"game_process": SimpleNamespace(game_running=lambda _r: False)}), \
                mock.patch.object(soundtrack.subprocess, "call", side_effect=fake_doa3_costume_import) as call, \
                mock.patch.object(soundtrack.sys, "argv", argv), \
                contextlib.redirect_stdout(buf):
            self.assertEqual(soundtrack.main(), 0)
        call.assert_called_once()
        self.assertIn("DOA3 soundtrack and costumes imported.", buf.getvalue())
        self.assertIn("Japan (3.1) or Europe (3.2)", buf.getvalue())

        # 2. JP/EU disc while game is running: queues Christie for next launch.
        buf = io.StringIO()
        with mock.patch.object(soundtrack, "ROOT", str(root)), \
                mock.patch.object(soundtrack, "find_encoder", return_value=None), \
                mock.patch.object(soundtrack.optional_discs, "_doa3_supports_christie", return_value=True), \
                mock.patch.dict(soundtrack.sys.modules, {"game_process": SimpleNamespace(game_running=lambda _r: True)}), \
                mock.patch.object(soundtrack.subprocess, "call") as call, \
                mock.patch.object(soundtrack.sys, "argv", argv), \
                contextlib.redirect_stdout(buf):
            self.assertEqual(soundtrack.main(), 0)
        call.assert_not_called()
        self.assertIn("restart the game to load DOA3 Christie.", buf.getvalue())
        queued = json.loads((root / "private" / "queued-extras.json").read_text(encoding="utf-8"))
        self.assertEqual(queued["doa3"], str(disc.resolve()))

        # 3. JP/EU disc offline with --refresh: upgrades costumes + imports Christie (even if a
        #    partial saved DOA4 folder fails slope throws) and clears the stale queue entry.
        partial_doa4 = self.make_doa4_disc("partial_doa4")
        soundtrack.optional_discs.remember_discs(root, {"doa4": partial_doa4})
        calls = []

        def fake_refresh_call(cmd):
            script_name = Path(cmd[1]).name
            calls.append((script_name, list(cmd)))
            if script_name == "import_christie.py":
                return 1 if "--doa4" in cmd else 0
            if script_name == "import_doa3_costumes.py":
                return fake_doa3_costume_import(cmd)
            return 0

        buf = io.StringIO()
        refresh_argv = ["import_soundtrack.py", "--refresh", str(disc), "--out", str(root / "jukebox")]
        with mock.patch.object(soundtrack, "ROOT", str(root)), \
                mock.patch.object(soundtrack, "find_encoder", return_value=None), \
                mock.patch.object(soundtrack.optional_discs, "_doa3_supports_christie", return_value=True), \
                mock.patch.dict(soundtrack.sys.modules, {"game_process": SimpleNamespace(game_running=lambda _r: False)}), \
                mock.patch.object(soundtrack.subprocess, "call", side_effect=fake_refresh_call), \
                mock.patch.object(soundtrack.sys, "argv", refresh_argv), \
                contextlib.redirect_stdout(buf):
            self.assertEqual(soundtrack.main(), 0)
        self.assertEqual([name for name, _ in calls],
                         ["import_christie.py", "import_christie.py", "import_doa3_costumes.py"])
        self.assertIn("--doa4", calls[0][1])
        self.assertNotIn("--doa4", calls[1][1])
        self.assertIn("DOA3 soundtrack, costumes, and playable Christie imported.", buf.getvalue())
        self.assertFalse((root / "private" / "queued-extras.json").exists())

        # 4. RUNNING_EXIT during Christie import queues Christie instead of warning as failed.
        buf = io.StringIO()
        with mock.patch.object(soundtrack, "ROOT", str(root)), \
                mock.patch.object(soundtrack, "find_encoder", return_value=None), \
                mock.patch.object(soundtrack.optional_discs, "_doa3_supports_christie", return_value=True), \
                mock.patch.dict(soundtrack.sys.modules, {"game_process": SimpleNamespace(game_running=lambda _r: False)}), \
                mock.patch.object(soundtrack.subprocess, "call", return_value=soundtrack.optional_discs.RUNNING_EXIT), \
                mock.patch.object(soundtrack.sys, "argv", argv), \
                contextlib.redirect_stdout(buf):
            self.assertEqual(soundtrack.main(), 0)
        self.assertIn("restart the game to load DOA3 Christie.", buf.getvalue())
        self.assertTrue((root / "private" / "queued-extras.json").is_file())

    def test_doa4_import_without_ffmpeg_still_imports_costumes(self):
        import contextlib
        import io
        import json
        from test_optional_discs import fake_doa4_costume_import

        root = self.root
        disc = self.make_doa4_disc("doa4_no_ffmpeg")
        buf = io.StringIO()
        argv = ["import_soundtrack.py", "--refresh", str(disc), "--out", str(root / "jukebox")]
        with mock.patch.object(soundtrack, "ROOT", str(root)), \
                mock.patch.object(soundtrack, "resolve_ffmpeg", side_effect=ValueError("FFmpeg lacks the XMA decoder required by DOA4")), \
                mock.patch.dict(soundtrack.sys.modules, {"game_process": SimpleNamespace(game_running=lambda _r: False)}), \
                mock.patch.object(soundtrack.subprocess, "call", side_effect=fake_doa4_costume_import) as call, \
                mock.patch.object(soundtrack.sys, "argv", argv), \
                contextlib.redirect_stdout(buf):
            self.assertEqual(soundtrack.main(), 0)
        call.assert_called_once()
        self.assertEqual(Path(call.call_args.args[0][1]).name, "import_doa4_costumes.py")
        self.assertIn("Warning: DOA4 soundtrack and hit voices need FFmpeg", buf.getvalue())
        self.assertIn("DOA4 costumes imported.", buf.getvalue())

        # Without FFmpeg, a DOA4 refresh whose costumes fail and whose slope throws lack a JP/EU DOA3
        # disc must not falsely claim success from an existing edges.bin.
        christie = self.make_christie_core()
        (christie / "edges.bin").write_bytes(b"old")
        with mock.patch.object(soundtrack, "ROOT", str(root)), \
                mock.patch.object(soundtrack, "resolve_ffmpeg", side_effect=ValueError("FFmpeg lacks the XMA decoder required by DOA4")), \
                mock.patch.dict(soundtrack.sys.modules, {"game_process": SimpleNamespace(game_running=lambda _r: False)}), \
                mock.patch.object(soundtrack.subprocess, "call", return_value=1), \
                mock.patch.object(soundtrack.sys, "argv", argv), \
                contextlib.redirect_stdout(io.StringIO()) as err_buf:
            with self.assertRaises(SystemExit):
                soundtrack.main()
        self.assertNotIn("Christie DOA4 slope throws imported.", err_buf.getvalue())

        # Refreshing DOA4 while the game is running queues costumes without promising slope throws when no DOA3 disc is saved.
        buf = io.StringIO()
        with mock.patch.object(soundtrack, "ROOT", str(root)), \
                mock.patch.object(soundtrack, "resolve_ffmpeg", return_value="ffmpeg"), \
                mock.patch.object(soundtrack, "import_doa4", return_value=1), \
                mock.patch.dict(soundtrack.sys.modules, {"game_process": SimpleNamespace(game_running=lambda _r: True)}), \
                mock.patch.object(soundtrack.subprocess, "call", side_effect=self.fake_voice_import()), \
                mock.patch.object(soundtrack.sys, "argv", argv), \
                contextlib.redirect_stdout(buf):
            self.assertEqual(soundtrack.main(), 0)
        self.assertIn("Kept the existing Christie DOA4 slope throws", buf.getvalue())
        self.assertIn("restart the game to load DOA4 costumes.", buf.getvalue())
        queued = json.loads((root / "private" / "queued-extras.json").read_text(encoding="utf-8"))
        self.assertEqual(queued["doa4"], str(disc.resolve()))

        # Without FFmpeg on an unbuilt game, exit cleanly with the FFmpeg error rather than crashing.
        (root / "private" / "play-disc" / "DOA2" / "datahdd2.afs").unlink()
        with mock.patch.object(soundtrack, "ROOT", str(root)), \
                mock.patch.object(soundtrack, "resolve_ffmpeg", side_effect=ValueError("FFmpeg lacks the XMA decoder required by DOA4")), \
                mock.patch.dict(soundtrack.sys.modules, {"game_process": SimpleNamespace(game_running=lambda _r: False)}), \
                mock.patch.object(soundtrack.sys, "argv", argv), \
                contextlib.redirect_stdout(io.StringIO()):
            with self.assertRaises(SystemExit):
                soundtrack.main()

    def test_doaxbv_swimsuit_only_folder_and_datahdd_are_detected_and_saved(self):
        import contextlib
        import io

        root = self.root
        suits_dir = self.base / "doax_suits"
        suits_dir.mkdir()
        (suits_dir / "datahdd.afs").write_bytes(b"AFS\0\0\0\0\0")
        (suits_dir / "datadvd.afs").write_bytes(b"AFS\0\0\0\0\0")

        for picked in (suits_dir, suits_dir / "datahdd.afs"):
            buf = io.StringIO()
            with mock.patch.object(soundtrack, "ROOT", str(root)), \
                    mock.patch.object(soundtrack.sys, "argv", ["import_soundtrack.py", "--detect", str(picked)]), \
                    contextlib.redirect_stdout(buf):
                self.assertEqual(soundtrack.main(), 0)
            self.assertEqual(buf.getvalue().strip(), "doaxbv")

        buf = io.StringIO()
        argv = ["import_soundtrack.py", str(suits_dir / "datahdd.afs"), "--out", str(root / "jukebox")]
        with mock.patch.object(soundtrack, "ROOT", str(root)), \
                mock.patch.object(soundtrack.sys, "argv", argv), \
                contextlib.redirect_stdout(buf):
            self.assertEqual(soundtrack.main(), 0)
        self.assertIn(f"DOAXBV swimsuits disc set to {suits_dir.name}.", buf.getvalue())
        self.assertEqual((root / "private" / "doaxbv-path.txt").read_text(encoding="utf-8").strip(),
                         str(suits_dir.resolve()))

    def test_playstation_discs_import_their_costumes(self):
        cue = Path(self.enterContext(tempfile.TemporaryDirectory())) / "Dead or Alive.cue"
        cue.write_bytes(b"")
        for args, code, imports in ((["--detect"], 0, 0), ([], 75, 1)):
            out = io.StringIO()
            with mock.patch.object(soundtrack.sys, "argv", ["import_soundtrack.py", str(cue), "--refresh", *args]), \
                    mock.patch.object(soundtrack.optional_discs, "import_costumes", return_value=75) as run, \
                    contextlib.redirect_stdout(out):
                self.assertEqual(soundtrack.main(), code)
            self.assertEqual((run.call_count, out.getvalue()), (imports, "" if imports else "playstation\n"))


if __name__ == "__main__":
    unittest.main()
