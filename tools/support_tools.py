#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Back up or restore the online account, and write a bug report ZIP that is safe to post.

    python tools/support_tools.py backup-identity my-account.bin
    python tools/support_tools.py restore-identity my-account.bin
    python tools/support_tools.py bug-report

The account is private/play-disc/.recomp-storage/live-identity.bin, a 32-byte secret
(recomp-runtime/live_identity.h), or the file RECOMP_LIVE_IDENTITY names. Whoever holds a copy is
that account, so nothing here prints it. A bug report holds text this tool writes: settings, mod
folder names, log tails and desync hashes. No other file goes in it."""
import argparse
import json
import os
from pathlib import Path
import platform
import re
import struct
import sys
import tempfile
import time
import zipfile

import desync_diff
from extract_iso import redact_private
from game_process import game_running

ROOT = Path(__file__).resolve().parents[1]
IDENTITY = "live-identity.bin"
IDENTITY_BYTES = 32  # RECOMP_LIVE_IDENTITY_SECRET_BYTES
SERVERS = ".servers.txt"  # beside the identity: the matchmakers it has logged on to
TAIL_LINES = 150
MAX_DUMPS = 8
# build_game.py's other logs (xbe-parser, disasm) describe the retail program.
BUILD_LOGS = ("lift", "configure", "build", "precompile")

# A drive, share or root path up to its last separator on the line; the names in it may hold spaces.
_SEGMENT = r'[^\r\n"<>|*?:]*'
ABSOLUTE_PATH = re.compile(rf"(?:(?<![A-Za-z])[A-Za-z]:[\\/]|(?<!\\)\\\\(?=\w))(?:{_SEGMENT}[\\/])?"
                           rf"|(?:(?<![\w.~/\\-])|(?<=-[IL]))/(?![\s/])(?:{_SEGMENT}/)")
IPV4 = re.compile(r"(?<![\w.])(?!10\.|127\.)(?:\d{1,3}\.){3}\d{1,3}(?!\w|\.\d)")  # 10.x are Live's virtual addresses
SOURCE_LINE = re.compile(r"\s*\d*\s+\|")  # the generated C a compiler quotes under an error


def identity_path(root=ROOT):
    override = os.environ.get("RECOMP_LIVE_IDENTITY")
    return Path(override) if override else root / "private/play-disc/.recomp-storage" / IDENTITY


def read_identity(path):
    """The secret in path; ValueError when path does not hold exactly one."""
    if not path.is_file():
        raise ValueError(f"No online account at {path}")
    with path.open("rb") as file:
        secret = file.read(IDENTITY_BYTES + 1)
    if len(secret) != IDENTITY_BYTES or len(set(secret)) == 1:
        raise ValueError(f"{path.name} is not an online account file (it must hold {IDENTITY_BYTES} random bytes)")
    return secret


def _write_atomic(path, data):
    """Replaces path whole, through a new file only this user can read."""
    handle, temporary = tempfile.mkstemp(prefix=path.name + ".", suffix=".tmp", dir=path.parent)
    try:
        with os.fdopen(handle, "wb") as file:
            file.write(data)
            file.flush()
            os.fsync(file.fileno())
        os.replace(temporary, path)
    except BaseException:
        os.unlink(temporary)
        raise


def backup_identity(destination, root=ROOT, overwrite=False):
    """Copies the account to destination and returns where it went."""
    secret = read_identity(identity_path(root))
    destination = Path(destination).absolute()
    if destination.is_dir():
        destination /= "live-identity-backup.bin"
    if destination.exists() and not overwrite and destination.read_bytes() != secret:
        raise ValueError(f"{destination} already exists and is not this account; choose another name")
    _write_atomic(destination, secret)
    return destination


def _keep_old(path):
    """Copies path to .bak; a different .bak there is renamed first, since it may be an account's only copy."""
    old, kept = path.read_bytes(), path.with_name(path.name + ".bak")
    if kept.exists() and kept.read_bytes() != old:
        number = 1
        while (aside := path.with_name(f"{path.name}.bak.{number}")).exists():
            number += 1
        kept.rename(aside)
    _write_atomic(kept, old)


def restore_identity(source, root=ROOT):
    """Makes source the online account; False when it already is."""
    secret, target = read_identity(Path(source).absolute()), identity_path(root)
    storage = target.parent
    if not os.environ.get("RECOMP_LIVE_IDENTITY"):
        # An empty play-disc would stop the first launch from preparing the disc.
        if not storage.parent.is_dir():
            raise ValueError("Build the game and start it once, then restore the account")
        storage.mkdir(exist_ok=True)
    if game_running(root):
        raise ValueError("Close the game first; it still uses the current account")
    if target.exists():
        if target.read_bytes() == secret:
            return False
        _keep_old(target)
    _write_atomic(target, secret)
    servers = target.with_name(target.name + SERVERS)
    if servers.exists():  # another account's: a listed server never gets this one's registration
        _keep_old(servers)
        servers.unlink()
    return True


def scrub(text):
    """text without the player's folders, user name or public IPv4 addresses."""
    text = ABSOLUTE_PATH.sub("~/", redact_private(text))
    user = os.environ.get("USERNAME") or os.environ.get("USER") or ""
    if len(user) > 2:
        text = re.sub(rf"(?<!\w){re.escape(user)}(?!\w)", "~", text, flags=re.IGNORECASE)
    return IPV4.sub("<ip>", text)


def _scrub_json(value):
    if isinstance(value, dict):
        # Microphone names and saved disc paths can carry private names (including root-level ISOs like /foo.iso).
        return {key: "(set)" if (key == "voiceMic" or key.endswith("_source")) and item else _scrub_json(item)
                for key, item in value.items()}
    if isinstance(value, list):
        return [_scrub_json(item) for item in value]
    return scrub(value) if isinstance(value, str) else value


