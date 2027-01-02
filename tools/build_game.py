# SPDX-License-Identifier: GPL-3.0-or-later
"""Lift the privately selected game executable and build its native runner."""
import argparse
import contextlib
from concurrent.futures import ThreadPoolExecutor
import errno
import hashlib
import http.client
import importlib.util
import json
import os
import re
from pathlib import Path
import shutil
import stat
import subprocess
import sys
import tempfile
import threading
import time
import uuid
import zipfile

from optional_discs import (
    OPTIONAL_DISCS,
    _disc_can_import_any,
    disc_partially_imported,
    discover_discs,
    ensure_numpy,
    extras_on,
    import_optional_assets,
    mark_skipped_discs,
    plan_optional_discs,
    prompt_missing_discs,
    remember_discs,
    remembered_discs,
    retry_doax2_swimsuits,
    run_costume_import,
    saved_game_source,
    skipped_discs,
)
from disc_source import Xdvdfs, resolve_disc_file
from extract_iso import check_path, extract, find_on_path, redact_private, run_logged, sha256
from build_prerequisites import (ensure_linux_sdl3_cache, ensure_windows_sdl3_cache, extract_xiso, fetch_verified,
                                 ffmpeg, find_windows_sdl3_cache, llvm_mingw, mediafire_link, ninja,
                                 prefetch_cmake_downloads)
from game_process import RUNNING_MESSAGE, costume_publish_guard, refuse_if_running

ROOT = Path(__file__).resolve().parents[1]
LIFTER = ROOT / "tools/xboxrecomp"
XBE_SHA256 = "30d5bd3ff363afb72ea4d5058537013e284df0930f1921d345aeaf44af288a0c"
# Disc 1 and Disc 2 retail USA Doa1.xbe SHA-256 digests.
DOA1U_XBE_SHA256S = frozenset({
    "938b6017aecbecacec39ddee93c8faa91d2fbacd972a317606ee7562c7653108",  # Disc 2
    "8d4c14a7443f6d3aca4577fde7759abbb9863aeb97833f7f8af0054b59d40787",  # Disc 1
})
CAPSTONE = "5.0.7"
PILLOW = "12.2.0"  # minimum; run_game.py builds the optional dedication card with it
# The generated program the runtime was validated against. Changing the lifter
# pin or the function list in tools/doa2u/functions changes it; regenerate and update both.
PROGRAM_SHA256 = "0f58187ddf32c40ef54226a3a804929e35b4344b3a7c2e92a3eec95cab6e9b9e"
PROGRAM_EBP = 0
PROGRAM_SPLIT = 250
# The disassembler's function list, minus call edges the lift does not need, so players skip disassembly.
FUNCTIONS = ROOT / "tools/doa2u/functions"
DOA1U_FUNCTIONS = ROOT / "tools/doa1u/functions"
# Seconds and output lines each step took in the validated build; they pace the progress bar.
# The build starts every generated file at once, so the compile advances by time alone.
STEPS = {"xbe-parser": (5, 253), "disasm": (1440, 33), "lift": (60, 0),
         "configure": (20, 20), "build": (65, 0)}
LABELS = {"xbe-parser": "Reading the executable", "disasm": "Disassembling",
          "lift": "Translating to C", "configure": "Configuring", "build": "Compiling"}


def build_fraction(plan, finished, lines, elapsed):
    """Share of the planned steps done: finished ones plus the current one's output or time."""
    total = sum(STEPS[step][0] for step in plan)
    done = sum(STEPS[step][0] for step in plan[:finished])
    if finished < len(plan):
        seconds, expected = STEPS[plan[finished]]
        # Time alone stops short of the step's end, so a slower PC waits on real output.
        share = min(elapsed / seconds, 0.95)
        done += seconds * min(max(lines / expected, share) if expected else share, 0.99)
    return done / total


def failure_excerpt(lines, size=20):
    """The log's end, led by the first error when it lies earlier: CMake prints its cause before a long help."""
    end = max(len(lines) - size, 0)
    first = next((i for i, line in enumerate(lines[:end]) if "error" in line.lower()), None)
    if first is None:
        return lines[end:]
    if first + size >= end:
        return lines[first:]
    return [*lines[first:first + size], "...", *lines[end:]]


class Progress:
    """One console bar across the build steps; each step's output still goes to its log."""

    def __init__(self, plan):
        self.plan, self.finished, self.lines = plan, 0, 0
        self.start = self.step_start = time.monotonic()

    def draw(self):
        now = time.monotonic()
        share = build_fraction(self.plan, self.finished, self.lines, now - self.step_start)
        label = LABELS[self.plan[min(self.finished, len(self.plan) - 1)]]
        minutes, seconds = divmod(int(now - self.start), 60)
        print(f"\r[{'#' * int(share * 30):<30}] {share:4.0%}  {label:<22} {minutes:02d}:{seconds:02d} elapsed",
              end="", flush=True)

    def count_line(self):
        self.lines += 1

    def tick(self, stop):
        while not stop.wait(1):
            self.draw()

    def run(self, args, log_path, cwd=None):
        if sys.stdout.isatty():
            self.run_with_bar(args, log_path, cwd)
        else:
            run_logged(args, log_path, cwd)
            self.finished += 1

    def run_with_bar(self, args, log_path, cwd):
        stop = threading.Event()
        ticker = threading.Thread(target=self.tick, args=(stop,), daemon=True)
        self.draw()
        ticker.start()
        try:
            run_logged(args, log_path, cwd, on_line=self.count_line)
        except subprocess.CalledProcessError:
            stop.set()
            ticker.join()
            excerpt = failure_excerpt(log_path.read_text(encoding="utf-8", errors="replace").splitlines())
            print(f"\n{LABELS[self.plan[self.finished]]} failed. Excerpt of {log_path}:", *excerpt, sep="\n")
            raise
        finally:
            stop.set()
            ticker.join()
        self.finished, self.lines, self.step_start = self.finished + 1, 0, time.monotonic()
        self.draw()
        if self.finished == len(self.plan):
            print()


def _validated_private_xbe(rel_path, expected_sha256):
    xbe = (ROOT / rel_path).resolve(strict=True)
    if not xbe.is_relative_to((ROOT / "private").resolve()) or not xbe.is_file():
        raise ValueError("Selected executable must be a file under private/")
    if sha256(xbe) != expected_sha256:
        raise ValueError("Selected executable differs from its private identity receipt")
    return xbe


def selected_xbe(game="doa2u"):
    target = json.loads((ROOT / "private/target.json").read_text(encoding="utf-8"))
    if game == "doa2u":
        return _validated_private_xbe(target["xbe_path"], target["xbe_sha256"])
    if game == "doa1u":
        if "doa1u_xbe_path" in target and "doa1u_xbe_sha256" in target:
            return _validated_private_xbe(target["doa1u_xbe_path"], target["doa1u_xbe_sha256"])
        # An older receipt names only DOA2.xbe. Only the importer writes it: a launch holds no build lock.
        disc = _validated_private_xbe(target["xbe_path"], target["xbe_sha256"]).parent
        for candidate in sorted(p for p in disc.iterdir() if p.is_file() and p.suffix.lower() == ".xbe"):
            if sha256(candidate) in DOA1U_XBE_SHA256S:
                return candidate.resolve()
        raise ValueError("No supported Dead or Alive 1 Ultimate (Xbox, USA) executable found")
    raise ValueError(f"Unsupported game {game!r}")


def use_windows_newlines(generated):
    """PROGRAM_SHA256 authenticates the lifter's Windows output, which Python
    writes with CRLF line endings; other hosts write LF, so match those bytes."""
    if sys.platform == "win32":
        return
    for path in generated.iterdir():
        if path.is_file():
            data = path.read_bytes()
            converted = data.replace(b"\r\n", b"\n").replace(b"\n", b"\r\n")
            # runtime-sources hard-links these files, so a rewrite would recompile them.
            if converted != data:
                path.write_bytes(converted)


def linux_compilers():
    """Clang for the generated program, as on Windows and macOS: on the largest chunk
    it takes half GCC 13's memory (0.3 GB, not 0.6 GB) and less than half the time.
    CC or CXX in the environment, or no clang on PATH, keeps CMake's own choice."""
    if os.environ.get("CC") or os.environ.get("CXX"):
        return None
    c, cxx = shutil.which("clang"), shutil.which("clang++")
    return (c, cxx) if c and cxx else None


