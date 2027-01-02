# SPDX-License-Identifier: GPL-3.0-or-later
"""Scripted acceptance on stub runners: no game files, no windows."""
import contextlib
import io
import json
import os
from pathlib import Path
import sys
import tempfile
import time
import unittest
from unittest.mock import patch

import run_acceptance
from run_acceptance import SCENARIOS, Scenario, judge, judge_live, main, new_report, render_status

FIGHT = "[milestone] fight_start count=1 swap=2411 mode=Story\n"
STOP = "recomp stop: milestone:fight_start expected=- result=unchecked kernel_calls=9 event=runtime-stop\n"
STORY = Scenario("Story", "fight_start", "Story", 60, ((),))
SESSION = "recomp live: session starts at swap 3000 as player 1\n"
AGREED = "recomp netplay: guest RAM matches the other player's at session start (frame 1)\n"
DESYNC = "recomp netplay: desync at frame 1 (session start, report only): guest RAM hash 1 here, 2 there\n"


def called(*arguments):
    """main()'s exit code, standard output and standard error."""
    out, err = io.StringIO(), io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
        code = main(list(arguments))
    return code, out.getvalue(), err.getvalue()


class JudgeTests(unittest.TestCase):
    def test_passes_only_on_its_milestone_in_its_mode(self):
        self.assertEqual(judge(STORY, 0, FIGHT + STOP), ("pass", "fight_start x1 in Story"))
        self.assertEqual(judge(STORY, 0, FIGHT.replace("Story", "Survival") + STOP)[0], "fail")
        # The player closing the window also exits 0.
        closed = "recomp stop: host-window-closed expected=- result=unchecked\n"
        status, detail = judge(STORY, 0, FIGHT + closed)
        self.assertEqual(status, "fail")
        self.assertIn("host-window-closed", detail)

    def test_a_timeout_names_how_far_the_run_came(self):
        self.assertEqual(judge(STORY, 124, "boot\n"),
                         ("fail", "timed out; last reached nothing past the title screen"))
        self.assertEqual(judge(STORY, 124, "[milestone] menu count=1 swap=900 mode=none\n"),
                         ("fail", "timed out; last reached menu in none"))

    def test_a_crash_is_not_a_timeout(self):
        self.assertEqual(judge(STORY, 3221225477, FIGHT),
                         ("fail", "exit 3221225477 (no stop line); last reached fight_start in Story"))

    def test_survival_must_win_not_retry(self):
        """A lost run goes back to the menu, where the script would start a second one."""
        fights = "".join(f"[milestone] {name} count={count} swap=9 mode={mode}\n" for name, count, mode in (
            ("fight_start", 1, "Survival"), ("round_end", 1, "Survival"), ("fight_start", 2, "Survival")))
        self.assertEqual(judge(SCENARIOS["survival"], 0, fights + STOP), ("pass", "fight_start x2 in Survival"))
        lost = fights.replace("[milestone] fight_start count=2",
                              "[milestone] match_end count=1 swap=9 mode=none\n[milestone] fight_start count=2")
        self.assertEqual(judge(SCENARIOS["survival"], 0, lost + STOP),
                         ("fail", "lost the first match in Survival"))

    def test_synctest_mismatch_is_named(self):
        scenario = SCENARIOS["synctest"]
        log = FIGHT + "recomp synctest: frame 2500 MISMATCH\nrecomp stop: synctest:mismatch expected=-\n"
        self.assertEqual(judge(scenario, 2, log), ("fail", "SyncTest mismatch at frame 2500"))
        name, _, count = scenario.stop.partition(":")
        log = (f"[milestone] {name} count={count} swap=3000 mode=Story\n"
               f"recomp stop: milestone:{name} expected=-\n")
        self.assertEqual(judge(scenario, 0, log)[0], "pass")


class LiveTests(unittest.TestCase):
    match = SESSION + AGREED

    def test_needs_a_match_with_the_former_spectator(self):
        self.assertEqual(judge_live([self.match * 2, self.match, self.match])[0], "pass")
        self.assertEqual(judge_live([self.match, self.match, ""]),
                         ("fail", "timed out; matches fought by each runner: 1, 1, 0"))
        # A match whose first check never came proves nothing.
        self.assertEqual(judge_live([self.match + SESSION, self.match, SESSION])[0], "fail")

    def test_a_fallback_to_lockstep_is_no_desync_but_is_reported(self):
        ended = "recomp live: session ends (rollback:{}); the game's own Live code continues\n"
        self.assertEqual(judge_live([self.match * 2, self.match + ended.format("unrestorable"),
                                     self.match + ended.format("peer-ended")]),
                         ("pass", "2 matches, every runner fought, no desync;"
                                  " rollback ended early in 1 (rollback:unrestorable)"))

    def test_reports_the_781_desync_even_when_every_runner_fought(self):
        self.assertEqual(judge_live([self.match + SESSION + DESYNC, self.match, SESSION + DESYNC]),
                         ("fail", "runner 1: desync at frame 1; runner 3: desync at frame 1"))


