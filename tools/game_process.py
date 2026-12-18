"""Tell whether this checkout's game runner is running.

The runner indexes mods/ once at boot, so tools that rewrite costumes or the runner must
wait until the game is closed.
"""

import os
from pathlib import Path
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


def _windows_image_in_use(path):
    # Windows denies write access to the image of a running process.
    if not path.is_file() or not os.access(path, os.W_OK):
        return False
    try:
        with open(path, "r+b"):
            return False
    except PermissionError:
        return True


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
    paths = [p for p in runner_paths(root) if p.is_file()]
    if not paths:
        return False
    if sys.platform == "win32":
        return any(_windows_image_in_use(p) for p in paths)
    if sys.platform.startswith("linux"):
        return any(_linux_image_in_use(p) for p in paths)
    try:
        result = subprocess.run(["pgrep", "-f", paths[0].name], stdout=subprocess.DEVNULL,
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
