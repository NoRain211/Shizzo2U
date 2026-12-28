/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "live_costumes.h"

#include "christie.h"
#include "extra_costumes.h"
#include "game_state.h"
#include "host_time.h"
#include "kernel_abi.h"
#include "live_chat.h"
#include "live_session.h"
#include "live_transport.h"
#include "live_tv.h"
#include "netplay_wire.h"

#include <stdio.h>
#include <string.h>

/* A list travels in parts that its reader asks for one at a time, so a lost
   part is asked for again and nothing needs an acknowledgement:
     ask   [1][part][asker's revision u32]
     part  [2][part][parts][revision u32][Christie's digest u64][units]
     held  [3][answer wanted][sender's revision u32][the revision it holds whole u32]
     blend [4][part][parts][revision u32][joint blending u32 of each costume in the list]
   A spectator asks for the last, with BLENDS_ASK on the part, since a stand-in
   for an outfit both fighters have moves as theirs. A unit is 18 bytes. The
   sender's revision tells the other player that its copy of the sender's list
   is from an earlier run. */
enum {
    ASK = 1u, PART = 2u, HELD = 3u, BLENDS = 4u, ASK_BYTES = 6u, HELD_BYTES = 10u, PART_HEAD = 15u, UNIT_BYTES = 18u,
    PIN_BYTES = 6u + UNIT_BYTES, /* the first ID, the picked one and its joint blending, before the unit */
    PART_UNITS = (RECOMP_LIVE_CONTENT_BYTES - PART_HEAD) / UNIT_BYTES,
    CHARACTERS = 25u, MAX_UNITS = CHARACTERS * RECOMP_EXTRA_COSTUME_SLOTS,
    MAX_PARTS = (MAX_UNITS + PART_UNITS - 1u) / PART_UNITS,
    BLENDS_ASK = 0x80u, BLENDS_HEAD = 7u, PART_BLENDS = (RECOMP_LIVE_CONTENT_BYTES - BLENDS_HEAD) / 4u,
    MAX_BLEND_PARTS = (RECOMP_COSTUME_IDS + PART_BLENDS - 1u) / PART_BLENDS,
    PEERS = 8u, ASK_AGAIN_MS = 250u, SELECT_WAIT_MS = 5000u, STOP_AGAIN_MS = 500u,
    /* What a fight's end (0xd1280) calls until the room's next pair is set: whether players are
       still leaving, then the host's part of the change, or the wait for it. */
    PLAYERS_LEAVING = 0x0029dd60u, NEXT_PAIR = 0x0029f340u,
    ONLINE_SELECT = 0x12u, CHRISTIE = 20u, LOBBY_ROLE = 1u, PLAYER_LEFT = 6u,
    /* A type-16 record's subtypes: the two headers and two frames. */
    HEADER_SINGLE = 2u, HEADER_TAG = 3u, FRAME_SINGLE = 4u, FRAME_TAG = 5u, FIGHT_END = 10u,
};
_Static_assert(MAX_PARTS <= 63u && MAX_BLEND_PARTS <= 16u, "a part has a bit");
_Static_assert(9u + 4u * PIN_BYTES <= RECOMP_LIVE_COSTUMES_NOTE, "a note names four fighters' outfits");

typedef struct Peer {
    uint32_t ina;
    uint32_t revision;
    uint64_t christie;
    uint64_t got;      /* a bit per part */
    uint8_t parts;     /* 0 until the first arrives */
    uint16_t count;
    uint64_t asked_ms;
    bool holds_mine;   /* it said it has this player's whole list */
    uint32_t held_by;  /* its revision when it said so */
    uint16_t blends_got; /* as got and parts */
    uint8_t blend_parts;
    bool told;
    RecompCostumeUnit units[MAX_UNITS];
    uint32_t blends[RECOMP_COSTUME_IDS];
} Peer;

static Peer peers[PEERS];
static uint64_t my_christie;
static uint32_t my_revision;
static bool online, matched; /* the game's lists are a match's, not this player's */
static uint32_t shown[5];    /* a spectator's list: its fighters, their revisions, and 1 with their blending */
static uint32_t blocked[2];  /* the watched fighters whose fight needs files this player lacks */
static const char *blocked_why[2];
static uint32_t stopping;    /* the opponent of a match that must stop, until the game drops them */
static uint64_t stop_sent_ms;