class CommandLineTests(unittest.TestCase):
    def test_lists_the_five_scenarios(self):
        code, out, _ = called("--list")
        self.assertEqual(code, 0)
        self.assertEqual([line.split()[0] for line in out.splitlines()],
                         ["story_fight", "tag_results", "survival", "synctest", "live_winner_stays"])

    def test_run_game_accepts_every_command(self):
        for name, scenario in SCENARIOS.items():
            for probe in range(1, len(scenario.inputs) + 1):
                words = run_acceptance.command(scenario, None, probe)
                self.assertIn("--isolated", words)
                # A checkout with no build stops run_game.py after it has read its switches.
                with tempfile.TemporaryDirectory() as folder:
                    script = ("import sys, runpy, pathlib, build_game; build_game.ROOT = pathlib.Path(sys.argv[1]);"
                              "sys.argv = sys.argv[2:]; runpy.run_path(sys.argv[0], run_name='__main__')")
                    done = run_acceptance.subprocess.run([sys.executable, "-c", script, folder, *words[1:]],
                                                         cwd=Path(__file__).parent, capture_output=True, text=True)
                self.assertEqual(done.returncode, 1, (name, done.stderr))
                self.assertIn("The game is not built yet", done.stderr, name)

    def test_dry_run_starts_nothing(self):
        with patch("run_acceptance.subprocess.Popen") as popen:
            code, out, _ = called("--all", "--dry-run")
        self.assertEqual(code, 0)
        popen.assert_not_called()
        self.assertEqual(out.count("live_winner_stays:"), 3)
        self.assertIn("--probe 3", out)

    def test_a_checkout_without_a_runner_says_so_and_skips(self):
        with tempfile.TemporaryDirectory() as folder, patch("run_acceptance.ROOT", Path(folder)), \
                patch("run_acceptance.run_scenario") as run, patch("run_acceptance.git", return_value=""):
            report = Path(folder) / "new/report.json"
            code, out, err = called("--all", "--out", str(report))
            self.assertEqual(code, 1)
            run.assert_not_called()
            self.assertIn("no built runner", err)
            self.assertNotIn("Traceback", err)
            self.assertEqual({result["status"] for result in json.loads(report.read_text())["results"]}, {"skipped"})

    def test_a_players_settings_do_not_reach_the_runner(self):
        with patch.dict("os.environ", {"RECOMP_DECOMP": "none", "RECOMP_LIVE_SERVER": "example.invalid"}):
            env = run_acceptance.environment(STORY)
        self.assertNotIn("RECOMP_DECOMP", env)
        self.assertNotIn("RECOMP_LIVE_SERVER", env)
        self.assertEqual((env["RECOMP_HEADLESS"], env["RECOMP_AUDIO_GAIN"], env["RECOMP_LIVE"]), ("1", "0", "0"))


