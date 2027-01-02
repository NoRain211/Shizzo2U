# SPDX-License-Identifier: GPL-3.0-or-later
import contextlib
import io
import json
import os
from pathlib import Path
import stat
import sys
import tempfile
import unittest
from unittest import mock
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
import desync_diff
import support_tools

ANN, BOB, CAL = bytes(range(32)), bytes(range(32, 64)), bytes(range(64, 96))
GAME_MEMORY = b"RETAIL-GAME-MEMORY-BYTES"


def dump(frame=30):
    """One player's desync dump holding GAME_MEMORY, as RecompDesyncLog::writeDump lays it out."""
    header = desync_diff.HEADER.pack(b"D2DS", 2, 0x1234, 0, 1, 41, frame, 0xabc, frame, 0xdef, 7, b"ab" * 32, 1, 0, 1)
    spans = (0x1000).to_bytes(4, "little") + (0x1000 + len(GAME_MEMORY)).to_bytes(4, "little")
    record = frame.to_bytes(4, "little") + (0xabc).to_bytes(8, "little") + (1).to_bytes(4, "little")
    return header + spans + record + (0x5a5a).to_bytes(8, "little") + GAME_MEMORY


class SupportToolsTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name).resolve()
        self.storage = self.root / "private/play-disc/.recomp-storage"
        self.storage.mkdir(parents=True)
        self.identity = self.storage / "live-identity.bin"
        for patch in (mock.patch.dict(os.environ), mock.patch.object(support_tools, "game_running", lambda root: False)):
            patch.start()
            self.addCleanup(patch.stop)
        os.environ.pop("RECOMP_LIVE_IDENTITY", None)

    def write(self, name, content):
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(content if isinstance(content, bytes) else content.encode("utf-8"))
        return path