static void put_unit(uint8_t out[UNIT_BYTES], const RecompCostumeUnit *unit)
{
    put64(out, unit->hash);
    put32(out + 8u, unit->bones);
    out[12] = (uint8_t)unit->hairs;
    out[13] = (uint8_t)(unit->hairs >> 8);
    out[14] = unit->character;
    out[15] = unit->group;
    out[16] = unit->variants;
    out[17] = unit->source;
}

/* extra_costumes.c checks the character, line and shape against its tables. */
static RecompCostumeUnit get_unit(const uint8_t in[UNIT_BYTES])
{
    return (RecompCostumeUnit){.hash = get64(in), .bones = get32(in + 8u), .hairs = (uint16_t)(in[12] | in[13] << 8),
        .character = in[14], .group = in[15], .variants = in[16], .source = in[17]};
}

static Peer *peer_of(uint32_t ina)
{
    for (unsigned i = 0u; i < PEERS; ++i)
        if (peers[i].ina == ina && ina != 0u) return &peers[i];
    return NULL;
}

static bool whole(const Peer *peer)
{
    return peer->parts != 0u && peer->got == (1ull << peer->parts) - 1u;
}

static bool blended(const Peer *peer)
{
    return peer->blend_parts != 0u && peer->blends_got == (1u << peer->blend_parts) - 1u;
}

/* Asks for the next part of its list, then of its blending. */
static void ask(Peer *peer, uint64_t now)
{
    const uint64_t got = whole(peer) ? peer->blends_got : peer->got;
    unsigned part = 0u;
    while (got >> part & 1u) ++part;
    uint8_t message[ASK_BYTES] = {ASK, (uint8_t)(whole(peer) ? BLENDS_ASK + part : part)};
    put32(message + 2u, my_revision);
    peer->asked_ms = now;
    (void)recomp_live_transport_content_send(peer->ina, message, sizeof message);
}

/* Tells a player this one has its whole list, and asks for the same back. */
static void say_held(const Peer *peer, bool want_answer)
{
    uint8_t message[HELD_BYTES] = {HELD, want_answer};
    put32(message + 2u, my_revision);
    put32(message + 6u, peer->revision);
    (void)recomp_live_transport_content_send(peer->ina, message, sizeof message);
}

static size_t write_blends(unsigned part, uint8_t *out)
{
    const uint32_t *blends;
    const unsigned count = recomp_extra_costumes_blends(&blends);
    const unsigned parts = count == 0u ? 1u : (count + PART_BLENDS - 1u) / PART_BLENDS;
    if (part >= parts) return 0u;
    out[0] = BLENDS;
    out[1] = (uint8_t)part;
    out[2] = (uint8_t)parts;
    put32(out + 3u, my_revision);
    size_t size = BLENDS_HEAD;
    for (unsigned i = part * PART_BLENDS; i < count && i < (part + 1u) * PART_BLENDS; ++i, size += 4u)
        put32(out + size, blends[i]);
    return size;
}

static size_t write_part(unsigned part, uint8_t *out)
{
    if (part >= BLENDS_ASK) return write_blends(part - BLENDS_ASK, out);
    const RecompCostumeUnit *units;
    const unsigned count = recomp_extra_costumes_units(&units);
    const unsigned parts = count == 0u ? 1u : (count + PART_UNITS - 1u) / PART_UNITS;
    if (part >= parts) return 0u;
    out[0] = PART;
    out[1] = (uint8_t)part;
    out[2] = (uint8_t)parts;
    put32(out + 3u, my_revision);
    put64(out + 7u, my_christie);
    size_t size = PART_HEAD;
    for (unsigned i = part * PART_UNITS; i < count && i < (part + 1u) * PART_UNITS; ++i, size += UNIT_BYTES)
        put_unit(out + size, &units[i]);
    return size;
}

static void restart(Peer *peer)
{
    const uint32_t ina = peer->ina;
    memset(peer, 0, sizeof *peer);
    peer->ina = ina;
}

