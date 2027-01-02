"""Tell whether this checkout's game runner or a disc import is running.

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
RUNNING_EXIT = 75  # an importer refused because the game runs (EX_TEMPFAIL): try it again later
PACKAGES_EXIT = 69  # NumPy or Pillow is missing (EX_UNAVAILABLE), such as after a build while offline
RUNNING_MESSAGE = "Close the game before importing or building; the running game still uses the current files."


def runner_paths(root=ROOT):
    root = Path(root)
    if sys.platform == "win32":
        folder = root / "build" / "recomp-program-mingw"
        return [folder / f"recomp_{game}_runner{backend}.exe" for game in ("program", "doa1u") for backend in ("", "_vulkan")]
    return [root / "build" / "recomp-program" / f"recomp_{game}_runner" for game in ("program", "doa1u")]


def _windows_processes():
    """(kernel32, query handle) of each process this user may look at."""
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

    for pid in pids[:used.value // ctypes.sizeof(wintypes.DWORD)]:
        handle = kernel.OpenProcess(0x1000, False, pid)  # PROCESS_QUERY_LIMITED_INFORMATION
        if not handle:
            continue
        try:
            yield kernel, handle
        finally:
            kernel.CloseHandle(handle)


def _windows_game_running(paths):
    # A read-only image denies write access even when idle. Check the actual process image.
    import ctypes
    from ctypes import wintypes

    image = ctypes.create_unicode_buffer(32768)
    for kernel, handle in _windows_processes():
        size = wintypes.DWORD(len(image))
        if kernel.QueryFullProcessImageNameW(handle, 0, image, ctypes.byref(size)):
            if Path(image.value) in paths:
                return True
    return False


def _windows_command_lines():
    import ctypes
    from ctypes import wintypes

    class UnicodeString(ctypes.Structure):
        _fields_ = [("length", wintypes.USHORT), ("capacity", wintypes.USHORT), ("text", ctypes.c_void_p)]

    query = ctypes.WinDLL("ntdll").NtQueryInformationProcess
    query.argtypes = (wintypes.HANDLE, ctypes.c_int, ctypes.c_void_p, wintypes.ULONG, ctypes.POINTER(wintypes.ULONG))
    buffer = ctypes.create_string_buffer(ctypes.sizeof(UnicodeString) + 65536)
    for _kernel, handle in _windows_processes():
        # 60 is ProcessCommandLineInformation: the string's header, then its text in the same buffer.
        if query(handle, 60, buffer, len(buffer), ctypes.byref(wintypes.ULONG())) == 0:
            line = UnicodeString.from_buffer(buffer)
            if line.text:
                yield ctypes.wstring_at(line.text, line.length // 2)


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


def import_running(root=ROOT):
    """True while a Python process runs one of root's disc importers, or the build that starts them.

    A relative script path counts as root's: other processes' folders cannot be read everywhere."""
    roots = "|".join(re.sub(r"([][\\.^$*+?(){}|])", r"\\\1", path.replace("\\", "/") if sys.platform == "win32" else path)
                     for path in {str(root), os.path.realpath(root)})
    # Python's re and pgrep's extended syntax both read this.
    importer = f"[Pp]ython.*[ \"'](({roots})/|[.]/)?(tools/)?(import_[a-z0-9_]+|optional_discs|build_game)[.]py([ \"']|$)"
    if sys.platform == "win32":
        return any(re.search(importer, line.replace("\\", "/"), re.IGNORECASE) for line in _windows_command_lines())
    result = subprocess.run(["pgrep", "-f", importer], stdout=subprocess.DEVNULL,
                            stderr=subprocess.DEVNULL, check=False)
    if result.returncode > 1:
        raise OSError(f"pgrep could not list the running programs (exit {result.returncode})")
    return result.returncode == 0


def refuse_if_running(root=ROOT):
    """Print why and return True when the game is running."""
    if game_running(root):
        print(RUNNING_MESSAGE, file=sys.stderr, flush=True)
        return True
    return False


@contextmanager
def christie_install_lock(root=ROOT):
    """Serialize private/christie and costume publication against runner launch."""
    private_dir = Path(root) / "private"
    private_dir.mkdir(parents=True, exist_ok=True)
    lock_path = private_dir / ".christie.lock"
    with open(lock_path, "a+b") as handle:
        fd = handle.fileno()
        if os.name == "nt":  # not sys.platform, which tests patch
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


_PUBLISH_GUARD_ENV = "DOA2U_COSTUME_PUBLISH_GUARD"


@contextmanager
def costume_publish_guard(root=ROOT):
    """Hold off runner launch while mods/ is written; yields False when the game already runs.

    Never start import_christie.py inside: it takes the same lock and would wait forever.
    """
    resolved = str(Path(root).resolve())
    if os.environ.get(_PUBLISH_GUARD_ENV) == resolved:
        yield not game_running(root)
        return
    with christie_install_lock(root):
        previous = os.environ.get(_PUBLISH_GUARD_ENV)
        os.environ[_PUBLISH_GUARD_ENV] = resolved
        try:
            yield not game_running(root)
        finally:
            if previous is None:
                os.environ.pop(_PUBLISH_GUARD_ENV, None)
            else:
                os.environ[_PUBLISH_GUARD_ENV] = previous
