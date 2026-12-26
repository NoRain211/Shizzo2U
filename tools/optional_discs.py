#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Discover, prompt for, and import optional Dead or Alive disc assets during a build.

Used by tools/build_game.py and the Windows, macOS and Linux/Steam Deck launchers so every
entry point shares one fast, targeted search and one extensible per-disc asset registry.
"""
import argparse
import ctypes
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

from disc_source import detect, open_source, resolve_disc_file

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


def _christie_available(root):
    return (Path(root) / "tools" / "import_christie.py").is_file()


def _christie_disc_dir(root):
    root = Path(root)
    for rel in ("private/play-disc", "private/imported-disc/disc"):
        candidate = root / rel
        if (candidate / "DOA2.xbe").is_file():
            return candidate
    return root / "private" / "play-disc"


_CHRISTIE_CORE_FILES = ("christie.bin", "voice.afs", "cos00.xpr")
_CHRISTIE_PAIR_THROW_FILES = ("tag_ch.mot", "tag_hc.mot", "helena_cameras.bin")


def _has_christie_core(root):
    out = Path(root) / "private" / "christie"
    return all((out / name).is_file() for name in _CHRISTIE_CORE_FILES)


def _christie_current(root):
    """True when christie.bin is the one this version's importer writes."""
    import import_christie

    try:
        data = (Path(root) / "private" / "christie" / "christie.bin").read_bytes()
    except OSError:
        return True  # the importer could not replace an unreadable file either
    return hashlib.sha256(data).hexdigest() in (
        import_christie.RESULTS["christie.bin"], import_christie.RESULTS_DOA4["christie.bin"])


def _has_christie(root):
    if not _christie_available(root):
        return True
    out = Path(root) / "private" / "christie"
    return (_has_christie_core(root) and all((out / name).is_file() for name in _CHRISTIE_PAIR_THROW_FILES)
            and _christie_current(root))


def _has_christie_slope_throws(root):
    if not _christie_available(root) or not _has_christie_core(root):
        return True
    return (Path(root) / "private" / "christie" / "edges.bin").is_file()


DOA3_COSTUMES_RECEIPT = ".doa3-costumes.json"
DOA3_COSTUMES_LAYOUT = 5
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
    return (Path(root) / "tools" / "import_doa3_costumes.py").is_file()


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


DOA4_COSTUMES_RECEIPT = ".doa4-costumes.json"
DOA4_COSTUMES_LAYOUT = 5


def _doa4_costumes_available(root):
    return (Path(root) / "tools" / "import_doa4_costumes.py").is_file()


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
    return run([sys.executable, str(Path(root) / "tools" / "import_soundtrack.py"), str(disc_path)])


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
    doa4 = (all_discs or {}).get("doa4") or remembered_discs(root, needed=("doa4",)).get("doa4")
    if doa4:
        cmd.extend(["--doa4", str(doa4)])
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


def _import_christie_slope_throws(root, disc_path, run, all_discs=None):
    if not _christie_available(root) or _has_christie_slope_throws(root):
        return 0
    doa3 = (all_discs or {}).get("doa3")
    if not doa3:
        settings, _readable = _read_settings(root)
        saved = settings.get("doa3_source")
        if isinstance(saved, str) and saved.strip() and probe_disc(saved) == "doa3":
            doa3 = Path(saved).resolve()
    if not doa3:
        return 0
    return run([
        sys.executable,
        str(Path(root) / "tools" / "import_christie.py"),
        str(doa3),
        "--doa4",
        str(disc_path),
        "--disc",
        str(_christie_disc_dir(root)),
    ])


def ensure_numpy(run):
    """Install a prebuilt NumPy wheel for costume conversion if needed."""
    try:
        import numpy  # noqa: F401
        return True
    except ImportError:
        pass
    print("Installing NumPy for DOA3 and DOA4 costumes...", flush=True)
    if run([sys.executable, "-m", "pip", "install", "--only-binary", "numpy", "numpy>=2.2.0"]):
        print("Could not install NumPy. Check the pip error above. The game still plays.", flush=True)
        return False
    return True


def run_costume_import(root, run, args):
    # POSIX installs keep build packages in private/venv; an update, rebuild without
    # an ISO, or Jukebox/saved-disc import may reach costume conversion before NumPy
    # is installed there. Never pip-install into an unrelated Python environment.
    if (sys.platform != "win32" and sys.prefix != sys.base_prefix
            and Path(sys.prefix).resolve() == (Path(root) / "private/venv").resolve()):
        if not ensure_numpy(run):
            return 1
    return run([sys.executable, *args])