class IdentityTest(SupportToolsTest):
    def test_backup_then_restore_moves_the_account(self):
        self.identity.write_bytes(ANN)
        copy = support_tools.backup_identity(self.root / "ann.bin", self.root)
        self.assertEqual(copy.read_bytes(), ANN)
        if os.name != "nt":
            self.assertEqual(stat.S_IMODE(copy.stat().st_mode), 0o600)
        self.identity.unlink()
        self.storage.rmdir()  # another PC, where the game has not been online yet
        self.assertTrue(support_tools.restore_identity(copy, self.root))
        self.assertEqual([path.name for path in self.storage.iterdir()], ["live-identity.bin"])
        self.assertEqual(self.identity.read_bytes(), ANN)
        self.assertFalse(support_tools.restore_identity(copy, self.root))

    def test_a_backup_needs_an_account_and_spares_other_files(self):
        with self.assertRaisesRegex(ValueError, "No online account"):
            support_tools.backup_identity(self.root / "ann.bin", self.root)
        self.identity.write_bytes(ANN[:-1])
        with self.assertRaisesRegex(ValueError, "32 random bytes"):
            support_tools.backup_identity(self.root / "ann.bin", self.root)
        self.identity.write_bytes(ANN)
        other = self.write("ann.bin", BOB)
        with self.assertRaisesRegex(ValueError, "already exists"):
            support_tools.backup_identity(other, self.root)
        self.assertEqual(other.read_bytes(), BOB)
        support_tools.backup_identity(other, self.root, overwrite=True)
        self.assertEqual(other.read_bytes(), ANN)
        self.assertEqual(support_tools.backup_identity(self.root, self.root).name, "live-identity-backup.bin")

    def test_restore_refuses_what_is_not_an_account(self):
        self.identity.write_bytes(ANN)
        for wrong in (b"", ANN[:-1], ANN + b"x", bytes(32)):
            with self.assertRaisesRegex(ValueError, "32 random bytes"):
                support_tools.restore_identity(self.write("wrong.bin", wrong), self.root)
        with self.assertRaisesRegex(ValueError, "No online account"):
            support_tools.restore_identity(self.root / "missing.bin", self.root)
        with mock.patch.object(support_tools, "game_running", lambda root: True), \
                self.assertRaisesRegex(ValueError, "Close the game"):
            support_tools.restore_identity(self.write("bob.bin", BOB), self.root)
        self.assertEqual(self.identity.read_bytes(), ANN)
        self.assertEqual([path.name for path in self.storage.iterdir()], ["live-identity.bin"])

    def test_restore_never_loses_an_earlier_account(self):
        self.identity.write_bytes(ANN)
        servers = self.write("private/play-disc/.recomp-storage/live-identity.bin.servers.txt", "ann.example:47700\n")
        support_tools.restore_identity(self.write("bob.bin", BOB), self.root)
        self.assertFalse(servers.exists())  # Ann's servers, not Bob's
        self.write("private/play-disc/.recomp-storage/live-identity.bin.servers.txt", "bob.example:47700\n")
        support_tools.restore_identity(self.write("cal.bin", CAL), self.root)
        kept = {path.name: path.read_bytes() for path in self.storage.iterdir()}
        self.assertEqual((kept["live-identity.bin"], kept["live-identity.bin.bak"], kept["live-identity.bin.bak.1"]),
                         (CAL, BOB, ANN))
        self.assertEqual((kept["live-identity.bin.servers.txt.bak"], kept["live-identity.bin.servers.txt.bak.1"]),
                         (b"bob.example:47700\n", b"ann.example:47700\n"))

    def test_a_failed_write_keeps_the_account(self):
        self.identity.write_bytes(ANN)
        backup = self.write("bob.bin", BOB)
        real = os.replace
        with mock.patch.object(support_tools.os, "replace", side_effect=lambda source, target: (
                real(source, target) if str(target).endswith(".bak") else (_ for _ in ()).throw(OSError("disk")))), \
                self.assertRaises(OSError):
            support_tools.restore_identity(backup, self.root)
        self.assertEqual(self.identity.read_bytes(), ANN)
        self.assertFalse(list(self.storage.glob("*.tmp")))

    def test_restore_does_not_fake_a_play_disc(self):
        self.storage.rmdir()
        self.storage.parent.rmdir()
        with self.assertRaisesRegex(ValueError, "Build the game"):
            support_tools.restore_identity(self.write("bob.bin", BOB), self.root)
        self.assertFalse(self.storage.parent.exists())

    def test_the_environment_names_another_account_file(self):
        os.environ["RECOMP_LIVE_IDENTITY"] = str(self.write("elsewhere/me.bin", ANN))
        support_tools.restore_identity(self.write("bob.bin", BOB), self.root)
        self.assertEqual((self.root / "elsewhere/me.bin").read_bytes(), BOB)
        self.assertFalse(self.identity.exists())

    def test_the_commands_never_print_the_secret(self):
        self.identity.write_bytes(ANN)
        output = io.StringIO()
        with mock.patch.object(support_tools, "ROOT", self.root), \
                contextlib.redirect_stdout(output), contextlib.redirect_stderr(output):
            self.assertEqual(support_tools.main(["backup-identity", str(self.root / "ann.bin")]), 0)
            self.assertEqual(support_tools.main(["restore-identity", str(self.write("bob.bin", BOB))]), 0)
            self.assertEqual(support_tools.main(["restore-identity", str(self.write("bad.bin", BOB[1:]))]), 1)
        for secret in (ANN, BOB):
            for shown in (secret.hex(), repr(secret)[2:-1], secret.decode("latin-1")):
                self.assertNotIn(shown, output.getvalue())