static void take_part(Peer *peer, const uint8_t *data, size_t size)
{
    const size_t units = (size - PART_HEAD) / UNIT_BYTES;
    const unsigned part = data[1], parts = data[2];
    if ((size - PART_HEAD) % UNIT_BYTES != 0u || parts == 0u || parts > MAX_PARTS || part >= parts ||
        units > PART_UNITS || (part + 1u < parts && units != PART_UNITS) || part * PART_UNITS + units > MAX_UNITS)
        return;
    if (peer->parts != 0u && (peer->revision != get32(data + 3u) || peer->parts != parts)) restart(peer);
    if (peer->got >> part & 1u) return;
    peer->revision = get32(data + 3u);
    peer->christie = get64(data + 7u);
    peer->parts = (uint8_t)parts;
    peer->got |= 1ull << part;
    for (size_t i = 0u; i < units; ++i) peer->units[part * PART_UNITS + i] = get_unit(data + PART_HEAD + i * UNIT_BYTES);
    if (part + 1u == parts) peer->count = (uint16_t)(part * PART_UNITS + units);
    if (!whole(peer)) {
        ask(peer, netplay_now_ms());
        return;
    }
    fprintf(stderr, "recomp live costumes: a player has %u extra outfits, Christie %016llx\n", peer->count,
        (unsigned long long)peer->christie);
    say_held(peer, true);
}

static void take_blends(Peer *peer, const uint8_t *data, size_t size)
{
    const size_t count = (size - BLENDS_HEAD) / 4u;
    const unsigned part = data[1], parts = data[2];
    if ((size - BLENDS_HEAD) % 4u != 0u || parts == 0u || parts > MAX_BLEND_PARTS || part >= parts ||
        count > PART_BLENDS || (part + 1u < parts && count != PART_BLENDS) ||
        part * PART_BLENDS + count > RECOMP_COSTUME_IDS)
        return;
    if (peer->parts != 0u && peer->revision != get32(data + 3u)) restart(peer);
    if (!whole(peer)) return; /* asked for again after the list */
    if (peer->blend_parts != parts) peer->blends_got = 0u;
    if (peer->blends_got >> part & 1u) return;
    peer->blend_parts = (uint8_t)parts;
    peer->blends_got |= (uint16_t)(1u << part);
    for (size_t i = 0u; i < count; ++i) peer->blends[part * PART_BLENDS + i] = get32(data + BLENDS_HEAD + 4u * i);
    if (!blended(peer)) ask(peer, netplay_now_ms());
}

static void on_content(uint32_t ina, const uint8_t *data, size_t size)
{
    if (!online) return;
    Peer *peer = peer_of(ina);
    if (size == ASK_BYTES && data[0] == ASK) {
        if (peer != NULL && peer->parts != 0u && peer->revision != get32(data + 2u)) restart(peer);
        if (peer != NULL && data[1] < BLENDS_ASK) peer->holds_mine = false; /* another run of it, with the same list */
        uint8_t message[RECOMP_LIVE_CONTENT_BYTES];
        const size_t length = write_part(data[1], message);
        if (length != 0u) (void)recomp_live_transport_content_send(ina, message, length);
    } else if (size == HELD_BYTES && data[0] == HELD && peer != NULL) {
        if (peer->parts != 0u && peer->revision != get32(data + 2u)) restart(peer);
        peer->holds_mine = get32(data + 6u) == my_revision;
        peer->held_by = get32(data + 2u);
        if (data[1] != 0u && whole(peer)) say_held(peer, false);
    } else if (size >= PART_HEAD && data[0] == PART && peer != NULL) {
        take_part(peer, data, size);
    } else if (size >= BLENDS_HEAD && data[0] == BLENDS && peer != NULL) {
        take_blends(peer, data, size);
    }
}

static bool same_christie(const Peer *peer) { return my_christie != 0u && peer->christie == my_christie; }

static void restore(void)
{
    memset(blocked, 0, sizeof blocked);
    stopping = 0u;
    if (!matched) return;
    matched = false;
    memset(shown, 0, sizeof shown);
    recomp_christie_set_matched(true);
    recomp_extra_costumes_unshare(recomp_christie_enabled());
}