def _import_doa3_costumes(root, disc_path, run, _all_discs=None, *, disc_dir=None):
    if not _doa3_costumes_available(root):
        return 0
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
    return code


def _import_doa4_costumes(root, disc_path, run, _all_discs=None):
    if not _doa4_costumes_available(root):
        return 0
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
        str(_christie_disc_dir(root)),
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
        return 1
    return code


def _disc_summary(root, spec):
    christie = _christie_available(root)
    doa3_costumes = _doa3_costumes_available(root)
    doa4_costumes = _doa4_costumes_available(root)
    if spec["id"] == "doa3":
        parts = ["DOA3 soundtrack"]
        if christie:
            parts.append("playable Christie")
        if doa3_costumes:
            parts.append("DOA3 costumes")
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


def remember_discs(root, discs):
    """Save chosen or discovered optional source paths in private/launcher.json."""
    if not discs:
        return False

    def mutate(settings):
        changed = False
        for disc_id, path in discs.items():
            spec = DISCS_BY_ID.get(disc_id)
            if spec and path:
                text = str(path)
                if settings.get(spec["settings_key"]) != text:
                    settings[spec["settings_key"]] = text
                    changed = True
        return changed

    return _update_settings(root, mutate)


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
    except (OSError, ValueError):
        return None
    try:
        return detect(source)
    except (OSError, ValueError):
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


def remembered_discs(root, needed=None, *, steam_home=None):
    """Return validated optional disc paths remembered in private/launcher.json."""
    root = Path(root)
    remaining = set(DISCS_BY_ID if needed is None else needed) & set(DISCS_BY_ID)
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


def discover_discs(root, reference_iso=None, needed=None, *, max_dirs=400, steam_home=None):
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
        if kind in remaining:
            found[kind] = Path(path).resolve()
            remaining.remove(kind)

    # 1. Remembered paths from private/launcher.json.
    for disc_id, resolved in remembered_discs(root, needed=remaining, steam_home=steam_home).items():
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
                or ("doad" in remaining and any(e.name.lower() == "sound" for e in sub_entries))):
            kind = probe_disc(directory)
            if kind in remaining:
                found[kind] = Path(directory).resolve()
                remaining.remove(kind)
            if kind is not None:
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
    discovered = discover_discs(root, reference_iso=reference_iso, needed=needed) if (auto_search and needed) else {}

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
    """Interactively prompt in a terminal for any optional disc not yet imported or found.

    Returns {disc_id: Path} of discs ready to import (combining auto-found and newly added).
    """
    out = sys.stdout if output is None else output
    selected = {}
    for entry in plan:
        if entry["imported"]:
            continue
        if entry["found"]:
            selected[entry["id"]] = Path(entry["found"])
            if entry["source"] == "found":
                print(f"Found {entry['title']} disc: {entry['found']}", file=out, flush=True)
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


def import_costumes(root, path, *, run=subprocess.call, output=None):
    """Import DOA3 or DOA4 costumes, or save a DOAXBV disc for swimsuits."""
    root = Path(root)
    out = sys.stdout if output is None else output
    target = Path(path)
    if not target.exists():
        print(f"{path} was not found.", file=out, flush=True)
        return 1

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
            if parent_id in ("doa3", "doa4", "doaxbv"):
                disc_id = parent_id
                target = parent
    elif target.is_file() and target.suffix.lower() not in IMAGE_EXTENSIONS and disc_id in ("doa3", "doa4", "doaxbv"):
        target = target.parent

    if disc_id not in ("doa3", "doa4", "doaxbv"):
        print(
            "Choose a Dead or Alive 3, Dead or Alive 4, or Dead or Alive Xtreme Beach Volleyball disc.",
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
            saved_doa3 = remembered_discs(root, needed=("doa3",)).get("doa3")
            if (
                saved_doa3 is None
                or not _doa3_supports_christie(saved_doa3)
                or _doa3_supports_christie(resolved)
            ):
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
    group.add_argument("--check", nargs=2, metavar=("DISC_ID", "PATH"), help="Validate PATH as DISC_ID (doa3, doa4, doaxbv or doad)")
    group.add_argument("--import-costumes", metavar="PATH", help="Import DOA3/DOA4 costumes or set a DOAXBV disc for swimsuits")
    parser.add_argument("--iso", type=Path, help="Reference Disc 2 ISO to search beside")
    fmt = parser.add_mutually_exclusive_group()
    fmt.add_argument("--json", action="store_true", help="Print plan as JSON")
    fmt.add_argument("--tsv", action="store_true", help="Print plan as tab-separated rows")
    args = parser.parse_args(argv)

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
