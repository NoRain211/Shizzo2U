/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "live_costumes.h"

#include "christie.h"
#include "costume_accessory.h"
#include "costume_inject.h"
#include "costume_menu.h"
#include "extra_costumes.h"
#include "game_state.h"
#include "live_chat.h"
#include "live_match_setup.h"
#include "live_session.h"
#include "live_transport.h"
#include "live_tv.h"
#include "netplay_wire.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); ++failures; } } while (0)

enum { ME = 0x0200000au, THEM = 0x0100000au, UNITS = 130u, MANY = 40u * 64u };
RecompRuntime recomp_runtime;

/* What this runner has, and what the other sends: 130 outfits take 3 parts. */
static RecompCostumeUnit mine[MANY], theirs[MANY];
static unsigned mine_count, theirs_count;
static uint64_t my_christie, their_christie;
static RecompSelectGridHook grid_hook;
static RecompLiveContentHandler content;
static RecompLiveGuestFilter filter;
static uint64_t now = 1000u;
static bool here, answering, confirming, drop_next, matched_christie, pinned_christie, unshared;
static unsigned asks, helds, pins, left_local, left_forward;
static RecompGameLiveLeave leave_action;
static RecompCostumePin pin;
static RecompCostumeShare shared;
static uint32_t their_revision = 9u;
static char notice[200];
static bool chat_open = true;
static bool spectator, both_here; /* both_here: with both of the fighters it watches */
static bool rollback_active;
static uint32_t my_revision;
static unsigned stale_helds;

bool recomp_live_rollback_active(void) { return rollback_active; }
void recomp_live_match_setup_receive(uint32_t from, const uint8_t *data, size_t size) { (void)from; (void)data; (void)size; }

/* The game's end of a fight, for a host that watches none of it. */
static bool awaits_fight, players_leaving;
static unsigned pair_steps;
static uint32_t stack[16];
uint8_t *recomp_fast_ram = (uint8_t *)stack;
uint8_t *recomp_memory(uint32_t address, size_t width) { (void)width; return (uint8_t *)stack + address; }
uint32_t *recomp_memory_u32_checked(uint32_t address) { return stack + address / 4u; }
bool recomp_game_live_host_awaits_fight(void) { return awaits_fight; }
void recomp_dispatch_indirect_site(uint32_t address, uint32_t saved_esp, const char *member, int line)
{
    (void)saved_esp; (void)member; (void)line;
    CHECK(address == 0x0029dd60u || address == 0x0029f340u);
    if (address == 0x0029dd60u) recomp_runtime.registers.eax = players_leaving;
    else ++pair_steps;
}