/* Each has the other's whole list, and this player knows both do. A late part
   may be from an earlier run than the word was: the list must be that run's. */
static bool agreed(const Peer *peer)
{
    return peer != NULL && whole(peer) && peer->holds_mine && peer->held_by == peer->revision;
}

/* The match ends as when the opponent's connection drops (finishLiveSession).
   Word to the host is one datagram that may be lost, so it goes again until
   the game drops the opponent. Until then on_guest holds back what they send:
   Character Select's lockstep stands still, and the game's own silence timer
   ends the match if the host never answers. */
static void stop_match(uint64_t now_ms)
{
    const RecompGameLiveLeave leave = recomp_game_live_leave_action(stopping);
    if (leave.opponent_xuid == 0u) {
        stopping = 0u;
        return;
    }
    if (stop_sent_ms != 0u && now_ms - stop_sent_ms < STOP_AGAIN_MS) return;
    stop_sent_ms = now_ms;
    if (leave.kind == RECOMP_GAME_LIVE_LEAVE_LOCAL)
        recomp_live_transport_session_player_left(stopping, leave.opponent_xuid);
    else if (leave.kind == RECOMP_GAME_LIVE_LEAVE_FORWARD)
        recomp_live_transport_notify_host_player_left(leave.target_ina, leave.opponent_xuid);
}

/* Before Christie's own grid hook builds the grid. Both fighters come here
   before their lockstep starts, and build the same list. One builds it only
   once the other holds both lists too, and then keeps answering it, so
   neither falls back to stock outfits alone: without that word the match
   stops instead. */
static void on_grid(uint32_t mode)
{
    if (!online || mode != ONLINE_SELECT) return;
    uint32_t local = 0u, opponent = 0u;
    stopping = 0u;
    const bool paired = recomp_game_live_fight_pair(&local, &opponent);
    const uint64_t start = netplay_now_ms();
    Peer *peer = paired ? peer_of(opponent) : NULL;
    while (paired && !agreed(peer) && netplay_now_ms() - start < SELECT_WAIT_MS) {
        recomp_live_costumes_tick(netplay_now_ms());
        (void)recomp_live_transport_wait_readable(5u);
        recomp_live_transport_pump(netplay_now_ms());
        peer = peer_of(opponent);
    }
    RecompCostumeShare share = {.local = -1};
    if (agreed(peer)) {
        const RecompCostumeUnit *mine;
        const unsigned count = recomp_extra_costumes_units(&mine);
        share.local = local < opponent ? 0 : 1;
        share.units[share.local] = mine;
        share.count[share.local] = count;
        share.units[1 - share.local] = peer->units;
        share.count[1 - share.local] = peer->count;
        share.christie = same_christie(peer);
    } else {
        fprintf(stderr, "recomp live costumes: no agreed list with the opponent; stock outfits only%s\n",
            paired ? ", and the match stops" : "");
        if (paired) {
            stopping = opponent;
            stop_sent_ms = 0u;
            stop_match(netplay_now_ms());
            (void)recomp_live_chat_notice("Couldn't compare costumes with the other player, so the match was stopped.",
                recomp_host_monotonic_ms_u64());
        }
    }
    recomp_christie_set_matched(share.christie);
    recomp_extra_costumes_share(&share);
    matched = true;
    memset(shown, 0, sizeof shown);
    fprintf(stderr, "recomp live costumes: Character Select shares %u and %u outfits, Christie %s\n",
        share.count[0], share.count[1], share.christie ? "on" : "off");
}

/* The room's two fighters; false when this player is one of them. */
static bool spectating(uint32_t pair[2])
{
    const uint32_t me = recomp_live_transport_local();
    return recomp_game_live_fighters(pair) && pair[0] != me && pair[1] != me;
}

