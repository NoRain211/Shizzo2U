# SPDX-License-Identifier: GPL-3.0-or-later
"""Synthetic checks for the disc view used by boot probes."""
import contextlib
from pathlib import Path
import gzip
import io
import queue
import sys
import tempfile
import threading
import unittest
import json
import os
import subprocess
from unittest.mock import MagicMock, patch

from extract_iso import private_pattern, redact_private
from package_test import build_launchers
from run_game import (dialog_commands, doaxbv_disc, failure_message, open_launcher, prepare_disc, rebuild_after_update,
                      run, runner_path, saved_settings, seed_hdd_cache, settings_env, show_error, start_update_check,
                      suit_pack, swimsuit_env, swimsuits_enabled, sync_pending_doa3_costumes, sync_pending_doa4_extras,
                      sync_pending_doax2_swimsuits, wants_dialog)


def runner(code, output=()):
    """A subprocess.Popen double for the runner: prints output, then exits with code."""
    child = MagicMock(stdout=list(output))
    child.__enter__.return_value = child
    child.wait.return_value = code
    return child


class ErrorDialogTests(unittest.TestCase):
    def test_message_holds_the_last_twenty_lines_and_the_log_path(self):
        with tempfile.TemporaryDirectory() as folder:
            log = Path(folder) / "session.log"
            log.write_text("".join(f"line {n}\n" for n in range(30)) + "x" * 500 + "\n", encoding="utf-8")
            lines = failure_message("The game stopped with exit code 1.", log).split("\n")
        self.assertEqual(lines[:3], ["The game stopped with exit code 1.", "", "line 11"])
        self.assertEqual(lines[-3:], ["x" * 160, "", f"Full log: {redact_private(str(log))}"])
        self.assertEqual(len(lines), 2 + 20 + 2)
        self.assertIn("Full log:", failure_message("Gone.", Path(folder) / "missing.log"))

    def test_failure_message_escapes_nul_bytes_in_log_lines(self):
        with tempfile.TemporaryDirectory() as folder:
            log = Path(folder) / "session.log"
            log.write_bytes(b"ok\x00line\n")
            text = failure_message("Stopped\x00.", log)
        self.assertNotIn("\x00", text)
        self.assertIn("Stopped\\x00.", text)
        self.assertIn("ok\\x00line", text)

    def test_only_a_player_without_a_terminal_gets_a_dialog(self):
        terminal = MagicMock()
        terminal.isatty.return_value = True
        pipe = MagicMock()
        pipe.isatty.return_value = False
        with patch("run_game.sys.platform", "linux"), patch.dict(os.environ, {"DISPLAY": ":0"}, clear=True):
            with patch("run_game.sys.stderr", pipe):
                self.assertTrue(wants_dialog(False, True))
                self.assertFalse(wants_dialog(False, False))  # a bounded probe
                with patch.dict(os.environ, {"CI": "true"}):
                    self.assertFalse(wants_dialog(True, True))
                with patch.dict(os.environ, {"DISPLAY": ""}):
                    self.assertFalse(wants_dialog(True, True))
                with patch("run_game.sys.platform", "win32"):
                    self.assertFalse(wants_dialog(True, True))
            with patch("run_game.sys.stderr", terminal):
                self.assertFalse(wants_dialog(False, True))
                self.assertTrue(wants_dialog(True, True))  # launcher.sh asked

    def test_linux_tries_a_launcher_that_knows_the_flag_then_zenity_and_kdialog(self):
        with tempfile.TemporaryDirectory() as folder, patch("run_game.ROOT", Path(folder)), \
                patch("run_game.sys.platform", "linux"):
            launcher = Path(folder) / "tools/artifacts/launcher-linux-x86_64"
            launcher.parent.mkdir(parents=True)
            launcher.write_bytes(b"an older launcher")
            self.assertEqual([command[0] for command in dialog_commands("title", "text")], ["zenity", "kdialog"])
            launcher.write_bytes(b"\0launcher: --error-dialog failed\0")
            self.assertEqual(dialog_commands("title", "text")[0], [str(launcher), "--error-dialog", "title", "text"])
            # A tool that is missing or cannot show it passes to the next one.
            with patch("run_game.subprocess.run",
                       side_effect=[OSError, MagicMock(returncode=255), MagicMock(returncode=0)]) as tried:
                show_error("doa1u", "text")
            self.assertEqual(tried.call_count, 3)
            self.assertIn("Dead or Alive 1 Ultimate", tried.call_args.args[0])
            # Zenity exiting 1 from GTK startup failure falls back to kdialog...
            with patch("run_game.subprocess.run", side_effect=[
                MagicMock(returncode=1, stderr=""),  # launcher --error-dialog failure
                MagicMock(returncode=1, stderr="(zenity:1): Gtk-WARNING **: cannot open display: :99\n"),
                MagicMock(returncode=0, stderr=""),
            ]) as tried:
                show_error("doa2u", "text")
            self.assertEqual([call.args[0][0] for call in tried.call_args_list],
                             [str(launcher), "zenity", "kdialog"])
            # ...while Zenity exiting 1 after the user closes the dialog does not open a second dialog.
            with patch("run_game.subprocess.run", side_effect=[
                OSError,
                MagicMock(returncode=1, stderr=""),
            ]) as tried:
                show_error("doa2u", "text")
            self.assertEqual([call.args[0][0] for call in tried.call_args_list], [str(launcher), "zenity"])
            self.assertEqual(tried.call_args.kwargs.get("errors"), "replace")

    def test_a_failed_game_shows_once_and_a_quit_or_soft_reset_does_not(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "private/program").mkdir(parents=True)
            selected = root / "private/import/game.input"
            selected.parent.mkdir()
            selected.write_bytes(b"synthetic input")
            receipt = dict(recipe=dict(xbe_sha256="hash"), manifest_sha256="hash", ebp_count=0, runner_sha256="hash")
            (root / "private/program/receipt.json").write_text(json.dumps(receipt))
            with patch("run_game.ROOT", root), patch("run_game.selected_xbe", return_value=selected), \
                    patch("run_game.program_manifest", return_value=("hash", 0)), \
                    patch("run_game.sha256", return_value="hash"), patch("run_game.show_error") as shown, \
                    patch("run_game.subprocess.Popen") as execute, patch.dict(os.environ):
                execute.side_effect = [runner(4), runner(0), runner(-15), runner(3), runner(3, ["last words\n"])]
                self.assertEqual(run(None, gui_errors=True), 0)
                self.assertEqual(run(None, gui_errors=True), -15)
                self.assertEqual(run(None), 3)
                shown.assert_not_called()
                self.assertEqual(run(None, gui_errors=True), 3)
                shown.assert_called_once()
                game, message = shown.call_args.args
                self.assertEqual(game, "doa2u")
                self.assertIn("exit code 3.", message)
                self.assertIn("last words", message)