unsigned recomp_extra_costumes_units(const RecompCostumeUnit **units) { *units = mine; return mine_count; }
static uint32_t their_blends[700];
static bool swapping;
unsigned recomp_extra_costumes_blends(const uint32_t **blends)
{
    *blends = their_blends;
    return swapping ? 700u : 0u; /* only the other's are asked for */
}
void recomp_extra_costumes_share(const RecompCostumeShare *share) { shared = *share; unshared = false; }
void recomp_extra_costumes_unshare(bool christie) { (void)christie; unshared = true; }
bool recomp_extra_costumes_pin(unsigned character, unsigned id, RecompCostumePin *out)
{
    if (character != 5u || id != 83u) return false;
    *out = (RecompCostumePin){mine[0], 3u, 83u, 0x01000203u};
    return true;
}
static bool watchable = true;
bool recomp_extra_costumes_watchable(const RecompCostumeUnit *unit)
{
    CHECK(unit->hash == mine[0].hash);
    return watchable;
}
void recomp_extra_costumes_show_pins(const RecompCostumePin *shown, unsigned count, bool christie)
{
    pins = count;
    pinned_christie = christie;
    if (count != 0u) pin = shown[0];
}
uint64_t recomp_christie_digest(void) { return my_christie; }
bool recomp_christie_enabled(void) { return matched_christie; }
void recomp_christie_set_matched(bool on) { matched_christie = on && my_christie != 0u; }
void recomp_christie_set_grid_hook(RecompSelectGridHook hook) { grid_hook = hook; }
uint64_t netplay_now_ms(void) { return now; }
bool recomp_live_chat_notice(const char *text, uint64_t now_ms)
{
    (void)now_ms;
    if (!chat_open) return false;
    snprintf(notice, sizeof notice, "%s", text);
    CHECK(strlen(text) <= RECOMP_LIVE_CHAT_TEXT_MAX);
    return true;
}
static RecompLiveTvMode tv_mode = RECOMP_LIVE_TV_IDLE;
RecompLiveTvMode recomp_live_tv_mode(void) { return tv_mode; }
static uint32_t session_players = 2u, match_role = 2u;
void recomp_game_live_screen(RecompGameLiveScreen *screen)
{
    memset(screen, 0, sizeof *screen);
    screen->session_players = session_players;
    screen->match_role = match_role;
}
bool recomp_game_live_fight_pair(uint32_t *local, uint32_t *opponent)
{
    *local = ME;
    *opponent = THEM;
    return !spectator;
}
RecompGameLiveLeave recomp_game_live_leave_action(uint32_t opponent_ina)
{
    CHECK(opponent_ina == THEM);
    return leave_action;
}
void recomp_live_transport_session_player_left(uint32_t virtual_ina, uint64_t xuid)
{
    CHECK(virtual_ina == THEM && xuid == leave_action.opponent_xuid);
    ++left_local;
}
void recomp_live_transport_notify_host_player_left(uint32_t target_ina, uint64_t xuid)
{
    CHECK(target_ina == leave_action.target_ina && xuid == leave_action.opponent_xuid);
    ++left_forward;
}
bool recomp_game_live_fighters(uint32_t pair[2])
{
    pair[0] = THEM;
    pair[1] = spectator ? THEM + 1u : ME;
    return true;
}
/* The swimsuit menu: what each side wears, and which one its keys dress. */
static int16_t worn[2][RECOMP_COSTUME_GIRLS];
static int editable = -1;
static bool suits_on, second_side;
bool recomp_costume_inject_enabled(void) { return suits_on; }
void recomp_costume_menu_set_editable(int team) { editable = team; }
void recomp_costume_menu_reset_selection(void)
{
    for (unsigned g = 0u; g < RECOMP_COSTUME_GIRLS; ++g) worn[0][g] = worn[1][g] = RECOMP_COSTUME_UNSET;
}
void recomp_costume_menu_get_suits(unsigned team, int16_t suits[RECOMP_COSTUME_GIRLS])
{
    memcpy(suits, worn[team], sizeof worn[team]);
}
void recomp_costume_menu_wear_suits(unsigned team, const int16_t suits[RECOMP_COSTUME_GIRLS])
{
    memcpy(worn[team], suits, sizeof worn[team]);
}
static bool accessories_on;
static int16_t donned[2][RECOMP_COSTUME_GIRLS][RECOMP_ACCESSORY_KINDS];
bool recomp_accessory_enabled(void) { return accessories_on; }
void recomp_accessory_reset(void) { memset(donned, 0, sizeof donned); }
int16_t recomp_accessory_worn(unsigned team, int girl, int kind) { return donned[team][girl][kind]; }
void recomp_accessory_wear(unsigned team, int girl, int kind, int16_t id)
{
    if (accessories_on) donned[team][girl][kind] = id;
}
bool recomp_game_live_sides(uint32_t side[2])
{
    side[second_side] = spectator ? THEM + 1u : ME;
    side[!second_side] = THEM;
    return true;
}
static bool in_room = true;
bool recomp_game_live_member(uint32_t ina) { return in_room && ina == THEM; }
void recomp_live_transport_set_content_handler(RecompLiveContentHandler handler) { content = handler; }
void recomp_live_transport_set_guest_filter(RecompLiveGuestFilter with) { filter = with; }
uint32_t recomp_live_transport_local(void) { return ME; }
bool recomp_live_transport_wait_readable(unsigned milliseconds) { now += milliseconds; return false; }
void recomp_live_transport_pump(uint64_t now_ms) { (void)now_ms; }
unsigned recomp_live_transport_peers(uint32_t *virtual_inas, unsigned capacity)
{
    if (!here || capacity == 0u) return 0u;
    virtual_inas[0] = THEM;
    if (!both_here || capacity == 1u) return 1u;
    virtual_inas[1] = THEM + 1u;
    return 2u;
}

/* The other runner is this module over the other lists: asked for a part, it
   swaps them in and lets the module answer itself. */
static uint8_t suits_sent[1u + 2u * RECOMP_COSTUME_GIRLS];
static unsigned suits_sends;
static uint8_t accessories_sent[1u + 2u * RECOMP_COSTUME_GIRLS * RECOMP_ACCESSORY_KINDS];
static unsigned accessories_sends;
static uint8_t answer[RECOMP_LIVE_CONTENT_BYTES];
static size_t answer_size;
bool recomp_live_transport_content_send(uint32_t virtual_ina, const uint8_t *data, size_t size)
{
    CHECK((virtual_ina == THEM || (both_here && virtual_ina == THEM + 1u)) && size <= RECOMP_LIVE_CONTENT_BYTES);
    if (data[0] == 5u) {
        CHECK(size == sizeof suits_sent);
        memcpy(suits_sent, data, sizeof suits_sent);
        ++suits_sends;
        return true;
    }
    if (data[0] == 7u) {
        CHECK(size == sizeof accessories_sent && accessories_on);
        memcpy(accessories_sent, data, sizeof accessories_sent);
        ++accessories_sends;
        return true;
    }
    if (data[0] == 1u || data[0] == 3u) memcpy(&my_revision, data + 2u, 4u);
    if (data[0] == 2u || data[0] == 4u) {
        memcpy(answer, data, size);
        answer_size = size;
        return true;
    }
    if (data[0] == 3u) {
        /* Told this runner has the list; once theirs does too, it says so when asked. */
        CHECK(size == 10u);
        if (memcmp(data + 6u, &their_revision, 4u) != 0) ++stale_helds;
        ++helds;
        if (data[1] == 0u || !confirming || !answering) return true;
        uint8_t held[10] = {3u, 0u};
        memcpy(held + 2u, &their_revision, 4u);
        memcpy(held + 6u, data + 2u, 4u);
        content(virtual_ina, held, sizeof held);
        return true;
    }
    ++asks;
    if (!answering || swapping) return true;
    if (drop_next) { drop_next = false; return true; }
    /* An ask from a runner with another revision: the module's own lists are swapped, not its state. */
    static RecompCostumeUnit kept[MANY];
    const unsigned kept_count = mine_count;
    memcpy(kept, mine, sizeof kept);
    memcpy(mine, theirs, sizeof mine);
    mine_count = theirs_count;
    uint8_t ask[6];
    memcpy(ask, data, sizeof ask);
    memset(ask + 2u, 0, 4u);
    memcpy(ask + 2u, &their_revision, 4u);
    swapping = true;
    content(virtual_ina, ask, sizeof ask);
    swapping = false;
    memcpy(mine, kept, sizeof mine);
    mine_count = kept_count;
    memcpy(answer + 3u, &their_revision, 4u);
    if (answer[0] == 2u) memcpy(answer + 7u, &their_christie, 8u);
    uint8_t part[RECOMP_LIVE_CONTENT_BYTES];
    const size_t part_size = answer_size;
    memcpy(part, answer, part_size);
    content(virtual_ina, part, part_size);
    return true;
}

