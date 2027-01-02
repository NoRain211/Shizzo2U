#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Discover, prompt for, and import optional Dead or Alive disc assets during a build.

Used by tools/build_game.py and the Windows, macOS and Linux/Steam Deck launchers so every
entry point shares one fast, targeted search and one extensible per-disc asset registry.
"""
import argparse
import contextlib
import ctypes
import errno
import hashlib
import json
import os
from pathlib import Path
import re
import signal
import struct
import subprocess
import sys
import tempfile
import time

from disc_source import detect, open_source, resolve_disc_file
from game_process import (
    PACKAGES_EXIT, RUNNING_EXIT, RUNNING_MESSAGE, christie_install_lock, costume_publish_guard, game_running,
)

ROOT = Path(__file__).resolve().parents[1]

IMAGE_EXTENSIONS = (".iso", ".xiso", ".cci", ".3ds")

# Internal directories under private/ or OS roots that never hold a user's optional discs.
_PRIVATE_SKIP = {
    "build-logs", "doa4-voice-all", "imported-disc", "play-disc",
    "play-logs", "program", "release-assets", "shader-cache", "venv",
}
_SYSTEM_SKIP = {
    "$recycle.bin", "appdata", "application data", "node_modules",
    "program files", "program files (x86)", "programdata", "recovery",
    "system volume information", "windows", ".git", ".cache", ".local",
    ".trash", "library",
}
# Top-level folder names on other drives / volumes worth peering into (depth 2).
_DRIVE_HINTS = (
    "games", "roms", "isos", "xbox", "xbox360", "xbox 360",
    "doa", "doa3", "doa4", "dead or alive", "emulation", "emulators",
    "3ds", "nintendo 3ds", "console", "xemu", "xenia", "downloads",
)
_USER_FOLDERS = (
    "Downloads", "Desktop", "Documents", "Games", "ROMs", "ISOs",
    "Xbox", "Xbox360", "Xbox 360", "3DS", "Nintendo 3DS",
)


def _soundtrack(album, label):
    def present(root):
        return (Path(root) / "jukebox" / album / "tracks.txt").is_file()

    return ("ost", label, present, _import_soundtrack)


DOA4_VOICES_RECEIPT = ".import-complete"
_DEFAULT_DOA4_FIGHTERS = (
    "aya", "bas", "bay", "ein", "gen", "hel", "jan", "kas",
    "kor", "lei", "leo", "ryu", "tin", "tng", "zac",
)


def _expected_doa4_fighters(root):
    manifest = Path(root) / "tools" / "doa4_voice_selections.json"
    try:
        data = json.loads(manifest.read_text(encoding="utf-8"))
        fighters = data.get("fighters") if isinstance(data, dict) else None
        if isinstance(fighters, dict) and fighters:
            return tuple(sorted(fighters))
    except (OSError, ValueError):
        pass
    return _DEFAULT_DOA4_FIGHTERS


def extras_on(root, setting):
    """False once the launcher turned setting ("addedCostumes" or "christie") off."""
    return _read_settings(root)[0].get(setting) is not False


def _christie_available(root):
    return extras_on(root, "christie") and (Path(root) / "tools" / "import_christie.py").is_file()


def _christie_disc_dir(root):
    root = Path(root)
    for rel in ("private/play-disc", "private/imported-disc/disc"):
        candidate = root / rel
        if resolve_disc_file(candidate, "DOA2.xbe") is not None:
            return candidate
    return root / "private" / "play-disc"


_CHRISTIE_CORE_FILES = ("christie.bin", "voice.afs", "cos00.xpr")
_CHRISTIE_PAIR_THROW_FILES = ("tag_ch.mot", "tag_hc.mot", "helena_cameras.bin")


def _has_christie_core(root):
    out = Path(root) / "private" / "christie"
    return (not (out / ".installing").exists()
            and all((out / name).is_file() for name in _CHRISTIE_CORE_FILES))


def _christie_current(root):
    """True when christie.bin and command_list.bin are the ones this version's importer writes."""
    import import_christie

    for name in ("christie.bin", "command_list.bin"):
        try:
            data = (Path(root) / "private" / "christie" / name).read_bytes()
        except FileNotFoundError:
            return False
        except OSError:
            continue  # the importer could not replace an unreadable file either
        if hashlib.sha256(data).hexdigest() not in (
                import_christie.RESULTS[name], import_christie.RESULTS_DOA4.get(name)):
            return False
    return True


def _has_christie(root):
    if not _christie_available(root):
        return True
    out = Path(root) / "private" / "christie"
    return (_has_christie_core(root) and all((out / name).is_file() for name in _CHRISTIE_PAIR_THROW_FILES)
            and _christie_current(root))


def _christie_identity(root):
    import import_christie

    return import_christie.installed_identity(Path(root) / "private" / "christie")


def _has_christie_slope_throws(root):
    if not _christie_available(root):
        return True
    if (Path(root) / "private" / "christie" / ".installing").exists():
        return False
    if not _has_christie_core(root):
        return True
    return (Path(root) / "private" / "christie" / "edges.bin").is_file()


DOA3_COSTUMES_RECEIPT = ".doa3-costumes.json"
DOA3_COSTUMES_LAYOUT = 7
_DOA3_DISC_DUPLICATE_STEMS = frozenset({
    "kas00", "kas01", "kas02", "kas03", "kas04", "kas05",
    "kas11", "kas12", "kas13", "kas14", "kas15", "kas16",
})


def _doa3_preserves_duplicates(mods):
    """True when an installed doa3-disc set opted into --include-duplicates."""
    mods = Path(mods)
    receipt = mods / DOA3_COSTUMES_RECEIPT
    if receipt.is_file():
        try:
            data = json.loads(receipt.read_text(encoding="utf-8"))
            if isinstance(data, dict) and data.get("include_duplicates") is True:
                return True
        except (OSError, ValueError):
            pass
    manifest = mods / "doa3-disc" / "costumes" / "._doa3_manifest.json"
    if manifest.is_file():
        try:
            data = json.loads(manifest.read_text(encoding="utf-8"))
            stems = data.get("stems") if isinstance(data, dict) else None
            if isinstance(stems, dict):
                return any(
                    isinstance(k, str) and k.lower() in _DOA3_DISC_DUPLICATE_STEMS
                    for k in stems
                )
        except (OSError, ValueError):
            pass
    return False


def _doa3_costumes_available(root):
    return extras_on(root, "addedCostumes") and (Path(root) / "tools" / "import_doa3_costumes.py").is_file()


