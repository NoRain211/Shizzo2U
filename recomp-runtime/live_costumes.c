/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "live_costumes.h"

#include "christie.h"
#include "extra_costumes.h"
#include "game_state.h"
#include "host_time.h"
#include "live_chat.h"
#include "live_transport.h"
#include "live_tv.h"
#include "mod_loader.h"
#include "netplay_wire.h"

#include <stdio.h>
#include <string.h>

/* A list travels in parts that its reader asks for one at a time, so a lost
   part is asked for again and nothing needs an acknowledgement:
     ask   [1][part][asker's revision u32]
     part  [2][part][parts][revision u32][Christie's digest u64][units]
   A unit is 18 bytes. The asker's revision tells the other player that its
   copy of the asker's list is from an earlier run. */
enum {
    ASK = 1u, PART = 2u, ASK_BYTES = 6u, PART_HEAD = 15u, UNIT_BYTES = 18u,
    PART_UNITS = (RECOMP_LIVE_CONTENT_BYTES - PART_HEAD) / UNIT_BYTES,
    CHARACTERS = 25u, MAX_UNITS = CHARACTERS * RECOMP_EXTRA_COSTUME_SLOTS,
    MAX_PARTS = (MAX_UNITS + PART_UNITS - 1u) / PART_UNITS,
    PEERS = 8u, ASK_AGAIN_MS = 250u, SELECT_WAIT_MS = 5000u,
    ONLINE_SELECT = 0x12u, CHRISTIE = 20u,
    /* A type-16 record's subtypes: the two headers and two frames. */
    HEADER_SINGLE = 2u, HEADER_TAG = 3u, FRAME_SINGLE = 4u, FRAME_TAG = 5u, FIGHT_END = 10u,
};
_Static_assert(MAX_PARTS <= 32u, "a part has a bit");

typedef struct Peer {
    uint32_t ina;
    uint32_t revision;
    uint64_t christie;
    uint32_t got;      /* a bit per part */
    uint8_t parts;     /* 0 until the first arrives */
    uint16_t count;
    uint64_t asked_ms;
    bool told;
    RecompCostumeUnit units[MAX_UNITS];
} Peer;

static Peer peers[PEERS];
static uint64_t my_christie;
static uint32_t my_revision;
static bool online, matched; /* the game's lists are a match's, not this player's */
static uint32_t shown[4];    /* the fighters and revisions a spectator's list is for */
static bool blocked;         /* the watched fight needs a Christie this player lacks */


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
    return peer->parts != 0u && peer->got == (uint32_t)((1ull << peer->parts) - 1u);
}

static void ask(Peer *peer, uint64_t now)
{
    unsigned part = 0u;
    while (peer->got >> part & 1u) ++part;
    uint8_t message[ASK_BYTES] = {ASK, (uint8_t)part};
    put32(message + 2u, my_revision);
    peer->asked_ms = now;
    (void)recomp_live_transport_content_send(peer->ina, message, sizeof message);
}

static size_t write_part(unsigned part, uint8_t *out)
{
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
    peer->got |= 1u << part;
    for (size_t i = 0u; i < units; ++i) peer->units[part * PART_UNITS + i] = get_unit(data + PART_HEAD + i * UNIT_BYTES);
    if (part + 1u == parts) peer->count = (uint16_t)(part * PART_UNITS + units);
    if (whole(peer))
        fprintf(stderr, "recomp live costumes: a player has %u extra outfits, Christie %016llx\n", peer->count,
            (unsigned long long)peer->christie);
    else ask(peer, netplay_now_ms());
}

static void on_content(uint32_t ina, const uint8_t *data, size_t size)
{
    if (!online) return;
    Peer *peer = peer_of(ina);
    if (size == ASK_BYTES && data[0] == ASK) {
        if (peer != NULL && peer->parts != 0u && peer->revision != get32(data + 2u)) restart(peer);
        uint8_t message[RECOMP_LIVE_CONTENT_BYTES];
        const size_t length = write_part(data[1], message);
        if (length != 0u) (void)recomp_live_transport_content_send(ina, message, length);
    } else if (size >= PART_HEAD && data[0] == PART && peer != NULL) {
        take_part(peer, data, size);
    }
}