static void start(void)
{
    recomp_live_costumes_install();
    recomp_live_costumes_set_online(true);
    here = answering = confirming = true;
    asks = helds = 0u;
    notice[0] = '\0';
    ++their_revision;
}

static void fill(RecompCostumeUnit *units, unsigned count, uint64_t base, uint8_t source)
{
    for (unsigned i = 0u; i < count; ++i)
        units[i] = (RecompCostumeUnit){.hash = base + i, .bones = i, .hairs = (uint16_t)(i * 3u), .character = (uint8_t)(i % 15u),
            .group = i % 2u != 0u ? 3u : RECOMP_COSTUME_STANDALONE, .variants = 1u, .source = source};
}

/* Field by field: the struct's padding does not travel. */
static bool same_unit(const RecompCostumeUnit *a, const RecompCostumeUnit *b)
{
    return a->hash == b->hash && a->bones == b->bones && a->hairs == b->hairs && a->character == b->character &&
        a->group == b->group && a->variants == b->variants && a->source == b->source;
}

/* One of the other's messages: a confirmation of this runner's list, a list of one outfit, or an ask. */
enum { SAYS_HELD, SENDS_PART, ASKS };
static void deliver(unsigned kind, uint32_t revision, uint64_t hash)
{
    if (kind == SENDS_PART) {
        uint8_t part[15u + 18u] = {2u, 0u, 1u};
        memcpy(part + 3u, &revision, 4u);
        memcpy(part + 7u, &their_christie, 8u);
        memcpy(part + 15u, &hash, 8u);
        part[15u + 16u] = 1u;
        content(THEM, part, sizeof part);
        return;
    }
    uint8_t message[10] = {kind == ASKS ? 1u : 3u};
    memcpy(message + 2u, &revision, 4u);
    memcpy(message + 6u, &my_revision, 4u);
    content(THEM, message, kind == ASKS ? 6u : sizeof message);
}

/* Late messages of an earlier run of the other runner, mixed in any order with its current
   one's: the fighters agree in time, and never on the earlier run's list. */
static void test_orders(void)
{
    enum { MESSAGES = 4, SETS = 2, COUNTS = MESSAGES + 1 }; /* how many of them came before Character Select */
    theirs_count = 1u;
    fill(theirs, 1u, 222u, RECOMP_COSTUME_SOURCE_DOA4);
    for (unsigned run = 0u; run < SETS * COUNTS; ++run)
        for (unsigned order = 0u; order < 256u; ++order) {
            const unsigned set = run / COUNTS, count = run % COUNTS;
            unsigned at[MESSAGES], used = 0u;
            for (unsigned i = 0u; i < MESSAGES; ++i) used |= 1u << (at[i] = order >> 2u * i & 3u);
            if (used != 15u) continue; /* not each once */
            start();
            answering = false;
            recomp_live_costumes_tick(now);
            for (unsigned i = 0u; i < count; ++i) {
                const unsigned kind = at[i] == 3u ? (set == 0u ? SENDS_PART : SAYS_HELD) : at[i];
                deliver(kind, at[i] == 3u ? their_revision + 1000u : their_revision, at[i] == 3u ? 111u : 222u);
            }
            answering = true;
            const uint64_t before = now;
            grid_hook(0x12u);
            CHECK(now - before < 1500u && shared.count[0] == 1u && shared.units[0][0].hash == 222u);
        }
    /* Its next run has the same list, so the same revision, but not yet this runner's. */
    start();
    recomp_live_costumes_tick(now);
    now += 300u;
    recomp_live_costumes_tick(now);
    const unsigned said = helds;
    deliver(ASKS, their_revision, 0u);
    now += 300u;
    recomp_live_costumes_tick(now);
    CHECK(helds == said + 1u);
}

/* A spectator in the room gets the joint blending of the fighters' outfits too, and no fight
   in one of them before that. */