def available_memory():
    """Bytes the build can take: MemAvailable on Linux, within a container's cgroup
    limit, and half the RAM elsewhere."""
    memory = None
    try:
        with open("/proc/meminfo", encoding="ascii") as meminfo:
            memory = next(int(line.split()[1]) * 1024 for line in meminfo if line.startswith("MemAvailable:"))
    except (OSError, ValueError, IndexError, StopIteration):
        pass
    if memory is None:
        try:
            return os.sysconf("SC_PHYS_PAGES") * os.sysconf("SC_PAGE_SIZE") // 2
        except (AttributeError, OSError, ValueError):
            return None
    # cgroup v2, then v1; "max" or a missing file means no limit. Usage counts the
    # page cache, so take out the inactive part, as Docker does.
    for folder, limit, usage, cache in (("/sys/fs/cgroup", "memory.max", "memory.current", "inactive_file"),
                                        ("/sys/fs/cgroup/memory", "memory.limit_in_bytes",
                                         "memory.usage_in_bytes", "total_inactive_file")):
        try:
            with open(f"{folder}/{limit}", encoding="ascii") as limit_file, \
                    open(f"{folder}/{usage}", encoding="ascii") as usage_file:
                cap, used = int(limit_file.read()), int(usage_file.read())
        except (OSError, ValueError):
            continue
        try:
            with open(f"{folder}/memory.stat", encoding="ascii") as stat:
                used -= next(int(line.split()[1]) for line in stat if line.split()[0] == cache)
        except (OSError, ValueError, IndexError, StopIteration):
            pass
        memory = min(memory, max(0, cap - used))
    return memory


def drop_stale_cache(build_dir, compiler, generator=None):
    """CMake keeps a cache's first compiler and generator, so drop a cache that
    names another one (and stale Makefile / FetchContent subbuild metadata when
    changing generators)."""
    def matches(path, var, value):
        return bool(re.search(rf"^{var}:\w+={re.escape(value)}$",
                              path.read_text(encoding="utf-8", errors="replace"), re.M))

    cache = build_dir / "CMakeCache.txt"
    deps = build_dir / "_deps"
    if cache.is_file():
        if compiler and not matches(cache, "CMAKE_C_COMPILER", compiler):
            cache.unlink()
            return
        if generator and not matches(cache, "CMAKE_GENERATOR", generator):
            cache.unlink()
            shutil.rmtree(build_dir / "CMakeFiles", ignore_errors=True)
            shutil.rmtree(deps, ignore_errors=True)
            return
    # A failed 0.7.0 upgrade already dropped the root cache (or rewrote it with
    # Ninja) while leaving old MinGW Makefiles caches in _deps/*-subbuild.
    if generator and deps.is_dir() and any(
            not matches(sub_cache, "CMAKE_GENERATOR", generator)
            for sub_cache in deps.glob("*/CMakeCache.txt")):
        cache.unlink(missing_ok=True)
        shutil.rmtree(build_dir / "CMakeFiles", ignore_errors=True)
        shutil.rmtree(deps, ignore_errors=True)


def drop_moved_cache(build_dir, source_dir):
    """CMake refuses a cache, and FetchContent subbuilds, configured at another path, so
    a renamed or moved folder clears them. Downloaded _deps/*-src folders stay."""
    def recorded(cache, var):
        match = re.search(rf"^{var}:\w+=(.+)$", cache.read_text(encoding="utf-8", errors="replace"), re.M)
        return match and os.path.normcase(os.path.realpath(match.group(1).strip()))

    def same(path, value):
        return value is None or value == os.path.normcase(os.path.realpath(path))

    deps = build_dir / "_deps"
    stale = False
    for cache in [build_dir / "CMakeCache.txt", *deps.glob("*/CMakeCache.txt")]:
        if cache.is_file():
            stale = stale or not same(cache.parent, recorded(cache, "CMAKE_CACHEFILE_DIR"))
    root = build_dir / "CMakeCache.txt"
    if root.is_file() and not same(source_dir, recorded(root, "CMAKE_HOME_DIRECTORY")):
        stale = True
    if stale:
        print("Build folder moved; clearing stale CMake cache...", flush=True)
        (build_dir / "CMakeCache.txt").unlink(missing_ok=True)
        shutil.rmtree(build_dir / "CMakeFiles", ignore_errors=True)
        for stale_dir in [*deps.glob("*-subbuild"), *deps.glob("*-build")]:
            shutil.rmtree(stale_dir, ignore_errors=True)