class BugReportTest(SupportToolsTest):
    def report(self):
        path = support_tools.create_bug_report(root=self.root)
        with zipfile.ZipFile(path) as report:
            return path, {name: report.read(name) for name in report.namelist()}

    def test_scrub_hides_folders_user_and_public_addresses(self):
        os.environ["USERNAME"] = "ann.b"
        for text, expected in ((r"open D:\My Games\Ann Stuff\doa2.iso ok", "open ~/doa2.iso ok"),
                               ("C:/a/b.txt: failed", "~/b.txt: failed"),
                               (r"\\nas\share\games\doa2.iso", "~/doa2.iso"),
                               ("at /srv/ann games/x.log", "at ~/x.log"),
                               ("cc -I/opt/sdk/include x.c", "cc -I~/include x.c"),
                               ("user=ANN.B, joann.box", "user=~, joann.box"),
                               ("peer 203.0.113.7:4770 is 10.1.0.2", "peer <ip>:4770 is 10.1.0.2"),
                               ("peer is 203.0.113.7.", "peer is <ip>."),
                               ("oid 1.2.3.4.5", "oid 1.2.3.4.5"),
                               ("https://example.com/a/b P2P/relay 8/24", "https://example.com/a/b P2P/relay 8/24")):
            self.assertEqual(support_tools.scrub(text), expected)

    def test_the_report_holds_redacted_text_and_no_private_file(self):
        self.identity.write_bytes(ANN)
        for name in ("private/play-disc/default.xbe", "private/play-disc/doa2/voice.afs",
                     "private/play-disc/.recomp-storage/partition1/UDATA/save.dat",
                     "mods/Red Kasumi/costumes/r1.xpr", "private/play-logs/notes.txt"):
            self.write(name, GAME_MEMORY)
        self.write("mods/readme.txt", "not a mod")
        self.write("VERSION", "0.9.0")
        self.write("private/launcher.json", json.dumps({
            "height": 1080, "game_source": "/medical-records.iso", "doa3_source": "D:\\My Games\\doa3.iso",
            "voiceMic": "Ann's AirPods", "recent": ["/srv/ann/doa3.iso"]}))
        for stamp, name, text in (
                (1, "private/play-logs/launcher-1.log", "old launcher"), (1, "private/play-logs/aa.log", "old game"),
                (3, "private/play-logs/launcher-2.log", "exit=1"),
                (2, "private/play-logs/bb.log", "".join(f"line {n}\n" for n in range(400)) + r"xbe E:\DOA\default.xbe")):
            os.utime(self.write(name, text), (stamp, stamp))
        self.write("private/build-logs/old/build.log", "old build")
        os.utime(self.root / "private/build-logs/old", (1, 1))
        self.write("private/build-logs/new/build.log", "x.c:3:1: error: bad\n    3 | sub_0011AFD0();\n      | ^\nstopped")
        self.write("private/build-logs/new/xbe-parser.log", "retail section table")
        self.write("private/play-logs/desync-1-s1-f30-p1-d1.bin", dump())
        self.write("private/play-disc/.recomp-storage/play-logs/desync-2-s1-f30-p1-d1.bin", dump()[:-3])
        path, files = self.report()
        self.assertRegex(path.relative_to(self.root).as_posix(),
                         r"^private/bug-reports/doa2u-bug-report-\d{8}-\d{6}\.zip$")
        self.assertEqual(set(files), {"summary.txt", "play-logs/launcher-2.log", "play-logs/bb.log",
                                      "build-logs/new/build.log", "desync-summary.txt"})
        everything = b"\n".join(files.values())
        for private in (ANN, GAME_MEMORY, GAME_MEMORY.hex().encode(), GAME_MEMORY.hex(" ").encode(), b"My Games",
                        b"medical-records", b"AirPods", b"/srv", b"E:\\", b"sub_0011AFD0", b"r1.xpr",
                        str(self.root).encode()):
            self.assertNotIn(private, everything)
        text = files["summary.txt"].decode()
        for shown in ("Version: 0.9.0", "System: ", "  Red Kasumi", '"game_source": "(set)"',
                      '"doa3_source": "(set)"', '"height": 1080', '"voiceMic": "(set)"', '"~/doa3.iso"'):
            self.assertIn(shown, text)
        self.assertNotIn("readme.txt", text)
        log = files["play-logs/bb.log"].decode().splitlines()
        self.assertEqual((len(log), log[0], log[-1]), (support_tools.TAIL_LINES, "line 251", "xbe ~/default.xbe"))
        self.assertEqual(files["build-logs/new/build.log"].decode(), "x.c:3:1: error: bad\nstopped\n")
        desync = files["desync-summary.txt"].decode()
        for shown in ("private/play-logs/desync-1-s1-f30-p1-d1.bin", "session 00001234, desync at frame 41, 7 rewinds",
                      f"kept spans: 0x1000-{0x1000 + len(GAME_MEMORY):#x}", "frame 30: 0000000000000abc; spans 0000000000005a5a",
                      "desync-2-s1-f30-p1-d1.bin\n  not readable (ValueError)"):
            self.assertIn(shown, desync)

    def test_a_fresh_or_damaged_install_still_reports(self):
        self.assertEqual(set(self.report()[1]), {"summary.txt"})
        self.write("private/launcher.json", "{broken")
        self.assertIn("not readable", support_tools.summary(self.root))
        self.assertIn("source checkout", support_tools.summary(self.root))


if __name__ == "__main__":
    unittest.main()