static void test_spectator(void)
{
    enum { HEADER = 3u + 0x1du };
    fill(theirs, UNITS, 1000u, RECOMP_COSTUME_SOURCE_DOA4);
    theirs_count = UNITS;
    for (unsigned i = 0u; i < 700u; ++i) their_blends[i] = 0x01000000u + i;
    uint8_t header[HEADER] = {0u, 0u, 16u};
    header[3u + 0x10u] = 2u;
    header[3u + 0x18u] = 5u;
    spectator = both_here = true;
    start();
    recomp_live_costumes_tick(now);
    CHECK(shared.local == -1 && shared.count[0] == UNITS && shared.blends == NULL);
    CHECK(filter(THEM, header, sizeof header)); /* two stock outfits */
    header[3u + 0x19u] = 83u;
    CHECK(!filter(THEM, header, sizeof header) && notice[0] == '\0');
    asks = 0u;
    drop_next = true;
    now += 300u;
    recomp_live_costumes_tick(now);
    CHECK(asks == 1u && shared.blends == NULL && !filter(THEM, header, sizeof header));
    now += 300u;
    recomp_live_costumes_tick(now);
    CHECK(asks == 4u && shared.blends != NULL); /* three parts, from one fighter */
    if (shared.blends != NULL) CHECK(memcmp(shared.blends, their_blends, sizeof their_blends) == 0);
    CHECK(filter(THEM, header, sizeof header));
    now += 300u;
    recomp_live_costumes_tick(now);
    CHECK(asks == 4u);
    /* An outfit this player lacks whose stand-in has other bones: none of that fight, with a message. */
    uint8_t frame[3u + 0x170u] = {0u, 0u, 16u}, end[3u + 0x19u] = {0u, 0u, 16u};
    frame[3u + 0x10u] = 4u;
    end[3u + 0x10u] = 10u;
    watchable = false;
    CHECK(!filter(THEM, header, sizeof header) && strstr(notice, "costume with its own body size") != NULL);
    CHECK(!filter(THEM, frame, sizeof frame) && filter(THEM + 1u, frame, sizeof frame));
    CHECK(!filter(THEM, end, sizeof end) && filter(THEM, frame, sizeof frame));
    header[3u + 0x19u] = 0u; /* the next fight has stock outfits */
    CHECK(filter(THEM, header, sizeof header) && filter(THEM, frame, sizeof frame));
    watchable = true;
    /* Parts that do not add up, or of another run's list. */
    uint8_t bad[7u + 4u] = {4u, 0u, 1u};
    memcpy(bad + 3u, &their_revision, 4u);
    content(THEM, bad, sizeof bad - 1u);
    bad[2] = 0u; content(THEM, bad, sizeof bad);
    bad[2] = 200u; content(THEM, bad, sizeof bad);
    bad[1] = 1u; bad[2] = 1u; content(THEM, bad, sizeof bad);
    bad[1] = 0u; bad[2] = 2u; content(THEM, bad, sizeof bad);
    content(THEM, bad, 3u);
    uint8_t big[7u + 4u * 295u] = {4u, 0u, 1u}; /* more than a part holds */
    memcpy(big + 3u, &their_revision, 4u);
    content(THEM, big, sizeof big);
    CHECK(shared.blends != NULL && memcmp(shared.blends, their_blends, sizeof their_blends) == 0);
    ++bad[3];
    bad[2] = 1u;
    content(THEM, bad, sizeof bad);
    now += 300u;
    recomp_live_costumes_tick(now);
    CHECK(asks > 4u);
    spectator = both_here = false;
}

/* The room's host lost, and is out of the pair before its rollback session ends: its list stays
   until then, and is the next pair's before their fight's header. */
static void test_loser_watches(void)
{
    enum { HEADER = 3u + 0x1du };
    uint8_t header[HEADER] = {0u, 0u, 16u};
    header[3u + 0x10u] = 2u;
    header[3u + 0x18u] = 5u;
    header[3u + 0x19u] = 83u;
    both_here = true;
    start();
    recomp_live_costumes_tick(now);
    grid_hook(0x12u);
    CHECK(shared.local == 1);
    spectator = rollback_active = true;
    unshared = false;
    for (unsigned i = 0u; i < 3u; ++i) {
        now += 300u;
        recomp_live_costumes_tick(now);
        CHECK(shared.local == 1);
    }
    session_players = 0u; /* nor does leaving the room take it away */
    recomp_live_costumes_tick(now);
    CHECK(shared.local == 1 && !unshared);
    session_players = 2u;
    rollback_active = false;
    recomp_live_costumes_tick(now);
    CHECK(shared.local == -1 && shared.count[0] == UNITS && shared.blends != NULL);
    CHECK(filter(THEM, header, sizeof header));
    session_players = 0u;
    recomp_live_costumes_tick(now);
    CHECK(unshared);
    session_players = 2u;
    spectator = both_here = false;
}

/* A host held back from a fight still sets the room's next pair when that fight ends. */
static void test_held_back_host(void)
{
    recomp_runtime.registers.esp = sizeof stack;
    spectator = true;
    start();
    recomp_live_costumes_tick(now);
    CHECK(pair_steps == 0u); /* it has the fight, is in it, or is not the host */
    awaits_fight = players_leaving = true;
    recomp_live_costumes_tick(now);
    CHECK(pair_steps == 0u);
    players_leaving = false;
    recomp_live_costumes_tick(now);
    recomp_live_costumes_tick(now);
    CHECK(pair_steps == 2u && recomp_runtime.registers.esp == sizeof stack); /* a step a frame */
    spectator = false; /* the first of them put it in the next pair */
    recomp_live_costumes_tick(now);
    CHECK(pair_steps == 3u);
    rollback_active = true; /* its own fight's session comes first */
    recomp_live_costumes_tick(now);
    CHECK(pair_steps == 3u);
    rollback_active = false;
    awaits_fight = false;
}

