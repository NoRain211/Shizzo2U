# SPDX-License-Identifier: GPL-3.0-or-later
"""Play the game or run a bounded probe, preserving saves and private logs."""
import argparse
import contextlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import threading
import time
import uuid

from build_game import (ROOT, installed_version, on_steamos, program_manifest, runner_path,
                        selected_xbe, shader_cache)
import dedication_card as card_builder
from disc_source import resolve_disc_file
from extract_iso import redact_private, sha256
import optional_discs

RELAUNCH = 4  # runner exit code for XLaunchNewImage of the game's own XBE
# The archives check_hdd_install (0xf6cc0) expects on Z:, copied there by hdd_install_thread.
HDD_ARCHIVES = ("voice.afs", "datahdd.afs", "datahdd2.afs")


def prepare_disc(source, disc):
    if disc.exists():
        return
    staging = disc.with_name(disc.name + ".tmp")
    if staging.exists():
        shutil.rmtree(staging)  # Left by an interrupted first launch; holds no saves.
    staging.mkdir(parents=True)
    copying = False
    try:
        for path in source.rglob("*"):
            relative = path.relative_to(source)
            if relative.parts[0] == ".recomp-storage":
                continue
            if path.is_symlink() or getattr(path, "is_junction", lambda: False)():
                raise ValueError("Disc source contains a link")
            if path.is_file():
                destination = staging / relative
                destination.parent.mkdir(parents=True, exist_ok=True)
                try:
                    os.link(path, destination)
                except OSError:
                    if not copying:
                        print("This drive has no hardlinks, so the first launch copies the disc "
                              "(about 4 GB). This can take several minutes; keep this window open.",
                              flush=True)
                        copying = True
                    shutil.copyfile(path, destination)  # FAT32 and exFAT have no hardlinks.
    except BaseException:
        shutil.rmtree(staging)  # Holds only links or copies of the import, so no saves are lost.
        raise
    staging.rename(disc)


def seed_hdd_cache(disc):
    """Copy the disc archives the game would install to Z: on first boot.

    The game's own install streams them 32 KB at a time and holds the boot for
    minutes; with matching sizes, check_hdd_install accepts the cache at once.
    Copies, not hardlinks: the installer reopens a stale file with CREATE_ALWAYS.
    """
    cache = disc / ".recomp-storage/partition5"
    # Extracted discs name the folder DOA2; match any case so Linux finds it.
    folder = next((entry for entry in disc.iterdir() if entry.name.lower() == "doa2" and entry.is_dir()), None)
    if folder is None:
        return
    for name in HDD_ARCHIVES:
        source, target = folder / name, cache / name
        if not source.is_file() or (target.is_file() and target.stat().st_size == source.stat().st_size):
            continue
        cache.mkdir(parents=True, exist_ok=True)
        partial = target.with_name(name + ".tmp")
        shutil.copyfile(source, partial)
        partial.replace(target)


def screen_shape(text):
    """A "W:H" screen choice as the widescreen value: False for 4:3, else the
    shape, which the runner accepts from 4:3 to 4:1 (recomp-runtime/widescreen.h)."""
    width, colon, height = str(text).partition(":")
    if not (colon and width.isdigit() and height.isdigit() and int(height) > 0
            and 3 * int(width) >= 4 * int(height) and int(width) <= 4 * int(height)
            and int(width) <= 16384 and int(height) <= 16384):
        raise ValueError(f"Screen shape {text!r} must be W:H from 4:3 to 4:1")
    return False if 3 * int(width) == 4 * int(height) else f"{int(width)}:{int(height)}"


def _launcher_json():
    """Parsed private/launcher.json dict, or {} when missing/invalid."""
    try:
        data = json.loads((ROOT / "private/launcher.json").read_text(encoding="utf-8"))
        return data if isinstance(data, dict) else {}
    except (OSError, ValueError):
        return {}


def saved_settings():
    """The choices a launcher saved in private/launcher.json, as run() options."""
    saved = _launcher_json()
    if not saved:
        return {}
    options = {}
    if saved.get("game") in ("doa2u", "doa1u"):
        options["game"] = saved["game"]
    if saved.get("height") in (480, 720, 1080, 1440, 2160):
        options["resolution"] = saved["height"]
    if saved.get("msaa") in (1, 2, 4, 8, 16, 32):
        # Most GPUs stop at 8x; launchers before the cap saved up to 32x.
        options["msaa"] = min(saved["msaa"], 8)
    if saved.get("sharpen") in ("off", "low", "medium", "high"):
        options["sharpen"] = saved["sharpen"]
    lighting = saved.get("lighting")
    if lighting == "per-pixel":
        lighting = "original"
    if lighting in ("original", "realistic"):
        options["lighting"] = lighting
    if saved.get("shadows") in ("original", "map"):
        options["shadows"] = saved["shadows"]
    if saved.get("globalIllumination") in ("off", "ssgi", "rtgi"):
        options["gi"] = saved["globalIllumination"]
    if isinstance(saved.get("anisotropy"), bool):
        options["aniso"] = saved["anisotropy"]
    elif isinstance(saved.get("anisotropy"), int):
        options["aniso"] = saved["anisotropy"] >= 2  # older files hold the filter level
    if saved.get("fps") in (60, 120, 180, 240):
        options["fps"] = saved["fps"]
    if saved.get("textureDump") in ("png", "dds"):
        options["dump_textures"] = saved["textureDump"]
    for key, option in (("smaa", "smaa"), ("dlaa", "dlaa"), ("widescreen", "widescreen"),
                        ("vrr", "vrr"), ("skipIntro", "skip_intro"),
                        ("surround", "surround"), ("unlockAll", "unlock_all"), ("vulkan", "vulkan"),
                        ("d3d12", "d3d12"), ("freeCamera", "free_camera"), ("randomCpuCostumes", "random_cpu_costumes"),
                        ("uiUpscale", "ui_upscale"), ("menuCategories", "menu_categories")):
        if isinstance(saved.get(key), bool):
            options[option] = saved[key]
    # Direct3D 12 is SDL_GPU on another driver, so like the launchers it needs "vulkan" too.
    if options.get("d3d12") and not options.get("vulkan"):
        options["d3d12"] = False
    # Launchers since 16:10 save a "screen" shape instead of the widescreen flag.
    if isinstance(saved.get("screen"), str):
        try:
            options["widescreen"] = screen_shape(saved["screen"])
        except ValueError:
            pass
    return options