static uint32_t christie_bones(void)
{
    char path[1100];
    return recomp_christie_first_cat(path, sizeof path) ? recomp_mod_cat_bones(path) : 0u;
}

static bool same_christie(const Peer *peer) { return my_christie != 0u && peer->christie == my_christie; }

static void restore(void)
{
    if (!matched) return;
    matched = false;
    memset(shown, 0, sizeof shown);
    recomp_christie_set_matched(true);
    recomp_extra_costumes_unshare(recomp_christie_enabled());
}

/* Before Christie's own grid hook builds the grid. Both fighters come here
   before their lockstep starts, and build the same list or, when the other's
   never came, stock ones: a fight against someone out of reach will not run. */
static void on_grid(uint32_t mode)
{
    if (!online || mode != ONLINE_SELECT) return;
    uint32_t local = 0u, opponent = 0u;
    const bool paired = recomp_game_live_fight_pair(&local, &opponent);
    const uint64_t start = netplay_now_ms();
    Peer *peer = paired ? peer_of(opponent) : NULL;
    while (paired && (peer == NULL || !whole(peer)) && netplay_now_ms() - start < SELECT_WAIT_MS) {
        recomp_live_costumes_tick(netplay_now_ms());
        (void)recomp_live_transport_wait_readable(5u);
        recomp_live_transport_pump(netplay_now_ms());
        peer = peer_of(opponent);
    }
    RecompCostumeShare share = {.local = -1};
    if (peer != NULL && whole(peer)) {
        const RecompCostumeUnit *mine;
        const unsigned count = recomp_extra_costumes_units(&mine);
        share.local = local < opponent ? 0 : 1;
        share.units[share.local] = mine;
        share.count[share.local] = count;
        share.units[1 - share.local] = peer->units;
        share.count[1 - share.local] = peer->count;
        share.christie = same_christie(peer);
        share.christie_bones = share.christie ? christie_bones() : 0u;
    } else {
        fprintf(stderr, "recomp live costumes: no list from the opponent; stock outfits only\n");
    }
    recomp_christie_set_matched(share.christie);
    recomp_extra_costumes_share(&share);
    matched = true;
    memset(shown, 0, sizeof shown);
    fprintf(stderr, "recomp live costumes: Character Select shares %u and %u outfits, Christie %s\n",
        share.count[0], share.count[1], share.christie ? "on" : "off");
}

/* A spectator loads what the fighters picked, by the IDs of their list. */
static void follow_fighters(void)
{
    uint32_t pair[2];
    const uint32_t me = recomp_live_transport_local();
    if (!recomp_game_live_fighters(pair) || pair[0] == me || pair[1] == me) return;
    const Peer *first = peer_of(pair[0]), *second = peer_of(pair[1]);
    if (first == NULL || second == NULL || !whole(first) || !whole(second)) return;
    const uint32_t now[4] = {pair[0], pair[1], first->revision, second->revision};
    if (matched && memcmp(shown, now, sizeof shown) == 0) return;
    const bool christie = same_christie(first) && same_christie(second);
    const RecompCostumeShare share = {.units = {first->units, second->units}, .count = {first->count, second->count},
        .local = -1, .christie = christie, .christie_bones = christie ? christie_bones() : 0u};
    recomp_christie_set_matched(christie);
    recomp_extra_costumes_share(&share);
    matched = true;
    memcpy(shown, now, sizeof shown);
}

/* "DOA4 costumes and Christie": what the other player has and this one lacks.
   on_disc: some of it comes from a disc, not a mod. */