/* Each fighter wears what their own player picked, wherever they sit. */
static void test_suits(void)
{
    uint8_t message[1u + 2u * RECOMP_COSTUME_GIRLS] = {5u, 0u, 0u, 0x40u, 1u}; /* the second girl in suit 320 */
    suits_on = true;
    session_players = 2u;
    recomp_costume_menu_reset_selection();
    start();
    suits_sends = 0u;
    recomp_live_costumes_tick(now);
    CHECK(editable == 0 && suits_sends == 1u && worn[1][1] == -1); /* not this player's Start In Favorite */
    now += 100u;
    recomp_live_costumes_tick(now);
    CHECK(suits_sends == 1u);
    worn[0][3] = 40;
    recomp_live_costumes_tick(now);
    CHECK(suits_sends == 2u && suits_sent[7] == 40u && suits_sent[8] == 0u);
    now += 1000u;
    recomp_live_costumes_tick(now);
    CHECK(suits_sends == 3u); /* again, in case one was lost */

    content(THEM, message, sizeof message - 1u);
    content(THEM + 5u, message, sizeof message);
    now += 250u;
    recomp_live_costumes_tick(now);
    CHECK(worn[1][1] == -1);
    content(THEM, message, sizeof message);
    recomp_live_costumes_tick(now);
    CHECK(worn[1][1] == -1); /* a flood of suits cannot load one every frame */
    now += 250u;
    recomp_live_costumes_tick(now);
    CHECK(worn[1][1] == 320 && worn[1][0] == -1 && worn[0][3] == 40);
    now += 10000u; /* they started again without suits */
    recomp_live_costumes_tick(now);
    CHECK(worn[1][1] == -1);
    content(THEM, message, sizeof message);
    now += 1000u;
    in_room = false; /* still connected from an earlier room */
    suits_sends = 0u;
    recomp_live_costumes_tick(now);
    in_room = true;
    CHECK(suits_sends == 0u && worn[1][1] == 320);

    second_side = true; /* the next fight, on the other side */
    recomp_live_costumes_tick(now);
    CHECK(editable == 1 && worn[1][3] == 40 && worn[1][1] == RECOMP_COSTUME_UNSET && worn[0][1] == 320 && worn[0][3] == -1);
    spectator = true;
    recomp_live_costumes_tick(now);
    CHECK(editable == RECOMP_COSTUME_TEAMS && worn[0][1] == 320 && worn[1][3] == -1);
    spectator = second_side = false; /* and back to fighting, in the same suit */
    recomp_live_costumes_tick(now);
    CHECK(editable == 0 && worn[0][3] == 40);

    session_players = 0u;
    recomp_live_costumes_tick(now);
    CHECK(editable == -1 && worn[0][3] == RECOMP_COSTUME_UNSET && worn[1][1] == RECOMP_COSTUME_UNSET);
    session_players = 2u;
    recomp_live_costumes_tick(now);
    CHECK(worn[0][3] == 40); /* another room */
    recomp_live_costumes_set_online(false);
    CHECK(editable == -1);
    recomp_live_costumes_set_online(true);
    recomp_live_costumes_tick(now);
    CHECK(worn[0][3] == RECOMP_COSTUME_UNSET);
    suits_on = false;
}

/* So do accessories, which a player without the pack neither sends nor sees. */
static void test_accessories(void)
{
    uint8_t message[sizeof accessories_sent] = {7u};
    const unsigned at = 1u + 2u * (1u * RECOMP_ACCESSORY_KINDS + RECOMP_ACCESSORY_FACE);
    message[at] = 2501u & 0xffu;
    message[at + 1u] = 2501u >> 8;
    suits_on = true;
    session_players = 2u;
    accessories_on = false;
    start();
    recomp_live_costumes_tick(now);
    content(THEM, message, sizeof message);
    now += 1000u;
    recomp_live_costumes_tick(now);
    CHECK(accessories_sends == 0u && donned[1][1][RECOMP_ACCESSORY_FACE] == 0);

    accessories_on = true;
    now += 250u;
    recomp_live_costumes_tick(now);
    CHECK(donned[1][1][RECOMP_ACCESSORY_FACE] == 2501 && donned[1][1][RECOMP_ACCESSORY_HEAD] == 0);
    accessories_sends = 0u;
    donned[0][3][RECOMP_ACCESSORY_FEET] = 3502;
    recomp_live_costumes_tick(now);
    const unsigned mine_at = 1u + 2u * (3u * RECOMP_ACCESSORY_KINDS + RECOMP_ACCESSORY_FEET);
    CHECK(accessories_sends == 1u && accessories_sent[mine_at] == (3502u & 0xffu) && accessories_sent[mine_at + 1u] == 3502u >> 8);

    message[at] = message[at + 1u] = 0u;
    content(THEM, message, sizeof message - 1u); /* cut short */
    content(THEM + 5u, message, sizeof message); /* from nobody here */
    now += 250u;
    recomp_live_costumes_tick(now);
    CHECK(donned[1][1][RECOMP_ACCESSORY_FACE] == 2501);

    second_side = true; /* the next fight, on the other side */
    recomp_live_costumes_tick(now);
    CHECK(donned[1][3][RECOMP_ACCESSORY_FEET] == 3502 && donned[0][1][RECOMP_ACCESSORY_FACE] == 2501 &&
        donned[0][3][RECOMP_ACCESSORY_FEET] == 0);
    second_side = false;
    recomp_live_costumes_tick(now);
    now += 10000u; /* they started again without the pack */
    recomp_live_costumes_tick(now);
    CHECK(donned[1][1][RECOMP_ACCESSORY_FACE] == 0 && donned[0][3][RECOMP_ACCESSORY_FEET] == 3502);
    recomp_live_costumes_set_online(false);
    CHECK(donned[0][3][RECOMP_ACCESSORY_FEET] == 0);
    recomp_live_costumes_set_online(true);
    suits_on = accessories_on = false;
}

