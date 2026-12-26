# SPDX-License-Identifier: GPL-3.0-or-later
"""Synthetic tests for optional game image discovery, prompting, and import hooks."""
import contextlib
import hashlib
import io
import json
from pathlib import Path
import struct
import tempfile
import unittest
from unittest.mock import Mock, patch

import disc_source
import import_christie
import optional_discs
from test_import_soundtrack import ctr_image


def make_xdvdfs(path, files):
    """Build a minimal synthetic XDVDFS image containing {path: bytes}."""
    sector = disc_source.SECTOR
    image = bytearray(40 * sector)
    data_at = 36

    def directory(entries):
        table = bytearray()
        for i, (name, start, size, is_dir) in enumerate(entries):
            raw = name.encode("latin-1")
            length = 14 + len(raw)
            length += (-length) % 4
            right = (len(table) + length) // 4 if i + 1 < len(entries) else 0
            table += struct.pack("<HHIIBB", 0, right, start, size, 0x10 if is_dir else 0x80, len(raw)) + raw
            table += b"\xff" * (length - 14 - len(raw))
        return bytes(table)

    root, sub = [], []
    for name, content in files.items():
        start = data_at
        data_at += max(1, (len(content) + sector - 1) // sector)
        image[start * sector:start * sector + len(content)] = content
        if "/" in name:
            sub.append((name.split("/")[1], start, len(content), False))
        else:
            root.append((name, start, len(content), False))
    if sub:
        table = directory(sub)
        image[34 * sector:34 * sector + len(table)] = table
        root.append(("SOUND", 34, len(table), True))
    table = directory(root)
    image[33 * sector:33 * sector + len(table)] = table
    image[32 * sector:32 * sector + 28] = disc_source.MAGIC + struct.pack("<II", 33, len(table))
    Path(path).parent.mkdir(parents=True, exist_ok=True)
    Path(path).write_bytes(image)


def make_doa3_iso(path):
    make_xdvdfs(path, {"bgm.afs": b"AFS\0", "voice.afs": b"AFS\0"})


def fake_doa3_costume_import(cmd):
    mods = Path(cmd[cmd.index("--out") + 1])
    costumes = mods / "doa3-disc" / "costumes"
    (costumes / "05").mkdir(parents=True, exist_ok=True)
    (costumes / "05" / "00.xpr").write_bytes(b"XPR0")
    (costumes / "05" / "00.cat").write_bytes(b"CAT0")
    (costumes / "._doa3_manifest.json").write_text(
        json.dumps({"stems": {"kas08": "costumes/05/00"}}) + "\n", encoding="utf-8"
    )
    (mods / optional_discs.DOA3_COSTUMES_RECEIPT).write_text(
        json.dumps({"layout": optional_discs.DOA3_COSTUMES_LAYOUT}) + "\n", encoding="utf-8"
    )
    return 0


def fake_doa4_costume_import(cmd):
    mods = Path(cmd[cmd.index("--out") + 1])
    christie = Path(cmd[cmd.index("--christie-dir") + 1]) / "cos00.cat"
    mods.mkdir(parents=True, exist_ok=True)
    (mods / optional_discs.DOA4_COSTUMES_RECEIPT).write_text(
        json.dumps({"christie": christie.is_file(), "layout": optional_discs.DOA4_COSTUMES_LAYOUT}) + "\n",
        encoding="utf-8",
    )
    return 0


def make_doa4_iso(path):
    make_xdvdfs(path, {"SOUND/bgm_stream.xwb": b"DNBW", "snd.afs": b"AFS\0"})


def make_doax_iso(path):
    make_xdvdfs(path, {"bgm.afs": b"AFS\0", "xtalkamp.bin": b"x", "voice.afs": b"AFS\0",
                       "datahdd.afs": b"AFS\0", "datadvd.afs": b"AFS\0"})


def make_doad_image(path, **kwargs):
    ctr_image(path, {"sound/bgm.ssw": b"bank", "sound/bgm.sso": b"cues"}, **kwargs)


def make_doa2u_iso(path):
    make_xdvdfs(path, {"DOA2/bgm.afs": b"AFS\0"})


def make_doa3_folder(folder):
    folder = Path(folder)
    folder.mkdir(parents=True, exist_ok=True)
    (folder / "bgm.afs").write_bytes(b"AFS\0")
    (folder / "voice.afs").write_bytes(b"AFS\0")


class DiscoveryTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.base = Path(self.tmp.name)
        self.root = self.base / "app"
        self.root.mkdir()
        self.home = self.base / "home"
        self.home.mkdir()

    def discover(self, reference_iso=None, needed=None, steam_home=None):
        with patch("optional_discs._extra_volume_roots", return_value=[]), \
                patch("optional_discs.on_steamos", return_value=False), \
                patch("optional_discs.Path.home", return_value=self.home):
            return optional_discs.discover_discs(
                self.root, reference_iso=reference_iso, needed=needed, steam_home=steam_home
            )

    def test_finds_doa3_and_doa4_beside_and_in_sibling_folders_of_disc2(self):
        xbox = self.base / "roms" / "Xbox"
        x360 = self.base / "roms" / "Xbox360"
        disc2 = xbox / "doa2u.iso"
        doa3 = xbox / "doa3.iso"
        doa4 = x360 / "doa4.iso"
        make_doa2u_iso(disc2)
        make_doa3_iso(doa3)
        make_doa4_iso(doa4)

        found = self.discover(reference_iso=disc2)
        self.assertEqual(found["doa3"], doa3.resolve())
        self.assertEqual(found["doa4"], doa4.resolve())

    def test_finds_doax_and_decrypted_dimensions_then_reuses_saved_paths(self):
        disc2 = self.base / "roms" / "Xbox" / "disc2.iso"
        doax = disc2.with_name("volleyball.xiso")
        doad = self.base / "roms" / "3DS" / "dimensions.3DS"
        make_doa2u_iso(disc2)
        make_doax_iso(doax)
        doad.parent.mkdir()
        make_doad_image(doad.with_name("a.cci"), encrypted=True)
        make_doad_image(doad)
        expected = {"doaxbv": doax.resolve(), "doad": doad.resolve()}
        self.assertEqual(self.discover(disc2), expected)
        optional_discs.remember_discs(self.root, expected)
        self.assertEqual(self.discover(), expected)
        with self.assertRaisesRegex(ValueError, "decrypted"):
            optional_discs.validate_disc("doad", doad.with_name("a.cci"))

    def test_finds_extracted_dimensions_only_with_both_music_files(self):
        romfs = self.root / "private" / "RomFS"
        sound = romfs / "Sound"
        sound.mkdir(parents=True)
        (sound / "BGM.SSW").write_bytes(b"bank")
        self.assertEqual(self.discover(), {})
        (sound / "BGM.SSO").write_bytes(b"cues")
        self.assertEqual(self.discover(), {"doad": romfs.resolve()})

    def test_finds_extracted_disc_folder_and_saved_launcher_paths(self):
        extracted = self.base / "roms" / "DOA3_Extracted"
        make_doa3_folder(extracted)
        saved_doa4 = self.base / "elsewhere" / "my_doa4.xiso"
        make_doa4_iso(saved_doa4)
        (self.root / "private").mkdir()
        (self.root / "private" / "launcher.json").write_text(
            json.dumps({"doa4_source": str(saved_doa4)}), encoding="utf-8"
        )
        disc2 = self.base / "roms" / "disc2.iso"
        make_doa2u_iso(disc2)

        found = self.discover(reference_iso=disc2)
        self.assertEqual(found["doa3"], extracted.resolve())
        self.assertEqual(found["doa4"], saved_doa4.resolve())

    def test_finds_discs_in_private_while_skipping_internal_folders(self):
        ignored = self.root / "private" / "play-disc"
        make_doa3_folder(ignored)
        real_doa3 = self.root / "private" / "doa3.iso"
        make_doa3_iso(real_doa3)

        found = self.discover(needed=("doa3",))
        self.assertEqual(found["doa3"], real_doa3.resolve())

    def test_steam_home_restricts_search_and_validation_to_home(self):
        outside = self.base / "outside" / "doa3.iso"
        inside = self.home / "Downloads" / "doa4.iso"
        make_doa3_iso(outside)
        make_doa4_iso(inside)

        found = self.discover(reference_iso=outside, steam_home=self.home)
        self.assertNotIn("doa3", found)
        self.assertEqual(found["doa4"], inside.resolve())
        with self.assertRaisesRegex(ValueError, "home folder"):
            optional_discs.validate_disc("doa3", outside, steam_home=self.home)


class PlanAndPromptTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.base = Path(self.tmp.name)
        self.root = self.base / "app"
        self.root.mkdir()

    def test_partial_doa3_requires_actual_files_even_without_importer(self):
        self.assertFalse(optional_discs.disc_partially_imported(self.root, "doa3"))
        folder = self.root / "private" / "christie"
        folder.mkdir(parents=True)
        (folder / "christie.bin").touch()
        self.assertTrue(optional_discs.disc_partially_imported(self.root, "doa3"))

    def test_plan_tracks_already_imported_and_partial_doa4(self):
        for album in ("doa3", "doa4", "doaxbv", "doad"):
            folder = self.root / "jukebox" / album
            folder.mkdir(parents=True)
            (folder / "tracks.txt").write_text(f"#title\t{album}\n", encoding="utf-8")

        with patch("optional_discs.discover_discs", return_value={}) as discover:
            plan = optional_discs.plan_optional_discs(self.root)
        discover.assert_called_once()
        # DOA3 is complete, DOA4 still needs hit voices.
        self.assertEqual(discover.call_args.kwargs["needed"], ["doa4"])
        by_id = {entry["id"]: entry for entry in plan}
        self.assertTrue(by_id["doa3"]["imported"])
        self.assertFalse(by_id["doa4"]["imported"])
        self.assertEqual(by_id["doa4"]["missing"], ["voices"])

        # A partial voice import (single fighter WAV without the completion receipt) is not complete.
        voices = self.root / "private" / "doa4-voice-all"
        sel = voices / "kas" / "selections"
        sel.mkdir(parents=True)
        (sel / "kas_HIT_LV1_01.wav").write_bytes(b"RIFF")
        with patch("optional_discs.discover_discs", return_value={}) as discover:
            plan = optional_discs.plan_optional_discs(self.root)
        discover.assert_called_once()
        self.assertEqual({entry["id"]: entry for entry in plan}["doa4"]["missing"], ["voices"])

        # Once the completion receipt records every expected fighter alongside selections, DOA4 is complete.
        receipt = voices / optional_discs.DOA4_VOICES_RECEIPT
        receipt.write_text(
            json.dumps({"fighters": list(optional_discs._DEFAULT_DOA4_FIGHTERS)}) + "\n",
            encoding="utf-8",
        )
        with patch("optional_discs.discover_discs", return_value={}) as discover:
            plan = optional_discs.plan_optional_discs(self.root)
        discover.assert_not_called()
        self.assertTrue(all(entry["imported"] for entry in plan))

        # If a new fighter (e.g. Christie 'cri') is added to the manifest after an earlier 15-fighter import,
        # the older receipt no longer satisfies the manifest so DOA4 voices are re-imported.
        (self.root / "tools").mkdir(exist_ok=True)
        (self.root / "tools" / "doa4_voice_selections.json").write_text(
            json.dumps({"fighters": {p: {} for p in (*optional_discs._DEFAULT_DOA4_FIGHTERS, "cri")}}),
            encoding="utf-8",
        )
        with patch("optional_discs.discover_discs", return_value={}) as discover:
            plan = optional_discs.plan_optional_discs(self.root)
        discover.assert_called_once()
        self.assertEqual({entry["id"]: entry for entry in plan}["doa4"]["missing"], ["voices"])
        (self.root / "tools" / "doa4_voice_selections.json").unlink()

        # A legacy complete import (no receipt, but index.csv + every fighter's selections) counts too.
        receipt.unlink()
        (voices / "index.csv").write_text("character,wave,file,seconds,cues\n", encoding="utf-8")
        for prefix in optional_discs._DEFAULT_DOA4_FIGHTERS:
            fighter_sel = voices / prefix / "selections"
            fighter_sel.mkdir(parents=True, exist_ok=True)
            (fighter_sel / f"{prefix}_HIT_LV1_01.wav").write_bytes(b"RIFF")
        with patch("optional_discs.discover_discs", return_value={}) as discover:
            plan = optional_discs.plan_optional_discs(self.root)
        discover.assert_not_called()
        self.assertTrue(all(entry["imported"] for entry in plan))

    def test_validate_disc_rejects_wrong_game(self):
        doa3 = self.base / "doa3.iso"
        make_doa3_iso(doa3)
        self.assertEqual(optional_discs.validate_disc("doa3", doa3), doa3.resolve())
        with self.assertRaisesRegex(ValueError, "DOA3, not Dead or Alive 4"):
            optional_discs.validate_disc("doa4", doa3)

    def test_prompt_missing_discs_supports_continue_add_retry_and_direct_paste(self):
        doa3 = self.base / "doa3.iso"
        doa4 = self.base / "doa4.iso"
        make_doa3_iso(doa3)
        make_doa4_iso(doa4)

        plan = [
            {"id": "doa3", "title": "Dead or Alive 3", "summary": "DOA3 soundtrack",
             "imported": False, "missing": ["ost"], "found": None, "source": None},
            {"id": "doa4", "title": "Dead or Alive 4", "summary": "DOA4 soundtrack and voices",
             "imported": False, "missing": ["ost", "voices"], "found": None, "source": None},
        ]
        # For DOA3: choose Add, first enter DOA4 by mistake, then enter DOA3 with PowerShell & '...' quoting.
        # For DOA4: press Enter to continue without it.
        answers = iter(["a", str(doa4), "a", f"& '{doa3}'", ""])
        out = io.StringIO()
        selected = optional_discs.prompt_missing_discs(plan, input_fn=lambda _prompt: next(answers), output=out)
        self.assertEqual(selected, {"doa3": doa3.resolve()})
        self.assertIn("not Dead or Alive 3", out.getvalue())

        # Direct path pasted at the first prompt works too.
        answers2 = iter(["c", f'"{doa4}"'])
        selected2 = optional_discs.prompt_missing_discs(plan, input_fn=lambda _prompt: next(answers2), output=io.StringIO())
        self.assertEqual(selected2, {"doa4": doa4.resolve()})


class ImportAndCliTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.base = Path(self.tmp.name)
        self.root = self.base / "app"
        (self.root / "private").mkdir(parents=True)
        (self.root / "private" / "launcher.json").write_text(
            json.dumps({"height": 1080, "hitVoices": False, "game_source": "ゲーム/disc2.iso"},
                       ensure_ascii=False),
            encoding="utf-8",
        )

    def test_import_optional_assets_runs_missing_importers_and_updates_settings(self):
        doa3 = self.base / "doa3.iso"
        doa4 = self.base / "doa4.iso"
        make_doa3_iso(doa3)
        make_doa4_iso(doa4)
        run = Mock(return_value=0)
        out = io.StringIO()

        optional_discs.import_optional_assets(self.root, {"doa3": doa3, "doa4": doa4}, run=run, output=out)

        calls = [c.args[0][1:] for c in run.call_args_list]
        self.assertEqual(calls, [
            [str(self.root / "tools" / "import_soundtrack.py"), str(doa3)],
            [str(self.root / "tools" / "import_soundtrack.py"), str(doa4)],
            [str(self.root / "tools" / "import_doa4_voices.py"), str(doa4)],
        ])
        raw_settings = (self.root / "private" / "launcher.json").read_text(encoding="utf-8")
        # Raw UTF-8 must stay unescaped so launcher_sdl.cpp's JSON string decoder keeps game_source.
        self.assertIn("ゲーム/disc2.iso", raw_settings)
        self.assertNotIn("\\u", raw_settings)
        settings = json.loads(raw_settings)
        self.assertEqual(settings["height"], 1080)
        self.assertTrue(settings["hitVoices"])
        self.assertEqual(settings["doa3_source"], str(doa3))
        self.assertEqual(settings["doa4_source"], str(doa4))
        self.assertTrue((self.root / "private" / "doa4-voice-all" / optional_discs.DOA4_VOICES_RECEIPT).is_file())

    def test_import_optional_assets_can_preserve_hit_voices_setting(self):
        doa4 = self.base / "doa4.iso"
        make_doa4_iso(doa4)
        run = Mock(return_value=0)
        optional_discs.import_optional_assets(
            self.root, {"doa4": doa4}, run=run, output=io.StringIO(), enable_voices=False,
        )
        settings = json.loads((self.root / "private" / "launcher.json").read_text(encoding="utf-8"))
        self.assertFalse(settings["hitVoices"])
        self.assertTrue((self.root / "private" / "doa4-voice-all" / optional_discs.DOA4_VOICES_RECEIPT).is_file())

    def test_import_optional_assets_warns_without_raising_on_failure(self):
        doa4 = self.base / "doa4.iso"
        make_doa4_iso(doa4)
        run = Mock(return_value=2)
        out = io.StringIO()
        optional_discs.import_optional_assets(self.root, {"doa4": doa4}, run=run, output=out)
        self.assertIn("Warning", out.getvalue())
        self.assertIn("exited with 2", out.getvalue())
        self.assertFalse((self.root / "private" / "doa4-voice-all" / optional_discs.DOA4_VOICES_RECEIPT).exists())

    def test_import_optional_assets_skips_replaced_disc(self):
        swapped = self.base / "swapped.iso"
        make_doa2u_iso(swapped)
        run = Mock(return_value=0)
        out = io.StringIO()
        optional_discs.import_optional_assets(self.root, {"doa3": swapped}, run=run, output=out)
        run.assert_not_called()
        self.assertIn("no longer matches", out.getvalue())

    def test_import_christie_when_script_exists_with_and_without_doa4(self):
        (self.root / "tools").mkdir(exist_ok=True)
        (self.root / "tools" / "import_christie.py").write_text("# stub\n", encoding="utf-8")
        (self.root / "private" / "play-disc").mkdir(parents=True, exist_ok=True)
        (self.root / "private" / "play-disc" / "DOA2.xbe").write_bytes(b"XBEH")
        doa3 = self.base / "doa3.iso"
        doa4 = self.base / "doa4.iso"
        make_doa3_iso(doa3)
        make_doa4_iso(doa4)

        with patch("optional_discs.discover_discs", return_value={}):
            plan = {entry["id"]: entry for entry in optional_discs.plan_optional_discs(self.root)}
        self.assertIn("christie", plan["doa3"]["missing"])
        self.assertIn("Christie", plan["doa3"]["summary"])
        self.assertNotIn("christie-slopes", plan["doa4"]["missing"])

        run = Mock(return_value=0)
        optional_discs.import_optional_assets(self.root, {"doa3": doa3, "doa4": doa4}, run=run, output=io.StringIO())
        calls = [c.args[0][1:] for c in run.call_args_list]
        self.assertEqual(calls, [
            [str(self.root / "tools" / "import_soundtrack.py"), str(doa3)],
            [str(self.root / "tools" / "import_christie.py"), str(doa3),
             "--disc", str(self.root / "private" / "play-disc"), "--doa4", str(doa4)],
            [str(self.root / "tools" / "import_soundtrack.py"), str(doa4)],
            [str(self.root / "tools" / "import_doa4_voices.py"), str(doa4)],
        ])

        # Existing DOA3-only Christie install (without edges.bin) upgrades when DOA4 is later supplied;
        # an older install missing pair-throw files still requests both Christie and slope-throw upgrades.
        christie_dir = self.root / "private" / "christie"
        christie_dir.mkdir(parents=True)
        for name in ("christie.bin", "voice.afs", "cos00.xpr"):
            (christie_dir / name).write_bytes(b"data")
        (self.root / "jukebox" / "doa4").mkdir(parents=True, exist_ok=True)
        (self.root / "jukebox" / "doa4" / "tracks.txt").write_text("#title\tDOA4\n", encoding="utf-8")
        voices = self.root / "private" / "doa4-voice-all"
        (voices / "kas" / "selections").mkdir(parents=True, exist_ok=True)
        (voices / "kas" / "selections" / "kas_HIT_LV1_01.wav").write_bytes(b"RIFF")
        (voices / optional_discs.DOA4_VOICES_RECEIPT).write_text(
            json.dumps({"fighters": list(optional_discs._DEFAULT_DOA4_FIGHTERS)}) + "\n", encoding="utf-8"
        )
        with patch("optional_discs.discover_discs", return_value={}):
            legacy_plan = {entry["id"]: entry for entry in optional_discs.plan_optional_discs(self.root)}
        self.assertIn("christie", legacy_plan["doa3"]["missing"])
        self.assertEqual(legacy_plan["doa4"]["missing"], ["christie-slopes"])
        for name in ("tag_ch.mot", "tag_hc.mot", "helena_cameras.bin"):
            (christie_dir / name).write_bytes(b"data")

        # An outdated christie.bin is imported again, with the remembered DOA4 disc for her slope throws.
        self.assertIn("christie", optional_discs.missing_assets(self.root, "doa3"))
        refresh = Mock(return_value=0)
        optional_discs._import_christie(self.root, doa3, refresh, {"doa3": doa3})
        self.assertEqual(refresh.call_args.args[0][-2:], ["--doa4", str(doa4.resolve())])
        with patch.object(Path, "read_bytes", side_effect=PermissionError):
            self.assertTrue(optional_discs._christie_current(self.root))
        current = hashlib.sha256(b"data").hexdigest()
        for results in ("RESULTS", "RESULTS_DOA4"):
            with patch.dict(getattr(import_christie, results), {"christie.bin": current}):
                self.assertNotIn("christie", optional_discs.missing_assets(self.root, "doa3"))

        with patch("optional_discs.discover_discs", return_value={}):
            plan2 = {entry["id"]: entry for entry in optional_discs.plan_optional_discs(self.root)}
        self.assertEqual(plan2["doa4"]["missing"], ["christie-slopes"])

        run2 = Mock(return_value=0)
        optional_discs.import_optional_assets(self.root, {"doa4": doa4}, run=run2, output=io.StringIO())
        self.assertEqual(
            [c.args[0][1:] for c in run2.call_args_list],
            [[str(self.root / "tools" / "import_christie.py"), str(doa3.resolve()),
              "--doa4", str(doa4), "--disc", str(self.root / "private" / "play-disc")]],
        )

    def test_import_doa4_costumes_when_script_exists_and_upgrades_after_christie(self):
        (self.root / "tools").mkdir(exist_ok=True)
        (self.root / "tools" / "import_doa4_costumes.py").write_text("# stub\n", encoding="utf-8")
        (self.root / "private" / "play-disc").mkdir(parents=True, exist_ok=True)
        (self.root / "private" / "play-disc" / "DOA2.xbe").write_bytes(b"XBEH")
        (self.root / "jukebox" / "doa4").mkdir(parents=True, exist_ok=True)
        (self.root / "jukebox" / "doa4" / "tracks.txt").write_text("#title\tDOA4\n", encoding="utf-8")
        voices = self.root / "private" / "doa4-voice-all"
        (voices / "kas" / "selections").mkdir(parents=True, exist_ok=True)
        (voices / "kas" / "selections" / "kas_HIT_LV1_01.wav").write_bytes(b"RIFF")
        (voices / optional_discs.DOA4_VOICES_RECEIPT).write_text(
            json.dumps({"fighters": list(optional_discs._DEFAULT_DOA4_FIGHTERS)}) + "\n", encoding="utf-8"
        )
        doa4 = self.base / "doa4.iso"
        make_doa4_iso(doa4)

        with patch("optional_discs.discover_discs", return_value={}):
            plan = {entry["id"]: entry for entry in optional_discs.plan_optional_discs(self.root)}
        self.assertEqual(plan["doa4"]["missing"], ["costumes"])
        self.assertIn("DOA4 costumes", plan["doa4"]["summary"])

        # An importer exit of 0 without a receipt is not a finished import; keep offering it.
        out = io.StringIO()
        optional_discs.import_optional_assets(self.root, {"doa4": doa4}, run=Mock(return_value=0), output=out)
        self.assertFalse(optional_discs._has_doa4_costumes(self.root))
        self.assertIn("Warning: DOA4 costumes", out.getvalue())

        run = Mock(side_effect=fake_doa4_costume_import)
        optional_discs.import_optional_assets(self.root, {"doa4": doa4}, run=run, output=io.StringIO())
        self.assertEqual(
            [c.args[0][1:] for c in run.call_args_list],
            [[str(self.root / "tools" / "import_doa4_costumes.py"), str(doa4),
              "--disc", str(self.root / "private" / "play-disc"),
              "--christie-dir", str(self.root / "private" / "christie"),
              "--out", str(self.root / "mods")]],
        )
        self.assertTrue(optional_discs._has_doa4_costumes(self.root))

        # Installing Christie later marks DOA4 costumes missing until her DOA4 outfits are imported.
        (self.root / "private" / "christie").mkdir(parents=True, exist_ok=True)
        (self.root / "private" / "christie" / "cos00.cat").write_bytes(b"cat")
        self.assertFalse(optional_discs._has_doa4_costumes(self.root))

        run2 = Mock(side_effect=fake_doa4_costume_import)
        optional_discs.import_optional_assets(self.root, {"doa4": doa4}, run=run2, output=io.StringIO())
        self.assertEqual(len(run2.call_args_list), 1)
        self.assertTrue(optional_discs._has_doa4_costumes(self.root))

        # Older v1-v4 receipts trigger a re-import (stock variants in v2, Tengu wind tag 0x10 in v3, Helena bow overrides in v4, tin03 object pruning in v5).
        receipt = self.root / "mods" / optional_discs.DOA4_COSTUMES_RECEIPT
        receipt.write_text(json.dumps({"christie": True}) + "\n", encoding="utf-8")
        self.assertFalse(optional_discs._has_doa4_costumes(self.root))
        receipt.write_text(json.dumps({"christie": True, "layout": 2}) + "\n", encoding="utf-8")
        self.assertFalse(optional_discs._has_doa4_costumes(self.root))
        receipt.write_text(json.dumps({"christie": True, "layout": 3}) + "\n", encoding="utf-8")
        self.assertFalse(optional_discs._has_doa4_costumes(self.root))
        receipt.write_text(json.dumps({"christie": True, "layout": 4}) + "\n", encoding="utf-8")
        self.assertFalse(optional_discs._has_doa4_costumes(self.root))

        # Legacy install without receipt still re-imports when old rNN stock replacements are present.
        receipt.unlink()
        old_rep = self.root / "mods" / "kas00" / "costumes" / "05" / "r00.xpr"
        old_rep.parent.mkdir(parents=True, exist_ok=True)
        old_rep.write_bytes(b"XPR0")
        (old_rep.with_suffix(".mcl")).write_bytes(b"MCL")
        cri_xpr = self.root / "mods" / "cri00" / "costumes" / "20" / "00.xpr"
        cri_xpr.parent.mkdir(parents=True, exist_ok=True)
        cri_xpr.write_bytes(b"XPR0")
        self.assertFalse(optional_discs._has_doa4_costumes(self.root))

        # A failed Christie conversion may have already replaced every legacy rNN.
        old_rep.unlink()
        cri_xpr.with_suffix(".cat").write_bytes(b"CAT")
        self.assertFalse(optional_discs._has_doa4_costumes(self.root))

    def test_posix_costume_import_installs_missing_numpy_in_game_venv_first(self):
        (self.root / "tools").mkdir()
        for game in ("doa3", "doa4"):
            (self.root / "tools" / f"import_{game}_costumes.py").touch()
        fake_doa4_costume_import(["--christie-dir", str(self.root), "--out", str(self.root / "mods")])
        venv = self.root / "private/venv"
        python = str(venv / "bin/python3")
        for platform in ("darwin", "linux"):
            with self.subTest(platform=platform):
                with patch("sys.platform", platform), patch("sys.prefix", str(venv)), \
                        patch("sys.executable", python), patch.dict("sys.modules", {"numpy": None}):
                    run = Mock(return_value=0)
                    self.assertEqual(optional_discs._import_doa4_costumes(self.root, "doa4.iso", run), 0)
                    self.assertEqual(run.call_args_list[0].args[0],
                                     [python, "-m", "pip", "install", "--only-binary", "numpy", "numpy>=2.2.0"])
                    self.assertEqual(run.call_args_list[1].args[0][:2],
                                     [python, str(self.root / "tools/import_doa4_costumes.py")])

                    failed = Mock(return_value=1)
                    self.assertNotEqual(optional_discs._import_doa3_costumes(self.root, "doa3.iso", failed), 0)
                    self.assertEqual(failed.call_count, 1)
                    self.assertEqual(failed.call_args.args[0][1:4], ["-m", "pip", "install"])
                    self.assertFalse(optional_discs._has_doa3_costumes(self.root))

                    with patch.dict("sys.modules", {"numpy": Mock()}):
                        ready = Mock(return_value=0)
                        self.assertEqual(optional_discs._import_doa4_costumes(self.root, "doa4.iso", ready), 0)
                        self.assertEqual(ready.call_count, 1)

    def test_costume_import_never_installs_into_unrelated_python(self):
        with patch.dict("sys.modules", {"numpy": None}), patch("sys.prefix", str(self.base / "other")):
            for platform in ("darwin", "win32", "linux"):
                with patch("sys.platform", platform):
                    run = Mock(return_value=1)
                    optional_discs.run_costume_import(self.root, run, ["convert.py"])
                    run.assert_called_once_with([optional_discs.sys.executable, "convert.py"])

    def test_import_doa3_costumes_when_script_exists_and_tracks_receipt_layout(self):
        (self.root / "tools").mkdir(exist_ok=True)
        (self.root / "tools" / "import_doa3_costumes.py").write_text("# stub\n", encoding="utf-8")
        (self.root / "private" / "play-disc").mkdir(parents=True, exist_ok=True)
        (self.root / "private" / "play-disc" / "DOA2.xbe").write_bytes(b"XBEH")
        (self.root / "jukebox" / "doa3").mkdir(parents=True, exist_ok=True)
        (self.root / "jukebox" / "doa3" / "tracks.txt").write_text("#title\tDOA3\n", encoding="utf-8")
        doa3 = self.base / "doa3.iso"
        make_doa3_iso(doa3)

        with patch("optional_discs.discover_discs", return_value={}):
            plan = {entry["id"]: entry for entry in optional_discs.plan_optional_discs(self.root)}
        self.assertEqual(plan["doa3"]["missing"], ["costumes"])
        self.assertIn("DOA3 costumes", plan["doa3"]["summary"])

        # A zero-file exit must not poison the cached receipt.
        empty_run = Mock(return_value=0)
        output = io.StringIO()
        optional_discs.import_optional_assets(self.root, {"doa3": doa3}, run=empty_run, output=output)
        self.assertIn("DOA3 costumes import exited with 1", output.getvalue())
        self.assertFalse(optional_discs._has_doa3_costumes(self.root))

        run = Mock(side_effect=fake_doa3_costume_import)
        optional_discs.import_optional_assets(self.root, {"doa3": doa3}, run=run, output=io.StringIO())
        self.assertEqual(
            [c.args[0][1:] for c in run.call_args_list],
            [[str(self.root / "tools" / "import_doa3_costumes.py"), "--doa3", str(doa3),
              "--disc", str(self.root / "private" / "play-disc"),
              "--out", str(self.root / "mods")]],
        )
        self.assertTrue(optional_discs._has_doa3_costumes(self.root))

        # Deleting a claimed costume file invalidates the cached receipt.
        (self.root / "mods" / "doa3-disc" / "costumes" / "05" / "00.xpr").unlink()
        self.assertFalse(optional_discs._has_doa3_costumes(self.root))
        (self.root / "mods" / "doa3-disc" / "costumes" / "05" / "00.xpr").write_bytes(b"XPR0")
        self.assertTrue(optional_discs._has_doa3_costumes(self.root))

        # An older or invalid receipt triggers a re-import.
        receipt = self.root / "mods" / optional_discs.DOA3_COSTUMES_RECEIPT
        receipt.write_text(json.dumps({"layout": 2}) + "\n", encoding="utf-8")
        self.assertFalse(optional_discs._has_doa3_costumes(self.root))
        # An empty import can leave the old manifest and all its files intact.
        self.assertEqual(optional_discs._import_doa3_costumes(self.root, doa3, empty_run), 1)
        self.assertEqual(json.loads(receipt.read_text(encoding="utf-8"))["layout"], 2)
        receipt.write_text(json.dumps({"layout": 0}) + "\n", encoding="utf-8")
        self.assertFalse(optional_discs._has_doa3_costumes(self.root))

        # Upgrading a layout-4 install that opted into --include-duplicates preserves the flag.
        receipt.write_text(json.dumps({"layout": 4}) + "\n", encoding="utf-8")
        manifest = self.root / "mods" / "doa3-disc" / "costumes" / "._doa3_manifest.json"
        manifest.write_text(
            json.dumps({"stems": {"kas08": "costumes/05/00", "kas03": "costumes/05/s00_2"}}) + "\n",
            encoding="utf-8",
        )
        seen_cmds = []

        def fake_dup_import(cmd):
            seen_cmds.append(cmd)
            return fake_doa3_costume_import(cmd)

        self.assertEqual(optional_discs._import_doa3_costumes(self.root, doa3, fake_dup_import), 0)
        self.assertIn("--include-duplicates", seen_cmds[-1])

        # Receipt include_duplicates flag also forwards --include-duplicates even without manifest stems.
        manifest.unlink()
        receipt.write_text(json.dumps({"layout": 4, "include_duplicates": True}) + "\n", encoding="utf-8")
        self.assertEqual(optional_discs._import_doa3_costumes(self.root, doa3, fake_dup_import), 0)
        self.assertIn("--include-duplicates", seen_cmds[-1])

    def test_cli_plan_json_tsv_and_check(self):
        doa3 = self.base / "doa3.iso"
        make_doa3_iso(doa3)

        with patch("optional_discs.ROOT", self.root), \
                patch("optional_discs.discover_discs", return_value={"doa3": doa3}):
            buf = io.StringIO()
            with contextlib.redirect_stdout(buf):
                code = optional_discs.main(["--plan", "--json"])
            self.assertEqual(code, 0)
            payload = json.loads(buf.getvalue())
            by_id = {d["id"]: d for d in payload["discs"]}
            self.assertEqual(by_id["doa3"]["found"], str(doa3))
            self.assertIsNone(by_id["doa4"]["found"])

            buf_tsv = io.StringIO()
            with contextlib.redirect_stdout(buf_tsv):
                code = optional_discs.main(["--plan", "--tsv"])
            self.assertEqual(code, 0)
            rows = [line.split("\t") for line in buf_tsv.getvalue().splitlines()]
            self.assertEqual(rows[0][0], "doa3")
            self.assertEqual(rows[0][3], "0")
            self.assertEqual(rows[0][4], str(doa3))
            self.assertEqual(rows[1][0], "doa4")
            self.assertEqual(rows[1][4], "")

        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            self.assertEqual(optional_discs.main(["--check", "doa3", str(doa3)]), 0)
            self.assertEqual(optional_discs.main(["--check", "doa4", str(doa3)]), 1)
        self.assertIn("not Dead or Alive 4", err.getvalue())

    def test_import_costumes_handles_doaxbv_doa3_doa4_and_errors(self):
        doax_iso = self.base / "doaxbv.iso"
        make_doax_iso(doax_iso)
        doa3_iso = self.base / "doa3.iso"
        make_doa3_iso(doa3_iso)
        doa4_iso = self.base / "doa4.iso"
        make_doa4_iso(doa4_iso)
        doa2u_iso = self.base / "doa2u.iso"
        make_doa2u_iso(doa2u_iso)

        # DOAXBV ISO saves private/doaxbv-path.txt even before the game is built.
        out = io.StringIO()
        self.assertEqual(optional_discs.import_costumes(self.root, doax_iso, output=out), 0)
        self.assertIn("DOAXBV swimsuits disc set", out.getvalue())
        self.assertEqual(
            (self.root / "private/doaxbv-path.txt").read_text(encoding="utf-8").strip(),
            str(doax_iso.resolve()),
        )

        # Picking datahdd.afs in an extracted DOAXBV folder saves the folder path.
        doax_dir = self.base / "doax_extracted"
        doax_dir.mkdir()
        (doax_dir / "datahdd.afs").write_bytes(b"AFS\0")
        (doax_dir / "datadvd.afs").write_bytes(b"AFS\0")
        out = io.StringIO()
        self.assertEqual(optional_discs.import_costumes(self.root, doax_dir / "datahdd.afs", output=out), 0)

        # That swimsuit-only folder has no soundtrack, so the saved soundtrack disc stays.
        settings = json.loads((self.root / "private/launcher.json").read_text(encoding="utf-8"))
        self.assertEqual(settings["doaxbv_source"], str(doax_iso.resolve()))

        # A folder or image identified as DOAXBV but missing an archive keeps the working path.
        path_file = self.root / "private" / "doaxbv-path.txt"
        saved = path_file.read_text(encoding="utf-8")
        partial = self.base / "partial-doax"
        partial.mkdir()
        (partial / "datahdd.afs").write_bytes(b"AFS\0")
        with patch.object(optional_discs, "probe_disc", return_value="doaxbv"):
            self.assertEqual(optional_discs.import_costumes(self.root, partial, output=out), 1)
        partial_iso = self.base / "partial-doax.iso"
        make_xdvdfs(partial_iso, {"bgm.afs": b"AFS\0", "xtalkamp.bin": b"x", "datahdd.afs": b"AFS\0"})
        self.assertEqual(optional_discs.probe_disc(partial_iso), "doaxbv")
        self.assertEqual(optional_discs.import_costumes(self.root, partial_iso, output=out), 1)
        self.assertEqual(path_file.read_text(encoding="utf-8"), saved)
        self.assertEqual(
            (self.root / "private/doaxbv-path.txt").read_text(encoding="utf-8").strip(),
            str(doax_dir.resolve()),
        )

        # DOA3 and DOA4 require a built DOA2U disc.
        (self.root / "tools").mkdir(exist_ok=True)
        (self.root / "tools/import_doa3_costumes.py").write_text("# stub\n", encoding="utf-8")
        (self.root / "tools/import_doa4_costumes.py").write_text("# stub\n", encoding="utf-8")
        out = io.StringIO()
        self.assertEqual(optional_discs.import_costumes(self.root, doa3_iso, output=out), 1)
        self.assertIn("Build the game first", out.getvalue())

        # Once the DOA2U disc is present, DOA3 and DOA4 invoke their costume importers.
        (self.root / "private/play-disc/DOA2").mkdir(parents=True)
        (self.root / "private/play-disc/DOA2.xbe").write_bytes(b"XBEH")
        (self.root / "private/play-disc/DOA2/datahdd2.afs").write_bytes(b"AFS\0")

        doa3_run = Mock(side_effect=fake_doa3_costume_import)
        out = io.StringIO()
        self.assertEqual(optional_discs.import_costumes(self.root, doa3_iso, run=doa3_run, output=out), 0)
        self.assertIn("DOA3 costumes imported.", out.getvalue())
        self.assertEqual(doa3_run.call_args.args[0][1], str(self.root / "tools/import_doa3_costumes.py"))
        self.assertEqual(optional_discs.remembered_discs(self.root, needed=("doa3",)).get("doa3"), doa3_iso.resolve())

        # A USA DOA3 costume import does not displace a saved Christie-eligible (JP/EU) doa3_source.
        doa3_usa = self.base / "doa3_usa.iso"
        make_doa3_iso(doa3_usa)
        doa3_eu = self.base / "doa3_eu.iso"
        make_doa3_iso(doa3_eu)
        eligible = {doa3_iso.resolve(), doa3_eu.resolve()}
        with patch.object(optional_discs, "_doa3_supports_christie", side_effect=lambda p: Path(p).resolve() in eligible):
            self.assertEqual(optional_discs.import_costumes(self.root, doa3_usa, run=doa3_run, output=io.StringIO()), 0)
            self.assertEqual(optional_discs.remembered_discs(self.root, needed=("doa3",)).get("doa3"), doa3_iso.resolve())
            self.assertEqual(optional_discs.import_costumes(self.root, doa3_eu, run=doa3_run, output=io.StringIO()), 0)
            self.assertEqual(optional_discs.remembered_discs(self.root, needed=("doa3",)).get("doa3"), doa3_eu.resolve())

        def doa4_import(_cmd):
            receipt = self.root / "mods" / optional_discs.DOA4_COSTUMES_RECEIPT
            receipt.parent.mkdir(parents=True, exist_ok=True)
            receipt.write_text(json.dumps({"christie": False, "layout": optional_discs.DOA4_COSTUMES_LAYOUT}),
                               encoding="utf-8")
            return 0

        doa4_run = Mock(side_effect=doa4_import)
        out = io.StringIO()
        self.assertEqual(optional_discs.import_costumes(self.root, doa4_iso, run=doa4_run, output=out), 0)
        self.assertIn("DOA4 costumes imported.", out.getvalue())
        self.assertEqual(doa4_run.call_args.args[0][1], str(self.root / "tools/import_doa4_costumes.py"))
        self.assertEqual(optional_discs.remembered_discs(self.root, needed=("doa4",)).get("doa4"), doa4_iso.resolve())

        # A failed DOA4 refresh invalidates a previously valid receipt so automatic repair retries.
        self.assertTrue(optional_discs._has_doa4_costumes(self.root))
        self.assertEqual(
            optional_discs.import_costumes(self.root, doa4_iso, run=Mock(return_value=1), output=io.StringIO()),
            1,
        )
        self.assertFalse(optional_discs._has_doa4_costumes(self.root))
        # A subsequent successful import restores completion.
        self.assertEqual(optional_discs.import_costumes(self.root, doa4_iso, run=doa4_run, output=io.StringIO()), 0)
        self.assertTrue(optional_discs._has_doa4_costumes(self.root))

        # A partial folder import writes no receipt, so the complete install's own receipt survives it.
        self.assertEqual(
            optional_discs.import_costumes(self.root, doa4_iso, run=Mock(return_value=0), output=io.StringIO()), 0)
        self.assertTrue(optional_discs._has_doa4_costumes(self.root))

        # Unsupported discs and missing paths fail cleanly.
        out = io.StringIO()
        self.assertEqual(optional_discs.import_costumes(self.root, doa2u_iso, output=out), 1)
        self.assertIn("Dead or Alive 3, Dead or Alive 4", out.getvalue())
        out = io.StringIO()
        self.assertEqual(optional_discs.import_costumes(self.root, self.base / "missing.iso", output=out), 1)

        # CLI --import-costumes entry point works end-to-end for DOAXBV.
        with patch("optional_discs.ROOT", self.root):
            cli_out = io.StringIO()
            with contextlib.redirect_stdout(cli_out):
                self.assertEqual(optional_discs.main(["--import-costumes", str(doax_iso)]), 0)
            self.assertIn("DOAXBV swimsuits disc set", cli_out.getvalue())


if __name__ == "__main__":
    unittest.main()