static bool list_missing(const Peer *peer, char *out, size_t size, bool *on_disc)
{
    static const char *const NAMES[] = {"custom costumes", "DOA3 costumes", "DOA4 costumes", "Christie"};
    enum { CUSTOM, DOA3, DOA4, HER, KINDS };
    bool lacks[KINDS] = {false};
    const RecompCostumeUnit *mine;
    const unsigned count = recomp_extra_costumes_units(&mine);
    for (unsigned i = 0u; i < peer->count; ++i) {
        const RecompCostumeUnit *unit = &peer->units[i];
        unsigned at = 0u;
        while (at < count && (mine[at].hash != unit->hash || mine[at].character != unit->character)) ++at;
        if (at == count)
            lacks[unit->source == RECOMP_COSTUME_SOURCE_DOA3 ? DOA3 : unit->source == RECOMP_COSTUME_SOURCE_DOA4 ? DOA4 : CUSTOM] = true;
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
    char missing[80], text[RECOMP_LIVE_CHAT_TEXT_MAX + 1];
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

void recomp_live_costumes_tick(uint64_t now_ms)
{
    if (!online) return;
    uint32_t present[PEERS];
    const unsigned count = recomp_live_transport_peers(present, PEERS);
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
        if (!whole(peer)) {
            if (peer->asked_ms == 0u || now_ms - peer->asked_ms >= ASK_AGAIN_MS) ask(peer, now_ms);
        } else if (!peer->told) {
            peer->told = tell(peer);
        }
    }
    RecompGameLiveScreen screen;
    recomp_game_live_screen(&screen);
    if (screen.session_players != 0u) follow_fighters();
    else if (recomp_live_tv_mode() != RECOMP_LIVE_TV_WATCHING) restore();
}

static bool has_christie(const uint8_t *picks, unsigned fighters)
{
    for (unsigned i = 0u; i < fighters; ++i)
        if (picks[2u * i] == CHRISTIE) return true;
    return false;
}

/* An in-room spectator without the fighters' Christie never gets that fight's
   records, and waits in the room for the next one. */
static bool on_guest(uint32_t ina, const uint8_t *data, size_t size)
{
    enum { RECORD = 3u, PICKS = RECORD + 0x18u };
    if (size < PICKS || data[2] != 16u) return true;
    const uint32_t subtype = get32(data + RECORD + 0x10u) & 0x7fffffffu;
    if (subtype == HEADER_SINGLE || subtype == HEADER_TAG) {
        const unsigned fighters = subtype == HEADER_TAG ? 4u : 2u;
        const Peer *peer = peer_of(ina);
        const bool lacks = size >= PICKS + 2u * fighters && has_christie(data + PICKS, fighters) &&
            (my_christie == 0u || (peer != NULL && whole(peer) && !same_christie(peer)));
        blocked = lacks;
    }
    if (!blocked) return true;
    /* Every record it holds back, so the message stays up as long as the empty screen. */
    (void)recomp_live_chat_notice("This match has Christie, and you don't have the same files for her. "
        "You can watch the next one.", recomp_host_monotonic_ms_u64());
    if (subtype == FIGHT_END) blocked = false;
    return false;
}

size_t recomp_live_costumes_tv_note(const uint8_t *picks, unsigned fighters, uint8_t out[RECOMP_LIVE_COSTUMES_NOTE])
{
    put64(out, recomp_christie_enabled() ? my_christie : 0u);
    size_t size = 9u;
    out[8] = 0u;
    for (unsigned i = 0u; i < fighters && size + 1u + UNIT_BYTES <= RECOMP_LIVE_COSTUMES_NOTE; ++i) {
        RecompCostumePin pin;
        if (!recomp_extra_costumes_pin(picks[2u * i], picks[2u * i + 1u], &pin)) continue;
        out[size++] = pin.first;
        put_unit(out + size, &pin.unit);
        size += UNIT_BYTES;
        ++out[8];
    }
    return size;
}

bool recomp_live_costumes_tv_show(const uint8_t *picks, unsigned fighters, const uint8_t *note, size_t size)
{
    RecompCostumePin pins[4];
    if (size < 9u || note[8] > 4u || size != 9u + note[8] * (1u + UNIT_BYTES)) return !has_christie(picks, fighters);
    const bool christie = my_christie != 0u && get64(note) == my_christie;
    if (has_christie(picks, fighters) && !christie) return false;
    for (unsigned i = 0u; i < note[8]; ++i) {
        const uint8_t *at = note + 9u + i * (1u + UNIT_BYTES);
        pins[i] = (RecompCostumePin){get_unit(at + 1u), at[0]};
    }
    recomp_christie_set_matched(christie);
    recomp_extra_costumes_show_pins(pins, note[8], christie);
    matched = true;
    memset(shown, 0, sizeof shown);
    return true;
}

void recomp_live_costumes_install(void)
{
    const RecompCostumeUnit *units;
    const unsigned count = recomp_extra_costumes_units(&units);
    memset(peers, 0, sizeof peers);
    memset(shown, 0, sizeof shown);
    online = matched = blocked = false;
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
