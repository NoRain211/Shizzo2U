"""Tell whether this checkout's game runner is running.

The runner indexes mods/ once at boot, so tools that rewrite costumes or the runner must
wait until the game is closed.
"""

import os
from pathlib import Path
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
RUNNING_MESSAGE = "Close the game before importing or building; the running game still uses the current files."


def runner_paths(root=ROOT):
    root = Path(root)
    if sys.platform == "win32":
        folder = root / "build" / "recomp-program-mingw"
        return [folder / f"recomp_{game}_runner{backend}.exe" for game in ("program", "doa1u") for backend in ("", "_vulkan")]
    return [root / "build" / "recomp-program" / f"recomp_{game}_runner" for game in ("program", "doa1u")]


def _windows_game_running(paths):
    # A read-only image denies write access even when idle. Check the actual process image.
    import ctypes
    from ctypes import wintypes

    kernel = ctypes.WinDLL("kernel32")
    kernel.OpenProcess.restype = wintypes.HANDLE
    kernel.QueryFullProcessImageNameW.argtypes = (wintypes.HANDLE, wintypes.DWORD, wintypes.LPWSTR,
                                                  ctypes.POINTER(wintypes.DWORD))
    kernel.CloseHandle.argtypes = (wintypes.HANDLE,)
    used = wintypes.DWORD()
    capacity = 1024
    while True:
        pids = (wintypes.DWORD * capacity)()
        if not kernel.K32EnumProcesses(pids, ctypes.sizeof(pids), ctypes.byref(used)):
            raise ctypes.WinError()
        if used.value < ctypes.sizeof(pids):
            break
        capacity *= 2

    image = ctypes.create_unicode_buffer(32768)
    for pid in pids[:used.value // ctypes.sizeof(wintypes.DWORD)]:
        handle = kernel.OpenProcess(0x1000, False, pid)  # PROCESS_QUERY_LIMITED_INFORMATION
        if not handle:
            continue
        try:
            size = wintypes.DWORD(len(image))
            if kernel.QueryFullProcessImageNameW(handle, 0, image, ctypes.byref(size)):
                if Path(image.value) in paths:
                    return True
        finally:
            kernel.CloseHandle(handle)
    return False


def _linux_image_in_use(path):
    target = os.path.realpath(path)
    for entry in Path("/proc").iterdir():
        if entry.name.isdigit():
            try:
                if os.path.realpath(entry / "exe") == target:
                    return True
            except OSError:
                continue
    return False


def game_running(root=ROOT):
    paths = [p.resolve() for p in runner_paths(root) if p.is_file()]
    if not paths:
        return False
    if sys.platform == "win32":
        return _windows_game_running(paths)
    if sys.platform.startswith("linux"):
        return any(_linux_image_in_use(p) for p in paths)
    # run_game launches the absolute path. A compiler can mention it later in its arguments.
    command = "^(" + "|".join(re.escape(str(p)) for p in paths) + ")([[:space:]]|$)"
    try:
        result = subprocess.run(["pgrep", "-f", command], stdout=subprocess.DEVNULL,
                                stderr=subprocess.DEVNULL, check=False)
    except OSError:
        return False
    return result.returncode == 0


def refuse_if_running(root=ROOT):
    """Print why and return True when the game is running."""
    if game_running(root):
        print(RUNNING_MESSAGE, file=sys.stderr, flush=True)
        return True
    return False