def _tail(path):
    lines = path.read_text(encoding="utf-8", errors="replace").splitlines()
    return scrub("\n".join(line for line in lines[-TAIL_LINES:] if not SOURCE_LINE.match(line))) + "\n"


def _newest(paths, count=1):
    return sorted(paths, key=lambda path: path.stat().st_mtime, reverse=True)[:count]


def summary(root=ROOT):
    version = root / "VERSION"
    lines = [f"Version: {version.read_text(encoding='utf-8').strip() if version.is_file() else 'source checkout'}",
             f"System: {platform.platform()} ({platform.machine()})", "", "Mods:"]
    mods = root / "mods"
    names = sorted(path.name for path in mods.iterdir() if path.is_dir()) if mods.is_dir() else []
    lines += [f"  {scrub(name)}" for name in names] or ["  none"]
    lines += ["", "private/launcher.json:"]
    try:
        settings = json.loads((root / "private/launcher.json").read_text(encoding="utf-8-sig"))
        lines.append(json.dumps(_scrub_json(settings), indent=2, sort_keys=True))
    except (OSError, ValueError) as error:
        lines.append(f"  not readable ({type(error).__name__})")
    return "\n".join(lines) + "\n"


def desync_summary(paths, root=ROOT):
    """What the dumps say without the guest memory they hold: frames, hashes and address ranges."""
    lines = ["The dumps hold game memory, so they are not in this report and must not be posted.",
             "Keep them: a developer may ask you to compare one with the other player's (tools/desync_diff.py)."]
    for path in paths:
        lines += ["", path.relative_to(root).as_posix()]
        try:
            dump = desync_diff.load(path)
        except (OSError, ValueError, struct.error) as error:
            lines.append(f"  not readable ({type(error).__name__})")
            continue
        reason = desync_diff.REASONS[dump["reason"]] if dump["reason"] < len(desync_diff.REASONS) else dump["reason"]
        digest = dump["digest"] if re.fullmatch(r"[0-9a-f]{1,64}", dump["digest"]) else "unknown"
        lines += [f"  build {digest}",
                  f"  player {dump['player']}, session {dump['session_id']:08x}, {reason} at frame {dump['current']}, "
                  f"{dump['rollbacks']} rewinds",
                  f"  frame {dump['compared']} hash {dump['local']:016x} here, "
                  f"frame {dump['peer_frame']} hash {dump['peer_hash']:016x} there"]
        for name in ("kept", "own"):
            lines.append(f"  {name} spans: " + (" ".join(f"{a:#x}-{b:#x}" for a, b in dump[name]) or "none"))
        for frame, (combined, spans, _) in sorted(dump["records"].items()):
            lines.append(f"  frame {frame}: {combined:016x}; spans " + " ".join(f"{span:016x}" for span in spans))
    return "\n".join(lines) + "\n"


def bug_report_files(root=ROOT):
    """The report as {name in the ZIP: text}."""
    private = root / "private"
    files = {"summary.txt": summary(root)}
    # The launcher's log and the game's own are written side by side; one report needs both.
    plays = list((private / "play-logs").glob("*.log"))
    for launcher in (True, False):
        for path in _newest(path for path in plays if path.name.startswith("launcher-") == launcher):
            files[f"play-logs/{path.name}"] = _tail(path)
    for folder in _newest(path for path in (private / "build-logs").glob("*") if path.is_dir()):
        for path in sorted(folder.glob("*.log")):
            if path.name.startswith(BUILD_LOGS):
                files[f"build-logs/{folder.name}/{path.name}"] = _tail(path)
    dumps = [path for folder in ("play-logs", "play-disc/.recomp-storage/play-logs")
             for path in (private / folder).glob("desync-*.bin")]
    if dumps:
        files["desync-summary.txt"] = desync_summary(_newest(dumps, MAX_DUMPS), root)
    return files


def create_bug_report(folder=None, root=ROOT):
    """Writes doa2u-bug-report-<time>.zip into folder (private/bug-reports) and returns its path."""
    folder = Path(folder).absolute() if folder else root / "private/bug-reports"
    folder.mkdir(parents=True, exist_ok=True)
    path = folder / time.strftime("doa2u-bug-report-%Y%m%d-%H%M%S.zip")
    files = bug_report_files(root)
    with zipfile.ZipFile(path, "x", zipfile.ZIP_DEFLATED) as report:
        for name, text in files.items():
            report.writestr(name, text.encode("utf-8", "replace"))
    return path


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    commands = parser.add_subparsers(dest="command", required=True)
    backup = commands.add_parser("backup-identity", help="copy the online account to a file or folder")
    backup.add_argument("destination", type=Path)
    backup.add_argument("--overwrite", action="store_true", help="replace a file that holds something else")
    restore = commands.add_parser("restore-identity", help="make a backup the online account")
    restore.add_argument("source", type=Path)
    report = commands.add_parser("bug-report", help="write a redacted bug report ZIP")
    report.add_argument("folder", type=Path, nargs="?", help="where to put it (default private/bug-reports)")
    arguments = parser.parse_args(argv)
    try:
        if arguments.command == "backup-identity":
            backup_identity(arguments.destination, ROOT, arguments.overwrite)
            print("Account backed up. Keep the file private: whoever has it can play as you")
        elif arguments.command == "restore-identity":
            print("Account restored. Any previous one is kept as live-identity.bin.bak"
                  if restore_identity(arguments.source, ROOT) else "That backup is already your current account")
        else:
            print(create_bug_report(arguments.folder, ROOT))  # the launchers read this line
    except (OSError, ValueError) as error:
        print(redact_private(str(error)))  # stdout: the Linux launcher reads only that
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
