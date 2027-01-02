# SPDX-License-Identifier: GPL-3.0-or-later
import ast
import hashlib
import io
import os
import re
import shutil
import subprocess
import tempfile
import time
import unittest
import zipfile
from pathlib import Path
from unittest import mock

import package_test
from package_test import PLATFORM_FILES, git, lifter_shipped, shipped


class ReleaseSelectionTest(unittest.TestCase):
    def test_windows_release_needs_the_launcher_icon(self):
        # Without it the ZIP's exes lose their icon, and updating replaces the installed ones.
        with mock.patch.object(package_test, "ICON", Path("missing.ico")), \
                mock.patch("sys.argv", ["package_test.py", "0.0-test"]):
            with self.assertRaisesRegex(SystemExit, "without their icon"):
                package_test.main()

    def test_macos_and_linux_releases_need_the_launcher_png(self):
        for platform in ("macos", "linux"):
            with self.subTest(platform), mock.patch.object(package_test, "ICON_PNG", Path("missing.png")),                     mock.patch("sys.argv", ["package_test.py", "0.0-test", "--platform", platform]):
                with self.assertRaisesRegex(SystemExit, "missing.png: the release launchers would ship without their icon"):
                    package_test.main()

    def test_platform_lists_name_tracked_files(self):
        # A renamed backend would otherwise ship to every platform.
        tracked = set(git("ls-files").decode().splitlines())
        for platform, files in PLATFORM_FILES.items():
            self.assertEqual(files - tracked, set(), platform)

    def test_shipped_tools_ship_the_tools_they_import(self):
        # import_soundtrack.py needs xbe_info.py; a dropped module fails only on a player's build.
        tools = {path for path in git("ls-files", "tools").decode().splitlines()
                 if path.endswith(".py") and path.count("/") == 1}
        for platform in PLATFORM_FILES:
            for path in sorted(p for p in tools if shipped(p, platform)):
                for node in ast.walk(ast.parse((package_test.ROOT / path).read_text(encoding="utf-8"))):
                    names = [a.name for a in node.names] if isinstance(node, ast.Import) else                         [node.module] if isinstance(node, ast.ImportFrom) and node.module and not node.level else []
                    for name in names:
                        module = f"tools/{name.split('.')[0]}.py"
                        if module in tools:
                            self.assertTrue(shipped(module, platform), f"{platform}: {path} imports {module}")

    def test_each_platform_ships_its_own_backends(self):
        self.assertTrue(shipped("recomp-runtime/d3d_presenter_d3d11.cpp", "windows"))
        self.assertFalse(shipped("recomp-runtime/d3d_presenter_d3d11.cpp", "linux"))
        self.assertFalse(shipped("recomp-runtime/d3d_screenshot_d3d11.h", "linux"))
        self.assertFalse(shipped("recomp-runtime/d3d_presenter_window_test.cpp", "macos"))
        self.assertFalse(shipped("recomp-runtime/overlay_d3d11.cpp", "macos"))
        # Windows builds the SDL_GPU presenter as its Vulkan renderer.
        for name in ("d3d_presenter_sdl_gpu.cpp", "d3d_presenter_inline.cpp", "d3d_shader_compiler.cpp",
                     "d3d_shader_compiler.h", "overlay_sdl_gpu.cpp"):
            self.assertTrue(shipped(f"recomp-runtime/{name}", "windows"), name)
        self.assertFalse(shipped("build_game.sh", "windows"))
        self.assertTrue(shipped("docs/building.md", "macos"))
        self.assertFalse(shipped("tools/launcher_sdl.cpp", "macos"))
        # The Linux launcher's builder stays in the repository; the Linux ZIP carries its output instead.
        self.assertFalse(shipped("tools/build_linux_launcher.sh", "linux"))
        self.assertTrue(shipped("build_steamdeck.sh", "linux"))
        self.assertFalse(shipped("build_steamdeck.sh", "windows"))
        self.assertTrue(shipped("tools/launcher-background.jpg", "windows"))
        self.assertTrue(shipped("tools/launcher-background.jpg", "macos"))
        self.assertFalse(shipped("tools/launcher-background.jpg", "linux"))
        self.assertTrue(shipped("recomp-runtime/kernel_file.c", "linux"))
        # build_game.py --disassemble reads it.
        self.assertTrue(shipped("tools/doa2u/seed_functions.json", "windows"))
        doa1u_files = sorted(git("ls-files", "tools/doa1u").decode().splitlines())
        self.assertIn("tools/doa1u/seed_functions.json", doa1u_files)
        self.assertTrue(any(p.startswith("tools/doa1u/functions/") for p in doa1u_files))
        runtime_doa1u = (
            "recomp-runtime/doa1u_manual.c",
            "recomp-runtime/doa1u_runner.cpp",
            "recomp-runtime/doa1u_sdk_config.c",
            "recomp-runtime/doa1u_sdk_config.h",
            "recomp-runtime/xdk5849_config.c",
            "recomp-runtime/xdk5849_config.h",
        )
        for platform in PLATFORM_FILES:
            for path in (*doa1u_files, *runtime_doa1u):
                self.assertTrue(shipped(path, platform), (path, platform))

    def test_prebuilt_launcher_entry_is_executable(self):
        info = package_test.executable("DOA2U-1/tools/artifacts/launcher-linux-x86_64")
        self.assertEqual((info.external_attr >> 16) & 0o777, 0o755)

    def test_every_release_ships_the_playstation_glyphs(self):
        # The game menus and every launcher draw these; a dropped PNG loses the prompts.
        names = ["LICENSE.txt"] + [f"playstation_button_color_{button}.png"
                                   for button in ("cross", "circle", "square", "triangle")] +             [f"playstation_trigger_{trigger}.png" for trigger in ("l1", "l2", "r1", "r2")]
        tracked = git("ls-files", "assets/glyphs/playstation").decode().splitlines()
        for name in names:
            path = f"assets/glyphs/playstation/{name}"
            self.assertIn(path, tracked)
            for platform in PLATFORM_FILES:
                self.assertTrue(shipped(path, platform), (path, platform))

    def test_developer_notes_stay_out(self):
        for path in ("AGENTS.md", "CONTEXT.md", "README.md", "CONTRIBUTING.md", "SECURITY.md",
                     ".github/PULL_REQUEST_TEMPLATE.md", "docs/bring-up.md", "tools/test_run_game.py",
                     "tools/matchmaker_tv.py", "tools/decomp_audit.py",
                     "tools/run_acceptance.py", "tools/test_run_acceptance.py"):
            self.assertFalse(shipped(path, "windows"), path)
        # The launchers run support_tools.py, which reads desync dumps through desync_diff.py.
        for path in ("tools/support_tools.py", "tools/desync_diff.py"):
            for platform in PLATFORM_FILES:
                self.assertTrue(shipped(path, platform), (path, platform))
        # Texture dumps are extracted game art and replacement packs are the player's.
        self.assertFalse(shipped("textures/dumps/title.png", "windows"))
        self.assertFalse(shipped("textures/replacement/title.png", "linux"))
        self.assertTrue(lifter_shipped("tools/recomp/__main__.py"))
        self.assertTrue(lifter_shipped("LICENSES/LGPL-2.1.txt"))
        self.assertTrue(lifter_shipped("templates/runtime/recomp_types.h"))
        self.assertFalse(lifter_shipped("tools/recomp/test_lifter_fpu.py"))
        self.assertFalse(lifter_shipped("README.md"))
        self.assertFalse(lifter_shipped("src/kernel/kernel.c"))

    def test_netplay_trees_match_the_runtime_build(self):
        # The runner's fallback for a checkout must hash the trees a release's NETPLAY names.
        cmake = (package_test.ROOT / "recomp-runtime/netplay_build.cmake").read_text(encoding="utf-8")
        found = re.search(r"git rev-parse((?: HEAD:\S+)+)", cmake)
        self.assertIsNotNone(found)
        self.assertEqual(tuple(arg.removeprefix("HEAD:") for arg in found.group(1).split()),
                         package_test.NETPLAY_TREES)

    def test_netplay_build_step_tracks_dirty_and_untracked_and_skips_clean_rebuilds(self):
        cmake = shutil.which("cmake")
        if not cmake:
            self.skipTest("cmake not on PATH")
        script = (package_test.ROOT / "recomp-runtime/netplay_build.cmake").resolve()
        manifest_sha = "1" * 64
        xbe_sha = "2" * 64
        extra_cmake = []
        ninja = shutil.which("ninja")
        if ninja:
            extra_cmake += ["-G", "Ninja", f"-DCMAKE_MAKE_PROGRAM={ninja}"]
        cc = shutil.which("clang") or shutil.which("gcc") or shutil.which("cc")
        if cc:
            extra_cmake += [f"-DCMAKE_C_COMPILER={cc}"]

        def make_harness(repo: Path, build_dir: Path) -> Path:
            (repo / "probe_src").mkdir(exist_ok=True)
            (repo / "probe_src/main.c").write_text(
                '#include <stdio.h>\n'
                'extern const char recomp_netplay_build[];\n'
                'int main(void) { puts(recomp_netplay_build); return 0; }\n',
                encoding="utf-8",
            )
            (repo / "probe_src/CMakeLists.txt").write_text(
                'cmake_minimum_required(VERSION 3.20)\n'
                'project(netplay_probe C)\n'
                f'include("{script.as_posix()}")\n'
                'set(_out "${CMAKE_CURRENT_BINARY_DIR}/recomp_netplay_build.c")\n'
                'recomp_add_netplay_build(\n'
                '    TARGET probe_netplay_build\n'
                '    OUTPUT_FILE "${_out}"\n'
                f'    REPO_ROOT "{repo.as_posix()}"\n'
                '    VERSION ""\n'
                f'    MANIFEST_SHA256 "{manifest_sha}"\n'
                f'    XBE_SHA256 "{xbe_sha}"\n'
                ')\n'
                'add_executable(probe main.c "${_out}")\n'
                'add_dependencies(probe probe_netplay_build)\n'
                'set_target_properties(probe PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"\n'
                '    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_CURRENT_BINARY_DIR}")\n',
                encoding="utf-8",
            )
            subprocess.run(
                [cmake, "-S", str(repo / "probe_src"), "-B", str(build_dir), *extra_cmake],
                check=True, capture_output=True, text=True,
            )
            return build_dir / ("probe.exe" if os.name == "nt" else "probe")

        def run_build(build_dir: Path) -> subprocess.CompletedProcess:
            return subprocess.run(
                [cmake, "--build", str(build_dir), "--config", "Debug"],
                check=True, capture_output=True, text=True,
            )

        def read_digest(exe: Path) -> str:
            return subprocess.check_output([str(exe)], text=True).strip()

        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp) / "repo"
            for rel in ("recomp-runtime/a.c", "xbe/b.c", "tools/xboxrecomp/c.py"):
                p = repo / rel
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_text(f"// {rel}\n", encoding="utf-8")
            git_env = {**os.environ, "GIT_AUTHOR_NAME": "Test", "GIT_AUTHOR_EMAIL": "t@example.com",
                       "GIT_COMMITTER_NAME": "Test", "GIT_COMMITTER_EMAIL": "t@example.com"}
            # The lifter is a checkout of its own, as the submodule is.
            for command in (["init", "-q"], ["add", "."], ["commit", "-q", "-m", "lifter"]):
                subprocess.run(["git", *command], cwd=repo / "tools/xboxrecomp", check=True, env=git_env)
            subprocess.run(["git", "init", "-q"], cwd=repo, check=True, env=git_env)
            subprocess.run(["git", "add", "recomp-runtime", "xbe", "tools"], cwd=repo, check=True, env=git_env,
                           capture_output=True)
            subprocess.run(["git", "commit", "-q", "-m", "init"], cwd=repo, check=True, env=git_env)
            trees = subprocess.check_output(
                ["git", "rev-parse", *(f"HEAD:{t}" for t in package_test.NETPLAY_TREES)],
                cwd=repo, text=True,
            ).split()
            expected_clean = hashlib.sha256(
                f"{' '.join(trees)}\n{manifest_sha}\n{xbe_sha}\n".encode()
            ).hexdigest()

            build_dir = Path(tmp) / "build"
            exe = make_harness(repo, build_dir)
            r1 = run_build(build_dir)
            self.assertEqual(read_digest(exe), expected_clean)
            self.assertNotIn("uncommitted or untracked", r1.stdout + r1.stderr)

            # An unchanged tree must not rebuild or relink the executable.
            time.sleep(0.05)
            mtime_clean = exe.stat().st_mtime_ns
            run_build(build_dir)
            self.assertEqual(exe.stat().st_mtime_ns, mtime_clean)

            # Uncommitted edit to a tracked file changes the digest at build time and warns.
            (repo / "recomp-runtime/a.c").write_text("// modified\n", encoding="utf-8")
            r_dirty = run_build(build_dir)
            dirty_digest = read_digest(exe)
            self.assertNotEqual(dirty_digest, expected_clean)
            self.assertIn("uncommitted or untracked", r_dirty.stdout + r_dirty.stderr)

            # An unchanged dirty tree also does not rebuild.
            time.sleep(0.05)
            mtime_dirty = exe.stat().st_mtime_ns
            run_build(build_dir)
            self.assertEqual(exe.stat().st_mtime_ns, mtime_dirty)

            # Revert tracked edit, add an untracked file under xbe/: changes digest and warns.
            (repo / "recomp-runtime/a.c").write_text("// recomp-runtime/a.c\n", encoding="utf-8")
            (repo / "xbe/untracked.c").write_text("// new\n", encoding="utf-8")
            r_untracked = run_build(build_dir)
            untracked_digest = read_digest(exe)
            self.assertNotEqual(untracked_digest, expected_clean)
            self.assertNotEqual(untracked_digest, dirty_digest)
            self.assertIn("uncommitted or untracked", r_untracked.stdout + r_untracked.stderr)

            # Removing the untracked file restores the exact clean digest with no warning.
            (repo / "xbe/untracked.c").unlink()
            r_back = run_build(build_dir)
            self.assertEqual(read_digest(exe), expected_clean)
            self.assertNotIn("uncommitted or untracked", r_back.stdout + r_back.stderr)

            # So does an edit to the lifter, until it is taken back.
            (repo / "tools/xboxrecomp/c.py").write_text("# edited\n", encoding="utf-8")
            r_lifter = run_build(build_dir)
            self.assertNotIn(read_digest(exe), (expected_clean, dirty_digest, untracked_digest))
            self.assertIn("uncommitted or untracked", r_lifter.stdout + r_lifter.stderr)
            (repo / "tools/xboxrecomp/c.py").write_text("// tools/xboxrecomp/c.py\n", encoding="utf-8")
            run_build(build_dir)
            self.assertEqual(read_digest(exe), expected_clean)

            # The digest follows what the files hold, not how Git is set up or what is staged.
            (repo / "xbe/n\u00e9w.c").write_text("// new\n", encoding="utf-8")
            subprocess.run(["git", "config", "diff.external", "true"], cwd=repo, check=True)
            r_named = run_build(build_dir)
            named_digest = read_digest(exe)
            self.assertNotIn(named_digest, (expected_clean, untracked_digest))
            self.assertIn("uncommitted or untracked", r_named.stdout + r_named.stderr)
            subprocess.run(["git", "add", "xbe"], cwd=repo, check=True)
            subprocess.run(["git", "config", "core.abbrev", "12"], cwd=repo, check=True)
            run_build(build_dir)
            self.assertEqual(read_digest(exe), named_digest)
            (repo / "recomp-runtime/a.c").write_text("// modified\n", encoding="utf-8")
            run_build(build_dir)
            self.assertNotIn(read_digest(exe), (expected_clean, named_digest, dirty_digest))
            (repo / "recomp-runtime/a.c").write_text("// recomp-runtime/a.c\n", encoding="utf-8")
            subprocess.run(["git", "rm", "-q", "-f", "--cached", "xbe/n\u00e9w.c"], cwd=repo, check=True)
            (repo / "xbe/n\u00e9w.c").unlink()
            run_build(build_dir)
            self.assertEqual(read_digest(exe), expected_clean)

            # An open merge conflict elsewhere, or the lock of a stopped build, does not stop this one.
            blob = subprocess.check_output(["git", "rev-parse", "HEAD:xbe/b.c"], cwd=repo, text=True).strip()
            subprocess.run(["git", "update-index", "--index-info"], cwd=repo, check=True,
                           input="".join(f"100644 {blob} {stage}\tnotes.txt\n" for stage in (1, 2, 3)).encode())
            (build_dir / "recomp_netplay_build.c.git/index.lock").write_bytes(b"")
            run_build(build_dir)
            self.assertEqual(read_digest(exe), expected_clean)
            # The build leaves the checkout's own index and objects alone.
            self.assertEqual(len(subprocess.check_output(["git", "ls-files", "-u"], cwd=repo, text=True).splitlines()), 3)
            self.assertEqual(subprocess.check_output(["git", "status", "--porcelain", "--", "recomp-runtime", "xbe"],
                                                     cwd=repo, text=True), "")

            # A copy of the source inside a checkout must not take that checkout's version.
            copy = repo / "copy"
            shutil.copytree(repo / "recomp-runtime", copy / "recomp-runtime")
            refused = subprocess.run(
                [cmake, f"-DREPO_ROOT={copy.as_posix()}", "-DNETPLAY_VERSION=", f"-DMANIFEST_SHA256={manifest_sha}",
                 f"-DXBE_SHA256={xbe_sha}", f"-DOUTPUT_FILE={(Path(tmp) / 'copy.c').as_posix()}", "-P", str(script)],
                capture_output=True, text=True)
            self.assertNotEqual(refused.returncode, 0)
            self.assertIn("Netplay needs a NETPLAY file", refused.stderr)

            # Release ZIP layout: NETPLAY file and no .git directory works cleanly.
            rel_dir = Path(tmp) / "release"
            rel_dir.mkdir()
            (rel_dir / "NETPLAY").write_text(" ".join(trees) + "\n", encoding="utf-8")
            rel_build = Path(tmp) / "rel-build"
            rel_exe = make_harness(rel_dir, rel_build)
            r_rel = run_build(rel_build)
            self.assertEqual(read_digest(rel_exe), expected_clean)
            self.assertNotIn("uncommitted or untracked", r_rel.stdout + r_rel.stderr)

    def test_release_carries_version_and_netplay_trees(self):
        data = io.BytesIO()
        with zipfile.ZipFile(data, "w") as package:
            package_test.write_identity(package, "DOA2U-0.0-test", "0.0-test")
        with zipfile.ZipFile(data) as package:
            self.assertEqual(package.read("DOA2U-0.0-test/VERSION"), b"0.0-test")
            trees = package.read("DOA2U-0.0-test/NETPLAY").decode()
        expected = [git("rev-parse", f"HEAD:{tree}").decode().strip() for tree in package_test.NETPLAY_TREES]
        self.assertEqual(trees, " ".join(expected))

    def test_dotnet_file_version_parsing(self):
        self.assertEqual(package_test._file_version(None), "0.0.0.0")
        self.assertEqual(package_test._file_version("0.6.0"), "0.6.0.0")
        self.assertEqual(package_test._file_version("v0.6.1-rc2"), "0.6.1.0")
        self.assertEqual(package_test._file_version("1.2.3.4"), "1.2.3.4")
        self.assertEqual(package_test._file_version("dev"), "0.0.0.0")

    def test_build_launchers_requires_dotnet_on_path(self):
        with mock.patch("package_test.shutil.which", return_value=None):
            with self.assertRaisesRegex(SystemExit, "dotnet"):
                package_test.build_launchers(Path("unused"))


if __name__ == "__main__":
    unittest.main()
