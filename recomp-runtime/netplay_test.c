#include "netplay.h"
#include "netplay_wire.h"

#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#define sleep_ms(ms) Sleep(ms)
#else
#include <unistd.h>
#define sleep_ms(ms) usleep((ms) * 1000u)
#endif

static int failures;

static void check(const char *name, bool passed)
{
    if (!passed) {
        fprintf(stderr, "FAIL %s\n", name);
        ++failures;
    }
}

/* The port the OS gave a socket bound to port 0, in network order; 0 on failure. */
static uint16_t bound_port(const RecompNetplay *net)
{
    struct sockaddr_storage local;
    SocketLength length = (SocketLength)sizeof local;
    if (getsockname((SOCKET)net->socket, (struct sockaddr *)&local, &length) != 0) return 0u;
    RecompNetAddr bound;
    return netplay_addr_from_sockaddr((const struct sockaddr *)&local, &bound) ? bound.port : 0u;
}

static RecompInputGamepad pad(uint16_t buttons, int16_t thumb)
{
    RecompInputGamepad value;
    memset(&value, 0, sizeof value);
    value.buttons = buttons;
    value.analog_buttons[3] = 0xffu;
    value.thumb_ly = thumb;
    return value;
}

/* A session with room for a full history of pads, which a fresh one's rewind window withholds. */
static void open_window(RecompRollbackSession *s)
{
    recomp_rollback_init(s, 0u);
    s->frame = RECOMP_ROLLBACK_WINDOW;
}

