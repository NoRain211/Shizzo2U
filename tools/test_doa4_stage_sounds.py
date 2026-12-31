# SPDX-License-Identifier: GPL-3.0-or-later
import array
import contextlib
import io
import math
import struct
import unittest
from unittest import mock

import doa4_stage_sounds as sounds
from import_doa4_voices import ArchiveView
from test_import_doa4_voices import make_wave_bank


def sound_bank_image(simple, varied=()):
    """A big-endian XACT 2 sound bank: simple cues [(name, sound)], then cues with variations [(name, [sounds])].

    A sound is (wave, volume, cents), or (wave, volume, cents, (low, high, quiet, loud)) for one that varies."""
    image = bytearray(0x1000)
    image[:4] = b"KBDS"
    struct.pack_into(">HH", image, 0x09, len(simple), len(varied))
    struct.pack_into(">ii", image, 0x1A, 0x80, 0x100)
    struct.pack_into(">i", image, 0x3A, 0x180)
    free = 0x400

    def put_sound(wave, volume, cents, varies=None):
        nonlocal free
        at, free = free, free + 0x40
        struct.pack_into(">BHBh", image, at, 0 if varies is None else 1, 10, volume, cents)
        if varies is None:
            struct.pack_into(">H", image, at + 9, wave)
        else:
            struct.pack_into(">BBi", image, at + 9, 1, 0xB4, at + 0x20)
            struct.pack_into(">BI", image, at + 0x20, 1, 4)
            struct.pack_into(">H", image, at + 0x28, wave)
            struct.pack_into(">hhBBB", image, at + 0x2C, *varies, 0xC0)
        return at

    for i, (name, _sounds) in enumerate([*simple, *varied]):
        label = 0x200 + 32 * i
        image[label:label + len(name)] = name.encode()
        struct.pack_into(">i", image, 0x180 + 6 * i, label)
    for i, (_name, sound) in enumerate(simple):
        struct.pack_into(">Bi", image, 0x80 + 5 * i, 4, put_sound(*sound))
    for i, (_name, choices) in enumerate(varied):
        table, free = free, free + 0x40
        struct.pack_into(">Bi", image, 0x100 + 15 * i, 0, table)
        struct.pack_into(">HH", image, table, 3 | 1 << 3, len(choices))
        for k, sound in enumerate(choices):
            struct.pack_into(">i", image, table + 8 + 6 * k, put_sound(*sound))
    return bytes(image)


class BankTests(unittest.TestCase):
    def plays(self, image, cue):
        return [sounds._sound(image, at, cue) for at in sounds.cue_sounds(image)[cue]]

    def test_cues_name_their_waves_volume_and_pitch(self):
        image = sound_bank_image([("one", (3, 0xB4, -100)), ("two", (4, 0xB4, 0, (-200, 200, 0xB4, 0xB4)))],
                                 [("any", [(5, 0xFF, 0), (6, 0xB4, 50)])])
        self.assertEqual(self.plays(image, "one"), [sounds.Play(3, 0.0, -100, 0)])
        self.assertEqual(self.plays(image, "two"), [sounds.Play(4, 0.0, 0, 200)])
        first, second = self.plays(image, "any")
        self.assertEqual((first.wave, second), (5, sounds.Play(6, 0.0, 50, 0)))
        self.assertAlmostEqual(first.volume, 6.0, places=1)

    def test_corrupt_banks_raise_value_error(self):
        good = sound_bank_image([("one", (3, 0xB4, 0))], [("any", [(5, 0xB4, 0)])])
        self.assertRaises(ValueError, sounds.cue_sounds, b"nothing")
        self.assertRaises(ValueError, sounds.cue_sounds, good[:0x20])
        for at in (0x1E, 0x3A, 0x180, 0x101):  # the varied cues, the names, a name, a variation table
            for value in (0x7FFFFFF0, -8):
                corrupt = bytearray(good)
                struct.pack_into(">i", corrupt, at, value)
                with self.subTest(at=hex(at), value=value):
                    self.assertRaises(ValueError, sounds.cue_sounds, bytes(corrupt))
        corrupt = bytearray(good)
        struct.pack_into(">i", corrupt, 0x81, 0x7FFFFFF0)
        self.assertRaises(ValueError, self.plays, bytes(corrupt), "one")


class SampleTests(unittest.TestCase):
    def test_layers_add_up_without_clipping(self):
        pcm, volume = sounds.mix([(array.array("h", [20000, 20000]), 0.8), (array.array("h", [30000]), 0.6)])
        self.assertLessEqual(max(pcm), 32767)
        self.assertAlmostEqual(pcm[0] * volume, 20000 * 0.8 + 30000 * 0.6, delta=2)
        self.assertAlmostEqual(pcm[1] * volume, 20000 * 0.8, delta=2)

    def test_a_loop_has_no_jump(self):
        # A slope: its end is far from its start until they are blended.
        pcm = array.array("h", (value for i in range(20000) for value in (i, -i)))
        loop = sounds.seamless(pcm, 2)
        self.assertEqual(len(loop), len(pcm) - 2 * sounds.LOOP_FADE)
        self.assertLess(abs(loop[-2] - loop[0]), 20)
        self.assertLess(abs(loop[-1] - loop[1]), 20)
        self.assertEqual(sounds.seamless(array.array("h", [1, 2]), 1), array.array("h", [1, 2]))

    def test_a_wav_names_its_size(self):
        data = sounds.wav(array.array("h", [1, 2, 3, 4]), 2)
        self.assertEqual((data[:4], len(data)), (b"RIFF", 52))
        self.assertEqual(struct.unpack_from("<I", data, 4)[0], len(data) - 8)
        self.assertEqual(struct.unpack_from("<HHI", data, 20), (1, 2, sounds.RATE))