class StubRunTests(unittest.TestCase):
    """The real processes and matchmaker, with a script in run_game.py's place."""

    def stub(self, folder, logs, code=0):
        """A run_game.py that writes the log of its --probe and reports it as the real one does."""
        codes = [code] * len(logs) if isinstance(code, int) else list(code)
        script = Path(folder) / "stub.py"
        script.write_text(
            "import os, pathlib, sys\n"
            f"logs, codes = {logs!r}, {codes!r}\n"
            "probe = int(sys.argv[sys.argv.index('--probe') + 1])\n"
            "path = pathlib.Path(__file__).with_name(f'{probe}.log')\n"
            "path.write_text(logs[probe - 1] + os.environ.get('RECOMP_LIVE_IDENTITY', ''))\n"
            "print(f'exit={codes[probe - 1]} log={path}')\n", encoding="utf-8")
        real = run_acceptance.command
        return patch("run_acceptance.command",
                     lambda *arguments: [sys.executable, str(script), *real(*arguments)[2:]])

    def test_a_scenario_runs_and_reports_no_private_paths(self):
        with tempfile.TemporaryDirectory() as folder, self.stub(folder, [FIGHT + STOP]):
            result = run_acceptance.run_scenario("story_fight")
        self.assertEqual(result, dict(name="story_fight", status="pass", detail="fight_start x1 in Story",
                                      milestones=[["fight_start:1 Story"]]))

    def test_live_gives_each_runner_its_own_account(self):
        match = SESSION + AGREED
        with tempfile.TemporaryDirectory() as folder, self.stub(folder, [match * 2, match, match], 124):
            result = run_acceptance.run_scenario("live_winner_stays")
            accounts = {(Path(folder) / f"{probe}.log").read_text().splitlines()[-1] for probe in (1, 2, 3)}
        self.assertEqual(result["status"], "pass", result["detail"])
        self.assertEqual(len(accounts), 3)

    def test_live_rejects_any_exit_code_other_than_timeout(self):
        match = SESSION + AGREED
        for codes, expected in (
            ([124, -11, 124], "runner 2: exit -11"),
            ([0, 124, 124], "runner 1: exit 0"),
            ([124, -11, 0], "runner 2: exit -11; runner 3: exit 0"),
        ):
            with tempfile.TemporaryDirectory() as folder, self.stub(folder, [match * 2, match, match], codes):
                result = run_acceptance.run_scenario("live_winner_stays")
            self.assertEqual((result["status"], result["detail"]), ("fail", expected), codes)

    def test_play_waits_for_every_launcher_before_raising_on_missing_exit_line(self):
        with tempfile.TemporaryDirectory() as folder:
            done = Path(folder) / "second.done"
            log_file = Path(folder) / "2.log"
            log_file.write_text("", encoding="utf-8")
            fast_fail = [sys.executable, "-c", "raise SystemExit('import check failed')"]
            slow_ok = [sys.executable, "-c",
                       f"import pathlib, time; time.sleep(0.2); pathlib.Path({str(done)!r}).write_text('cleaned');"
                       f"print('exit=124 log=' + {str(log_file)!r})"]
            with self.assertRaisesRegex(ValueError, "import check failed"):
                run_acceptance.play([(fast_fail, os.environ.copy()), (slow_ok, os.environ.copy())])
            self.assertTrue(done.is_file(), "the second launcher was killed before finishing its cleanup")

    def test_play_stops_runner_process_tree_on_interruption(self):
        def pid_alive(pid):
            if os.name == "nt":
                import ctypes
                kernel32 = ctypes.windll.kernel32
                handle = kernel32.OpenProcess(0x1000, False, pid)
                if not handle:
                    return False
                try:
                    code = ctypes.c_ulong()
                    return bool(kernel32.GetExitCodeProcess(handle, ctypes.byref(code))) and code.value == 259
                finally:
                    kernel32.CloseHandle(handle)
            try:
                os.kill(pid, 0)
                return True
            except OSError:
                return False

        with tempfile.TemporaryDirectory() as folder:
            pid_file = Path(folder) / "grandchild.pid"
            tmp_file = Path(folder) / "grandchild.pid.tmp"
            launcher = [sys.executable, "-c",
                        "import pathlib, subprocess, sys, time\n"
                        "child = subprocess.Popen([sys.executable, '-c', 'import time; time.sleep(60)'])\n"
                        f"tmp = pathlib.Path({str(tmp_file)!r})\n"
                        "tmp.write_text(str(child.pid), encoding='utf-8')\n"
                        f"tmp.replace(pathlib.Path({str(pid_file)!r}))\n"
                        "time.sleep(60)\n"]
            real_popen = run_acceptance.subprocess.Popen
            launcher_pids = []

            def interrupting_popen(*args, **kwargs):
                proc = real_popen(*args, **kwargs)
                # Only intercept the launcher under test, not cleanup helpers like taskkill on Windows.
                if args and args[0] == launcher:
                    launcher_pids.append(proc.pid)

                    def interrupted_communicate(*_a, **_k):
                        deadline = time.monotonic() + 5.0
                        while not pid_file.is_file() and time.monotonic() < deadline:
                            time.sleep(0.02)
                        raise KeyboardInterrupt("stop test")

                    proc.communicate = interrupted_communicate
                return proc

            with patch("run_acceptance.subprocess.Popen", side_effect=interrupting_popen):
                with self.assertRaises(KeyboardInterrupt):
                    run_acceptance.play([(launcher, os.environ.copy())])
            self.assertTrue(pid_file.is_file())
            grandchild_pid = int(pid_file.read_text(encoding="utf-8").strip())
            # Wait briefly for the OS to reap the killed processes.
            deadline = time.monotonic() + 3.0
            while (pid_alive(grandchild_pid) or any(pid_alive(pid) for pid in launcher_pids)) and time.monotonic() < deadline:
                time.sleep(0.05)
            self.assertFalse(any(pid_alive(pid) for pid in launcher_pids),
                             f"launcher process {launcher_pids} survived interruption cleanup")
            self.assertFalse(pid_alive(grandchild_pid),
                             f"grandchild process {grandchild_pid} survived interruption cleanup")

    def test_stop_tree_uses_taskkill_on_windows(self):
        events = []

        class FakeChild:
            pid = 4321
            stdout = io.StringIO()

            def __init__(self):
                self._alive = True

            def poll(self):
                return None if self._alive else 0

            def kill(self):
                events.append("kill")
                self._alive = False

            def wait(self):
                events.append("wait")
                return 0

        child = FakeChild()

        def fake_run(cmd, **kwargs):
            events.append(("run", cmd, kwargs.get("timeout")))
            child._alive = False

        with patch("run_acceptance.os.name", "nt"), patch("run_acceptance.subprocess.run", side_effect=fake_run):
            run_acceptance.stop_tree(child)
        self.assertEqual(events, [("run", ["taskkill", "/T", "/F", "/PID", "4321"], 10), "wait"])
        self.assertTrue(child.stdout.closed)

    def test_a_run_that_never_starts_is_a_failure_with_its_reason(self):
        with tempfile.TemporaryDirectory() as folder:
            script = Path(folder) / "stub.py"
            script.write_text("raise SystemExit('Cannot run game: Runner differs from its build receipt')")
            with patch("run_acceptance.command", lambda *_: [sys.executable, str(script)]):
                result = run_acceptance.run_scenario("survival")
        self.assertEqual((result["status"], result["detail"]),
                         ("fail", "could not run: Cannot run game: Runner differs from its build receipt"))

    def test_failure_report_strips_private_paths(self):
        posix_path = "/".join(("", "home", "example", "checkout", "private", "boot-logs"))
        win_path = "\\".join(("C:", "Users", "Alice Smith", "Shizzo2U", "private", "boot-logs"))
        cases = (
            (f"Cannot run game: [Errno 13] Permission denied: '{posix_path}'",
             "could not run: Cannot run game: [Errno 13] Permission denied: '<path>'"),
            (f"Cannot run game: [WinError 5] Access is denied: '{win_path}'",
             "could not run: Cannot run game: [WinError 5] Access is denied: '<path>'"),
            (f"Cannot run game: failed at {posix_path}",
             "could not run: Cannot run game: failed at <path>"),
        )
        for message, expected in cases:
            with tempfile.TemporaryDirectory() as folder:
                script = Path(folder) / "stub.py"
                script.write_text(f"raise SystemExit({message!r})", encoding="utf-8")
                with patch("run_acceptance.command", lambda *_: [sys.executable, str(script)]):
                    result = run_acceptance.run_scenario("survival")
            self.assertEqual((result["status"], result["detail"]), ("fail", expected))
            self.assertNotIn("example", result["detail"])
            self.assertNotIn("Alice Smith", result["detail"])
            markdown = render_status(new_report([result]))
            self.assertNotIn("example", markdown)
            self.assertNotIn("Alice Smith", markdown)


class RenderTests(unittest.TestCase):
    def test_renders_platform_commit_date_and_each_state(self):
        with patch("run_acceptance.git", side_effect=["0123456789abcdef", " M tools/x.py"]):
            report = new_report([dict(name="story_fight", status="pass", detail="fight_start x1", milestones=[]),
                                 dict(name="survival", status="fail", detail="a | b", milestones=[]),
                                 dict(name="retired", status="skipped", detail="no built runner", milestones=[])])
        report.update(platform="Windows AMD64", date="2026-12-29")
        text = render_status(report)
        self.assertIn("Windows AMD64, commit `0123456789` with local changes, 2026-12-29", text)
        self.assertIn(f"| {SCENARIOS['story_fight'].title} | Pass | fight_start x1 |", text)
        self.assertIn("| **Fail** | a \\| b |", text)
        self.assertIn("| retired | Skipped | no built runner |", text)

    def test_a_file_that_is_no_report_is_refused_plainly(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "x.json"
            for text in ("{", "{}", '{"format": 99}', "[]", '{"format": 1}'):
                path.write_text(text)
                code, _, err = called("--render-status", str(path))
                self.assertEqual(code, 1, text)
                self.assertIn("Cannot render", err)


if __name__ == "__main__":
    unittest.main()
