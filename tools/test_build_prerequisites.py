# SPDX-License-Identifier: GPL-3.0-or-later
"""Compiler download checks without network access."""
# Adapted from committed DOAXBV tools/test_build_prerequisites.py at 5761e89.
import hashlib
import http.server
import io
import os
from pathlib import Path
import re
import shutil
import ssl
import subprocess
import tempfile
import threading
import time
import unittest
from unittest import mock
import urllib.error
import zipfile

import build_prerequisites as prerequisites


class PrerequisiteTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.download = self.enterContext(mock.patch.object(
            prerequisites.urllib.request, "urlopen", side_effect=AssertionError("Unexpected download")))
        self.enterContext(mock.patch("builtins.print"))
        # Absolute, as find_on_path only searches absolute PATH entries.
        self.system_tools = str(self.root / "system-tools")
        self.enterContext(mock.patch.dict(os.environ, PATH=self.system_tools))

    def llvm_mingw_zip(self):
        data = io.BytesIO()
        with zipfile.ZipFile(data, "w") as archive:
            archive.writestr("llvm-mingw-test-ucrt-x86_64/bin/clang.exe", b"clang")
        return data.getvalue()

    def test_download_installs_verified_toolchain_once_and_leads_path(self):
        payload = self.llvm_mingw_zip()
        self.download.side_effect = lambda *args, **kwargs: io.BytesIO(payload)
        with mock.patch.object(prerequisites, "LLVM_MINGW_SHA256", hashlib.sha256(payload).hexdigest()):
            clang = prerequisites.llvm_mingw(self.root)
            self.assertEqual(prerequisites.llvm_mingw(self.root), clang)
        self.assertEqual(clang.read_bytes(), b"clang")
        self.assertEqual(list((self.root / "private").iterdir()), [])
        self.download.assert_called_once_with(prerequisites.LLVM_MINGW_URL, timeout=60)
        self.assertEqual(os.environ["PATH"], os.pathsep.join([str(clang.parent), self.system_tools]))

    def test_path_toolchain_with_make_is_used_without_download(self):
        bin_dir = self.root / "winget/bin"
        bin_dir.mkdir(parents=True)
        (bin_dir / "clang.exe").write_bytes(b"clang")
        self.enterContext(mock.patch.object(prerequisites.sys, "platform", "win32"))
        self.enterContext(mock.patch.object(prerequisites.shutil, "which", return_value=str(bin_dir / "clang.exe")))
        # Plain LLVM without mingw32-make is not llvm-mingw, so it falls through to the pinned download.
        self.download.side_effect = urllib.error.URLError("offline")
        with self.assertRaisesRegex(ValueError, "Could not download"):
            prerequisites.llvm_mingw(self.root)
        (bin_dir / "mingw32-make.exe").write_bytes(b"make")
        self.assertEqual(prerequisites.llvm_mingw(self.root), bin_dir / "clang.exe")
        self.assertEqual(os.environ["PATH"].split(os.pathsep)[0], str(bin_dir))

    def test_failed_download_or_hash_installs_nothing(self):
        payload = self.llvm_mingw_zip()
        for failure, message in ((urllib.error.URLError("offline"), "Could not download"),
                                 (urllib.error.URLError(ssl.SSLCertVerificationError()), "HTTPS scanning.*clang.exe"),
                                 (None, "SHA-256")):
            with self.subTest(message=message):
                self.download.side_effect = failure or (lambda *args, **kwargs: io.BytesIO(payload))
                with self.assertRaisesRegex(ValueError, message):
                    prerequisites.llvm_mingw(self.root)
                self.assertFalse((self.root / "tools/llvm-mingw").exists())
                self.assertEqual(list((self.root / "private").iterdir()), [])

    def extract_xiso_zip(self):
        data = io.BytesIO()
        with zipfile.ZipFile(data, "w") as archive:
            archive.writestr("LICENSE.TXT", b"license")
            archive.writestr("extract-xiso", b"tool")
        return data.getvalue()

    def test_extract_xiso_is_fetched_once_on_linux_without_one_on_path(self):
        payload = self.extract_xiso_zip()
        self.download.side_effect = lambda *args, **kwargs: io.BytesIO(payload)
        with mock.patch.object(prerequisites, "runs_upstream_linux_binary", return_value=True), \
                mock.patch.object(prerequisites.shutil, "which", return_value=None), \
                mock.patch.object(prerequisites, "EXTRACT_XISO_SHA256", hashlib.sha256(payload).hexdigest()):
            tool = prerequisites.extract_xiso(self.root)
            self.assertEqual(prerequisites.extract_xiso(self.root), tool)
            self.assertEqual(tool, self.root / f"private/extract-xiso-{prerequisites.EXTRACT_XISO_SHA256[:12]}")
        self.assertEqual(tool.read_bytes(), b"tool")
        self.assertEqual([p.name for p in (self.root / "private").iterdir()], [tool.name])
        self.download.assert_called_once_with(prerequisites.EXTRACT_XISO_URL, timeout=60)

    def test_extract_xiso_defers_to_path_and_other_hosts(self):
        for on_linux, on_path in ((True, "/usr/bin/extract-xiso"), (False, None)):
            with self.subTest(on_linux=on_linux), \
                    mock.patch.object(prerequisites, "runs_upstream_linux_binary", return_value=on_linux), \
                    mock.patch.object(prerequisites.shutil, "which", return_value=on_path):
                self.assertEqual(prerequisites.extract_xiso(self.root), "extract-xiso")
        self.assertFalse((self.root / "private").exists())

    def test_upstream_binary_needs_x86_64_glibc_2_34(self):
        for machine, libc, expected in (("x86_64", ("glibc", "2.39"), True), ("x86_64", ("glibc", "2.31"), False),
                                        ("x86_64", ("", ""), False), ("aarch64", ("glibc", "2.39"), False)):
            with self.subTest(machine=machine, libc=libc), \
                    mock.patch.object(prerequisites.sys, "platform", "linux"), \
                    mock.patch.object(prerequisites.platform, "machine", return_value=machine), \
                    mock.patch.object(prerequisites.platform, "libc_ver", return_value=libc):
                self.assertEqual(prerequisites.runs_upstream_linux_binary(), expected)

    def test_extract_xiso_hash_mismatch_installs_nothing(self):
        self.download.side_effect = lambda *args, **kwargs: io.BytesIO(self.extract_xiso_zip())
        with mock.patch.object(prerequisites, "runs_upstream_linux_binary", return_value=True), \
                mock.patch.object(prerequisites.shutil, "which", return_value=None):
            with self.assertRaisesRegex(ValueError, "SHA-256"):
                prerequisites.extract_xiso(self.root)
        self.assertEqual(list((self.root / "private").iterdir()), [])

    def ffmpeg_zip(self):
        data = io.BytesIO()
        with zipfile.ZipFile(data, "w") as archive:
            archive.writestr("ffmpeg-test/bin/ffmpeg.exe", b"ffmpeg")
            archive.writestr("ffmpeg-test/LICENSE", b"license")
        return data.getvalue()

    def test_ffmpeg_is_never_the_bare_name_that_a_working_directory_could_supply(self):
        with mock.patch.object(prerequisites.sys, "platform", "linux"), \
                mock.patch.object(prerequisites.shutil, "which", return_value=None):
            self.assertIsNone(prerequisites.find_ffmpeg(self.root))
            with self.assertRaisesRegex(FileNotFoundError, "tools/ffmpeg.*PATH"):
                prerequisites.ffmpeg(self.root)

    def test_ffmpeg_from_the_working_directory_is_refused(self):
        # shutil.which prepends the working directory on Windows unless NoDefaultCurrentDirectoryInExePath
        # is set, so a planted ffmpeg.exe there must not be returned.
        planted = os.path.join(os.getcwd(), "ffmpeg.exe")
        for found in (planted, os.path.join(os.curdir, "ffmpeg.exe")):
            with self.subTest(found=found), \
                    mock.patch.object(prerequisites.shutil, "which", return_value=found):
                self.assertIsNone(prerequisites.find_ffmpeg(self.root))

    def test_ffmpeg_searches_only_absolute_path_entries(self):
        elsewhere = tempfile.gettempdir()
        for entries, expected in ((("system-tools", os.curdir), ""), (("system-tools", elsewhere), elsewhere)):
            with self.subTest(entries=entries), \
                    mock.patch.dict(os.environ, PATH=os.pathsep.join(entries)), \
                    mock.patch.object(prerequisites.shutil, "which", return_value=None) as which:
                prerequisites.find_ffmpeg(self.root)
            which.assert_called_once_with("ffmpeg", path=expected)

    def test_bundled_ffmpeg_comes_before_path(self):
        bundled = self.root / prerequisites.FFMPEG / "ffmpeg.exe"
        bundled.parent.mkdir(parents=True)
        bundled.write_bytes(b"ffmpeg")
        with mock.patch.object(prerequisites.shutil, "which") as which:
            self.assertEqual(prerequisites.find_ffmpeg(self.root), str(bundled))
        which.assert_not_called()

    def test_ffmpeg_partial_folder_is_reported_before_download(self):
        (self.root / prerequisites.FFMPEG).mkdir(parents=True)
        with mock.patch.object(prerequisites.sys, "platform", "win32"):
            with self.assertRaisesRegex(ValueError, "exists but has no ffmpeg.exe"):
                prerequisites.ffmpeg(self.root)
        self.download.assert_not_called()

    def test_ffmpeg_retries_antivirus_lock_and_installs_once(self):
        payload = self.ffmpeg_zip()
        self.download.side_effect = lambda *args, **kwargs: io.BytesIO(payload)
        original = Path.replace
        calls = []
        def replace(path, target):
            calls.append(path)
            if len(calls) < 3: raise PermissionError("antivirus scan")
            return original(path, target)
        with mock.patch.object(prerequisites.sys, "platform", "win32"), \
                mock.patch.object(prerequisites, "FFMPEG_SHA256", hashlib.sha256(payload).hexdigest()), \
                mock.patch.object(Path, "replace", replace), \
                mock.patch.object(prerequisites.time, "sleep") as sleep:
            tool = prerequisites.ffmpeg(self.root)
            self.assertEqual(prerequisites.ffmpeg(self.root), tool)
        self.assertEqual(Path(tool).read_bytes(), b"ffmpeg")
        self.assertEqual(len(calls), 3)
        self.assertEqual(sleep.call_count, 2)
        self.assertEqual(list((self.root / "private").iterdir()), [])

    def ninja_zip(self):
        data = io.BytesIO()
        with zipfile.ZipFile(data, "w") as archive:
            archive.writestr("ninja.exe", b"ninja")
        return data.getvalue()

    def test_ninja_downloads_verified_binary_once(self):
        payload = self.ninja_zip()
        self.download.side_effect = lambda *args, **kwargs: io.BytesIO(payload)
        with mock.patch.object(prerequisites.sys, "platform", "win32"), \
                mock.patch.object(prerequisites.shutil, "which", return_value=None), \
                mock.patch.object(prerequisites, "NINJA_SHA256", hashlib.sha256(payload).hexdigest()):
            tool = prerequisites.ninja(self.root)
            self.assertEqual(prerequisites.ninja(self.root), tool)
        self.assertEqual(tool.read_bytes(), b"ninja")
        self.assertEqual(list((self.root / "private").iterdir()), [])
        self.download.assert_called_once_with(prerequisites.NINJA_URL, timeout=60)

    def test_ninja_uses_path_without_download(self):
        bin_dir = self.root / "path-ninja"
        bin_dir.mkdir(parents=True)
        existing = bin_dir / "ninja.exe"
        existing.write_bytes(b"ninja")
        with mock.patch.object(prerequisites.sys, "platform", "win32"), \
                mock.patch.object(prerequisites.shutil, "which", return_value=str(existing)):
            self.assertEqual(prerequisites.ninja(self.root), existing)
        self.download.assert_not_called()

    def test_prefetch_cmake_downloads_fetches_missing_and_skips_matching(self):
        build_dir = self.root / "build"
        present = build_dir / "present.bin"
        present.parent.mkdir(parents=True)
        present.write_bytes(b"already here")
        present_hash = hashlib.sha256(b"already here").hexdigest()
        missing_bytes = b"fresh download"
        missing_hash = hashlib.sha256(missing_bytes).hexdigest()
        downloads = (
            ("present.bin", "https://example.invalid/present.bin", present_hash),
            ("sub/missing.bin", "https://example.invalid/missing.bin", missing_hash),
        )
        self.download.side_effect = lambda *args, **kwargs: io.BytesIO(missing_bytes)
        with mock.patch.object(prerequisites, "CMAKE_DOWNLOADS", downloads):
            prerequisites.prefetch_cmake_downloads(build_dir, platform_name="win32")
        self.assertEqual((build_dir / "sub/missing.bin").read_bytes(), missing_bytes)
        self.download.assert_called_once_with("https://example.invalid/missing.bin", timeout=60)

    def test_prefetch_cmake_downloads_linux_fetches_sdl3_only_when_system_lacks_it(self):
        build_dir = self.root / "build-linux"
        sdl_bytes, non_win_bytes, common_bytes = b"sdl3-src", b"miniaudio-hdr", b"smaa-src"
        sdl_dl = (("sdl.tar.gz", "https://example.invalid/sdl.tar.gz",
                   hashlib.sha256(sdl_bytes).hexdigest()),)
        non_win_dl = (("_deps/miniaudio/miniaudio.h", "https://example.invalid/miniaudio.h",
                       hashlib.sha256(non_win_bytes).hexdigest()),)
        common_dl = (("common.tar.gz", "https://example.invalid/common.tar.gz",
                      hashlib.sha256(common_bytes).hexdigest()),)
        payloads = {"https://example.invalid/sdl.tar.gz": sdl_bytes,
                    "https://example.invalid/miniaudio.h": non_win_bytes,
                    "https://example.invalid/common.tar.gz": common_bytes}
        self.download.side_effect = lambda url, **kwargs: io.BytesIO(payloads[url])
        with mock.patch.object(prerequisites, "CMAKE_LINUX_SDL3_DOWNLOAD", sdl_dl), \
                mock.patch.object(prerequisites, "CMAKE_NON_WINDOWS_DOWNLOADS", non_win_dl), \
                mock.patch.object(prerequisites, "CMAKE_COMMON_DOWNLOADS", common_dl), \
                mock.patch.object(prerequisites, "_has_system_sdl3", return_value=True):
            prerequisites.prefetch_cmake_downloads(build_dir, platform_name="linux")
        self.assertFalse((build_dir / "sdl.tar.gz").exists())
        self.assertEqual((build_dir / "_deps/miniaudio/miniaudio.h").read_bytes(), non_win_bytes)
        self.assertEqual((build_dir / "common.tar.gz").read_bytes(), common_bytes)
        with mock.patch.object(prerequisites, "CMAKE_LINUX_SDL3_DOWNLOAD", sdl_dl), \
                mock.patch.object(prerequisites, "CMAKE_NON_WINDOWS_DOWNLOADS", non_win_dl), \
                mock.patch.object(prerequisites, "CMAKE_COMMON_DOWNLOADS", common_dl), \
                mock.patch.object(prerequisites, "_has_system_sdl3", return_value=False), \
                mock.patch.object(prerequisites, "_find_cached_sdl3_cmake_dir", return_value=None):
            prerequisites.prefetch_cmake_downloads(build_dir, platform_name="linux")
        self.assertEqual((build_dir / "sdl.tar.gz").read_bytes(), sdl_bytes)
        macos_dir = self.root / "build-macos"
        with mock.patch.object(prerequisites, "CMAKE_LINUX_SDL3_DOWNLOAD", sdl_dl), \
                mock.patch.object(prerequisites, "CMAKE_NON_WINDOWS_DOWNLOADS", non_win_dl), \
                mock.patch.object(prerequisites, "CMAKE_COMMON_DOWNLOADS", common_dl):
            prerequisites.prefetch_cmake_downloads(macos_dir, platform_name="darwin")
        self.assertFalse((macos_dir / "sdl.tar.gz").exists())
        self.assertEqual((macos_dir / "_deps/miniaudio/miniaudio.h").read_bytes(), non_win_bytes)
        self.assertEqual((macos_dir / "common.tar.gz").read_bytes(), common_bytes)

    def test_ensure_linux_sdl3_cache_reuses_ready_prefix_and_skips_when_system_has_sdl3(self):
        cache_root = self.root / "xdg-cache"
        with mock.patch.object(prerequisites, "_has_system_sdl3", return_value=True):
            self.assertIsNone(prerequisites.ensure_linux_sdl3_cache(self.root / "build", cache_root=cache_root))
        prefix = prerequisites.linux_sdl3_cache_dir(cache_root)
        cmake_dir = prefix / "lib" / "cmake" / "SDL3"
        cmake_dir.mkdir(parents=True)
        (cmake_dir / "SDL3Config.cmake").write_text("# cached\n", encoding="utf-8")
        (prefix / ".doa2u-sdl3-ready").write_text(prerequisites._linux_sdl3_stamp(), encoding="utf-8")
        with mock.patch.object(prerequisites, "_has_system_sdl3", return_value=False), \
                mock.patch.object(prerequisites.subprocess, "run") as run:
            found = prerequisites.ensure_linux_sdl3_cache(self.root / "build", cache_root=cache_root)
        self.assertEqual(found, cmake_dir)
        run.assert_not_called()
        # A stale stamp invalidates the cached prefix.
        (prefix / ".doa2u-sdl3-ready").write_text("stale\n", encoding="utf-8")
        self.assertIsNone(prerequisites._find_cached_sdl3_cmake_dir(prefix))

    @staticmethod
    def _parse_cmakelists_downloads(cmake_text):
        """Resolve every top-level recomp_download_verified(url dest sha256) call in CMakeLists.txt."""
        build_sentinel = "<BUILD>"
        variables = {
            "CMAKE_BINARY_DIR": build_sentinel,
            "CMAKE_CURRENT_BINARY_DIR": build_sentinel,
        }

        def expand(value):
            return re.sub(
                r"\$\{([A-Za-z0-9_]+)\}",
                lambda m: variables.get(m.group(1), m.group(0)),
                value,
            )

        # Strip comments outside double quotes while keeping line breaks.
        cleaned_lines = []
        for line in cmake_text.splitlines():
            in_quote = False
            escaped = False
            out = []
            for ch in line:
                if escaped:
                    escaped = False
                elif ch == '\\' and in_quote:
                    escaped = True
                elif ch == '"':
                    in_quote = not in_quote
                elif ch == '#' and not in_quote:
                    break
                out.append(ch)
            cleaned_lines.append("".join(out))
        cleaned = "\n".join(cleaned_lines)

        downloads = {"win32": [], "non_win32": [], "common": []}
        in_function = False
        if_stack = []
        pos = 0
        cmd_re = re.compile(
            r"\b(function|endfunction|if|elseif|else|endif|set|recomp_download_verified)\s*\(",
            re.IGNORECASE,
        )
        while True:
            match = cmd_re.search(cleaned, pos)
            if not match:
                break
            cmd = match.group(1).lower()
            start = match.end()
            depth = 1
            in_quote = False
            escaped = False
            i = start
            while i < len(cleaned) and depth > 0:
                ch = cleaned[i]
                if escaped:
                    escaped = False
                elif ch == '\\' and in_quote:
                    escaped = True
                elif ch == '"':
                    in_quote = not in_quote
                elif not in_quote:
                    if ch == '(':
                        depth += 1
                    elif ch == ')':
                        depth -= 1
                i += 1
            if depth != 0:
                raise AssertionError(f"Unbalanced parentheses in {cmd}(...)")
            raw_args = cleaned[start:i - 1]
            pos = i
            if cmd == "function":
                in_function = True
                continue
            if cmd == "endfunction":
                in_function = False
                continue
            if in_function:
                continue
            if cmd == "if":
                cond = " ".join(raw_args.split()).upper()
                if cond == "WIN32":
                    if_stack.append(("win32", True))
                elif cond == "NOT WIN32":
                    if_stack.append(("non_win32", True))
                else:
                    if_stack.append(("other", False))
                continue
            if cmd == "elseif":
                cond = " ".join(raw_args.split()).upper()
                if if_stack:
                    branch = "win32" if cond == "WIN32" else ("non_win32" if cond == "NOT WIN32" else "other")
                    if_stack[-1] = (branch, False)
                continue
            if cmd == "else":
                if if_stack:
                    prev, can_flip = if_stack[-1]
                    if can_flip:
                        if_stack[-1] = ("non_win32" if prev == "win32" else "win32", False)
                    else:
                        if_stack[-1] = ("other", False)
                continue
            if cmd == "endif":
                if if_stack:
                    if_stack.pop()
                continue
            args = [tok[1:-1] if len(tok) >= 2 and tok[0] == '"' and tok[-1] == '"' else tok
                    for tok in re.findall(r'"(?:\\.|[^"])*"|[^\s]+', raw_args)]
            if cmd == "set" and len(args) == 2:
                variables[args[0]] = expand(args[1])
            elif cmd == "recomp_download_verified":
                if len(args) != 3:
                    raise AssertionError(f"Expected 3 args to recomp_download_verified, got {args!r}")
                url, dest, digest = (expand(arg) for arg in args)
                for field_name, field_value in (("url", url), ("dest", dest), ("sha256", digest)):
                    if "${" in field_value:
                        raise AssertionError(f"Unresolved CMake variable in {field_name}: {field_value!r}")
                prefix = f"{build_sentinel}/"
                if not dest.startswith(prefix):
                    raise AssertionError(f"Download destination not rooted at build dir: {dest!r}")
                active = {branch for branch, _ in if_stack}
                bucket = "win32" if "win32" in active else ("non_win32" if "non_win32" in active else "common")
                downloads[bucket].append((dest[len(prefix):], url, digest.lower()))
        total_parsed = sum(len(entries) for entries in downloads.values())
        total_calls = len(re.findall(r"\brecomp_download_verified\s*\(", cleaned, re.IGNORECASE))
        if total_parsed != total_calls:
            raise AssertionError(
                f"Parsed {total_parsed} recomp_download_verified calls, expected {total_calls}")
        return downloads

    def test_cmake_downloads_stay_in_sync_with_cmakelists(self):
        cmake_text = (Path(__file__).resolve().parents[1] / "recomp-runtime/CMakeLists.txt").read_text(
            encoding="utf-8")
        # Every CMake network fetch must go through recomp_download_verified.
        self.assertEqual(len(re.findall(r"\bfile\s*\(\s*DOWNLOAD\b", cmake_text, re.IGNORECASE)), 1)

        cmake_buckets = self._parse_cmakelists_downloads(cmake_text)
        prefetch_buckets = {
            "win32": list(prerequisites.CMAKE_WINDOWS_DOWNLOADS),
            "non_win32": list(prerequisites.CMAKE_NON_WINDOWS_DOWNLOADS + prerequisites.CMAKE_LINUX_SDL3_DOWNLOAD),
            "common": list(prerequisites.CMAKE_COMMON_DOWNLOADS),
        }
        all_cmake = [entry for entries in cmake_buckets.values() for entry in entries]
        all_prefetch = [entry for entries in prefetch_buckets.values() for entry in entries]
        self.assertEqual(len(all_cmake), len({rel for rel, _, _ in all_cmake}),
                         "Duplicate download destination in CMakeLists.txt")
        self.assertEqual(len(all_prefetch), len({rel for rel, _, _ in all_prefetch}),
                         "Duplicate download destination in build_prerequisites.py")
        for bucket in ("win32", "non_win32", "common"):
            self.assertEqual(set(prefetch_buckets[bucket]), set(cmake_buckets[bucket]),
                             f"Download mismatch in {bucket} bucket")

    def test_prefetch_cmake_downloads_reports_mismatches_and_failures(self):
        build_dir = self.root / "build"
        build_dir.mkdir()
        valid_bytes = b"valid-sdl3"
        valid = build_dir / "SDL3-3.4.16.tar.gz"
        valid.write_bytes(valid_bytes)
        bad_bytes = b"wrong-archive"
        bad = build_dir / "sdl_shadercross.tar.gz"
        bad.write_bytes(bad_bytes)
        bad_expected = hashlib.sha256(b"expected-shadercross").hexdigest()
        bad_actual = hashlib.sha256(bad_bytes).hexdigest()
        dir_dest = build_dir / "dxc_2026_02_20.zip"
        dir_dest.mkdir()
        missing_expected = hashlib.sha256(b"expected-opus").hexdigest()
        downloads = (
            ("SDL3-3.4.16.tar.gz", "https://example.invalid/SDL3-3.4.16.tar.gz",
             hashlib.sha256(valid_bytes).hexdigest()),
            ("sdl_shadercross.tar.gz", "https://example.invalid/sdl_shadercross.tar.gz", bad_expected),
            ("dxc_2026_02_20.zip", "https://example.invalid/dxc_2026_02_20.zip", "0" * 64),
            ("opus-1.6.1.tar.gz", "https://example.invalid/opus-1.6.1.tar.gz", missing_expected),
        )

        def fail(url, **kwargs):
            if "shadercross" in url:
                raise urllib.error.URLError(ssl.SSLCertVerificationError("bad cert"))
            raise TimeoutError("timed out")

        self.download.side_effect = fail
        with mock.patch.object(prerequisites, "CMAKE_DOWNLOADS", downloads), \
                mock.patch("builtins.print") as printer:
            prerequisites.prefetch_cmake_downloads(build_dir, platform_name="win32")
        output = "\n".join(" ".join(str(arg) for arg in call.args) for call in printer.call_args_list)
        # Valid archive is preserved and never fetched.
        self.assertEqual(valid.read_bytes(), valid_bytes)
        self.assertNotIn("SDL3-3.4.16.tar.gz", output)
        # Mismatched file is preserved and reported with actual/expected hashes and TLS error.
        self.assertEqual(bad.read_bytes(), bad_bytes)
        self.assertIn("sdl_shadercross.tar.gz", output)
        self.assertIn(f"size={len(bad_bytes)}", output)
        self.assertIn(bad_actual, output)
        self.assertIn(bad_expected, output)
        self.assertIn("HTTPS scanning", output)
        # Directory target is reported without attempting a download.
        self.assertIn("dxc_2026_02_20.zip", output)
        self.assertIn("is a directory", output)
        # Remaining missing dependency failure is reported with its reason.
        self.assertIn("opus-1.6.1.tar.gz", output)
        self.assertIn("timed out", output)
        self.assertFalse((build_dir / "opus-1.6.1.tar.gz").exists())
        self.assertEqual(list(build_dir.glob("*.part-*")), [])
        self.assertEqual(self.download.call_count, 2)

    CMAKE_EXE = shutil.which("cmake")

    def _run_recomp_download_verified(self, url, dest, expected, **cmake_vars):
        cmake_text = (Path(__file__).resolve().parents[1] / "recomp-runtime/CMakeLists.txt").read_text(
            encoding="utf-8")
        match = re.search(
            r"function\(recomp_download_verified\b.*?^endfunction\(\)",
            cmake_text,
            re.MULTILINE | re.DOTALL,
        )
        self.assertIsNotNone(match, "recomp_download_verified helper missing from CMakeLists.txt")
        script = self.root / "run_dl.cmake"
        script.write_text(
            f"cmake_minimum_required(VERSION 3.20)\n{match.group(0)}\n"
            f"recomp_download_verified(\"{url}\" \"{dest.as_posix()}\" \"{expected}\")\n",
            encoding="utf-8",
        )
        defines = [f"-D{key}={value}" for key, value in cmake_vars.items()]
        env = {k: v for k, v in os.environ.items()
               if k.lower() not in ("http_proxy", "https_proxy", "all_proxy")}
        env["NO_PROXY"] = "127.0.0.1,localhost"
        env["no_proxy"] = "127.0.0.1,localhost"
        return subprocess.run([self.CMAKE_EXE, *defines, "-P", str(script)],
                              capture_output=True, text=True, timeout=30, env=env)

    @unittest.skipUnless(CMAKE_EXE, "cmake is required to test recomp_download_verified")
    def test_cmake_recomp_download_verified_preserves_files_and_reports_failures(self):
        def run_helper(url, dest, expected):
            return self._run_recomp_download_verified(url, dest, expected, RECOMP_DOWNLOAD_RETRY_DELAY=0)

        payload = b"verified-payload"
        digest = hashlib.sha256(payload).hexdigest()
        unavailable = (self.root / "absent.tar.gz").as_uri()

        # 1. Valid local archive is reused without touching the network (case-insensitive hash).
        valid = self.root / "valid.tar.gz"
        valid.write_bytes(payload)
        res = run_helper(unavailable, valid, digest.upper())
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertEqual(valid.read_bytes(), payload)
        self.assertFalse(valid.with_name(valid.name + ".part").exists())

        # 2. Missing file + unreachable URL leaves no 0-byte archive or .part behind.
        missing = self.root / "sub/missing.tar.gz"
        res = run_helper(unavailable, missing, digest)
        self.assertNotEqual(res.returncode, 0)
        self.assertFalse(missing.exists())
        self.assertFalse(missing.with_name(missing.name + ".part").exists())
        # CMake wraps diagnostics depending on the length of the temporary path.
        self.assertIn(missing.as_posix(), " ".join(res.stderr.split()))
        self.assertIn(unavailable, res.stderr)
        self.assertRegex(res.stderr, r'status: \[\d+;"[^"]+"\]')
        self.assertIn("attempts: 4/4", res.stderr)

        # 3. Existing wrong-hash file is preserved intact (never truncated to 0 bytes).
        bad_bytes = b"wrong-bytes"
        bad = self.root / "bad.tar.gz"
        bad.write_bytes(bad_bytes)
        res = run_helper(unavailable, bad, digest)
        self.assertNotEqual(res.returncode, 0)
        self.assertEqual(bad.read_bytes(), bad_bytes)
        self.assertFalse(bad.with_name(bad.name + ".part").exists())
        self.assertIn(f"size={len(bad_bytes)}", res.stderr)
        self.assertIn(hashlib.sha256(bad_bytes).hexdigest(), res.stderr)
        self.assertIn(digest, res.stderr)

        # 4. Existing directory is refused without overwriting.
        dir_dest = self.root / "as_dir.tar.gz"
        dir_dest.mkdir()
        res = run_helper(unavailable, dir_dest, digest)
        self.assertNotEqual(res.returncode, 0)
        self.assertTrue(dir_dest.is_dir())
        self.assertIn("directory", res.stderr)

        # 5. Hash mismatch on downloaded file removes .part and leaves dest untouched.
        wrong_src = self.root / "wrong_src.tar.gz"
        wrong_src.write_bytes(b"corrupt")
        target = self.root / "target.tar.gz"
        res = run_helper(wrong_src.as_uri(), target, digest)
        self.assertNotEqual(res.returncode, 0)
        self.assertFalse(target.exists())
        self.assertFalse(target.with_name(target.name + ".part").exists())
        self.assertIn("failed SHA-256 verification", " ".join(res.stderr.split()))
        self.assertIn(hashlib.sha256(b"corrupt").hexdigest(), res.stderr)
        self.assertIn(digest, res.stderr)
        self.assertIn("attempts: 4/4", res.stderr)

        # 6. Verified download atomically replaces an existing wrong-hash file.
        good_src = self.root / "good_src.tar.gz"
        good_src.write_bytes(payload)
        res = run_helper(good_src.as_uri(), bad, digest)
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertEqual(bad.read_bytes(), payload)
        self.assertFalse(bad.with_name(bad.name + ".part").exists())

    @unittest.skipUnless(CMAKE_EXE, "cmake is required to test recomp_download_verified")
    def test_cmake_recomp_download_verified_retries_transient_failures(self):
        payload = b"recovered-payload"
        digest = hashlib.sha256(payload).hexdigest()
        counts = {}
        stall_release = threading.Event()

        class FlakyHandler(http.server.BaseHTTPRequestHandler):
            def do_GET(self):
                attempt = counts.get(self.path, 0) + 1
                counts[self.path] = attempt
                if self.path == "/flaky":
                    if attempt == 1:
                        self.send_response(503)
                        self.end_headers()
                        self.wfile.write(b"try again")
                        return
                    if attempt == 2:
                        self.connection.close()
                        return
                elif self.path == "/timeout-once":
                    if attempt == 1:
                        stall_release.wait(timeout=15)
                        return
                    stall_release.set()
                elif self.path == "/corrupt-once":
                    if attempt == 1:
                        self.send_response(200)
                        self.end_headers()
                        self.wfile.write(b"truncated")
                        return
                elif self.path == "/always-503":
                    self.send_response(503)
                    self.end_headers()
                    self.wfile.write(b"down")
                    return
                self.send_response(200)
                self.send_header("Content-Length", str(len(payload)))
                self.end_headers()
                self.wfile.write(payload)

            def log_message(self, *args):
                pass

        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), FlakyHandler)
        server.daemon_threads = True
        port = server.server_address[1]
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        self.addCleanup(server.server_close)
        self.addCleanup(server.shutdown)
        self.addCleanup(stall_release.set)
        base = f"http://127.0.0.1:{port}"

        # 1. Transient HTTP 503 + connection drop recovers on attempt 3.
        flaky_dest = self.root / "flaky.bin"
        res = self._run_recomp_download_verified(
            f"{base}/flaky", flaky_dest, digest,
            RECOMP_DOWNLOAD_MAX_ATTEMPTS=4, RECOMP_DOWNLOAD_RETRY_DELAY=0)
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertEqual(flaky_dest.read_bytes(), payload)
        self.assertFalse(flaky_dest.with_name(flaky_dest.name + ".part").exists())
        self.assertEqual(counts["/flaky"], 3)
        self.assertIn("attempt 1/4 failed", res.stdout)
        self.assertIn("attempt 2/4 failed", res.stdout)

        # 2. Stalled response hits INACTIVITY_TIMEOUT (status 28) and recovers on retry.
        timeout_dest = self.root / "timeout.bin"
        res = self._run_recomp_download_verified(
            f"{base}/timeout-once", timeout_dest, digest,
            RECOMP_DOWNLOAD_MAX_ATTEMPTS=3,
            RECOMP_DOWNLOAD_RETRY_DELAY=0,
            RECOMP_DOWNLOAD_INACTIVITY_TIMEOUT=1)
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertEqual(timeout_dest.read_bytes(), payload)
        self.assertFalse(timeout_dest.with_name(timeout_dest.name + ".part").exists())
        self.assertEqual(counts["/timeout-once"], 2)
        self.assertIn("[28;", res.stdout)

        # 3. Transient SHA-256 mismatch retries and atomically replaces an existing bad file.
        corrupt_dest = self.root / "corrupt.bin"
        corrupt_dest.write_bytes(b"stale-data")
        res = self._run_recomp_download_verified(
            f"{base}/corrupt-once", corrupt_dest, digest,
            RECOMP_DOWNLOAD_MAX_ATTEMPTS=3, RECOMP_DOWNLOAD_RETRY_DELAY=0)
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertEqual(corrupt_dest.read_bytes(), payload)
        self.assertFalse(corrupt_dest.with_name(corrupt_dest.name + ".part").exists())
        self.assertEqual(counts["/corrupt-once"], 2)
        self.assertIn("SHA-256 mismatch", res.stdout)

        # 4. Persistent failure exhausts bounded attempts with exponential backoff and keeps existing file.
        exhausted_dest = self.root / "exhausted.bin"
        exhausted_dest.write_bytes(b"keep-me")
        started = time.monotonic()
        res = self._run_recomp_download_verified(
            f"{base}/always-503", exhausted_dest, digest,
            RECOMP_DOWNLOAD_MAX_ATTEMPTS=3, RECOMP_DOWNLOAD_RETRY_DELAY=1)
        elapsed = time.monotonic() - started
        self.assertNotEqual(res.returncode, 0)
        self.assertEqual(counts["/always-503"], 3)
        self.assertEqual(exhausted_dest.read_bytes(), b"keep-me")
        self.assertFalse(exhausted_dest.with_name(exhausted_dest.name + ".part").exists())
        self.assertIn("retrying in 1s", res.stdout)
        self.assertIn("retrying in 2s", res.stdout)
        self.assertGreaterEqual(elapsed, 2.5)
        self.assertRegex(res.stderr, r'status: \[22;"[^"]+"\]')
        self.assertIn("attempts: 3/3", res.stderr)
        self.assertIn(f"size={len(b'keep-me')}", res.stderr)

    def test_ensure_windows_sdl3_cache_reuses_ready_prefix_and_invalidates_on_patch_change(self):
        cache_root = self.root / "localappdata"
        patch_cmake = self.root / "sdl3_d3d12_patch.cmake"
        probes_cmake = self.root / "llvm_mingw_probes.cmake"
        patch_cmake.write_text("# patch v1\n", encoding="utf-8")
        probes_cmake.write_text("# probes v1\n", encoding="utf-8")
        x64_ver = "clang version 23.1.3\nTarget: x86_64-w64-windows-gnu\n"
        arm64_ver = "clang version 23.1.3\nTarget: aarch64-w64-windows-gnu\n"
        msvc_ver = "clang version 23.1.3\nTarget: x86_64-pc-windows-msvc\n"
        compiler_id = "clang version 23.1.3 | Target: x86_64-w64-windows-gnu"
        stamp = prerequisites._windows_sdl3_stamp(patch_cmake, probes_cmake, compiler_id)
        prefix = prerequisites.windows_sdl3_cache_dir(cache_root, stamp=stamp)
        cmake_dir = prefix / "lib" / "cmake" / "SDL3"
        cmake_dir.mkdir(parents=True)
        (cmake_dir / "SDL3Config.cmake").write_text("# cached\n", encoding="utf-8")
        (prefix / "lib" / "libSDL3.dll.a").write_bytes(b"!<arch>\n")
        (prefix / "bin").mkdir(parents=True)
        (prefix / "bin" / "SDL3.dll").write_bytes(b"MZ")
        (prefix / ".doa2u-sdl3-ready").write_text(stamp, encoding="utf-8")
        with mock.patch.object(prerequisites.platform, "machine", return_value="AMD64"), \
                mock.patch.object(prerequisites.subprocess, "check_output", return_value=x64_ver), \
                mock.patch.object(prerequisites.subprocess, "run") as run:
            found = prerequisites.ensure_windows_sdl3_cache(
                self.root / "build", self.root / "clang.exe", self.root / "ninja.exe",
                patch_cmake, probes_cmake=probes_cmake, cache_root=cache_root,
            )
            self.assertEqual(found, cmake_dir)
            run.assert_not_called()
            # Changing the D3D12 patch gives a distinct cache dir so concurrent worktrees never clash.
            patch_cmake.write_text("# patch v2\n", encoding="utf-8")
            self.assertIsNone(prerequisites.find_windows_sdl3_cache(
                self.root / "clang.exe", patch_cmake, probes_cmake=probes_cmake, cache_root=cache_root,
            ))
            # ARM64 and MSVC Clang targets skip the x86-64 llvm-mingw cache cleanly.
            patch_cmake.write_text("# patch v1\n", encoding="utf-8")
            for other_ver in (arm64_ver, msvc_ver):
                with mock.patch.object(prerequisites.subprocess, "check_output", return_value=other_ver):
                    self.assertIsNone(prerequisites.find_windows_sdl3_cache(
                        self.root / "clang.exe", patch_cmake, probes_cmake=probes_cmake, cache_root=cache_root,
                    ))
            # Missing import library or DLL invalidates the cached prefix.
            (prefix / "lib" / "libSDL3.dll.a").unlink()
            self.assertIsNone(prerequisites._find_cached_windows_sdl3_cmake_dir(prefix, stamp))
            (prefix / "lib" / "libSDL3.dll.a").write_bytes(b"!<arch>\n")
            (prefix / "bin" / "SDL3.dll").unlink()
            self.assertIsNone(prerequisites._find_cached_windows_sdl3_cmake_dir(prefix, stamp))


if __name__ == "__main__":
    unittest.main()