int main(void)
{
    static RecompRollbackSession a, b;
    static RecompNetplay net_a, net_b;
    uint8_t packet[RECOMP_NETPLAY_MAX_PACKET];

    recomp_rollback_init(&a, 0u);
    recomp_rollback_init(&b, 0u);
    for (uint16_t i = 0u; i < 5u; ++i) {
        const RecompInputGamepad value = pad(i, (int16_t)(-0x2000 - 1000 * i));
        recomp_rollback_add_local(&a, &value);
    }
    size_t size = recomp_netplay_encode(&net_a, &a, -3, packet);
    check("encode size", size == RECOMP_NETPLAY_HEADER_BYTES + 5u * RECOMP_NETPLAY_RUN_BYTES);
    check("truncated rejected", !recomp_netplay_decode(&net_b, &b, packet, size - 1u));
    packet[0] ^= 1u;
    check("bad magic rejected", !recomp_netplay_decode(&net_b, &b, packet, size));
    packet[0] ^= 1u;
    check("decode", recomp_netplay_decode(&net_b, &b, packet, size));
    check("pads arrive", b.remote_count == 5u && b.remote[4].buttons == 4u &&
        b.remote[4].thumb_ly == -0x2000 - 4000 && b.remote[4].analog_buttons[3] == 0xffu);
    check("advantage arrives", net_b.peer_samples[0] == -3 && net_b.peer_seen);
    check("duplicate ignored", recomp_netplay_decode(&net_b, &b, packet, size) && b.remote_count == 5u);

    // Identical pads travel as one run; mixed and distinct pads round-trip exactly.
    {
        static RecompRollbackSession src, dst, before;
        static RecompNetplay src_net, dst_net;
        // 60 identical pads: one 19-byte run.
        memset(&src_net, 0, sizeof src_net);
        memset(&dst_net, 0, sizeof dst_net);
        open_window(&src);
        open_window(&dst);
        const RecompInputGamepad same = pad(0x30u, -0x3000);
        for (unsigned i = 0u; i < 60u; ++i) recomp_rollback_add_local(&src, &same);
        size = recomp_netplay_encode(&src_net, &src, 0, packet);
        check("identical pads one run", size == RECOMP_NETPLAY_HEADER_BYTES + RECOMP_NETPLAY_RUN_BYTES &&
            packet[20] == 60u && packet[RECOMP_NETPLAY_HEADER_BYTES] == 60u);
        check("identical pads decode", recomp_netplay_decode(&dst_net, &dst, packet, size) &&
            dst.remote_count == 60u && dst.remote[0].buttons == 0x30u && dst.remote[59].buttons == 0x30u &&
            dst.remote[59].thumb_ly == -0x3000 && dst.remote[59].analog_buttons[3] == 0xffu);
        // The next slot still holds an old pad that looks the same; a pad not read yet must not go out.
        src.local[60] = src.local[59];
        size = recomp_netplay_encode(&src_net, &src, 0, packet);
        check("an old pad does not join the run", packet[20] == 60u && packet[RECOMP_NETPLAY_HEADER_BYTES] == 60u);

        // identical, distinct, identical: four runs of 7, 1, 1 and 9.
        memset(&src_net, 0, sizeof src_net);
        memset(&dst_net, 0, sizeof dst_net);
        open_window(&src);
        open_window(&dst);
        const RecompInputGamepad other = pad(0x41u, 0x3000), third = pad(0x41u, 0x3001);
        for (unsigned i = 0u; i < 7u; ++i) recomp_rollback_add_local(&src, &same);
        recomp_rollback_add_local(&src, &other);
        recomp_rollback_add_local(&src, &third);
        for (unsigned i = 0u; i < 9u; ++i) recomp_rollback_add_local(&src, &same);
        size = recomp_netplay_encode(&src_net, &src, 0, packet);
        check("mixed runs size", size == RECOMP_NETPLAY_HEADER_BYTES + 4u * RECOMP_NETPLAY_RUN_BYTES &&
            packet[20] == 18u);
        bool same_pads = recomp_netplay_decode(&dst_net, &dst, packet, size) && dst.remote_count == 18u;
        for (unsigned i = 0u; i < 18u && same_pads; ++i)
            same_pads = memcmp(&dst.remote[i], &src.local[i], sizeof dst.remote[i]) == 0;
        check("mixed runs round-trip", same_pads);

        // A full window of different pads fits the packet and decodes whole.
        memset(&src_net, 0, sizeof src_net);
        memset(&dst_net, 0, sizeof dst_net);
        open_window(&src);
        open_window(&dst);
        for (unsigned i = 0u; i < RECOMP_NETPLAY_MAX_PADS; ++i) {
            const RecompInputGamepad distinct = pad((uint16_t)i, (int16_t)(-0x3000 - (int)i));
            recomp_rollback_add_local(&src, &distinct);
        }
        size = recomp_netplay_encode(&src_net, &src, 0, packet);
        const uint32_t fit = (RECOMP_NETPLAY_MAX_PACKET - RECOMP_NETPLAY_HEADER_BYTES) / RECOMP_NETPLAY_RUN_BYTES;
        check("distinct pads fit the packet", size <= RECOMP_NETPLAY_MAX_PACKET && packet[20] == fit &&
            size == RECOMP_NETPLAY_HEADER_BYTES + fit * RECOMP_NETPLAY_RUN_BYTES);
        check("distinct pads decode", recomp_netplay_decode(&dst_net, &dst, packet, size) &&
            dst.remote_count == fit && dst.remote[fit - 1u].buttons == fit - 1u);
        // The pads that did not fit follow once the peer acknowledges the rest.
        src_net.peer_ack = fit;
        size = recomp_netplay_encode(&src_net, &src, 0, packet);
        check("the rest follows", packet[20] == RECOMP_NETPLAY_MAX_PADS - fit &&
            recomp_netplay_decode(&dst_net, &dst, packet, size) && dst.remote_count == RECOMP_NETPLAY_MAX_PADS);

        // Malformed packets are refused and leave the session as it was.
        open_window(&dst);
        memset(&dst_net, 0, sizeof dst_net);
        memset(&src_net, 0, sizeof src_net);
        open_window(&src);
        for (unsigned i = 0u; i < 3u; ++i) recomp_rollback_add_local(&src, &same);
        recomp_rollback_add_local(&src, &other);
        size = recomp_netplay_encode(&src_net, &src, 0, packet); // runs 3, 1
        const size_t second = RECOMP_NETPLAY_HEADER_BYTES + RECOMP_NETPLAY_RUN_BYTES;
        before = dst;
        uint8_t bad[RECOMP_NETPLAY_MAX_PACKET + 1u];
        bool refused = true;
        memcpy(bad, packet, size);
        bad[RECOMP_NETPLAY_HEADER_BYTES] = 0u; // a zero run
        refused &= !recomp_netplay_decode(&dst_net, &dst, bad, size);
        memcpy(bad, packet, size);
        bad[20] = 5u; // runs add up to less than the count
        refused &= !recomp_netplay_decode(&dst_net, &dst, bad, size);
        bad[20] = 3u; // and to more than it
        refused &= !recomp_netplay_decode(&dst_net, &dst, bad, size);
        bad[20] = 4u;
        bad[second] = 2u; // a run past the count
        refused &= !recomp_netplay_decode(&dst_net, &dst, bad, size);
        memcpy(bad, packet, size);
        refused &= !recomp_netplay_decode(&dst_net, &dst, bad, size - 1u); // truncated run
        refused &= !recomp_netplay_decode(&dst_net, &dst, bad, RECOMP_NETPLAY_HEADER_BYTES + 10u);
        bad[size] = 0u;
        refused &= !recomp_netplay_decode(&dst_net, &dst, bad, size + 1u); // trailing byte
        memcpy(bad + size, packet + RECOMP_NETPLAY_HEADER_BYTES, RECOMP_NETPLAY_RUN_BYTES);
        refused &= !recomp_netplay_decode(&dst_net, &dst, bad, size + RECOMP_NETPLAY_RUN_BYTES); // extra run
        memcpy(bad, packet, size);
        bad[33] ^= 1u; // another version
        refused &= !recomp_netplay_decode(&dst_net, &dst, bad, size);
        memcpy(bad, packet, size);
        memcpy(bad, "D2RB", 4u); // v1 magic must be rejected outright
        refused &= !recomp_netplay_decode(&dst_net, &dst, bad, size);
        // An exact 61-run packet exceeds RECOMP_NETPLAY_MAX_PACKET even though count <= 64.
        uint8_t oversized[RECOMP_NETPLAY_HEADER_BYTES + 61u * RECOMP_NETPLAY_RUN_BYTES];
        memcpy(oversized, packet, RECOMP_NETPLAY_HEADER_BYTES);
        oversized[20] = 61u;
        for (size_t r = 0u; r < 61u; ++r) {
            uint8_t *run = oversized + RECOMP_NETPLAY_HEADER_BYTES + r * RECOMP_NETPLAY_RUN_BYTES;
            memset(run, 0, RECOMP_NETPLAY_RUN_BYTES);
            run[0] = 1u;
        }
        refused &= !recomp_netplay_decode(&dst_net, &dst, oversized, sizeof oversized);
        check("malformed runs refused", refused);
        check("malformed runs change nothing", memcmp(&before, &dst, sizeof dst) == 0 &&
            dst_net.peer_seen == false && dst_net.peer_count == 0u);
        check("the intact packet still decodes", recomp_netplay_decode(&dst_net, &dst, packet, size) &&
            dst.remote_count == 4u && dst.remote[3].thumb_ly == 0x3000);
        // When distinct pads spill past one packet, send stamps only what went out.
        RecompRollbackSession split;
        RecompNetplay split_net;
        open_window(&split);
        memset(&split_net, 0, sizeof split_net);
        split_net.socket = (uintptr_t)INVALID_SOCKET;
        for (uint16_t i = 0u; i < RECOMP_NETPLAY_MAX_PADS; ++i) {
            const RecompInputGamepad g = pad(i, 0);
            recomp_rollback_add_local(&split, &g);
        }
        recomp_netplay_send(&split_net, &split, 0);
        check("split send stamps only emitted pads", split_net.pads_stamped == 60u);
    }

    // The ack trims what the next packet repeats.
    size = recomp_netplay_encode(&net_b, &b, 0, packet);
    check("ack decode", recomp_netplay_decode(&net_a, &a, packet, size) && net_a.peer_ack == 5u);
    check("acked pads not resent",
        recomp_netplay_encode(&net_a, &a, 0, packet) == RECOMP_NETPLAY_HEADER_BYTES);
    check("ack beyond our pads rejected", (packet[8] = 9u, !recomp_netplay_decode(&net_b, &b, packet,
        RECOMP_NETPLAY_HEADER_BYTES)));

    // Desync checks: each packet carries the newest; a side compares the frames it also hashed.
    memset(&net_a, 0, sizeof net_a);
    memset(&net_b, 0, sizeof net_b);
    a.frame = 300u;
    b.local_count = 300u;
    uint64_t mine = 0u;
    size = recomp_netplay_encode(&net_a, &a, 0, packet);
    check("no check yet", recomp_netplay_decode(&net_b, &b, packet, size) && net_b.peer_check_frame == 0u &&
        !recomp_netplay_own_check(&net_b, &mine));
    for (uint32_t frame = 30u; frame <= 300u; frame += 30u)
        recomp_netplay_add_check(&net_a, frame, 0x0123456789abcdefull * frame);
    size = recomp_netplay_encode(&net_a, &a, 0, packet);
    check("check decode", recomp_netplay_decode(&net_b, &b, packet, size) && net_b.peer_check_frame == 300u &&
        net_b.peer_check_hash == 0x0123456789abcdefull * 300u);
    check("peer ahead waits", !recomp_netplay_own_check(&net_b, &mine));
    recomp_netplay_add_check(&net_b, 270u, 0x0123456789abcdefull * 270u);
    recomp_netplay_add_check(&net_b, 300u, 0x0123456789abcdefull * 300u);
    check("same hash", recomp_netplay_own_check(&net_b, &mine) && mine == net_b.peer_check_hash);
    check("older check ignored", (net_a.check_count = 9u, size = recomp_netplay_encode(&net_a, &a, 0, packet),
        recomp_netplay_decode(&net_b, &b, packet, size) && net_b.peer_check_frame == 300u));
    net_b.check_hashes[1] ^= 1u << 20;
    check("desync found", recomp_netplay_own_check(&net_b, &mine) && mine != net_b.peer_check_hash);
    // A check that has left the ring compares with nothing.
    for (uint32_t frame = 330u; frame <= 540u; frame += 30u) recomp_netplay_add_check(&net_b, frame, 0u);
    check("forgotten check", !recomp_netplay_own_check(&net_b, &mine));

    // A desync's per-span hashes travel in a packet of their own and change nothing else.
    {
        const uint64_t spans[RECOMP_NETPLAY_SPANS] = {
            0x0123456789abcdefull, 0xfedcba9876543210ull, 1u, 0x8000000000000000ull,
            0x1122334455667788ull, 0x99aabbccddeeff00ull,
        };
        uint8_t spans_packet[RECOMP_NETPLAY_SPANS_BYTES + 1u];
        const size_t spans_size = recomp_netplay_encode_spans(net_b.session_id, 30u, spans, spans_packet);
        check("spans packet size", spans_size == RECOMP_NETPLAY_SPANS_BYTES && spans_size < RECOMP_NETPLAY_MAX_PACKET);
        const uint32_t peer_frame = net_b.peer_check_frame;
        const uint32_t remote_count = b.remote_count;
        check("truncated spans rejected", !recomp_netplay_decode(&net_b, &b, spans_packet, spans_size - 1u) &&
            net_b.peer_span_frame == 0u);
        check("spans decode", recomp_netplay_decode(&net_b, &b, spans_packet, spans_size) &&
            net_b.peer_span_frame == 30u && memcmp(net_b.peer_spans, spans, sizeof spans) == 0 &&
            net_b.peer_check_frame == peer_frame && b.remote_count == remote_count);
        put32(spans_packet + 8, 0u);
        check("spans of frame 0 rejected", !recomp_netplay_decode(&net_b, &b, spans_packet, spans_size) &&
            net_b.peer_span_frame == 30u);
        put32(spans_packet + 8, b.local_count + RECOMP_ROLLBACK_WINDOW + 1u);
        check("spans past local_count + window rejected",
            !recomp_netplay_decode(&net_b, &b, spans_packet, spans_size) && net_b.peer_span_frame == 30u);
    }

    // session_id filtering (without contact), frame/check/advantage bounds, and budget byte.
    {
        static RecompRollbackSession src, dst;
        static RecompNetplay src_net, dst_net;
        const uint32_t id1 = recomp_netplay_session_id(0x11111111u, 0x22222222u, 0x33333333u, 0u, 5u);
        const uint32_t id2 = recomp_netplay_session_id(0x11111111u, 0x22222222u, 0x33333333u, 1u, 5u);
        check("session id deterministic and distinct per match",
            id1 == recomp_netplay_session_id(0x11111111u, 0x22222222u, 0x33333333u, 0u, 5u) && id1 != id2 &&
            id1 != recomp_netplay_session_id(0x11111112u, 0x22222222u, 0x33333333u, 0u, 5u) &&
            id1 != recomp_netplay_session_id(0x11111111u, 0x22222222u, 0x33333334u, 0u, 5u) &&
            id1 != recomp_netplay_session_id(0x11111111u, 0x22222222u, 0x33333333u, 0u, 6u));

        recomp_rollback_init(&src, 0u);
        recomp_rollback_init(&dst, 0u);
        memset(&src_net, 0, sizeof src_net);
        memset(&dst_net, 0, sizeof dst_net);
        src_net.session_id = id2;
        dst_net.session_id = id1;
        src_net.local_budget = 3u;
        const RecompInputGamepad g = pad(0x12u, 0);
        recomp_rollback_add_local(&src, &g);
        const size_t wrong_sz = recomp_netplay_encode(&src_net, &src, 0, packet);
        check("wrong-session D2R2 dropped and does not count as contact",
            !recomp_netplay_decode(&dst_net, &dst, packet, wrong_sz) &&
            !dst_net.peer_seen && dst_net.contact_ms == 0u && dst.remote_count == 0u && dst_net.peer_budget == 0u);
        uint8_t wrong_by[RECOMP_NETPLAY_GOODBYE_BYTES];
        put32(wrong_by, GOODBYE_MAGIC);
        put32(wrong_by + 4, id2);
        check("wrong-session D2BY dropped",
            !recomp_netplay_decode(&dst_net, &dst, wrong_by, sizeof wrong_by) &&
            !dst_net.peer_left && !dst_net.peer_seen);
        uint8_t wrong_en[RECOMP_NETPLAY_ENDED_BYTES];
        put32(wrong_en, ENDED_MAGIC);
        put32(wrong_en + 4, id2);
        wrong_en[8] = 3u;
        check("wrong-session D2EN dropped",
            !recomp_netplay_decode(&dst_net, &dst, wrong_en, sizeof wrong_en) &&
            !dst_net.peer_ended && dst_net.peer_end_reason == 0u && !dst_net.peer_seen);
        uint8_t wrong_sp[RECOMP_NETPLAY_SPANS_BYTES];
        const uint64_t spans[RECOMP_NETPLAY_SPANS] = {1u, 2u, 3u, 4u, 5u, 6u};
        recomp_netplay_encode_spans(id2, 1u, spans, wrong_sp);
        check("wrong-session D2SP dropped",
            !recomp_netplay_decode(&dst_net, &dst, wrong_sp, sizeof wrong_sp) &&
            dst_net.peer_span_frame == 0u && !dst_net.peer_seen);

        // Matching session_id: budget byte decodes; invalid budget bytes rejected.
        src_net.session_id = id1;
        const size_t ok_sz = recomp_netplay_encode(&src_net, &src, 0, packet);
        packet[38] = 0u;
        check("budget 0 rejected", !recomp_netplay_decode(&dst_net, &dst, packet, ok_sz) && !dst_net.peer_seen);
        packet[38] = 5u;
        check("budget 5 rejected", !recomp_netplay_decode(&dst_net, &dst, packet, ok_sz) && !dst_net.peer_seen);
        packet[38] = 3u;
        check("matching D2R2 decodes with budget",
            recomp_netplay_decode(&dst_net, &dst, packet, ok_sz) && dst_net.peer_seen &&
            dst_net.peer_budget == 3u && dst.remote_count == 1u);

        // Unset local_budget encodes default 2.
        src_net.local_budget = 0u;
        src.frame = 1u;
        const size_t def_sz = recomp_netplay_encode(&src_net, &src, 0, packet);
        check("unset budget sends default 2", packet[38] == RECOMP_NETPLAY_DEFAULT_BUDGET &&
            recomp_netplay_decode(&dst_net, &dst, packet, def_sz) && dst_net.peer_budget == 2u);

        // Out-of-order older or equal-frame packet does not overwrite peer_budget.
        src_net.local_budget = 1u;
        src.frame = 2u;
        const size_t newer_sz = recomp_netplay_encode(&src_net, &src, 0, packet);
        check("newer frame updates budget",
            recomp_netplay_decode(&dst_net, &dst, packet, newer_sz) && dst_net.peer_budget == 1u);
        src_net.local_budget = 4u;
        src.frame = 2u;
        const size_t same_sz = recomp_netplay_encode(&src_net, &src, 0, packet);
        check("equal-frame packet keeps existing budget",
            recomp_netplay_decode(&dst_net, &dst, packet, same_sz) && dst_net.peer_budget == 1u);
        src_net.local_budget = 4u;
        src.frame = 1u;
        const size_t older_sz = recomp_netplay_encode(&src_net, &src, 0, packet);
        check("older out-of-order frame keeps newer budget",
            recomp_netplay_decode(&dst_net, &dst, packet, older_sz) && dst_net.peer_budget == 1u);

        // Frame bound: local_count + window accepted; local_count + window + 1 rejected.
        recomp_rollback_init(&src, 0u);
        recomp_rollback_init(&dst, 0u);
        memset(&src_net, 0, sizeof src_net);
        memset(&dst_net, 0, sizeof dst_net);
        src_net.session_id = dst_net.session_id = id1;
        dst.local_count = 30u;
        src.frame = 30u + RECOMP_ROLLBACK_WINDOW + 1u;
        const size_t high_frame = recomp_netplay_encode(&src_net, &src, 0, packet);
        check("frame past local_count + window rejected",
            !recomp_netplay_decode(&dst_net, &dst, packet, high_frame) && !dst_net.peer_seen && dst_net.peer_frame == 0u);
        src.frame = 30u + RECOMP_ROLLBACK_WINDOW;
        const size_t edge_frame = recomp_netplay_encode(&src_net, &src, 0, packet);
        check("frame at local_count + window accepted",
            recomp_netplay_decode(&dst_net, &dst, packet, edge_frame) && dst_net.peer_frame == 38u);

        // Check frame bounds: > frame or non-check frame below frame rejected; 1, 30*k, and stop (== frame) accepted.
        src.frame = 35u;
        recomp_netplay_add_check(&src_net, 36u, 0x1111u);
        check("check_frame above frame rejected",
            !recomp_netplay_decode(&dst_net, &dst, packet, recomp_netplay_encode(&src_net, &src, 0, packet)) &&
            dst_net.peer_check_frame == 0u);
        recomp_netplay_add_check(&src_net, 17u, 0x2222u);
        check("non-check frame below frame rejected",
            !recomp_netplay_decode(&dst_net, &dst, packet, recomp_netplay_encode(&src_net, &src, 0, packet)) &&
            dst_net.peer_check_frame == 0u);
        recomp_netplay_add_check(&src_net, 1u, 0x3333u);
        check("check_frame 1 accepted",
            recomp_netplay_decode(&dst_net, &dst, packet, recomp_netplay_encode(&src_net, &src, 0, packet)) &&
            dst_net.peer_check_frame == 1u);
        recomp_netplay_add_check(&src_net, 30u, 0x4444u);
        check("check_frame multiple of 30 accepted",
            recomp_netplay_decode(&dst_net, &dst, packet, recomp_netplay_encode(&src_net, &src, 0, packet)) &&
            dst_net.peer_check_frame == 30u);
        recomp_netplay_add_check(&src_net, 35u, 0x5555u);
        check("final stop check_frame == frame accepted",
            recomp_netplay_decode(&dst_net, &dst, packet, recomp_netplay_encode(&src_net, &src, 0, packet)) &&
            dst_net.peer_check_frame == 35u && dst_net.peer_check_hash == 0x5555u);

        // Advantage is clamped to +-RECOMP_ROLLBACK_WINDOW without dropping the packet.
        recomp_rollback_init(&src, 0u);
        recomp_rollback_init(&dst, 0u);
        memset(&src_net, 0, sizeof src_net);
        memset(&dst_net, 0, sizeof dst_net);
        src_net.session_id = dst_net.session_id = id1;
        src.frame = 1u;
        check("positive advantage clamped to +window",
            recomp_netplay_decode(&dst_net, &dst, packet, recomp_netplay_encode(&src_net, &src, 1000, packet)) &&
            dst_net.peer_samples[0] == (int32_t)RECOMP_ROLLBACK_WINDOW);
        src.frame = 2u;
        check("negative advantage clamped to -window",
            recomp_netplay_decode(&dst_net, &dst, packet, recomp_netplay_encode(&src_net, &src, -1000, packet)) &&
            dst_net.peer_samples[1] == -(int32_t)RECOMP_ROLLBACK_WINDOW);
    }

    // A session reset clears the counters and keeps the socket, peer and matchmaker's tokens.
    net_b.socket = 7u;
    net_b.socket_ipv6 = true;
    net_b.peer = recomp_net_addr_from_ipv4(0x0a000102u, 4242u);
    net_b.match.server.port = 5151u;
    net_b.match.nonce[0] = 0x5au;
    net_b.match.cookie[3] = 0xa5u;
    net_b.rtt_known = true;
    net_b.rtt_ms = 31u;
    net_b.peer_left = true;
    net_b.local_samples[2] = 9;
    recomp_netplay_reset_session(&net_b);
    check("reset keeps the route", net_b.socket == 7u && net_b.socket_ipv6 &&
        recomp_net_addr_ipv4(&net_b.peer) == 0x0a000102u && net_b.peer.port == 4242u &&
        net_b.match.server.port == 5151u && net_b.match.nonce[0] == 0x5au &&
        net_b.match.cookie[3] == 0xa5u);
    check("reset clears the session", !net_b.rtt_known && net_b.rtt_ms == 0u && !net_b.peer_left &&
        net_b.local_samples[2] == 0 && net_b.check_count == 0u && net_b.peer_check_frame == 0u &&
        net_b.peer_span_frame == 0u && net_b.session_id == 0u && net_b.peer_budget == 0u &&
        !recomp_netplay_own_check(&net_b, &mine));

    // A session-ended packet carries session_id and reason (9 bytes).
    {
        uint8_t ended[RECOMP_NETPLAY_ENDED_BYTES + 1u] = {0};
        net_b.session_id = 0x12345678u;
        put32(ended, ENDED_MAGIC);
        put32(ended + 4, net_b.session_id);
        ended[8] = 0u;
        check("9-byte ended packet with reason 0", recomp_netplay_decode(&net_b, &b, ended, RECOMP_NETPLAY_ENDED_BYTES) &&
            net_b.peer_ended && net_b.peer_end_reason == 0u);
        ended[8] = 2u;
        check("9-byte ended packet carries its reason",
            recomp_netplay_decode(&net_b, &b, ended, RECOMP_NETPLAY_ENDED_BYTES) && net_b.peer_end_reason == 2u);
        ended[8] = 0u;
        check("a reason-0 copy keeps the prior reason",
            recomp_netplay_decode(&net_b, &b, ended, RECOMP_NETPLAY_ENDED_BYTES) && net_b.peer_end_reason == 2u);
        check("a 4-byte or 10-byte ended packet is malformed",
            !recomp_netplay_decode(&net_b, &b, ended, 4u) &&
            !recomp_netplay_decode(&net_b, &b, ended, RECOMP_NETPLAY_ENDED_BYTES + 1u));
        recomp_netplay_reset_session(&net_b);
        check("reset clears the reason", !net_b.peer_ended && net_b.peer_end_reason == 0u);
    }

    const uint64_t interval_ns = 1000000000u / 60u;
    // Sub-frame sync: nothing before 16 samples on both sides, then a lead past a quarter frame.
    {
        enum { M = RECOMP_NETPLAY_MICRO_SYNC_FRAMES };
        static RecompNetplay sub;
        const uint64_t half = interval_ns / 2u;
        uint64_t early = 0u;
        memset(&sub, 0, sizeof sub);
        sub.peer_count = M;
        for (unsigned i = 0u; i < M - 1u; ++i) early += recomp_netplay_sync_slew(&sub, 1, interval_ns);
        check("no sync before 16 local samples", early == 0u);
        memset(&sub, 0, sizeof sub);
        for (unsigned i = 0u; i < M; ++i) early += recomp_netplay_sync_slew(&sub, 1, interval_ns);
        sub.peer_count = M - 1u;
        early += recomp_netplay_sync_slew(&sub, 1, interval_ns);
        check("no sync before 16 peer samples", early == 0u);
        // One advantage over 16 frames is half a frame of lead: 8 steps to drain, then 16 + 8 frames of cooldown.
        memset(&sub, 0, sizeof sub);
        sub.peer_count = M;
        uint64_t lead = 0u, during = 0u;
        for (unsigned i = 0u; i < M; ++i) lead += recomp_netplay_sync_slew(&sub, 1, interval_ns);
        check("sub-frame lead is half a frame", lead == half && sub.cooldown == M + 8u);
        for (unsigned i = 0u; i < M + 8u; ++i) during += recomp_netplay_sync_slew(&sub, 1, interval_ns);
        check("cooldown holds the lead", during == 0u && sub.cooldown == 0u);
        // A lead under a quarter frame is ignored: 7 of 16 samples is 7/32 of a frame.
        memset(&sub, 0, sizeof sub);
        sub.peer_count = M;
        uint64_t dead = 0u;
        for (unsigned i = 0u; i < M; ++i) dead += recomp_netplay_sync_slew(&sub, i < 7u ? 1 : 0, interval_ns);
        check("quarter-frame deadband", dead == 0u && sub.cooldown == 0u);
        // Behind the peer never syncs.
        memset(&sub, 0, sizeof sub);
        sub.peer_count = M;
        for (unsigned i = 0u; i < M; ++i) sub.peer_samples[i] = 1;
        uint64_t behind = 0u;
        for (unsigned i = 0u; i < M; ++i) behind += recomp_netplay_sync_slew(&sub, 0, interval_ns);
        check("behind peer never syncs", behind == 0u && sub.cooldown == 0u);
        // An extreme advantage caps at the rollback window, even at a very long interval.
        const uint64_t caps[] = {interval_ns, UINT64_MAX / 8u};
        bool capped = true;
        for (size_t c = 0u; c < sizeof caps / sizeof *caps; ++c) {
            memset(&sub, 0, sizeof sub);
            sub.peer_count = M;
            uint64_t cap_lead = 0u;
            for (unsigned i = 0u; i < M; ++i) cap_lead += recomp_netplay_sync_slew(&sub, 100000, caps[c]);
            capped = capped && cap_lead == (uint64_t)RECOMP_ROLLBACK_WINDOW * caps[c];
        }
        check("extreme advantage caps at the window", capped);
        // UINT64_MAX interval saturates without wrap or divide-by-zero.
        memset(&sub, 0, sizeof sub);
        sub.peer_count = M;
        uint64_t max_lead = 0u;
        for (unsigned i = 0u; i < M; ++i) max_lead += recomp_netplay_sync_slew(&sub, 100000, UINT64_MAX);
        check("UINT64_MAX interval saturates cleanly", max_lead == UINT64_MAX && sub.cooldown == M + 16u);
        memset(&sub, 0, sizeof sub);
        sub.peer_count = M;
        check("zero interval never syncs", recomp_netplay_sync_slew(&sub, 1, 0u) == 0u);
    }
    // Micro slew: half a frame banks, then drains in 1/16-frame steps and no more.
    {
        uint64_t micro = 0u, micro_total = 0u, first = 0u;
        const uint64_t half = interval_ns / 2u;
        for (unsigned i = 0u; i < 8u; ++i) {
            const uint64_t step = recomp_netplay_micro_slew_step(&micro, i == 0u ? half : 0u, interval_ns);
            if (i == 0u) first = step;
            micro_total += step;
        }
        check("half a frame drains in 1/16-frame steps", first == (interval_ns + 15u) / 16u &&
            micro_total == half && micro == 0u);
        check("micro slew: no interval, nothing banked", recomp_netplay_micro_slew_step(&micro, 5u, 0u) == 0u &&
            micro == 0u);
        check("micro slew step never zero", recomp_netplay_micro_slew_step(&micro, 1u, 1u) == 1u && micro == 0u);
        micro = UINT64_MAX - 2u;
        const uint64_t max_chunk = UINT64_MAX / RECOMP_NETPLAY_MICRO_SLEW_DIV +
            (UINT64_MAX % RECOMP_NETPLAY_MICRO_SLEW_DIV != 0u);
        check("micro slew saturates at UINT64_MAX",
            recomp_netplay_micro_slew_step(&micro, 10u, UINT64_MAX) == max_chunk &&
            micro == UINT64_MAX - max_chunk);
    }

    // The default 2-frame hidden budget with no jitter: the other side predicts at most two frames.
    check("near peer no delay", recomp_netplay_input_delay_for(0u, 0u, 2u) == 0u &&
        recomp_netplay_input_delay_for(33u, 0u, 2u) == 0u);
    check("delay by round trip", recomp_netplay_input_delay_for(34u, 0u, 2u) == 1u &&
        recomp_netplay_input_delay_for(100u, 0u, 2u) == 2u && recomp_netplay_input_delay_for(101u, 0u, 2u) == 3u);
    check("far peer delay", recomp_netplay_input_delay_for(166u, 0u, 2u) == 4u &&
        recomp_netplay_input_delay_for(167u, 0u, 2u) == 5u && recomp_netplay_input_delay_for(305u, 0u, 4u) == 7u);
    check("delay capped", recomp_netplay_input_delay_for(500u, 0u, 2u) == RECOMP_ROLLBACK_WINDOW &&
        recomp_netplay_input_delay_for(UINT32_MAX, 0u, 2u) == RECOMP_ROLLBACK_WINDOW);
    check("jitter raises the delay", recomp_netplay_input_delay_for(20u, 15u, 2u) == 1u &&
        recomp_netplay_input_delay_for(20u, 0u, 2u) == 0u);
    check("jitter adds at most two frames", recomp_netplay_input_delay_for(100u, 75u, 2u) == 4u &&
        recomp_netplay_input_delay_for(0u, 500u, 2u) == 1u && recomp_netplay_input_delay_for(200u, 34u, 2u) == 7u);
    check("hidden budget scales the delay", recomp_netplay_input_delay_for(50u, 0u, 1u) == 2u &&
        recomp_netplay_input_delay_for(50u, 0u, 2u) == 1u && recomp_netplay_input_delay_for(50u, 0u, 3u) == 0u &&
        recomp_netplay_input_delay_for(50u, 0u, 0u) == 3u);
    check("delay for saturates without overflow", recomp_netplay_input_delay_for(UINT32_MAX, UINT32_MAX, 2u) == RECOMP_ROLLBACK_WINDOW &&
        recomp_netplay_input_delay_for(900u, 100u, 2u) == RECOMP_ROLLBACK_WINDOW && recomp_netplay_input_delay_for(0u, 0u, UINT32_MAX) == 0u);
    // Lockstep: every pad is sent ahead by half the round trip plus a frame.
    check("lockstep delay", recomp_netplay_lockstep_delay(0u) == 1u && recomp_netplay_lockstep_delay(15u) == 2u &&
        recomp_netplay_lockstep_delay(33u) == 2u && recomp_netplay_lockstep_delay(34u) == 3u &&
        recomp_netplay_lockstep_delay(100u) == 4u);
    check("lockstep delay capped", recomp_netplay_lockstep_delay(500u) == RECOMP_ROLLBACK_WINDOW &&
        recomp_netplay_lockstep_delay(UINT32_MAX) == RECOMP_ROLLBACK_WINDOW);
    // RECOMP_ROLLBACK_DELAY: a plain number fixes it, capped at the window;
    // negative or malformed text keeps the adaptive delay.
    uint32_t override = 2u;
    check("delay override", recomp_netplay_parse_delay("3", &override) && override == 3u);
    check("delay override capped",
        recomp_netplay_parse_delay("20", &override) && override == RECOMP_ROLLBACK_WINDOW);
    override = 2u;
    check("delay override refused", !recomp_netplay_parse_delay("abc", &override) && override == 2u &&
        !recomp_netplay_parse_delay("-1", &override) && override == 2u &&
        !recomp_netplay_parse_delay("6x", &override) && override == 2u &&
        !recomp_netplay_parse_delay("", &override) && override == 2u &&
        !recomp_netplay_parse_delay("99999999999999999999", &override) && override == 2u);
    check("delay override zero", recomp_netplay_parse_delay("0", &override) && override == 0u);

    // The local pad is read once per frame; a larger delay opens neutral slots.
    {
        RecompRollbackSession d;
        recomp_rollback_init(&d, 0u);
        unsigned reads = 0u;
        uint32_t delay = 0u;
        for (uint32_t frame = 0u; frame < 6u; ++frame) {
            if (frame == 3u) delay = 2u;
            while (recomp_rollback_local_due(&d, delay)) {
                recomp_rollback_add_local(&d, &(RecompInputGamepad){.buttons = (uint16_t)(100u + ++reads)});
            }
            if (frame == 3u)
                check("delay opens neutral slots", d.local_count == 6u && d.local[4].buttons == 0u && d.local[5].buttons == 104u);
            d.frame = frame + 1u;
        }
        check("one local read per frame", reads == 6u && d.local[2].buttons == 103u && d.local[3].buttons == 0u && d.local[7].buttons == 106u);
    }

    // A peer frame is sampled once, however many packets repeat it.
    recomp_rollback_init(&a, 0u);
    memset(&net_a, 0, sizeof net_a);
    a.frame = 3u;
    size = recomp_netplay_encode(&net_a, &a, 6, packet);
    memset(&net_b, 0, sizeof net_b);
    recomp_rollback_init(&b, 0u);
    for (int i = 0; i < 5; ++i) recomp_netplay_decode(&net_b, &b, packet, size);
    check("one sample per peer frame", net_b.peer_count == 1u && net_b.peer_samples[0] == 6);

    // Round trip jitter: the first ack sets the round trip with none, and a later one that differs adds some.
    {
        static RecompRollbackSession sender, receiver;
        static RecompNetplay snd, rx;
        recomp_rollback_init(&sender, 0u);
        recomp_rollback_init(&receiver, 0u);
        const RecompInputGamepad value = pad(5, 0);
        for (uint16_t i = 0u; i < 2u; ++i) recomp_rollback_add_local(&receiver, &value);
        // Contact at 0 so both pads count; pad 1 was sent 100 ms ago, pad 2 160 ms ago.
        const uint64_t jitter_now = netplay_now_ms();
        rx.peer_seen = true;
        rx.pads_stamped = 2u;
        rx.pad_sent_ms[0] = jitter_now - 100u;
        rx.pad_sent_ms[1] = jitter_now - 160u;
        recomp_rollback_add_remote(&sender, &value); /* the peer holds our pad 1: ack 1 */
        size_t size_one = recomp_netplay_encode(&snd, &sender, 0, packet);
        check("first ack sets the round trip with no jitter", recomp_netplay_decode(&rx, &receiver, packet, size_one) &&
            rx.rtt_known && rx.rtt_jitter_ms == 0u);
        recomp_rollback_add_remote(&sender, &value); /* and pad 2: ack 2 */
        size_one = recomp_netplay_encode(&snd, &sender, 0, packet);
        check("a differing ack moves the jitter", recomp_netplay_decode(&rx, &receiver, packet, size_one) &&
            rx.rtt_jitter_ms > 0u);
        recomp_netplay_reset_session(&rx);
        check("reset clears the jitter", rx.rtt_jitter_ms == 0u && !rx.rtt_known);
        // Round trips that alternate between 50 and 56 ms: about 53 ms, with 3 ms of jitter.
        recomp_rollback_init(&sender, 0u);
        recomp_rollback_init(&receiver, 0u);
        rx.peer_seen = true;
        for (uint32_t i = 0u; i < 50u; ++i) {
            recomp_rollback_add_local(&receiver, &value);
            recomp_rollback_add_remote(&sender, &value);
            rx.pads_stamped = i + 1u;
            rx.pad_sent_ms[i] = netplay_now_ms() - (i % 2u != 0u ? 56u : 50u);
            size_one = recomp_netplay_encode(&snd, &sender, 0, packet);
            recomp_netplay_decode(&rx, &receiver, packet, size_one);
        }
        check("small jitter counts", rx.rtt_samples == 50u && rx.rtt_ms >= 52u && rx.rtt_ms <= 55u &&
            rx.rtt_jitter_ms >= 2u && rx.rtt_jitter_ms <= 4u);
    }

    // Real sockets on loopback: pads cross both ways.
    recomp_rollback_init(&a, 0u);
    recomp_rollback_init(&b, 0u);
    check("listen a", recomp_netplay_listen(&net_a, 0u));
    check("listen b", recomp_netplay_listen(&net_b, 0u));
    net_a.peer = recomp_net_addr_from_ipv4(htonl(INADDR_LOOPBACK), bound_port(&net_b));
    net_b.peer = recomp_net_addr_from_ipv4(htonl(INADDR_LOOPBACK), bound_port(&net_a));
    check("ephemeral ports", net_a.peer.port != 0u && net_b.peer.port != 0u);
    const RecompInputGamepad seven = pad(7u, 0), nine = pad(9u, 0);
    recomp_rollback_add_local(&a, &seven);
    recomp_rollback_add_local(&b, &nine);
    for (unsigned tries = 0u; tries < 200u && (a.remote_count == 0u || b.remote_count == 0u); ++tries) {
        recomp_netplay_send(&net_a, &a, 0);
        recomp_netplay_send(&net_b, &b, 0);
        sleep_ms(5u);
        recomp_netplay_receive(&net_a, &a);
        recomp_netplay_receive(&net_b, &b);
    }
    check("socket pads", a.remote_count == 1u && a.remote[0].buttons == 9u &&
        b.remote_count == 1u && b.remote[0].buttons == 7u);
    // Pads first sent before contact time the other side's start, not the round trip.
    check("no round trip before contact", !net_a.rtt_known && !net_b.rtt_known);
    recomp_rollback_add_local(&a, &seven);
    recomp_rollback_add_local(&b, &nine);
    for (int i = 0; i < 50 && !(net_a.rtt_known && net_b.rtt_known); ++i) {
        recomp_netplay_send(&net_a, &a, 0);
        recomp_netplay_send(&net_b, &b, 0);
        sleep_ms(5u);
        recomp_netplay_receive(&net_a, &a);
        recomp_netplay_receive(&net_b, &b);
    }
    check("round trip", net_a.rtt_known && net_b.rtt_known && net_a.rtt_ms < 1000u && net_b.rtt_ms < 1000u);
    check("no goodbye yet", !net_a.peer_left && !net_b.peer_left);
    recomp_netplay_send_goodbye(&net_b, false, 3u);
    for (int i = 0; i < 50 && !net_a.peer_ended; ++i) {
        sleep_ms(5u);
        recomp_netplay_receive(&net_a, &a);
    }
    check("a failed session's goodbye is not a leave", net_a.peer_ended && !net_a.peer_left);
    sleep_ms(20u);
    recomp_netplay_receive(&net_a, &a);
    /* The 4-byte copies older runners read follow the reason without clearing it. */
    check("a failed session's goodbye says why", net_a.peer_end_reason == 3u);
    recomp_netplay_send_goodbye(&net_b, true, 0u);
    for (int i = 0; i < 50 && !net_a.peer_left; ++i) {
        sleep_ms(5u);
        recomp_netplay_receive(&net_a, &a);
    }
    check("goodbye arrives", net_a.peer_left && a.remote_count == 2u);
    recomp_netplay_close(&net_a);
    recomp_netplay_close(&net_b);

    // The dual-stack socket reaches an IPv6 peer too: pads cross on ::1.
    recomp_rollback_init(&a, 0u);
    recomp_rollback_init(&b, 0u);
    check("listen a again", recomp_netplay_listen(&net_a, 0u));
    check("listen b again", recomp_netplay_listen(&net_b, 0u));
    if (net_a.socket_ipv6 && net_b.socket_ipv6) {
        RecompNetAddr loopback6;
        memset(&loopback6, 0, sizeof loopback6);
        loopback6.family = 6u;
        loopback6.bytes[15] = 1u;
        net_a.peer = net_b.peer = loopback6;
        net_a.peer.port = bound_port(&net_b);
        net_b.peer.port = bound_port(&net_a);
        recomp_rollback_add_local(&a, &seven);
        recomp_rollback_add_local(&b, &nine);
        for (unsigned tries = 0u; tries < 200u && (a.remote_count == 0u || b.remote_count == 0u); ++tries) {
            recomp_netplay_send(&net_a, &a, 0);
            recomp_netplay_send(&net_b, &b, 0);
            sleep_ms(5u);
            recomp_netplay_receive(&net_a, &a);
            recomp_netplay_receive(&net_b, &b);
        }
        check("IPv6 socket pads", a.remote_count == 1u && a.remote[0].buttons == 9u &&
            b.remote_count == 1u && b.remote[0].buttons == 7u);
    } else {
        puts("SKIP netplay over IPv6: no dual-stack socket");
    }
    recomp_netplay_close(&net_a);
    recomp_netplay_close(&net_b);

    // A dual-stack socket's IPv4 sender, ::ffff:10.0.1.2, is plain IPv4.
    {
        struct sockaddr_in6 mapped;
        memset(&mapped, 0, sizeof mapped);
        mapped.sin6_family = AF_INET6;
        mapped.sin6_port = htons(1000u);
        static const uint8_t mapped_bytes[16] = {0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0xffu, 0xffu, 10u, 0u, 1u, 2u};
        memcpy(&mapped.sin6_addr, mapped_bytes, sizeof mapped_bytes);
        const RecompNetAddr want = recomp_net_addr_from_ipv4(htonl(0x0a000102u), htons(1000u));
        RecompNetAddr seen;
        check("a mapped sender is IPv4", netplay_addr_from_sockaddr((const struct sockaddr *)&mapped, &seen) &&
            recomp_net_addr_equal(&seen, &want));
        RecompNetAddr resolved;
        check("an IPv4 literal resolves to IPv4", recomp_netplay_resolve_addr("127.0.0.1", &resolved) &&
            resolved.family == 4u && recomp_net_addr_ipv4(&resolved) == htonl(INADDR_LOOPBACK));
        check("an IPv6 literal resolves to IPv6", recomp_netplay_resolve_addr("::1", &resolved) &&
            resolved.family == 6u && resolved.bytes[15] == 1u && resolved.bytes[0] == 0u);
    }

    static const char *const allowed[] = {"PLAYER1", "Ayane", "Raccoon", "Tycoon", "Spice", "Nigeria",
        "Homer", "Pakistan", "Hayabusa 2", "Nazir", "Maryann", "Fascia", "Heilman", "Kasumi1988",
        "Shelby88", ""};
    for (size_t i = 0u; i < sizeof allowed / sizeof *allowed; ++i)
        check(allowed[i], !recomp_netplay_name_banned(allowed[i]));
    static const char *const banned[] = {"N1GG3R", "xX_n i g g a_Xx", "f4g", "FAGS", "FAG123", "Tr4nny",
        "c00n", "Dyke_99", "niiiggggerrr", "\xc3\xa9" "faggot", "1488", "14_88", "Kasumi14 88", "H1TL3R",
        "Sieg Heil", "N4ZI", "Nazis", "xXneonaziXx", "Fascist", "facist", "WhitePower", "kkk_lord",
        "Aryan", "HH88"};
    for (size_t i = 0u; i < sizeof banned / sizeof *banned; ++i)
        check(banned[i], recomp_netplay_name_banned(banned[i]));
    char longName[300];
    memset(longName, 'a', sizeof longName - 1u);
    longName[sizeof longName - 1u] = 0;
    check("too long to check", recomp_netplay_name_banned(longName));

    static const struct { const char *name, *plain; } plain_names[] = {
        {"\xce\x9d\xce\x98\xd0\xaf\xce\x91\xce\x99\xd0\x98", "NORAIN"}, /* Greek and Cyrillic */
        {"\xce\x9d\xce\xb8\xd0\xaf\xce\x91\xce\x99\xce\x9d", "NoRAIN"},
        {"\xe2\x98\x85" "Jos\xc3\xa9" "\xe2\x98\x85", "Jose"},              /* stars, e acute */
        {"\xef\xbc\xaeO", "NO"},                                         /* full-width N */
        {"\xe3\x81\x82\xf0\x9f\x98\x80\xc3\xb7", ""},                      /* kana, an emoji, a division sign */
        {"\xce" "A\xff", "A"},                                           /* broken UTF-8 */
        {"~No Rain_99~", "~No Rain_99~"},
        {"ABCDEFGHIJKLMNOPQRS", "ABCDEFGHIJKLMNO"},
    };
    for (size_t i = 0u; i < sizeof plain_names / sizeof *plain_names; ++i) {
        char plain[16];
        recomp_netplay_plain_name(plain_names[i].name, plain, sizeof plain);
        check(plain_names[i].name, strcmp(plain, plain_names[i].plain) == 0);
    }
    /* Not in the lists above: tools/matchmaker.py checks those too, and only ever gets ASCII. */
    check("a Cyrillic look-alike is banned", recomp_netplay_name_banned("\xd0\x9dITL\xd0\x95R"));
    check("a Greek look-alike is banned", recomp_netplay_name_banned("N\xce\x91ZI"));
    check("an overlong NUL hides nothing", recomp_netplay_name_banned("\xc0\x80" "HITLER") &&
        recomp_netplay_name_banned("\xf0\x80\x80\x80" "HITLER"));
    check("a stylised name is allowed", !recomp_netplay_name_banned(plain_names[0].name));
    static const uint8_t wide_banned[] = {'N', 0, 0x91, 3, 'Z', 0, 'I', 0, 0, 0, 'x', 0};
    check("a wide look-alike is banned", recomp_netplay_wide_name_banned(wide_banned, 6u));
    static const uint8_t wide_cut[] = {'O', 0, 'K', 0, 0, 0, 'N', 0, 'A', 0, 'Z', 0, 'I', 0};
    check("a wide name ends at its NUL", !recomp_netplay_wide_name_banned(wide_cut, 7u));
    check("a wide name ends at its count", !recomp_netplay_wide_name_banned(wide_banned, 3u));

    static const char *const chat_allowed[] = {
        "gg wp!", "great hit, leroy!", "nice counter bro", "ok k k", "round 14, 880 damage",
        "14 hits and 88 left", "i like raccoons and spiced tea", "hello from nigeria and pakistan",
        "Kasumi1988 vs Hayabusa", "that was a classic match", ""};
    for (size_t i = 0u; i < sizeof chat_allowed / sizeof *chat_allowed; ++i)
        check(chat_allowed[i], !recomp_netplay_chat_banned(chat_allowed[i]));
    static const char *const chat_banned[] = {
        "you are a nigger", "n i g g e r", "ni gg er", "f a g", "f a g s", "k k k", "sieg heil",
        "white power!", "gas the jews", "blood and honor", "14 88", "1 4 8 8", "14 words", "1 4 words",
        "h h 8 8", "6 m w e", "go away f4gg0t", "tr4nny", "shut up n4zi", "xX n i g g a Xx",
        "chi nk", "naz i", "xni gg er", "porch monkey", "f a g g o t s"};
    for (size_t i = 0u; i < sizeof chat_banned / sizeof *chat_banned; ++i)
        check(chat_banned[i], recomp_netplay_chat_banned(chat_banned[i]));
    check("chat too long to check", recomp_netplay_chat_banned(longName));

    if (failures != 0) return 1;
    puts("PASS netplay carries pads, acks, advantage and goodbyes over UDP and screens names");
    return 0;
}
