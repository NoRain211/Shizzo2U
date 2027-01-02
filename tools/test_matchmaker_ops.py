"""What an operator reads: the health check and the deployed version."""
import asyncio
import contextlib
import io
import os
import socket
import tempfile
import threading
import unittest
from pathlib import Path
from unittest import mock

import matchmaker as mm
import test_matchmaker


class OperatorTest(unittest.TestCase):
    def test_healthcheck_tells_a_serving_port_from_a_silent_one(self):
        self.assertTrue(test_matchmaker.ServeTest().serving("127.0.0.1", lambda port: mm.healthcheck("127.0.0.1", port)))
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as silent:
            silent.bind(("127.0.0.1", 0))
            self.assertFalse(mm.healthcheck("127.0.0.1", silent.getsockname()[1], timeout=0.05))

        def forge(sock):
            packet, sender = sock.recvfrom(mm.MAX_PACKET)
            sock.sendto(mm.COOKIE_HEAD + bytes(2 * mm.TOKEN), sender)  # another socket's nonce
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as forged:
            forged.bind(("127.0.0.1", 0))
            answering = threading.Thread(target=forge, args=(forged,))
            answering.start()
            self.assertFalse(mm.healthcheck("127.0.0.1", forged.getsockname()[1], timeout=0.5, tries=1))
            answering.join()

    def test_startup_and_status_lines_name_the_deployed_version(self):
        async def run(output):
            server = asyncio.create_task(mm.serve("127.0.0.1", 0, False, 0.01))
            for _ in range(500):
                if "live: " in output.getvalue() or server.done():
                    break
                await asyncio.sleep(0.01)
            server.cancel()
            with contextlib.suppress(asyncio.CancelledError):
                await server

        output = io.StringIO()
        with mock.patch.object(mm, "deployed_version", return_value="v1.2-3-gabc"), contextlib.redirect_stdout(output):
            asyncio.run(run(output))
        lines = output.getvalue().splitlines()
        self.assertTrue(lines[0].endswith(" version=v1.2-3-gabc"), lines[0])
        self.assertRegex(lines[1], r"^live: accounts 0, .*, version v1\.2-3-gabc$")

    def test_deployed_version_reads_its_file_then_git(self):
        with tempfile.TemporaryDirectory() as folder, \
                mock.patch.object(mm, "__file__", os.path.join(folder, "matchmaker.py")):
            with mock.patch.object(mm.subprocess, "run", return_value=mock.Mock(stdout="abc1234\n")):
                self.assertEqual(mm.deployed_version(), "abc1234")
            with mock.patch.object(mm.subprocess, "run", side_effect=FileNotFoundError):
                self.assertEqual(mm.deployed_version(), "unknown")
            Path(folder, "VERSION").write_text("0.9.1\nmore\n", encoding="utf-8")
            self.assertEqual(mm.deployed_version(), "0.9.1")
            Path(folder, "VERSION").write_text("v0.9.0-3-g1a2b3c4\n", encoding="utf-8")
            self.assertEqual(mm.deployed_version(), "v0.9.0-3-g1a2b3c4")
            Path(folder, "VERSION").write_text("v0.9.0-3-g1a2b3d5\n", encoding="utf-8")
            self.assertEqual(mm.deployed_version(), "v0.9.0-3-g1a2b3d5")
            Path(folder, "VERSION").write_text("v" + "1" * 80 + "\n", encoding="utf-8")
            self.assertEqual(mm.deployed_version(), "v" + "1" * 63)
            Path(folder, "VERSION").write_text("\x07\u2603\n", encoding="utf-8")
            self.assertEqual(mm.deployed_version(), "unknown")


if __name__ == "__main__":
    unittest.main()
