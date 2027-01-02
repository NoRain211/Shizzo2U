"""Two games on one title ID must never meet on the matchmaker."""
import struct
import unittest

import matchmaker as mm
import test_matchmaker
from test_matchmaker import (
    A, A_AT, B, B_AT, BUILD, C, C_AT, NO_KID, OTHER_BUILD, attributes, connect_body, find_body, friend_op_body,
    live, search_filters,
)


class CrossTitleTest(unittest.TestCase):
    def test_doa1u_and_doa2u_builds_with_same_title_id_never_cross_match(self):
        # Borrow the suite's helpers without collecting its tests again.
        live_test = test_matchmaker.LiveTest()
        live_test.setUp()
        # DOA1U and DOA2U share Title ID 0x54430006; the 64-hex build digest keeps
        # Quick Match, OptiMatch, FIND, CONNECT, SEARCH_QOS, Friends/invites, CHAT,
        # and DOA TV completely isolated across the two titles.
        doa2u_digest = BUILD
        doa1u_digest = OTHER_BUILD
        live_test.assertEqual(live_test.logon(A_AT, A, digest=doa2u_digest, now=0.0)[1], 0)
        live_test.assertEqual(live_test.logon(B_AT, B, digest=doa1u_digest, now=0.0)[1], 0)
        live_test.assertEqual(live_test.logon(C_AT, C, digest=doa1u_digest, now=0.0)[1], 0)
        # DOA2U hosts with mode=3, DOA1U hosts with mode=1 (as retail session_create writes).
        doa2u_kid = live_test.put(sender=A_AT, attrs=attributes(mode=3), now=0.5)[2]
        doa1u_kid = live_test.put(sender=B_AT, attrs=attributes(mode=1), now=0.6)[2]
        live_test.logon(A_AT, A, digest=doa2u_digest, now=0.65, state=mm.PRESENCE_SESSION | 3, kid=doa2u_kid)
        live_test.logon(B_AT, B, digest=doa1u_digest, now=0.65, state=mm.PRESENCE_SESSION | 3, kid=doa1u_kid)

        # OptiMatch wildcard (mode=any) and Quick Match (mode=1 / mode=3) never cross-list.
        wild = search_filters(None, None, None, 19, 0, None, None)
        qm_doa1u = search_filters(1, None, None, 19, 0, None, None)
        qm_doa2u = search_filters(3, None, None, 19, 0, None, None)
        live_test.assertEqual([row[4][0] for row in live_test.search(C_AT, procedure=2, filters=wild, now=1.0)
                          if row[4] is not None], [doa1u_kid])
        live_test.assertEqual([row[4][0] for row in live_test.search(C_AT, procedure=1, filters=qm_doa1u, now=1.0)
                          if row[4] is not None], [doa1u_kid])
        live_test.assertEqual([row[4][0] for row in live_test.search(C_AT, procedure=1, filters=qm_doa2u, now=1.0)
                          if row[4] is not None], [])
        live_test.assertEqual([row[4][0] for row in live_test.search(A_AT, procedure=2, filters=wild, now=1.0)
                          if row[4] is not None], [])
        live_test.assertEqual([row[4][0] for row in live_test.search(A_AT, procedure=1, filters=qm_doa1u, now=1.0)
                          if row[4] is not None], [])

        # FIND, CONNECT, and SEARCH_QOS reject cross-build sessions and peers.
        found = live_test.row(live_test.one(live(mm.FIND, find_body(live_test.next_request(), doa2u_kid)), C_AT, 1.1, mm.RESULT))[1]
        live_test.assertEqual(found, mm.E_INVALIDARG)
        found_same = live_test.row(live_test.one(live(mm.FIND, find_body(live_test.next_request(), doa1u_kid)), C_AT, 1.15, mm.RESULT))
        live_test.assertEqual((found_same[1], found_same[4][0]), (0, doa1u_kid))
        ina_a = struct.unpack(">I", live_test.server.accounts[A].ina)[0]
        ina_b = struct.unpack(">I", live_test.server.accounts[B].ina)[0]
        live_test.assertEqual(live_test.send(live(mm.CONNECT, connect_body(9000, ina_a)), C_AT, 1.2),
                              [(mm.NOTICE_HEAD + test_matchmaker.nonce(C_AT) + mm.NOTICE_BODY.pack(9000, mm.NOTICE_BUILD_MISMATCH, b""), C_AT)])
        live_test.assertEqual(len(live_test.send(live(mm.CONNECT, connect_body(live_test.next_request(), ina_b)), C_AT, 1.3)), 2)
        probe = bytes((7, 0, 2, 1, 0))
        live_test.assertEqual(live_test.search_qos(C_AT, ina_a, probe, 1.35), [])
        live_test.assertEqual(len(live_test.search_qos(C_AT, ina_b, probe, 1.35)), 1)

        # Friends & invites: A (DOA2U) and C (DOA1U) are friends; C sees A online, never playing/joinable/invited.
        live_test.server.add_friend(A, C)
        live_test.server.add_friend(B, C)
        inv_out = live_test.send(live(mm.FRIEND_OP, friend_op_body(live_test.next_request(), 4, C, kid=doa2u_kid)), A_AT, 1.4)
        # DONE, and the reason to A; no cross-game PUSH.
        live_test.assertEqual([(packet[5], to) for packet, to in inv_out], [(mm.DONE, A_AT), (mm.NOTICE, A_AT)])
        rows_c = {row[3]: row for row in live_test.friends(C_AT, now=1.45)}
        live_test.assertEqual(rows_c[A][5], mm.FRIEND_ONLINE)
        live_test.assertEqual(rows_c[A][7], NO_KID)
        live_test.assertEqual(rows_c[B][5], mm.FRIEND_ONLINE | mm.FRIEND_PLAYING | mm.FRIEND_JOINABLE)
        live_test.assertEqual(rows_c[B][7], doa1u_kid)
        # C cannot accept or answer A's cross-game invite while running DOA1U.
        ans = live_test.done(live_test.one(live(mm.FRIEND_OP, friend_op_body(live_test.next_request(), 6, A, 1, doa2u_kid)),
                                 C_AT, 1.5, mm.DONE))[1]
        live_test.assertEqual(ans, mm.E_INVALIDARG)
        # Even with the stored invite, FIND still hides A's DOA2U session from DOA1U player C.
        found_inv = live_test.row(live_test.one(live(mm.FIND, find_body(live_test.next_request(), doa2u_kid)),
                                      C_AT, 1.55, mm.RESULT))[1]
        live_test.assertEqual(found_inv, mm.E_INVALIDARG)

        # Cross-game CHAT and DOA TV are blocked too.
        chat_res = live_test.done(live_test.one(live(mm.CHAT, mm.CHAT_BODY.pack(live_test.next_request(), doa2u_kid, 2) + b"hi"),
                                      C_AT, 1.6, mm.DONE))[1]
        live_test.assertEqual(chat_res, mm.E_INVALIDARG)
        tv_list_c = live_test.send(live(mm.TV_LIST, mm.TV_LIST_BODY.pack(live_test.next_request())), C_AT, 1.65)
        live_test.assertEqual(len(tv_list_c), 1)
        live_test.assertEqual(mm.TV_ROW_HEAD.unpack_from(tv_list_c[0][0], mm.ASKED - mm.TOKEN)[1:], (0, 0, 1))
        live_test.assertEqual(mm.TV_ROW_BODY.unpack_from(tv_list_c[0][0], mm.ASKED - mm.TOKEN + mm.TV_ROW_HEAD.size)[0],
                         doa1u_kid)
        tv_list_a = live_test.send(live(mm.TV_LIST, mm.TV_LIST_BODY.pack(live_test.next_request())), A_AT, 1.66)
        live_test.assertEqual(len(tv_list_a), 1)
        live_test.assertEqual(mm.TV_ROW_HEAD.unpack_from(tv_list_a[0][0], mm.ASKED - mm.TOKEN)[1:], (0, 0, 0))
        tv_watch = live_test.send(live(mm.TV_WATCH, mm.TV_WATCH_BODY.pack(live_test.next_request(), doa2u_kid,
                                                                     mm.TV_ACTION_WATCH)), C_AT, 1.7)
        live_test.assertEqual(mm.DONE_BODY.unpack_from(tv_watch[0][0], mm.ASKED - mm.TOKEN)[1], mm.E_INVALIDARG)

    def test_an_account_that_changes_build_loses_the_old_builds_session(self):
        live_test = test_matchmaker.LiveTest()
        live_test.setUp()
        for sender, xuid in ((A_AT, A), (B_AT, B), (C_AT, C)):
            live_test.assertEqual(live_test.logon(sender, xuid, now=0.0)[1], 0)
        kid = live_test.put(sender=A_AT, now=0.5)[2]

        def chat(sender, now):
            """The CHAT's result, and who else got the message."""
            out = live_test.send(live(mm.CHAT, mm.CHAT_BODY.pack(live_test.next_request(), kid, 2) + b"hi"), sender, now)
            return (mm.DONE_BODY.unpack_from(out[0][0], mm.ASKED - mm.TOKEN)[1],
                    {to for packet, to in out[1:] if to != sender})

        def invite(xuid, now):
            """How many PUSHes A's invite sends."""
            sent = live_test.send(live(mm.FRIEND_OP, friend_op_body(live_test.next_request(), 4, xuid, kid=kid)), A_AT, now)
            return [packet[5] for packet, _ in sent].count(mm.PUSH)

        live_test.join(B_AT, B, kid, 1.0)
        live_test.members(kid, (A, B), 1.05)
        live_test.assertEqual(chat(B_AT, 1.1), (0, {A_AT}))
        # The same socket logs on again with the other game's build and still claims the session.
        live_test.logon(B_AT, B, digest=OTHER_BUILD, now=1.2, state=mm.PRESENCE_SESSION | 3, kid=kid)
        live_test.assertEqual(chat(B_AT, 1.3), (mm.E_INVALIDARG, set()))
        live_test.assertEqual(chat(A_AT, 1.4), (0, set()))
        # An invite goes by the session's build, not by the one its host has now.
        live_test.logon(A_AT, A, digest=OTHER_BUILD, now=1.5)
        live_test.assertEqual((invite(B, 1.6), invite(C, 1.7)), (0, 1))
        live_test.server.add_friend(A, C)
        row = live_test.friends(C_AT, 1.75)[0]
        live_test.assertEqual((row[5] & mm.FRIEND_RECEIVED_INVITE, row[7]), (mm.FRIEND_RECEIVED_INVITE, kid))
        live_test.assertEqual(chat(A_AT, 1.8), (mm.E_INVALIDARG, set()))


if __name__ == "__main__":
    unittest.main()