def _has_doa3_disc_files(mods):
    mod_dir = Path(mods) / "doa3-disc"
    manifest = mod_dir / "costumes" / "._doa3_manifest.json"
    if not manifest.is_file():
        return False
    try:
        data = json.loads(manifest.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return False
    stems = data.get("stems") if isinstance(data, dict) else None
    if not isinstance(stems, dict) or not stems:
        return False
    for rel in stems.values():
        if not isinstance(rel, str) or not rel:
            return False
        rel_path = Path(rel)
        if rel_path.is_absolute() or ".." in rel_path.parts:
            return False
        stem_path = mod_dir / rel_path
        if not (stem_path.with_suffix(".xpr").is_file() and stem_path.with_suffix(".cat").is_file()):
            return False
    return True


def _has_doa3_costumes(root):
    if not _doa3_costumes_available(root):
        return True
    mods = Path(root) / "mods"
    receipt = mods / DOA3_COSTUMES_RECEIPT
    if receipt.is_file():
        try:
            data = json.loads(receipt.read_text(encoding="utf-8"))
            if (
                isinstance(data, dict)
                and isinstance(data.get("layout"), int)
                and not isinstance(data.get("layout"), bool)
                and data["layout"] >= DOA3_COSTUMES_LAYOUT
            ):
                return _has_doa3_disc_files(mods)
        except (OSError, ValueError):
            pass
    return False


DOAX2_PACK = "private/doax2-suits.pack"
DOAX2_ACCESSORY_PACK = "private/doax2-accessories.pack"  # beside it, where the importer puts it
# import_doax2_swimsuits.py's PACK_HEAD + 7-girl count: older 5-girl packs or a new layout import again.
DOAX2_PACK_HEAD = struct.pack("<4s2I", b"DXP1", 4, 7)
FAILED_DOAX2_SWIMSUITS = "private/doax2-swimsuits-failed.txt"
DOA4_COSTUMES_RECEIPT = ".doa4-costumes.json"
DOA4_COSTUMES_LAYOUT = 7


def _doa4_costumes_available(root):
    return extras_on(root, "addedCostumes") and (Path(root) / "tools" / "import_doa4_costumes.py").is_file()


def _christie_base_costume_present(root):
    return (Path(root) / "private" / "christie" / "cos00.cat").is_file()


def _has_doa4_costumes(root):
    if not _doa4_costumes_available(root):
        return True
    mods = Path(root) / "mods"
    need_christie = _christie_base_costume_present(root)
    receipt = mods / DOA4_COSTUMES_RECEIPT
    if receipt.is_file():
        try:
            data = json.loads(receipt.read_text(encoding="utf-8"))
            if (
                isinstance(data, dict)
                and isinstance(data.get("layout"), int)
                and not isinstance(data.get("layout"), bool)
                and data["layout"] >= DOA4_COSTUMES_LAYOUT
                and (not need_christie or data.get("christie") is True)
            ):
                return True
        except (OSError, ValueError):
            pass
        return False
    return False


# The DOA4 disc whose costumes or slope throws failed, so the next starts do not each try it again.
FAILED_DOA4 = {"costumes": "private/doa4-costumes-failed.txt",
               "christie-slopes": "private/doa4-slope-throws-failed.txt"}
# Ends that say nothing about the disc; negative codes are POSIX signal exits (matching
# import_queued_extras), and the last one is Windows' Ctrl+C or closed window.
_UNFINISHED_EXITS = (RUNNING_EXIT, PACKAGES_EXIT, -signal.SIGINT, -signal.SIGTERM, 0xC000013A)


def doa4_import_failed(root, key, disc_path):
    """True when key's import from disc_path failed and the player has not chosen a disc since."""
    try:
        failed = (Path(root) / FAILED_DOA4[key]).read_text(encoding="utf-8").strip()
    except (OSError, ValueError):
        return False
    return failed == str(Path(disc_path).resolve())


def retry_doa4_imports(root, keys=tuple(FAILED_DOA4)):
    """Let the next start import keys from the saved DOA4 disc again."""
    for key in keys:
        try:
            (Path(root) / FAILED_DOA4[key]).unlink(missing_ok=True)
        except OSError:
            pass


def _note_doa4_import(root, key, disc_path, code):
    """Record how key's conversion ended, for doa4_import_failed."""
    if code == 0:
        retry_doa4_imports(root, (key,))
    elif code not in _UNFINISHED_EXITS:
        # A cancel can end the converter, with a failure's exit code, just before it ends this process.
        time.sleep(1)
        try:
            (Path(root) / FAILED_DOA4[key]).write_text(f"{Path(disc_path).resolve()}\n", encoding="utf-8",
                                                       newline="\n")
        except OSError:
            pass


def _has_doa4_voices(root):
    voices = Path(root) / "private" / "doa4-voice-all"
    if not voices.is_dir():
        return False
    expected = _expected_doa4_fighters(root)
    receipt = voices / DOA4_VOICES_RECEIPT
    if receipt.is_file() and any(voices.glob("*/selections/*.wav")):
        try:
            data = json.loads(receipt.read_text(encoding="utf-8"))
            recorded = data.get("fighters") if isinstance(data, dict) else None
            if isinstance(recorded, list) and set(expected).issubset(recorded):
                return True
        except (OSError, ValueError):
            pass
    # Legacy complete imports (or an older receipt before a new fighter like Christie was added)
    # require index.csv and selections for every fighter in the manifest.
    if not (voices / "index.csv").is_file():
        return False
    for prefix in expected:
        sel = voices / prefix / "selections"
        if not sel.is_dir() or not any(sel.glob("*.wav")):
            return False
    return True


def _import_soundtrack(root, disc_path, run, _all_discs=None):
    return run([
        sys.executable,
        str(Path(root) / "tools" / "import_soundtrack.py"),
        "--soundtrack-only",
        str(disc_path),
    ])


def _doa4_supports_slope_throws(path):
    """True when path holds the DOA4 Christie files accepted by import_christie.py."""
    try:
        import import_christie
        source = open_source(str(path))
    except (ImportError, OSError, ValueError):
        return False
    try:
        import_christie.doa4_files(source)
        return True
    except (OSError, ValueError, struct.error):
        return False
    finally:
        source.close()


def _import_christie(root, disc_path, run, all_discs=None):
    if not _christie_available(root):
        return 0
    cmd = [
        sys.executable,
        str(Path(root) / "tools" / "import_christie.py"),
        str(disc_path),
        "--disc",
        str(_christie_disc_dir(root)),
    ]
    # Without the DOA4 disc a refresh would drop her slope throws.
    has_throws = (Path(root) / "private" / "christie" / "edges.bin").is_file()
    doa4 = ((all_discs or {}).get("doa4")
            or remembered_discs(root, needed=("doa4",), include_skipped=has_throws).get("doa4"))
    if doa4:
        code = run([*cmd, "--doa4", str(doa4)])
        # Any negative POSIX signal exit (matching import_queued_extras) propagates without retrying.
        if code <= 0 or code in _UNFINISHED_EXITS or _doa4_supports_slope_throws(doa4):
            return code
        print(
            f"Warning: saved DOA4 disc ({Path(doa4).name}) lacks slope-throw archives; "
            "retrying Christie from DOA3 alone.",
            flush=True,
        )
    if has_throws:
        cmd.append("--keep-slope-throws")
    return run(cmd)


def _import_doa4_voices(root, disc_path, run, _all_discs=None, *, enable_voices=True):
    voices = Path(root) / "private" / "doa4-voice-all"
    receipt = voices / DOA4_VOICES_RECEIPT
    before_stat = receipt.stat().st_mtime_ns if receipt.is_file() else None
    code = run([sys.executable, str(Path(root) / "tools" / "import_doa4_voices.py"), str(disc_path)])
    if code == 0:
        after_stat = receipt.stat().st_mtime_ns if receipt.is_file() else None
        if after_stat is None or after_stat == before_stat:
            voices.mkdir(parents=True, exist_ok=True)
            expected = list(_expected_doa4_fighters(root))
            populated = [p for p in expected if any((voices / p / "selections").glob("*.wav"))]
            payload = {"fighters": populated or expected}
            receipt.write_text(json.dumps(payload) + "\n", encoding="utf-8", newline="\n")
        if enable_voices:
            enable_hit_voices(root)
    return code


def _saved_christie_doa3(root, all_discs=None):
    """Return a validated DOA3 Japan 3.1 / Europe 3.2 source for Christie, else None."""
    doa3 = (all_discs or {}).get("doa3")
    if not doa3:
        settings, _readable = _read_settings(root)
        saved = settings.get("doa3_source")
        if isinstance(saved, str) and saved.strip() and probe_disc(saved) == "doa3":
            doa3 = Path(saved).resolve()
    return doa3 if doa3 and _doa3_supports_christie(doa3) else None


def _import_christie_slope_throws(root, disc_path, run, all_discs=None, *, disc_dir=None, force=False):
    if not _christie_available(root):
        return 0
    # Read before the check: the conversion takes minutes, and an import that finishes meanwhile must stay.
    with christie_install_lock(root):  # not halfway through another import's files
        replacing = _christie_identity(root)
    if force:
        if not _has_christie_core(root) and _has_christie_slope_throws(root):
            return 0
    elif _has_christie_slope_throws(root):
        return 0
    doa3 = _saved_christie_doa3(root, all_discs)
    if not doa3:
        return 0
    code = run([
        sys.executable,
        str(Path(root) / "tools" / "import_christie.py"),
        str(doa3),
        "--doa4",
        str(disc_path),
        "--disc",
        str(disc_dir if disc_dir is not None else _christie_disc_dir(root)),
        "--replacing",
        replacing,
    ])
    _note_doa4_import(root, "christie-slopes", disc_path, code)
    return code


PILLOW_VERSION = "11.2.1"


def ensure_numpy(run):
    """Install a prebuilt NumPy wheel for costume conversion if needed."""
    try:
        import numpy  # noqa: F401
        return True
    except ImportError:
        pass
    print("Installing NumPy for costumes...", flush=True)
    if run([sys.executable, "-m", "pip", "install", "--only-binary", "numpy", "numpy>=2.2.0"]):
        print("Could not install NumPy. Check the pip error above. The game still plays.", flush=True)
        return False
    return True


def ensure_pillow(run):
    """Install a prebuilt Pillow wheel for DOA4 and DOA5 costume textures if needed."""
    try:
        import PIL
        match = re.match(r"(\d+)\.(\d+)(?:\.(\d+))?", str(getattr(PIL, "__version__", "")))
        version = tuple(int(part or 0) for part in match.groups()) if match else None
    except ImportError:
        version = None
    if version is not None and version >= tuple(int(part) for part in PILLOW_VERSION.split(".")):
        return True
    print("Installing Pillow for costume textures...", flush=True)
    if run([sys.executable, "-m", "pip", "install", "--only-binary", "pillow",
            f"pillow>={PILLOW_VERSION}"]):
        print("Could not install Pillow. Check the pip error above. DOA4 costumes with large "
              "textures and DOA5 costumes may fail; the game still plays.", flush=True)
        return False
    return True


def _needs_pillow(args):
    return any(os.path.basename(str(arg).replace("\\", "/")) in ("import_doa4_costumes.py", "import_doa5_costumes.py")
               for arg in args)


def run_costume_import(root, run, args):
    # POSIX installs keep build packages in private/venv; an update, rebuild without
    # an ISO, or Jukebox/saved-disc import may reach costume conversion before NumPy
    # is installed there. Never pip-install into an unrelated Python environment.
    if (sys.platform != "win32" and sys.prefix != sys.base_prefix
            and Path(sys.prefix).resolve() == (Path(root) / "private/venv").resolve()):
        if not ensure_numpy(run):
            return PACKAGES_EXIT
        if _needs_pillow(args) and not ensure_pillow(run):
            return PACKAGES_EXIT
    return run([sys.executable, *args])


def _publish_costumes(root, present, publish):
    """publish() with runner launches held off, unless another import finished it while this one waited."""
    missing = not present(root)
    with costume_publish_guard(root) as game_closed:
        if not game_closed:
            print(RUNNING_MESSAGE, file=sys.stderr, flush=True)
            return RUNNING_EXIT
        return 0 if missing and present(root) else publish()


def _import_doa3_costumes(root, disc_path, run, _all_discs=None, *, disc_dir=None):
    if not _doa3_costumes_available(root):
        return 0
    return _publish_costumes(root, _has_doa3_costumes,
                             lambda: _import_doa3_costumes_locked(root, disc_path, run, disc_dir))


def _import_doa3_costumes_locked(root, disc_path, run, disc_dir):
    mods = Path(root) / "mods"
    args = [
        str(Path(root) / "tools" / "import_doa3_costumes.py"),
        "--doa3",
        str(disc_path),
        "--disc",
        str(disc_dir if disc_dir is not None else _christie_disc_dir(root)),
        "--out",
        str(mods),
    ]
    if _doa3_preserves_duplicates(mods):
        args.append("--include-duplicates")
    code = run_costume_import(root, run, args)
    # Only the importer knows which layout produced the installed files.
    if code == 0 and not _has_doa3_costumes(root):
        return 1
    if code == 0:
        retry_doa3_costumes(root)
    return code


def _import_doa4_costumes(root, disc_path, run, _all_discs=None, *, disc_dir=None):
    if not _doa4_costumes_available(root):
        return 0
    return _publish_costumes(root, _has_doa4_costumes,
                             lambda: _import_doa4_costumes_locked(root, disc_path, run, disc_dir))


def _import_doa4_costumes_locked(root, disc_path, run, disc_dir):
    mods = Path(root) / "mods"
    receipt = mods / DOA4_COSTUMES_RECEIPT
    previous = None
    invalidated = b'{"layout": 0}\n'
    # Invalidate any prior receipt before refreshing so a mid-run failure or
    # interruption cannot leave partial files certified by an older receipt.
    if receipt.is_symlink():
        try:
            receipt.unlink()
        except OSError:
            pass
    elif receipt.is_file():
        try:
            previous = receipt.read_bytes()
            receipt.write_bytes(invalidated)
        except OSError:
            pass
    code = run_costume_import(root, run, [
        str(Path(root) / "tools" / "import_doa4_costumes.py"),
        str(disc_path),
        "--disc",
        str(disc_dir if disc_dir is not None else _christie_disc_dir(root)),
        "--christie-dir",
        str(Path(root) / "private" / "christie"),
        "--out",
        str(mods),
    ])
    # A partial folder import leaves the receipt alone, so the earlier one still holds.
    if code == 0 and previous is not None and receipt.read_bytes() == invalidated:
        receipt.write_bytes(previous)
    # Only the importer knows whether the installed set is complete.
    if code == 0 and not _has_doa4_costumes(root):
        code = 1
    _note_doa4_import(root, "costumes", disc_path, code)
    return code


def _doax2_failure(disc_path):
    """What marks a failed import: the pack version lets an update that changes the pack try again."""
    return f"{Path(disc_path).resolve()}\npack version {DOAX2_PACK_HEAD[4]}"


def doax2_swimsuits_failed(root, disc_path):
    """True when making this version's packs from disc_path failed and the player has not chosen a disc since."""
    try:
        failed = (Path(root) / FAILED_DOAX2_SWIMSUITS).read_text(encoding="utf-8").strip()
    except (OSError, ValueError):
        return False
    return failed == _doax2_failure(disc_path)


def retry_doax2_swimsuits(root):
    """Let the next start import DOAX2 swimsuits from the saved disc again."""
    try:
        (Path(root) / FAILED_DOAX2_SWIMSUITS).unlink(missing_ok=True)
    except OSError:
        pass


def _note_doax2_import(root, disc_path, code):
    """Record how DOAX2 swimsuit conversion ended, for doax2_swimsuits_failed."""
    if code == 0:
        retry_doax2_swimsuits(root)
    elif isinstance(code, int) and code not in _UNFINISHED_EXITS and code >= 0:
        time.sleep(1)
        try:
            path = Path(root) / FAILED_DOAX2_SWIMSUITS
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(f"{_doax2_failure(disc_path)}\n", encoding="utf-8", newline="\n")
        except OSError:
            pass


def _has_doax2_swimsuits(root):
    """Whether both packs of the DOAX2 importer are there; an import from before accessories runs again."""
    if not (Path(root) / "tools" / "import_doax2_swimsuits.py").is_file():
        return True
    return all(_valid_doax2_pack(Path(root) / pack) for pack in (DOAX2_PACK, DOAX2_ACCESSORY_PACK))


def _valid_doax2_pack(pack_path):
    try:
        file_size = pack_path.stat().st_size
        if file_size < 24:
            return False
        with open(pack_path, "rb") as pack:
            head = pack.read(24)
            if len(head) != 24 or head[:len(DOAX2_PACK_HEAD)] != DOAX2_PACK_HEAD:
                return False
            _magic, _ver, girls, suits, chunks, refs = struct.unpack("<4s5I", head)
            if suits == 0 or chunks == 0 or refs == 0 or suits > 65536 or chunks > (1 << 24) or refs > (1 << 24):
                return False
            suits_offset = 24 + 24 * girls
            refs_offset = suits_offset + 64 * suits
            places_offset = refs_offset + 4 * refs
            data_offset = places_offset + 8 * chunks
            if file_size < data_offset:
                return False
            blob_size = file_size - data_offset
            pack.seek(suits_offset)
            suit_bytes = pack.read(64 * suits)
            if len(suit_bytes) != 64 * suits:
                return False
            for girl, _number, _name, first, count in struct.iter_unpack("<2I48s2I", suit_bytes):
                if girl >= girls or count == 0 or first + count > refs:
                    return False
            remaining_refs = refs
            while remaining_refs > 0:
                batch = min(remaining_refs, 65536)
                ref_bytes = pack.read(4 * batch)
                if len(ref_bytes) != 4 * batch:
                    return False
                for (chunk_idx,) in struct.iter_unpack("<I", ref_bytes):
                    if chunk_idx >= chunks:
                        return False
                remaining_refs -= batch
            remaining_chunks = chunks
            while remaining_chunks > 0:
                batch = min(remaining_chunks, 32768)
                place_bytes = pack.read(8 * batch)
                if len(place_bytes) != 8 * batch:
                    return False
                for offset, length in struct.iter_unpack("<2I", place_bytes):
                    if offset + length > blob_size:
                        return False
                remaining_chunks -= batch
            return True
    except OSError:
        return False


def _import_doax2_swimsuits(root, disc_path, run, _all_discs=None):
    code = _publish_costumes(root, _has_doax2_swimsuits, lambda: run_costume_import(root, run, [
        str(Path(root) / "tools" / "import_doax2_swimsuits.py"), str(disc_path),
        "--out", str(Path(root) / DOAX2_PACK)]))
    if code == 0 and not _has_doax2_swimsuits(root):
        code = 1
    _note_doax2_import(root, disc_path, code)
    return code


def _disc_summary(root, spec):
    christie = _christie_available(root)
    doa3_costumes = _doa3_costumes_available(root)
    doa4_costumes = _doa4_costumes_available(root)
    if spec["id"] == "doa3":
        parts = ["DOA3 soundtrack"]
        if doa3_costumes:
            parts.append("DOA3 costumes")
        if christie:
            parts.append("playable Christie (Japan 3.1/Europe 3.2 only)")
        if len(parts) == 2:
            return f"{parts[0]} and {parts[1]}"
        if len(parts) > 2:
            return ", ".join(parts[:-1]) + ", and " + parts[-1]
    if spec["id"] == "doa4":
        parts = ["DOA4 soundtrack", "fighter hit voices"]
        if doa4_costumes:
            parts.append("DOA4 costumes")
        if christie:
            parts.append("Christie slope throws")
        if len(parts) > 2:
            return ", ".join(parts[:-1]) + ", and " + parts[-1]
    return spec["summary"]


# Extensible per-disc registry. Each asset is (key, label, is_present_fn, import_fn).
OPTIONAL_DISCS = (
    {
        "id": "doa3",
        "title": "Dead or Alive 3",
        "summary": "DOA3 soundtrack for the Jukebox",
        "settings_key": "doa3_source",
        "assets": (
            _soundtrack("doa3", "DOA3 soundtrack"),
            ("christie", "playable Christie", _has_christie, _import_christie),
            ("costumes", "DOA3 costumes", _has_doa3_costumes, _import_doa3_costumes),
        ),
    },
    {
        "id": "doa4",
        "title": "Dead or Alive 4",
        "summary": "DOA4 soundtrack and fighter hit voices",
        "settings_key": "doa4_source",
        "assets": (
            _soundtrack("doa4", "DOA4 soundtrack"),
            ("voices", "DOA4 hit voices", _has_doa4_voices, _import_doa4_voices),
            ("christie-slopes", "Christie DOA4 slope throws", _has_christie_slope_throws, _import_christie_slope_throws),
            ("costumes", "DOA4 costumes", _has_doa4_costumes, _import_doa4_costumes),
        ),
    },
    {
        "id": "doaxbv",
        "title": "Dead or Alive Xtreme Beach Volleyball",
        "summary": "DOAX soundtrack for the Jukebox",
        "settings_key": "doaxbv_source",
        "assets": (_soundtrack("doaxbv", "DOAX soundtrack"),),
    },
    {
        "id": "doax2",
        "title": "Dead or Alive Xtreme 2",
        "summary": "DOAX2 swimsuits and accessories for Kasumi, Ayane, Hitomi, Lei Fang, Helena, Tina and Christie",
        "settings_key": "doax2_source",
        "assets": (("swimsuits", "DOAX2 swimsuits", _has_doax2_swimsuits, _import_doax2_swimsuits),),
    },
    {
        "id": "doad",
        "title": "Dead or Alive Dimensions",
        "summary": "DOAD soundtrack from a decrypted .cci, .3ds or RomFS",
        "settings_key": "doad_source",
        "assets": (_soundtrack("doad", "DOAD soundtrack"),),
    },
)
DISCS_BY_ID = {spec["id"]: spec for spec in OPTIONAL_DISCS}


def on_steamos():
    try:
        return "ID=steamos" in Path("/etc/os-release").read_text(encoding="utf-8", errors="replace").splitlines()
    except OSError:
        return False


def missing_assets(root, disc_id):
    """Asset keys still missing for disc_id under root."""
    spec = DISCS_BY_ID[disc_id]
    return [key for key, _label, present, _importer in spec["assets"] if not present(root)]


def disc_imported(root, disc_id):
    return not missing_assets(root, disc_id)


def disc_partially_imported(root, disc_id):
    """True when the player already imported at least one asset from disc_id, yet others are still missing."""
    root = Path(root)
    if not missing_assets(root, disc_id):
        return False
    album = root / "jukebox" / disc_id
    if (album / "tracks.txt").is_file() or (album / ".tracks.importing").is_file():
        return True
    if disc_id == "doa3":
        # An interrupted Christie import can leave the character without voices or costumes.
        return (root / "private/christie/christie.bin").is_file() or _has_doa3_disc_files(root / "mods")
    if disc_id == "doa4":
        voices = root / "private" / "doa4-voice-all"
        mods = root / "mods"
        return (
            (voices / DOA4_VOICES_RECEIPT).is_file()
            or (voices / "index.csv").is_file()
            or (mods / DOA4_COSTUMES_RECEIPT).is_file()
            or any(mods.glob("*/costumes/*/*.mcl"))
        )
    return False


def _read_settings(root):
    """(dict, readable) from private/launcher.json without clobbering malformed files."""
    path = Path(root) / "private" / "launcher.json"
    if not path.is_file():
        return {}, True
    try:
        raw = path.read_text(encoding="utf-8")
        if not raw.strip():
            return {}, True
        data = json.loads(raw)
        return (data, True) if isinstance(data, dict) else ({}, False)
    except (OSError, ValueError):
        return {}, False


def _update_settings(root, mutator):
    """Atomically apply mutator(dict) -> bool to private/launcher.json when readable."""
    settings, readable = _read_settings(root)
    if not readable:
        return False
    if not mutator(settings):
        return False
    path = Path(root) / "private" / "launcher.json"
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(
            mode="w", encoding="utf-8", newline="\n", dir=path.parent, delete=False
        ) as handle:
            temporary = handle.name
            json.dump(settings, handle, indent=2, ensure_ascii=False)
            handle.write("\n")
            handle.flush()
            os.fsync(handle.fileno())
        os.replace(temporary, path)
        return True
    except OSError:
        if temporary and os.path.exists(temporary):
            try:
                os.remove(temporary)
            except OSError:
                pass
        return False


def _skipped_key(disc_id):
    return f"{disc_id}_skipped"


def skipped_discs(root):
    """Ids of the discs the player left out of a build and has not chosen since."""
    settings, _readable = _read_settings(root)
    return {disc_id for disc_id in DISCS_BY_ID if settings.get(_skipped_key(disc_id)) is True}


def _should_remember_doa3(settings, candidate):
    """Avoid replacing a remembered Christie-capable (JP/EU) DOA3 disc with a non-Christie one."""
    saved = settings.get(DISCS_BY_ID["doa3"]["settings_key"])
    if not isinstance(saved, str) or not saved.strip():
        return True
    saved_path = Path(saved)
    if not saved_path.exists():
        return True
    try:
        if _norm_key(saved_path) == _norm_key(candidate):
            return True
    except OSError:
        pass
    if probe_disc(saved_path) != "doa3":
        return True
    return not _doa3_supports_christie(saved_path) or _doa3_supports_christie(candidate)


def remember_discs(root, discs):
    """Save chosen or discovered optional source paths in private/launcher.json."""
    if not discs:
        return False

    def mutate(settings):
        changed = False
        for disc_id, path in discs.items():
            spec = DISCS_BY_ID.get(disc_id)
            if spec and path:
                changed |= settings.pop(_skipped_key(disc_id), None) is not None
                if disc_id == "doa3" and not _should_remember_doa3(settings, path):
                    continue
                text = str(path)
                if settings.get(spec["settings_key"]) != text:
                    settings[spec["settings_key"]] = text
                    changed = True
        return changed

    return _update_settings(root, mutate)


def mark_skipped_discs(root, selected):
    """Mark each disc a build left out, unless it is fully imported, so later starts do not import it.

    Its saved source stays: a Christie refresh still needs the DOA4 disc to keep her slope throws.
    Returns False when the marks could not be saved.
    """
    keys = [_skipped_key(spec["id"]) for spec in OPTIONAL_DISCS
            if spec["id"] not in selected and not disc_imported(root, spec["id"])]

    def mutate(settings):
        new = [key for key in keys if settings.get(key) is not True]
        settings.update(dict.fromkeys(new, True))
        return bool(new)

    _update_settings(root, mutate)
    settings, _readable = _read_settings(root)
    return all(settings.get(key) is True for key in keys)


def enable_hit_voices(root):
    """Turn Hit Voices on in private/launcher.json after a fresh DOA4 voice import."""
    def mutate(settings):
        if settings.get("hitVoices") is True:
            return False
        settings["hitVoices"] = True
        settings.setdefault("hitVoiceVolume", "normal")
        return True

    return _update_settings(root, mutate)


def probe_disc(path):
    """Detect the game in a disc image, card image or extracted folder, else None."""
    try:
        source = open_source(str(path))
    except (OSError, ValueError, struct.error):  # struct.error: a cut-off image
        return None
    try:
        return detect(source)
    except (OSError, ValueError, struct.error):
        return None
    finally:
        source.close()


def validate_disc(disc_id, path, *, steam_home=None):
    """Return resolved Path if path is a valid disc for disc_id, else raise ValueError."""
    spec = DISCS_BY_ID.get(disc_id)
    if spec is None:
        raise ValueError(f"Unknown optional disc: {disc_id}")
    candidate = Path(path).expanduser()
    if not candidate.exists():
        raise ValueError(f"File or folder not found: {candidate}")
    if steam_home is None and sys.platform.startswith("linux") and on_steamos():
        steam_home = Path.home()
    if steam_home is not None and not _within_home(candidate, steam_home):
        raise ValueError(f"On SteamOS, move {candidate.name} under your home folder so the build container can read it")
    found = probe_disc(candidate)
    if found != disc_id:
        if found is None:
            if disc_id == "doad":
                raise ValueError("Choose a decrypted Dead or Alive Dimensions .cci or .3ds image or its extracted RomFS folder")
            raise ValueError(f"{candidate.name} is not a recognized {spec['title']} ISO or disc folder")
        raise ValueError(f"{candidate.name} is {found.upper()}, not {spec['title']}")
    return candidate.resolve()


def _within_home(path, home):
    if home is None:
        return True
    try:
        Path(os.path.realpath(path)).relative_to(Path(os.path.realpath(home)))
        return True
    except ValueError:
        return False


def _windows_drive_roots():
    """Fixed and removable drive roots on Windows (skips empty optical drives and network shares)."""
    if sys.platform != "win32":
        return []
    roots = []
    try:
        kernel32 = ctypes.windll.kernel32
        mask = kernel32.GetLogicalDrives()
        for i in range(26):
            if not (mask & (1 << i)):
                continue
            drive = f"{chr(ord('A') + i)}:\\"
            drive_type = kernel32.GetDriveTypeW(drive)
            # 2 = DRIVE_REMOVABLE (skip A:/B: legacy floppies), 3 = DRIVE_FIXED.
            if drive_type == 3 or (drive_type == 2 and i >= 2):
                roots.append(Path(drive))
    except Exception:
        pass
    return roots


def _extra_volume_roots():
    if sys.platform == "win32":
        return _windows_drive_roots()
    if sys.platform == "darwin":
        volumes = Path("/Volumes")
        if volumes.is_dir():
            try:
                return sorted(p for p in volumes.iterdir() if p.is_dir())
            except OSError:
                return []
        return []
    roots = []
    user = os.environ.get("USER") or ""
    for base in (Path("/mnt"), Path("/media") / user if user else None, Path("/run/media") / user if user else None):
        if base and base.is_dir():
            try:
                roots.extend(sorted(p for p in base.iterdir() if p.is_dir()))
            except OSError:
                pass
    return roots


def _looks_like_game_dir(name):
    lower = name.lower()
    if lower in _DRIVE_HINTS:
        return True
    return any(lower.startswith(prefix) for prefix in ("doa", "dead or alive", "xbox", "rom", "iso", "game"))


def _is_image_name(name):
    lower = name.lower()
    return any(lower.endswith(ext) for ext in IMAGE_EXTENSIONS)


def _norm_key(path):
    return os.path.normcase(os.path.realpath(str(path)))


def remembered_discs(root, needed=None, *, steam_home=None, include_skipped=False):
    """Return validated optional disc paths remembered in private/launcher.json."""
    root = Path(root)
    remaining = set(DISCS_BY_ID if needed is None else needed) & set(DISCS_BY_ID)
    if not include_skipped:
        remaining -= skipped_discs(root)
    if not remaining:
        return {}
    if steam_home is None and sys.platform.startswith("linux") and on_steamos():
        steam_home = Path.home()
    found = {}
    settings, _readable = _read_settings(root)
    for disc_id in list(remaining):
        saved = settings.get(DISCS_BY_ID[disc_id]["settings_key"])
        if isinstance(saved, str) and saved.strip():
            candidate = Path(saved)
            if candidate.exists() and _within_home(candidate, steam_home):
                if probe_disc(candidate) == disc_id:
                    found[disc_id] = candidate.resolve()
    return found


def saved_game_source(root):
    """Return the saved Disc 2 ISO path from private/launcher.json when it still exists."""
    settings, _readable = _read_settings(root)
    saved = settings.get("game_source")
    if isinstance(saved, str) and saved.strip():
        candidate = Path(saved)
        if candidate.exists():
            return candidate
    return None


def discover_discs(root, reference_iso=None, needed=None, *, max_dirs=400, steam_home=None, doa3_require_christie=False):
    """Fast, targeted search for optional images or extracted folders.

    Checks saved paths, beside the Disc 2 ISO (and its parent/siblings), private/, common user
    folders, and shallow game/ROM folders on mounted drives. Returns {disc_id: Path}.
    """
    root = Path(root)
    remaining = set(DISCS_BY_ID if needed is None else needed) & set(DISCS_BY_ID)
    found = {}
    if not remaining:
        return found

    if steam_home is None and sys.platform.startswith("linux") and on_steamos():
        steam_home = Path.home()

    skip_files = set()
    if reference_iso is not None:
        try:
            skip_files.add(_norm_key(reference_iso))
        except OSError:
            pass

    visited_files = set()
    visited_dirs = set()
    dirs_scanned = 0

    def accepts(kind, path):
        return kind != "doa3" or not doa3_require_christie or _doa3_supports_christie(path)

    def try_file(path):
        if not remaining or not _within_home(path, steam_home):
            return
        try:
            key = _norm_key(path)
        except OSError:
            return
        if key in skip_files or key in visited_files:
            return
        visited_files.add(key)
        kind = probe_disc(path)
        if kind in remaining and accepts(kind, path):
            found[kind] = Path(path).resolve()
            remaining.remove(kind)

    # 1. Remembered paths from private/launcher.json.
    for disc_id, resolved in remembered_discs(root, needed=remaining, steam_home=steam_home,
                                              include_skipped=True).items():
        if accepts(disc_id, resolved):
            found[disc_id] = resolved
            remaining.remove(disc_id)
    if not remaining:
        return found

    def scan_dir(directory, depth, *, skip_names=(), hint_subdirs_only=False):
        nonlocal dirs_scanned
        if not remaining or dirs_scanned >= max_dirs:
            return
        if not _within_home(directory, steam_home):
            return
        try:
            key = _norm_key(directory)
        except OSError:
            return
        if key in visited_dirs:
            return
        visited_dirs.add(key)
        dirs_scanned += 1

        try:
            entries = list(os.scandir(directory))
        except OSError:
            return

        # Sort deterministically: images first, then subdirectories.
        file_names_lower = set()
        image_entries = []
        sub_entries = []
        for entry in entries:
            lower = entry.name.lower()
            try:
                is_dir = entry.is_dir(follow_symlinks=False)
                is_file = not is_dir and entry.is_file(follow_symlinks=False)
            except OSError:
                continue
            if is_file:
                file_names_lower.add(lower)
                if _is_image_name(entry.name):
                    image_entries.append(entry)
            elif is_dir:
                if lower in _SYSTEM_SKIP or lower in skip_names or entry.name.startswith("."):
                    continue
                sub_entries.append(entry)

        # Quick check: does this directory itself look like an extracted disc?
        if ("bgm.afs" in file_names_lower or "snd.afs" in file_names_lower
                or ("doad" in remaining and any(e.name.lower() == "sound" for e in sub_entries))
                or ("doax2" in remaining and {"chr.afs", "werone.afs", "wertwo.afs"} <= file_names_lower)):
            kind = probe_disc(directory)
            rejected = kind in remaining and not accepts(kind, directory)
            if kind in remaining and not rejected:
                found[kind] = Path(directory).resolve()
                remaining.remove(kind)
            # A rejected disc may still hold an eligible image beside or below it.
            if kind is not None and not rejected:
                return

        image_entries.sort(key=lambda e: e.name.lower())
        for entry in image_entries:
            try_file(entry.path)
            if not remaining:
                return

        if depth <= 0 or not remaining:
            return

        sub_entries.sort(key=lambda e: e.name.lower())
        for entry in sub_entries:
            if not remaining or dirs_scanned >= max_dirs:
                return
            if hint_subdirs_only and not _looks_like_game_dir(entry.name):
                continue
            scan_dir(Path(entry.path), depth - 1)

    # 2. Same folder as Disc 2 ISO, then its parent & sibling folders.
    if reference_iso is not None:
        ref = Path(reference_iso)
        ref_dir = ref if ref.is_dir() else ref.parent
        if ref_dir.is_dir():
            scan_dir(ref_dir, depth=2)
            parent = ref_dir.parent
            # Avoid scanning a filesystem root wholesale (e.g. C:\ or /); only scan hints there.
            if parent != ref_dir and parent.is_dir():
                is_fs_root = parent.parent == parent
                scan_dir(parent, depth=2, hint_subdirs_only=is_fs_root)

    # 3. Checkout / install private/ folder (skipping internal build/play/voice folders).
    private_dir = root / "private"
    if remaining and private_dir.is_dir():
        scan_dir(private_dir, depth=2, skip_names=_PRIVATE_SKIP)

    # 4. Common user folders.
    if remaining:
        home = steam_home or Path.home()
        for folder in _USER_FOLDERS:
            candidate = home / folder
            if candidate.is_dir():
                scan_dir(candidate, depth=2)
            if not remaining:
                return found

    # 5. Shallow top-level game/ROM folders on mounted drives (skipped on SteamOS).
    if remaining and steam_home is None:
        for volume in _extra_volume_roots():
            if not remaining or dirs_scanned >= max_dirs:
                break
            if volume.is_dir():
                scan_dir(volume, depth=2, hint_subdirs_only=True)

    return found


def plan_optional_discs(root, reference_iso=None, explicit=None, *, auto_search=True):
    """Build the plan for optional discs: what is imported, auto-found, or still missing.

    explicit: optional mapping {disc_id: Path | str | None}; validated immediately.
    """
    root = Path(root)
    explicit = explicit or {}
    validated = {}
    for disc_id, raw in explicit.items():
        if raw is not None and str(raw).strip():
            validated[disc_id] = validate_disc(disc_id, raw)

    missing_by_id = {spec["id"]: missing_assets(root, spec["id"]) for spec in OPTIONAL_DISCS}
    needed = [
        spec["id"] for spec in OPTIONAL_DISCS
        if missing_by_id[spec["id"]] and spec["id"] not in validated
    ]
    discover_kwargs = {}
    if missing_by_id.get("doa3") == ["christie"]:
        discover_kwargs["doa3_require_christie"] = True
    discovered = (
        discover_discs(root, reference_iso=reference_iso, needed=needed, **discover_kwargs)
        if (auto_search and needed)
        else {}
    )

    plan = []
    for spec in OPTIONAL_DISCS:
        disc_id = spec["id"]
        missing = missing_by_id[disc_id]
        imported = not missing
        chosen = validated.get(disc_id) or discovered.get(disc_id)
        source = "explicit" if disc_id in validated else ("found" if disc_id in discovered else None)
        plan.append({
            "id": disc_id,
            "title": spec["title"],
            "summary": _disc_summary(root, spec),
            "imported": imported,
            "missing": missing,
            "found": str(chosen) if chosen is not None else None,
            "source": source,
        })
    return plan


def _clean_user_path(raw):
    text = raw.strip()
    if text.startswith("& "):  # PowerShell drag-and-drop prefix
        text = text[2:].strip()
    if len(text) >= 2 and text[0] == text[-1] and text[0] in ("'", '"'):
        text = text[1:-1].strip()
    return text


def prompt_missing_discs(plan, input_fn=input, output=None):
    """Interactively prompt in a terminal for each optional disc not yet imported.

    Returns {disc_id: Path} of discs ready to import (combining accepted auto-found and newly added).
    """
    out = sys.stdout if output is None else output
    selected = {}
    use_all = False
    for entry in plan:
        if entry["imported"]:
            continue
        if entry["found"]:
            if entry["source"] == "found" and not use_all:
                print(f"\nFound {entry['title']} disc: {entry['found']} ({entry['summary']}).", file=out, flush=True)
                answer = None
                while answer not in ("", "u", "use", "y", "yes", "a", "all", "s", "skip", "n", "no"):
                    try:
                        answer = input_fn("[U]se it, use [A]ll found or [S]kip it? [U]: ").strip().lower()
                    except (EOFError, KeyboardInterrupt):
                        print(file=out, flush=True)
                        answer = "skip"
                if answer in ("s", "skip", "n", "no"):
                    continue
                use_all = answer in ("a", "all")
            selected[entry["id"]] = Path(entry["found"])
            continue

        print(f"\nOptional {entry['title']} disc not found ({entry['summary']}).", file=out, flush=True)
        while True:
            try:
                answer = input_fn("[A]dd disc or [C]ontinue without it? [C]: ").strip()
            except (EOFError, KeyboardInterrupt):
                print(file=out, flush=True)
                break
            lower = answer.lower()
            if not lower or lower in ("c", "continue", "s", "skip", "n", "no"):
                break
            if lower in ("a", "add"):
                try:
                    raw_path = input_fn(f"Path to {entry['title']} image or folder (blank to continue): ")
                except (EOFError, KeyboardInterrupt):
                    print(file=out, flush=True)
                    break
                candidate = _clean_user_path(raw_path)
                if not candidate:
                    break
            else:
                # Allow pasting or dragging a disc path directly at the first prompt.
                candidate = _clean_user_path(answer)
            try:
                resolved = validate_disc(entry["id"], candidate)
            except ValueError as error:
                print(f"  {error}", file=out, flush=True)
                continue
            missing = entry.get("missing") or ()
            if entry["id"] == "doa3" and "christie" in missing and not _doa3_supports_christie(resolved):
                if set(missing) == {"christie"}:
                    print(
                        "  Playable Christie requires a Dead or Alive 3 Japan (3.1) or Europe (3.2) disc; "
                        "this disc does not support Christie.",
                        file=out, flush=True,
                    )
                    continue
                print(f"Using {entry['title']} disc: {resolved}", file=out, flush=True)
                print(
                    "  Note: this Dead or Alive 3 disc will import the soundtrack and costumes, "
                    "but playable Christie requires a Japan (3.1) or Europe (3.2) disc.",
                    file=out, flush=True,
                )
                selected[entry["id"]] = resolved
                break
            selected[entry["id"]] = resolved
            print(f"Using {entry['title']} disc: {resolved}", file=out, flush=True)
            break
    return selected


def import_optional_assets(root, discs, *, run=subprocess.call, output=None, enable_voices=True):
    """Import missing assets for each selected optional disc. Failures warn and never abort the build."""
    root = Path(root)
    out = sys.stdout if output is None else output
    valid_discs = {}
    for spec in OPTIONAL_DISCS:
        disc_id = spec["id"]
        disc_path = discs.get(disc_id)
        if not disc_path:
            continue
        disc_path = Path(disc_path)
        if probe_disc(disc_path) != disc_id:
            print(
                f"Warning: {disc_path.name} no longer matches {spec['title']}; skipping its optional import.",
                file=out, flush=True,
            )
            continue
        valid_discs[disc_id] = disc_path

    for spec in OPTIONAL_DISCS:
        disc_id = spec["id"]
        disc_path = valid_discs.get(disc_id)
        if not disc_path:
            continue
        for key, label, present, importer in spec["assets"]:
            if present(root):
                continue
            if disc_id == "doa3" and key == "christie" and not _doa3_supports_christie(disc_path):
                print(
                    f"Skipping playable Christie for {disc_path.name}: playable Christie requires a Dead or Alive 3 "
                    "Japan (3.1) or Europe (3.2) disc (USA 3.0 still supplies the DOA3 soundtrack and costumes).",
                    file=out, flush=True,
                )
                continue
            print(f"Importing {label} from {disc_path.name}...", file=out, flush=True)
            try:
                if key == "voices":
                    code = importer(root, disc_path, run, valid_discs, enable_voices=enable_voices)
                else:
                    code = importer(root, disc_path, run, valid_discs)
            except OSError as error:
                print(f"Warning: could not import {label} ({error}); the game still plays.", file=out, flush=True)
                continue
            if code:
                print(
                    f"Warning: {label} import exited with {code}; the game still plays.",
                    file=out, flush=True,
                )
    if valid_discs:
        remember_discs(root, valid_discs)


QUEUED_EXTRAS = "private/queued-extras.json"
# The DOA3 disc whose queued costumes failed, so the next starts do not each try it again.
FAILED_DOA3_COSTUMES = "private/doa3-costumes-failed.txt"
EXTRA_ASSETS = {"doa3": ("christie", "costumes"), "doa4": ("christie-slopes", "costumes"), "doax2": ("swimsuits",)}
EXTRAS_OFF = "Turn on Added Costumes or Christie on the launcher's Gameplay page first."
COSTUMES_OFF = "Added Costumes is Off. Turn it on on the launcher's Gameplay page first."
CHRISTIE_REGION = "Christie needs a Japanese or European DOA3 disc."


def _asset_on(root, key):
    if key == "swimsuits":
        return True
    return extras_on(root, "christie" if key.startswith("christie") else "addedCostumes")


@contextlib.contextmanager
def _file_lock(path, waiting=None):
    """One process at a time; waiting is printed once while another has it. The OS frees it when its process ends."""
    path.parent.mkdir(parents=True, exist_ok=True)
    with open(path, "a+b") as lock:  # closing it frees the lock
        if os.name == "nt":  # not sys.platform, which tests patch
            import msvcrt
            lock.seek(0)
            mode = msvcrt.LK_NBLCK
            while True:
                try:
                    msvcrt.locking(lock.fileno(), mode, 1)
                    break
                except OSError as error:
                    if error.errno not in (errno.EDEADLOCK, errno.EACCES):  # not another process's lock
                        raise
                if waiting:
                    print(waiting, flush=True)
                    waiting = None
                mode = msvcrt.LK_LOCK  # tries for about 10 s, then raises
        else:
            import fcntl
            try:
                fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            except BlockingIOError:
                if waiting:
                    print(waiting, flush=True)
                fcntl.flock(lock, fcntl.LOCK_EX)
        yield


def _queue_lock(root):
    """For changes to the queue, so none loses a disc another process just added. Never held over an import:
    the game's picker takes it too."""
    return _file_lock((Path(root) / QUEUED_EXTRAS).with_suffix(".lock"))


def start_lock(root):
    """Held from a start's imports until its game runs, so another start neither skips them nor plays over them."""
    return _file_lock(Path(root) / "private/.start.lock",
                      "Waiting for another start of the game, which may be importing a disc...")


def _queued_extras(root):
    try:
        data = json.loads((Path(root) / QUEUED_EXTRAS).read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return {}
    if not isinstance(data, dict):
        return {}
    return {disc_id: path for disc_id, path in data.items() if disc_id in EXTRA_ASSETS and isinstance(path, str)}


def _write_queue(root, queued):
    """Under _queue_lock."""
    target = Path(root) / QUEUED_EXTRAS
    if not queued:
        target.unlink(missing_ok=True)
        return
    # Closing the game ends this importer, which must not lose a disc queued before.
    with tempfile.NamedTemporaryFile("w", encoding="utf-8", newline="\n", dir=target.parent,
                                     prefix=target.name, suffix=".tmp", delete=False) as temporary:
        temporary.write(json.dumps(queued) + "\n")
    try:
        os.replace(temporary.name, target)
    except BaseException:
        os.unlink(temporary.name)
        raise


def _unqueue(root, disc_id, path):
    """Drop a disc that is done with, unless the player has queued another one since."""
    try:
        with _queue_lock(root):
            queued = _queued_extras(root)
            if queued.get(disc_id) == path:
                del queued[disc_id]
                _write_queue(root, queued)
    except OSError as error:
        print(f"Warning: the queued {disc_id.upper()} disc imports again at the next start ({error}).", flush=True)


def doa3_costumes_failed(root, path):
    """True when path's queued costume import failed and the player has not chosen a DOA3 disc since."""
    try:
        return (Path(root) / FAILED_DOA3_COSTUMES).read_text(encoding="utf-8").strip() == str(path)
    except (OSError, ValueError):
        return False


def retry_doa3_costumes(root):
    """Let the next start import the saved DOA3 disc's costumes again."""
    try:
        (Path(root) / FAILED_DOA3_COSTUMES).unlink(missing_ok=True)
    except OSError:
        pass


def _disc_can_import_any(disc_id, disc_path, missing):
    """True when disc_path can supply at least one asset key in missing."""
    if not missing:
        return False
    if disc_id == "doa3" and set(missing) == {"christie"}:
        return _doa3_supports_christie(disc_path)
    return True


def _doa3_supports_christie(path):
    """True when path is a DOA3 Japan 3.1 or Europe 3.2 source accepted by import_christie.py."""
    try:
        import import_christie
    except ImportError:
        return False
    try:
        source = open_source(str(path))
    except (OSError, ValueError):
        return False
    try:
        xbe = source.read("default.xbe")
        if not xbe:
            return False
        import_christie.doa3_tables(import_christie.image(xbe))
        return True
    except (OSError, ValueError, KeyError, IndexError, struct.error):
        return False
    finally:
        source.close()


def queue_extras(root, path):
    """Note a disc for the game's next start, which imports its costumes and Christie.

    The running game has read mods/ and private/christie, so neither may change under it."""
    disc_id = probe_disc(path)
    if disc_id not in EXTRA_ASSETS:
        raise ValueError("Choose a Dead or Alive 3, Dead or Alive 4 or Dead or Alive Xtreme 2 disc image")
    disc = str(validate_disc(disc_id, path))
    if not any(_asset_on(root, key) for key in EXTRA_ASSETS[disc_id]):
        raise ValueError(EXTRAS_OFF)
    # Refused before it takes the place of a queued disc that has her.
    if disc_id == "doa3" and not _asset_on(root, "costumes") and not _doa3_supports_christie(path):
        raise ValueError(CHRISTIE_REGION)
    with _queue_lock(root):
        _write_queue(root, {**_queued_extras(root), disc_id: disc})
    if disc_id == "doax2":
        retry_doax2_swimsuits(root)
        return "Restart the game to add DOAX2 swimsuits."
    # Her slope throws are converted from both discs.
    retry_doa4_imports(root, FAILED_DOA4 if disc_id == "doa4" else ("christie-slopes",))
    if disc_id == "doa4":
        if _asset_on(root, "costumes"):
            return "Restart the game to add DOA4 costumes."
        if any(_saved_christie_doa3(root, discs) for discs in (_queued_extras(root), None)):
            return "Restart the game to add DOA4 slope throws."
        return "Christie's DOA4 slope throws also need a Japanese or European DOA3 disc. Choose one too."
    retry_doa3_costumes(root)
    if not _asset_on(root, "christie"):
        return "Restart the game to add DOA3 costumes."
    if not _asset_on(root, "costumes"):
        return "Restart the game to add Christie."
    if _doa3_supports_christie(path):
        return "Restart the game to add DOA3 costumes and Christie."
    return f"Restart the game to add DOA3 costumes. {CHRISTIE_REGION}"


def import_queued_extras(root, run=subprocess.call):
    """Import what queue_extras noted, again if it is already there. Failures warn; the game still starts.

    Call it under start_lock. A disc leaves the queue once its imports have ended, however they did: one that
    fails must not hold up every start. It stays when they were cut off, refused because the game runs, or
    lacked a package."""
    queued = _queued_extras(root)
    if not queued:
        return
    waits = "The queued disc imports once every DOA2U window is closed."
    try:
        if game_running(root):
            print(waits, flush=True)
            return
    except OSError as error:
        print(f"Warning: the queued disc import was skipped ({error}); the game still plays.", flush=True)
        return
    discs = {disc_id: Path(path) for disc_id, path in queued.items() if probe_disc(path) == disc_id}
    for disc_id in queued.keys() - discs.keys():
        print(f"Warning: the queued {disc_id.upper()} disc is gone or damaged; choose it again.", flush=True)
        _unqueue(root, disc_id, queued[disc_id])
    if not discs:
        return
    # Christie imports from both discs at once, so a queued DOA3 disc keeps the saved DOA4 one's throws.
    saved = remembered_discs(root, needed=EXTRA_ASSETS)
    known = {**saved, **discs}
    # A US DOA3 disc has costumes but no Christie: she still comes from a saved Japanese or European one.
    christie_doa3 = next((path for path in (known.get("doa3"), saved.get("doa3"))
                          if path and _doa3_supports_christie(path)), None)
    christie_discs = {**known, "doa3": christie_doa3}
    christie_refreshed_with_doa4 = False
    for disc_id in (key for key in EXTRA_ASSETS if key in known):
        for key, label, present, importer in DISCS_BY_ID[disc_id]["assets"]:
            sources = christie_discs if key.startswith("christie") else known
            source = sources[disc_id]
            # A newly added Christie can leave the saved DOA4 disc's costumes without hers.
            if key not in EXTRA_ASSETS[disc_id] or not _asset_on(root, key) or not source or (source != discs.get(disc_id) and present(root)):
                continue
            if key == "christie-slopes" and christie_refreshed_with_doa4 and present(root):
                continue
            print(f"Importing {label} from {source.name}; this takes a few minutes...", flush=True)
            try:
                if key == "christie-slopes" and source == discs.get(disc_id) and not christie_refreshed_with_doa4:
                    code = importer(root, source, run, sources, force=True)
                else:
                    code = importer(root, source, run, sources)
            except Exception as error:  # any that got out would stop every start
                code = error
            if code == 0 and key == "christie" and discs.get("doa4") is not None and sources.get("doa4") == discs.get("doa4"):
                christie_refreshed_with_doa4 = True
            if code == RUNNING_EXIT:
                print(waits, flush=True)
                return
            # Killed by a signal, or Windows' STATUS_CONTROL_C_EXIT.
            if isinstance(code, int) and (code < 0 or code == 0xC000013A):
                print(f"The {label} import was interrupted; it runs again at the next start.", flush=True)
                return
            if code == PACKAGES_EXIT:
                print(f"The {label} import needs a package it could not install; it runs again at the next start.",
                      flush=True)
                return
            if code:
                print(f"Warning: {label} import failed ({code}); the game still plays.", flush=True)
                if disc_id == "doa3" and key == "costumes":
                    try:
                        (Path(root) / FAILED_DOA3_COSTUMES).write_text(f"{source}\n", encoding="utf-8", newline="\n")
                    except OSError:
                        pass
                elif disc_id == "doax2" and not isinstance(code, int):
                    _note_doax2_import(root, source, 1)
        if disc_id in discs:
            remember_discs(root, {disc_id: discs[disc_id]})
            _unqueue(root, disc_id, queued[disc_id])


def _is_doaxbv_folder(path):
    """True when path is an extracted DOAXBV folder holding its swimsuit archives."""
    folder = Path(path)
    return (
        folder.is_dir()
        and resolve_disc_file(folder, "datahdd.afs") is not None
        and resolve_disc_file(folder, "datadvd.afs") is not None
        and resolve_disc_file(folder, "datahdd2.afs") is None
    )


def _has_swimsuit_archives(path):
    """True when a DOAXBV image or folder holds both archives Start Game needs."""
    if path.is_dir():
        return _is_doaxbv_folder(path)
    try:
        source = open_source(str(path))
    except (OSError, ValueError):
        return False
    try:
        return all(source.find(name) for name in ("datahdd.afs", "datadvd.afs"))
    except (OSError, ValueError):
        return False
    finally:
        source.close()


def doa5_folder(path):
    """The DOA5LR folder for `path` (the folder itself or its game.exe), else None."""
    folder = path.parent if path.name.lower() == "game.exe" else path
    return folder if (folder / "game.exe").is_file() else None


def _import_doa5_costumes(root, folder, run, out):
    """Only ever on request: every fighter's costumes take a while and several gigabytes."""
    disc_dir = _christie_disc_dir(root)
    if resolve_disc_file(disc_dir, "DOA2/datahdd2.afs") is None:
        print("Build the game first, then import DOA5 costumes.", file=out, flush=True)
        return 1
    print(f"Importing DOA5 costumes from {folder.name}...", file=out, flush=True)
    code = _publish_costumes(root, lambda _root: False, lambda: run_costume_import(root, run, [
        str(root / "tools" / "import_doa5_costumes.py"),
        str(folder),
        "--disc",
        str(disc_dir),
        "--christie-dir",
        str(root / "private" / "christie"),
        "--out",
        str(root / "mods"),
    ]))
    if code == 0:
        print("DOA5 costumes imported. Open Character Select to wear them.", file=out, flush=True)
    return code


def playstation_costumes(path):
    """(title, importer script) for a PlayStation or PlayStation 2 disc image, else None."""
    if path.suffix.lower() in (".cue", ".bin"):
        return "PlayStation DOA", "import_doa1ps1_costumes.py"
    try:
        with open(path, "rb") as image:
            image.seek(16 * 2048)
            volume = image.read(40)
    except OSError:  # a folder
        return None
    if volume[1:6] == b"CD001" and volume[8:19] == b"PLAYSTATION":
        return "DOA2: Hardcore", "import_doa2_costumes.py"
    return None


def _import_playstation_costumes(root, path, title, script, run, out):
    if not (root / "tools" / script).is_file():
        print(f"{title} costume importer is not available in this install.", file=out, flush=True)
        return 1
    disc_dir = _christie_disc_dir(root)
    if resolve_disc_file(disc_dir, "DOA2/datahdd2.afs") is None:
        print(f"Build the game first, then import {title} costumes.", file=out, flush=True)
        return 1
    print(f"Importing {title} costumes from {path.name}...", file=out, flush=True)
    code = _publish_costumes(root, lambda _root: False, lambda: run_costume_import(root, run, [
        str(root / "tools" / script), str(path), "--disc", str(disc_dir), "--out", str(root / "mods")]))
    if code == 0:
        print(f"{title} costumes imported. Open Character Select to wear them.", file=out, flush=True)
    return code


def import_costumes(root, path, *, run=subprocess.call, output=None):
    """Import DOA3, DOA4, DOA5LR (PC), DOAX2 or PlayStation DOA costumes, or save a DOAXBV disc for swimsuits."""
    root = Path(root)
    out = sys.stdout if output is None else output
    target = Path(path)
    if not target.exists():
        print(f"{path} was not found.", file=out, flush=True)
        return 1

    doa5 = doa5_folder(target)
    if doa5 is not None:
        if not extras_on(root, "addedCostumes"):
            print(COSTUMES_OFF, file=out, flush=True)
            return 1
        return _import_doa5_costumes(root, doa5.resolve(), run, out)

    playstation = playstation_costumes(target)
    if playstation is not None:
        if not extras_on(root, "addedCostumes"):
            print(COSTUMES_OFF, file=out, flush=True)
            return 1
        return _import_playstation_costumes(root, target.resolve(), *playstation, run, out)

    disc_id = probe_disc(target)
    if disc_id is None and _is_doaxbv_folder(target):
        disc_id = "doaxbv"
    elif disc_id is None and target.is_file():
        parent = target.parent
        if _is_doaxbv_folder(parent):
            disc_id = "doaxbv"
            target = parent
        else:
            parent_id = probe_disc(parent)
            if parent_id in ("doa3", "doa4", "doaxbv", "doax2"):
                disc_id = parent_id
                target = parent
    elif target.is_file() and target.suffix.lower() not in IMAGE_EXTENSIONS and disc_id in (
            "doa3", "doa4", "doaxbv", "doax2"):
        target = target.parent

    if disc_id not in ("doa3", "doa4", "doaxbv", "doax2"):
        print(
            "Choose a Dead or Alive (PlayStation), Dead or Alive 2: Hardcore, Dead or Alive 3, Dead or Alive 4, "
            "Dead or Alive Xtreme Beach Volleyball, or Dead or Alive Xtreme 2 disc, "
            "or game.exe in your Dead or Alive 5 Last Round folder.",
            file=out,
            flush=True,
        )
        return 1

    resolved = target.resolve()
    if disc_id == "doaxbv":
        # Start Game rejects a disc without both archives, so do not replace a working path with one.
        if not _has_swimsuit_archives(resolved):
            print(f"{resolved.name} is missing datahdd.afs or datadvd.afs.", file=out, flush=True)
            return 1
        path_file = root / "private" / "doaxbv-path.txt"
        path_file.parent.mkdir(parents=True, exist_ok=True)
        tmp_name = None
        try:
            with tempfile.NamedTemporaryFile(
                "w", dir=path_file.parent, prefix=".doaxbv-path.", suffix=".tmp",
                delete=False, encoding="utf-8", newline="\n",
            ) as tmp:
                tmp_name = tmp.name
                tmp.write(f"{resolved}\n")
                tmp.flush()
                os.fsync(tmp.fileno())
            os.replace(tmp_name, path_file)
            tmp_name = None
        finally:
            if tmp_name is not None:
                try:
                    os.unlink(tmp_name)
                except OSError:
                    pass
        # A swimsuit-only folder cannot supply the soundtrack, so keep the disc saved for that.
        if probe_disc(resolved) == "doaxbv":
            remember_discs(root, {"doaxbv": resolved})
        print(f"DOAXBV swimsuits disc set to {resolved.name}.", file=out, flush=True)
        return 0

    if disc_id == "doax2":
        retry_doax2_swimsuits(root)
        print(f"Importing DOAX2 swimsuits from {resolved.name}...", file=out, flush=True)
        code = _import_doax2_swimsuits(root, resolved, run)
        if code == 0:
            remember_discs(root, {"doax2": resolved})
            # The launchers show a line with this ending.
            print("DOAX2 costumes imported. Open Character Select to wear them.", file=out, flush=True)
        return code

    if not extras_on(root, "addedCostumes"):
        print(COSTUMES_OFF, file=out, flush=True)
        return 1
    # Her slope throws are converted from both discs.
    retry_doa4_imports(root, FAILED_DOA4 if disc_id == "doa4" else ("christie-slopes",))
    disc_dir = _christie_disc_dir(root)
    if resolve_disc_file(disc_dir, "DOA2/datahdd2.afs") is None:
        title = "DOA3" if disc_id == "doa3" else "DOA4"
        print(f"Build the game first, then import {title} costumes.", file=out, flush=True)
        return 1

    if disc_id == "doa3":
        if not _doa3_costumes_available(root):
            print("DOA3 costume importer is not available in this install.", file=out, flush=True)
            return 1
        print(f"Importing DOA3 costumes from {resolved.name}...", file=out, flush=True)
        code = _import_doa3_costumes(root, resolved, run, disc_dir=disc_dir)
        if code == 0:
            remember_discs(root, {"doa3": resolved})
            print("DOA3 costumes imported.", file=out, flush=True)
        return code

    if not _doa4_costumes_available(root):
        print("DOA4 costume importer is not available in this install.", file=out, flush=True)
        return 1
    print(f"Importing DOA4 costumes from {resolved.name}...", file=out, flush=True)
    code = _import_doa4_costumes(root, resolved, run)
    if code == 0:
        remember_discs(root, {"doa4": resolved})
        print("DOA4 costumes imported.", file=out, flush=True)
    return code


def main(argv=None):
    parser = argparse.ArgumentParser(description="Inspect or validate optional game images and folders.")
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument("--plan", action="store_true", help="Report imported, auto-found, and missing optional discs")
    group.add_argument("--check", nargs=2, metavar=("DISC_ID", "PATH"), help="Validate PATH as DISC_ID (doa3, doa4, doaxbv, doax2 or doad)")
    group.add_argument("--queue-extras", metavar="PATH", help="Import PATH's costumes and Christie when the game next starts")
    group.add_argument("--import-costumes", metavar="PATH", help="Import DOA3, DOA4, DOA5LR, DOAX2 or PlayStation DOA costumes or set a DOAXBV disc for swimsuits")
    parser.add_argument("--iso", type=Path, help="Reference Disc 2 ISO to search beside")
    fmt = parser.add_mutually_exclusive_group()
    fmt.add_argument("--json", action="store_true", help="Print plan as JSON")
    fmt.add_argument("--tsv", action="store_true", help="Print plan as tab-separated rows")
    args = parser.parse_args(argv)

    if args.queue_extras:
        try:
            print(queue_extras(ROOT, args.queue_extras))
        except (OSError, ValueError) as error:
            print(str(error))
            return 1
        return 0
    if args.import_costumes:
        return import_costumes(ROOT, args.import_costumes)

    if args.check:
        disc_id, path = args.check
        try:
            resolved = validate_disc(disc_id, path)
        except ValueError as error:
            print(str(error), file=sys.stderr)
            return 1
        print(str(resolved))
        return 0

    plan = plan_optional_discs(ROOT, reference_iso=args.iso)
    if args.json:
        print(json.dumps({"discs": plan}))
    elif args.tsv:
        for entry in plan:
            fields = [
                entry["id"],
                entry["title"],
                entry["summary"],
                "1" if entry["imported"] else "0",
                entry["found"] or "",
            ]
            print("\t".join(f.replace("\t", " ").replace("\r", " ").replace("\n", " ") for f in fields))
    else:
        for entry in plan:
            status = "imported" if entry["imported"] else (f"found: {entry['found']}" if entry["found"] else "missing")
            print(f"{entry['id']}: {status}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