def doaxbv_disc():
    """The player's DOAXBV disc for the swimsuit switch: an .iso image or a
    folder holding datahdd.afs and datadvd.afs. From RECOMP_DOAXBV_DISC, then
    private/doaxbv-path.txt (the launchers' "Choose DOAXBV disc"), then a
    DOAXBV image or extracted folder placed in private/, then the disc of a
    doaxbv-re checkout beside this one; a found disc is remembered."""
    def suit_folder(path):
        # Ultimate's DOA2 folder has both archive names, plus a second HDD
        # archive. Older launches may already have remembered that folder.
        return (resolve_disc_file(path, "datahdd.afs") is not None
                and resolve_disc_file(path, "datadvd.afs") is not None
                and resolve_disc_file(path, "datahdd2.afs") is None)

    named = os.environ.get("RECOMP_DOAXBV_DISC")
    if named:
        path = Path(named)
        return path if not path.is_dir() or suit_folder(path) else None
    path_file = ROOT / "private" / "doaxbv-path.txt"

    def remember(path):
        try:
            path_file.parent.mkdir(parents=True, exist_ok=True)
            path_file.write_text(str(path), encoding="utf-8")
        except OSError:
            pass

    if path_file.is_file():
        try:
            lines = path_file.read_text(encoding="utf-8").splitlines()
        except (OSError, UnicodeDecodeError):
            lines = []
        remembered = lines[0].strip() if lines else ""
        if remembered and (Path(remembered).is_file() or suit_folder(Path(remembered))):
            return Path(remembered)
    for image in sorted((ROOT / "private").glob("*.iso")):
        name = image.name.lower()
        if "xtreme" in name or "doax" in name or "beach" in name:
            remember(image)
            return image
    sister = ROOT.parent / "doaxbv-re" / "private" / "disc"
    candidates = [
        *sorted((ROOT / "private").glob("*")),
        *sorted((ROOT / "private").glob("*/*")),
        sister,
        *sorted(sister.glob("*")),
    ]
    for candidate in candidates:
        if candidate.is_dir() and suit_folder(candidate):
            remember(candidate)
            return candidate
    return None


def suit_pack():
    """The suit recipes ship as recipes/doaxbv-suits.pack.gz (a copy in
    private/ is used only when that is missing); the runtime reads them
    unpacked, so unpack once into private/. The unpacked copy takes the archive's
    time, so an update always replaces it, even one packaged before it was unpacked."""
    pack = ROOT / "private" / "doaxbv-suits.pack"
    packed = next((p for p in (ROOT / "recipes" / "doaxbv-suits.pack.gz",
                               ROOT / "private" / "doaxbv-suits.pack.gz") if p.is_file()),
                  ROOT / "recipes" / "doaxbv-suits.pack.gz")
    # Read before unpacking, so an archive replaced meanwhile is unpacked next time.
    stamp = packed.stat().st_mtime if packed.is_file() else None
    # Copying a time can round it off slightly.
    if stamp is not None and (not pack.is_file() or abs(pack.stat().st_mtime - stamp) > 1):
        import gzip
        import tempfile
        pack.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.NamedTemporaryFile(dir=pack.parent, prefix=pack.name + ".", suffix=".tmp", delete=False) as tmp:
            staging = Path(tmp.name)
        try:
            with gzip.open(packed, "rb") as source, staging.open("wb") as target:
                shutil.copyfileobj(source, target)
            os.utime(staging, (stamp, stamp))
            staging.replace(pack)
        except BaseException:
            staging.unlink(missing_ok=True)
            raise
    return pack if pack.is_file() else None


def swimsuit_env():
    """Variables for the swimsuit switch: every DOA2U woman can wear her DOAXBV
    swimsuits, built from the player's own DOAXBV disc, and the DOAX2 ones and
    accessories tools/import_doax2_swimsuits.py converted."""
    env = {}
    disc = doaxbv_disc()
    if disc is not None:
        named_pack = os.environ.get("RECOMP_COSTUME_PACK")
        pack = Path(named_pack) if named_pack else suit_pack()
        if pack is not None:
            env = {"RECOMP_DOAXBV_DISC": str(disc), "RECOMP_COSTUME_PACK": str(pack)}
    doax2 = ROOT / "private" / "doax2-suits.pack"
    if doax2.is_file():
        env["RECOMP_DOAX2_PACK"] = str(doax2)
    accessories = ROOT / "private" / "doax2-accessories.pack"
    if env and accessories.is_file():
        env["RECOMP_DOAX2_ACCESSORIES"] = str(accessories)
    if env and _launcher_json().get("swimsuit_start_favorite"):
        env["RECOMP_COSTUME_START_FAVORITE"] = "1"
    return env


def swimsuits_enabled():
    """On unless the launcher turned it off."""
    return bool(_launcher_json().get("swimsuits", True))