/* A spectator loads what the fighters picked, by the IDs of their list. */
static void follow_fighters(void)
{
    uint32_t pair[2];
    if (!spectating(pair)) return;
    const Peer *first = peer_of(pair[0]), *second = peer_of(pair[1]);
    if (first == NULL || second == NULL || !whole(first) || !whole(second)) return;
    const uint32_t now[5] = {pair[0], pair[1], first->revision, second->revision, blended(first)};
    if (matched && memcmp(shown, now, sizeof shown) == 0) return;
    const bool christie = same_christie(first) && same_christie(second);
    const RecompCostumeShare share = {.units = {first->units, second->units}, .count = {first->count, second->count},
        .local = -1, .blends = blended(first) ? first->blends : NULL, .christie = christie};
    recomp_christie_set_matched(christie);
    recomp_extra_costumes_share(&share);
    matched = true;
    memcpy(shown, now, sizeof shown);
}

/* "DOA4 costumes and Christie": what the other player has and this one lacks.
   on_disc: some of it comes from a disc PC Settings imports (setup itself reads
   DOA1U's from the DOA2U disc). */
static bool list_missing(const Peer *peer, char *out, size_t size, bool *on_disc)
{
    static const char *const NAMES[] = {"custom costumes", "DOA1U costumes", "DOA3 costumes", "DOA4 costumes", "DOA5 costumes",
        "Christie"};
    enum { CUSTOM, DOA1U, DOA3, DOA4, DOA5, HER, KINDS };
    bool lacks[KINDS] = {false};
    const RecompCostumeUnit *mine;
    const unsigned count = recomp_extra_costumes_units(&mine);
    for (unsigned i = 0u; i < peer->count; ++i) {
        const RecompCostumeUnit *unit = &peer->units[i];
        unsigned at = 0u;
        while (at < count && (mine[at].hash != unit->hash || mine[at].character != unit->character)) ++at;
        if (at == count)
            lacks[unit->source == RECOMP_COSTUME_SOURCE_DOA1U ? DOA1U : unit->source == RECOMP_COSTUME_SOURCE_DOA3 ? DOA3 :
                unit->source == RECOMP_COSTUME_SOURCE_DOA4 ? DOA4 :
                unit->source == RECOMP_COSTUME_SOURCE_DOA5 ? DOA5 : CUSTOM] = true;
    }
    lacks[HER] = peer->christie != 0u && my_christie == 0u;
    unsigned left = 0u, said = 0u;
    for (unsigned k = 0u; k < KINDS; ++k) left += lacks[k];
    *on_disc = lacks[DOA3] || lacks[DOA4] || lacks[HER];
    out[0] = '\0';
    for (unsigned k = 0u; k < KINDS; ++k) {
        if (!lacks[k]) continue;
        const size_t at = strlen(out);
        snprintf(out + at, size - at, "%s%s", said == 0u ? "" : said + 1u == left ? " and " : ", ", NAMES[k]);
        ++said;
    }
    return said != 0u;
}

static bool tell(const Peer *peer)
{
    const uint64_t now = recomp_host_monotonic_ms_u64(); /* the chat's clock */
    bool on_disc;
    char missing[112], text[RECOMP_LIVE_CHAT_TEXT_MAX + 1];
    if (my_christie != 0u && peer->christie != my_christie &&
        !recomp_live_chat_notice(peer->christie == 0u
            ? "Another player doesn't have Christie, so nobody can pick her in a match with them."
            : "Another player's Christie differs from yours, so nobody can pick her in your matches. Import her again on both PCs.",
            now))
        return false;
    if (!list_missing(peer, missing, sizeof missing, &on_disc)) return true;
    snprintf(text, sizeof text, "Another player has %s you don't.%s", missing, on_disc
        ? " Add yours from your disc: PC Settings, Gameplay, Costumes & Christie." : " You see stock outfits instead.");
    return recomp_live_chat_notice(text, now);
}

/* The host sets the next pair at the end of the fight, also as a spectator. One that gets none
   of the fight (on_guest) never comes to its end, and the fighters would wait for it forever.
   Not only while spectating(): the first steps may already put the host in the next pair. */
static void end_unseen_fight(void)
{
    if (!recomp_game_live_host_awaits_fight()) return;
    kernel_call_guest(PLAYERS_LEAVING, NULL, 0u);
    if (recomp_runtime.registers.eax == 0u) kernel_call_guest(NEXT_PAIR, NULL, 0u);
}