class StageTests(unittest.TestCase):
    EVENTS = {"MK": {
        "stall": sounds.Event(((2, "wood", 0.8), (2, "fruit", 0.4)), 20.0, 200.0),
        "bottle": sounds.Event(((2, "bottle", 0.6),), 20.0, 200.0),
        "engine": sounds.Event(((2, "sea", 0.5),), 5.0, 30.0, 0.1, True),
    }}
    AMBIENCE = {"MK": (
        sounds.Ambience("sea", (2, "sea", 0.4)),
        sounds.Ambience("awning", (2, "wood", 0.3), (1.0, 2.0, 3.0), 5.0, 20.0, 0.0, (2.0, 5.0)),
        sounds.Ambience("awning", (2, "wood", 0.2), (4.0, 5.0, 6.0), 5.0, 20.0, 0.0, (2.0, 5.0)),
    )}

    def convert(self, decoder, bank=None):
        waves = make_wave_bank([(1, 48000, 16)] * 4 + [(2, 48000, 16)])
        bank = bank or sound_bank_image(
            [("wood", (0, 0xB4, 0)), ("fruit", (1, 0xB4, 0)), ("sea", (4, 0xB4, 0))],
            [("bottle", [(2, 0xB4, 0, (-100, 100, 0xB4, 0xB4)), (3, 0x5A, 0)])])
        offset = 32
        table = b"AFS\0" + struct.pack("<7I", 3, offset, 0, offset, len(waves), offset + len(waves), len(bank))
        data = table + waves + bank
        archive = ArchiveView(io.BytesIO(data), 0, len(data))
        output = io.StringIO()
        with mock.patch.multiple(sounds, EVENTS=self.EVENTS, AMBIENCE=self.AMBIENCE,
                                 open_archive=lambda _source: contextlib.nullcontext(archive),
                                 resolve_ffmpeg=lambda _path: "ffmpeg"), \
                mock.patch.object(sounds._Banks, "pcm", decoder), contextlib.redirect_stdout(output):
            return *sounds.stage_sounds("disc", "mk"), output.getvalue()

    @staticmethod
    def tone(_banks, _bank, play):
        return (2, array.array("h", [900] * 20000)) if play.wave == 4 else (1, array.array("h", [1000] * 100))

    def test_a_stage_describes_its_files(self):
        files, described, _output = self.convert(self.tone)
        self.assertEqual(set(files), {"sound_stall.wav", "sound_bottle_1.wav", "sound_bottle_2.wav",
                                      "sound_engine.wav", "sound_sea.wav", "sound_awning.wav"})
        self.assertEqual(files["sound_engine.wav"], files["sound_sea.wav"])  # both made to loop
        stall, bottle = described["events"]["stall"], described["events"]["bottle"]
        self.assertAlmostEqual(struct.unpack_from("<h", files["sound_stall.wav"], 44)[0] * stall["volume"], 1200, delta=2)
        self.assertEqual((stall["near"], stall["range"], stall["far_volume"]), (20.0, 200.0, 0.0))
        self.assertEqual((bottle["volume"], bottle["pitch"]), (0.6, 1.0))
        quiet = struct.unpack_from("<h", files["sound_bottle_2.wav"], 44)[0]
        self.assertAlmostEqual(20 * math.log10(quiet / 1000), sounds.volume_db(0x5A), delta=0.1)
        sea, first, second = described["ambience"]
        self.assertEqual(sea, {"files": ["sound_sea.wav"], "volume": 0.4, "pitch": 0.0})
        self.assertEqual((first["volume"], second["volume"], second["pos"], second["every"]),
                         (0.3, 0.2, [4.0, 5.0, 6.0], [2.0, 5.0]))

    def test_without_ffmpeg_the_stage_has_no_sounds(self):
        def missing(_path):
            raise ValueError("ffmpeg was not found")
        output = io.StringIO()
        with mock.patch.multiple(sounds, open_archive=lambda _source: contextlib.nullcontext(),
                                 resolve_ffmpeg=missing), \
                contextlib.redirect_stdout(output):
            self.assertEqual(sounds.stage_sounds("disc", "MK"), ({}, None))
        self.assertIn("ffmpeg was not found", output.getvalue())
        self.assertIn("without its sounds", output.getvalue())

    def test_another_disc_or_a_failed_decoder_gives_no_sounds(self):
        def fails(_banks, _bank, _play):
            raise OSError("no decoder")
        for result in (self.convert(self.tone, sound_bank_image([("other", (0, 0xB4, 0))])), self.convert(fails),
                       self.convert(self.tone, b"KBDS")):
            self.assertEqual(result[:2], ({}, None))
            self.assertIn("without its sounds", result[2])

    def test_other_stages_are_left_alone(self):
        self.assertEqual(sounds.stage_sounds("no disc", "TS2"), ({}, None))

    def test_the_tables_fit_the_runtime(self):
        for code, events in sounds.EVENTS.items():
            self.assertLessEqual(len(events), 32)
            ambience = sounds.AMBIENCE.get(code, ())
            self.assertLessEqual(len(ambience), 16)
            for item in [*events.values(), *ambience]:
                self.assertTrue(item.far == 0.0 or item.far >= item.near)
                self.assertTrue(0.0 <= item.far_volume <= 1.0)


if __name__ == "__main__":
    unittest.main()