static void set_setting(const char *name, const char *value)
{
#ifdef _WIN32
    _putenv_s(name, value);
#else
    setenv(name, value, 1);
#endif
}

/* A player who turned added costumes and Christie off is not told to add them, only of custom ones. */
static void test_turned_off(void)
{
    fill(theirs, 2u, 1000u, RECOMP_COSTUME_SOURCE_DOA4);
    mine_count = 0u;
    theirs_count = 2u;
    my_christie = 0u;
    their_christie = 7u;
    for (unsigned off = 0u; off < 3u; ++off) {
        set_setting("RECOMP_ADDED_COSTUMES", off != 0u ? "0" : "1");
        set_setting("RECOMP_CHRISTIE", off != 0u ? "0" : "1");
        if (off == 2u) theirs[0].source = RECOMP_COSTUME_SOURCE_UNKNOWN;
        notice[0] = '\0';
        start();
        recomp_live_costumes_tick(now);
        now += 300u;
        recomp_live_costumes_tick(now);
        if (off == 0u) CHECK(strstr(notice, "DOA4 costumes and Christie you don't") != NULL);
        else if (off == 1u) CHECK(notice[0] == '\0');
        else CHECK(strstr(notice, "has custom costumes you don't") != NULL);
    }
    set_setting("RECOMP_ADDED_COSTUMES", "1");
    set_setting("RECOMP_CHRISTIE", "1");
    their_christie = 0u;
    notice[0] = '\0';
}