def settings_env(env, cli, saved, swimsuits=None):
    """env with the runner's settings variables: the explicit (command line) choices in cli,
    over launcher.json's when saved. run() calls it again at each soft reset, so choices the
    game's PC SETTINGS page saved apply there while explicit ones stay. swimsuits is the
    --swimsuits override; None follows launcher.json when saved, so bounded probes stay fixed."""
    options = {name: value for name, value in saved_settings().items() if name in cli} if saved else {}
    options.update((name, value) for name, value in cli.items() if value is not None)
    env = dict(env)
    for name, option in (("RECOMP_D3D_WIDESCREEN", "widescreen"),
                         ("RECOMP_D3D_MSAA", "msaa"), ("RECOMP_D3D_SMAA", "smaa"), ("RECOMP_D3D_DLAA", "dlaa"),
                         ("RECOMP_D3D_ANISOTROPY", "aniso"),
                         ("RECOMP_AUDIO_SURROUND", "surround"), ("RECOMP_D3D_VRR", "vrr"),
                         ("RECOMP_FREE_CAMERA", "free_camera"),
                         ("RECOMP_RANDOM_CPU_COSTUMES", "random_cpu_costumes"),
                         ("RECOMP_UI_UPSCALE", "ui_upscale"), ("RECOMP_MENU_CATEGORIES", "menu_categories")):
        value = options.get(option)
        if value is not None:
            env[name] = value if isinstance(value, str) else str(int(value))
    if "dump_textures" in options:
        env["RECOMP_TEXTURE_DUMP"] = options["dump_textures"]
    if "sharpen" in options:
        env["RECOMP_D3D_SHARPEN"] = {"off": "0", "low": "0.3", "medium": "0.6", "high": "1.0"}[options["sharpen"]]
    if "lighting" in options:
        env["RECOMP_D3D_LIGHTING"] = options["lighting"]
    if "shadows" in options:
        env["RECOMP_D3D_SHADOWS"] = options["shadows"]
    if "gi" in options:
        env["RECOMP_D3D_GI"] = options["gi"]
    if "fps" in options:
        env["RECOMP_D3D_FPS"] = str(options["fps"])
    if "resolution" in options:
        env["RECOMP_D3D_SCALE"] = str(options["resolution"] / 480)
    for name, setting in (("RECOMP_ADDED_COSTUMES", "addedCostumes"), ("RECOMP_CHRISTIE", "christie")):
        if saved and not optional_discs.extras_on(ROOT, setting):
            env[name] = "0"
    use_swimsuits = swimsuits if swimsuits is not None else (saved and swimsuits_enabled())
    if swimsuits is False or (saved and not use_swimsuits):
        for key in ("RECOMP_DOAXBV_DISC", "RECOMP_COSTUME_PACK", "RECOMP_DOAX2_PACK", "RECOMP_DOAX2_ACCESSORIES",
                    "RECOMP_COSTUME_START_FAVORITE"):
            env.pop(key, None)
    elif use_swimsuits:
        env.pop("RECOMP_COSTUME_START_FAVORITE", None)
        for key, value in swimsuit_env().items():
            if key != "RECOMP_COSTUME_START_FAVORITE" and env.get(key):
                continue
            env[key] = value
    return env


def open_launcher():
    """Linux builds its settings screen beside the runner (tools/launcher_sdl.cpp);
    macOS runs tools/launcher_macos.swift from launcher.sh instead."""
    launcher = runner_path(ROOT).with_name("recomp_launcher")
    if not launcher.is_file():
        # Without a usable prebuilt launcher (tools/artifacts), only the game build makes this one.
        if not (ROOT / "private/program/receipt.json").is_file():
            raise ValueError('The game is not built yet. Build it from your own Disc 2 ISO with'
                             ' ./build_game.sh "/path/to/disc2.iso" (see docs/building.md)')
        raise ValueError(f"{launcher} is missing; rebuild with ./build_game.sh")
    return subprocess.run([str(launcher), str(ROOT)]).returncode == 0


def rebuild_after_update(receipt_path):
    """An update replaces the runtime source but not the runner built from it, so a
    release whose VERSION differs from the build's is built again, from the disc in
    private/play-disc, before it plays. A source checkout has no VERSION and rebuilds by hand."""
    version = installed_version(ROOT)

    def current():
        return version is None or json.loads(receipt_path.read_text(encoding="utf-8")).get("version") == version

    if current():
        return
    # A second start waits for the first one's build instead of building over it; the OS frees the lock on exit.
    # Both games share it, because one build makes both.
    with open(ROOT / "private/rebuild.lock", "w") as lock:
        if sys.platform == "win32":
            import errno
            import msvcrt
            waiting = False
            while True:
                try:
                    msvcrt.locking(lock.fileno(), msvcrt.LK_LOCK, 1)  # tries for about 10 s, then raises
                    break
                except OSError as error:
                    if error.errno not in (errno.EDEADLOCK, errno.EACCES):  # not the other start's lock
                        raise
                    if not waiting:
                        print("Another start is building the game; waiting for it to finish.", flush=True)
                        waiting = True
        else:
            import fcntl
            fcntl.flock(lock, fcntl.LOCK_EX)
        if current():
            return
        print(f"Updated to {version}: building the game again before it starts. This takes a few minutes.",
              flush=True)
        # SteamOS has no compiler; its script builds in the container that made the first build.
        command = ([str(ROOT / "build_steamdeck.sh")] if on_steamos()
                   else [sys.executable, str(ROOT / "tools/build_game.py")])
        if subprocess.call(command + ["--update"], cwd=ROOT):
            raise ValueError(f"The build after the update to {version} failed. Choose or drop your Disc 2 ISO"
                             " in the launcher; if that fails too, report its last line")
        if not current():  # the build finishes without DOA1U when only that game fails
            raise ValueError(f"This game did not build in the update to {version}, so its old build was not started."
                             " Report the build's warning")


def start_update_check(env):
    """Asks GitHub for a newer release on a daemon thread, so neither the game's start nor its exit waits for
    the network, and returns the thread. The runner reads the version from the file and shows it
    (recomp-runtime/host_notice.c). None in a source checkout or with the check turned off."""
    version = installed_version(ROOT)
    if version is None or env.get("RECOMP_UPDATE_CHECK") == "0" or _launcher_json().get("checkUpdates") is False:
        return None
    token = f"{os.getpid()}-{uuid.uuid4().hex[:12]}"
    notice = ROOT / "private" / f"update-notice-{token}.txt"
    partial = notice.with_suffix(".tmp")

    def check():
        try:
            import update
            release = update.newer(version, timeout=5)
            if release is not None:
                update.pick_asset(release["assets"])  # raises when the launcher has nothing to install here
                partial.write_text(release["tag_name"], encoding="utf-8")
                partial.replace(notice)
        except Exception:  # offline, rate limited or an odd answer: the next start asks again
            try:
                partial.unlink(missing_ok=True)
            except OSError:
                pass

    env.update(RECOMP_VERSION=version, RECOMP_UPDATE_NOTICE=str(notice))
    thread = threading.Thread(target=check, daemon=True)
    thread.start()
    return thread


def _can_write_pending_mods(label):
    try:
        import game_process
        running = game_process.game_running(ROOT)
    except (ImportError, OSError) as error:
        print(f"{label} skipped: could not check if the game is running ({error}); the game still plays.",
              file=sys.stderr, flush=True)
        return False
    if running:
        print(f"{label} skipped while another DOA2U instance is running; the game still plays.",
              file=sys.stderr, flush=True)
        return False
    return True


