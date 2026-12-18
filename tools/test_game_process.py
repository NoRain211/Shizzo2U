import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import game_process


class GameRunningTest(unittest.TestCase):
    def test_detects_only_a_running_runner(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            self.assertFalse(game_process.game_running(root))
            runner = game_process.runner_paths(root)[0]
            runner.parent.mkdir(parents=True)
            if sys.platform == "win32":
                shutil.copy2(Path(shutil.which("ping")), runner)
                args = [str(runner), "-n", "30", "127.0.0.1"]
            else:
                shutil.copy2(shutil.which("sleep"), runner)
                args = [str(runner), "30"]
            self.assertFalse(game_process.game_running(root))
            proc = subprocess.Popen(args, stdout=subprocess.DEVNULL)
            try:
                deadline = time.monotonic() + 5
                while not game_process.game_running(root) and time.monotonic() < deadline:
                    time.sleep(0.05)
                self.assertTrue(game_process.game_running(root))
            finally:
                proc.kill()
                proc.wait()
            self.assertFalse(game_process.game_running(root))


if __name__ == "__main__":
    unittest.main()
