# SPDX-License-Identifier: GPL-3.0-or-later
"""Synthetic source authentication and target-custody checks."""
import contextlib
import hashlib
import io
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import threading
import types
import unittest
import zipfile
from unittest.mock import Mock, patch

from build_game import (CAPSTONE, STEPS, build, build_fraction, build_lock, build_jobs, check_free_space, drop_owned_extraction, failure_excerpt,
                        available_memory, drop_moved_cache, drop_stale_cache, hardlinks_work, import_disc, linux_compilers,
                        lifter_revision, main, merge_functions, precompile_shaders, prepare_program_stubs,
                        program_manifest, reusable_program, runner_path, select_xbe, selected_xbe,
                        stage_xbes_from_iso, use_windows_newlines, write_functions)
from extract_iso import sha256
from lift_parallel import _chunks_of


class BuildTests(unittest.TestCase):
    def test_a_first_build_needs_free_disk_space_and_more_without_hard_links(self):
        def free(gigabytes):
            return patch("build_game.shutil.disk_usage",
                         return_value=types.SimpleNamespace(free=int(gigabytes * 1024**3)))

        with tempfile.TemporaryDirectory() as folder, patch("build_game.ROOT", Path(folder)):
            with free(6.5):
                with patch("build_game.hardlinks_work", return_value=True):
                    check_free_space()
                with patch("build_game.hardlinks_work", return_value=False), \
                        self.assertRaisesRegex(ValueError, "6.5 GB free and about 10 GB.*FAT32"):
                    check_free_space()
            with free(2), patch("build_game.hardlinks_work", return_value=True), \
                    patch("build_game.import_disc") as imported:
                with self.assertRaisesRegex(ValueError, "2.0 GB free and about 6 GB.*Free up space"):
                    check_free_space()
                imported_disc = Path(folder) / "private/imported-disc"
                (imported_disc / "disc").mkdir(parents=True)
                (imported_disc / "receipt.json").write_text("{}")
                check_free_space()  # already extracted
                imported.assert_not_called()

    def test_hardlinks_work_probes_os_link(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            probe = root / "probe"
            probe.touch()
            try:
                os.link(probe, root / "probe-link")
                supported = True
            except OSError:
                supported = False
            self.assertIs(hardlinks_work(root), supported)
            with patch("build_game.os.link", side_effect=OSError):
                self.assertFalse(hardlinks_work(root))
            with patch("build_game.os.link") as link:
                self.assertTrue(hardlinks_work(root))
                link.assert_called_once()

    def test_free_space_measures_separate_output_filesystems_and_credits_only_matching_device(self):
        gib = 1024**3
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            private_dir = root / "private"
            build_dir = root / "build"
            unfinished = private_dir / "imported-disc/partial.bin"
            unfinished.parent.mkdir(parents=True)
            build_dir.mkdir()
            unfinished.write_bytes(b"x")

            devs = {root: 1, private_dir: 2, build_dir: 3, unfinished: 2}
            real_stat = os.stat
            real_lstat = os.lstat

            def fake_stat(path, *args, **kwargs):
                p = Path(path)
                info = real_stat(path, *args, **kwargs)
                if p in devs:
                    return types.SimpleNamespace(st_dev=devs[p], st_mode=info.st_mode, st_size=info.st_size)
                return info

            def fake_lstat(path, *args, **kwargs):
                p = Path(path)
                info = real_lstat(path, *args, **kwargs)
                if p == unfinished:
                    return types.SimpleNamespace(st_dev=2, st_mode=info.st_mode, st_size=3 * gib)
                return info

            usages = {root: 1 * gib, private_dir: 20 * gib, build_dir: 20 * gib}

            def fake_usage(path):
                return types.SimpleNamespace(free=usages[Path(path)])

            with patch("build_game.ROOT", root), \
                    patch("build_game.hardlinks_work", return_value=True), \
                    patch("build_game.os.stat", side_effect=fake_stat), \
                    patch("build_game.os.lstat", side_effect=fake_lstat), \
                    patch("build_game.shutil.disk_usage", side_effect=fake_usage):
                # ROOT has only 1 GiB free, but separately mounted private/ and build/ each have 20 GiB.
                check_free_space()
                # Unfinished 3 GiB on private/ (dev 2) satisfies private/'s 4 GiB need (2 + 3 = 5 GiB)...
                usages[private_dir] = 2 * gib
                check_free_space()
                # ...but is NOT credited to build/ (dev 3), which fails at 1 GiB < 2 GiB.
                usages[build_dir] = 1 * gib
                with self.assertRaisesRegex(ValueError, "1.0 GB free and about 2 GB"):
                    check_free_space()

    def test_linux_build_stops_before_import_in_a_folder_the_shell_misreads(self):
        with patch("build_game.sys.platform", "linux"), patch("build_game.import_disc") as imported:
            for root in ("Downloads/DOA2U-0.1 (1).8-Alpha", "Downloads/DOA2U\nAlpha"):
                with patch("build_game.ROOT", root), self.assertRaisesRegex(ValueError, "Rename or move"):
                    build(iso=Path("disc.iso"))
            imported.assert_not_called()
            with patch("build_game.ROOT", "Downloads/DOA2U 0.1.8-Alpha"), \
                    patch("build_game.shutil.which", return_value=None), \
                    self.assertRaisesRegex(ValueError, "CMake"):
                build(iso=Path("disc.iso"))
            imported.assert_not_called()

    def test_pipless_build_stops_before_import(self):
        with patch("build_game.sys.platform", "linux"), patch("build_game.import_disc") as imported, \
                patch("build_game.ROOT", "Downloads/DOA2U"), patch("build_game.on_steamos", return_value=False), \
                patch("build_game.shutil.which", return_value="/usr/bin/tool"), \
                patch.dict("sys.modules", {"capstone": None}), \
                patch("build_game.importlib.util.find_spec", return_value=None), \
                self.assertRaisesRegex(ValueError, "has no pip"):
            build(iso=Path("disc.iso"))
        imported.assert_not_called()

    def test_rebuild_after_an_update_pins_capstone_without_importing(self):
        with patch("build_game.sys.platform", "linux"), patch("build_game.import_disc") as imported, \
                patch("build_game.ROOT", "Downloads/DOA2U"), patch("build_game.on_steamos", return_value=False), \
                patch("build_game.shutil.which", return_value="/usr/bin/tool"), \
                patch.dict("sys.modules", {"capstone": None}), \
                patch("build_game.importlib.util.find_spec", return_value=None), \
                self.assertRaisesRegex(ValueError, "has no pip"):
            build(update=True)
        imported.assert_not_called()

    def test_rebuild_after_an_update_runs_again_after_installing_capstone(self):
        old = types.SimpleNamespace(__version__="0.0.1")
        with patch("build_game.sys.platform", "linux"), patch("build_game.import_disc") as imported,                 patch("build_game.ROOT", "Downloads/DOA2U"), patch("build_game.on_steamos", return_value=False),                 patch("build_game.shutil.which", return_value="/usr/bin/tool"),                 patch.dict("sys.modules", {"capstone": old}),                 patch("build_game.importlib.util.find_spec", return_value=object()),                 patch("build_game.subprocess.check_call") as pip,                 patch("build_game.subprocess.call", return_value=0) as again:
            # The old Capstone stays imported, so a fresh Python builds and its result stands.
            with self.assertRaises(SystemExit) as stopped:
                build(update=True)
            self.assertEqual(stopped.exception.code, 0)
            pip.assert_called_once_with([sys.executable, "-m", "pip", "install", f"capstone=={CAPSTONE}"])
            self.assertEqual(again.call_args.args[0], [sys.executable, *sys.argv])
            # The fresh Python is marked, so a Capstone that stays wrong ends in an error, not another child.
            self.assertEqual(again.call_args.kwargs["env"]["RECOMP_CAPSTONE_RETRY"], "1")
            with patch.dict("os.environ", {"RECOMP_CAPSTONE_RETRY": "1"}), \
                    self.assertRaisesRegex(ValueError, "run the build again"):
                build(update=True)
            self.assertEqual(again.call_count, 1)
            # An ISO build still asks the player to run it again.
            with self.assertRaisesRegex(ValueError, "run the build again"):
                build(iso=Path("disc.iso"))
        imported.assert_not_called()

    def test_steamos_build_stops_before_import_and_names_the_container_script(self):
        with patch("build_game.sys.platform", "linux"), patch("build_game.import_disc") as imported, \
                patch("build_game.ROOT", "Downloads/DOA2U"), patch("build_game.on_steamos", return_value=True), \
                self.assertRaisesRegex(ValueError, "build_steamdeck.sh"):
            build(iso=Path("disc.iso"))
        imported.assert_not_called()

    def test_jobs_fit_every_chunk_in_free_memory(self):
        gib = 1 << 30
        self.assertEqual(build_jobs(True, cpus=16, memory=24 * gib), 16)
        self.assertEqual(build_jobs(False, cpus=16, memory=12 * gib), 12)
        self.assertEqual(build_jobs(True, cpus=8, memory=3 * gib + gib // 4), 6)
        self.assertEqual(build_jobs(True, cpus=8, memory=4 * gib), 8)
        self.assertEqual(build_jobs(False, cpus=8, memory=gib), 1)
        # Below one chunk's budget, keep a floor of 1 job.
        self.assertEqual(build_jobs(False, cpus=8, memory=gib // 2), 1)
        self.assertEqual(build_jobs(True, cpus=16, memory=None), 4)

    def test_cache_naming_another_compiler_is_dropped(self):
        with tempfile.TemporaryDirectory() as folder:
            cache = Path(folder) / "CMakeCache.txt"
            for cached, compiler, kept in (("STRING=/usr/bin/clang", "/usr/bin/clang", True),
                                           ("STRING=/usr/bin/clang", "/usr/bin/gcc", False),
                                           ("FILEPATH=/usr/bin/cc", "/usr/bin/clang", False),
                                           ("FILEPATH=/usr/bin/cc", None, True)):
                cache.write_text(f"CMAKE_C_COMPILER:{cached}\nCMAKE_C_COMPILER_AR:FILEPATH=/usr/bin/ar\n")
                drop_stale_cache(Path(folder), compiler)
                self.assertEqual(cache.is_file(), kept, (cached, compiler))

    def test_cache_from_another_folder_is_dropped_but_downloads_stay(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            build, source = root / "build", root / "recomp-runtime"
            moved = root / "old" / "build"

            def populate(cache_dir, home):
                shutil.rmtree(build, ignore_errors=True)
                for part in ("CMakeFiles", "_deps/sdl3-src", "_deps/sdl3-subbuild", "_deps/sdl3-build"):
                    (build / part).mkdir(parents=True)
                (build / "CMakeCache.txt").write_text(
                    f"CMAKE_CACHEFILE_DIR:INTERNAL={cache_dir}\nCMAKE_HOME_DIRECTORY:INTERNAL={home}\n")
                (build / "_deps/sdl3-subbuild/CMakeCache.txt").write_text(
                    f"CMAKE_CACHEFILE_DIR:INTERNAL={cache_dir}/_deps/sdl3-subbuild\n")

            for cache_dir, home, kept in (
                    (build.as_posix(), source.as_posix(), True),
                    (str(build), str(source), True),
                    (moved.as_posix(), source.as_posix(), False),
                    (build.as_posix(), (root / "old" / "recomp-runtime").as_posix(), False)):
                populate(cache_dir, home)
                drop_moved_cache(build, source)
                self.assertEqual((build / "CMakeCache.txt").is_file(), kept, (cache_dir, home))
                self.assertEqual((build / "CMakeFiles").is_dir(), kept)
                self.assertEqual((build / "_deps/sdl3-subbuild").is_dir(), kept)
                self.assertEqual((build / "_deps/sdl3-build").is_dir(), kept)
                self.assertTrue((build / "_deps/sdl3-src").is_dir())

            # A subbuild left at an old path is cleared even when the root cache was already removed.
            populate(build.as_posix(), source.as_posix())
            (build / "CMakeCache.txt").unlink()
            (build / "_deps/sdl3-subbuild/CMakeCache.txt").write_text(
                f"CMAKE_CACHEFILE_DIR:INTERNAL={moved.as_posix()}/_deps/sdl3-subbuild\n")
            drop_moved_cache(build, source)
            self.assertFalse((build / "_deps/sdl3-subbuild").exists())
            self.assertTrue((build / "_deps/sdl3-src").is_dir())
            # No cache yet: nothing to do.
            shutil.rmtree(build)
            drop_moved_cache(build, source)

    @unittest.skipUnless(sys.platform == "win32", "Windows paths ignore case and slash direction")
    def test_cache_path_case_and_slashes_do_not_count_as_moved(self):
        with tempfile.TemporaryDirectory() as folder:
            build, source = Path(folder) / "build", Path(folder) / "recomp-runtime"
            build.mkdir()
            (build / "CMakeCache.txt").write_text(
                f"CMAKE_CACHEFILE_DIR:INTERNAL={build.as_posix().swapcase()}\n"
                f"CMAKE_HOME_DIRECTORY:INTERNAL={str(source).upper()}\n")
            drop_moved_cache(build, source)
            self.assertTrue((build / "CMakeCache.txt").is_file())

    def test_cache_naming_another_generator_is_dropped(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            cache = root / "CMakeCache.txt"
            cmake_files = root / "CMakeFiles"
            subbuild = root / "_deps" / "sdl3-subbuild"
            cmake_files.mkdir()
            subbuild.mkdir(parents=True)
            (cmake_files / "stale").write_text("old")
            (subbuild / "CMakeCache.txt").write_text("CMAKE_GENERATOR:INTERNAL=MinGW Makefiles\n")
            cache.write_text("CMAKE_GENERATOR:INTERNAL=MinGW Makefiles\n")
            drop_stale_cache(root, None, "Ninja")
            self.assertFalse(cache.exists())
            self.assertFalse(cmake_files.exists())
            self.assertFalse((root / "_deps").exists())
            # Also recover when a prior failed 0.7.0 run left a Ninja root cache alongside stale _deps.
            cmake_files.mkdir()
            subbuild.mkdir(parents=True)
            cache.write_text("CMAKE_GENERATOR:INTERNAL=Ninja\n")
            (subbuild / "CMakeCache.txt").write_text("CMAKE_GENERATOR:INTERNAL=MinGW Makefiles\n")
            drop_stale_cache(root, None, "Ninja")
            self.assertFalse(cache.exists())
            self.assertFalse(cmake_files.exists())
            self.assertFalse((root / "_deps").exists())
            # Matching Ninja caches stay intact.
            cmake_files.mkdir()
            subbuild.mkdir(parents=True)
            cache.write_text("CMAKE_GENERATOR:INTERNAL=Ninja\n")
            (subbuild / "CMakeCache.txt").write_text("CMAKE_GENERATOR:INTERNAL=Ninja\n")
            drop_stale_cache(root, None, "Ninja")
            self.assertTrue(cache.is_file())
            self.assertTrue(cmake_files.is_dir())
            self.assertTrue((subbuild / "CMakeCache.txt").is_file())

    def test_free_memory_stays_within_a_container_limit(self):
        files = {"/proc/meminfo": "MemTotal: 32000000 kB\nMemAvailable: 24000000 kB\n",
                 "/sys/fs/cgroup/memory.max": "8000000000\n", "/sys/fs/cgroup/memory.current": "2000000000\n"}

        def fake_open(path, *args, **kwargs):
            if path not in files:
                raise FileNotFoundError(path)
            return io.StringIO(files[path])
        with patch("builtins.open", fake_open):
            self.assertEqual(available_memory(), 6000000000)
            files["/sys/fs/cgroup/memory.stat"] = "anon 1000000000\ninactive_file 1500000000\n"
            self.assertEqual(available_memory(), 7500000000)  # page cache the kernel can drop
            files["/sys/fs/cgroup/memory.max"] = "max\n"
            self.assertEqual(available_memory(), 24000000 * 1024)

    def test_linux_prefers_clang_unless_the_environment_names_a_compiler(self):
        tools = {"clang": "/usr/bin/clang", "clang++": "/usr/bin/clang++"}
        with patch.dict("build_game.os.environ", {}, clear=True):
            with patch("build_game.shutil.which", side_effect=tools.get):
                self.assertEqual(linux_compilers(), ("/usr/bin/clang", "/usr/bin/clang++"))
            with patch("build_game.shutil.which", side_effect={"clang": "/usr/bin/clang"}.get):
                self.assertIsNone(linux_compilers())
        with patch.dict("build_game.os.environ", {"CC": "gcc"}, clear=True), \
                patch("build_game.shutil.which", side_effect=tools.get):
            self.assertIsNone(linux_compilers())

    def test_failure_excerpt_keeps_an_early_cause_ahead_of_a_long_tail(self):
        # CMake prints "Could not create named generator" first, then its whole help.
        help_text = [f"  Generator {i}" for i in range(70)]
        excerpt = failure_excerpt(["CMake Error: Could not create named generator X", "", *help_text])
        self.assertEqual(excerpt[0], "CMake Error: Could not create named generator X")
        self.assertEqual(excerpt[20:22], ["...", help_text[-20]])
        self.assertEqual(excerpt[-1], help_text[-1])
        # An error inside the tail, or none, leaves the plain tail; short logs print whole.
        tail = [f"line {i}" for i in range(30)]
        self.assertEqual(failure_excerpt([*tail, "error: last"]), [*tail[11:], "error: last"])
        self.assertEqual(failure_excerpt(tail), tail[-20:])
        # An early error close to the tail joins it without a gap.
        self.assertEqual(failure_excerpt(["error: near", *tail[:20]]), ["error: near", *tail[:20]])
        self.assertEqual(failure_excerpt(["error: only"]), ["error: only"])

    def test_function_shards_round_trip_without_call_edges(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            functions = [{"start": hex(i), "calls_to": [], "called_by": ["0x1"]} for i in range(2500)]
            (root / "functions.json").write_text(json.dumps(functions))
            (root / "shards").mkdir()
            (root / "shards/99.json").write_text("[]")
            with patch("build_game.FUNCTIONS", root / "shards"):
                write_functions(root)
                merge_functions(root / "merged.json")
            self.assertEqual(sorted(p.name for p in (root / "shards").iterdir()), ["00.json", "01.json", "02.json"])
            self.assertEqual(json.loads((root / "merged.json").read_text()), [{"start": hex(i)} for i in range(2500)])

    def test_progress_counts_finished_steps_then_output_or_time(self):
        plan = list(STEPS)
        total = sum(seconds for seconds, _ in STEPS.values())
        self.assertEqual(build_fraction(plan, 0, 0, 0), 0)
        # Half the lift's elapsed time after the parser and disassembly.
        self.assertAlmostEqual(build_fraction(plan, 2, 0, 30), (5 + 1440 + 60 * 0.5) / total)
        # A silent, slow disassembly moves by time but stops short of its end.
        self.assertAlmostEqual(build_fraction(plan, 1, 0, 10**6), (5 + 1440 * 0.95) / total)
        self.assertAlmostEqual(build_fraction(plan, 1, 500, 0), (5 + 1440 * 0.99) / total)
        self.assertEqual(build_fraction(plan, len(plan), 0, 0), 1)
        self.assertEqual(build_fraction(["configure", "build"], 1, 0, 0), 20 / 85)
        # The compiler's up-front file list does not move the bar.
        self.assertEqual(build_fraction(["build"], 0, 109, 0), 0)
        self.assertAlmostEqual(build_fraction(["build"], 0, 0, 10**6), 0.95)

    def test_full_build_reuses_only_an_unchanged_program_from_the_same_recipe(self):
        with tempfile.TemporaryDirectory() as folder:
            generated, receipt = Path(folder) / "generated", Path(folder) / "receipt.json"
            self.assertIsNone(reusable_program(receipt, generated, {"xbe": "a"}, False))
            generated.mkdir()
            for name in ("recomp_0000.c", "recomp_dispatch.c", "recomp_funcs.h"):
                (generated / name).write_text("int x;\n")
            manifest, ebp = program_manifest(generated)
            receipt.write_text(json.dumps({"recipe": {"xbe": "a"}, "manifest_sha256": manifest, "ebp_count": ebp}))
            self.assertIsNotNone(reusable_program(receipt, generated, {"xbe": "a"}, False))
            self.assertIsNone(reusable_program(receipt, generated, {"xbe": "b"}, False))
            self.assertIsNone(reusable_program(receipt, generated, {"xbe": "a"}, True))  # not the pinned program
            with patch("build_game.PROGRAM_SHA256", manifest):
                self.assertIsNotNone(reusable_program(receipt, generated, {"xbe": "a"}, True))
            valid = receipt.read_text()
            receipt.write_text("[]")  # parses, but is no receipt
            self.assertIsNone(reusable_program(receipt, generated, {"xbe": "a"}, False))
            receipt.write_text(valid)
            (generated / "recomp_0000.c").write_text("int y;\n")
            self.assertIsNone(reusable_program(receipt, generated, {"xbe": "a"}, False))

    def test_manifest_authenticates_members_and_contents(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "recomp_0000.c").write_text("void synthetic(void) {\n    uint32_t ebp;\n}\n")
            (root / "recomp_dispatch.c").write_text("/* synthetic dispatcher */\n")
            (root / "recomp_funcs.h").write_text("void synthetic(void);\n")
            before, count = program_manifest(root)
            self.assertEqual(count, 1)
            (root / "recomp_funcs.h").write_text("void changed(void);\n")
            self.assertNotEqual(before, program_manifest(root)[0])
            (root / "recomp_0002.c").write_text("/* gap */\n")
            with self.assertRaises(ValueError):
                program_manifest(root)

    def test_generated_files_get_the_windows_line_endings_the_manifest_pins(self):
        with tempfile.TemporaryDirectory() as folder:
            generated = Path(folder)
            (generated / "recomp_0000.c").write_bytes(b"a\nb\r\nc\n")
            with patch("build_game.sys.platform", "darwin"):
                use_windows_newlines(generated)
            self.assertEqual((generated / "recomp_0000.c").read_bytes(), b"a\r\nb\r\nc\r\n")
            # An unchanged chunk keeps its time: runtime-sources hard-links it.
            # A whole second, since NTFS stores times in 100 ns steps.
            os.utime(generated / "recomp_0000.c", ns=(10**9, 10**9))
            with patch("build_game.sys.platform", "darwin"):
                use_windows_newlines(generated)
            self.assertEqual((generated / "recomp_0000.c").stat().st_mtime_ns, 10**9)
            (generated / "recomp_0000.c").write_bytes(b"a\n")
            with patch("build_game.sys.platform", "win32"):
                use_windows_newlines(generated)
            self.assertEqual((generated / "recomp_0000.c").read_bytes(), b"a\n")

    def test_target_hash_and_private_boundary(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "private").mkdir()
            target = root / "private/target.json"
            xbe = root / "private/synthetic.input"
            xbe.write_bytes(b"synthetic input")
            identity = dict(xbe_path="private/synthetic.input", xbe_sha256=sha256(xbe))
            target.write_text(json.dumps(identity))
            with patch("build_game.ROOT", root):
                self.assertEqual(selected_xbe(), xbe.resolve())
                xbe.write_bytes(b"changed")
                with self.assertRaises(ValueError):
                    selected_xbe()
                outside = root / "outside.input"
                outside.write_bytes(b"outside")
                identity.update(xbe_path="private/../outside.input", xbe_sha256=sha256(outside))
                target.write_text(json.dumps(identity))
                with self.assertRaises(ValueError):
                    selected_xbe()

    def test_import_reuses_matching_extraction_and_selects_by_hash(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            disc = root / "private/imported-disc/disc"
            disc.mkdir(parents=True)
            iso = root / "synthetic.iso"
            iso.write_bytes(b"synthetic image")
            (root / "private/imported-disc/receipt.json").write_text(json.dumps(dict(iso_sha256=sha256(iso))))
            (disc / "a.xbe").write_bytes(b"launcher")
            (disc / "b.xbe").write_bytes(b"game")
            (root / "private/target.json").write_text(json.dumps(dict(note="kept")))
            with patch("build_game.ROOT", root), patch("build_game.XBE_SHA256", sha256(disc / "b.xbe")), \
                    patch("build_game.extract") as extract:
                import_disc(iso)
                extract.assert_not_called()
                target = json.loads((root / "private/target.json").read_text())
                self.assertEqual(target["xbe_path"], "private/imported-disc/disc/b.xbe")
                self.assertEqual(target["note"], "kept")
                self.assertEqual(selected_xbe(), (disc / "b.xbe").resolve())
                iso.write_bytes(b"another image")
                # A different ISO replaces the extraction instead of being refused outright.
                def replace(iso, output, extractor):
                    (output / "disc").mkdir(parents=True)
                    (output / "receipt.json").write_text(json.dumps(dict(iso_sha256=sha256(iso))))
                    (output / "disc/b.xbe").write_bytes(b"game")

                with patch("build_game.ROOT", root), patch("build_game.extract", side_effect=replace) as extract:
                    import_disc(iso)
                    extract.assert_called_once()
                    self.assertFalse((disc / "a.xbe").exists())
                    self.assertEqual(json.loads((root / "private/target.json").read_text())["xbe_path"],
                                     "private/imported-disc/disc/b.xbe")
                # An unsupported ISO stages, fails clean, and leaves the good import untouched.
                def bogus(iso, output, extractor):
                    (output / "disc").mkdir(parents=True)
                    (output / "receipt.json").write_text(json.dumps(dict(iso_sha256=sha256(iso))))
                    (output / "disc/c.xbe").write_bytes(b"other")

                iso.write_bytes(b"unwanted image")
                with patch("build_game.ROOT", root), patch("build_game.extract", side_effect=bogus):
                    with self.assertRaises(ValueError):
                        import_disc(iso)
                self.assertFalse((root / "private/imported-disc.staging").exists())
                self.assertEqual((disc / "b.xbe").read_bytes(), b"game")
                self.assertEqual((root / "private/imported-disc/receipt.json").read_text(),
                                 json.dumps(dict(iso_sha256=hashlib.sha256(b"another image").hexdigest())))
                self.assertEqual(selected_xbe(), (disc / "b.xbe").resolve())
                iso.write_bytes(b"another image")
            with patch("build_game.ROOT", root), patch("build_game.XBE_SHA256", "0" * 64):
                with self.assertRaises(ValueError):
                    import_disc(iso)

    def test_built_extraction_is_dropped_and_reused_from_the_play_folder(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            imported, play = root / "private/imported-disc", root / "private/play-disc"
            iso = root / "synthetic.iso"
            iso.write_bytes(b"synthetic image")

            def fresh(iso, output, extractor):
                (output / "disc/sub").mkdir(parents=True)
                (output / "receipt.json").write_text(json.dumps(dict(iso_sha256=sha256(iso))))
                (output / "disc/b.xbe").write_bytes(b"game")
                (output / "disc/sub/data.afs").write_bytes(b"data")

            with patch("build_game.ROOT", root), patch("build_game.XBE_SHA256", hashlib.sha256(b"game").hexdigest()):
                with patch("build_game.extract", side_effect=fresh):
                    import_disc(iso)
                # Saves in the extraction keep it whole.
                (imported / "disc/.recomp-storage").mkdir()
                drop_owned_extraction()
                self.assertTrue((imported / "disc/b.xbe").is_file())
                self.assertFalse(play.exists())
                (imported / "disc/.recomp-storage").rmdir()
                # A play folder missing a file is never left as the only copy.
                (play / "sub").mkdir(parents=True)
                (play / "b.xbe").write_bytes(b"game")
                drop_owned_extraction()
                self.assertTrue((imported / "disc/sub/data.afs").is_file())
                # Nor is one from another import with the same names but other bytes.
                (play / "sub/data.afs").write_bytes(b"old!")
                drop_owned_extraction()
                self.assertTrue((imported / "disc/sub/data.afs").is_file())
                shutil.rmtree(play)
                # A copied play folder with the same bytes counts as whole.
                shutil.copytree(imported / "disc", play)
                # A held file keeps the extraction and does not fail the build.
                with patch("build_game.Path.rename", side_effect=PermissionError("held")):
                    drop_owned_extraction()
                self.assertTrue((imported / "disc/b.xbe").is_file())
                self.assertFalse((imported / "disc.old").exists())

                drop_owned_extraction()
                self.assertFalse((imported / "disc").exists())
                self.assertFalse((imported / "disc.old").exists())
                self.assertTrue((imported / "receipt.json").is_file())
                self.assertEqual((play / "sub/data.afs").read_bytes(), b"data")
                self.assertEqual(selected_xbe(), (play / "b.xbe").resolve())
                with patch("build_game.extract") as extract:
                    import_disc(iso)
                extract.assert_not_called()
                self.assertEqual(selected_xbe(), (play / "b.xbe").resolve())
                # Without the play folder the ISO is extracted again.
                shutil.rmtree(play)
                with patch("build_game.extract", side_effect=fresh) as extract:
                    import_disc(iso)
                extract.assert_called_once()
                self.assertEqual(selected_xbe(), (imported / "disc/b.xbe").resolve())

    def test_packaged_lifter_uses_the_export_pin(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "lifter").mkdir()
            links = [dict(path="tools/xboxrecomp", commit="a" * 40)]
            (root / "public-export.json").write_text(json.dumps(dict(gitlinks=links)))
            with patch("build_game.ROOT", root), patch("build_game.LIFTER", root / "lifter"):
                self.assertEqual(lifter_revision(), "a" * 40)


class BuildLockTests(unittest.TestCase):
    def test_second_build_waits_for_the_first(self):
        with tempfile.TemporaryDirectory() as folder, patch("build_game.ROOT", Path(folder)):
            entered = threading.Event()

            def second():
                with build_lock():
                    entered.set()

            with build_lock():
                thread = threading.Thread(target=second)
                thread.start()
                self.assertFalse(entered.wait(0.5))
            thread.join(30)
            self.assertTrue(entered.is_set())


class PrecompileTests(unittest.TestCase):
    """The precompile-only runner pass a build runs, so the next launch finds its shaders."""

    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        (self.root / "private").mkdir()
        self.logs = self.root / "private/build-logs/abc"
        self.logs.mkdir(parents=True)
        self.xbe = self.root / "private/game.xbe"
        self.xbe.write_bytes(b"synthetic game")
        self.runners = {False: self.root / "build/runner.exe", True: self.root / "build/runner_vulkan.exe"}

    def run_precompile(self, code=0):
        def runner(root=None, vulkan=False):
            return self.runners[vulkan]

        output = io.StringIO()
        with patch("build_game.ROOT", self.root), patch("build_game.sys.platform", "win32"), \
                patch("build_game.selected_xbe", return_value=self.xbe), \
                patch("build_game.runner_path", runner), \
                patch("build_game.subprocess.call", return_value=code) as call, \
                contextlib.redirect_stdout(output):
            precompile_shaders(self.logs)
        return call, output.getvalue()

    def test_every_runner_fills_the_cache_a_launch_reads(self):
        call, output = self.run_precompile()
        self.assertEqual(len(call.call_args_list), 2)
        by_runner = {called.args[0][0]: called for called in call.call_args_list}
        for runner in self.runners.values():
            called = by_runner[str(runner)]
            self.assertEqual(called.args[0][1:], ["--xbe", str(self.xbe), "--precompile-shaders"])
            self.assertEqual(called.kwargs["env"]["RECOMP_SHADER_CACHE"],
                             str(self.root / "private/shader-cache"))
        self.assertEqual(sorted(path.name for path in self.logs.iterdir()),
                         ["precompile-runner.log", "precompile-runner_vulkan.log"])
        self.assertIn("Precompiled draw shaders for runner.exe", output)

    def test_a_failed_runner_only_warns_and_the_next_one_still_runs(self):
        call, output = self.run_precompile(code=5)
        self.assertEqual(len(call.call_args_list), 2)
        self.assertIn("Warning", output)
        self.assertIn("exit code 5", output)
        self.assertIn("next launch", output)

    def test_lift_only_skips_the_precompile(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "private/program/generated").mkdir(parents=True)
            (root / "private/program/functions.json").write_text("[]")
            runner = root / "build/recomp-program/recomp_program_runner"
            runner.parent.mkdir(parents=True)
            runner.write_bytes(b"runner")
            xbe = root / "private/game.xbe"
            xbe.write_bytes(b"game")
            capstone = types.SimpleNamespace(__version__="5.0.7")
            with patch("build_game.ROOT", root), patch("build_game.sys.platform", "darwin"), \
                    patch("build_game.Progress"), patch("build_game.selected_xbe", return_value=xbe), \
                    patch("build_game.runner_path", return_value=runner), \
                    patch("build_game.lifter_revision", return_value="a" * 40), \
                    patch("build_game.merge_functions"), \
                    patch("build_game.program_manifest", return_value=("0" * 64, 0)), \
                    patch.dict("sys.modules", {"capstone": capstone}), \
                    patch("build_game.precompile_shaders") as precompile, \
                    contextlib.redirect_stdout(io.StringIO()):
                build(lift_only=True)
                precompile.assert_not_called()
                build()
                precompile.assert_called_once()

    def test_a_doa1u_failure_leaves_doa2u_built(self):
        for failing in (None, "folder", "lift", "compile", "doa2u compile"):
            with self.subTest(failing), tempfile.TemporaryDirectory() as folder:
                root = Path(folder)
                runners, xbes = {}, {}
                for game, program in (("doa2u", "program"), ("doa1u", "program-doa1u")):
                    (root / "private" / program / "generated").mkdir(parents=True)
                    (root / "private" / program / "functions.json").write_text("[]")
                    runners[game] = root / f"build/recomp-program/{game}"
                    runners[game].parent.mkdir(parents=True, exist_ok=True)
                    runners[game].write_bytes(b"runner")
                    xbes[game] = root / f"private/{game}.xbe"
                    xbes[game].write_bytes(game.encode())
                if failing == "folder":
                    shutil.rmtree(root / "private/program-doa1u")
                    (root / "private/program-doa1u").write_bytes(b"a file where the folder goes")
                compiled = []

                def run_logged(args, log_path, cwd=None, on_line=None):
                    args = [str(arg) for arg in args]
                    if "--build" in args:
                        compiled.append(args)
                    if (failing == "lift" and str(xbes["doa1u"]) in args
                            or failing == "compile" and "recomp_doa1u_runner" in args
                            or failing == "doa2u compile" and "--build" in args):
                        raise subprocess.CalledProcessError(1, args)

                with patch("build_game.ROOT", root), patch("build_game.sys.platform", "darwin"), \
                        patch("build_game.run_logged", side_effect=run_logged), \
                        patch("build_game.selected_xbe", side_effect=lambda game="doa2u": xbes[game]), \
                        patch("build_game.runner_path", side_effect=lambda game="doa2u", **_: runners[game]), \
                        patch("build_game.lifter_revision", return_value="a" * 40), \
                        patch("build_game.merge_functions"), \
                        patch("build_game.program_manifest", return_value=("0" * 64, 0)), \
                        patch.dict("sys.modules", {"capstone": types.SimpleNamespace(__version__="5.0.7")}), \
                        patch("build_game.precompile_shaders"), \
                        contextlib.redirect_stdout(io.StringIO()) as output:
                    if failing == "doa2u compile":
                        with self.assertRaises(subprocess.CalledProcessError):
                            build()
                        continue
                    self.assertEqual(build(), {"doa2u"} if failing else {"doa2u", "doa1u"})
                    if failing is None:
                        continue
                self.assertIn("Warning: Dead or Alive 1 Ultimate failed", output.getvalue())
                self.assertNotIn("recomp_doa1u_runner", compiled[-1])
                receipt = json.loads((root / "private/program/receipt.json").read_text())
                self.assertIn("runner_sha256", receipt)
                doa1u_receipt = root / "private/program-doa1u/receipt.json"
                if doa1u_receipt.is_file():
                    self.assertNotIn("runner_sha256", json.loads(doa1u_receipt.read_text()))


class SoundtrackTests(unittest.TestCase):
    """The optional Jukebox steps after a build; they read the play folder a build leaves."""

    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        (self.root / "private/play-disc/DOA2").mkdir(parents=True)
        (self.root / "private/play-disc/DOA2/bgm.afs").write_bytes(b"synthetic music")
        (self.root / "jukebox").mkdir()

    def run_main(self, argv, call):
        with patch("build_game.ROOT", self.root), patch("build_game.build", return_value={"doa2u", "doa1u"}), \
                patch("build_game.sys.argv", ["build_game.py", *argv]), \
                patch("build_game.subprocess.call", call):
            output = io.StringIO()
            with contextlib.redirect_stdout(output):
                result = main()
        return result, output.getvalue()

    def test_lift_only_skips_the_soundtrack_steps_it_cannot_finish(self):
        call = Mock(return_value=0)
        self.assertEqual(self.run_main(["--lift-only"], call), (0, ""))
        call.assert_not_called()

    def test_import_reads_the_play_folder_the_build_leaves(self):
        call = Mock(return_value=0)
        result, output = self.run_main([], call)
        self.assertEqual((result, output), (0, ""))
        commands = [called.args[0] for called in call.call_args_list]
        self.assertEqual(commands[0][1:], [str(self.root / "tools/import_soundtrack.py"),
                                           str(self.root / "private/play-disc")])
        self.assertEqual(commands[1][1:], [str(self.root / "tools/import_soundtrack.py"), "--level"])

    def test_failed_loudness_level_warns_without_failing_the_build(self):
        for album in ("doa1u", "doa2u-movies"):
            (self.root / "jukebox" / album).mkdir()
            (self.root / "jukebox" / album / "tracks.txt").write_text("#title\tsynthetic\n")
        call = Mock(return_value=3)
        result, output = self.run_main([], call)
        self.assertEqual(result, 0)
        self.assertEqual(len(call.call_args_list), 1)
        self.assertEqual(call.call_args.args[0][-1], "--level")
        self.assertIn("exited with 3", output)
        self.assertIn("loudness", output)

    def test_failed_import_warns_without_failing_the_build(self):
        call = Mock(return_value=1)
        result, output = self.run_main([], call)
        self.assertEqual(result, 0)
        self.assertIn("exited with 1", output)
        self.assertIn("movies' music is missing", output)

    def test_booster_costumes_import_once_and_warn_on_failure(self):
        for album in ("doa1u", "doa2u-movies"):
            (self.root / "jukebox" / album).mkdir()
            (self.root / "jukebox" / album / "tracks.txt").write_text("#title\tsynthetic\n")
        (self.root / "tools").mkdir()
        (self.root / "tools" / "import_doa3_costumes.py").write_text("# stub\n")
        (self.root / "private/play-disc/DOA2/datadvd.afs").write_bytes(b"AFS\0")

        # Failure warns without aborting the build, notes matchmaking impact, and leaves no completion marker.
        fail_call = Mock(return_value=2)
        result, output = self.run_main([], fail_call)
        self.assertEqual(result, 0)
        self.assertIn("DOA3 Booster Pack costumes", output)
        self.assertIn("exited with 2", output)
        self.assertIn("matchmaking", output)
        self.assertFalse((self.root / "mods" / ".doa3-booster-costumes.json").exists())

        # A DOA3 disc costume manifest (mods/doa3-disc) or partial Booster Pack manifest
        # must NOT suppress the Booster Pack retry until the completion marker is written.
        disc_manifest = self.root / "mods/doa3-disc/costumes/._doa3_manifest.json"
        disc_manifest.parent.mkdir(parents=True)
        disc_manifest.write_text('{"stems": {}}\n')
        partial_manifest = self.root / "mods/doa3-ayaa0/costumes/._doa3_manifest.json"
        partial_manifest.parent.mkdir(parents=True)
        partial_manifest.write_text('{"stems": {"ayaa0": "costumes/13/s03_0"}}\n')
        payload = [partial_manifest.parent / "13" / f"s03_0.{ext}" for ext in ("xpr", "cat")]
        payload[0].parent.mkdir()
        for file in payload:
            file.write_bytes(b"X")
        retry_call = Mock(return_value=0)
        result, output = self.run_main([], retry_call)
        self.assertEqual(result, 0)
        self.assertIn("Importing DOA3 Booster Pack costumes", output)
        commands = [called.args[0][1:] for called in retry_call.call_args_list]
        self.assertIn([
            str(self.root / "tools/import_doa3_costumes.py"),
            "--disc", str(self.root / "private/play-disc"),
            "--out", str(self.root / "mods"),
        ], commands)
        self.assertTrue((self.root / "mods" / ".doa3-booster-costumes.json").is_file())

        # Once the completion marker exists and its recorded manifests remain, rebuilds skip.
        skip_call = Mock(return_value=0)
        result, output = self.run_main([], skip_call)
        self.assertEqual(result, 0)
        self.assertNotIn("Booster Pack", output)
        self.assertEqual([c.args[0][1:] for c in skip_call.call_args_list],
                         [[str(self.root / "tools/import_soundtrack.py"), "--level"]])

        # A missing costume file invalidates the receipt although its manifest remains.
        payload[1].unlink()
        result, output = self.run_main([], Mock(return_value=0))
        self.assertEqual(result, 0)
        self.assertIn("Importing DOA3 Booster Pack costumes", output)

        # So does deleting the recorded costume altogether.
        payload[0].unlink()
        partial_manifest.unlink()
        rerun_call = Mock(return_value=0)
        result, output = self.run_main([], rerun_call)
        self.assertEqual(result, 0)
        self.assertIn("Importing DOA3 Booster Pack costumes", output)

        # Costume files whose manifest vanished stop the retry instead of gaining a second copy.
        partial_manifest.unlink(missing_ok=True)
        orphan = self.root / "mods/doa3-ayaa0/costumes/13/s03_0.xpr"
        orphan.parent.mkdir(parents=True, exist_ok=True)
        orphan.write_bytes(b"X")
        receipt = self.root / "mods" / ".doa3-booster-costumes.json"
        receipt.write_text('{"complete": true, "manifests": ["doa3-ayaa0/costumes/._doa3_manifest.json"]}\n')
        orphan_call = Mock(return_value=0)
        result, output = self.run_main([], orphan_call)
        self.assertEqual(result, 0)
        self.assertIn("Skipped DOA3 Booster Pack costumes: doa3-ayaa0", output)
        self.assertFalse(any("import_doa3_costumes.py" in str(c) for c in orphan_call.call_args_list))

        # An unreadable manifest is as lost as a missing one, with or without a receipt.
        receipt.unlink()
        partial_manifest.write_text("{broken")
        result, output = self.run_main([], orphan_call)
        self.assertIn("Skipped DOA3 Booster Pack costumes: doa3-ayaa0", output)
        self.assertFalse(receipt.exists())

        # An import that installed nothing leaves no receipt, and an empty one does not count.
        partial_manifest.unlink()
        orphan.unlink()
        for _ in range(2):
            result, output = self.run_main([], Mock(return_value=0))
            self.assertIn("Importing DOA3 Booster Pack costumes", output)
            self.assertFalse(receipt.exists())
        receipt.write_text('{"complete": true, "manifests": []}\n')
        result, output = self.run_main([], Mock(return_value=0))
        self.assertIn("Importing DOA3 Booster Pack costumes", output)

        # Case-insensitive disc file resolution finds differently-cased DOA2/datadvd.afs.
        from disc_source import resolve_disc_file
        with tempfile.TemporaryDirectory() as case_dir:
            root = Path(case_dir)
            (root / "doa2").mkdir()
            target = root / "doa2" / "DATADVD.AFS"
            target.write_bytes(b"AFS\0")
            found = resolve_disc_file(root, "DOA2/datadvd.afs")
            self.assertIsNotNone(found)
            self.assertTrue(found.is_file())
            self.assertEqual(found.read_bytes(), b"AFS\0")
            self.assertIsNone(resolve_disc_file(root, "DOA2/missing.afs"))

    def test_costume_packs_download_once_and_skip_a_failed_one(self):
        (self.root / "tools").mkdir()
        (self.root / "tools" / "import_doa3_costumes.py").write_text("# stub\n")
        (self.root / "private/play-disc/DOA2/datahdd2.afs").write_bytes(b"AFS\0")
        (self.root / "mods" / "_off").mkdir(parents=True)

        def fetch(url, digest, archive, name):
            if url == "bad":
                raise ValueError("offline.")
            with zipfile.ZipFile(archive, "w") as pack:
                pack.writestr("kas17.xpr", b"X")

        def run(args):
            if "--folder" in args:
                self.assertTrue(Path(args[args.index("--folder") + 1], "kas17.xpr").is_file())
                self.assertEqual(args[args.index("--only") + 1:], ["kas17", "kas18"])
                (self.root / "mods" / args[args.index("--name") + 1]).mkdir()
            return 0

        packs = [("bad", "Bad", 1, "bad", "", "kas17"), ("good", "Good", 1, "good", "", "kas17 kas18"),
                 ("off", "Off", 1, "off", "", "kas17")]
        with patch("build_game.COSTUME_PACKS", packs), patch("build_game.mediafire_link", side_effect=lambda page: page), \
                patch("build_game.importlib.util.find_spec"), \
                patch("build_game.fetch_verified", side_effect=fetch) as download:
            result, output = self.run_main([], Mock(side_effect=run))
            self.assertEqual(result, 0)
            self.assertIn("Skipped Bad's DOA3 mod costumes", output)
            self.assertEqual([call.args[0] for call in download.call_args_list], ["bad", "good"])
            self.assertEqual(list((self.root / "private").glob("costume-pack-*")), [])

            # The next build retries only the pack that failed.
            download.reset_mock()
            self.run_main([], Mock(side_effect=run))
            self.assertEqual([call.args[0] for call in download.call_args_list], ["bad"])

    def test_costume_packs_use_prefetched_cache_without_redownloading(self):
        (self.root / "tools").mkdir()
        (self.root / "tools" / "import_doa3_costumes.py").write_text("# stub\n")
        (self.root / "private/play-disc/DOA2/datahdd2.afs").write_bytes(b"AFS\0")
        cache = self.root / "private/costume-pack-cache"
        cache.mkdir(parents=True)
        cached_zip = cache / "good.zip"
        with zipfile.ZipFile(cached_zip, "w") as pack:
            pack.writestr("kas17.xpr", b"X")
        digest = sha256(cached_zip)

        def run(args):
            if "--folder" in args:
                self.assertTrue(Path(args[args.index("--folder") + 1], "kas17.xpr").is_file())
                (self.root / "mods" / args[args.index("--name") + 1]).mkdir(parents=True)
            return 0

        packs = [("good", "Good", 1, "https://example.invalid/good", digest, "kas17")]
        with patch("build_game.COSTUME_PACKS", packs), \
                patch("build_game.mediafire_link", side_effect=AssertionError("should use cached pack")), \
                patch("build_game.fetch_verified", side_effect=AssertionError("should use cached pack")), \
                patch("build_game.importlib.util.find_spec"):
            # A failed import keeps the cached archive so the next build does not re-download.
            result, _output = self.run_main([], Mock(return_value=1))
            self.assertEqual(result, 0)
            self.assertTrue(cached_zip.exists())
            result, _output = self.run_main([], Mock(side_effect=run))
            self.assertEqual(result, 0)
            self.assertFalse(cached_zip.exists())

    def test_prepare_program_stubs_writes_cmake_compatible_missing_and_stamp(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "recomp-runtime").mkdir()
            rules = root / "recomp-runtime/CMakeLists.txt"
            rules.write_text("# rules\n", encoding="utf-8")
            generated = root / "private/program/generated"
            generated.mkdir(parents=True)
            (generated / "recomp_0000.c").write_text(
                "void sub_00010000(void) { sub_00010010(); sub_00010020(); }\n", encoding="utf-8"
            )
            (generated / "recomp_0001.c").write_text(
                "void sub_00010010(void) { MEM32(0xFD001234u) = 0; }\n", encoding="utf-8"
            )
            (generated / "recomp_dispatch.c").write_text("/* dispatch */\n", encoding="utf-8")
            (generated / "recomp_funcs.h").write_text("/* header */\n", encoding="utf-8")
            manifest, _ = program_manifest(generated)
            with patch("build_game.ROOT", root):
                prepare_program_stubs(generated, manifest)
                missing = generated.parent / "runtime-sources/recomp_program_missing.c"
                stamp = generated.parent / "runtime-sources/recomp_program_missing.c.stamp"
                text = missing.read_text(encoding="utf-8")
                self.assertIn("/* checked from recomp_0001.c */", text)
                self.assertIn("void sub_00010020(void) { recomp_program_missing(0x00010020u); }", text)
                self.assertNotIn("sub_00010010", text)
                self.assertEqual(stamp.read_text(encoding="utf-8"),
                                 f"{manifest} {sha256(rules)} {sha256(missing)}")
                # Re-running with matching stamp leaves mtime untouched.
                os.utime(missing, ns=(10**9, 10**9))
                prepare_program_stubs(generated, manifest)
                self.assertEqual(missing.stat().st_mtime_ns, 10**9)

    def test_stage_xbes_from_iso_writes_fixed_safe_names(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            fake_iso = root / "disc.iso"
            fake_iso.write_bytes(b"iso")
            payload = b"XBE-DOA2U"
            digest = hashlib.sha256(payload).hexdigest()

            class FakeXdvdfs:
                def __init__(self, _path):
                    pass

                def list(self, _dir):
                    return ["../evil.xbe"]

                def read(self, _name):
                    return payload

                def close(self):
                    pass

            with patch("build_game.ROOT", root), \
                    patch("build_game.XBE_SHA256", digest), \
                    patch("build_game.Xdvdfs", FakeXdvdfs):
                staged, stage_dir = stage_xbes_from_iso(fake_iso)
                self.assertIsNotNone(staged)
                self.assertEqual(staged["doa2u"].name, "doa2u.xbe")
                self.assertEqual(staged["doa2u"].parent, Path(stage_dir.name).resolve())
                self.assertFalse((root / "evil.xbe").exists())
                stage_dir.cleanup()
                self.assertFalse(staged["doa2u"].exists())

    def test_doa1u_costumes_import_once_and_warn_on_failure(self):
        (self.root / "tools").mkdir()
        (self.root / "tools" / "import_doa1_costumes.py").write_text("# stub\n")
        (self.root / "private/play-disc/Doa1.xbe").write_bytes(b"XBEH")

        call = Mock(return_value=2)
        result, output = self.run_main([], call)
        self.assertEqual(result, 0)
        self.assertIn("Importing DOA1U costumes", output)
        self.assertIn("import_doa1_costumes.py exited with 2; the game still plays", output)
        self.assertIn([
            str(self.root / "tools/import_doa1_costumes.py"),
            "--disc", str(self.root / "private/play-disc"),
            "--out", str(self.root / "mods"),
        ], [called.args[0][1:] for called in call.call_args_list])

        # An active import that found no free slots is retried.
        manifest = self.root / "mods/doa1u-costumes/costumes/._doa1_manifest.json"
        manifest.parent.mkdir(parents=True)
        manifest.write_text('{"stems": {}}\n')
        _result, output = self.run_main([], Mock(return_value=0))
        self.assertIn("Importing DOA1U costumes", output)

        # A mod folder the player disabled is not imported again.
        (self.root / "mods/doa1u-costumes").rename(self.root / "mods/_doa1u-costumes")
        _result, output = self.run_main([], Mock(return_value=0))
        self.assertNotIn("DOA1U costumes", output)


class ParallelLiftTests(unittest.TestCase):
    def test_chunks_of_interleaves_every_item_across_workers(self):
        items = list(range(10))
        shards = _chunks_of(items, 4)
        self.assertEqual(shards, [[0, 4, 8], [1, 5, 9], [2, 6], [3, 7]])
        self.assertEqual(sorted(x for shard in shards for x in shard), items)
        self.assertEqual(_chunks_of([1, 2], 8), [[1], [2]])


class OptionalDiscBuildTests(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        (self.root / "private/play-disc/DOA2").mkdir(parents=True)
        (self.root / "private/play-disc/DOA2/bgm.afs").write_bytes(b"synthetic music")
        (self.root / "jukebox").mkdir()

    def run_main(self, argv, call):
        with patch("build_game.ROOT", self.root), patch("build_game.build"), \
                patch("build_game.sys.argv", ["build_game.py", *argv]), \
                patch("build_game.subprocess.call", call):
            output = io.StringIO()
            with contextlib.redirect_stdout(output):
                result = main()
        return result, output.getvalue()

    def test_optional_discs_explicit_flags_validate_before_build_and_import_after(self):
        from test_optional_discs import make_doa3_iso, make_doa4_iso
        doa3 = self.root / "doa3.iso"
        doa4 = self.root / "doa4.iso"
        make_doa3_iso(doa3)
        make_doa4_iso(doa4)

        # Wrong disc passed to --doa4 stops before build() runs.
        with patch("build_game.ROOT", self.root), patch("build_game.build") as build_fn, \
                patch("build_game.sys.argv", ["build_game.py", "--doa4", str(doa3)]), \
                contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(main(), 1)
        build_fn.assert_not_called()

        # Valid --doa3 and --doa4 import after build() succeeds.
        for album in ("doa1u", "doa2u-movies"):
            (self.root / "jukebox" / album).mkdir()
            (self.root / "jukebox" / album / "tracks.txt").write_text("#title\tsynthetic\n")
        call = Mock(return_value=0)
        result, _output = self.run_main(["--doa3", str(doa3), "--doa4", str(doa4)], call)
        self.assertEqual(result, 0)
        commands = [called.args[0][1:] for called in call.call_args_list]
        self.assertIn([str(self.root / "tools/import_soundtrack.py"), "--soundtrack-only", str(doa3.resolve())], commands)
        self.assertIn([str(self.root / "tools/import_soundtrack.py"), "--soundtrack-only", str(doa4.resolve())], commands)
        self.assertIn([str(self.root / "tools/import_doa4_voices.py"), str(doa4.resolve())], commands)

    def test_failed_build_does_not_remember_discovered_discs(self):
        with patch("build_game.ROOT", self.root), \
                patch("build_game.plan_optional_discs", return_value=[
                    {"id": "doa3", "source": "found", "imported": False, "title": "DOA3",
                     "found": str(self.root / "doa3.iso")}]), \
                patch("build_game.sys.stdin.isatty", return_value=False), \
                patch("build_game.sys.argv", ["build_game.py", "invalid.iso"]), \
                patch("build_game.build", side_effect=ValueError("invalid disc")), \
                patch("build_game.remember_discs") as remember, \
                contextlib.redirect_stderr(io.StringIO()), contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(main(), 1)
        remember.assert_not_called()

    def test_dimensions_and_doax_are_soundtrack_only(self):
        from test_optional_discs import make_doad_image, make_doax_iso
        doad = self.root / "dimensions.cci"
        doax = self.root / "beach.iso"
        make_doad_image(doad)
        make_doax_iso(doax)
        for album in ("doa1u", "doa2u-movies"):
            (self.root / "jukebox" / album).mkdir()
            (self.root / "jukebox" / album / "tracks.txt").write_text("#title\tsynthetic\n")
        call = Mock(return_value=0)
        args = ["--no-optional-discs", "--doaxbv", str(doax), "--doad", str(doad)]
        result, _output = self.run_main(args, call)
        self.assertEqual(result, 0)
        commands = [called.args[0][1:] for called in call.call_args_list]
        importer = str(self.root / "tools/import_soundtrack.py")
        self.assertEqual(commands, [[importer, "--soundtrack-only", str(doax.resolve())],
                                    [importer, "--soundtrack-only", str(doad.resolve())],
                                    [importer, "--level"]])

    def test_no_optional_discs_flag_skips_auto_search(self):
        iso = self.root / "disc2.iso"
        iso.write_bytes(b"synthetic")
        (self.root / "tools").mkdir(exist_ok=True)
        (self.root / "tools/import_doax2_swimsuits.py").touch()
        # Unmarked, a source saved by an earlier build would be imported at the next game start.
        settings = self.root / "private/launcher.json"
        settings.write_text(json.dumps({"height": 720, "doa3_source": "doa3.iso"}), encoding="utf-8")
        call = Mock(return_value=0)
        with patch("build_game.ROOT", self.root), patch("build_game.build"), \
                patch("build_game.plan_optional_discs") as plan_fn, \
                patch("build_game.sys.argv", ["build_game.py", str(iso), "--no-optional-discs"]), \
                patch("build_game.subprocess.call", call), \
                contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(main(), 0)
        plan_fn.assert_not_called()
        self.assertEqual(json.loads(settings.read_text(encoding="utf-8")),
                         {"height": 720, "doa3_source": "doa3.iso",
                          **{f"{disc_id}_skipped": True for disc_id in ("doa3", "doa4", "doaxbv", "doax2", "doad")}})

    def test_explicit_doax2_build_clears_stale_failure_record(self):
        from optional_discs import FAILED_DOAX2_SWIMSUITS
        from test_optional_discs import make_xdvdfs
        (self.root / "tools").mkdir(exist_ok=True)
        (self.root / "tools/import_doax2_swimsuits.py").touch()
        doax2 = self.root / "doax2.iso"
        make_xdvdfs(doax2, {name: b"AFS\0" for name in ("chr.afs", "werone.afs", "wertwo.afs")})
        failed = self.root / FAILED_DOAX2_SWIMSUITS
        failed.write_text(f"{doax2.resolve()}\n", encoding="utf-8")
        seen = []

        def fake_import(root, selected, **_kwargs):
            seen.append((selected, failed.exists()))

        with patch("build_game.ROOT", self.root), patch("build_game.build"), \
                patch("build_game.import_optional_assets", side_effect=fake_import), \
                patch("build_game.sys.argv", ["build_game.py", "--build-only", "--no-optional-discs", "--doax2", str(doax2)]), \
                patch("build_game.subprocess.call", return_value=0), \
                contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(main(), 0)
        self.assertEqual(seen, [({"doax2": doax2.resolve()}, False)])

    def test_a_build_that_did_not_ask_marks_no_disc_skipped(self):
        iso = self.root / "disc2.iso"
        iso.write_bytes(b"synthetic")

        class Terminal(io.StringIO):
            def isatty(self):
                return True

        for flags in (["--no-optional-discs", "--discs-not-asked"], ["--build-only"], ["--update"]):
            with self.subTest(flags=flags), patch("build_game.ROOT", self.root), patch("build_game.build"), \
                    patch("build_game.sys.argv", ["build_game.py", str(iso), *flags]), \
                    patch("build_game.subprocess.call", return_value=0), \
                    patch("build_game.sys.stdin", Terminal()), contextlib.redirect_stdout(Terminal()), \
                    patch("build_game.mark_skipped_discs") as mark:
                self.assertEqual(main(), 0)
                mark.assert_not_called()

    def test_update_does_not_rediscover_a_skipped_partially_imported_disc(self):
        from test_optional_discs import make_doa3_iso
        make_doa3_iso(self.root / "doa3.iso")
        for album in ("doa1u", "doa2u-movies", "doa3"):
            (self.root / "jukebox" / album).mkdir(exist_ok=True)
            (self.root / "jukebox" / album / "tracks.txt").write_text("#title\tsynthetic\n")
        (self.root / "tools").mkdir(exist_ok=True)
        (self.root / "tools" / "import_doa3_costumes.py").write_text("# stub\n")
        (self.root / "private" / "play-disc" / "DOA2.xbe").write_bytes(b"XBEH")
        settings = self.root / "private/launcher.json"
        for skipped in (False, True):
            settings.write_text(json.dumps({"game_source": str(self.root / "disc2.iso"), "doa3_skipped": skipped}),
                                encoding="utf-8")
            (self.root / "disc2.iso").write_bytes(b"synthetic")
            call = Mock(return_value=0)
            self.assertEqual(self.run_main(["--update"], call)[0], 0)
            imported = any("import_doa3_costumes.py" in " ".join(map(str, c.args[0])) for c in call.call_args_list)
            self.assertEqual(imported, not skipped)

    def test_update_imports_missing_doa3_costumes_from_remembered_or_partial_disc(self):
        from test_optional_discs import make_doa3_iso, make_doa4_iso
        doa3 = self.root / "doa3.iso"
        doa4 = self.root / "doa4.iso"
        make_doa3_iso(doa3)
        make_doa4_iso(doa4)
        for album in ("doa1u", "doa2u-movies", "doa3"):
            (self.root / "jukebox" / album).mkdir(exist_ok=True)
            (self.root / "jukebox" / album / "tracks.txt").write_text("#title\tsynthetic\n")
        (self.root / "tools").mkdir(exist_ok=True)
        (self.root / "tools" / "import_doa3_costumes.py").write_text("# stub\n")
        (self.root / "private" / "play-disc" / "DOA2.xbe").write_bytes(b"XBEH")

        # 1. Remembered doa3_source in private/launcher.json imports missing DOA3 costumes on --update.
        (self.root / "private" / "launcher.json").write_text(
            json.dumps({"doa3_source": str(doa3)}) + "\n", encoding="utf-8"
        )
        call = Mock(return_value=0)
        result, _output = self.run_main(["--update"], call)
        self.assertEqual(result, 0)
        commands = [c.args[0][1:] for c in call.call_args_list]
        self.assertIn([
            str(self.root / "tools/import_doa3_costumes.py"),
            "--doa3", str(doa3.resolve()),
            "--disc", str(self.root / "private/play-disc"),
            "--out", str(self.root / "mods"),
        ], commands)
        # Unrelated DOA4 disc without a remembered source or prior import is NOT auto-imported on --update.
        self.assertFalse(any("doa4" in " ".join(cmd).lower() for cmd in commands))

        # 2. Partially imported DOA3 (tracks.txt already present, no saved doa3_source yet) discovers DOA3 only.
        (self.root / "private" / "launcher.json").write_text("{}\n", encoding="utf-8")
        call2 = Mock(return_value=0)
        with patch("build_game.discover_discs", return_value={"doa3": doa3.resolve()}) as disc_search:
            result, _output = self.run_main(["--update"], call2)
        self.assertEqual(result, 0)
        disc_search.assert_called_once()
        self.assertEqual(disc_search.call_args.kwargs["needed"], ["doa3"])
        commands2 = [c.args[0][1:] for c in call2.call_args_list]
        self.assertIn([
            str(self.root / "tools/import_doa3_costumes.py"),
            "--doa3", str(doa3.resolve()),
            "--disc", str(self.root / "private/play-disc"),
            "--out", str(self.root / "mods"),
        ], commands2)

    def test_update_after_christie_only_import_backfills_soundtrack_and_costumes(self):
        from test_optional_discs import make_doa3_iso
        doa3 = self.root / "elsewhere" / "doa3.iso"
        doa3.parent.mkdir(parents=True, exist_ok=True)
        make_doa3_iso(doa3)
        for album in ("doa1u", "doa2u-movies"):
            (self.root / "jukebox" / album).mkdir(exist_ok=True)
            (self.root / "jukebox" / album / "tracks.txt").write_text("#title\tsynthetic\n")
        (self.root / "tools").mkdir(exist_ok=True)
        (self.root / "tools" / "import_christie.py").write_text("# stub\n")
        (self.root / "tools" / "import_doa3_costumes.py").write_text("# stub\n")
        (self.root / "private" / "play-disc" / "DOA2.xbe").write_bytes(b"XBEH")
        christie_dir = self.root / "private" / "christie"
        christie_dir.mkdir(parents=True, exist_ok=True)
        for name in (
            "christie.bin", "voice.afs", "cos00.xpr",
            "tag_ch.mot", "tag_hc.mot", "helena_cameras.bin",
        ):
            (christie_dir / name).write_bytes(b"ok")
        (self.root / "private" / "launcher.json").write_text(
            json.dumps({"doa3_source": str(doa3)}) + "\n", encoding="utf-8"
        )

        call = Mock(return_value=0)
        with patch("build_game.discover_discs", side_effect=AssertionError("should not need auto-search")), \
                patch("optional_discs.discover_discs", side_effect=AssertionError("should not need auto-search")), \
                patch("optional_discs._christie_current", return_value=True):
            result, _output = self.run_main(["--update"], call)
        self.assertEqual(result, 0)
        commands = [c.args[0][1:] for c in call.call_args_list]
        self.assertIn([str(self.root / "tools/import_soundtrack.py"), "--soundtrack-only", str(doa3.resolve())], commands)
        self.assertIn([
            str(self.root / "tools/import_doa3_costumes.py"),
            "--doa3", str(doa3.resolve()),
            "--disc", str(self.root / "private/play-disc"),
            "--out", str(self.root / "mods"),
        ], commands)
        self.assertFalse(any("import_christie.py" in " ".join(cmd) for cmd in commands))

    def test_update_preserves_hit_voices_unless_doa4_explicit(self):
        from test_optional_discs import make_doa4_iso
        doa4 = self.root / "doa4.iso"
        make_doa4_iso(doa4)
        for album in ("doa1u", "doa2u-movies", "doa4"):
            (self.root / "jukebox" / album).mkdir(exist_ok=True)
            (self.root / "jukebox" / album / "tracks.txt").write_text("#title\tsynthetic\n")
        settings_path = self.root / "private" / "launcher.json"
        settings_path.write_text(
            json.dumps({"hitVoices": False, "doa4_source": str(doa4)}) + "\n",
            encoding="utf-8",
        )

        # Bare --update repairs missing DOA4 voice files without overriding hitVoices=False.
        call = Mock(return_value=0)
        result, _output = self.run_main(["--update"], call)
        self.assertEqual(result, 0)
        commands = [c.args[0][1:] for c in call.call_args_list]
        self.assertIn([str(self.root / "tools/import_doa4_voices.py"), str(doa4.resolve())], commands)
        settings = json.loads(settings_path.read_text(encoding="utf-8"))
        self.assertFalse(settings["hitVoices"])

        # Explicit --doa4 during --update still enables hitVoices after a voice import.
        receipt = self.root / "private" / "doa4-voice-all" / ".import-complete"
        if receipt.exists():
            receipt.unlink()
        call2 = Mock(return_value=0)
        result2, _output2 = self.run_main(["--update", "--doa4", str(doa4)], call2)
        self.assertEqual(result2, 0)
        commands2 = [c.args[0][1:] for c in call2.call_args_list]
        self.assertIn([str(self.root / "tools/import_doa4_voices.py"), str(doa4.resolve())], commands2)
        settings2 = json.loads(settings_path.read_text(encoding="utf-8"))
        self.assertTrue(settings2["hitVoices"])

    def test_update_skips_remembered_usa_doa3_when_only_christie_missing_and_allows_jp_later(self):
        import optional_discs
        from test_optional_discs import fake_doa3_costume_import, make_doa3_iso

        doa3_usa = self.root / "doa3_usa.iso"
        doa3_jp = self.root / "doa3_jp.iso"
        make_doa3_iso(doa3_usa)
        make_doa3_iso(doa3_jp)
        for album in ("doa1u", "doa2u-movies", "doa3"):
            (self.root / "jukebox" / album).mkdir(exist_ok=True)
            (self.root / "jukebox" / album / "tracks.txt").write_text("#title\tsynthetic\n")
        (self.root / "tools").mkdir(exist_ok=True)
        (self.root / "tools" / "import_christie.py").write_text("# stub\n")
        (self.root / "tools" / "import_doa3_costumes.py").write_text("# stub\n")
        (self.root / "private" / "play-disc" / "DOA2.xbe").write_bytes(b"XBEH")
        fake_doa3_costume_import(["--out", str(self.root / "mods")])
        (self.root / "private" / "launcher.json").write_text(
            json.dumps({"doa3_source": str(doa3_usa)}) + "\n", encoding="utf-8"
        )

        eligible = {doa3_jp.resolve()}
        with patch.object(optional_discs, "_doa3_supports_christie", side_effect=lambda p: Path(p).resolve() in eligible):
            # 1. With OST + costumes present and only Christie missing, --update skips remembered USA 3.0 without scanning.
            call = Mock(return_value=0)
            with patch("build_game.discover_discs", side_effect=AssertionError("should not scan for remembered USA disc")):
                result, output = self.run_main(["--update"], call)
            self.assertEqual(result, 0)
            commands = [c.args[0][1:] for c in call.call_args_list]
            self.assertFalse(any("import_christie.py" in " ".join(cmd) for cmd in commands))
            self.assertNotIn("Skipping playable Christie", output)

            # 2. If DOA3 costumes need an upgrade too, --update still uses remembered USA 3.0 for costumes and skips Christie cleanly.
            receipt = self.root / "mods" / optional_discs.DOA3_COSTUMES_RECEIPT
            receipt.write_text(json.dumps({"layout": 1}) + "\n", encoding="utf-8")
            call2 = Mock(side_effect=lambda cmd: fake_doa3_costume_import(cmd) if cmd[1].endswith("import_doa3_costumes.py") else 0)
            result2, output2 = self.run_main(["--update"], call2)
            self.assertEqual(result2, 0)
            commands2 = [c.args[0][1:] for c in call2.call_args_list]
            self.assertFalse(any("import_christie.py" in " ".join(cmd) for cmd in commands2))
            self.assertTrue(any("import_doa3_costumes.py" in " ".join(cmd) for cmd in commands2))
            self.assertIn("Skipping playable Christie", output2)
            self.assertIn("Japan (3.1) or Europe (3.2)", output2)

            # 3. Supplying a Japan/Europe DOA3 disc later imports Christie and upgrades remembered doa3_source.
            call3 = Mock(return_value=0)
            result3, _output3 = self.run_main(["--update", "--doa3", str(doa3_jp)], call3)
            self.assertEqual(result3, 0)
            commands3 = [c.args[0][1:] for c in call3.call_args_list]
            self.assertIn([
                str(self.root / "tools/import_christie.py"),
                str(doa3_jp.resolve()),
                "--disc", str(self.root / "private/play-disc"),
            ], commands3)
            saved = json.loads((self.root / "private" / "launcher.json").read_text(encoding="utf-8"))
            self.assertEqual(saved["doa3_source"], str(doa3_jp.resolve()))

            # 4. Legacy partial DOA3 install without doa3_source only auto-selects Christie-capable DOA3 discs when only Christie is missing.
            (self.root / "private" / "launcher.json").write_text("{}\n", encoding="utf-8")
            call4 = Mock(return_value=0)
            with patch("build_game.discover_discs", return_value={"doa3": doa3_usa.resolve()}) as disc_search:
                result4, _output4 = self.run_main(["--update"], call4)
            self.assertEqual(result4, 0)
            disc_search.assert_called_once()
            self.assertTrue(disc_search.call_args.kwargs.get("doa3_require_christie"))
            commands4 = [c.args[0][1:] for c in call4.call_args_list]
            self.assertFalse(any("import_christie.py" in " ".join(cmd) for cmd in commands4))


class Doa1uBuildTests(unittest.TestCase):
    def test_select_xbe_records_doa1u_and_falls_back_beside_doa2u(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            disc = root / "private/imported-disc/disc"
            disc.mkdir(parents=True)
            iso = root / "synthetic.iso"
            iso.write_bytes(b"synthetic image")
            (root / "private/imported-disc/receipt.json").write_text(json.dumps(dict(iso_sha256=sha256(iso))))
            (disc / "DOA2.xbe").write_bytes(b"doa2-game")
            (disc / "Doa1.xbe").write_bytes(b"doa1-game")
            doa2_hash = sha256(disc / "DOA2.xbe")
            doa1_hash = sha256(disc / "Doa1.xbe")
            with patch("build_game.ROOT", root), patch("build_game.XBE_SHA256", doa2_hash), \
                    patch("build_game.DOA1U_XBE_SHA256S", frozenset({doa1_hash})), \
                    patch("build_game.extract"):
                import_disc(iso)
                target = json.loads((root / "private/target.json").read_text())
                self.assertEqual(target["xbe_path"], "private/imported-disc/disc/DOA2.xbe")
                self.assertEqual(target["doa1u_xbe_path"], "private/imported-disc/disc/Doa1.xbe")
                self.assertEqual(target["doa1u_xbe_sha256"], doa1_hash)
                self.assertEqual(selected_xbe("doa1u"), (disc / "Doa1.xbe").resolve())
                # Older target.json without doa1u_xbe_path discovers Doa1.xbe beside DOA2.xbe.
                del target["doa1u_xbe_path"]
                del target["doa1u_xbe_sha256"]
                (root / "private/target.json").write_text(json.dumps(target))
                self.assertEqual(selected_xbe("doa1u"), (disc / "Doa1.xbe").resolve())
                self.assertEqual(json.loads((root / "private/target.json").read_text()), target)

    def test_runner_path_names_doa1u_runners(self):
        root = Path("/checkout")
        expected = ("build/recomp-program-mingw/recomp_doa1u_runner.exe" if os.name == "nt"
                    else "build/recomp-program/recomp_doa1u_runner")
        self.assertEqual(runner_path(root, game="doa1u"), root / expected)
        vulkan = ("build/recomp-program-mingw/recomp_doa1u_runner_vulkan.exe" if os.name == "nt"
                  else "build/recomp-program/recomp_doa1u_runner")
        self.assertEqual(runner_path(root, vulkan=True, game="doa1u"), root / vulkan)

    def test_main_passes_title_selection_flags_to_build(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            with patch("build_game.ROOT", root), patch("build_game.build") as run_build, \
                    patch("build_game.subprocess.call", return_value=0):
                for argv, expected_doa2u, expected_doa1u, built, skipped in (
                        ([], True, True, {"doa2u", "doa1u"}, False),
                        ([], True, True, {"doa2u"}, True),
                        (["--doa2u-only"], True, False, {"doa2u"}, False),
                        (["--doa1u-only"], False, True, {"doa1u"}, False)):
                    run_build.reset_mock()
                    run_build.return_value = built
                    output = io.StringIO()
                    with patch("build_game.sys.argv", ["build_game.py", *argv]), contextlib.redirect_stdout(output):
                        self.assertEqual(main(), 0)
                    # The launchers look for this line in the log.
                    self.assertEqual(output.getvalue().endswith("Built without DOA1 Ultimate\n"), skipped)
                    self.assertEqual(run_build.call_args.kwargs["doa2u"], expected_doa2u)
                    self.assertEqual(run_build.call_args.kwargs["doa1u"], expected_doa1u)

    def test_main_skips_costumes_when_added_costumes_is_off(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "private").mkdir()
            names = ("update_soundtrack", "update_booster_costumes", "update_doa1u_costumes", "update_costume_packs")
            for added in (True, False):
                (root / "private/launcher.json").write_text(json.dumps({"addedCostumes": added}))
                ran = []
                with contextlib.ExitStack() as patches:
                    patches.enter_context(patch("build_game.ROOT", root))
                    patches.enter_context(patch("build_game.build", return_value={"doa2u", "doa1u"}))
                    patches.enter_context(patch("build_game.sys.argv", ["build_game.py"]))
                    for name in names:
                        patches.enter_context(patch(f"build_game.{name}", side_effect=lambda name=name: ran.append(name)))
                    self.assertEqual(main(), 0)
                self.assertEqual(ran, list(names) if added else ["update_soundtrack"])

    def test_select_xbe_clears_stale_doa1u_when_disc_lacks_doa1(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            disc = root / "private/imported-disc/disc"
            disc.mkdir(parents=True)
            (disc / "DOA2.xbe").write_bytes(b"doa2-only")
            doa2_hash = sha256(disc / "DOA2.xbe")
            (root / "private/target.json").write_text(json.dumps(dict(
                xbe_path="private/imported-disc/disc/DOA2.xbe",
                xbe_sha256=doa2_hash,
                doa1u_xbe_path="private/imported-disc/disc/Doa1.xbe",
                doa1u_xbe_sha256="stale",
            )))
            with patch("build_game.ROOT", root), patch("build_game.XBE_SHA256", doa2_hash):
                select_xbe(disc)
            target = json.loads((root / "private/target.json").read_text())
            self.assertNotIn("doa1u_xbe_path", target)
            self.assertNotIn("doa1u_xbe_sha256", target)


if __name__ == "__main__":
    unittest.main()