def _take_install_lock(held):
    """Enter the install lock into held, waiting out an import that has it. Returns the error that kept
    it away for 3 seconds: an antivirus lets go sooner, a read-only folder never does."""
    from game_process import christie_install_lock
    for wait in (0.5,) * 6 + (None,):
        try:
            held.enter_context(christie_install_lock(ROOT))
            return None
        except OSError as error:
            if wait is None:
                return error
            time.sleep(wait)


def sync_pending_doa3_costumes(disc):
    """Import missing DOA3 disc costumes from a remembered DOA3 source before boot.

    Covers DOA3 discs added via the in-game Jukebox (where mods/ cannot be written
    while the runner is live) as well as installs whose DOA3 receipt was invalidated.
    """
    if not optional_discs._doa3_costumes_available(ROOT):
        return
    if optional_discs._has_doa3_costumes(ROOT):
        return
    if resolve_disc_file(disc, "DOA2/datahdd2.afs") is None:
        return
    saved = optional_discs.remembered_discs(ROOT, needed=("doa3",)).get("doa3")
    if saved is None or optional_discs.doa3_costumes_failed(ROOT, saved):
        return
    if not _can_write_pending_mods("DOA3 costumes"):
        return
    print(f"Importing DOA3 costumes from {saved.name}...", flush=True)
    try:
        code = optional_discs._import_doa3_costumes(ROOT, saved, subprocess.call, disc_dir=disc)
    except OSError as error:
        print(f"DOA3 costumes skipped: {error}", file=sys.stderr, flush=True)
        return
    if code:
        print(f"DOA3 costumes import exited with {code}; the game still plays.", file=sys.stderr, flush=True)


def _doa4_import_pending(key, label, saved):
    """Whether to import label from the saved disc now: an import that failed is not repeated at each start."""
    if not optional_discs.doa4_import_failed(ROOT, key, saved):
        return True
    print(f"{label} skipped: the last import from {saved.name} failed. To try again, choose your DOA4 disc "
          "with Import Disc in the launcher or the game's Jukebox.", file=sys.stderr, flush=True)
    return False


def sync_pending_doax2_swimsuits():
    """Refresh an outdated DOAX2 swimsuit pack from a remembered DOAX2 disc before boot."""
    if optional_discs._has_doax2_swimsuits(ROOT):
        return
    saved = optional_discs.remembered_discs(ROOT, needed=("doax2",)).get("doax2")
    if saved is None:
        if (ROOT / optional_discs.DOAX2_PACK).is_file():
            print("DOAX2 swimsuits are from an older import; re-import your DOAX2 disc to include all seven "
                  "fighters, every exclusive suit and the accessories.", file=sys.stderr, flush=True)
        return
    if optional_discs.doax2_swimsuits_failed(ROOT, saved):
        return
    if not _can_write_pending_mods("DOAX2 swimsuits"):
        return
    print(f"Importing DOAX2 swimsuits from {saved.name}...", flush=True)
    try:
        code = optional_discs._import_doax2_swimsuits(ROOT, saved, subprocess.call)
    except OSError as error:
        print(f"DOAX2 swimsuits skipped: {error}", file=sys.stderr, flush=True)
        return
    if code:
        print(f"DOAX2 swimsuits import exited with {code}; the game still plays.", file=sys.stderr, flush=True)


def sync_pending_doa4_extras(disc):
    """Import missing DOA4 costumes and Christie slope throws from a remembered DOA4 source before boot.

    Covers DOA4 discs added via the in-game Jukebox (where mods/ and private/christie/
    cannot be updated while the runner is live) as well as invalidated DOA4 costume receipts.
    """
    costumes_needed = (optional_discs._doa4_costumes_available(ROOT)
                       and not optional_discs._has_doa4_costumes(ROOT))
    slopes_needed = not optional_discs._has_christie_slope_throws(ROOT)
    if not costumes_needed and not slopes_needed:
        return
    if resolve_disc_file(disc, "DOA2/datahdd2.afs") is None:
        return
    saved = optional_discs.remembered_discs(ROOT, needed=("doa4",)).get("doa4")
    if saved is None:
        return
    costumes_needed = costumes_needed and _doa4_import_pending("costumes", "DOA4 costumes", saved)
    slopes_needed = slopes_needed and _doa4_import_pending("christie-slopes", "DOA4 slope throws", saved)
    if not costumes_needed and not slopes_needed:
        return
    if not _can_write_pending_mods("DOA4 extras"):
        return
    if costumes_needed:
        print(f"Importing DOA4 costumes from {saved.name}...", flush=True)
        try:
            code = optional_discs._import_doa4_costumes(ROOT, saved, subprocess.call, disc_dir=disc)
        except OSError as error:
            print(f"DOA4 costumes skipped: {error}", file=sys.stderr, flush=True)
        else:
            if code:
                print(f"DOA4 costumes import exited with {code}; the game still plays.",
                      file=sys.stderr, flush=True)
    if slopes_needed:
        print(f"Importing Christie DOA4 slope throws from {saved.name}...", flush=True)
        try:
            code = optional_discs._import_christie_slope_throws(ROOT, saved, subprocess.call, disc_dir=disc)
        except OSError as error:
            print(f"DOA4 slope throws skipped: {error}", file=sys.stderr, flush=True)
        else:
            if code:
                print(f"DOA4 slope throws import exited with {code}; the game still plays.",
                      file=sys.stderr, flush=True)


def failure_message(headline, log_path=None):
    """The dialog text, as the Windows launcher words it: the play log's last lines and where it is."""
    headline = headline.replace("\x00", "\\x00")
    if log_path is None:
        return headline
    try:
        lines = log_path.read_text(encoding="utf-8", errors="replace").splitlines()[-20:]
    except OSError:
        lines = []
    sanitized = [line.replace("\x00", "\\x00")[:160] for line in lines]
    return "\n".join([headline, "", *sanitized, "",
                      f"Full log: {redact_private(str(log_path))}".replace("\x00", "\\x00")])