int main(void)
{
    test_turned_off();
    /* The other has three parts of DOA4 outfits; one part is lost and asked for again. */
    fill(mine, 2u, 100u, RECOMP_COSTUME_SOURCE_DOA3);
    fill(theirs, UNITS, 1000u, RECOMP_COSTUME_SOURCE_DOA4);
    mine_count = 2u;
    theirs_count = UNITS;
    start();
    drop_next = true;
    recomp_live_costumes_tick(now);
    CHECK(asks == 1u);
    recomp_live_costumes_tick(now + 100u);
    CHECK(asks == 1u);
    now += 300u;
    recomp_live_costumes_tick(now);
    CHECK(asks == 4u); /* the lost one again, then each next part at once */
    chat_open = false;
    recomp_live_costumes_tick(now);
    CHECK(notice[0] == '\0');
    chat_open = true;
    now += 300u;
    recomp_live_costumes_tick(now);
    CHECK(strstr(notice, "DOA4 costumes you don't") != NULL && strstr(notice, "PC Settings") != NULL);
    notice[0] = '\0';
    now += 300u;
    recomp_live_costumes_tick(now);
    CHECK(notice[0] == '\0' && asks == 4u && helds == 1u);

    /* More than 32 parts: every DOA5 costume and more. */
    fill(theirs, MANY, 5000u, RECOMP_COSTUME_SOURCE_DOA5);
    theirs_count = MANY;
    start();
    recomp_live_costumes_tick(now);
    CHECK(asks == 40u);
    grid_hook(0x12u);
    CHECK(shared.count[0] == MANY && same_unit(&shared.units[0][MANY - 1u], &theirs[MANY - 1u]));
    recomp_live_costumes_tick(now + 300u);
    CHECK(strstr(notice, "DOA5 costumes you don't") != NULL);
    now += 600u;
    theirs_count = UNITS;
    shared.units[0] = NULL;

    /* DOA1U's come from the DOA2U disc at setup, so there is no disc to add for them. */
    fill(theirs, UNITS, 1000u, RECOMP_COSTUME_SOURCE_DOA1U);
    start();
    recomp_live_costumes_tick(now);
    now += 300u;
    recomp_live_costumes_tick(now);
    CHECK(strstr(notice, "has DOA1U costumes you don't") != NULL && strstr(notice, "PC Settings") == NULL);

    /* Nor does PC Settings import the PlayStation games. */
    fill(theirs, UNITS, 1000u, RECOMP_COSTUME_SOURCE_DOA1);
    theirs[0].source = RECOMP_COSTUME_SOURCE_DOA2HC;
    notice[0] = '\0';
    start();
    recomp_live_costumes_tick(now);
    now += 300u;
    recomp_live_costumes_tick(now);
    CHECK(strstr(notice, "has DOA1 costumes and Hardcore costumes you don't") != NULL &&
        strstr(notice, "PC Settings") == NULL);

    /* As many DOA4 outfits here, one from another conversion: not missing, but different. */
    fill(theirs, 2u, 100u, RECOMP_COSTUME_SOURCE_DOA4);
    fill(mine, 2u, 100u, RECOMP_COSTUME_SOURCE_DOA4);
    ++theirs[1].hash;
    theirs_count = 2u;
    start();
    recomp_live_costumes_tick(now);
    now += 300u;
    recomp_live_costumes_tick(now);
    CHECK(strstr(notice, "DOA4 costumes differ from yours") != NULL && strstr(notice, "you don't") == NULL);
    /* DOA4's hairstyles that fit only there are no difference to speak of. */
    fill(theirs, 2u, 100u, RECOMP_COSTUME_SOURCE_DOA4);
    theirs[2] = (RecompCostumeUnit){.hash = 9u, .group = RECOMP_COSTUME_HAIR, .variants = 1u, .source = RECOMP_COSTUME_SOURCE_DOA4};
    theirs_count = 3u;
    notice[0] = '\0';
    start();
    recomp_live_costumes_tick(now);
    now += 300u;
    recomp_live_costumes_tick(now);
    CHECK(notice[0] == '\0');
    fill(mine, 2u, 100u, RECOMP_COSTUME_SOURCE_DOA3);
    fill(theirs, UNITS, 1000u, RECOMP_COSTUME_SOURCE_DOA1U);
    theirs_count = UNITS;
    start();
    recomp_live_costumes_tick(now);
    now += 300u;
    recomp_live_costumes_tick(now);

    /* Character Select: the lower address's list first, on both machines. */
    grid_hook(0u);
    CHECK(shared.units[0] == NULL); /* not an online select */
    grid_hook(0x12u);
    CHECK(shared.local == 1 && shared.count[0] == UNITS && shared.count[1] == 2u && shared.units[1] == mine);
    CHECK(same_unit(&shared.units[0][129], &theirs[129]) && !shared.christie);
    /* Out of the room, the player's own list is back. */
    session_players = 0u;
    recomp_live_costumes_tick(now);
    CHECK(unshared);
    session_players = 2u;

    /* Another run of the other runner: its ask says so, and its list is read again. */
    ++their_revision;
    theirs_count = 1u;
    uint8_t ask[6] = {1u, 0u};
    memcpy(ask + 2u, &their_revision, 4u);
    content(THEM, ask, sizeof ask);
    now += 300u;
    recomp_live_costumes_tick(now);
    grid_hook(0x12u);
    CHECK(shared.count[0] == 1u);

    /* Parts that do not add up are dropped. */
    start();
    answering = false;
    recomp_live_costumes_tick(now);
    uint8_t bad[15u + 18u] = {2u, 0u, 1u};
    content(THEM, bad, sizeof bad - 1u);
    bad[2] = 0u; content(THEM, bad, sizeof bad);
    bad[2] = 200u; content(THEM, bad, sizeof bad);
    bad[1] = 1u; bad[2] = 1u; content(THEM, bad, sizeof bad);
    bad[1] = 0u; bad[2] = 2u; content(THEM, bad, sizeof bad); /* a first part that is not full */
    content(THEM, bad, 3u);
    const uint64_t before = now;
    grid_hook(0x12u); /* no list: waits, then stock outfits only */
    CHECK(now - before >= 5000u && shared.count[0] == 0u && shared.count[1] == 0u && shared.local == -1 && !matched_christie);
    CHECK(left_local == 0u && left_forward == 0u); /* an opponent the game's table lacks */

    /* This runner has the other's list, but never hears that the other has this one's: the
       other may be about to give up, so no list is built from both, and the match stops. */
    my_christie = their_christie = 5u;
    start();
    confirming = false;
    leave_action = (RecompGameLiveLeave){RECOMP_GAME_LIVE_LEAVE_LOCAL, 7u, 0u};
    recomp_live_costumes_tick(now);
    grid_hook(0x12u);
    CHECK(helds > 10u && shared.count[0] == 0u && shared.count[1] == 0u && !matched_christie);
    CHECK(left_local == 1u && left_forward == 0u && strstr(notice, "match was stopped") != NULL);
    leave_action = (RecompGameLiveLeave){RECOMP_GAME_LIVE_LEAVE_FORWARD, 7u, 0x0300000au};
    grid_hook(0x12u);
    CHECK(left_local == 1u && left_forward == 1u);
    /* The word to the host may be lost: it goes again, and nothing the opponent sends reaches the
       game but the type 6 the runner queues in their name, so neither side plays on alone. */
    const uint8_t lockstep[3u + 0x20u] = {0u, 0u, 9u}, gone[11] = {9u, 0u, 6u};
    CHECK(!filter(THEM, lockstep, sizeof lockstep) && filter(THEM, gone, sizeof gone));
    CHECK(filter(THEM + 1u, lockstep, sizeof lockstep));
    recomp_live_costumes_tick(now);
    CHECK(left_forward == 1u);
    now += 600u;
    recomp_live_costumes_tick(now);
    CHECK(left_forward == 2u && !filter(THEM, lockstep, sizeof lockstep));
    leave_action.opponent_xuid = 0u; /* the host's roster came without them */
    now += 600u;
    recomp_live_costumes_tick(now);
    CHECK(left_forward == 2u && filter(THEM, lockstep, sizeof lockstep));
    leave_action.opponent_xuid = 7u;
    grid_hook(0x12u);
    CHECK(!filter(THEM, lockstep, sizeof lockstep));
    match_role = 1u; /* back in the lobby */
    recomp_live_costumes_tick(now);
    CHECK(filter(THEM, lockstep, sizeof lockstep));
    match_role = 2u;
    left_forward = 1u;
    /* The word comes late, or names a list from an earlier run of this one. */
    uint8_t held[10] = {3u, 1u};
    memcpy(held + 2u, &their_revision, 4u);
    content(THEM, held, sizeof held);
    grid_hook(0x12u);
    CHECK(left_forward == 2u);
    confirming = true;
    grid_hook(0x12u);
    CHECK(left_forward == 2u && shared.count[0] == 1u && shared.christie && matched_christie);
    CHECK(filter(THEM, lockstep, sizeof lockstep)); /* agreed, so the match goes on */
    /* This runner is past Character Select and still answers one waiting there. */
    const unsigned said = helds;
    content(THEM, held, sizeof held);
    CHECK(helds == said + 1u);
    /* From another run of theirs, the word drops the old list. */
    ++their_revision;
    asks = 0u;
    memcpy(held + 2u, &their_revision, 4u);
    content(THEM, held, sizeof held);
    CHECK(helds == said + 1u);
    now += 300u;
    recomp_live_costumes_tick(now);
    CHECK(asks == 1u);

    /* Christie needs the same files on both sides. */
    my_christie = 5u;
    their_christie = 0u;
    start();
    recomp_live_costumes_tick(now);
    recomp_live_costumes_tick(now);
    grid_hook(0x12u);
    CHECK(!shared.christie && !matched_christie);
    their_christie = 5u;
    start();
    recomp_live_costumes_tick(now);
    grid_hook(0x12u);
    CHECK(shared.christie && matched_christie);

    /* DOA TV: the note names the outfit at its ID, and a Christie fight needs her. */
    uint8_t note[RECOMP_LIVE_COSTUMES_NOTE];
    const uint8_t picks[4] = {5u, 83u, 6u, 2u}, her[4] = {20u, 0u, 6u, 2u};
    size_t size = recomp_live_costumes_tv_note(picks, 2u, note);
    CHECK(recomp_live_costumes_tv_show(picks, 2u, note, size) == NULL && pins == 1u && pin.first == 3u);
    CHECK(same_unit(&pin.unit, &mine[0]) && pin.id == 83u && pin.blends == 0x01000203u && pinned_christie);
    CHECK(recomp_live_costumes_tv_show(her, 2u, note, size) == NULL);
    CHECK(recomp_live_costumes_tv_show(her, 2u, note, size - 1u) != NULL);
    pins = 0u;
    watchable = false; /* nor with other bones than the fight's, and the list stays as it was */
    const char *why = recomp_live_costumes_tv_show(picks, 2u, note, size);
    CHECK(why != NULL && strstr(why, "custom costumes") != NULL && pins == 0u);
    watchable = true;
    note[0] ^= 1u;
    why = recomp_live_costumes_tv_show(her, 2u, note, size);
    CHECK(why != NULL && strstr(why, "Christie") != NULL && recomp_live_costumes_tv_show(picks, 2u, note, size) == NULL);

    /* A spectator without her misses that fight's records, not the next one's. */
    my_christie = 0u;
    their_christie = 5u;
    spectator = true;
    start();
    recomp_live_costumes_tick(now);
    uint8_t header[3u + 0x1du] = {0u, 0u, 16u}, frame[3u + 0x170u] = {0u, 0u, 16u}, end[3u + 0x19u] = {0u, 0u, 16u};
    header[3u + 0x10u] = 2u;
    frame[3u + 0x10u] = 4u;
    end[3u + 0x10u] = 10u;
    header[3u + 0x18u] = 20u;
    CHECK(!filter(THEM, header, sizeof header) && !filter(THEM, frame, sizeof frame) && strstr(notice, "Christie") != NULL);
    CHECK(!filter(THEM, end, sizeof end) && filter(THEM, frame, sizeof frame));
    header[3u + 0x18u] = 5u;
    CHECK(filter(THEM, header, sizeof header) && filter(THEM, frame, sizeof frame));

    /* Only the fighter whose record names her is held back, whatever another peer sends. */
    header[3u + 0x18u] = 20u;
    CHECK(filter(THEM + 9u, header, sizeof header) && filter(THEM, frame, sizeof frame));
    CHECK(!filter(THEM, header, sizeof header) && filter(THEM + 1u, frame, sizeof frame));
    /* A fighter drops nothing, even when it was a spectator a moment ago. */
    spectator = false;
    CHECK(filter(THEM, frame, sizeof frame) && filter(THEM, header, sizeof header));
    /* Leaving the room or going offline forgets the fight. */
    spectator = true;
    CHECK(!filter(THEM, header, sizeof header));
    session_players = 0u;
    recomp_live_costumes_tick(now);
    session_players = 2u;
    CHECK(filter(THEM, frame, sizeof frame) && !filter(THEM, header, sizeof header));
    recomp_live_costumes_set_online(false);
    recomp_live_costumes_set_online(true);
    CHECK(filter(THEM, frame, sizeof frame));
    /* DOA TV judged its own header already, and its shadow host has no list. */
    tv_mode = RECOMP_LIVE_TV_WATCHING;
    CHECK(filter(THEM, header, sizeof header) && filter(THEM, frame, sizeof frame));
    tv_mode = RECOMP_LIVE_TV_IDLE;

    /* With her files too, the fight waits for the list that says they are the same. */
    my_christie = 5u;
    start();
    answering = false;
    recomp_live_costumes_tick(now);
    CHECK(!filter(THEM, header, sizeof header) && !filter(THEM, frame, sizeof frame));
    answering = true;
    now += 300u;
    recomp_live_costumes_tick(now);
    CHECK(!filter(THEM, frame, sizeof frame)); /* until the game asks for the header again */
    CHECK(filter(THEM, header, sizeof header) && filter(THEM, frame, sizeof frame));
    their_christie = 6u;
    start();
    recomp_live_costumes_tick(now);
    CHECK(!filter(THEM, header, sizeof header) && !filter(THEM, frame, sizeof frame));

    CHECK(stale_helds == 0u);
    their_christie = my_christie = 0u;
    spectator = false;
    test_orders();
    CHECK(stale_helds != 0u);
    test_spectator();
    test_loser_watches();
    test_held_back_host();
    test_suits();
    test_accessories();

    if (failures == 0) printf("live costumes: ok\n");
    return failures == 0 ? 0 : 1;
}