void recomp_live_costumes_tick(uint64_t now_ms)
{
    if (!online) return;
    uint32_t present[PEERS];
    const unsigned count = recomp_live_transport_peers(present, PEERS);
    RecompGameLiveScreen screen;
    recomp_game_live_screen(&screen);
    uint32_t pair[2];
    const bool watching = screen.session_players != 0u && spectating(pair);
    for (unsigned i = 0u; i < PEERS; ++i) {
        bool here = false;
        for (unsigned k = 0u; k < count; ++k) here |= present[k] == peers[i].ina;
        if (!here) peers[i].ina = 0u;
    }
    for (unsigned k = 0u; k < count; ++k) {
        Peer *peer = peer_of(present[k]);
        for (unsigned i = 0u; peer == NULL && i < PEERS; ++i) {
            if (peers[i].ina != 0u) continue;
            peer = &peers[i];
            peer->ina = present[k];
            restart(peer);
        }
        if (peer == NULL) continue;
        if (peer->asked_ms != 0u && now_ms - peer->asked_ms < ASK_AGAIN_MS) continue;
        if (!whole(peer)) {
            ask(peer, now_ms);
            continue;
        }
        peer->asked_ms = now_ms;
        if (!agreed(peer)) say_held(peer, true);
        if (watching && peer->ina == pair[0] && !blended(peer)) ask(peer, now_ms);
        if (!peer->told) peer->told = tell(peer);
    }
    if (stopping != 0u) {
        if (screen.match_role <= LOBBY_ROLE) stopping = 0u; /* the match is over some other way */
        else stop_match(now_ms);
    }
    /* A list renumbers picks the session's desync check covers, and a host that
       lost leaves the pair before its session ends. */
    if (recomp_live_rollback_active()) return;
    end_unseen_fight();
    if (screen.session_players != 0u) follow_fighters();
    else if (recomp_live_tv_mode() != RECOMP_LIVE_TV_WATCHING) restore();
}

static bool has_christie(const uint8_t *picks, unsigned fighters)
{
    for (unsigned i = 0u; i < fighters; ++i)
        if (picks[2u * i] == CHRISTIE) return true;
    return false;
}

static bool has_extra(const uint8_t *picks, unsigned fighters)
{
    for (unsigned i = 0u; i < fighters; ++i)
        if (picks[2u * i + 1u] >= RECOMP_EXTRA_COSTUME_FIRST) return true;
    return false;
}

/* Whether an outfit both fighters have needs files this player lacks: its
   bones move the fight, and the stock outfit shown instead has others. */
static bool needs_costume(const uint8_t *picks, unsigned fighters)
{
    RecompCostumePin pin;
    for (unsigned i = 0u; i < fighters; ++i)
        if (recomp_extra_costumes_pin(picks[2u * i], picks[2u * i + 1u], &pin) &&
            !recomp_extra_costumes_watchable(&pin.unit)) return true;
    return false;
}

/* An in-room spectator without the fighters' Christie, or an outfit
   needs_costume names, never gets that fight's records, and waits in the room
   for the next one. Any peer can send a record, so only a watched fighter's
   counts, and never against a fighter. DOA TV asks
   recomp_live_costumes_tv_show instead. */
static bool on_guest(uint32_t ina, const uint8_t *data, size_t size)
{
    enum { RECORD = 3u, PICKS = RECORD + 0x18u };
    if (stopping != 0u && ina == stopping) return size > 2u && data[2] == PLAYER_LEFT; /* stop_match's own word */
    if (size < PICKS || data[2] != 16u || recomp_live_tv_mode() == RECOMP_LIVE_TV_WATCHING) return true;
    uint32_t pair[2];
    if (!spectating(pair) || (ina != pair[0] && ina != pair[1])) return true;
    uint32_t *held = &blocked[ina == pair[1]];
    const char **why = &blocked_why[ina == pair[1]];
    const uint32_t subtype = get32(data + RECORD + 0x10u) & 0x7fffffffu;
    if (subtype == HEADER_SINGLE || subtype == HEADER_TAG) {
        const unsigned fighters = subtype == HEADER_TAG ? 4u : 2u;
        const Peer *peer = peer_of(ina);
        /* A list still on its way may name another Christie. The game asks for
           a header it did not get again every second, so that settles itself. */
        const bool lacks = size >= PICKS + 2u * fighters && has_christie(data + PICKS, fighters) &&
            (peer == NULL || !whole(peer) || !same_christie(peer));
        *held = lacks ? ina : 0u;
        *why = "This match has Christie, and you don't have the same files for her. You can watch the next one.";
        /* An extra outfit's ID means nothing before the fighters' lists and blending are here. */
        if (!lacks && size >= PICKS + 2u * fighters && has_extra(data + PICKS, fighters)) {
            if (memcmp(shown, pair, sizeof pair) != 0 || shown[4] == 0u) return false;
            if (needs_costume(data + PICKS, fighters)) {
                *held = ina;
                *why = "This match has a costume with its own body size, and you don't have the same files for it. "
                    "You can watch the next one.";
            }
        }
    }
    if (*held != ina) return true;
    /* Every record it holds back, so the message stays up as long as the empty screen. */
    (void)recomp_live_chat_notice(*why, recomp_host_monotonic_ms_u64());
    if (subtype == FIGHT_END) *held = 0u;
    return false;
}