def wants_dialog(gui_errors, play):
    """A failure needs a window when no terminal shows it (Steam's Game Mode, a double-clicked
    script) or a launcher asked. Never in CI or without a desktop; DOA2U.exe has its own."""
    if sys.platform == "win32" or os.environ.get("CI"):
        return False
    if sys.platform != "darwin" and not (os.environ.get("DISPLAY") or os.environ.get("WAYLAND_DISPLAY")):
        return False
    return gui_errors or (play and (sys.stderr is None or not sys.stderr.isatty()))


def dialog_commands(title, message):
    """Command lines that show an error dialog, best first."""
    if sys.platform == "darwin":
        launchers = [ROOT / "private/launcher_macos"]
    else:
        launchers = [ROOT / "tools/artifacts/launcher-linux-x86_64", runner_path(ROOT).with_name("recomp_launcher")]
    commands = []
    for launcher in launchers:
        try:
            # One built before the flag existed would open its settings screen instead.
            if b"--error-dialog" in launcher.read_bytes():
                commands.append([str(launcher), "--error-dialog", title, message])
        except OSError:
            pass
    if sys.platform == "darwin":
        commands.append(["osascript", "-e", "on run argv",
                         "-e", "display alert (item 1 of argv) message (item 2 of argv) as critical",
                         "-e", "end run", title, message])
    else:
        commands.append(["zenity", "--error", "--no-markup", "--width=720", f"--title={title}", f"--text={message}"])
        commands.append(["kdialog", "--title", title, "--error", message])
    return commands


_ZENITY_STARTUP_ERRORS = (
    "cannot open display",
    "failed to open display",
    "unable to init server",
    "could not connect",
    "unknown option",
    "this option is not available",
    "error while loading shared libraries",
)


def _dialog_shown(command, result):
    if result.returncode == 0:
        return True
    tool = Path(command[0]).name
    if tool == "zenity" and result.returncode == 1:
        # Zenity returns 1 both when the player dismisses the dialog and when GTK cannot open the display.
        stderr = (result.stderr or "").lower() if isinstance(result.stderr, str) else ""
        return not any(marker in stderr for marker in _ZENITY_STARTUP_ERRORS)
    if tool == "kdialog" and result.returncode == 1:
        stderr = (result.stderr or "").lower() if isinstance(result.stderr, str) else ""
        return "could not connect" not in stderr and "cannot connect" not in stderr
    return False


def show_error(game, message):
    title = "Dead or Alive 1 Ultimate" if game == "doa1u" else "Dead or Alive 2 Ultimate"
    safe_message = message.replace("\x00", "\\x00")
    for command in dialog_commands(title, safe_message):
        try:
            result = subprocess.run(command, stderr=subprocess.PIPE, text=True, errors="replace")
            if _dialog_shown(command, result):
                return
        except OSError:
            pass
    print("No program could show the error dialog.", file=sys.stderr)


