# SPDX-License-Identifier: GPL-3.0-or-later
"""The matchmaker's NOTICE: another player's build, and the latest release."""
import os
import struct
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import matchmaker as mm
import test_matchmaker
from test_matchmaker import A_AT, B, B_AT, OTHER_BUILD, connect_body, friend_op_body, live, logon_body, nonce


class NoticeTest(unittest.TestCase):
    def setUp(self):
        # Borrow the suite's helpers without collecting its tests again.
        self.live = test_matchmaker.LiveTest()
        self.live.setUp()
        self.server = self.live.server

    def test_a_connect_to_another_build_says_why_to_the_caller_only(self):
        self.live.logon()
        ina = self.live.logon(B_AT, B, tag=b"AYANE", digest=OTHER_BUILD)[2]
        self.live.put(B_AT)
        def ask():
            return self.live.send(live(mm.CONNECT, connect_body(77, ina)), A_AT, 1.0)
        self.assertEqual(ask(), [(mm.header(58) + nonce(A_AT) + struct.pack(">IB16s", 77, 1, b""), A_AT)])
        self.assertFalse(self.server.live_pairs)
        # A flood of refused CONNECTs meets the same cap as any other.
        self.assertEqual(sum(len(ask()) for _ in range(2 * mm.CONNECTS_PER_SECOND)), mm.CONNECTS_PER_SECOND - 1)

    def test_an_invite_to_another_build_tells_the_host_while_the_friend_is_online(self):
        self.live.logon()
        self.live.logon(B_AT, B, tag=b"AYANE", digest=OTHER_BUILD)
        kid = self.live.put()[2]
        def invite(now):
            return [(packet[5], to) for packet, to in
                    self.live.send(live(mm.FRIEND_OP, friend_op_body(self.live.next_request(), 4, B, kid=kid)), A_AT, now)]
        self.assertEqual(invite(1.0), [(mm.DONE, A_AT), (mm.NOTICE, A_AT)])
        self.server.accounts[B].seen = -mm.LIVE_SECONDS
        self.assertEqual(invite(2.0), [(mm.DONE, A_AT)])

    def test_a_fresh_logon_is_told_the_latest_version_after_its_answer(self):
        self.server.latest_version = "0.9.10"
        def logon(sender, now):
            req, known, issued = self.live.challenge(sender, now=now)
            return self.live.send(live(mm.LOGON, logon_body(req, nonce=issued if known else None)), sender, now)
        first = logon(A_AT, 0.0)
        # LOGGED stays first and unchanged, so a client that ignores kind 58 logs on as before.
        self.assertEqual([packet[5] for packet, _ in first], [mm.LOGGED, mm.NOTICE])
        self.assertEqual(first[1], (mm.header(58) + nonce(A_AT) + struct.pack(">IB16s", 0, 2, b"0.9.10"), A_AT))
        self.assertEqual([packet[5] for packet, _ in logon(A_AT, 5.0)], [mm.LOGGED])  # a heartbeat
        self.assertEqual([packet[5] for packet, _ in logon(B_AT, 6.0)], [mm.LOGGED, mm.NOTICE])  # a new process

    def test_the_latest_version_comes_from_the_environment_then_the_file(self):
        with tempfile.TemporaryDirectory() as folder, \
                mock.patch.object(mm, "__file__", str(Path(folder) / "matchmaker.py")), mock.patch.dict(os.environ):
            os.environ.pop("MATCHMAKER_LATEST_VERSION", None)
            self.assertIsNone(mm.latest_version())
            (Path(folder) / "VERSION").write_text("0.9.2-Alpha\n")
            self.assertEqual(mm.latest_version(), "0.9.2")
            for text, expected in (("v1.0.3", "1.0.3"), ("", None), ("soon", None), ("1.2345678901234567", None)):
                os.environ["MATCHMAKER_LATEST_VERSION"] = text
                self.assertEqual(mm.latest_version(), expected)


if __name__ == "__main__":
    unittest.main()