size_t recomp_live_costumes_tv_note(const uint8_t *picks, unsigned fighters, uint8_t out[RECOMP_LIVE_COSTUMES_NOTE])
{
    put64(out, recomp_christie_enabled() ? my_christie : 0u);
    size_t size = 9u;
    out[8] = 0u;
    for (unsigned i = 0u; i < fighters && size + PIN_BYTES <= RECOMP_LIVE_COSTUMES_NOTE; ++i) {
        RecompCostumePin pin;
        if (!recomp_extra_costumes_pin(picks[2u * i], picks[2u * i + 1u], &pin)) continue;
        out[size] = pin.first;
        out[size + 1u] = pin.id;
        put32(out + size + 2u, pin.blends);
        put_unit(out + size + 6u, &pin.unit);
        size += PIN_BYTES;
        ++out[8];
    }
    return size;
}

const char *recomp_live_costumes_tv_show(const uint8_t *picks, unsigned fighters, const uint8_t *note, size_t size)
{
    static const char HER[] = "You need the same Christie to watch this";
    RecompCostumePin pins[4];
    if (size < 9u || note[8] > 4u || size != 9u + note[8] * PIN_BYTES) return has_christie(picks, fighters) ? HER : NULL;
    const bool christie = my_christie != 0u && get64(note) == my_christie;
    if (has_christie(picks, fighters) && !christie) return HER;
    for (unsigned i = 0u; i < note[8]; ++i) {
        const uint8_t *at = note + 9u + i * PIN_BYTES;
        pins[i] = (RecompCostumePin){get_unit(at + 6u), at[0], at[1], get32(at + 2u)};
        if (!recomp_extra_costumes_watchable(&pins[i].unit)) return "You need the same custom costumes to watch this";
    }
    recomp_christie_set_matched(christie);
    recomp_extra_costumes_show_pins(pins, note[8], christie);
    matched = true;
    memset(shown, 0, sizeof shown);
    return NULL;
}

void recomp_live_costumes_install(void)
{
    const RecompCostumeUnit *units;
    const unsigned count = recomp_extra_costumes_units(&units);
    memset(peers, 0, sizeof peers);
    memset(shown, 0, sizeof shown);
    memset(blocked, 0, sizeof blocked);
    stopping = 0u;
    online = matched = false;
    my_christie = recomp_christie_digest();
    my_revision = 2166136261u;
    uint8_t bytes[UNIT_BYTES];
    put64(bytes, my_christie);
    for (unsigned b = 0u; b < 8u; ++b) my_revision = (my_revision ^ bytes[b]) * 16777619u;
    for (unsigned i = 0u; i < count; ++i) {
        put_unit(bytes, &units[i]);
        for (unsigned b = 0u; b < UNIT_BYTES; ++b) my_revision = (my_revision ^ bytes[b]) * 16777619u;
    }
    recomp_christie_set_grid_hook(on_grid);
    recomp_live_transport_set_content_handler(on_content);
    recomp_live_transport_set_guest_filter(on_guest);
}

void recomp_live_costumes_set_online(bool on)
{
    online = on;
    if (!on) restore();
}
