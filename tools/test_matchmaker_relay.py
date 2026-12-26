# SPDX-License-Identifier: GPL-3.0-or-later
"""Relay budget tests for tools/matchmaker.py (split out to stay under public-export's file cap)."""
import pathlib
import struct
import sys
import unittest

TOOLS = pathlib.Path(__file__).resolve().parent
if str(TOOLS) not in sys.path:
    sys.path.insert(0, str(TOOLS))

import matchmaker as mm
import test_matchmaker as tm


class RelayBudgetTest(unittest.TestCase):
    def setUp(self):
        self.harness = tm.LiveTest()
        self.harness.setUp()

    def test_relayed_fighter_keeps_fight_packets_under_seven_voice_listeners_and_spectators(self):
        # One relayed fighter (A) in an 8-player lobby: 1 opponent (B), 6 spectators (S1..S6),
        # 7 voice listeners (50 pkt/s each = 350), 6 spectator streams (12 pkt/s each = 72),
        # and 120 fight rollback packets = 542 pkt/s (past the old 500/s total cap).
        h = self.harness
        h.logon(tm.A_AT, tm.A, now=0.0)
        h.put(now=0.0)  # A hosts
        ina_a = struct.unpack(">I", h.server.accounts[tm.A].ina)[0]
        peers = []
        for idx in range(7):
            proof = bytes((0x40 + idx,)) * 32
            xuid = mm.xuid_of(proof)
            tm.PROOFS[xuid] = proof
            at = (f"198.51.100.{20 + idx}", 5000 + idx)
            h.logon(at, xuid, tag=f"P{idx}".encode("ascii"), now=0.0)
            h.send(tm.live(mm.CONNECT, tm.connect_body(h.next_request(), ina_a)), at, 0.0)
            peers.append(struct.unpack(">I", h.server.accounts[xuid].ina)[0])
        opponent = peers[0]
        spectators = peers[1:]
        fight_pkt = tm.live_relaying(opponent, version=1, payload=b"D2R2" + bytes(40))
        opus_pkts = [tm.live_relaying(p, version=4, payload=bytes((1, 0, 1)) + b"opus") for p in peers]
        xhv_pkt = tm.live_relaying(opponent, version=1, payload=bytes((12, 0, 7, 1)) + bytes(10))
        spec_pkts = [tm.live_relaying(s, version=1, payload=bytes((24, 0, 16)) + bytes(24)) for s in spectators]

        # Realistic interleaved 1 s burst: 120 fight, 350 Opus voice, 72 spectator msg10 (542 total).
        fight_forwarded = 0
        bulk_forwarded = 0
        for tick in range(120):
            if tick < 50:
                for pkt in opus_pkts:
                    bulk_forwarded += len(h.send(pkt, tm.A_AT, 1.0))
            if tick < 12:
                for pkt in spec_pkts:
                    bulk_forwarded += len(h.send(pkt, tm.A_AT, 1.0))
            fight_forwarded += len(h.send(fight_pkt, tm.A_AT, 1.0))
        self.assertEqual(fight_forwarded, 120)
        self.assertGreater(bulk_forwarded, 0)

        # Next second: flood voice (Opus + XHV) and spectator packets first, then send a full
        # per-pair fight burst (250). Fight packets must never lose against bulk packets, and
        # total packets forwarded from one address must stay tightly bounded.
        flood_bulk = 0
        for _ in range(60):
            for pkt in opus_pkts:
                flood_bulk += len(h.send(pkt, tm.A_AT, 2.5))
        for _ in range(20):
            for pkt in spec_pkts:
                flood_bulk += len(h.send(pkt, tm.A_AT, 2.5))
            flood_bulk += len(h.send(xhv_pkt, tm.A_AT, 2.5))
        burst_fight = sum(len(h.send(fight_pkt, tm.A_AT, 2.5)) for _ in range(mm.RELAY_PER_SECOND))
        self.assertEqual(burst_fight, mm.RELAY_PER_SECOND)
        self.assertLessEqual(flood_bulk + burst_fight, mm.RELAY_PER_ADDRESS)
        self.assertLessEqual(mm.RELAY_PER_ADDRESS, 600)


if __name__ == "__main__":
    unittest.main()