class DiscTests(unittest.TestCase):
    @unittest.skipUnless(os.name == "nt", "The launchers are Windows executables")
    def test_launcher_saves_every_choice_run_game_reads(self):
        # Reflection builds the real settings form and sets every choice to its first or last
        # option, so a renamed key, a changed type or a wrong value mapping in launcher.cs fails here.
        script = r'''
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms, System.Web.Extensions
$type = [Reflection.Assembly]::LoadFile($env:RECOMP_LAUNCHER_TEST_EXE).GetType('LauncherForm')
$type.Assembly.GetType('Game').GetField('Root', [Reflection.BindingFlags]'Public, Static').SetValue($null, $env:RECOMP_LAUNCHER_TEST_ROOT)
$form = $type.GetConstructor([type[]]@([string])).Invoke(@($null))
if ($env:RECOMP_LAUNCHER_TEST_LAST -eq '1') {
    $initial = $type.GetMethod('Settings').Invoke($form, $null)
    if ($initial['screen'] -ne '16:9' -or $initial['widescreen'] -ne $true) { throw 'Missing first-launch aspect ratio' }
}
# Both exit and Play should keep a newer aspect ratio and untouched chat/CPU costume settings unless changed.
[IO.File]::WriteAllText($env:RECOMP_LAUNCHER_TEST_OUT, '{"screen":"4:3","widescreen":false,"voiceChat":"off","textChat":"off","randomCpuCostumes":true,"cpuDoa1Costumes":false}')
$build = $type.GetMethod('BuildSettings', [Reflection.BindingFlags]'NonPublic, Instance')
foreach ($play in $false, $true) {
    $kept = $build.Invoke($form, @($play))
    if ($kept['screen'] -ne '4:3' -or $kept['widescreen'] -ne $false) { throw 'Overwrote the in-game aspect ratio' }
    if ($kept['voiceChat'] -ne 'off' -or $kept['textChat'] -ne 'off') { throw 'Overwrote the in-game chat settings' }
    if ($kept['randomCpuCostumes'] -ne $true -or $kept['cpuDoa1Costumes'] -ne $false) { throw 'Overwrote the in-game CPU costumes setting' }
}
# Open on Random, switch to No DOA1 on disk, and verify both exit and Play preserve No DOA1 while untouched.
[IO.File]::WriteAllText($env:RECOMP_LAUNCHER_TEST_OUT, '{"randomCpuCostumes":true,"cpuDoa1Costumes":true}')
$randomForm = $type.GetConstructor([type[]]@([string])).Invoke(@($null))
if ($type.GetField('cpuCostumes', [Reflection.BindingFlags]'NonPublic, Instance').GetValue($randomForm).Index -ne 1) { throw 'Random form did not load Random' }
[IO.File]::WriteAllText($env:RECOMP_LAUNCHER_TEST_OUT, '{"randomCpuCostumes":true,"cpuDoa1Costumes":false}')
foreach ($play in $false, $true) {
    $kept = $build.Invoke($randomForm, @($play))
    if ($kept['randomCpuCostumes'] -ne $true -or $kept['cpuDoa1Costumes'] -ne $false) { throw 'Random form overwrote in-game No DOA1' }
}
[IO.File]::WriteAllText($env:RECOMP_LAUNCHER_TEST_OUT, '{')
try {
    $null = $build.Invoke($form, @($true))
    throw 'Accepted malformed launcher.json'
} catch {
    if ($_.Exception.GetBaseException() -isnot [IO.IOException]) { throw }
}
# A second game changed its own setting while the launcher was open.
[IO.File]::WriteAllText($env:RECOMP_LAUNCHER_TEST_OUT, '{"sparringDummy2P":' + ($env:RECOMP_LAUNCHER_TEST_LAST -eq '1').ToString().ToLowerInvariant() + ',"versusCpuLevel":' + $(if ($env:RECOMP_LAUNCHER_TEST_LAST -eq '1') { '8' } else { '"options"' }) + '}')
foreach ($name in 'gameRow', 'resolution', 'msaa', 'smaa', 'sharpen', 'ao', 'lighting', 'screen', 'renderer', 'vrr', 'fps', 'surround', 'intro', 'unlock', 'earnAdded', 'cpuCostumes', 'addedCostumes', 'christie', 'freeCamera', 'uiUpscale', 'mainMenu', 'swimsuits', 'startFavorite', 'dedication', 'stageSelect', 'voiceChat', 'textChat') {
    $row = $type.GetField($name, [Reflection.BindingFlags]'NonPublic, Instance').GetValue($form)
    $row.Index = if ($env:RECOMP_LAUNCHER_TEST_LAST -eq '1') { $row.Names.Length - 1 } else { 0 }
}
# The serializer Game.SaveSettings writes launcher.json with.
$json = (New-Object Web.Script.Serialization.JavaScriptSerializer).Serialize($type.GetMethod('Settings').Invoke($form, $null))
[IO.File]::WriteAllText($env:RECOMP_LAUNCHER_TEST_OUT, $json)
'''
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            build_launchers(root)
            self.assertTrue((root / "DOA2U.exe").is_file())
            (root / "private").mkdir()
            for last, expected in ((True, dict(game="doa1u", resolution=2160, msaa=8, smaa=True, sharpen="high", ao=True, lighting="per-pixel", vrr=True, fps=240,
                                                skip_intro=True, surround=True, unlock_all=False, vulkan=True,
                                                d3d12=True, free_camera=True, random_cpu_costumes=True,
                                                ui_upscale=True, menu_categories=False)),
                                   (False, dict(game="doa2u", resolution=480, msaa=1, smaa=False, sharpen="off", ao=False, lighting="original", widescreen=False, vrr=False, fps=60,
                                                skip_intro=False, surround=False, unlock_all=True, vulkan=False,
                                                d3d12=False, free_camera=False, random_cpu_costumes=False,
                                                ui_upscale=False, menu_categories=True))):
                env = dict(os.environ, RECOMP_LAUNCHER_TEST_EXE=str(root / "Launcher.exe"),
                           RECOMP_LAUNCHER_TEST_ROOT=str(root),
                           RECOMP_LAUNCHER_TEST_OUT=str(root / "private/launcher.json"),
                           RECOMP_LAUNCHER_TEST_LAST="1" if last else "0")
                result = subprocess.run(["powershell.exe", "-NoProfile", "-NonInteractive", "-STA",
                                         "-ExecutionPolicy", "Bypass", "-Command", script],
                                        env=env, capture_output=True, text=True, timeout=60)
                self.assertEqual(result.returncode, 0, result.stderr)
                with patch("run_game.ROOT", root):
                    saved = saved_settings()
                choices = json.loads((root / "private/launcher.json").read_text())
                self.assertEqual(choices["sparringDummy2P"], last)
                self.assertEqual((choices["voiceChat"], choices["textChat"]), ("off", "off") if last else ("muted", "left"))
                self.assertEqual(choices["versusCpuLevel"], 8 if last else "options")
                self.assertEqual(choices["dedicationCard"], not last)
                self.assertEqual(choices["classicStageSelect"], last)
                self.assertEqual((choices["swimsuits"], choices["swimsuit_start_favorite"]), (last, last))
                self.assertEqual((choices["addedCostumes"], choices["christie"]), (last, last))
                self.assertIs(choices["earnAddedCostumes"], last)
                self.assertEqual(choices["cpuDoa1Costumes"], not last)
                if last:
                    self.assertEqual(saved.pop("widescreen"), "32:9")  # the last Screen choice
                self.assertEqual(saved, expected)

    @unittest.skipUnless(os.name == "nt", "The launchers are Windows executables")
    def test_launcher_out_of_range_keyboard_port_falls_back_to_p1(self):
        script = r'''
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms
$asm = [Reflection.Assembly]::LoadFile($env:RECOMP_LAUNCHER_TEST_EXE)
$asm.GetType('Game').GetField('Root', [Reflection.BindingFlags]'Public, Static').SetValue($null, $env:RECOMP_LAUNCHER_TEST_ROOT)
$type = $asm.GetType('LauncherForm')
$form = $type.GetConstructor([type[]]@([string])).Invoke(@($null))
$row = $type.GetField('keyboardPort', [Reflection.BindingFlags]'NonPublic, Instance').GetValue($form)
"$($row.Index)"
'''
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            build_launchers(root)
            (root / "private").mkdir()
            for raw, expected in ((2, "2"), (9, "0"), (-1, "0")):
                (root / "private/launcher.json").write_text(json.dumps({"keyboardPort": raw}))
                env = dict(os.environ, RECOMP_LAUNCHER_TEST_EXE=str(root / "Launcher.exe"),
                           RECOMP_LAUNCHER_TEST_ROOT=str(root))
                result = subprocess.run(["powershell.exe", "-NoProfile", "-NonInteractive", "-STA",
                                         "-ExecutionPolicy", "Bypass", "-Command", script],
                                        env=env, capture_output=True, text=True, timeout=60)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(result.stdout.strip(), expected)

    @unittest.skipUnless(os.name == "nt", "The launchers are Windows executables")
    def test_launcher_shows_a_hit_voices_choice_the_import_kept(self):
        script = r'''
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms, System.Web.Extensions
$asm = [Reflection.Assembly]::LoadFile($env:RECOMP_LAUNCHER_TEST_EXE)
$asm.GetType('Game').GetField('Root', [Reflection.BindingFlags]'Public, Static').SetValue($null, $env:RECOMP_LAUNCHER_TEST_ROOT)
$type = $asm.GetType('LauncherForm')
$flags = [Reflection.BindingFlags]'NonPublic, Instance'
$form = $type.GetConstructor([type[]]@([string])).Invoke(@($null))
$row = $type.GetField('voiceSetting', $flags).GetValue($form)
foreach ($case in @(2, $false, $true), @(0, $false, $true), @(0, $true, $true), @(0, $false, $false)) {
    [IO.File]::WriteAllText("$env:RECOMP_LAUNCHER_TEST_ROOT/private/launcher.json", '{"hitVoices":false}')
    $row.Index = $case[0]
    $type.GetField('hitVoicesEditedDuringTask', $flags).SetValue($form, $case[1])
    $lines = $type.GetField('buildLines', $flags).GetValue($form)
    $lines.Clear()
    if ($case[2]) { $lines.Add('Kept the Hit Voices setting saved during the import.') }
    $lines.Add('DOA4 hit voices imported.')
    $type.GetField('task', $flags).SetValue($form, 'import')
    $process = [Diagnostics.Process]::Start((New-Object Diagnostics.ProcessStartInfo 'cmd.exe', '/c exit 0' -Property @{UseShellExecute = $false; CreateNoWindow = $true}))
    $type.GetField('build', $flags).SetValue($form, $process)
    $null = $type.GetMethod('FinishBuild', $flags).Invoke($form, $null)
    $saved = [IO.File]::ReadAllText("$env:RECOMP_LAUNCHER_TEST_ROOT/private/launcher.json") -match '"hitVoices":\s*true'
    "$($row.Index)/$saved/$($type.GetField('notice', $flags).GetValue($form) -like '*with hit voices*')"
}
'''
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            build_launchers(root)
            (root / "private").mkdir()
            env = dict(os.environ, RECOMP_LAUNCHER_TEST_EXE=str(root / "Launcher.exe"),
                       RECOMP_LAUNCHER_TEST_ROOT=str(root))
            result = subprocess.run(["powershell.exe", "-NoProfile", "-NonInteractive", "-STA",
                                     "-ExecutionPolicy", "Bypass", "-Command", script],
                                    env=env, capture_output=True, text=True, timeout=60)
            self.assertEqual(result.returncode, 0, result.stderr)
            # The last import kept nothing, so it turns Hit Voices on.
            self.assertEqual(result.stdout.split(), ["0/False/True"] * 3 + ["2/True/True"])

    @unittest.skipUnless(os.name == "nt", "The launchers are Windows executables")
    def test_launcher_arrows_move_rows_change_values_and_reach_the_tabs(self):
        script = r'''
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms
$type = [Reflection.Assembly]::LoadFile($env:RECOMP_LAUNCHER_TEST_EXE).GetType('LauncherForm')
$form = $type.GetConstructor([type[]]@([string])).Invoke(@($null))
$flags = [Reflection.BindingFlags]'NonPublic, Instance'
$type.GetField('menu', $flags).SetValue($form, 0)
$type.GetField('row', $flags).SetValue($form, 0)
$keyDown = $type.GetMethod('OnKeyDown', $flags)
function Press($key) { $keyDown.Invoke($form, @([Windows.Forms.KeyEventArgs]::new([Windows.Forms.Keys]::$key))) }
$resolution = $type.GetField('resolution', $flags).GetValue($form)
$resolution.Index = 2
# On an action row (Game -> Start Game), Left focuses the vertical rail, Down moves to Video, Right enters Video.
Press Left
$railFromAction = "$($type.GetField('inPage', $flags).GetValue($form))/$($type.GetField('menu', $flags).GetValue($form))"
Press Down; Press Right
$enteredVideo = "$($type.GetField('inPage', $flags).GetValue($form))/$($type.GetField('menu', $flags).GetValue($form))/$($type.GetField('row', $flags).GetValue($form))"
# Inside Video, Right changes Resolution, Down moves to row 1, and Up wraps instead of jumping to the rail.
Press Right; Press Down
$afterDown = $type.GetField('row', $flags).GetValue($form)
Press Up; Press Up
$wrappedInPage = "$($type.GetField('inPage', $flags).GetValue($form))/$($type.GetField('row', $flags).GetValue($form) -gt 0)"
# Backspace returns to the vertical rail, where Down/Up move between pages vertically.
Press Back; Press Down
$afterRailDown = "$($type.GetField('inPage', $flags).GetValue($form))/$($type.GetField('menu', $flags).GetValue($form))"
Press Up; Press Up; Press Up
$afterRailWrap = "$($type.GetField('inPage', $flags).GetValue($form))/$($type.GetField('menu', $flags).GetValue($form))"
"$railFromAction $enteredVideo $($resolution.Index) $afterDown $wrappedInPage $afterRailDown $afterRailWrap"
'''
        with tempfile.TemporaryDirectory() as folder:
            build_launchers(Path(folder))
            env = dict(os.environ, RECOMP_LAUNCHER_TEST_EXE=str(Path(folder) / "Launcher.exe"))
            result = subprocess.run(["powershell.exe", "-NoProfile", "-NonInteractive", "-STA",
                                     "-ExecutionPolicy", "Bypass", "-Command", script],
                                    env=env, capture_output=True, text=True, timeout=60)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(
                result.stdout.split(),
                ["False/0", "True/1/0", "3", "1", "True/True", "False/2", "False/5"],
            )

    @unittest.skipUnless(os.name == "nt", "The launchers are Windows executables")
    def test_launcher_game_page_has_no_build_row_and_disc_starts_build(self):
        # The Game page offers Start Game, Disc 2 ISO, and the unified Import Disc row
        # (with no separate disc import rows on Audio, Gameplay, or Jukebox); choosing or
        # dropping Disc 2 starts optional-disc planning and blocks duplicate builds.
        script = r'''
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms
$assembly = [Reflection.Assembly]::LoadFile($env:RECOMP_LAUNCHER_TEST_EXE)
$instance = [Reflection.BindingFlags]'NonPublic, Instance'
$static = [Reflection.BindingFlags]'NonPublic, Static'
$game = $assembly.GetType('Game')
$game.GetField('Root', [Reflection.BindingFlags]'Public, Static').SetValue($null, $env:RECOMP_LAUNCHER_TEST_ROOT)
$type = $assembly.GetType('LauncherForm')
$form = $type.GetConstructor([type[]]@([string])).Invoke(@($env:RECOMP_LAUNCHER_TEST_ISO))
$startupDeferred = "$($type.GetField('startupDisc', $instance).GetValue($form))|$($type.GetField('planningOptional', $instance).GetValue($form))"
$type.GetField('startupDisc', $instance).SetValue($form, $null)
$pages = $type.GetField('pages', $instance).GetValue($form)
$rows = (@($pages[0].Rows) | ForEach-Object { "$($_.Label)=$($_.Action)" }) -join ';'
# The empty program list passes the null check, then StartPython fails before Process.Start.
$game.GetField('python', $static).SetValue($null, [string[]]@())
$game.GetField('pythonFound', $static).SetValue($null, $true)
$type.GetMethod('UseDisc', $instance).Invoke($form, @($env:RECOMP_LAUNCHER_TEST_ISO)) | Out-Null
$afterUse = "$($type.GetField('detecting', $instance).GetValue($form))/$($type.GetField('planningOptional', $instance).GetValue($form))/$($type.GetField('planToken', $instance).GetValue($form))/$($type.GetField('taskProgress', $instance).GetValue($form))"
# A second disc pick while planning must not start a second build or overwrite gameSource.
$type.GetMethod('UseDisc', $instance).Invoke($form, @($env:RECOMP_LAUNCHER_TEST_ISO2)) | Out-Null
$afterSecond = "$($type.GetField('gameSource', $instance).GetValue($form))|$($type.GetField('planToken', $instance).GetValue($form))|$($type.GetField('notice', $instance).GetValue($form))"
# Cancelling while planning clears both guards and bumps planToken so late callbacks are ignored.
$type.GetMethod('CancelBuild', $instance).Invoke($form, @($false)) | Out-Null
$afterCancel = "$($type.GetField('detecting', $instance).GetValue($form))/$($type.GetField('planningOptional', $instance).GetValue($form))/$($type.GetField('planToken', $instance).GetValue($form))/$($type.GetField('notice', $instance).GetValue($form))"
# LaunchBuild clears buildLines and reaches StartPython.
$buildLines = $type.GetField('buildLines', $instance).GetValue($form)
$buildLines.Add('stale')
try {
    $type.GetMethod('LaunchBuild', $instance).Invoke($form, @($env:RECOMP_LAUNCHER_TEST_ISO, $null)) | Out-Null
    throw 'Expected StartPython to index the empty command'
} catch {
    if ($_.Exception.GetBaseException() -isnot [IndexOutOfRangeException]) { throw }
}
$row = $type.GetField('row', $instance).GetValue($form)
$source = $type.GetField('gameSource', $instance).GetValue($form)
"$rows`n$startupDeferred`n$afterUse`n$afterSecond`n$afterCancel`n$($buildLines.Count)`n$row`n$source"
'''
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            build_launchers(root)
            (root / "private").mkdir()
            iso = root / "private/synthetic.iso"
            iso2 = root / "private/other.iso"
            iso.write_bytes(b"synthetic disc")
            iso2.write_bytes(b"other disc")
            env = dict(os.environ, RECOMP_LAUNCHER_TEST_EXE=str(root / "Launcher.exe"),
                       RECOMP_LAUNCHER_TEST_ROOT=str(root), RECOMP_LAUNCHER_TEST_ISO=str(iso),
                       RECOMP_LAUNCHER_TEST_ISO2=str(iso2))
            result = subprocess.run(["powershell.exe", "-NoProfile", "-NonInteractive", "-STA",
                                     "-ExecutionPolicy", "Bypass", "-Command", script],
                                    env=env, capture_output=True, text=True, timeout=60)
            self.assertEqual(result.returncode, 0, result.stderr)
            rows, deferred, after_use, after_second, after_cancel, build_lines, row, source = result.stdout.strip().splitlines()
            self.assertEqual(rows, "Start Game=play;Title=;Disc 2 ISO=game;Import Disc=import")
            self.assertEqual(deferred, f"{iso}|False")
            self.assertEqual(after_use, "True/True/1/Checking for optional game images...")
            self.assertEqual(after_second, f"{iso}|1|Wait for the current task to finish")
            self.assertEqual(after_cancel, "False/False/2/Build cancelled")
            self.assertEqual(build_lines, "0")
            self.assertEqual(row, "2")
            self.assertEqual(source, str(iso))
            saved = json.loads((root / "private/launcher.json").read_text())
            self.assertEqual(saved["game_source"], str(iso))

    @unittest.skipUnless(os.name == "nt", "The launchers are Windows executables")
    def test_launcher_keyboard_and_gamepad_cancel_active_plan_and_stale_token_bails(self):
        script = r'''
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms
$assembly = [Reflection.Assembly]::LoadFile($env:RECOMP_LAUNCHER_TEST_EXE)
$instance = [Reflection.BindingFlags]'NonPublic, Instance'
$static = [Reflection.BindingFlags]'NonPublic, Static'
$game = $assembly.GetType('Game')
$game.GetField('Root', [Reflection.BindingFlags]'Public, Static').SetValue($null, $env:RECOMP_LAUNCHER_TEST_ROOT)
$game.GetField('python', $static).SetValue($null, [string[]]@())
$game.GetField('pythonFound', $static).SetValue($null, $true)
$type = $assembly.GetType('LauncherForm')
$form = $type.GetConstructor([type[]]@([string])).Invoke(@($null))
$keyDown = $type.GetMethod('OnKeyDown', $instance)
$press = $type.GetMethod('Press', $instance)
$useDisc = $type.GetMethod('UseDisc', $instance)
$planOptional = $type.GetMethod('PlanOptionalDiscs', $instance)
$ctrlC = [Windows.Forms.KeyEventArgs]::new([Windows.Forms.Keys]::C -bor [Windows.Forms.Keys]::Control)
# Idle Ctrl+C does not leave the page or set a cancel notice.
$keyDown.Invoke($form, @($ctrlC)) | Out-Null
$idleState = "$($type.GetField('inPage', $instance).GetValue($form))|$($type.GetField('notice', $instance).GetValue($form))"
# Ctrl+C cancels an active optional-disc plan without needing the pointer.
$useDisc.Invoke($form, @($env:RECOMP_LAUNCHER_TEST_ISO)) | Out-Null
$keyDown.Invoke($form, @($ctrlC)) | Out-Null
$afterKeyCancel = "$($type.GetField('detecting', $instance).GetValue($form))/$($type.GetField('planningOptional', $instance).GetValue($form))/$($type.GetField('planToken', $instance).GetValue($form))/$($type.GetField('notice', $instance).GetValue($form))"
# Gamepad West (X/Square -> Keys.Cancel) cancels an active optional-disc plan too.
$useDisc.Invoke($form, @($env:RECOMP_LAUNCHER_TEST_ISO)) | Out-Null
$press.Invoke($form, @([Windows.Forms.Keys]::Cancel, [Windows.Forms.Keys]::None, $true)) | Out-Null
$afterPadCancel = "$($type.GetField('detecting', $instance).GetValue($form))/$($type.GetField('planningOptional', $instance).GetValue($form))/$($type.GetField('planToken', $instance).GetValue($form))/$($type.GetField('notice', $instance).GetValue($form))"
# PlanOptionalDiscs with a stale token returns null before calling StartPython (which would throw on empty python[]).
$stalePlan = $planOptional.Invoke($form, @($env:RECOMP_LAUNCHER_TEST_ISO, 1))
"$idleState`n$afterKeyCancel`n$afterPadCancel`n$($stalePlan -eq $null)"
'''
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            build_launchers(root)
            (root / "private").mkdir()
            iso = root / "private/synthetic.iso"
            iso.write_bytes(b"synthetic disc")
            env = dict(os.environ, RECOMP_LAUNCHER_TEST_EXE=str(root / "Launcher.exe"),
                       RECOMP_LAUNCHER_TEST_ROOT=str(root), RECOMP_LAUNCHER_TEST_ISO=str(iso))
            result = subprocess.run(["powershell.exe", "-NoProfile", "-NonInteractive", "-STA",
                                     "-ExecutionPolicy", "Bypass", "-Command", script],
                                    env=env, capture_output=True, text=True, timeout=60)
            self.assertEqual(result.returncode, 0, result.stderr)
            idle_state, after_key, after_pad, stale_is_null = result.stdout.strip().splitlines()
            self.assertEqual(idle_state, "True|")
            self.assertEqual(after_key, "False/False/2/Build cancelled")
            self.assertEqual(after_pad, "False/False/4/Build cancelled")
            self.assertEqual(stale_is_null, "True")

    @unittest.skipUnless(os.name == "nt", "The launchers are Windows executables")
    def test_launcher_logs_show_the_home_folder_and_user_as_tilde(self):
        script = r'''
$ErrorActionPreference = 'Stop'
$type = [Reflection.Assembly]::LoadFile($env:RECOMP_LAUNCHER_TEST_EXE).GetType('Game')
$profileDir = [Environment]::GetFolderPath('UserProfile')
$line = "$profileDir\doa2u " + $profileDir.ToUpper().Replace('\', '/') + " D:\$([Environment]::UserName)\x"
$type.GetMethod('RedactPrivate').Invoke($null, @($line))
'''
        with tempfile.TemporaryDirectory() as folder:
            build_launchers(Path(folder))
            env = dict(os.environ, RECOMP_LAUNCHER_TEST_EXE=str(Path(folder) / "Launcher.exe"))
            result = subprocess.run(["powershell.exe", "-NoProfile", "-NonInteractive",
                                     "-ExecutionPolicy", "Bypass", "-Command", script],
                                    env=env, capture_output=True, text=True, timeout=60)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.strip(), r"~\doa2u ~ D:\~\x")

    def test_logs_show_the_home_folder_and_user_as_tilde(self):
        windows = private_pattern("E:\\Profiles\\Ann", "ann.b")
        for line, expected in ((r"open E:\Profiles\Ann\doa2u\.recomp-storage", r"open ~\doa2u\.recomp-storage"),
                               ("open e:/profiles/ann/doa2u", "open ~/doa2u"),
                               (r"D:\ANN.B\games and E:/x/Ann/y", r"D:\~\games and E:/x/~/y"),
                               (r"E:\Profiles\Anna\x and Annex", r"E:\Profiles\Anna\x and Annex")):
            self.assertEqual(redact_private(line, windows), expected)
        posix = private_pattern("/srv/ann/", "ann")
        self.assertEqual(redact_private("/srv/ann/x /run/media/ann/USB", posix), "~/x /run/media/~/USB")
        self.assertIsNone(private_pattern("/", ""))

    def test_play_keeps_player_saves_and_has_no_deadline_or_script(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "private/program").mkdir(parents=True)
            selected = root / "private/import/game.input"
            selected.parent.mkdir()
            selected.write_bytes(b"synthetic input")
            receipt = dict(recipe=dict(xbe_sha256="hash"), manifest_sha256="hash",
                           ebp_count=0, runner_sha256="hash", vulkan_runner_sha256="hash")
            (root / "private/program/receipt.json").write_text(json.dumps(receipt))
            disc = root / "private/play-disc"
            save = disc / ".recomp-storage/profile"
            save.parent.mkdir(parents=True)
            save.write_text("user save")
            # Another dump of the same disc can spell the name in another case.
            (disc / "GAME.input").write_bytes(b"synthetic input")
            with patch("run_game.ROOT", root), patch("run_game.selected_xbe", return_value=selected), \
                    patch("run_game.program_manifest", return_value=("hash", 0)), \
                    patch("run_game.sha256", return_value="hash"), \
                    patch("run_game.subprocess.Popen") as execute, patch.dict(os.environ):
                os.environ.pop("RECOMP_SHADER_CACHE", None)
                os.environ.pop("RECOMP_USER_MUSIC", None)
                os.environ.pop("RECOMP_MENU_CATEGORIES", None)
                execute.return_value = runner(0, [f"open {Path.home() / 'doa2u'}\n"])
                for height in (480, 720, 1080, 1440, 2160):
                    self.assertEqual(run(None, widescreen=True, msaa=8, smaa=True, sharpen="low", ao=False,
                                         resolution=height, lighting="per-pixel"), 0)
                    env = execute.call_args.kwargs["env"]
                    self.assertEqual([env[name] for name in (
                        "RECOMP_D3D_WIDESCREEN", "RECOMP_D3D_MSAA", "RECOMP_D3D_SMAA",
                        "RECOMP_D3D_SHARPEN", "RECOMP_D3D_AO", "RECOMP_D3D_LIGHTING")],
                        ["1", "8", "1", "0.3", "0", "per-pixel"])
                    self.assertEqual(float(env["RECOMP_D3D_SCALE"]), height / 480)
                self.assertIsNone(execute.return_value.wait.call_args.kwargs["timeout"])
                self.assertEqual(execute.call_args.args[0], [
                    str(runner_path(root)),
                    "--xbe", str(disc / "GAME.input"), "--disc-root", str(disc)])
                if not (disc / selected.name).exists():  # On a case-sensitive disk the exact name wins.
                    for name in ("Game.input", "gAME.input", "game.INPUT", "gaMe.input", selected.name):
                        (disc / name).write_bytes(b"synthetic input")
                self.assertEqual(run(None, skip_intro=True), 0)
                self.assertEqual(Path(execute.call_args.args[0][2]).name,
                                 selected.name if len(os.listdir(disc)) > 2 else "GAME.input")
                self.assertEqual(execute.call_args.args[0][-1], "--skip-intro")
                self.assertEqual(run(None, unlock_all=False), 0)
                self.assertEqual(execute.call_args.args[0][-1], "--no-unlock-all")
                self.assertEqual(run(None, surround=True, free_camera=True, random_cpu_costumes=True), 0)
                self.assertEqual(execute.call_args.kwargs["env"]["RECOMP_AUDIO_SURROUND"], "1")
                self.assertEqual(execute.call_args.kwargs["env"]["RECOMP_FREE_CAMERA"], "1")
                self.assertEqual(execute.call_args.kwargs["env"]["RECOMP_RANDOM_CPU_COSTUMES"], "1")
                self.assertNotIn("RECOMP_MENU_CATEGORIES", execute.call_args.kwargs["env"])
                self.assertEqual(run(None, ui_upscale=False, menu_categories=False), 0)
                self.assertEqual(execute.call_args.kwargs["env"]["RECOMP_UI_UPSCALE"], "0")
                self.assertEqual(execute.call_args.kwargs["env"]["RECOMP_MENU_CATEGORIES"], "0")
                self.assertEqual(run(None, vrr=True, dump_textures="png", fps=120), 0)
                self.assertEqual(execute.call_args.kwargs["env"]["RECOMP_D3D_VRR"], "1")
                self.assertEqual(execute.call_args.kwargs["env"]["RECOMP_D3D_FPS"], "120")
                self.assertEqual(execute.call_args.kwargs["env"]["RECOMP_TEXTURE_DUMP"], "png")
                self.assertEqual(execute.call_args.kwargs["env"]["RECOMP_LAUNCHER_SETTINGS"],
                                 str(root / "private/launcher.json"))
                # The shader cache follows the root like every other private path.
                self.assertEqual(execute.call_args.kwargs["env"]["RECOMP_SHADER_CACHE"],
                                 str(root / "private/shader-cache"))
                self.assertEqual(execute.call_args.kwargs["env"]["RECOMP_KEYBOARD_SETTINGS"],
                                 str(root / "private/keyboard.json"))
                self.assertEqual(execute.call_args.kwargs["env"]["RECOMP_CONTROLLER_SETTINGS"],
                                 str(root / "private/controller.json"))
                self.assertEqual(execute.call_args.kwargs["env"]["RECOMP_USER_MUSIC"],
                                 str(root / "user_music"))
                os.environ["RECOMP_USER_MUSIC"] = str(root / "custom")
                self.assertEqual(run(None, vulkan=True), 0)
                self.assertEqual(execute.call_args.kwargs["env"]["RECOMP_USER_MUSIC"], str(root / "custom"))
                self.assertEqual(execute.call_args.args[0][0], str(runner_path(root, vulkan=True)))
                self.assertNotIn("SDL_GPU_DRIVER", execute.call_args.kwargs["env"])
                # Direct3D 12 runs the SDL_GPU runner too, with SDL's driver chosen for this child only.
                self.assertEqual(run(None, d3d12=True), 0)
                if os.name == "nt":
                    self.assertEqual(execute.call_args.args[0][0], str(runner_path(root, vulkan=True)))
                    self.assertEqual(execute.call_args.kwargs["env"]["SDL_GPU_DRIVER"], "direct3d12")
                else:
                    self.assertEqual(execute.call_args.args[0][0], str(runner_path(root)))
                    self.assertNotIn("SDL_GPU_DRIVER", execute.call_args.kwargs["env"])
                self.assertNotIn("SDL_GPU_DRIVER", os.environ)
                (root / "private/dedication.bmp").write_bytes(b"card")
                self.assertEqual(run(None), 0)
                self.assertEqual(execute.call_args.kwargs["env"]["RECOMP_DEDICATION_CARD"],
                                 str(root / "private/dedication.bmp"))
                self.assertEqual(run(None, hide_dedication=True), 0)
                self.assertNotIn("RECOMP_DEDICATION_CARD", execute.call_args.kwargs["env"])
                # A photo without a card lets run_game build it; this synthetic disc fails
                # that build, which stays a skipped card rather than a failed run.
                (root / "private/dedication.bmp").unlink()
                (root / "private/dedication-photo.jpg").write_bytes(b"photo")
                self.assertEqual(run(None), 0)
                # A soft-reset relaunch starts one more runner in the same session log.
                execute.reset_mock()
                execute.side_effect = [runner(4), runner(0)]
                self.assertEqual(run(None), 0)
                self.assertEqual(execute.call_count, 2)
            self.assertEqual(save.read_text(), "user save")
            logs = list((root / "private/play-logs").glob("*.log"))
            self.assertEqual(len(logs), 16)
            self.assertIn("runner_sha256=hash", logs[0].read_text())
            # glob's order is the file system's; the relaunch runs print nothing.
            self.assertTrue(any(f"open ~{os.sep}doa2u" in log.read_text() for log in logs))

    def test_soft_reset_keeps_explicit_settings_and_takes_saved_changes(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "private/program").mkdir(parents=True)
            selected = root / "private/import/game.input"
            selected.parent.mkdir()
            selected.write_bytes(b"synthetic input")
            receipt = dict(recipe=dict(xbe_sha256="hash"), manifest_sha256="hash", ebp_count=0, runner_sha256="hash")
            (root / "private/program/receipt.json").write_text(json.dumps(receipt))
            settings = root / "private/launcher.json"
            envs = []

            def start(command, **kwargs):
                # The first runner's PC SETTINGS page saves new choices, then the game soft resets.
                envs.append(kwargs["env"])
                if len(envs) == 1:
                    settings.write_text(json.dumps({"fps": 180, "lighting": "per-pixel"}))
                return runner(4 if len(envs) == 1 else 0)

            def session(**options):
                envs.clear()
                settings.write_text(json.dumps({"fps": 120, "lighting": "original"}))
                self.assertEqual(run(None, **options), 0)
                return [(env.get("RECOMP_D3D_FPS"), env.get("RECOMP_D3D_LIGHTING")) for env in envs]

            with patch("run_game.ROOT", root), patch("run_game.selected_xbe", return_value=selected), \
                    patch("run_game.program_manifest", return_value=("hash", 0)), \
                    patch("run_game.sha256", return_value="hash"), \
                    patch("run_game.subprocess.Popen", side_effect=start), patch.dict(os.environ):
                for name in ("RECOMP_D3D_FPS", "RECOMP_D3D_LIGHTING"):
                    os.environ.pop(name, None)
                # Saved choices changed in the game apply after the soft reset, the frame rate like the rest.
                self.assertEqual(session(saved=True), [("120", "original"), ("180", "per-pixel")])
                # An explicit --fps stays across it; the other saved choices still follow launcher.json.
                self.assertEqual(session(saved=True, fps=240), [("240", "original"), ("240", "per-pixel")])
                # Without --saved only explicit choices are forwarded; the runner reads launcher.json itself.
                self.assertEqual(session(fps=240), [("240", None), ("240", None)])
                self.assertEqual(session(), [(None, None), (None, None)])

    def test_isolated_probe_uses_separate_saves_and_scripted_input(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "private/program").mkdir(parents=True)
            selected = root / "private/import/game.input"
            selected.parent.mkdir()
            selected.write_bytes(b"synthetic input")
            receipt = dict(recipe=dict(xbe_sha256="hash"), manifest_sha256="hash",
                           ebp_count=0, runner_sha256="hash")
            (root / "private/program/receipt.json").write_text(json.dumps(receipt))
            save = root / "private/play-disc/.recomp-storage/profile"
            save.parent.mkdir(parents=True)
            save.write_text("user save")
            with patch("run_game.ROOT", root), patch("run_game.selected_xbe", return_value=selected), \
                    patch("run_game.program_manifest", return_value=("hash", 0)), \
                    patch("run_game.sha256", return_value="hash"), \
                    patch("run_game.subprocess.Popen") as execute:
                execute.return_value = runner(0)
                self.assertEqual(run(1, [30, 100], [200], isolated=True,
                                     buttons_polls=[(3800, 8), (4000, 1)],
                                     analog_polls=[(4500, 3), (4600, 1)],
                                     widescreen=False, msaa=1, smaa=False, sharpen="high", ao=True), 0)
                env = execute.call_args.kwargs["env"]
                self.assertEqual([env[name] for name in (
                    "RECOMP_D3D_WIDESCREEN", "RECOMP_D3D_MSAA", "RECOMP_D3D_SMAA",
                    "RECOMP_D3D_SHARPEN", "RECOMP_D3D_AO")], ["0", "1", "0", "1.0", "1"])
                command = execute.call_args.args[0]
                self.assertEqual(command[command.index("--disc-root") + 1],
                                 str(root / "private/probe-disc"))
                self.assertIn("--input-script-only", command)
                self.assertEqual(command[-12:-6], ["--input-buttons-pulse-at", "3800", "8",
                                                  "--input-buttons-pulse-at", "4000", "1"])
                self.assertEqual(command[-6:], ["--input-analog-pulse-at", "4500", "3",
                                               "--input-analog-pulse-at", "4600", "1"])

                self.assertEqual(run(1, isolated=True, analog_repeats=[(100, 40, 9000, 3)], probe=3,
                                     stop_milestone="round_end:2", input_from_menu=True), 0)
                command = execute.call_args.args[0]
                self.assertEqual(command[command.index("--disc-root") + 1],
                                 str(root / "private/probe-disc-3"))
                self.assertEqual(command[-5:], ["--input-analog-pulse-every", "100", "40", "9000", "3"])
                self.assertEqual(command[command.index("--stop-on-milestone") + 1], "round_end:2")
                self.assertIn("--input-from-menu", command)
            self.assertEqual(save.read_text(), "user save")
            self.assertFalse((root / "private/probe-disc/.recomp-storage").exists())

    def test_saved_settings_read_the_launcher_choices_and_skip_invalid_ones(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "private").mkdir()
            settings = root / "private/launcher.json"
            with patch("run_game.ROOT", root):
                self.assertEqual(saved_settings(), {})
                settings.write_text(json.dumps({"height": 1080, "msaa": 4, "smaa": False, "sharpen": "medium",
                    "ambientOcclusion": True, "lighting": "per-pixel",
                    "widescreen": True, "vrr": True, "skipIntro": True, "surround": True, "unlockAll": False,
                    "freeCamera": True, "randomCpuCostumes": True, "textureDump": "dds"}),
                    encoding="utf-8")
                self.assertEqual(saved_settings(), {"resolution": 1080, "msaa": 4, "smaa": False,
                    "sharpen": "medium", "ao": True, "lighting": "per-pixel", "dump_textures": "dds",
                    "widescreen": True, "vrr": True, "skip_intro": True, "surround": True, "unlock_all": False,
                    "free_camera": True, "random_cpu_costumes": True})
                # A launcher before the 8x cap could save 32x.
                settings.write_text(json.dumps({"msaa": 32}), encoding="utf-8")
                self.assertEqual(saved_settings(), {"msaa": 8})
                settings.write_text(json.dumps({"vulkan": True, "d3d12": True}), encoding="utf-8")
                self.assertEqual(saved_settings(), {"vulkan": True, "d3d12": True})
                settings.write_text(json.dumps({"fps": 180}), encoding="utf-8")
                self.assertEqual(saved_settings(), {"fps": 180})
                settings.write_text(json.dumps({"fps": 144}), encoding="utf-8")
                self.assertEqual(saved_settings(), {})
                # An older PC SETTINGS page wrote only "vulkan", so Direct3D 11 there can leave d3d12 behind.
                settings.write_text(json.dumps({"vulkan": False, "d3d12": True}), encoding="utf-8")
                self.assertEqual(saved_settings(), {"vulkan": False, "d3d12": False})
                settings.write_text(json.dumps({"vulkan": True}), encoding="utf-8")
                self.assertEqual(saved_settings(), {"vulkan": True})
                settings.write_text(json.dumps({"height": 900, "msaa": 3, "widescreen": "yes"}),
                    encoding="utf-8")
                self.assertEqual(saved_settings(), {})
                for screen, expected in (("16:10", "16:10"), ("32:9", "32:9"), ("3440:1440", "3440:1440"), ("4:3", False),
                                         ("16:9", "16:9"), ("5:1", True), ("wide", True)):
                    settings.write_text(json.dumps({"widescreen": True, "screen": screen}), encoding="utf-8")
                    self.assertEqual(saved_settings(), {"widescreen": expected}, screen)
                settings.write_text(json.dumps({"sharpen": "bogus", "textureDump": "off", "lighting": "bogus"}),
                    encoding="utf-8")
                self.assertEqual(saved_settings(), {})
                settings.write_text("{", encoding="utf-8")
                self.assertEqual(saved_settings(), {})

    def test_doaxbv_disc_prefers_the_environment_then_the_remembered_path_then_private(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder) / "doa2u"
            private = root / "private"
            private.mkdir(parents=True)
            with patch("run_game.ROOT", root), patch.dict(os.environ):
                os.environ.pop("RECOMP_DOAXBV_DISC", None)
                self.assertIsNone(doaxbv_disc())
                (private / "game.iso").write_bytes(b"")  # not named for DOAXBV
                self.assertIsNone(doaxbv_disc())
                extracted = private / "xbv" / "datahdd.afs"
                extracted.parent.mkdir()
                extracted.write_bytes(b"")
                (extracted.parent / "datadvd.afs").write_bytes(b"")
                self.assertEqual(doaxbv_disc(), extracted.parent)
                self.assertEqual((private / "doaxbv-path.txt").read_text(), str(extracted.parent))  # remembered
                image = private / "Xtreme Beach.iso"
                image.write_bytes(b"")
                (private / "doaxbv-path.txt").write_text(str(image) + "\n")
                self.assertEqual(doaxbv_disc(), image)
                (private / "doaxbv-path.txt").write_text(str(private / "gone.iso"))
                self.assertEqual(doaxbv_disc(), image)  # a stale path falls through to the search
                (private / "doaxbv-path.txt").write_text("   \n")
                self.assertEqual(doaxbv_disc(), image)  # a blank path falls through too
                (private / "doaxbv-path.txt").write_bytes(b"\xff\xfe")
                self.assertEqual(doaxbv_disc(), image)  # invalid UTF-8 falls through
                with patch.object(Path, "read_text", side_effect=OSError("denied")):
                    self.assertEqual(doaxbv_disc(), image)  # unreadable path file falls through
                (private / "doaxbv-path.txt").unlink()
                with patch.object(Path, "write_text", side_effect=OSError("read-only")):
                    self.assertEqual(doaxbv_disc(), image)  # failure to remember does not fail discovery
                os.environ["RECOMP_DOAXBV_DISC"] = "named"
                self.assertEqual(doaxbv_disc(), Path("named"))

    def test_doaxbv_disc_skips_ultimate_archives_even_when_remembered(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder) / "doa2u"
            private = root / "private"
            ultimate = private / "play-disc" / "DOA2"
            ultimate.mkdir(parents=True)
            for name in ("datahdd.afs", "datahdd2.afs", "datadvd.afs"):
                (ultimate / name).touch()
            remembered = private / "doaxbv-path.txt"
            with patch("run_game.ROOT", root), patch.dict(os.environ, RECOMP_DOAXBV_DISC=""):
                self.assertIsNone(doaxbv_disc())
                self.assertFalse(remembered.exists())
                remembered.write_text(str(ultimate))
                beach = root.parent / "doaxbv-re" / "private" / "disc"
                beach.mkdir(parents=True)
                for name in ("datahdd.afs", "datadvd.afs"):
                    (beach / name).touch()
                self.assertEqual(doaxbv_disc(), beach)
                self.assertEqual(remembered.read_text(), str(beach))

    def test_doaxbv_disc_discovers_uppercase_archive_names(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder) / "doa2u"
            upper = root / "private" / "xbv_upper"
            upper.mkdir(parents=True)
            (upper / "DATAHDD.AFS").write_bytes(b"")
            (upper / "DATADVD.AFS").write_bytes(b"")
            with patch("run_game.ROOT", root), patch.dict(os.environ, RECOMP_DOAXBV_DISC=""):
                self.assertEqual(doaxbv_disc(), upper)

    def test_suit_pack_unpacks_once_and_again_when_the_archive_changes(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "recipes").mkdir()
            packed, pack = root / "recipes/doaxbv-suits.pack.gz", root / "private/doaxbv-suits.pack"
            with patch("run_game.ROOT", root):
                self.assertIsNone(suit_pack())
                packed.write_bytes(gzip.compress(b"one"))
                self.assertEqual(suit_pack(), pack)
                self.assertEqual(pack.read_bytes(), b"one")
                with patch("gzip.open") as unpack:
                    self.assertEqual(suit_pack(), pack)
                    unpack.assert_not_called()
                # An update can be packaged before the player unpacked the last one.
                for text, age in ((b"two", 2), (b"three", -2)):
                    packed.write_bytes(gzip.compress(text))
                    os.utime(packed, (pack.stat().st_mtime + age,) * 2)
                    self.assertEqual(suit_pack(), pack)
                    self.assertEqual(pack.read_bytes(), text)
                self.assertEqual(list(pack.parent.glob(pack.name + ".*.tmp")), [])

    def test_swimsuit_env_needs_a_disc_and_a_pack(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "private").mkdir()
            with patch.dict(os.environ):
                os.environ.pop("RECOMP_COSTUME_PACK", None)
                with patch("run_game.ROOT", root), patch("run_game.doaxbv_disc", return_value=Path("xbv.iso")), \
                        patch("run_game.suit_pack", return_value=None):
                    self.assertEqual(swimsuit_env(), {})
                with patch("run_game.ROOT", root), patch("run_game.doaxbv_disc", return_value=None), \
                        patch("run_game.suit_pack") as unpack:
                    self.assertEqual(swimsuit_env(), {})
                    unpack.assert_not_called()
                with patch("run_game.ROOT", root), patch("run_game.doaxbv_disc", return_value=Path("xbv.iso")), \
                        patch("run_game.suit_pack", side_effect=lambda name="pack": Path(name)):
                    expected = {"RECOMP_DOAXBV_DISC": "xbv.iso", "RECOMP_COSTUME_PACK": "pack",
                                "RECOMP_DOAXBV_ACCESSORIES": "doaxbv-accessories.pack"}
                    self.assertEqual(swimsuit_env(), expected)
                    (root / "private/launcher.json").write_text(json.dumps({"swimsuit_start_favorite": True}))
                    self.assertEqual(swimsuit_env(), {**expected, "RECOMP_COSTUME_START_FAVORITE": "1"})
                    (root / "private/launcher.json").unlink()
                    doax2 = root / "private/doax2-suits.pack"
                    doax2.touch()
                    self.assertEqual(swimsuit_env(), {**expected, "RECOMP_DOAX2_PACK": str(doax2)})
                    accessories = root / "private/doax2-accessories.pack"
                    accessories.touch()
                    self.assertEqual(swimsuit_env()["RECOMP_DOAX2_ACCESSORIES"], str(accessories))
                with patch("run_game.ROOT", root), patch("run_game.doaxbv_disc", return_value=None):
                    self.assertEqual(swimsuit_env(), {"RECOMP_DOAX2_PACK": str(doax2),
                                                      "RECOMP_DOAX2_ACCESSORIES": str(accessories)})
                    doax2.unlink()
                    self.assertEqual(swimsuit_env(), {})  # the menu that wears them needs swimsuits
                    accessories.unlink()
                os.environ["RECOMP_COSTUME_PACK"] = "custom.pack"
                with patch("run_game.ROOT", root), patch("run_game.doaxbv_disc", return_value=Path("xbv.iso")), \
                        patch("run_game.suit_pack", return_value=None) as unpack:
                    self.assertEqual(swimsuit_env(), {"RECOMP_DOAXBV_DISC": "xbv.iso", "RECOMP_COSTUME_PACK": "custom.pack"})
                    unpack.assert_called_once_with("doaxbv-accessories.pack")

    def test_swimsuits_are_on_unless_the_launcher_turned_them_off(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "private").mkdir()
            with patch("run_game.ROOT", root):
                self.assertTrue(swimsuits_enabled())
                (root / "private/launcher.json").write_text(json.dumps({"swimsuits": False}))
                self.assertFalse(swimsuits_enabled())
                (root / "private/launcher.json").write_text("{broken")
                self.assertTrue(swimsuits_enabled())

    def test_settings_env_applies_swimsuits_by_override_then_saved_choice(self):
        suits = {"RECOMP_DOAXBV_DISC": "xbv.iso", "RECOMP_COSTUME_PACK": "pack", "RECOMP_DOAX2_PACK": "doax2",
                 "RECOMP_DOAX2_ACCESSORIES": "accessories"}
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "private").mkdir()
            settings = root / "private/launcher.json"
            with patch("run_game.ROOT", root), patch("run_game.swimsuit_env", return_value=suits):
                def applied(saved, swimsuits=None):
                    return "RECOMP_COSTUME_PACK" in settings_env({}, {}, saved, swimsuits)

                # Isolated probes (no saved choices) stay fixed unless --swimsuits asks.
                self.assertFalse(applied(False))
                self.assertTrue(applied(False, True))
                self.assertTrue(applied(True))  # the default is On
                settings.write_text(json.dumps({"swimsuits": False}))
                self.assertFalse(applied(True))
                inherited = {**suits, "RECOMP_COSTUME_START_FAVORITE": "1"}
                for key in inherited:
                    self.assertNotIn(key, settings_env(inherited, {}, True))
                self.assertTrue(applied(True, True))
                settings.write_text(json.dumps({"swimsuits": True}))
                self.assertFalse(applied(True, False))  # --no-swimsuits beats the saved On
                self.assertNotIn("RECOMP_COSTUME_PACK", settings_env(inherited, {}, True, False))
                self.assertNotIn("RECOMP_COSTUME_START_FAVORITE", settings_env(inherited, {}, True))
                self.assertEqual(settings_env({"X": "1"}, {}, True, True), {"X": "1", **suits})
                self.assertEqual(
                    settings_env({"RECOMP_COSTUME_PACK": "custom.pack"}, {}, True, True),
                    {**suits, "RECOMP_COSTUME_PACK": "custom.pack"},
                )
                self.assertEqual(
                    settings_env({"RECOMP_DOAXBV_DISC": "custom.iso"}, {}, True, True),
                    {**suits, "RECOMP_DOAXBV_DISC": "custom.iso"},
                )

    def test_settings_env_turns_added_costumes_and_christie_off(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "private").mkdir()
            with patch("run_game.ROOT", root), patch("run_game.swimsuit_env", return_value={}):
                self.assertEqual(settings_env({}, {}, True), {})
                for key, name in (("addedCostumes", "RECOMP_ADDED_COSTUMES"), ("christie", "RECOMP_CHRISTIE")):
                    (root / "private/launcher.json").write_text(json.dumps({key: False}))
                    self.assertEqual(settings_env({}, {}, True), {name: "0"})
                    self.assertEqual(settings_env({}, {}, False), {})  # bounded probes stay fixed

    def test_settings_env_earns_added_costumes_only_when_on(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "private").mkdir()
            with patch("run_game.ROOT", root), patch("run_game.swimsuit_env", return_value={}):
                for value, expected in ((True, {"RECOMP_EARN_ADDED_COSTUMES": "1"}), (False, {}), ("yes", {})):
                    (root / "private/launcher.json").write_text(json.dumps({"earnAddedCostumes": value}))
                    self.assertEqual(settings_env({}, {}, True), expected)
                    self.assertEqual(settings_env({"RECOMP_EARN_ADDED_COSTUMES": "1"}, {}, True), expected)
                    self.assertEqual(settings_env({}, {}, False), {})  # bounded probes stay fixed

    def test_run_forwards_swimsuits_to_every_runner_start(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "private/program").mkdir(parents=True)
            selected = root / "private/import/game.input"
            selected.parent.mkdir()
            selected.write_bytes(b"synthetic input")
            receipt = dict(recipe=dict(xbe_sha256="hash"), manifest_sha256="hash", ebp_count=0, runner_sha256="hash")
            (root / "private/program/receipt.json").write_text(json.dumps(receipt))
            (root / "private/launcher.json").write_text(json.dumps({"swimsuits": False}))
            envs = []

            def start(command, **kwargs):
                envs.append(kwargs["env"])
                return runner(0)

            with patch("run_game.ROOT", root), patch("run_game.selected_xbe", return_value=selected), \
                    patch("run_game.program_manifest", return_value=("hash", 0)), \
                    patch("run_game.sha256", return_value="hash"), \
                    patch("run_game.swimsuit_env", return_value={"RECOMP_COSTUME_PACK": "pack"}), \
                    patch("run_game.subprocess.Popen", side_effect=start), \
                    patch.dict(os.environ):
                for key in ("RECOMP_DOAXBV_DISC", "RECOMP_COSTUME_PACK", "RECOMP_COSTUME_START_FAVORITE"):
                    os.environ.pop(key, None)
                for options, expected in (({"saved": True}, None), ({"saved": True, "swimsuits": True}, "pack"),
                                          ({"swimsuits": True}, "pack"), ({"swimsuits": False}, None), ({}, None)):
                    envs.clear()
                    self.assertEqual(run(None, **options), 0)
                    self.assertEqual(envs[0].get("RECOMP_COSTUME_PACK"), expected, options)

    def test_command_line_offers_swimsuits_and_no_swimsuits(self):
        result = subprocess.run([sys.executable, str(Path(__file__).with_name("run_game.py")), "--help"],
                                capture_output=True, text=True, timeout=60)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("--swimsuits", result.stdout)
        self.assertIn("--no-swimsuits", result.stdout)

    def test_runner_path_follows_the_build_generator(self):
        root = Path("/checkout")
        expected = ("build/recomp-program-mingw/recomp_program_runner.exe" if os.name == "nt"
            else "build/recomp-program/recomp_program_runner")
        self.assertEqual(runner_path(root), root / expected)
        vulkan = ("build/recomp-program-mingw/recomp_program_runner_vulkan.exe" if os.name == "nt"
            else "build/recomp-program/recomp_program_runner")
        self.assertEqual(runner_path(root, vulkan=True), root / vulkan)

    def test_rejects_invalid_start_polls_before_reading_inputs(self):
        for polls in ([0], [-1], [2**64], [1, 2, 3, 4, 5]):
            with self.assertRaisesRegex(ValueError, "Start polls"):
                run(1, polls)

    def test_rejects_invalid_msaa_before_reading_inputs(self):
        for samples in (0, -1, 3, 16, 32, 64):
            with self.assertRaisesRegex(ValueError, "MSAA"):
                run(1, msaa=samples)

    def test_rejects_invalid_resolution_before_reading_inputs(self):
        for height in (0, -1, 481, 4320):
            with self.assertRaisesRegex(ValueError, "Resolution"):
                run(1, resolution=height)

    def test_rejects_invalid_fps_before_reading_inputs(self):
        for rate in (0, 30, 90, 144, 300):
            with self.assertRaisesRegex(ValueError, "FPS"):
                run(1, fps=rate)

    def test_rejects_invalid_button_polls_before_reading_inputs(self):
        for polls in ([(0, 8)], [(-1, 8)], [(2**64, 8)], [(1, 0)], [(1, 256)],
                      [(1, -1)], [(1, 8)] * 1025):
            with self.assertRaisesRegex(ValueError, "Button polls"):
                run(1, buttons_polls=polls)

    def test_rejects_invalid_analog_polls_before_reading_inputs(self):
        for polls in ([(0, 3)], [(-1, 3)], [(2**64, 3)], [(1, -1)], [(1, 8)],
                      [(1, 3)] * 1025):
            with self.assertRaisesRegex(ValueError, "Analog polls"):
                run(1, analog_polls=polls)

    def test_rejects_invalid_analog_repeats_probes_and_doa1u_milestones_before_reading_inputs(self):
        for repeat in ((0, 1, 5, 0), (1, 0, 5, 0), (6, 1, 5, 0), (1, 1, 2**64, 0), (1, 1, 5, 8), (1, 1, 5, -1)):
            with self.assertRaisesRegex(ValueError, "Analog repeats"):
                run(1, analog_repeats=[repeat])
        with self.assertRaisesRegex(ValueError, "Analog repeats"):
            run(1, analog_repeats=[(1, 1, 5, 0)] * 9)
        for probe in (0, 9):
            with self.assertRaisesRegex(ValueError, "Probe"):
                run(1, isolated=True, probe=probe)
        for extra in (dict(stop_milestone="menu"), dict(input_from_menu=True)):
            with self.assertRaisesRegex(ValueError, "Dead or Alive 2 Ultimate"):
                run(1, game="doa1u", **extra)

    def test_links_files_and_keeps_source_saves_out(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            source, disc = root / "source", root / "play"
            (source / "nested").mkdir(parents=True)
            (source / "nested/payload.txt").write_text("synthetic content")
            (source / ".recomp-storage").mkdir()
            (source / ".recomp-storage/save.txt").write_text("source save")
            prepare_disc(source, disc)
            self.assertTrue((source / "nested/payload.txt").samefile(disc / "nested/payload.txt"))
            self.assertFalse((disc / ".recomp-storage").exists())
            (disc / "local-save.txt").write_text("play save")
            prepare_disc(source, disc)
            self.assertEqual((disc / "local-save.txt").read_text(), "play save")

    def test_interrupted_staging_is_rebuilt(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            source, disc = root / "source", root / "play"
            source.mkdir()
            (source / "payload.txt").write_text("synthetic content")
            (root / "play.tmp").mkdir()
            (root / "play.tmp/partial.txt").write_text("half copied")
            prepare_disc(source, disc)
            self.assertFalse((root / "play.tmp").exists())
            self.assertEqual(sorted(path.name for path in disc.iterdir()), ["payload.txt"])

    def test_copies_the_disc_when_the_drive_has_no_hardlinks(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            source, disc = root / "source", root / "play"
            source.mkdir()
            (source / "payload.txt").write_text("synthetic content")
            error = OSError(1, "Incorrect function")
            with patch("run_game.os.link", side_effect=error):
                prepare_disc(source, disc)
            self.assertFalse((root / "play.tmp").exists())
            self.assertEqual((disc / "payload.txt").read_text(), "synthetic content")
            self.assertFalse((source / "payload.txt").samefile(disc / "payload.txt"))

    def test_seeds_hdd_cache_with_copies_and_replaces_partial_archives(self):
        with tempfile.TemporaryDirectory() as folder:
            disc = Path(folder)
            # Real extracted discs use an uppercase folder; Linux must still find it.
            (disc / "DOA2").mkdir()
            for name in ("voice.afs", "datahdd.afs", "datahdd2.afs"):
                (disc / "DOA2" / name).write_bytes(name.encode() * 3)
            cache = disc / ".recomp-storage/partition5"
            cache.mkdir(parents=True)
            (cache / "datahdd.afs").write_bytes(b"partial")
            (cache / "voice.afs").write_bytes(b"x" * len(b"voice.afs" * 3))
            seed_hdd_cache(disc)
            self.assertEqual((cache / "datahdd.afs").read_bytes(), b"datahdd.afs" * 3)
            self.assertEqual((cache / "datahdd2.afs").read_bytes(), b"datahdd2.afs" * 3)
            # A complete-size archive is the game's own install; it is kept.
            self.assertEqual((cache / "voice.afs").read_bytes(), b"x" * 27)
            self.assertFalse((cache / "datahdd2.afs").samefile(disc / "DOA2/datahdd2.afs"))
            self.assertEqual(list(cache.glob("*.tmp")), [])

    def test_rejects_a_stale_runner_before_preparing_disc(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "private/program").mkdir(parents=True)
            selected = root / "private/synthetic.input"
            selected.write_bytes(b"synthetic input")
            runner = runner_path(root)
            runner.parent.mkdir(parents=True)
            runner.write_bytes(b"stale runner")
            receipt = dict(recipe=dict(xbe_sha256="input-hash"),
                           manifest_sha256="program-hash", ebp_count=0,
                           runner_sha256="expected-runner-hash")
            (root / "private/program/receipt.json").write_text(json.dumps(receipt))
            with patch("run_game.ROOT", root), patch("run_game.selected_xbe", return_value=selected), \
                    patch("run_game.program_manifest", return_value=("program-hash", 0)), \
                    patch("run_game.sha256", side_effect=lambda p: "input-hash" if p == selected else "different"), \
                    patch("run_game.prepare_disc") as prepare:
                with self.assertRaisesRegex(ValueError, "Runner differs"):
                    run(1)
                del receipt["runner_sha256"]
                (root / "private/program/receipt.json").write_text(json.dumps(receipt))
                with self.assertRaisesRegex(ValueError, "has no runner"):
                    run(1)
                if os.name == "nt":
                    # A build from before the Vulkan renderer asks for a rebuild.
                    with self.assertRaisesRegex(ValueError, "no Vulkan renderer"):
                        run(1, vulkan=True)
                prepare.assert_not_called()

    def test_an_update_builds_again_before_playing(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            receipt_path = root / "private/program/receipt.json"
            receipt_path.parent.mkdir(parents=True)
            receipt_path.write_text(json.dumps(dict(version="0.5.0")))
            def built(command, cwd):
                receipt_path.write_text(json.dumps(dict(version="0.6.0")))
                return 0

            with patch("run_game.ROOT", root), patch("run_game.on_steamos", return_value=False), \
                    patch("run_game.subprocess.call", side_effect=built) as call:
                rebuild_after_update(receipt_path)  # a source checkout has no VERSION
                (root / "VERSION").write_text("0.5.0\n")
                rebuild_after_update(receipt_path)
                call.assert_not_called()
                (root / "VERSION").write_text("0.6.0\n")
                rebuild_after_update(receipt_path)
                # --update pins Capstone and checks the validated program, as an ISO build does.
                self.assertEqual(call.call_args.args[0][-2:], [str(root / "tools/build_game.py"), "--update"])
                rebuild_after_update(receipt_path)  # the receipt now names 0.6.0: one rebuild only
                self.assertEqual(call.call_count, 1)
                receipt_path.write_text(json.dumps(dict(version="0.5.0")))
                call.side_effect = None
                call.return_value = 1
                with self.assertRaisesRegex(ValueError, "update to 0.6.0 failed"):
                    rebuild_after_update(receipt_path)
                call.return_value = 0  # built the other game only
                with self.assertRaisesRegex(ValueError, "did not build in the update to 0.6.0"):
                    rebuild_after_update(receipt_path)
                # SteamOS has no compiler: its container script builds.
                with patch("run_game.on_steamos", return_value=True), self.assertRaises(ValueError):
                    rebuild_after_update(receipt_path)
                self.assertEqual(call.call_args.args[0], [str(root / "build_steamdeck.sh"), "--update"])

    def test_sync_pending_doa3_costumes_imports_from_remembered_disc_once(self):
        from test_optional_discs import fake_doa3_costume_import, make_doa3_iso
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "tools").mkdir(parents=True)
            (root / "tools" / "import_doa3_costumes.py").write_text("# stub\n", encoding="utf-8")
            disc = root / "private" / "play-disc"
            (disc / "DOA2").mkdir(parents=True)
            (disc / "DOA2" / "datahdd2.afs").write_bytes(b"AFS\0")
            doa3 = root / "doa3.iso"
            make_doa3_iso(doa3)
            (root / "private" / "launcher.json").write_text(
                json.dumps({"doa3_source": str(doa3)}) + "\n", encoding="utf-8"
            )

            with patch("run_game.ROOT", root), \
                    patch("run_game.subprocess.call", side_effect=fake_doa3_costume_import) as call:
                sync_pending_doa3_costumes(disc)
                self.assertEqual(call.call_count, 1)
                self.assertEqual(call.call_args.args[0][1:], [
                    str(root / "tools" / "import_doa3_costumes.py"),
                    "--doa3", str(doa3.resolve()),
                    "--disc", str(disc),
                    "--out", str(root / "mods"),
                ])
                # Second launch skips once receipt and files exist.
                sync_pending_doa3_costumes(disc)
                self.assertEqual(call.call_count, 1)

    def test_sync_pending_doa3_costumes_leaves_a_failed_queued_disc_alone(self):
        import optional_discs
        from test_optional_discs import make_doa3_iso
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "tools").mkdir(parents=True)
            (root / "tools" / "import_doa3_costumes.py").write_text("# stub\n", encoding="utf-8")
            disc = root / "private" / "play-disc"
            (disc / "DOA2").mkdir(parents=True)
            (disc / "DOA2" / "datahdd2.afs").write_bytes(b"AFS\0")
            doa3 = root / "doa3.iso"
            make_doa3_iso(doa3)
            optional_discs.queue_extras(root, doa3)
            with patch("run_game.ROOT", root), patch("run_game.subprocess.call", return_value=1) as call:
                optional_discs.import_queued_extras(root, call)
                self.assertEqual(call.call_count, 1)
                for _start in range(2):
                    sync_pending_doa3_costumes(disc)
                self.assertEqual(call.call_count, 1)
                # Choosing a disc again, here from the Jukebox, brings the import back.
                optional_discs.retry_doa3_costumes(root)
                sync_pending_doa3_costumes(disc)
                self.assertEqual(call.call_count, 2)

    def test_sync_pending_doa4_extras_imports_from_remembered_disc_once(self):
        from optional_discs import _christie_identity
        from test_optional_discs import fake_doa4_costume_import, make_doa3_iso, make_doa4_iso
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "tools").mkdir(parents=True)
            (root / "tools" / "import_doa4_costumes.py").write_text("# stub\n", encoding="utf-8")
            (root / "tools" / "import_christie.py").write_text("# stub\n", encoding="utf-8")
            disc = root / "private" / "play-disc"
            (disc / "DOA2").mkdir(parents=True)
            (disc / "DOA2" / "datahdd2.afs").write_bytes(b"AFS\0")
            christie = root / "private" / "christie"
            christie.mkdir(parents=True)
            for name in ("christie.bin", "voice.afs", "cos00.cat", "cos00.xpr"):
                (christie / name).write_bytes(b"data")
            doa3 = root / "doa3.iso"
            doa4 = root / "doa4.iso"
            make_doa3_iso(doa3)
            make_doa4_iso(doa4)
            (root / "private" / "launcher.json").write_text(
                json.dumps({"doa3_source": str(doa3), "doa4_source": str(doa4)}) + "\n",
                encoding="utf-8",
            )

            def fake_call(cmd):
                if Path(cmd[1]).name == "import_christie.py":
                    (christie / "edges.bin").write_bytes(b"edges")
                    return 0
                return fake_doa4_costume_import(cmd)

            with patch("run_game.ROOT", root), \
                    patch("game_process.game_running", return_value=False), \
                    patch("optional_discs._doa3_supports_christie", return_value=True), \
                    patch("run_game.subprocess.call", side_effect=fake_call) as call:
                sync_pending_doa4_extras(disc)
                self.assertEqual(call.call_count, 2)
                self.assertEqual([c.args[0][1:] for c in call.call_args_list], [
                    [str(root / "tools" / "import_doa4_costumes.py"), str(doa4.resolve()),
                     "--disc", str(disc), "--christie-dir", str(christie), "--out", str(root / "mods")],
                    [str(root / "tools" / "import_christie.py"), str(doa3.resolve()),
                     "--doa4", str(doa4.resolve()), "--disc", str(disc),
                     "--replacing", _christie_identity(root)],
                ])
                # Second launch skips once both DOA4 costume receipt and edges.bin exist.
                sync_pending_doa4_extras(disc)
                self.assertEqual(call.call_count, 2)

            # A running sibling instance prevents writing mods/ or private/christie/.
            (christie / "edges.bin").unlink()
            with patch("run_game.ROOT", root), \
                    patch("game_process.game_running", return_value=True), \
                    patch("run_game.subprocess.call") as call:
                sync_pending_doa4_extras(disc)
                call.assert_not_called()

            # A process-check OSError skips writes instead of aborting Play.
            with patch("run_game.ROOT", root), \
                    patch("game_process.game_running", side_effect=OSError("enum failed")), \
                    patch("run_game.subprocess.call") as call:
                sync_pending_doa4_extras(disc)
                call.assert_not_called()

    def test_a_failed_doa4_import_is_not_repeated_at_each_start(self):
        import optional_discs
        from test_optional_discs import make_doa3_iso, make_doa4_iso
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder).resolve()
            (root / "tools").mkdir()
            for name in ("import_doa3_costumes.py", "import_doa4_costumes.py", "import_christie.py"):
                (root / "tools" / name).write_text("# stub\n", encoding="utf-8")
            disc, christie = root / "private/play-disc", root / "private/christie"
            (disc / "DOA2").mkdir(parents=True)
            (disc / "DOA2.xbe").write_bytes(b"XBEH")
            (disc / "DOA2/datahdd2.afs").write_bytes(b"AFS\0")
            christie.mkdir()
            for name in ("christie.bin", "voice.afs", "cos00.xpr"):
                (christie / name).write_bytes(b"data")
            doa3, doa4, other = (root / name for name in ("doa3.iso", "doa4.iso", "other.iso"))
            make_doa3_iso(doa3)
            make_doa4_iso(doa4)
            make_doa4_iso(other)

            def save(source):
                (root / "private/launcher.json").write_text(
                    json.dumps({"doa3_source": str(doa3), "doa4_source": str(source)}), encoding="utf-8")

            codes = {}

            def start():
                """The importers one start runs, and what it prints."""
                with patch("run_game.subprocess.call",
                           side_effect=lambda cmd: codes[Path(cmd[1]).stem]) as call, \
                        contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()) as err:
                    sync_pending_doa4_extras(disc)
                return [Path(c.args[0][1]).stem for c in call.call_args_list], err.getvalue()

            both = ["import_doa4_costumes", "import_christie"]
            save(doa4)
            with patch("run_game.ROOT", root), patch("game_process.game_running", return_value=False), \
                    patch("optional_discs.time.sleep"), \
                    patch("optional_discs._doa3_supports_christie", return_value=True):
                # A refusal, a cancel and a newer Christie import (0, without her slope throws) stay pending.
                for costumes, slopes in ((optional_discs.RUNNING_EXIT, 0), (-15, optional_discs.RUNNING_EXIT),
                                         (0xC000013A, -2)):
                    codes.update(import_doa4_costumes=costumes, import_christie=slopes)
                    self.assertEqual(start()[0], both)

                codes.update(import_doa4_costumes=1, import_christie=0)
                self.assertEqual(start()[0], both)
                ran, err = start()
                self.assertEqual(ran, ["import_christie"])  # tracked apart from the costumes
                self.assertEqual(err.count("To try again, choose your DOA4 disc"), 1)
                codes.update(import_christie=1)
                start()
                self.assertEqual(start()[0], [])

                # Another disc has not failed, and choosing one again clears both, even the same one.
                save(other)
                self.assertEqual(start()[0], both)
                self.assertEqual(start()[0], [])
                optional_discs.import_costumes(root, other, run=MagicMock(return_value=1), output=io.StringIO())
                self.assertEqual(start()[0], ["import_christie"])
                optional_discs.import_costumes(root, doa3, run=MagicMock(return_value=1), output=io.StringIO())
                self.assertEqual(start()[0], ["import_christie"])

                # So does a success.
                optional_discs._note_doa4_import(root, "costumes", other, 0)
                self.assertEqual(start()[0], ["import_doa4_costumes"])

    def test_sync_pending_doax2_swimsuits_refreshes_outdated_pack(self):
        import optional_discs
        from test_optional_discs import make_doax2_pack, make_xdvdfs
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "tools").mkdir(parents=True)
            (root / "tools" / "import_doax2_swimsuits.py").write_text("# stub\n", encoding="utf-8")
            pack = root / optional_discs.DOAX2_PACK
            pack.parent.mkdir(parents=True, exist_ok=True)
            pack.write_bytes(make_doax2_pack(girls=5))  # older 5-girl pack

            # Without a remembered disc, warn and keep the older pack intact.
            with patch("run_game.ROOT", root), patch("run_game.subprocess.call") as call, \
                    contextlib.redirect_stderr(io.StringIO()) as err:
                sync_pending_doax2_swimsuits()
            call.assert_not_called()
            self.assertIn("older import", err.getvalue())

            # With a remembered disc, a terminal failure is not retried on every boot,
            # while retryable exits stay pending and an explicit retry clears the failure.
            disc = root / "xtreme2.iso"
            make_xdvdfs(disc, {name: b"AFS\0" for name in ("chr.afs", "werone.afs", "wertwo.afs")})
            optional_discs.remember_discs(root, {"doax2": disc})

            with patch("run_game.ROOT", root), patch("game_process.game_running", return_value=False), \
                    patch("optional_discs.time.sleep"), \
                    contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                with patch("run_game.subprocess.call", return_value=optional_discs.RUNNING_EXIT) as call:
                    sync_pending_doax2_swimsuits()
                    sync_pending_doax2_swimsuits()
                self.assertEqual(call.call_count, 2)

                with patch("run_game.subprocess.call", return_value=1) as call:
                    sync_pending_doax2_swimsuits()
                    sync_pending_doax2_swimsuits()
                self.assertEqual(call.call_count, 1)

                # A failure from a version that made another pack does not hold this one's import back.
                failed = root / optional_discs.FAILED_DOAX2_SWIMSUITS
                for older in (f"{disc.resolve()}\n", f"{disc.resolve()}\npack version 2\n"):
                    failed.write_text(older, encoding="utf-8")
                    with patch("run_game.subprocess.call", return_value=1) as call:
                        sync_pending_doax2_swimsuits()
                        sync_pending_doax2_swimsuits()
                    self.assertEqual(call.call_count, 1)

                optional_discs.retry_doax2_swimsuits(root)

                def fake_import(cmd):
                    self.assertEqual(Path(cmd[1]).name, "import_doax2_swimsuits.py")
                    pack.write_bytes(make_doax2_pack(girls=7))
                    (root / optional_discs.DOAX2_ACCESSORY_PACK).write_bytes(make_doax2_pack(girls=7))
                    return 0

                with patch("run_game.subprocess.call", side_effect=fake_import) as call:
                    sync_pending_doax2_swimsuits()
                    sync_pending_doax2_swimsuits()
                self.assertEqual(call.call_count, 1)

    @contextlib.contextmanager
    def play_root(self):
        """A built game whose runner is a double; yields (root, lock attempts, patched Popen)."""
        import game_process

        real_lock = game_process.christie_install_lock
        attempts = queue.Queue()

        def signalled_lock(root):
            attempts.put(threading.current_thread().name)
            return real_lock(root)

        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "private/program").mkdir(parents=True)
            selected = root / "private/import/game.input"
            selected.parent.mkdir()
            selected.write_bytes(b"synthetic input")
            receipt = dict(recipe=dict(xbe_sha256="hash"), manifest_sha256="hash",
                           ebp_count=0, runner_sha256="hash")
            (root / "private/program/receipt.json").write_text(json.dumps(receipt))
            with patch("run_game.ROOT", root), patch("run_game.selected_xbe", return_value=selected), \
                    patch("run_game.program_manifest", return_value=("hash", 0)), \
                    patch("run_game.sha256", return_value="hash"), \
                    patch("game_process.christie_install_lock", signalled_lock), \
                    patch("run_game.subprocess.Popen", side_effect=lambda *_a, **_k: runner(0)) as popen:
                yield root, attempts, popen

    def test_play_checks_for_an_update_without_waiting_for_the_answer(self):
        import update
        asked, answer = threading.Event(), threading.Event()

        def newer(version, timeout):
            self.assertEqual(version, "0.9.2")
            self.assertLessEqual(timeout, 5)
            asked.set()
            answer.wait(30)
            return {"tag_name": "v0.9.3", "assets": [{"name": f"DOA2U-0.9.3{update.SUFFIX}.zip"}]}

        with self.play_root() as (root, _, popen), patch("update.newer", newer), patch.dict(os.environ):
            os.environ.pop("RECOMP_UPDATE_CHECK", None)
            (root / "VERSION").write_text("0.9.2\n")
            receipt = root / "private/program/receipt.json"
            receipt.write_text(json.dumps(dict(json.loads(receipt.read_text()), version="0.9.2")))
            stale = root / "private/update-notice.txt"
            stale.write_text("v0.9.1")  # a stale one from an older build
            before = set(threading.enumerate())
            try:
                self.assertEqual(run(None), 0)  # the game starts and ends with the answer still out
                self.assertTrue(asked.wait(30))
                env = popen.call_args.kwargs["env"]
                notice = Path(env["RECOMP_UPDATE_NOTICE"])
                self.assertEqual(env["RECOMP_VERSION"], "0.9.2")
                self.assertEqual(notice.parent, root / "private")
                self.assertNotEqual(notice, stale)
                self.assertFalse(notice.exists())
            finally:
                answer.set()
                checks = set(threading.enumerate()) - before
                for thread in checks:
                    thread.join(30)
            self.assertTrue(all(thread.daemon for thread in checks))
            self.assertEqual(notice.read_text(), "v0.9.3")
            self.assertFalse(notice.with_suffix(".tmp").exists())

    def test_concurrent_update_checks_use_distinct_notice_and_temp_paths(self):
        import update
        first_started, release_first = threading.Event(), threading.Event()
        calls = 0
        lock = threading.Lock()

        def newer(version, timeout):
            nonlocal calls
            with lock:
                calls += 1
                mine = calls
            if mine == 1:
                first_started.set()
                release_first.wait(30)
                tag = "v0.9.3"
            else:
                tag = "v0.9.4"
            return {"tag_name": tag, "assets": [{"name": f"DOA2U-{tag[1:]}{update.SUFFIX}.zip"}]}

        with tempfile.TemporaryDirectory() as folder, patch("run_game.ROOT", Path(folder)), \
                patch("update.newer", newer):
            root = Path(folder)
            (root / "private").mkdir()
            (root / "VERSION").write_text("0.9.2\n")
            env1, env2 = {}, {}
            t1 = start_update_check(env1)
            try:
                self.assertTrue(first_started.wait(30))
                t2 = start_update_check(env2)
                t2.join(30)
                notice1 = Path(env1["RECOMP_UPDATE_NOTICE"])
                notice2 = Path(env2["RECOMP_UPDATE_NOTICE"])
                self.assertNotEqual(notice1, notice2)
                self.assertNotEqual(notice1.with_suffix(".tmp"), notice2.with_suffix(".tmp"))
                self.assertEqual(notice2.read_text(), "v0.9.4")
                self.assertFalse(notice1.exists())
                # Starting another session does not delete an already-published notice.
                env3 = {}
                with patch("update.newer", return_value=None):
                    t3 = start_update_check(env3)
                    t3.join(30)
                self.assertEqual(notice2.read_text(), "v0.9.4")
            finally:
                release_first.set()
                t1.join(30)
            self.assertEqual(notice1.read_text(), "v0.9.3")
            self.assertEqual(notice2.read_text(), "v0.9.4")
            self.assertEqual(list((root / "private").glob("update-notice*.tmp")), [])

    def test_update_check_is_silent_offline_and_can_be_turned_off(self):
        with tempfile.TemporaryDirectory() as folder, patch("run_game.ROOT", Path(folder)):
            root = Path(folder)
            (root / "private").mkdir()
            saved = root / "private/launcher.json"
            with patch("update.newer", side_effect=OSError("offline")) as newer:
                self.assertIsNone(start_update_check({}))  # a source checkout has no VERSION
                (root / "VERSION").write_text("0.9.2")
                off = {"RECOMP_UPDATE_CHECK": "0"}
                self.assertIsNone(start_update_check(off))
                self.assertEqual(off, {"RECOMP_UPDATE_CHECK": "0"})
                saved.write_text('{"checkUpdates": false}')
                self.assertIsNone(start_update_check({}))
                newer.assert_not_called()
                saved.write_text('{"checkUpdates": true}')
                errors = io.StringIO()
                with contextlib.redirect_stderr(errors), contextlib.redirect_stdout(errors):
                    start_update_check({}).join(30)
                newer.assert_called_once()
                self.assertEqual(errors.getvalue(), "")
            for release in (None, {"tag_name": "v1.0", "assets": []}):  # current, or no ZIP for this platform
                with patch("update.newer", return_value=release):
                    env = {}
                    start_update_check(env).join(30)
                    self.assertFalse(Path(env["RECOMP_UPDATE_NOTICE"]).exists())
            self.assertEqual(list((root / "private").glob("update-notice*")), [])

    def test_run_waits_for_christie_install_lock_before_spawning_runner(self):
        from game_process import christie_install_lock

        with self.play_root() as (root, attempts, popen):
            spawned = threading.Event()
            popen.side_effect = lambda *_a, **_k: spawned.set() or runner(0)
            done = []
            launcher = threading.Thread(target=lambda: done.append(run(1, isolated=True)))
            with christie_install_lock(root):  # the unpatched lock, held as import_christie.py does
                launcher.start()
                try:
                    attempts.get(timeout=10)
                except queue.Empty:
                    self.fail("run() never tried to take the install lock")
                self.assertFalse(spawned.wait(timeout=0.5), "the runner started under a held install lock")
            launcher.join(timeout=15)
            self.assertEqual(done, [0])
            self.assertTrue(spawned.is_set())

    def test_run_starts_without_an_install_lock_it_cannot_take(self):
        @contextlib.contextmanager
        def unavailable(_root):
            raise PermissionError("read-only folder")
            yield

        def play(importing):
            with self.play_root() as (_root, _attempts, popen), \
                    patch("game_process.christie_install_lock", unavailable), \
                    patch("game_process.import_running", return_value=importing), \
                    patch("run_game.time.sleep") as sleep, \
                    patch("optional_discs.import_queued_extras") as queued, \
                    patch("run_game.sync_pending_doa3_costumes") as doa3, \
                    patch("run_game.sync_pending_doa4_extras") as doa4, \
                    contextlib.redirect_stderr(io.StringIO()) as err:
                try:
                    self.assertEqual(run(1), 0)
                finally:
                    self.assertEqual(popen.call_count, 0 if importing else 1)
                    queued.assert_not_called()  # nothing is published without the lock, and the queue stays
                    doa3.assert_not_called()
                    doa4.assert_not_called()
                    self.assertLessEqual(sum(call.args[0] for call in sleep.call_args_list), 5)
            return err.getvalue()

        self.assertIn("Import lock skipped: read-only folder", play(importing=False))
        with self.assertRaisesRegex(ValueError, "disc import or build is still running.*try again"):
            play(importing=True)

        # Only the lock may fail quietly: a runner that cannot start still stops Play.
        with self.play_root() as (root, _attempts, popen), contextlib.redirect_stderr(io.StringIO()) as err:
            popen.side_effect = PermissionError("runner blocked")
            with self.assertRaisesRegex(PermissionError, "runner blocked"):
                run(1, isolated=True)
            popen.side_effect = lambda *_a, **_k: runner(0)
            self.assertEqual(run(1, isolated=True), 0)  # the failed start released the lock
        self.assertEqual(err.getvalue(), "")

    def test_run_retries_a_lock_an_antivirus_holds_for_a_moment(self):
        from game_process import christie_install_lock

        failures, held, events = [PermissionError("scanning")] * 3, [], []

        @contextlib.contextmanager
        def scanned(root):
            if failures:
                raise failures.pop()
            with christie_install_lock(root):
                held.append(True)
                try:
                    yield
                finally:
                    held.pop()

        with self.play_root() as (_root, _attempts, popen), \
                patch("game_process.christie_install_lock", scanned), patch("run_game.time.sleep"), \
                patch("optional_discs.import_queued_extras",
                      side_effect=lambda _root: events.append(("queued", bool(held)))), \
                patch("run_game.sync_pending_doa3_costumes"), \
                patch("run_game.sync_pending_doa4_extras", side_effect=lambda _disc: events.append(("import", bool(held)))), \
                contextlib.redirect_stderr(io.StringIO()) as err:
            popen.side_effect = lambda *_a, **_k: events.append(("spawn", bool(held))) or runner(0)
            self.assertEqual(run(1), 0)
        # The imports take the lock themselves, so Play must not hold it around them.
        self.assertEqual(events, [("queued", False), ("import", False), ("spawn", True)])
        self.assertEqual(err.getvalue(), "")

    def test_overlapping_play_waits_for_the_first_ones_costumes(self):
        from test_optional_discs import fake_doa4_costume_import, make_doa4_iso

        with self.play_root() as (root, _attempts, popen):
            (root / "tools").mkdir()
            (root / "tools/import_doa4_costumes.py").write_text("# stub\n", encoding="utf-8")
            disc = root / "private/play-disc"
            (disc / "DOA2").mkdir(parents=True)
            (disc / "DOA2/datahdd2.afs").write_bytes(b"AFS\0")
            (disc / "game.input").write_bytes(b"synthetic input")
            make_doa4_iso(root / "doa4.iso")
            (root / "private/launcher.json").write_text(json.dumps({"doa4_source": str(root / "doa4.iso")}))
            publishing, release = threading.Event(), threading.Event()
            events, codes = [], []

            def publish(cmd):
                events.append("publish")
                publishing.set()
                release.wait(timeout=30)
                events.append("published")
                return fake_doa4_costume_import(cmd)

            popen.side_effect = lambda *_a, **_k: events.append("spawn") or runner(0)
            plays = [threading.Thread(target=lambda: codes.append(run(1)), name=name) for name in ("first", "second")]
            waiting = threading.Event()
            with patch("run_game.subprocess.call", side_effect=publish), \
                    patch("optional_discs.print", lambda *_a, **_k: waiting.set(), create=True):
                try:
                    plays[0].start()
                    self.assertTrue(publishing.wait(timeout=10))
                    waiting.clear()
                    plays[1].start()
                    self.assertTrue(waiting.wait(timeout=10))
                    plays[1].join(timeout=0.5)
                    self.assertEqual(events, ["publish"])
                finally:
                    release.set()
                    for play in plays:
                        if play.ident is not None:
                            play.join(timeout=30)
            self.assertEqual(codes, [0, 0])
            # The second start finds the finished set, so it does not write mods/ again.
            self.assertEqual(events, ["publish", "published", "spawn", "spawn"])

    def test_a_second_start_waits_for_a_queued_import(self):
        import optional_discs
        from test_optional_discs import make_doa3_iso, make_doa4_iso

        with self.play_root() as (root, _attempts, popen):
            # Christie's importer takes the install lock only to write, so that lock alone lets a second start by.
            (root / "tools").mkdir()
            (root / "tools/import_christie.py").write_text("# stub\n", encoding="utf-8")
            (root / "private/play-disc").mkdir()
            (root / "private/play-disc/game.input").write_bytes(b"synthetic input")
            christie = root / "private/christie"
            christie.mkdir()
            for name in ("christie.bin", "voice.afs", "cos00.cat", "cos00.xpr"):
                (christie / name).write_bytes(b"data")
            make_doa3_iso(root / "doa3.iso")
            make_doa4_iso(root / "doa4.iso")
            (root / "private/launcher.json").write_text(json.dumps({"doa3_source": str(root / "doa3.iso")}))
            optional_discs.queue_extras(root, root / "doa4.iso")
            importing, release, waiting = threading.Event(), threading.Event(), threading.Event()
            events, codes, lines = [], [], []

            def convert(_cmd):
                events.append("import")
                importing.set()
                release.wait(timeout=30)
                (christie / "edges.bin").write_bytes(b"edges")
                events.append("imported")
                return 0

            def printed(line, **_kwargs):
                lines.append(line)
                if line.startswith("Waiting for another start"):
                    waiting.set()

            def spawn(*_args, **_kwargs):
                events.append("spawn")
                child = runner(0)

                def play(timeout=None):
                    # A game that runs holds up no other start.
                    with optional_discs.start_lock(root):
                        return 0

                child.wait.side_effect = play
                return child

            popen.side_effect = spawn
            plays = [threading.Thread(target=lambda: codes.append(run(1))) for _ in range(2)]
            with patch("optional_discs._doa3_supports_christie", return_value=True), \
                    patch("optional_discs.import_queued_extras.__defaults__", (convert,)), \
                    patch("optional_discs.print", printed, create=True):
                try:
                    plays[0].start()
                    self.assertTrue(importing.wait(timeout=10))
                    plays[1].start()
                    self.assertTrue(waiting.wait(timeout=10), "the second start did not wait")
                    plays[1].join(timeout=0.5)
                    self.assertEqual(events, ["import"])
                    self.assertEqual(sum(line.startswith("Waiting") for line in lines), 1)
                finally:
                    release.set()
                    for play in plays:
                        if play.ident is not None:
                            play.join(timeout=30)
            self.assertEqual(codes, [0, 0])
            self.assertEqual(events, ["import", "imported", "spawn", "spawn"])
            self.assertFalse((root / optional_discs.QUEUED_EXTRAS).exists())

    def test_launcher_without_a_build_asks_for_the_iso(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            with patch("run_game.ROOT", root):
                with self.assertRaisesRegex(ValueError, "not built yet.*build_game.sh"):
                    open_launcher()
                (root / "private/program").mkdir(parents=True)
                (root / "private/program/receipt.json").write_text("{}")
                with self.assertRaisesRegex(ValueError, "is missing; rebuild"):
                    open_launcher()

    def test_doa1u_run_uses_doa1u_program_and_skips_doa2u_only_flags(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "private/program-doa1u").mkdir(parents=True)
            selected = root / "private/import/Doa1.xbe"
            selected.parent.mkdir()
            selected.write_bytes(b"synthetic doa1")
            (root / "private/dedication.bmp").write_bytes(b"card")
            receipt = dict(recipe=dict(xbe_sha256="hash"), manifest_sha256="hash",
                           ebp_count=0, runner_sha256="hash", vulkan_runner_sha256="hash")
            (root / "private/program-doa1u/receipt.json").write_text(json.dumps(receipt))
            with patch("run_game.ROOT", root), patch("run_game.selected_xbe", return_value=selected) as pick, \
                    patch("run_game.program_manifest", return_value=("hash", 0)), \
                    patch("run_game.sha256", return_value="hash"), \
                    patch("run_game.seed_hdd_cache") as seed, \
                    patch.dict(os.environ), \
                    patch("run_game.subprocess.Popen") as execute:
                os.environ.pop("RECOMP_DEDICATION_CARD", None)
                execute.return_value = runner(0)
                self.assertEqual(run(None, skip_intro=True, unlock_all=False, story_finale=True,
                                     buttons_polls=[(300, 2)], analog_polls=[(400, 1)], game="doa1u"), 0)
                pick.assert_called_once_with("doa1u")
                seed.assert_not_called()
                command = execute.call_args.args[0]
                self.assertEqual(command[0], str(runner_path(root, game="doa1u")))
                self.assertEqual(command[command.index("--disc-root") + 1], str(root / "private/play-disc"))
                for flag in ("--skip-intro", "--no-unlock-all", "--story-finale"):
                    self.assertNotIn(flag, command)
                self.assertIn("--input-buttons-pulse-at", command)
                self.assertIn("--input-analog-pulse-at", command)
                self.assertNotIn("RECOMP_DEDICATION_CARD", execute.call_args.kwargs["env"])

    def test_saved_settings_reads_game_choice(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "private").mkdir()
            with patch("run_game.ROOT", root):
                (root / "private/launcher.json").write_text(json.dumps(dict(game="doa1u")), encoding="utf-8")
                self.assertEqual(saved_settings().get("game"), "doa1u")
                (root / "private/launcher.json").write_text(json.dumps(dict(game="doa2u")), encoding="utf-8")
                self.assertEqual(saved_settings().get("game"), "doa2u")
                (root / "private/launcher.json").write_text(json.dumps(dict(game="invalid")), encoding="utf-8")
                self.assertNotIn("game", saved_settings())

    def test_doa1u_missing_build_or_xbe_fails_plainly(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            disc = root / "private/play-disc"
            disc.mkdir(parents=True)
            (disc / "DOA2.xbe").write_bytes(b"doa2-only")
            (root / "private/target.json").write_text(json.dumps(dict(
                xbe_path="private/play-disc/DOA2.xbe",
                xbe_sha256="doa2-hash",
            )), encoding="utf-8")
            with patch("run_game.ROOT", root), patch("build_game.ROOT", root), \
                    patch("build_game.sha256", return_value="doa2-hash"):
                with self.assertRaisesRegex(ValueError, "Doa1.xbe"):
                    run(None, game="doa1u")
            # When Doa1.xbe exists but DOA1U is not built yet, report DOA1U not built.
            (disc / "Doa1.xbe").write_bytes(b"doa1-game")
            with patch("run_game.ROOT", root), patch("build_game.ROOT", root), \
                    patch("run_game.selected_xbe", return_value=disc / "Doa1.xbe"):
                with self.assertRaisesRegex(ValueError, "Dead or Alive 1 Ultimate is not built yet"):
                    run(None, game="doa1u")

    @unittest.skipUnless(os.name == "nt", "The launchers are Windows executables")
    def test_launcher_doa1u_picker_hides_doa2u_only_and_guards_missing_build_or_xbe(self):
        script = r'''
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms, System.Web.Extensions
$asm = [Reflection.Assembly]::LoadFile($env:RECOMP_LAUNCHER_TEST_EXE)
$game = $asm.GetType('Game')
$game.GetField('Root', [Reflection.BindingFlags]'Public, Static').SetValue($null, $env:RECOMP_LAUNCHER_TEST_ROOT)
$type = $asm.GetType('LauncherForm')
$inst = [Reflection.BindingFlags]'NonPublic, Instance'

# Existing launcher.json without "game" defaults to DOA2U and preserves all DOA2U-only choices.
$saved = @{
    displayMode = 'windowed'
    hitVoices = $false
    hitVoiceVolume = 'loud'
    skipIntro = $true
    unlockAll = $false
    randomCpuCostumes = $true
    cpuDoa1Costumes = $false
    dedicationCard = $false
    freeCamera = $true
    swimsuits = $false
    swimsuit_start_favorite = $true
    textureDump = 'png'
    keyboardPort = 2
}
$ser = New-Object Web.Script.Serialization.JavaScriptSerializer
[IO.File]::WriteAllText((Join-Path $env:RECOMP_LAUNCHER_TEST_ROOT 'private\launcher.json'), $ser.Serialize($saved))

$form = $type.GetConstructor([type[]]@([string])).Invoke(@($null))
$gameRow = $type.GetField('gameRow', $inst).GetValue($form)
if ($gameRow.Index -ne 0) { throw "Expected missing game key to default to DOA2U (0), got $($gameRow.Index)" }

# Switch to DOA1U via ChangeValue on Game -> Title.
$type.GetField('menu', $inst).SetValue($form, 0)
$type.GetField('row', $inst).SetValue($form, 1)
$type.GetField('inPage', $inst).SetValue($form, $true)
$null = $type.GetMethod('ChangeValue', $inst).Invoke($form, @(1))
if ($gameRow.Index -ne 1) { throw 'Failed to select DOA1U' }

# Jukebox page (4) is hidden while DOA1U is selected.
$isPageVisible = $type.GetMethod('IsPageVisible', $inst)
if ($isPageVisible.Invoke($form, @(4))) { throw 'Jukebox page should be hidden for DOA1U' }
if (-not $isPageVisible.Invoke($form, @(3))) { throw 'Gameplay page should stay visible for the keyboard rows' }

# Video keeps Display Mode; Audio hides DOA4 voice rows but keeps chat; Gameplay shows only the keyboard rows.
$rowsProp = $type.GetProperty('Rows', $inst)
$type.GetField('menu', $inst).SetValue($form, 1)
$videoLabels = @($rowsProp.GetValue($form) | ForEach-Object { $_.Label })
if (-not ($videoLabels -contains 'Display Mode')) { throw 'Display Mode should show for DOA1U' }
if (-not ($videoLabels -contains 'Resolution') -or -not ($videoLabels -contains 'Aspect Ratio')) { throw 'Missing Video rows for DOA1U' }

$type.GetField('menu', $inst).SetValue($form, 2)
$audioLabels = @($rowsProp.GetValue($form) | ForEach-Object { $_.Label })
if (($audioLabels -join ',') -ne 'Output,Voice Chat,Text Chat') { throw "Unexpected DOA1U Audio rows: $($audioLabels -join ',')" }

$type.GetField('menu', $inst).SetValue($form, 3)
$gameplayLabels = @($rowsProp.GetValue($form) | ForEach-Object { $_.Label })
if (($gameplayLabels -join ',') -ne 'Keyboard Player,Key Bindings') { throw "Unexpected DOA1U Gameplay rows: $($gameplayLabels -join ',')" }

# Reset Defaults on Video (1) and Audio (2) while DOA1U is selected must NOT alter hidden DOA2U settings.
$resetMethod = $type.GetMethod('ResetCurrentPageDefaults', $inst)
foreach ($p in 1, 2) {
    $type.GetField('menu', $inst).SetValue($form, $p)
    $null = $resetMethod.Invoke($form, $null)
    $null = $resetMethod.Invoke($form, $null)
}

# Saving while DOA1U is selected keeps every DOA2U-only choice intact.
$out = $type.GetMethod('Settings').Invoke($form, $null)
if ($out['game'] -ne 'doa1u') { throw 'Expected game=doa1u' }
if ($out['displayMode'] -ne 'borderless' -or $out['hitVoices'] -ne $false -or $out['hitVoiceVolume'] -ne 'loud' -or
    $out['skipIntro'] -ne $true -or $out['unlockAll'] -ne $false -or $out['randomCpuCostumes'] -ne $true -or
    $out['cpuDoa1Costumes'] -ne $false -or
    $out['dedicationCard'] -ne $false -or $out['freeCamera'] -ne $true -or $out['swimsuits'] -ne $false -or
    $out['swimsuit_start_favorite'] -ne $true -or $out['textureDump'] -ne 'png' -or $out['keyboardPort'] -ne 2) {
    throw 'DOA2U-only setting was overwritten while DOA1U was selected'
}

# Disc without Doa1.xbe: built must be false even if a stale runner exists, and Play refuses plainly.
$playDisc = Join-Path $env:RECOMP_LAUNCHER_TEST_ROOT 'private\play-disc'
New-Item -ItemType Directory -Force -Path $playDisc | Out-Null
[IO.File]::WriteAllBytes((Join-Path $playDisc 'DOA2.xbe'), [byte[]]@(1,2,3))
$binDir = Join-Path $env:RECOMP_LAUNCHER_TEST_ROOT 'build\recomp-program-mingw'
New-Item -ItemType Directory -Force -Path $binDir | Out-Null
[IO.File]::WriteAllBytes((Join-Path $binDir 'recomp_doa1u_runner.exe'), [byte[]]@(1))
$type.GetMethod('RefreshGameState', $inst).Invoke($form, $null) | Out-Null
if ($type.GetField('built', $inst).GetValue($form)) { throw 'Expected built=false when Doa1.xbe is missing' }
if (-not $type.GetField('discMissingDoa1u', $inst).GetValue($form)) { throw 'Expected discMissingDoa1u=true' }
$type.GetMethod('PlayGame', $inst).Invoke($form, $null) | Out-Null
if ($form.Tag -eq 'play') { throw 'PlayGame must not launch when Doa1.xbe is missing' }
$missingXbeNotice = $type.GetField('notice', $inst).GetValue($form)
if ($missingXbeNotice -notmatch 'Doa1\.xbe') { throw "Unexpected missing-xbe notice: $missingXbeNotice" }

# Disc WITH Doa1.xbe, but DOA1U runner missing: built=false, discMissingDoa1u=false, plain not-built notice.
[IO.File]::WriteAllBytes((Join-Path $playDisc 'Doa1.xbe'), [byte[]]@(4,5,6))
Remove-Item (Join-Path $binDir 'recomp_doa1u_runner.exe')
$type.GetMethod('RefreshGameState', $inst).Invoke($form, $null) | Out-Null
if ($type.GetField('built', $inst).GetValue($form)) { throw 'Expected built=false when runner is missing' }
if ($type.GetField('discMissingDoa1u', $inst).GetValue($form)) { throw 'Expected discMissingDoa1u=false when Doa1.xbe exists' }
$type.GetMethod('PlayGame', $inst).Invoke($form, $null) | Out-Null
if ($form.Tag -eq 'play') { throw 'PlayGame must not launch when DOA1U runner is missing' }
$notBuiltNotice = $type.GetField('notice', $inst).GetValue($form)
if ($notBuiltNotice -notmatch 'not built') { throw "Unexpected not-built notice: $notBuiltNotice" }

# A build that skipped DOA1U says so even when a late error line follows the marker.
$lines = $type.GetField('buildLines', $inst).GetValue($form)
foreach ($case in @(@('Built without DOA1 Ultimate', 'late error line'), @('Skipping playable Christie', 'Built without DOA1 Ultimate'))) {
    $done = Start-Process cmd.exe -ArgumentList '/c exit 0' -WindowStyle Hidden -PassThru -Wait
    $lines.Clear(); $case | ForEach-Object { $lines.Add($_) }
    $type.GetField('build', $inst).SetValue($form, $done)
    $null = $type.GetMethod('FinishBuild', $inst).Invoke($form, $null)
    $doneNotice = $type.GetField('notice', $inst).GetValue($form)
    if ($doneNotice -notmatch '^Built without DOA1 Ultimate') { throw "Unexpected build notice: $doneNotice" }
    if (($case[0] -match 'Christie') -ne ($doneNotice -match 'Christie skipped')) { throw "Unexpected Christie notice: $doneNotice" }
}

# Switching back to DOA2U restores Jukebox and all DOA2U rows unchanged.
$type.GetField('menu', $inst).SetValue($form, 0)
$type.GetField('row', $inst).SetValue($form, 1)
$null = $type.GetMethod('ChangeValue', $inst).Invoke($form, @(-1))
if (-not $isPageVisible.Invoke($form, @(4))) { throw 'Jukebox page should return for DOA2U' }
$type.GetField('menu', $inst).SetValue($form, 1)
if (-not ((@($rowsProp.GetValue($form) | ForEach-Object { $_.Label })) -contains 'Display Mode')) { throw 'Display Mode should return for DOA2U' }
if ($type.GetField('displayModeRow', $inst).GetValue($form).Index -ne 1) { throw 'displayModeRow lost the DOA1U reset after a roundtrip' }

# Verify RunnerFor picks both backends for both games.
$runnerFor = $game.GetMethod('RunnerFor', [Reflection.BindingFlags]'Public, Static')
$r1 = [IO.Path]::GetFileName($runnerFor.Invoke($null, @('doa2u', $false)))
$r2 = [IO.Path]::GetFileName($runnerFor.Invoke($null, @('doa2u', $true)))
$r3 = [IO.Path]::GetFileName($runnerFor.Invoke($null, @('doa1u', $false)))
$r4 = [IO.Path]::GetFileName($runnerFor.Invoke($null, @('doa1u', $true)))
"$r1,$r2,$r3,$r4"
'''
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            build_launchers(root)
            (root / "private").mkdir()
            env = dict(os.environ, RECOMP_LAUNCHER_TEST_EXE=str(root / "Launcher.exe"),
                       RECOMP_LAUNCHER_TEST_ROOT=str(root))
            result = subprocess.run(["powershell.exe", "-NoProfile", "-NonInteractive", "-STA",
                                     "-ExecutionPolicy", "Bypass", "-Command", script],
                                    env=env, capture_output=True, text=True, timeout=60)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(
                result.stdout.strip(),
                "recomp_program_runner.exe,recomp_program_runner_vulkan.exe,recomp_doa1u_runner.exe,recomp_doa1u_runner_vulkan.exe",
            )


if __name__ == "__main__":
    unittest.main()
