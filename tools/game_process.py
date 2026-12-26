"""Tell whether this checkout's game runner is running.

The runner indexes mods/ once at boot, so tools that rewrite costumes or the runner must
wait until the game is closed.
"""

from contextlib import contextmanager
import errno
import os
from pathlib import Path
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
RUNNING_MESSAGE = "Close DOA2U before importing or building; the running game still uses the current files."


def runner_paths(root=ROOT):
    root = Path(root)
    if sys.platform == "win32":
        folder = root / "build" / "recomp-program-mingw"
        return [folder / "recomp_program_runner.exe", folder / "recomp_program_runner_vulkan.exe"]
    return [root / "build" / "recomp-program" / "recomp_program_runner"]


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
    command = "^" + re.escape(str(paths[0])) + "([[:space:]]|$)"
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


@contextmanager
def christie_install_lock(root=ROOT):
    """Serialize private/christie publication against runner launch."""
    private_dir = Path(root) / "private"
    private_dir.mkdir(parents=True, exist_ok=True)
    lock_path = private_dir / ".christie.lock"
    with open(lock_path, "a+b") as handle:
        fd = handle.fileno()
        if sys.platform == "win32":
            import msvcrt
            os.lseek(fd, 0, os.SEEK_SET)
            while True:
                try:
                    msvcrt.locking(fd, msvcrt.LK_LOCK, 1)
                    break
                except OSError as error:
                    if error.errno not in (errno.EDEADLOCK, errno.EACCES):
                        raise
            try:
                yield
            finally:
                os.lseek(fd, 0, os.SEEK_SET)
                msvcrt.locking(fd, msvcrt.LK_UNLCK, 1)
        else:
            import fcntl
            fcntl.flock(fd, fcntl.LOCK_EX)
            try:
                yield
            finally:
                fcntl.flock(fd, fcntl.LOCK_UN)