def build_jobs(clang, cpus=None, memory=None):
    """Compile jobs outside Windows: as many as the CPUs, while every generated chunk
    compiling at once (512 MiB each with clang, 1 GiB with GCC — ~1.8x observed peak
    RSS on --split 250 at -O2 -fno-inline-functions) still fits in memory."""
    cpus = cpus or os.cpu_count() or 1
    if memory is None:
        return min(4, cpus)
    return max(1, min(cpus, memory // ((512 if clang else 1024) << 20)))


def runner_path(root=ROOT, vulkan=False, game="doa2u"):
    """The Windows runner builds with llvm-mingw in its own folder, so an old MSVC cache cannot clash.
    Windows also builds a Vulkan runner; elsewhere the one runner already renders through SDL_GPU."""
    name = "recomp_doa1u_runner" if game == "doa1u" else "recomp_program_runner"
    if sys.platform == "win32":
        return root / f"build/recomp-program-mingw/{name}{'_vulkan' if vulkan else ''}.exe"
    return root / f"build/recomp-program/{name}"


def shader_cache(root=ROOT):
    """The folder both presenters keep compiled draw shaders in; run_game.py sets it too."""
    return root / "private/shader-cache"


def precompile_shaders(logs):
    """Fill the shader cache the next launch reads, so no draw shader compiles during play.

    The game compiles the same shaders at boot when this fails, so a failure only warns.
    """
    xbe = selected_xbe()
    env = os.environ.copy()
    env["RECOMP_SHADER_CACHE"] = str(shader_cache(ROOT))
    runners = [runner_path()] + ([runner_path(vulkan=True)] if sys.platform == "win32" else [])

    def run_one(runner):
        log_path = logs / f"precompile-{runner.stem}.log"
        start = time.monotonic()
        try:
            with log_path.open("wb") as log:
                code = subprocess.call([str(runner), "--xbe", str(xbe), "--precompile-shaders"],
                                       stdout=log, stderr=subprocess.STDOUT, env=env)
        except OSError as error:
            return (f"Warning: could not run {runner.name} to fill the shader cache ({error}); "
                    "the game compiles its draw shaders at the next launch.")
        elapsed = time.monotonic() - start
        if code:
            return (f"Warning: {runner.name} could not fill the shader cache (exit code {code}); "
                    f"the game compiles its draw shaders at the next launch (log: {log_path}).")
        return f"Precompiled draw shaders for {runner.name} in {elapsed:.1f} s (log: {log_path})"

    if len(runners) > 1:
        with ThreadPoolExecutor(max_workers=len(runners)) as pool:
            messages = list(pool.map(run_one, runners))
    else:
        messages = [run_one(r) for r in runners]
    for message in messages:
        print(message, flush=True)


_STUB_EBP_RE = re.compile(r"\n[ \t]+uint32_t ebp;[ \r]*\n")
_STUB_DEVICE_RE = re.compile(r"(\(|[^k] = )0xF(D[0-8]|E8[0-7]|EC0|ED0|EF0)[0-9A-F]+u")
_STUB_DEF_RE = re.compile(r"void[ \t\r\n]+(sub_[0-9A-Fa-f]+)[ \t\r\n]*\([ \t\r\n]*void[ \t\r\n]*\)[ \t\r\n]*\{")
_STUB_REF_RE = re.compile(r"sub_[0-9A-Fa-f]+")


def prepare_program_stubs(generated, manifest_sha256):
    """Pre-compute runtime-sources/recomp_program_missing.c + its CMake stamp in Python.

    CMake's own regex engine takes ~15s scanning 156 MB of generated C on a cold configure;
    matching its exact stamp format lets CMake reuse the verified stubs in milliseconds.
    """
    rules = ROOT / "recomp-runtime" / "CMakeLists.txt"
    if not rules.is_file():
        return
    derived_dir = generated.parent / "runtime-sources"
    missing_source = derived_dir / "recomp_program_missing.c"
    stamp_path = derived_dir / "recomp_program_missing.c.stamp"
    scan_key = f"{manifest_sha256} {sha256(rules)}"
    if stamp_path.is_file() and missing_source.is_file():
        try:
            if stamp_path.read_text(encoding="utf-8") == f"{scan_key} {sha256(missing_source)}":
                return
        except OSError:
            pass
    chunks = sorted(generated.glob("recomp_[0-9][0-9][0-9][0-9].c"))
    c_files = [*chunks, generated / "recomp_dispatch.c"]
    if not chunks or not (generated / "recomp_dispatch.c").is_file():
        return

    def scan_one(path):
        text = path.read_text(encoding="utf-8", errors="replace")
        if _STUB_EBP_RE.search(text):
            raise ValueError(f"Authenticated program {path.name} has an uninitialized EBP prologue")
        has_dev = bool(_STUB_DEVICE_RE.search(text))
        defs = set(_STUB_DEF_RE.findall(text))
        refs = set(_STUB_REF_RE.findall(text))
        return path.name, has_dev, defs, refs

    with ThreadPoolExecutor(max_workers=min(8, os.cpu_count() or 4)) as pool:
        scanned = list(pool.map(scan_one, c_files))
    first_device = next((name for name, has_dev, _, _ in scanned if has_dev), "")
    defined = set()
    referenced = set()
    for _, _, defs, refs in scanned:
        defined.update(defs)
        referenced.update(refs)
    missing = sorted(referenced - defined)
    derived_dir.mkdir(parents=True, exist_ok=True)
    lines = [
        f"/* checked from {first_device} */\n",
        "#include <stdint.h>\n",
        "void recomp_program_missing(uint32_t);\n",
        *(f"void {sym}(void) {{ recomp_program_missing(0x{sym[4:]}u); }}\n" for sym in missing),
    ]
    missing_source.write_text("".join(lines), encoding="utf-8", newline="\n")
    stamp_path.write_text(f"{scan_key} {sha256(missing_source)}", encoding="utf-8", newline="\n")


def stage_xbes_from_iso(iso):
    """Extract and authenticate only DOA2.xbe (+ Doa1.xbe) from an Xbox ISO via Xdvdfs (~50 ms).

    Writes fixed filenames into a private temporary directory so image-provided names are never
    touched before extract-xiso listing validation. Returns (staged_dict, temp_dir) or (None, None).
    """
    if not iso.is_file():
        return None, None
    try:
        xdvdfs = Xdvdfs(str(iso))
    except (OSError, ValueError):
        return None, None
    stage_dir = None
    try:
        doa2u_data = doa1u_data = None
        for name in sorted(xdvdfs.list(""), key=str.casefold):
            if not name.lower().endswith(".xbe"):
                continue
            data = xdvdfs.read(name)
            if not data:
                continue
            digest = hashlib.sha256(data).hexdigest()
            if digest == XBE_SHA256 and doa2u_data is None:
                doa2u_data = data
            elif digest in DOA1U_XBE_SHA256S and doa1u_data is None:
                doa1u_data = data
        if doa2u_data is None:
            return None, None
        private = ROOT / "private"
        if any(p.is_symlink() or getattr(p, "is_junction", lambda: False)()
               for p in (private, *private.parents)):
            return None, None
        private.mkdir(parents=True, exist_ok=True)
        stage_dir = tempfile.TemporaryDirectory(prefix="xbe-stage-", dir=private, ignore_cleanup_errors=True)
        stage = Path(stage_dir.name)
        staged = {}
        doa2u_path = stage / "doa2u.xbe"
        doa2u_path.write_bytes(doa2u_data)
        staged["doa2u"] = doa2u_path.resolve()
        if doa1u_data is not None:
            doa1u_path = stage / "doa1u.xbe"
            doa1u_path.write_bytes(doa1u_data)
            staged["doa1u"] = doa1u_path.resolve()
        return staged, stage_dir
    except (OSError, ValueError):
        if stage_dir is not None:
            stage_dir.cleanup()
        return None, None
    finally:
        xdvdfs.close()


def _costume_pack_cache_dir():
    return ROOT / "private/costume-pack-cache"


def _prefetch_costume_packs():
    """Download missing DOA3 mod costume packs concurrently in the background during build()."""
    try:
        if not extras_on(ROOT, "addedCostumes"):
            return
        if not (ROOT / "tools" / "import_doa3_costumes.py").is_file():
            return
        if importlib.util.find_spec("numpy") is None and (
                sys.platform == "win32" or Path(sys.prefix).resolve() != (ROOT / "private/venv").resolve()):
            return
        mods = ROOT / "mods"
        cache = _costume_pack_cache_dir()
        pending = []
        for mod, author, _megabytes, page, digest, _stems in COSTUME_PACKS:
            if (mods / mod).exists() or (mods / f"_{mod}").exists():
                continue
            if any((cache / f"{mod}{ext}").is_file() and sha256(cache / f"{mod}{ext}") == digest
                   for ext in (".rar", ".zip")):
                continue
            pending.append((mod, author, page, digest))
        if not pending:
            return
        cache.mkdir(parents=True, exist_ok=True)

        def fetch_one(item):
            mod, author, page, digest = item
            try:
                link = mediafire_link(page)
                ext = ".rar" if ".rar" in link.lower() else ".zip"
                if ext == ".rar":
                    bsdtar()  # skip downloading a RAR we cannot unpack
                dest = cache / f"{mod}{ext}"
                partial = dest.with_name(dest.name + f".part-{os.getpid()}")
                partial.unlink(missing_ok=True)
                try:
                    fetch_verified(link, digest, partial, f"{author} costume pack")
                    os.replace(partial, dest)
                finally:
                    partial.unlink(missing_ok=True)
            except (OSError, ValueError, http.client.HTTPException):
                pass  # update_costume_packs() retries and prints the user-facing skip notice

        with ThreadPoolExecutor(max_workers=len(pending)) as pool:
            list(pool.map(fetch_one, pending))
    except Exception:
        pass  # best-effort prefetch must never fail or mask a build error


def program_manifest(generated):
    chunks = sorted(generated.glob("recomp_[0-9][0-9][0-9][0-9].c"))
    if not chunks or [p.name for p in chunks] != [f"recomp_{i:04d}.c" for i in range(len(chunks))]:
        raise ValueError("Generated program has no chunks or a gap in its chunk sequence")
    members = chunks + [generated / "recomp_dispatch.c", generated / "recomp_funcs.h"]
    manifest = "".join(f"{p.name}\t{p.stat().st_size}\t{sha256(p)}\n" for p in members)
    ebp = sum(p.read_text(encoding="utf-8").count("\n    uint32_t ebp;\n")
              for p in members if p.suffix == ".c")
    return hashlib.sha256(manifest.encode("utf-8")).hexdigest(), ebp


def write_receipt(path, receipt):
    """Replace the receipt whole, so run_game.py never reads half of one."""
    partial = path.with_name(path.name + ".partial")
    partial.write_text(json.dumps(receipt, indent=2) + "\n", encoding="utf-8")
    os.replace(partial, path)


def reusable_program(receipt_path, generated, recipe, validated):
    """The receipt, when its program comes from this exact recipe and is unchanged:
    lifting again would write the same files and takes minutes. Otherwise None."""
    try:
        receipt = json.loads(receipt_path.read_text(encoding="utf-8"))
        manifest = program_manifest(generated)
    except (OSError, ValueError):
        return None
    if (isinstance(receipt, dict) and receipt.get("recipe") == recipe
            and manifest == (receipt.get("manifest_sha256"), receipt.get("ebp_count"))
            and (not validated or manifest == (PROGRAM_SHA256, PROGRAM_EBP))):
        return receipt
    return None


def lifter_revision():
    if not (LIFTER / ".git").exists():
        # A release ZIP ships the pinned lifter as plain files, without Git.
        manifest = json.loads((ROOT / "public-export.json").read_text(encoding="utf-8"))
        return next(link["commit"] for link in manifest["gitlinks"] if link["path"] == "tools/xboxrecomp")
    revision = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=LIFTER, text=True).strip()
    if subprocess.check_output(["git", "status", "--porcelain", "--untracked-files=no"], cwd=LIFTER):
        raise ValueError("Commit lifter changes and update its pin before generating")
    return revision


def merge_functions(path, functions_dir=None):
    """Join the committed function shards into the lifter's functions.json."""
    source = FUNCTIONS if functions_dir is None else functions_dir
    functions = [entry for shard in sorted(source.glob("*.json"))
                 for entry in json.loads(shard.read_text(encoding="utf-8"))]
    path.write_text(json.dumps(functions), encoding="utf-8")


def write_functions(disasm, functions_dir=None):
    """Replace the committed shards with a fresh disassembly, under the public file-size limit."""
    target = FUNCTIONS if functions_dir is None else functions_dir
    functions = json.loads((disasm / "functions.json").read_text(encoding="utf-8"))
    target.mkdir(parents=True, exist_ok=True)
    for old in target.glob("*.json"):
        old.unlink()
    for index in range(0, len(functions), 1000):
        rows = [json.dumps({k: v for k, v in entry.items() if k not in ("calls_to", "called_by")})
                for entry in functions[index:index + 1000]]
        (target / f"{index // 1000:02d}.json").write_text(
            "[\n" + ",\n".join(rows) + "\n]\n", encoding="utf-8", newline="\n")


def extracted_disc(imported):
    """An extraction's disc: its own folder until a build succeeds, then the
    play folder that holds every file of it."""
    disc = imported / "disc"
    return disc if disc.is_dir() else imported.with_name("play-disc")


def drop_owned_extraction():
    """Make the play folder from the extraction, select the executable there,
    then drop the extraction's disc and keep its receipt. The play folder
    hard-links every file, and Explorer counts each link, so the install read
    as two discs. An extraction holding saves is never changed."""
    from run_game import prepare_disc  # run_game imports this module
    imported, play = ROOT / "private/imported-disc", ROOT / "private/play-disc"
    disc = imported / "disc"
    if not disc.is_dir() or (disc / ".recomp-storage").exists():
        return

    def same_file(path):
        # A play folder from an earlier import, or another dump, has the same names.
        copy = play / path.relative_to(disc)
        return copy.is_file() and (os.path.samefile(path, copy) or (
            copy.stat().st_size == path.stat().st_size and sha256(copy) == sha256(path)))

    # The build already succeeded, so a failure here only keeps the extraction.
    try:
        prepare_disc(disc, play)
        if not all(same_file(path) for path in disc.rglob("*") if path.is_file()):
            print(f"Kept {disc}: {play} holds a different disc", flush=True)
            return
        select_xbe(play)
        # Renamed first, so a file a scan holds open never leaves a partial disc behind.
        aside = imported / "disc.old"
        shutil.rmtree(aside, ignore_errors=True)
        disc.rename(aside)
    except (OSError, ValueError) as error:
        print(f"Kept {disc}: {error}", flush=True)
        return
    shutil.rmtree(aside, ignore_errors=True)


def select_xbe(disc):
    doa2u_match = None
    doa1u_match = None
    for xbe in sorted(p for p in disc.iterdir() if p.is_file() and p.suffix.lower() == ".xbe"):
        digest = sha256(xbe)
        if digest == XBE_SHA256 and doa2u_match is None:
            doa2u_match = (xbe, digest)
        elif digest in DOA1U_XBE_SHA256S and doa1u_match is None:
            doa1u_match = (xbe, digest)
    if doa2u_match is None:
        raise ValueError("This build supports only Dead or Alive Ultimate (Xbox, USA) Disc 2")
    path = ROOT / "private/target.json"
    target = json.loads(path.read_text(encoding="utf-8")) if path.is_file() else {}
    target.update(xbe_path=doa2u_match[0].relative_to(ROOT).as_posix(), xbe_sha256=doa2u_match[1])
    if doa1u_match is not None:
        target.update(doa1u_xbe_path=doa1u_match[0].relative_to(ROOT).as_posix(), doa1u_xbe_sha256=doa1u_match[1])
    else:
        target.pop("doa1u_xbe_path", None)
        target.pop("doa1u_xbe_sha256", None)
    path.write_text(json.dumps(target, indent=2) + "\n", encoding="utf-8")


def import_disc(iso, extractor=None):
    """Extract a user's ISO once into private/imported-disc and select its game executable."""
    if not iso.is_file():
        raise ValueError("Choose your Dead or Alive Ultimate Disc 2 ISO and build again")
    imported = ROOT / "private/imported-disc"
    receipt = imported / "receipt.json"
    if receipt.is_file() and extracted_disc(imported).is_dir():
        print("Checking the ISO against the existing extraction...", flush=True)
        if json.loads(receipt.read_text(encoding="utf-8"))["iso_sha256"] == sha256(iso):
            print(f"Using the disc already extracted to {extracted_disc(imported)}", flush=True)
        else:
            # Stage first, so picking the wrong ISO cannot destroy a usable import.
            staging = imported.with_name(imported.name + ".staging")
            if staging.exists():
                print(f"Removing the old staged extraction in {staging}", flush=True)
                shutil.rmtree(staging)
            bundled = ROOT / "tools/artifacts/extract-xiso.exe"
            try:
                extract(iso, staging, extractor or (bundled if bundled.is_file() else extract_xiso(ROOT)))
                if not any(sha256(xbe) == XBE_SHA256 for xbe in (staging / "disc").iterdir()
                           if xbe.is_file() and xbe.suffix.lower() == ".xbe"):
                    raise ValueError("This build supports only Dead or Alive Ultimate (Xbox, USA) Disc 2")
                shutil.rmtree(imported)
                staging.rename(imported)
                print(f"Swapped in the staged disc at {imported / 'disc'}", flush=True)
            finally:
                if staging.exists():
                    shutil.rmtree(staging)
    # A receipt without its disc, or the play folder made from it, is unfinished too.
    if not (receipt.is_file() and extracted_disc(imported).is_dir()):
        if imported.exists():
            print(f"Removing the unfinished extraction in {imported}", flush=True)
            shutil.rmtree(imported)
        bundled = ROOT / "tools/artifacts/extract-xiso.exe"
        extract(iso, imported, extractor or (bundled if bundled.is_file() else extract_xiso(ROOT)))
    select_xbe(extracted_disc(imported))


def hardlinks_work(folder):
    with tempfile.TemporaryDirectory(dir=folder) as scratch:
        source = Path(scratch) / "source"
        source.touch()
        try:
            os.link(source, Path(scratch) / "link")
        except OSError:
            return False
    return True


def _reclaimable_bytes(folder, device):
    total = 0
    if not folder.exists():
        return 0
    for path in folder.rglob("*"):
        try:
            info = os.lstat(path)
        except OSError:
            continue
        if stat.S_ISREG(info.st_mode) and info.st_dev == device:
            total += info.st_size
    return total


def _existing_target(path):
    """The nearest existing ancestor that holds path's destination filesystem."""
    while not path.exists() and path != path.parent:
        path = path.parent
    return path


def check_free_space():
    """Stop before a long first build that would run out of disk: about 6 GB for the extracted disc
    and the build, and 10 GB where the first launch copies the disc instead of hard-linking it."""
    imported = ROOT / "private/imported-disc"
    if (imported / "receipt.json").is_file() and extracted_disc(imported).is_dir():
        return  # the disc is already on this drive
    private_dir = ROOT / "private"
    private_dir.mkdir(exist_ok=True)
    extract_need, build_need, note = 4, 2, ""
    if not hardlinks_work(private_dir):
        extract_need, note = 8, " (it has no hard links, as on FAT32 or exFAT, so the disc is copied)"
    build_target = _existing_target(ROOT / "build")
    private_dev = os.stat(private_dir).st_dev
    build_dev = os.stat(build_target).st_dev
    if private_dev == build_dev:
        checks = [(private_dir, private_dev, extract_need + build_need, note)]
    else:
        checks = [
            (private_dir, private_dev, extract_need, note),
            (build_target, build_dev, build_need, ""),
        ]
    # An unfinished extraction is removed before the new one; credit its bytes only on its own filesystem.
    for target, device, needed, target_note in checks:
        free = shutil.disk_usage(target).free + _reclaimable_bytes(imported, device)
        if free < needed * 1024**3:
            shown = ROOT if private_dev == build_dev and os.stat(ROOT).st_dev == device else target
            raise ValueError(f"Not enough free disk space to build: {free / 1024**3:.1f} GB free and about {needed} GB"
                             f" needed on the drive holding {redact_private(str(shown))}{target_note}. Free up space,"
                             " or move this whole folder to a drive with more room, then build again")


def installed_version(root=ROOT):
    """The release ZIP's VERSION, or None in a source checkout."""
    version = root / "VERSION"
    return version.read_text(encoding="utf-8").strip() if version.is_file() else None


def on_steamos():
    try:
        return "ID=steamos" in Path("/etc/os-release").read_text().splitlines()
    except OSError:
        return False


@contextlib.contextmanager
def build_lock():
    """Builds take turns: any cmake that starts in a build tree deletes its CMakeFiles/CMakeScratch, so a
    second build (a launcher ISO build beside an update's rebuild, two launches) fails the first one's
    configure with "Cannot find source file ... CheckIncludeFile.c". The OS frees the lock on exit."""
    lock_path = ROOT / "private/build.lock"
    lock_path.parent.mkdir(exist_ok=True)
    with open(lock_path, "w") as lock:
        if sys.platform == "win32":
            import msvcrt
            waiting = False
            while True:
                try:
                    msvcrt.locking(lock.fileno(), msvcrt.LK_LOCK, 1)  # tries for about 10 s, then raises
                    break
                except OSError as error:
                    if error.errno not in (errno.EDEADLOCK, errno.EACCES):  # not another build's lock
                        raise
                    if not waiting:
                        print("Another build is running; waiting for it to finish.", flush=True)
                        waiting = True
        else:
            import fcntl
            fcntl.flock(lock, fcntl.LOCK_EX)
        yield


def build(build_only=False, lift_only=False, iso=None, disassemble=False, extractor=None, update=False,
          doa2u=True, doa1u=True):
    if not doa2u and not doa1u:
        raise ValueError("Select at least one game to build")
    # An ISO build and run_game.py's rebuild after an update pin Capstone and check the validated program.
    checked = iso is not None or update
    windows = sys.platform == "win32"
    if windows and (ROOT / "tools/cmake/bin").is_dir():  # the Windows release ZIP carries CMake
        os.environ["PATH"] = os.pathsep.join([str(ROOT / "tools/cmake/bin"), os.environ.get("PATH", "")])
    # SDL3's Wayland header step hands the build path to /bin/sh unquoted; spaces survive, these do not.
    if (sys.platform.startswith("linux") and not lift_only
            and set(str(ROOT)) & set("()&;|<>`$'\"\\*?[]!#~{}\n")):
        raise ValueError(f"Rename or move {ROOT} to a folder without ( ) or other shell symbols"
                         " in its path, such as DOA2U-0.1.8-Alpha, and run the build again")
    # SteamOS has no compiler or pip; inside build_steamdeck.sh's container os-release names Ubuntu.
    if iso is not None and sys.platform.startswith("linux") and on_steamos():
        raise ValueError("SteamOS cannot build the game itself. Run ./build_steamdeck.sh with the ISO,"
                         " or choose your Disc 2 ISO in ./launcher.sh; see docs/building.md")
    # Check the tools before extracting, so a missing one stops before the long ISO import.
    if checked:
        if shutil.which("cmake") is None:
            raise ValueError("Install CMake 3.20 or newer and add it to PATH")
        if not windows and shutil.which("ninja") is None:
            raise ValueError("Install Ninja and add it to PATH")
        missing = []
        try:
            import capstone
            if capstone.__version__ != CAPSTONE:
                missing.append(f"capstone=={CAPSTONE}")
        except ImportError:
            missing.append(f"capstone=={CAPSTONE}")
        if missing:
            if importlib.util.find_spec("pip") is None:
                raise ValueError(f"{sys.executable} has no pip to install Capstone {CAPSTONE}."
                                 " Run ./build_game.sh, which sets up private/venv, or install pip")
            subprocess.check_call([sys.executable, "-m", "pip", "install", *missing])
            if "capstone" in sys.modules:
                if update and not os.environ.get("RECOMP_CAPSTONE_RETRY"):
                    # run_game.py's rebuild cannot be asked to run again: build in a fresh Python, which
                    # imports the new Capstone, once (a shadowed install must not loop). Not os.execv:
                    # on Windows the caller would see this exit at once.
                    raise SystemExit(subprocess.call([sys.executable, *sys.argv],
                                                     env={**os.environ, "RECOMP_CAPSTONE_RETRY": "1"}))
                raise ValueError(f"Updated Capstone to {CAPSTONE}; run the build again")
        try:
            import PIL  # noqa: F401
        except ImportError:
            # Pillow only draws the dedication card, which run_game.py skips without it, so a
            # Python with no prebuilt Pillow (pip would otherwise try a source build) must not stop the build.
            if subprocess.call([sys.executable, "-m", "pip", "install", "--only-binary", "pillow",
                                f"pillow>={PILLOW}"]):
                print("Could not install Pillow, so the dedication card will be skipped. Check the pip error above;"
                      " a new Python version may have no prebuilt Pillow yet.")
        if sys.platform != "darwin":
            ensure_numpy(subprocess.call)
    staged_xbes = None
    xbe_stage_dir = None
    defer_iso_import = False
    resolved_extractor = extractor
    background_pool = None
    prefetch_future = ffmpeg_future = import_future = packs_future = None
    build_ok = False
    try:
        if iso is not None:
            if not lift_only:
                check_free_space()
            imported = ROOT / "private/imported-disc"
            already_extracted = (imported / "receipt.json").is_file() and extracted_disc(imported).is_dir()
            if iso.is_file() and not lift_only and not disassemble and not already_extracted:
                # Validate path encoding and extractor availability up front so fast errors
                # never wait until after lifting and compiling.
                check_path(iso)
                check_path(imported)
                bundled = ROOT / "tools/artifacts/extract-xiso.exe"
                resolved_extractor = extractor or (bundled if bundled.is_file() else extract_xiso(ROOT))
                extractor_ready = (
                    find_on_path("extract-xiso") is not None
                    if resolved_extractor == "extract-xiso"
                    else Path(resolved_extractor).is_file()
                )
                if extractor_ready:
                    staged_xbes, xbe_stage_dir = stage_xbes_from_iso(iso)
                    defer_iso_import = staged_xbes is not None
            if not defer_iso_import:
                import_disc(iso, resolved_extractor)
        # Fetch the compiler and Ninja before the long lift, so a failed download stops early.
        compiler = llvm_mingw(ROOT) if windows and not lift_only else None
        ninja_exe = ninja(ROOT) if windows and not lift_only else None
        build_dir = runner_path().parent
        linux_cc = linux_compilers() if sys.platform.startswith("linux") and not lift_only else None
        if not lift_only:
            # Overlap CMake archive downloads, cached SDL3 build, Windows ffmpeg, deferred ISO
            # extraction, and MediaFire costume pack downloads with lifting and compiling.
            background_pool = ThreadPoolExecutor(max_workers=4 if windows else 3)
            if defer_iso_import:
                import_future = background_pool.submit(import_disc, iso, resolved_extractor)

            def prepare_cmake():
                sdl_jobs = max(2, (os.cpu_count() or 4) // 2)
                if windows:
                    patch = ROOT / "recomp-runtime/sdl3_d3d12_patch.cmake"
                    cached = find_windows_sdl3_cache(compiler, patch)
                    prefetch_cmake_downloads(build_dir, need_sdl3=(cached is None))
                    if cached is not None:
                        return cached
                    return ensure_windows_sdl3_cache(build_dir, compiler, ninja_exe, patch, jobs=sdl_jobs)
                prefetch_cmake_downloads(build_dir)
                if sys.platform.startswith("linux"):
                    return ensure_linux_sdl3_cache(build_dir, compilers=linux_cc, jobs=sdl_jobs)
                return None

            prefetch_future = background_pool.submit(prepare_cmake)
            if windows:
                def fetch_ffmpeg():
                    try:
                        ffmpeg(ROOT)
                    except (OSError, ValueError, http.client.HTTPException) as error:
                        print(f"{error} The DOA4 hit voices and soundtrack need an ffmpeg on PATH until a build fetches one.")

                ffmpeg_future = background_pool.submit(fetch_ffmpeg)
            has_doa2u_disc = iso is not None or resolve_disc_file(
                extracted_disc(ROOT / "private/imported-disc"), "DOA2/datahdd2.afs"
            ) is not None
            if doa2u and has_doa2u_disc:
                packs_future = background_pool.submit(_prefetch_costume_packs)
        import capstone
        revision = lifter_revision()
        logs = ROOT / "private/build-logs" / uuid.uuid4().hex[:8]
        logs.mkdir(parents=True)

        selected_games = []
        doa2u_xbe = None
        if doa2u:
            doa2u_xbe = staged_xbes["doa2u"] if staged_xbes is not None else selected_xbe()
            selected_games.append(("doa2u", doa2u_xbe, ROOT / "private/program", FUNCTIONS,
                                   ROOT / "tools/doa2u/seed_functions.json", "Dead or Alive 2 Ultimate", checked))
        if doa1u:
            try:
                if staged_xbes is not None:
                    doa1u_xbe = staged_xbes.get("doa1u")
                    if doa1u_xbe is None:
                        raise ValueError("No supported Dead or Alive 1 Ultimate (Xbox, USA) executable found")
                else:
                    doa1u_xbe = selected_xbe("doa1u")
            except (OSError, ValueError, KeyError) as error:
                if not doa2u:
                    raise
                doa1u_xbe = None
                print(f"Warning: Dead or Alive 1 Ultimate skipped ({error});"
                      " continuing with Dead or Alive 2 Ultimate.", flush=True)
            if doa1u_xbe is not None and doa1u_xbe != doa2u_xbe:
                doa1u_work = ROOT / "private/program-doa1u"
                if build_only and doa2u and not (doa1u_work / "receipt.json").is_file():
                    print("Skipping Dead or Alive 1 Ultimate (--build-only: not yet lifted).", flush=True)
                else:
                    selected_games.append(("doa1u", doa1u_xbe, doa1u_work, DOA1U_FUNCTIONS,
                                           ROOT / "tools/doa1u/seed_functions.json", "Dead or Alive 1 Ultimate", False))

        planned = []
        plan_steps = []
        for game_id, xbe, work, funcs_dir, seed_path, title, validate_pin in selected_games:
            generated, disasm, functions = work / "generated", work / "disasm", work / "functions.json"
            receipt_path = work / "receipt.json"

            def make_recipe(xbe_path=xbe, funcs_path=functions):
                return dict(xbe_sha256=sha256(xbe_path), lifter_commit=revision, capstone=capstone.__version__,
                            functions_sha256=sha256(funcs_path), split=PROGRAM_SPLIT)

            reuse = recipe = None
            try:
                work.mkdir(parents=True, exist_ok=True)
                if not (build_only or lift_only or disassemble):
                    merge_functions(functions, funcs_dir if game_id == "doa1u" else None)
                    recipe = make_recipe()
                    reuse = reusable_program(receipt_path, generated, recipe, validate_pin)
            except (OSError, ValueError, KeyError) as error:
                if game_id != "doa1u" or not doa2u or lift_only:
                    raise
                print(f"Warning: {title} failed ({error}); continuing with Dead or Alive 2 Ultimate.", flush=True)
                continue
            if reuse:
                print(f"The generated {title} program already matches this executable and lifter; skipping the lift.",
                      flush=True)
            lift = [] if build_only or reuse else ["xbe-parser", "disasm", "lift"] if disassemble else ["lift"]
            plan_steps.extend(lift)
            planned.append((game_id, xbe, work, funcs_dir, seed_path, title, validate_pin,
                            generated, disasm, functions, receipt_path, make_recipe, reuse, recipe))

        progress = Progress(plan_steps + ([] if lift_only else ["configure", "build"]))
        built = {}
        for (game_id, xbe, work, funcs_dir, seed_path, title, validate_pin,
             generated, disasm, functions, receipt_path, make_recipe, reuse, recipe) in planned:
            log_suffix = "" if game_id == "doa2u" else f"-{game_id}"
            try:
                if disassemble:
                    analysis = work / "analysis.json"
                    progress.run([sys.executable, "-u", "-m", "tools.xbe_parser", xbe, "--json", analysis],
                                 logs / f"xbe-parser{log_suffix}.log", LIFTER)
                    progress.run([sys.executable, "-u", "-m", "tools.disasm", xbe, "-o", disasm,
                                  "--analysis-json", analysis, "--seed-functions", seed_path],
                                 logs / f"disasm{log_suffix}.log", LIFTER)
                    write_functions(disasm, funcs_dir if game_id == "doa1u" else None)
                if recipe is None:  # build-only, lift-only, or shards rewritten by the disassembly
                    merge_functions(functions, funcs_dir if game_id == "doa1u" else None)
                    recipe = make_recipe()
                if reuse:
                    receipt = reuse
                elif build_only:
                    receipt = json.loads(receipt_path.read_text(encoding="utf-8"))
                    if receipt["recipe"] != recipe:
                        raise ValueError("Generated receipt belongs to a different executable or lifter recipe")
                    if program_manifest(generated) != (receipt["manifest_sha256"], receipt["ebp_count"]):
                        raise ValueError("Generated program differs from its authenticated receipt")
                else:
                    progress.run([sys.executable, "-u", str(ROOT / "tools/lift_parallel.py"), xbe,
                                  "--split", str(PROGRAM_SPLIT), "--game-name", title,
                                  "--functions", functions, "--gen-dir", generated,
                                  "--output-dir", work / "metadata"], logs / f"lift{log_suffix}.log", ROOT)
                    use_windows_newlines(generated)
                    manifest, ebp = program_manifest(generated)
                    if validate_pin and (manifest, ebp) != (PROGRAM_SHA256, PROGRAM_EBP):
                        raise ValueError(f"Generated program {manifest} differs from the validated {PROGRAM_SHA256}")
                    receipt = dict(recipe=recipe, manifest_sha256=manifest, ebp_count=ebp)
                    write_receipt(receipt_path, receipt)
                built[game_id] = (generated, receipt_path, recipe, receipt)
            except (OSError, ValueError, KeyError, subprocess.CalledProcessError) as error:
                if game_id != "doa1u" or "doa2u" not in built or lift_only:
                    raise
                print(f"Warning: {title} failed ({error}); continuing with Dead or Alive 2 Ultimate.", flush=True)
                progress.finished = progress.plan.index("configure")
        if lift_only:
            build_ok = True
            return
        if import_future is not None and import_future.done():
            import_future.result()
            import_future = None
        cached_sdl3 = None
        if prefetch_future is not None:
            try:
                cached_sdl3 = prefetch_future.result()
            except Exception as error:  # best-effort: CMake downloads and builds SDL3 itself
                print(f"Warning: preparing CMake downloads failed ({error}); configure fetches them.", flush=True)
        drop_moved_cache(build_dir, ROOT / "recomp-runtime")
        if windows:
            drop_stale_cache(build_dir, None, "Ninja")
            generator = ["-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", "-DRECOMP_BUILD_TESTS=OFF",
                         f"-DCMAKE_MAKE_PROGRAM={ninja_exe.as_posix()}",
                         f"-DCMAKE_C_COMPILER={compiler.as_posix()}",
                         f"-DCMAKE_CXX_COMPILER={compiler.with_name('clang++.exe').as_posix()}"]
            if cached_sdl3 is not None:
                generator += ["-DRECOMP_USE_CACHED_SDL3=ON", f"-DSDL3_DIR={cached_sdl3.as_posix()}"]
            else:
                generator += ["-DRECOMP_USE_CACHED_SDL3=OFF", "-USDL3_DIR"]
        else:
            generator = ["-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", "-DRECOMP_BUILD_TESTS=OFF"]
        clang = sys.platform == "darwin"  # Apple's cc is clang
        if sys.platform.startswith("linux"):
            if cached_sdl3 is not None:
                generator += [f"-DSDL3_DIR={cached_sdl3.as_posix()}", "-DRECOMP_COPY_SDL3=ON"]
            generator.append("-DRECOMP_FETCH_SDL3=ON")  # used only when the system and cache have no SDL3
            compilers = linux_cc
            if compilers:
                generator += [f"-DCMAKE_C_COMPILER={compilers[0]}", f"-DCMAKE_CXX_COMPILER={compilers[1]}"]
            # The compiler CMake will use: clang, else CC, else cc.
            compiler = compilers[0] if compilers else shutil.which(os.environ.get("CC") or "cc")
            # Clang passed by name may be a ccache link; CC or cc is clang if its name or target says so.
            clang = bool(compilers) or (compiler is not None and any(
                "clang" in name for name in (Path(compiler).name, Path(compiler).resolve().name)))
            drop_stale_cache(build_dir, compiler)
        cmake_defs = []
        targets = ["recomp_adx_encode"] + (["recomp_launcher"] if sys.platform.startswith("linux") else [])
        if "doa2u" in built:
            generated, _, recipe, receipt = built["doa2u"]
            cmake_defs += [
                f"-DRECOMP_PROGRAM_DIR={generated.as_posix()}",
                f"-DRECOMP_XBE_SHA256={recipe['xbe_sha256']}",
                f"-DRECOMP_PROGRAM_MANIFEST_SHA256={receipt['manifest_sha256']}",
                f"-DRECOMP_PROGRAM_EBP_EXPECTED={receipt['ebp_count']}",
            ]
            targets.append("recomp_program_runner")
            if windows:
                targets.append("recomp_program_runner_vulkan")
        else:  # an earlier configure's cached paths would fail authentication after a new lift
            cmake_defs.append("-URECOMP_PROGRAM_*")
        if "doa1u" in built:
            generated, _, recipe, receipt = built["doa1u"]
            cmake_defs += [
                f"-DRECOMP_DOA1U_PROGRAM_DIR={generated.as_posix()}",
                f"-DRECOMP_DOA1U_XBE_SHA256={recipe['xbe_sha256']}",
                f"-DRECOMP_DOA1U_PROGRAM_MANIFEST_SHA256={receipt['manifest_sha256']}",
                f"-DRECOMP_DOA1U_PROGRAM_EBP_EXPECTED={receipt['ebp_count']}",
            ]
            targets.append("recomp_doa1u_runner")
            if windows:
                targets.append("recomp_doa1u_runner_vulkan")
        else:
            cmake_defs.append("-URECOMP_DOA1U_*")
        for generated, _, _, receipt in built.values():
            prepare_program_stubs(generated, receipt["manifest_sha256"])
        progress.run(["cmake", "-S", ROOT / "recomp-runtime", "-B", build_dir, *generator, *cmake_defs],
                     logs / "configure.log")
        # Generated chunks are large; outside Windows, size the jobs to the free memory.
        jobs = (os.environ.get("CMAKE_BUILD_PARALLEL_LEVEL")
                or (str(os.cpu_count() or 4) if windows else str(build_jobs(clang, memory=available_memory()))))
        compile_command = ["cmake", "--build", build_dir, "--parallel", jobs, "--target"]
        try:
            progress.run([*compile_command, *targets], logs / "build.log")
        except subprocess.CalledProcessError:
            if len(built) == 1:
                raise
            # Ninja keeps what it finished, so this only compiles what DOA2U still lacks.
            print("Building Dead or Alive 2 Ultimate alone.", flush=True)
            progress.run([*compile_command, *(target for target in targets if "doa1u" not in target)],
                         logs / "build-doa2u.log")
            del built["doa1u"]
            print("Warning: Dead or Alive 1 Ultimate failed to compile;"
                  " continuing with Dead or Alive 2 Ultimate.", flush=True)
        if import_future is not None:
            import_future.result()
            import_future = None
        if staged_xbes is not None:
            for game_id, (_, _, recipe, _) in built.items():
                if sha256(selected_xbe(game_id)) != recipe["xbe_sha256"]:
                    raise ValueError(
                        f"Extracted {game_id} executable differs from the staged executable; rerun the build"
                    )
        version = installed_version()
        for game_id, (_, receipt_path, _, receipt) in built.items():
            receipt["runner_sha256"] = sha256(runner_path(game=game_id))
            if windows:
                receipt["vulkan_runner_sha256"] = sha256(runner_path(vulkan=True, game=game_id))
            # run_game.py builds again when an update changes the release ZIP's VERSION.
            receipt["version"] = version
            write_receipt(receipt_path, receipt)
        if "doa2u" in built:
            precompile_shaders(logs)
        if iso is not None and not build_only:
            drop_owned_extraction()
        build_ok = True
        return set(built)
    finally:
        if xbe_stage_dir is not None:
            xbe_stage_dir.cleanup()
        if background_pool is not None:
            try:
                if build_ok:
                    if ffmpeg_future is not None:
                        ffmpeg_future.result()
                    if packs_future is not None:
                        try:
                            packs_future.result()
                        except Exception:
                            pass
                elif any(f is not None and not f.done()
                         for f in (import_future, prefetch_future, ffmpeg_future, packs_future)):
                    print("Waiting for background tasks to finish...", flush=True)
            finally:
                # Cancel queued tasks on error and join any already-running writers before releasing build_lock().
                background_pool.shutdown(wait=True, cancel_futures=not build_ok)


def resolve_optional_discs(args):
    """Find (and in an interactive terminal, prompt for) optional game images and folders before building."""
    if args.lift_only:
        return {}
    explicit = {"doa3": args.doa3, "doa4": args.doa4, "doaxbv": args.doaxbv, "doax2": args.doax2,
                "doad": args.doad}
    has_explicit = any(path is not None for path in explicit.values())
    if args.update and not args.no_optional_discs:
        plan = plan_optional_discs(ROOT, explicit=explicit, auto_search=False)
        selected = {}
        missing_by_id = {}
        for entry in plan:
            if entry["imported"]:
                continue
            missing_by_id[entry["id"]] = entry["missing"]
            if entry["found"]:
                selected[entry["id"]] = Path(entry["found"])
        needed = [disc_id for disc_id in missing_by_id if disc_id not in selected]
        if needed:
            remembered = remembered_discs(ROOT, needed=needed)
            for disc_id, resolved in remembered.items():
                # Skip a remembered DOA3 USA (3.0) disc when only playable Christie is missing
                # so future --update runs do not repeatedly retry a doomed Christie import.
                if _disc_can_import_any(disc_id, resolved, missing_by_id[disc_id]):
                    selected[disc_id] = resolved
            # For upgrades from older installs that already imported part of a disc
            # (e.g. DOA3 music or Christie before DOA3 disc costumes existed), locate
            # that disc non-interactively without auto-importing unrelated optional discs.
            skipped = skipped_discs(ROOT)
            partial_needed = [
                spec["id"] for spec in OPTIONAL_DISCS
                if spec["id"] in missing_by_id
                and spec["id"] not in selected
                and spec["id"] not in remembered
                and spec["id"] not in skipped
                and disc_partially_imported(ROOT, spec["id"])
            ]
            if partial_needed:
                ref_iso = saved_game_source(ROOT)
                discover_kwargs = {}
                if missing_by_id.get("doa3") == ["christie"]:
                    discover_kwargs["doa3_require_christie"] = True
                for disc_id, resolved in discover_discs(
                    ROOT, reference_iso=ref_iso, needed=partial_needed, **discover_kwargs
                ).items():
                    if _disc_can_import_any(disc_id, resolved, missing_by_id[disc_id]):
                        selected[disc_id] = resolved
                        print(f"Found {disc_id.upper()} disc: {resolved}", flush=True)
        return selected
    auto_search = (
        args.iso is not None
        and not args.no_optional_discs
        and not args.build_only
        and not args.update
    )
    if not has_explicit and not auto_search:
        return {}
    plan = plan_optional_discs(ROOT, reference_iso=args.iso, explicit=explicit, auto_search=auto_search)
    if auto_search and sys.stdin.isatty() and sys.stdout.isatty():
        selected = prompt_missing_discs(plan)
    else:
        selected = {}
        for entry in plan:
            if entry["imported"] or not entry["found"]:
                continue
            selected[entry["id"]] = Path(entry["found"])
            if entry["source"] == "found":
                print(f"Found {entry['title']} disc: {entry['found']}", flush=True)
    return selected


def soundtrack(args, warning):
    """Run tools/import_soundtrack.py. Its albums are optional for playing, so a failure only warns."""
    result = subprocess.call([sys.executable, str(ROOT / "tools" / "import_soundtrack.py"), *map(str, args)])
    if result:
        print(f"Could not finish the Jukebox soundtrack: import_soundtrack.py exited with {result}, {warning}")
    return result


def update_soundtrack():
    """The Jukebox's DOA1U and DOA2U Movies albums: the disc's DOA1 music and its movies'
    (tools/import_soundtrack.py). A full build's drop_owned_extraction deletes the extraction's
    disc, leaving the play folder; a build-only run still has the extraction to read."""
    disc = extracted_disc(ROOT / "private/imported-disc")
    doa1 = ROOT / "jukebox" / "doa1u" / "tracks.txt"
    movies = ROOT / "jukebox" / "doa2u-movies" / "tracks.txt"
    if not (movies.is_file() and doa1.is_file()) and resolve_disc_file(disc, "DOA2/bgm.afs") is not None:
        soundtrack([disc], "so the movies' music is missing; the game still plays.")
    # Imported albums play as loud as DOA2U's own music (once per album; needs recomp_adx_encode).
    if (ROOT / "jukebox").is_dir():
        soundtrack(["--level"], "so imported albums keep their own loudness.")


_BOOSTER_RECEIPT = ".doa3-booster-costumes.json"
_BOOSTER_MOD_RE = re.compile(r"^doa3-[a-z]{3}a[012]$")


def _booster_manifests(mods):
    if not mods.is_dir():
        return []
    return sorted(
        p.relative_to(mods).as_posix()
        for p in mods.glob("doa3-*/costumes/._doa3_manifest.json")
        if _BOOSTER_MOD_RE.fullmatch(p.parent.parent.name.lower())
    )


def _booster_installed(mods, manifest):
    """True when a recorded manifest is readable and every costume it owns is still whole."""
    from import_doa3_costumes import _load_manifest, _pair_files

    mod = (mods / manifest).parent.parent
    owned = _load_manifest(mod)
    return bool(owned) and all((mod / file).is_file() for stem in owned.values() for file in _pair_files(stem))


def _unowned_booster_mods(mods):
    """Booster Pack mod folders that hold costumes but no readable importer manifest."""
    from import_doa3_costumes import _load_manifest

    return sorted(
        d.name for d in mods.glob("doa3-*")
        if _BOOSTER_MOD_RE.fullmatch(d.name.lower())
        and not _load_manifest(d)
        and any(d.glob("costumes/*/*.*"))
    )


def update_booster_costumes():
    """Import the DOA3 Booster Pack costumes shipped on DOA2U's datadvd.afs into mods/.

    Runs once per successful install (tracked by mods/.doa3-booster-costumes.json with
    the installed manifest list); partial, failed, or deleted runs retry on the next build
    without stopping the game from playing.
    """
    script = ROOT / "tools" / "import_doa3_costumes.py"
    if not script.is_file():
        return
    mods = ROOT / "mods"
    receipt = mods / _BOOSTER_RECEIPT
    if receipt.is_file():
        try:
            data = json.loads(receipt.read_text(encoding="utf-8"))
        except (OSError, ValueError):
            data = None
        if isinstance(data, dict) and data.get("complete") is True:
            recorded = data.get("manifests")
            if recorded and isinstance(recorded, list) and all(
                isinstance(rel, str) and _booster_installed(mods, rel) for rel in recorded
            ):
                return
    disc = extracted_disc(ROOT / "private/imported-disc")
    if resolve_disc_file(disc, "DOA2/datadvd.afs") is None:
        return
    unowned = _unowned_booster_mods(mods)
    if unowned:
        # The importer protects unowned files, so a retry would install second copies beside them.
        print(f"Skipped DOA3 Booster Pack costumes: {', '.join(unowned)} in mods/ lost the importer's record."
              " Delete those folders and rebuild to import them again.")
        return
    print("Importing DOA3 Booster Pack costumes from DOA2U disc...", flush=True)
    result = run_costume_import(ROOT, subprocess.call, [
        str(script), "--disc", str(disc), "--out", str(mods),
    ])
    if result == 0:
        manifests = _booster_manifests(mods)
        if manifests:  # an import that installed nothing must not block later ones
            payload = {"complete": True, "manifests": manifests}
            receipt.write_text(json.dumps(payload) + "\n", encoding="utf-8", newline="\n")
        return
    if sys.platform == "win32":
        bundled = ROOT / "tools" / "python" / "python.exe"
        retry = (r"tools\python\python.exe tools\build_game.py --update" if bundled.is_file()
                 else r"python tools\build_game.py --update")
    else:
        retry = "./build_game.sh --update"
    print(f"Could not finish DOA3 Booster Pack costumes: import_doa3_costumes.py exited with {result};"
          " the game still plays, but online matchmaking will not see players who have them."
          f" Run {retry} to retry.")


def _doa1u_import_done(manifest):
    """False only for an active mod whose import published no costumes (no free slots then)."""
    if manifest.parents[1].name.startswith("_"):
        return True
    try:
        return json.loads(manifest.read_text(encoding="utf-8"))["stems"] != {}
    except (OSError, ValueError, KeyError, TypeError):
        return True


def _stale_doa1u_costumes(mods):
    """Installed costumes from an older conversion; online play matches outfits by their files."""
    from import_doa1_costumes import LAYOUT, MOD_NAME, installed, installed_layout

    mod = mods / MOD_NAME
    return sorted(installed(mod)) if installed_layout(mod) < LAYOUT else []


def update_doa1u_costumes():
    """Import the DOA1U costumes on DOA2U's own disc into mods/, once per install and conversion.

    A renamed or disabled (`_` prefix) mod folder counts as installed; an active one
    with no costumes is imported again.
    """
    script = ROOT / "tools" / "import_doa1_costumes.py"
    mods = ROOT / "mods"
    disc = extracted_disc(ROOT / "private/imported-disc")
    if not script.is_file() or not (disc / "Doa1.xbe").is_file():
        return
    stale = _stale_doa1u_costumes(mods)
    if not stale and any(map(_doa1u_import_done, mods.glob("*/costumes/._doa1_manifest.json"))):
        return
    print("Importing DOA1U costumes from DOA2U disc...", flush=True)
    result = run_costume_import(ROOT, subprocess.call, [
        str(script), "--disc", str(disc), "--out", str(mods), *(["--only", *stale] if stale else []),
    ])
    if result:
        print(f"Could not finish DOA1U costumes: import_doa1_costumes.py exited with {result};"
              " the game still plays.")


# DOA3 mod costumes, downloaded from their authors because each is the game's own model edited.
# Mod folder, author, download size in MB, MediaFire page, SHA-256, and the costumes to import:
# those DOA2U and the other imports lack and the converter accepts.
COSTUME_PACKS = [
    ("doa3-gultigargar", "Gultigargar", 183, "https://www.mediafire.com/file/67i91pv9b5pp1m2/",
     "801935aa629912fcf8d344a763dad7bb0671fe56ce462d2809f074ebec2da045",
     "aya07 aya10 aya13 bas05 bas12 bay09 bay11 bay12 bay13 bay14 gen06-red gen08 gen12 gen13 gen15 "
     "hik07 hik08 hik10 jan05-black jan13 kas23 kas24 kas25 kas26 kas27 kas28 kas33 kas34 kas35 kas36 "
     "kas37 kas38 kas42 kas43 kas44 kor14 kor16 kor17 kor19 kte04 kte07 kte08 kte09 kte11 kte12 lei08 "
     "lei10 lei12 lei13 lei14 lei15 nin04 nin05 nin06 nin07 nin08 nin09 nin12 nin12-alt ryu07 ryu08 "
     "ryu10 ryu11 ryu13 sam09 sam10 sam11 tin08 tin12 tin13 zac06 zac09 zac10"),
    ("doa3-usagiz", "usagiZ", 29, "https://www.mediafire.com/file/edr7w004jghne10/",
     "e5a771fb06b801b25c31ca645341d632e19b6edf37280456639af87e157428b4",
     "ayaa2 ayaa3 ayaa4 ayaa5 basa1 hika1 hika2 hika3 hika4 hika5 hika7 hika8 kasa5 kasa6 kasa7 "
     "kora2 kora3 kora4 leia1 leia3 leia5 leia6 leia7 leia8 tina1 tina2"),
]


def bsdtar():
    """The tar that unpacks a RAR: Windows' own, or bsdtar elsewhere."""
    tar = shutil.which(os.path.join(os.environ.get("SystemRoot", r"C:\Windows"), "System32", "tar.exe")
                       if sys.platform == "win32" else "bsdtar")
    if tar is None:
        raise ValueError("Unpacking it needs bsdtar (libarchive-tools on Debian and Ubuntu).")
    return tar


def update_costume_packs():
    """Download and import each DOA3 mod costume pack whose mod folder, active or disabled (`_` prefix), is missing."""
    script = ROOT / "tools" / "import_doa3_costumes.py"
    mods = ROOT / "mods"
    disc = extracted_disc(ROOT / "private/imported-disc")
    if not script.is_file() or resolve_disc_file(disc, "DOA2/datahdd2.afs") is None:
        return
    for mod, author, megabytes, page, digest, stems in COSTUME_PACKS:
        if (mods / mod).exists() or (mods / f"_{mod}").exists():
            continue
        try:
            # run_costume_import installs it only in build_game.sh's venv; elsewhere every build would download for nothing.
            if importlib.util.find_spec("numpy") is None and (
                    sys.platform == "win32" or Path(sys.prefix).resolve() != (ROOT / "private/venv").resolve()):
                raise ValueError("Converting them needs NumPy: python -m pip install numpy")
            with tempfile.TemporaryDirectory(prefix="costume-pack-", dir=ROOT / "private",
                                             ignore_cleanup_errors=True) as work:
                archive, folder = Path(work, "pack"), Path(work, "costumes")
                folder.mkdir()
                cache = _costume_pack_cache_dir()
                cached_pack = next(
                    (cache / f"{mod}{ext}" for ext in (".rar", ".zip")
                     if (cache / f"{mod}{ext}").is_file() and sha256(cache / f"{mod}{ext}") == digest),
                    None,
                )
                if cached_pack is not None:
                    tar = bsdtar() if cached_pack.suffix.lower() == ".rar" else None
                    archive = cached_pack
                else:
                    link = mediafire_link(page)
                    tar = bsdtar() if ".rar" in link.lower() else None  # before a download it could not unpack
                    print(f"Downloading {author}'s DOA3 mod costumes ({megabytes} MB)...", flush=True)
                    fetch_verified(link, digest, archive, f"{author} costume pack")
                if tar:
                    subprocess.run([tar, "-xf", str(archive), "-C", str(folder)], check=True)
                else:
                    with zipfile.ZipFile(archive) as contents:
                        contents.extractall(folder)
                with costume_publish_guard(ROOT) as game_closed:  # a disc import could take the same slots
                    if not game_closed:
                        raise ValueError(RUNNING_MESSAGE)
                    result = run_costume_import(ROOT, subprocess.call, [
                        str(script), "--folder", str(folder), "--name", mod, "--disc", str(disc), "--out", str(mods),
                        "--only", *stems.split(),
                    ])
                if result == 0 and cached_pack is not None:
                    cached_pack.unlink(missing_ok=True)
        except (OSError, ValueError, subprocess.CalledProcessError, http.client.HTTPException,
                zipfile.BadZipFile) as error:
            print(f"Skipped {author}'s DOA3 mod costumes; the game still plays, and the next build tries again. {error}",
                  flush=True)
            continue
        if result:
            print(f"Some of {author}'s DOA3 mod costumes were not imported; the game still plays."
                  f" To try again, delete mods/{mod} if it is there and rebuild.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("iso", type=Path, nargs="?",
                        help="Import this Disc 2 ISO and build the validated program")
    modes = parser.add_mutually_exclusive_group()
    modes.add_argument("--build-only", action="store_true", help="Rebuild authenticated generated sources")
    modes.add_argument("--lift-only", action="store_true", help="Generate without building the runner")
    modes.add_argument("--disassemble", action="store_true",
                       help="Rewrite function shards from a fresh disassembly, then build")
    modes.add_argument("--update", action="store_true",
                       help="Rebuild from private/play-disc after an update, checked like an ISO build")
    games = parser.add_mutually_exclusive_group()
    games.add_argument("--doa2u-only", action="store_true", help="Build only Dead or Alive 2 Ultimate")
    games.add_argument("--doa1u-only", action="store_true", help="Build only Dead or Alive 1 Ultimate")
    parser.add_argument("--extractor", help="extract-xiso to use instead of the one on PATH")
    parser.add_argument("--doa3", type=Path, help="Optional Dead or Alive 3 ISO or extracted disc folder to import")
    parser.add_argument("--doa4", type=Path, help="Optional Dead or Alive 4 ISO or extracted disc folder to import")
    parser.add_argument("--doaxbv", "--doax", type=Path, help="Optional Xtreme Beach Volleyball ISO or extracted folder")
    parser.add_argument("--doax2", type=Path, help="Optional Dead or Alive Xtreme 2 (Xbox 360) ISO or extracted folder")
    parser.add_argument("--doad", type=Path, help="Optional Dimensions decrypted .cci/.3ds or extracted RomFS folder")
    parser.add_argument("--no-optional-discs", action="store_true",
                        help="Skip auto-searching and prompting for optional game images and folders")
    # A launcher that could not list the discs: leaving them out was not the player's choice.
    parser.add_argument("--discs-not-asked", action="store_true", help=argparse.SUPPRESS)
    args = parser.parse_args()
    if not args.lift_only and refuse_if_running(ROOT):
        return 1
    try:
        optional_selected = resolve_optional_discs(args)
        with build_lock():
            # A game can have started while this build waited for another one.
            if not args.lift_only and refuse_if_running(ROOT):
                return 1
            built = build(args.build_only, args.lift_only, args.iso, args.disassemble, args.extractor, args.update,
                          doa2u=not args.doa1u_only, doa1u=not args.doa2u_only)
            if optional_selected:
                remember_discs(ROOT, optional_selected)
            asked = not args.discs_not_asked and (args.no_optional_discs or (
                not args.build_only and not args.update and sys.stdin.isatty() and sys.stdout.isatty()))
            if (args.iso is not None and not args.lift_only and asked
                    and not mark_skipped_discs(ROOT, optional_selected)):
                print("Warning: could not save the discs you left out in private/launcher.json; "
                      "a later start may import them.", flush=True)
    except (OSError, ValueError, KeyError, ImportError, subprocess.CalledProcessError) as error:
        print(f"Build failed: {error}", file=sys.stderr)
        return 1
    # A lift-only run builds no recomp_adx_encode, so its soundtrack steps would only half work.
    if not args.lift_only:
        if optional_selected:
            if "doax2" in optional_selected:
                retry_doax2_swimsuits(ROOT)
            import_optional_assets(
                ROOT,
                optional_selected,
                run=subprocess.call,
                enable_voices=not args.update or args.doa4 is not None,
            )
        update_soundtrack()
        if extras_on(ROOT, "addedCostumes"):
            update_booster_costumes()
            update_doa1u_costumes()
            update_costume_packs()
    if args.iso is not None:
        print("Build complete. " + ("Run DOA2U.exe to play." if sys.platform == "win32"
                                    else "Run ./launcher.sh to play."))
    # The launchers look for this line, so DOA1U never goes missing silently.
    if not args.lift_only and not args.doa2u_only and "doa1u" not in built:
        print("Built without DOA1 Ultimate", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