def run(seconds, start_polls=(), a_polls=(), isolated=False, buttons_polls=(), analog_polls=(),
        widescreen=None, msaa=None, smaa=None, sharpen=None, resolution=None, story_finale=False,
        skip_intro=False, unlock_all=True, surround=None, vrr=None, vulkan=False, d3d12=False,
        free_camera=None, random_cpu_costumes=None, hide_dedication=False,
        dump_textures=None, lighting=None, fps=None, saved=False, swimsuits=None, aniso=None, shadows=None, gi=None,
        ui_upscale=None, menu_categories=None, game="doa2u", analog_repeats=(), stop_milestone=None,
        probe=1, input_from_menu=False, gui_errors=False, dlaa=None):
    """saved: settings left as None take launcher.json's choices (settings_env).
    probe: which isolated play folder to use, so runners on one machine keep separate saves.
    gui_errors: show a failed game in a dialog."""
    if game not in ("doa2u", "doa1u"):
        raise ValueError(f"Game must be doa2u or doa1u, not {game!r}")
    if seconds is not None and seconds <= 0:
        raise ValueError("Probe duration must be positive")
    if msaa is not None and msaa not in (1, 2, 4, 8):
        raise ValueError("MSAA must be 1, 2, 4 or 8")
    if sharpen is not None and sharpen not in ("off", "low", "medium", "high"):
        raise ValueError("Sharpen must be off, low, medium or high")
    if lighting is not None and lighting not in ("original", "realistic"):
        raise ValueError("Lighting must be original or realistic")
    if shadows is not None and shadows not in ("original", "map"):
        raise ValueError("Shadows must be original or map")
    if gi is not None and gi not in ("off", "ssgi", "rtgi"):
        raise ValueError("Global illumination must be off, ssgi or rtgi")
    if fps is not None and fps not in (60, 120, 180, 240):
        raise ValueError("FPS must be 60, 120, 180 or 240")
    if resolution is not None and resolution not in (480, 720, 1080, 1440, 2160):
        raise ValueError("Resolution must be 480, 720, 1080, 1440 or 2160")
    cli = dict(widescreen=widescreen, msaa=msaa, smaa=smaa, sharpen=sharpen, resolution=resolution,
               surround=surround, vrr=vrr, free_camera=free_camera, random_cpu_costumes=random_cpu_costumes,
               dump_textures=dump_textures, lighting=lighting, fps=fps, aniso=aniso, shadows=shadows, gi=gi,
               ui_upscale=ui_upscale, menu_categories=menu_categories, dlaa=dlaa)
    env = os.environ.copy()
    # Direct3D 12 is a choice of SDL_GPU's driver, set for this child only.
    if d3d12 and sys.platform == "win32":
        env["SDL_GPU_DRIVER"] = "direct3d12"
    # The game's Rebind screen (Options, Controller) saves both files here.
    env["RECOMP_KEYBOARD_SETTINGS"] = str(ROOT / "private/keyboard.json")
    env["RECOMP_CONTROLLER_SETTINGS"] = str(ROOT / "private/controller.json")
    # The game's PC SETTINGS page saves the launchers' choices here.
    env["RECOMP_LAUNCHER_SETTINGS"] = str(ROOT / "private/launcher.json")
    # The Jukebox page's IMPORT DISC runs the launcher's importer with this Python.
    env["RECOMP_PYTHON"] = sys.executable
    env["RECOMP_SOUNDTRACK_IMPORT"] = str(ROOT / "tools/import_soundtrack.py")
    env["RECOMP_EXTRAS_IMPORT"] = str(ROOT / "tools/optional_discs.py")
    # The Jukebox reads the player's own MP3/WAV/FLAC files from user_music/.
    env.setdefault("RECOMP_USER_MUSIC", str(ROOT / "user_music"))
    # Both presenters keep compiled draw shaders here and load them at the next start.
    cache = shader_cache(ROOT)
    cache.mkdir(parents=True, exist_ok=True)
    env.setdefault("RECOMP_SHADER_CACHE", str(cache))
    if len(start_polls) > 4 or any(poll <= 0 or poll > 2**64 - 1 for poll in start_polls):
        raise ValueError("Start polls must be positive uint64 values, at most four")
    if len(a_polls) > 192 or any(poll <= 0 or poll > 2**64 - 1 for poll in a_polls):
        raise ValueError("A polls must be positive uint64 values, at most 192")
    if len(buttons_polls) > 1024 or any(poll <= 0 or poll > 2**64 - 1 or mask <= 0 or mask > 255
                                       for poll, mask in buttons_polls):
        raise ValueError("Button polls require positive uint64 polls and masks 1..255, at most 1024")
    if len(analog_polls) > 1024 or any(poll <= 0 or poll > 2**64 - 1 or index < 0 or index > 7
                                      for poll, index in analog_polls):
        raise ValueError("Analog polls require positive uint64 polls and indices 0..7, at most 1024")
    if len(analog_repeats) > 8 or any(first <= 0 or period <= 0 or last < first or last > 2**64 - 1
                                      or period > 2**64 - 1 or index < 0 or index > 7
                                      for first, period, last, index in analog_repeats):
        raise ValueError("Analog repeats require positive uint64 first, period and last polls, last not before"
                         " first, and indices 0..7, at most 8")
    if not 1 <= probe <= 8:
        raise ValueError("Probe must be 1..8")
    if game != "doa2u" and (stop_milestone is not None or input_from_menu):
        raise ValueError("Milestones and input from the menu need Dead or Alive 2 Ultimate")
    program_dir = ROOT / ("private/program-doa1u" if game == "doa1u" else "private/program")
    receipt_path = program_dir / "receipt.json"
    if not receipt_path.is_file():
        if game == "doa1u":
            try:
                selected_xbe("doa1u")
            except ValueError:
                raise ValueError("Dead or Alive 1 Ultimate is unavailable: no supported Doa1.xbe found"
                                 " on the imported disc") from None
            except (OSError, KeyError):
                pass
            raise ValueError('Dead or Alive 1 Ultimate is not built yet. Build it from your Disc 2 ISO and wait'
                             ' for "Build complete"; if it says "Build failed", report that line')
        raise ValueError('The game is not built yet. Build it from your Disc 2 ISO and wait for '
                         '"Build complete"; if it says "Build failed", report that line')
    rebuild_after_update(receipt_path)
    selected = selected_xbe() if game == "doa2u" else selected_xbe("doa1u")
    generated = program_dir / "generated"
    receipt = json.loads(receipt_path.read_text(encoding="utf-8"))
    if receipt["recipe"]["xbe_sha256"] != sha256(selected) or program_manifest(generated) != (
            receipt["manifest_sha256"], receipt["ebp_count"]):
        raise ValueError("Game or generated sources differ from the build receipt")
    # Direct3D 12 runs SDL_GPU too, so it needs the same runner as Vulkan.
    sdl_gpu = vulkan or d3d12
    runner = runner_path(ROOT, sdl_gpu) if game == "doa2u" else runner_path(ROOT, sdl_gpu, game="doa1u")
    use_sdl_gpu = sdl_gpu and sys.platform == "win32"
    expected = receipt.get("vulkan_runner_sha256" if use_sdl_gpu else "runner_sha256")
    if expected is None:
        raise ValueError("This build has no Vulkan renderer; build the game again" if use_sdl_gpu
                         else "This build has no runner; build the game again")
    if sha256(runner) != expected:
        raise ValueError("Runner differs from its successful build receipt")
    # A finale run clears Story, so it keeps its unlocks out of the player's saves.
    disc = ROOT / ("private/probe-disc" + (f"-{probe}" if probe > 1 else "")
                   if isolated or (story_finale and game == "doa2u") else "private/play-disc")
    prepare_disc(selected.parent, disc)
    if game == "doa2u":
        seed_hdd_cache(disc)
    # A play disc from another dump can spell the name in another case, which Linux tells apart. The exact name wins.
    xbe = min((path for path in disc.iterdir() if path.name.lower() == selected.name.lower()),
              key=lambda path: path.name != selected.name, default=disc / selected.name)
    if sha256(xbe) != sha256(selected):
        raise ValueError("Play disc belongs to a different game import")
    if game == "doa2u":
        card = ROOT / "private/dedication.bmp"
        photo = ROOT / "private/dedication-photo.jpg"
        # The launcher's Hide choice is in launcher.json, which the runner reads;
        # build the card anyway so PC SETTINGS can turn it back on in this run.
        if not hide_dedication and not card.is_file() and photo.is_file():
            try:
                card_builder.build(selected.parent, photo, card)
            except (ImportError, OSError, ValueError) as error:
                print(f"Dedication card skipped: {error}", file=sys.stderr)
        if hide_dedication:
            env.pop("RECOMP_DEDICATION_CARD", None)
        elif card.is_file():
            env["RECOMP_DEDICATION_CARD"] = str(card)
    logs = ROOT / ("private/play-logs" if seconds is None else "private/boot-logs")
    logs.mkdir(exist_ok=True)
    log_path = logs / (uuid.uuid4().hex[:8] + ".log")
    update_thread = None
    if seconds is None:
        print(f"Play session log={log_path}", flush=True)
        if not isolated:
            update_thread = start_update_check(env)
    try:
        with log_path.open("x", buffering=1, encoding="utf-8", errors="surrogateescape") as log:
            log.write(f"runner_sha256={sha256(runner)}\nprogram_manifest={receipt['manifest_sha256']}\n")
            log.flush()
            try:
                command = [str(runner), "--xbe", str(xbe), "--disc-root", str(disc)]
                if isolated:
                    command.append("--input-script-only")
                if game == "doa2u":
                    if story_finale:
                        command.append("--story-finale")
                    if skip_intro:
                        command.append("--skip-intro")
                    if not unlock_all:
                        command.append("--no-unlock-all")
                    if input_from_menu:
                        command.append("--input-from-menu")
                    if stop_milestone is not None:
                        command.extend(["--stop-on-milestone", stop_milestone])
                for poll in start_polls:
                    command.extend(["--input-start-pulse-at", str(poll)])
                for poll in a_polls:
                    command.extend(["--input-a-pulse-at", str(poll)])
                for poll, mask in buttons_polls:
                    command.extend(["--input-buttons-pulse-at", str(poll), str(mask)])
                for poll, index in analog_polls:
                    command.extend(["--input-analog-pulse-at", str(poll), str(index)])
                for repeat in analog_repeats:
                    command.extend(["--input-analog-pulse-every", *map(str, repeat)])
                code = RELAUNCH
                # The game's soft reset relaunches its own XBE; a fresh runner is that cold boot.
                while code == RELAUNCH:
                    with contextlib.ExitStack() as launch_lock:
                        try:
                            launch_lock.enter_context(optional_discs.start_lock(ROOT))
                        except OSError as error:
                            print(f"Start lock skipped: {error}; the game still plays.", file=sys.stderr, flush=True)
                        lock_error = None
                        if game == "doa2u" and not isolated:
                            with contextlib.ExitStack() as tried:  # the imports below take the lock themselves
                                lock_error = _take_install_lock(tried)
                            if lock_error is None:
                                optional_discs.import_queued_extras(ROOT)
                                sync_pending_doa3_costumes(disc)
                                sync_pending_doa4_extras(disc)
                                sync_pending_doax2_swimsuits()
                        lock_error = lock_error or _take_install_lock(launch_lock)
                        if lock_error is not None:
                            import game_process
                            if game_process.import_running(ROOT):
                                raise ValueError("a disc import or build is still running, and the game could load its "
                                                 "unfinished files. Wait until it is done, then try again")
                            print(f"Import lock skipped: {lock_error}; the game still plays. "
                                  "Unfinished disc imports wait for the next start.", file=sys.stderr, flush=True)
                        child = subprocess.Popen(command, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                                 env=settings_env(env, cli, saved, False if game == "doa1u" else swimsuits),
                                                 encoding="utf-8", errors="surrogateescape")
                    with child:
                        copy = threading.Thread(target=lambda: log.writelines(map(redact_private, child.stdout)))
                        copy.start()
                        try:
                            code = child.wait(timeout=seconds)
                        finally:
                            child.kill()  # no-op once it has exited
                            copy.join()
                    if seconds is not None:
                        break
            except subprocess.TimeoutExpired:
                log.write("\nprobe timed out; child process terminated\n")
                code = 124
    finally:
        if update_thread is not None and not update_thread.is_alive():
            notice_path = env.get("RECOMP_UPDATE_NOTICE")
            if notice_path:
                try:
                    Path(notice_path).unlink(missing_ok=True)
                except OSError:
                    pass
    print(f"exit={code} log={log_path}")
    # -2 and -15 are Ctrl+C and Steam's Exit game, not failures; 124 is a probe's own deadline.
    if gui_errors and code not in (0, RELAUNCH, 124, -2, -15):
        show_error(game, failure_message(f"The game stopped with exit code {code}.", log_path))
    return code


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    duration = parser.add_mutually_exclusive_group()
    duration.add_argument("--seconds", type=int, default=30)
    duration.add_argument("--play", action="store_true",
                          help="Play without a time limit; close the game window to exit")
    parser.add_argument("--widescreen", action=argparse.BooleanOptionalAction, default=None,
                        help="Use the game's native 16:9 camera and menus")
    parser.add_argument("--screen", type=screen_shape, metavar="W:H",
                        help="Widescreen in this shape, such as 16:10, 21:9 or 32:9 (4:3 to 4:1); 4:3 turns it off")
    parser.add_argument("--resolution", type=int, choices=(480, 720, 1080, 1440, 2160),
                        help="Render height: 480p, 720p, 1080p, 1440p or 4K; width follows aspect ratio")
    parser.add_argument("--msaa", type=int, choices=(1, 2, 4, 8),
                        help="MSAA samples (1 disables); falls back to GPU support")
    parser.add_argument("--smaa", action=argparse.BooleanOptionalAction, default=None,
                        help="Apply SMAA Ultra after MSAA resolve")
    parser.add_argument("--dlaa", action=argparse.BooleanOptionalAction, default=None,
                        help="Use NVIDIA DLAA instead of MSAA and SMAA (Windows, Direct3D 11, an RTX GPU and "
                             "NVIDIA's DLLs in dlss/; falls back to them)")
    parser.add_argument("--sharpen", choices=("off", "low", "medium", "high"),
                        help="Sharpens after anti-aliasing with AMD FidelityFX CAS")
    # Shortcuts made for older builds: --ao is ignored and per-pixel lighting is Original, as in saved settings.
    parser.add_argument("--ao", action=argparse.BooleanOptionalAction, default=None, help=argparse.SUPPRESS)
    parser.add_argument("--lighting", choices=("original", "realistic"),
                        type=lambda value: "original" if value == "per-pixel" else value,
                        help="Realistic lights characters and stages per pixel with smooth normals and realistic shading")
    parser.add_argument("--aniso", action=argparse.BooleanOptionalAction, default=None,
                        help="Apply 16x anisotropic filtering to 3D textures")
    parser.add_argument("--shadows", choices=("original", "map"),
                        help="Render a dynamic directional shadow map over stages and fighters")
    parser.add_argument("--gi", choices=("off", "ssgi", "rtgi"),
                        help="Global illumination: ssgi (all GPUs) or rtgi (Windows D3D11 + DXR 1.1; falls back to ssgi)")
    parser.add_argument("--ui-upscale", action=argparse.BooleanOptionalAction, default=None,
                        help="Redraw menus, fonts and the HUD larger with xBRZ")
    parser.add_argument("--menu-categories", action=argparse.BooleanOptionalAction, default=None,
                        help="Group the main menu's modes; --no-menu-categories lists them in one row as on the Xbox")
    parser.add_argument("--surround", action=argparse.BooleanOptionalAction, default=None,
                        help="Output 5.1 through the game's own surround mix")
    parser.add_argument("--vrr", action=argparse.BooleanOptionalAction, default=None,
                        help="Present for a G-SYNC or FreeSync display")
    parser.add_argument("--fps", type=int, choices=(60, 120, 180, 240),
                        help="Target display frame rate via native presenter interpolation (60 disables)")
    parser.add_argument("--random-cpu-costumes", action=argparse.BooleanOptionalAction, default=None,
                        help="Dress CPU opponents in random unlocked costumes (offline)")
    parser.add_argument("--vulkan", action=argparse.BooleanOptionalAction, default=None,
                        help="Windows: render through Vulkan (SDL_GPU) instead of Direct3D 11")
    parser.add_argument("--d3d12", action=argparse.BooleanOptionalAction, default=None,
                        help="Windows: render through Direct3D 12 (SDL_GPU) instead of Direct3D 11")
    parser.add_argument("--free-camera", action=argparse.BooleanOptionalAction, default=None,
                        help="Allow the free camera: F1, ` or a right-stick click takes it (docs/free-camera.md)")
    parser.add_argument("--swimsuits", action=argparse.BooleanOptionalAction, default=None,
                        help="Let the women wear their DOAXBV swimsuits, built from your own DOAXBV disc")
    parser.add_argument("--input-start-pulse-at", type=int, action="append", default=[])
    parser.add_argument("--input-a-pulse-at", type=int, action="append", default=[])
    parser.add_argument("--input-buttons-pulse-at", type=int, nargs=2, action="append", default=[],
                        metavar=("POLL", "MASK"), help="Press a digital button mask (decimal)")
    parser.add_argument("--isolated", action="store_true",
                        help="Use separate probe saves and ignore physical input")
    parser.add_argument("--input-analog-pulse-at", type=int, nargs=2, action="append", default=[],
                        metavar=("POLL", "INDEX"), help="Press A/B/X/Y/Black/White/LTrig/RTrig (0..7)")
    parser.add_argument("--input-analog-pulse-every", type=int, nargs=4, action="append", default=[],
                        metavar=("FIRST", "PERIOD", "LAST", "INDEX"),
                        help="Press that button at poll FIRST and every PERIOD polls through LAST")
    parser.add_argument("--input-from-menu", action="store_true",
                        help="Open the main menu first and count the scripted polls from there")
    parser.add_argument("--stop-on-milestone", metavar="NAME[:COUNT]",
                        help="Exit 0 when the game reaches this milestone, the COUNTth time (docs/bring-up.md)")
    parser.add_argument("--probe", type=int, default=1, metavar="N",
                        help="With --isolated: use separate probe save folder N (1..8)")
    parser.add_argument("--story-finale", action="store_true",
                        help="Debug: Story skips to its last fights with each CPU at 1 life")
    parser.add_argument("--skip-intro", action="store_true",
                        help="Skip the logo and opening movies at boot")
    parser.add_argument("--no-unlock-all", dest="unlock_all", action="store_false",
                        help="Leave character and costume unlocks to play, for acceptance runs")
    parser.add_argument("--no-dedication-card", action="store_true",
                        help="Hide the staff roll's dedication card for this run")
    parser.add_argument("--dump-textures", choices=("png", "dds"), metavar="{png,dds}",
                        help="Write each game texture once to textures/dumps as PNG or DDS")
    parser.add_argument("--game", choices=("doa2u", "doa1u"), default=None,
                        help="Game title to launch (default: saved choice or doa2u)")
    parser.add_argument("--saved", action="store_true",
                        help="Use the choices saved by the launcher in private/launcher.json")
    parser.add_argument("--launcher", action="store_true",
                        help="Open the Linux settings screen first, then play with its choices")
    parser.add_argument("--gui-errors", action="store_true",
                        help="macOS and Linux: show a failed game in a dialog (launcher.sh passes this)")
    args = parser.parse_args()
    gui_errors = wants_dialog(args.gui_errors or args.launcher, args.play)
    game = args.game
    if args.ao:
        print("--ao was removed and is ignored; use --gi ssgi for contact shading", file=sys.stderr)
    try:
        if args.launcher and not open_launcher():
            raise SystemExit(0)
        use_saved = args.saved or args.launcher
        saved = saved_settings() if use_saved else {}
        game = args.game or saved.get("game", "doa2u")
        # run() merges the settings it forwards to the runner over launcher.json itself (settings_env).
        raise SystemExit(run(None if args.play else args.seconds, args.input_start_pulse_at,
                             args.input_a_pulse_at, args.isolated, args.input_buttons_pulse_at,
                             args.input_analog_pulse_at,
                             args.screen if args.screen is not None else args.widescreen,
                             args.msaa, args.smaa, args.sharpen, args.resolution, args.story_finale,
                             args.skip_intro or saved.get("skip_intro", False),
                             args.unlock_all and saved.get("unlock_all", True),
                             args.surround, args.vrr,
                             bool(args.vulkan if args.vulkan is not None else saved.get("vulkan")),
                             # An explicit --vulkan or --no-vulkan replaces a saved Direct3D 12 choice.
                             bool(args.d3d12 if args.d3d12 is not None
                                  else args.vulkan is None and saved.get("d3d12")),
                             args.free_camera, args.random_cpu_costumes, args.no_dedication_card,
                             args.dump_textures, lighting=args.lighting, fps=args.fps, saved=use_saved,
                             swimsuits=args.swimsuits, aniso=args.aniso, shadows=args.shadows, gi=args.gi,
                             ui_upscale=args.ui_upscale, menu_categories=args.menu_categories,
                             game=game,
                             analog_repeats=args.input_analog_pulse_every, stop_milestone=args.stop_on_milestone,
                             probe=args.probe, input_from_menu=args.input_from_menu, gui_errors=gui_errors, dlaa=args.dlaa))
    except (OSError, ValueError, KeyError, subprocess.SubprocessError) as error:
        print(f"Cannot run game: {error}", file=sys.stderr)
        if gui_errors:
            show_error(game, f"Cannot run game: {redact_private(str(error))}")
        raise SystemExit(1)
