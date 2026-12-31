#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Play scripted scenarios on the built runner and report which ones the game completed.

    python tools/run_acceptance.py --list
    python tools/run_acceptance.py --scenario story_fight --out private/acceptance.json
    python tools/run_acceptance.py --render-status private/acceptance.json

A scenario passes on what the game did, read from the runner's [milestone] and
netplay lines (recomp-runtime/milestones.h), never on how long it ran. Runs are
muted, hidden and use their own play folders, so saves and settings are safe.
"""
import argparse
from dataclasses import dataclass, field
import datetime
import json
import os
from pathlib import Path
import platform
import re
import signal
import socket
import subprocess
import sys
import tempfile

from build_game import ROOT, runner_path
from extract_iso import redact_private

A, B, X, Y = range(4)         # analog button indices (recomp-runtime/input_pulse_source.h)
DOWN, LEFT, RIGHT = 2, 4, 8  # digital button masks
TIMEOUT = 124
FORMAT = 1

MILESTONE = re.compile(r"^\[milestone\] (\w+) count=(\d+) swap=(\d+) mode=(.+)$", re.M)
STOPPED = re.compile(r"^recomp stop: (\S+) ", re.M)
MISMATCH = re.compile(r"^recomp synctest: frame (\d+) MISMATCH$", re.M)
SESSION = re.compile(r"^recomp live: session starts at swap \d+ as player \d", re.M)
AGREED = re.compile(r"^recomp netplay: guest RAM matches the other player's at session start", re.M)
DESYNC = re.compile(r"^recomp netplay: (desync at frame \d+)", re.M)
# The fight goes on in the game's own lockstep; the other runner reports rollback:peer-ended for it.
FALLBACK = re.compile(r"^recomp live: session ends \((?!rollback:peer-ended)(\S+)\)", re.M)
LOG_PATH = re.compile(r"^exit=(-?\d+) log=(.+)$", re.M)
QUOTED_ABS_PATH = re.compile(r"""(['"])(?:[A-Za-z]:[\\/]|\\\\|/)[^'"]+\1""")
UNQUOTED_ABS_PATH = re.compile(r"(?:[A-Za-z]:[\\/]|\\\\|(?<![:\w/])/)[^\s'\"<>|;:,)]+")


def sanitize_error(text):
    """Strip local filesystem paths so publishable reports keep only a path-free summary."""
    text = QUOTED_ABS_PATH.sub(lambda m: f"{m.group(1)}<path>{m.group(1)}", text)
    text = UNQUOTED_ABS_PATH.sub("<path>", text)
    return redact_private(text)


@dataclass(frozen=True)
class Scenario:
    title: str
    stop: str            # the milestone that ends a passing run; "" for the Live scenario
    mode: str            # the battle mode it must be reached in
    seconds: int
    inputs: tuple        # run_game.py input switches, one script for each runner
    env: dict = field(default_factory=dict)


def presses(first, period, last, *buttons):
    """Each analog button in turn, every period polls (one poll is one frame)."""
    return tuple(word for step, button in enumerate(buttons)
                 for word in ("--input-analog-pulse-every", first + step * period // len(buttons), period, last, button))


def once(kind, button, *polls):
    return tuple(word for poll in polls for word in (f"--input-{kind}-pulse-at", poll, button))


# Polls count from the main menu, which opens on STORY. Two rights reach BATTLE's column of modes
# and four lefts reach DOA ONLINE. A picks everywhere; B would back out, so it only attacks.
TO_BATTLE = once("buttons", RIGHT, 100, 160)
STORY = presses(100, 150, 90000, A)
ATTACK = presses(1350, 40, 90000, Y, B)
TO_ONLINE = once("buttons", LEFT, 100, 180, 260, 340) + once("analog", A, 490, 640, 790)

SCENARIOS = {
    "story_fight": Scenario("Main menu to a live Story fight", "fight_start", "Story", 120, (STORY,)),
    "tag_results": Scenario("Tag Battle through its results", "match_end", "Tag Battle", 300,
                            (TO_BATTLE + once("buttons", DOWN, 250, 310) + presses(400, 150, 90000, A) + ATTACK,)),
    "survival": Scenario("Survival past its first opponent", "fight_start:2", "Survival", 300,
                         (TO_BATTLE + once("buttons", DOWN, 250) + presses(400, 150, 90000, A) + ATTACK,)),
    "synctest": Scenario("SyncTest through a Story fight", "synctest_fight:300", "Story", 480, (STORY,),
                         {"RECOMP_SYNCTEST": "loop", "RECOMP_SYNCTEST_FRAMES": "3", "RECOMP_SYNCTEST_START": "600"}),
    # The first runner opens a room (Y, A), waits for the other two and then attacks faster. They search
    # (X) and join (A) ten seconds apart: a join sent while the host takes another can go unanswered.
    "live_winner_stays": Scenario("Winner-stays room, three runners", "", "Versus", 300, (
        TO_ONLINE + once("analog", Y, 1040) + once("analog", A, 1190) + presses(3200, 40, 90000, A),
        TO_ONLINE + once("analog", X, 1490, 1690) + presses(1840, 150, 90000, A),
        TO_ONLINE + once("analog", X, 2150, 2350) + presses(2440, 150, 90000, A))),
}


def judge(scenario, code, log):
    """(status, detail) of a one-runner scenario from its exit code and log."""
    reached = MILESTONE.findall(log)
    last = f"{reached[-1][0]} in {reached[-1][3]}" if reached else "nothing past the title screen"
    mismatch = MISMATCH.search(log)
    if mismatch:
        return "fail", f"SyncTest mismatch at frame {mismatch[1]}"
    name, _, count = scenario.stop.partition(":")
    stopped = STOPPED.search(log)
    if code == 0 and stopped and stopped[1] == f"milestone:{name}":
        if not reached or reached[-1][0] != name or reached[-1][3] != scenario.mode:
            return "fail", f"reached {last}, not {name} in {scenario.mode}"
        if name == "fight_start" and any(found[0] == "match_end" for found in reached):
            return "fail", f"lost the first match in {scenario.mode}"
        return "pass", f"{name} x{count or 1} in {scenario.mode}"
    if code == TIMEOUT:
        return "fail", f"timed out; last reached {last}"
    return "fail", f"exit {code} ({stopped[1] if stopped else 'no stop line'}); last reached {last}"


def judge_live(logs):
    """(status, detail) of the winner-stays room.

    All three runners having fought means one of them watched the first match
    and fought in the second: issue #781's case."""
    desyncs = [f"runner {index}: {found[1]}" for index, log in enumerate(logs, 1) for found in [DESYNC.search(log)]
               if found]
    if desyncs:
        return "fail", "; ".join(desyncs)
    fights = [len(SESSION.findall(log)) for log in logs]
    agreed = [len(AGREED.findall(log)) for log in logs]
    if min(fights) >= 1 and sum(fights) >= 4 and agreed == fights:
        fallbacks = [reason for log in logs for reason in FALLBACK.findall(log)]
        note = f"; rollback ended early in {len(fallbacks)} ({', '.join(sorted(set(fallbacks)))})" if fallbacks else ""
        return "pass", f"{sum(fights) // 2} matches, every runner fought, no desync{note}"
    return "fail", f"timed out; matches fought by each runner: {', '.join(map(str, fights))}"


def command(scenario, seconds=None, probe=1):
    words = [sys.executable, str(ROOT / "tools/run_game.py"), "--isolated", "--probe", str(probe),
             "--input-from-menu", "--seconds", str(seconds or scenario.seconds), "--skip-intro", "--no-dedication-card",
             "--no-swimsuits", "--game", "doa2u", "--resolution", "480", "--msaa", "1", "--no-smaa", "--no-dlaa"]
    if scenario.stop:
        words += ["--stop-on-milestone", scenario.stop]
    return words + [str(word) for word in scenario.inputs[probe - 1]]


def environment(scenario, **extra):
    """The caller's RECOMP_ settings would change what is tested, so none are kept."""
    env = {name: value for name, value in os.environ.items() if not name.startswith("RECOMP_")}
    env.update(RECOMP_HEADLESS="1", RECOMP_AUDIO_GAIN="0", RECOMP_LIVE="0", PYTHONUNBUFFERED="1")
    env.update(scenario.env)
    env.update(extra)
    return env


def stop_tree(child):
    """Stop a launcher and any game runner it started."""
    try:
        if child.poll() is not None:
            return
        if os.name == "nt":
            try:
                subprocess.run(["taskkill", "/T", "/F", "/PID", str(child.pid)],
                               stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                               timeout=10, check=False)
            except (OSError, subprocess.SubprocessError):
                pass
        else:
            try:
                os.killpg(child.pid, signal.SIGKILL)
            except OSError:
                pass
        if child.poll() is None:
            child.kill()
        child.wait()
    finally:
        if child.stdout is not None:
            child.stdout.close()


def play(commands):
    """Run every (command, environment) at once; (exit code, runner log) of each, in order.
    run_game.py ends its runner at --seconds and names the log on its last line."""
    children = []
    extra = {} if os.name == "nt" else {"start_new_session": True}
    try:
        for words, env in commands:
            children.append(subprocess.Popen(words, cwd=ROOT, env=env, stdin=subprocess.DEVNULL,
                                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                             encoding="utf-8", errors="replace", **extra))
        # Let every launcher finish (each has its own --seconds deadline) before raising,
        # so an early failure does not strand another launcher's runner.
        outputs = [child.communicate()[0] for child in children]
        results = []
        for output in outputs:
            ended = LOG_PATH.search(output)
            if ended is None:  # it never started the runner
                raise ValueError(output.strip().splitlines()[-1] if output.strip() else "run_game.py said nothing")
            results.append((int(ended[1]), Path(ended[2]).read_text(encoding="utf-8", errors="replace")))
        return results
    finally:
        for child in children:
            stop_tree(child)


def free_port():
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as probe:
        probe.bind(("127.0.0.1", 0))
        return probe.getsockname()[1]


def play_live(scenario, seconds):
    """Runners against a matchmaker of their own on this machine, each with its own account."""
    with tempfile.TemporaryDirectory(prefix="acceptance-") as folder:
        port = free_port()
        matchmaker = subprocess.Popen(
            [sys.executable, str(ROOT / "tools/matchmaker.py"), "--address", "127.0.0.1", "--port", str(port),
             "--status", "0", "--log-level", "none"],
            cwd=folder, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            results = play([(command(scenario, seconds, probe),
                             environment(scenario, RECOMP_LIVE="1", RECOMP_LIVE_UPNP="0",
                                         RECOMP_LIVE_SERVER=f"127.0.0.1:{port}",
                                         RECOMP_LIVE_IDENTITY=str(Path(folder) / f"player{probe}.bin")))
                            for probe in range(1, len(scenario.inputs) + 1)])
            if matchmaker.poll() is not None:
                raise ValueError(f"the local matchmaker stopped with exit {matchmaker.returncode}")
            return results
        finally:
            matchmaker.kill()
            matchmaker.wait()


def run_scenario(name, seconds=None):
    """One report entry. Only names, counts and frames go in it: a report may be published, a log may not."""
    scenario = SCENARIOS[name]
    try:
        if len(scenario.inputs) > 1:
            results = play_live(scenario, seconds)
            unexpected = [f"runner {index}: exit {code}" for index, (code, _) in enumerate(results, 1)
                          if code != TIMEOUT]
            if unexpected:
                status, detail = "fail", "; ".join(unexpected)
            else:
                status, detail = judge_live([log for _, log in results])
        else:
            results = play([(command(scenario, seconds), environment(scenario))])
            status, detail = judge(scenario, *results[0])
    except (OSError, ValueError) as error:
        return dict(name=name, status="fail", detail=f"could not run: {sanitize_error(str(error))}", milestones=[])
    return dict(name=name, status=status, detail=detail,
                milestones=[[f"{found[0]}:{found[1]} {found[3]}" for found in MILESTONE.findall(log)]
                            for _, log in results])


def missing_build():
    """Why no scenario can run here, or None."""
    if (ROOT / "private/program/receipt.json").is_file() and runner_path(ROOT).is_file():
        return None
    return ("no built runner in this checkout: build one from your Disc 2 ISO with"
            " python tools/build_game.py <iso> (docs/development.md)")


def git(*words):
    try:
        return subprocess.run(["git", *words], cwd=ROOT, capture_output=True, text=True, check=True).stdout.strip()
    except (OSError, subprocess.CalledProcessError):
        return ""


def new_report(results):
    return dict(format=FORMAT, platform=f"{platform.system()} {platform.machine()}",
                commit=git("rev-parse", "HEAD") or "unknown",
                modified=bool(git("status", "--porcelain", "--untracked-files=no")),
                date=datetime.date.today().isoformat(), results=results)


def render_status(report):
    """The Markdown for docs/features.md's Scripted acceptance section."""
    if report.get("format") != FORMAT:
        raise ValueError("not an acceptance report this version can read")
    commit = f"`{report['commit'][:10]}`" + (" with local changes" if report["modified"] else "")
    lines = [f"Scripted runs on {report['platform']}, commit {commit}, {report['date']}:", "",
             "| Scenario | Result | Evidence |", "| --- | --- | --- |"]
    words = {"pass": "Pass", "fail": "**Fail**", "skipped": "Skipped"}
    for result in report["results"]:
        title = SCENARIOS[result["name"]].title if result["name"] in SCENARIOS else result["name"]
        detail = result["detail"].replace("|", "\\|").replace("\n", " ")
        lines.append(f"| {title} | {words[result['status']]} | {detail} |")
    return "\n".join(lines) + "\n"


def main(arguments=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--list", action="store_true", help="name the scenarios")
    action.add_argument("--scenario", action="append", choices=sorted(SCENARIOS), help="run this one; repeatable")
    action.add_argument("--all", action="store_true", help="run every scenario")
    action.add_argument("--render-status", type=Path, metavar="REPORT", help="print REPORT as Markdown")
    parser.add_argument("--out", type=Path, metavar="REPORT", help="write the results as JSON")
    parser.add_argument("--seconds", type=int, help="time limit of each run instead of the scenario's own")
    parser.add_argument("--dry-run", action="store_true", help="print the commands and run nothing")
    args = parser.parse_args(arguments)
    if args.seconds is not None and args.seconds <= 0:
        parser.error("--seconds must be positive")
    if args.list:
        for name, scenario in SCENARIOS.items():
            print(f"{name:18} {scenario.title}")
        return 0
    if args.render_status:
        try:
            print(render_status(json.loads(args.render_status.read_text(encoding="utf-8"))), end="")
        except (OSError, ValueError, KeyError, TypeError, AttributeError) as error:
            print(f"Cannot render {args.render_status}: {error}", file=sys.stderr)
            return 1
        return 0
    names = list(SCENARIOS) if args.all else list(dict.fromkeys(args.scenario))
    if args.dry_run:
        for name in names:
            for probe in range(1, len(SCENARIOS[name].inputs) + 1):
                print(f"{name}: {subprocess.list2cmdline(command(SCENARIOS[name], args.seconds, probe)[1:])}")
        return 0
    why = missing_build()
    results = []
    for name in names:
        result = (dict(name=name, status="skipped", detail="no built runner", milestones=[]) if why
                  else run_scenario(name, args.seconds))
        print(f"{result['status']:8} {name}: {result['detail']}", flush=True)
        results.append(result)
    if args.out:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(new_report(results), indent=2) + "\n", encoding="utf-8")
    if why:
        print(f"Cannot run: {why}", file=sys.stderr)
    return 0 if all(result["status"] == "pass" for result in results) else 1


if __name__ == "__main__":
    raise SystemExit(main())
