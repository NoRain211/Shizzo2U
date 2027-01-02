/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "live_match_setup.h"

#include "game_state.h"
#include "kernel_abi.h"
#include "live_fight_rules.h"
#include "live_transport.h"
#include "netplay_wire.h"

#include <stdio.h>
#include <string.h>

enum {
    BATTLE_GAME_MODE = 0x0087cfa0u, MODE_TEAM = 8u,
    GAME_TAG_MATCH = 0x0087d49du,
    STAGE_SLOT = 0x008783a9u, STAGE_IDS = 0x0087cfa4u, /* g_stage_ids[g_stage_slot] is the fight's */
    SIDE_FIGHTER = 0x0087ae31u, SIDE_STRIDE = 0x94u,   /* the side record's character, then costume */
    LIST_CHARACTERS = 0x0087ae0cu, LIST_COSTUMES = 0x0087d24cu, /* 7 places a side */
    PICK_CHARACTERS = 0x00855bf4u, PICK_COSTUMES = 0x0087d3b8u, /* g_player_picks, g_player_pick_costumes */
    PLACES = 7u,
    ROSTERS = 0x0087ad3cu, ROSTER_STRIDE = 0x16u, /* a team's size, 7 characters, 7 costumes */
    HEADER_SINGLE = 0x00f09668u, HEADER_TAG = 0x00f1abf8u, /* what spectators are told to load */
    LOCKSTEP_FLAGS = 0x00f0a548u, LOCKSTEP_LOST = 0x80000001u,
    TASK_YIELD = 0x000fa3d0u, /* cdecl, 1 argument: frames */
    CHARACTERS = 25u, COSTUMES = 128u, STAGES = 64u, /* ids the game's tables and the added outfits reach */
    SEND_AGAIN_MS = 50u, WAIT_MS = 15000u, /* a stalled session's grace (netplay_session.cpp) */
};

static uint8_t *byte_at(uint32_t address) { return recomp_memory(address, 1u); }

static unsigned places(const RecompLiveMatchSetup *setup) { return setup->tag != 0u ? 2u : 1u; }

void recomp_live_match_setup_read(RecompLiveMatchSetup *out)
{
    *out = (RecompLiveMatchSetup){.mode = *byte_at(BATTLE_GAME_MODE), .tag = *byte_at(GAME_TAG_MATCH),
        .stage = *byte_at(STAGE_IDS + (*byte_at(STAGE_SLOT) & 1u))};
    for (uint32_t side = 0u; side < 2u; ++side)
        for (uint32_t place = 0u; place < places(out); ++place) {
            /* Where the load (0xcb3e0) takes each kind of fight's fighters from. */
            uint32_t character = SIDE_FIGHTER + side * SIDE_STRIDE, costume = character + 1u;
            if (out->tag != 0u) {
                character = LIST_CHARACTERS + side * PLACES + place;
                costume = LIST_COSTUMES + side * PLACES + place;
            } else if (out->mode == MODE_TEAM) {
                character = ROSTERS + side * ROSTER_STRIDE + 1u;
                costume = character + PLACES;
            }
            out->picks[side][place][0] = *byte_at(character);
            out->picks[side][place][1] = *byte_at(costume);
        }
}

static void apply(const RecompLiveMatchSetup *setup)
{
    const uint32_t header = setup->tag != 0u ? HEADER_TAG : HEADER_SINGLE;
    for (uint32_t side = 0u; side < 2u; ++side) {
        memcpy(recomp_memory(SIDE_FIGHTER + side * SIDE_STRIDE, 2u), setup->picks[side][0], 2u);
        for (uint32_t place = 0u; place < places(setup); ++place) {
            const uint8_t *pick = setup->picks[side][place];
            const uint32_t at = side * PLACES + place;
            *byte_at(LIST_CHARACTERS + at) = *byte_at(PICK_CHARACTERS + at) = pick[0];
            *byte_at(LIST_COSTUMES + at) = *byte_at(PICK_COSTUMES + at) = pick[1];
            memcpy(recomp_memory(header + place * 4u + side * 2u, 2u), pick, 2u);
        }
        if (setup->mode == MODE_TEAM && setup->tag == 0u) {
            *byte_at(ROSTERS + side * ROSTER_STRIDE + 1u) = setup->picks[side][0][0];
            *byte_at(ROSTERS + side * ROSTER_STRIDE + 1u + PLACES) = setup->picks[side][0][1];
        }
    }
    *byte_at(STAGE_IDS + (*byte_at(STAGE_SLOT) & 1u)) = setup->stage;
    *byte_at(header + places(setup) * 4u) = setup->stage;
}

uint32_t recomp_live_match_setup_hash(void)
{
    RecompLiveMatchSetup setup;
    recomp_live_match_setup_read(&setup);
    const uint8_t *bytes = (const uint8_t *)&setup; /* bytes only, so no padding */
    uint32_t hash = 2166136261u;
    for (size_t i = 0u; i < sizeof setup; ++i) hash = (hash ^ bytes[i]) * 16777619u;
    return hash;
}

void recomp_live_setup_begin(RecompLiveSetupExchange *exchange, uint32_t local, uint32_t peer, uint8_t side,
    uint32_t nonce, const RecompLiveMatchSetup *mine)
{
    *exchange = (RecompLiveSetupExchange){.peer = peer, .nonce = nonce, .side = side,
        .stage_mine = recomp_live_player_index(local, peer) == 0u, .mine = *mine};
}

void recomp_live_setup_write(const RecompLiveSetupExchange *exchange, uint8_t out[RECOMP_LIVE_SETUP_BYTES])
{
    out[0] = RECOMP_LIVE_SETUP_MESSAGE;
    out[1] = RECOMP_LIVE_SETUP_VERSION;
    put32(out + 2u, exchange->nonce);
    put32(out + 6u, exchange->heard);
    out[10] = exchange->side;
    out[11] = exchange->mine.mode;
    out[12] = exchange->mine.tag;
    out[13] = exchange->mine.stage;
    memcpy(out + 14u, exchange->mine.picks, sizeof exchange->mine.picks);
    out[22] = exchange->done;
}

bool recomp_live_setup_take(RecompLiveSetupExchange *exchange, uint32_t from, const uint8_t *data, size_t size)
{
    if (exchange->peer == 0u || from != exchange->peer || size != RECOMP_LIVE_SETUP_BYTES ||
        data[0] != RECOMP_LIVE_SETUP_MESSAGE || data[1] != RECOMP_LIVE_SETUP_VERSION || data[10] > 1u ||
        data[13] >= STAGES || data[22] > 1u)
        return false;
    const uint32_t nonce = get32(data + 2u);
    if (nonce == 0u) return false;
    for (unsigned i = 14u; i < 14u + sizeof exchange->theirs.picks; i += 2u)
        if (data[i] >= CHARACTERS || data[i + 1u] >= COSTUMES) return false;
    const bool answers = get32(data + 6u) == exchange->nonce;
    const bool peer_done = data[22] != 0u;
    /* Done: only this fight's opponent, still waiting for our echo, gets another. Their next
       fight has a new nonce, and must wait for this side's next picks. */
    if (exchange->done) return nonce == exchange->heard && !peer_done;
    /* A completed message that does not echo this fight's nonce is late from an earlier fight. */
    if (peer_done && !answers) return false;
    exchange->heard = nonce;
    exchange->done = answers;
    exchange->their_side = data[10];
    exchange->theirs = (RecompLiveMatchSetup){.mode = data[11], .tag = data[12], .stage = data[13]};
    memcpy(exchange->theirs.picks, data + 14u, sizeof exchange->theirs.picks);
    return !peer_done;
}

bool recomp_live_setup_agreed(const RecompLiveSetupExchange *exchange, RecompLiveMatchSetup *out)
{
    const RecompLiveMatchSetup *mine = &exchange->mine, *theirs = &exchange->theirs;
    if (!exchange->done || exchange->their_side == exchange->side || mine->mode != theirs->mode ||
        mine->tag != theirs->tag)
        return false;
    *out = *mine;
    if (!exchange->stage_mine) out->stage = theirs->stage;
    memcpy(out->picks[exchange->their_side], theirs->picks[exchange->their_side], sizeof out->picks[0]);
    return true;
}

static RecompLiveSetupExchange current;

static void send_current(void)
{
    uint8_t message[RECOMP_LIVE_SETUP_BYTES];
    recomp_live_setup_write(&current, message);
    (void)recomp_live_transport_content_send(current.peer, message, sizeof message);
}

void recomp_live_match_setup_receive(uint32_t from, const uint8_t *data, size_t size)
{
    if (recomp_live_setup_take(&current, from, data, size)) send_current();
}

static void log_setup(const char *what, const RecompLiveMatchSetup *setup)
{
    fprintf(stderr, "recomp live: match setup %s: mode %u, tag %u, stage %u, fighters", what, setup->mode, setup->tag,
        setup->stage);
    for (unsigned side = 0u; side < 2u; ++side)
        for (unsigned place = 0u; place < places(setup); ++place)
            fprintf(stderr, " %u/%u", setup->picks[side][place][0], setup->picks[side][place][1]);
    fputc('\n', stderr);
}

void recomp_live_match_setup_agree(void)
{
    static uint32_t last_nonce;
    uint32_t local, opponent, sides[2];
    if (!recomp_game_live_fight_pair(&local, &opponent) || !recomp_game_live_sides(sides)) return; /* a spectator */
    if (sides[0] != local && sides[1] != local) return;
    RecompLiveMatchSetup setup;
    recomp_live_match_setup_read(&setup);
    const uint64_t start = netplay_now_ms();
    /* The clock tells a restarted runner's nonces apart; 0 means none heard. */
    last_nonce = (uint32_t)start > last_nonce ? (uint32_t)start : last_nonce + 1u;
    if (last_nonce == 0u) last_nonce = 1u;
    recomp_live_setup_begin(&current, local, opponent, sides[1] == local, last_nonce, &setup);
    uint64_t sent = 0u;
    while (!current.done) {
        const uint64_t now = netplay_now_ms();
        if ((*recomp_memory_u32(LOCKSTEP_FLAGS) & LOCKSTEP_LOST) != 0u) {
            current = (RecompLiveSetupExchange){0};
            return; /* the game ends the match itself */
        }
        if (now - start >= WAIT_MS) {
            current = (RecompLiveSetupExchange){0};
            log_setup("not answered by the opponent; keeping this side's", &setup);
            return;
        }
        if (sent == 0u || now - sent >= SEND_AGAIN_MS) {
            sent = now;
            send_current();
        }
        /* As the game waits here for a spectator's header: the frames that run receive the answer. */
        const uint32_t frames = 1u;
        kernel_call_guest(TASK_YIELD, &frames, 1u);
    }
    RecompLiveMatchSetup agreed;
    if (!recomp_live_setup_agreed(&current, &agreed)) {
        log_setup("here is for another kind of fight than the opponent's", &setup);
        log_setup("there", &current.theirs);
        return;
    }
    if (memcmp(&agreed, &setup, sizeof agreed) != 0) {
        log_setup("here differed", &setup);
        apply(&agreed);
    }
    log_setup("agreed", &agreed);
}
