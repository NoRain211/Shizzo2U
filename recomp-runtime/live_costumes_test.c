/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "live_costumes.h"

#include "christie.h"
#include "extra_costumes.h"
#include "game_state.h"
#include "live_chat.h"
#include "live_transport.h"
#include "live_tv.h"
#include "mod_loader.h"
#include "netplay_wire.h"

#include <stdio.h>
#include <string.h>

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); ++failures; } } while (0)

enum { ME = 0x0200000au, THEM = 0x0100000au, UNITS = 130u };
RecompRuntime recomp_runtime;

/* What this runner has, and what the other sends: 130 outfits take 3 parts. */
static RecompCostumeUnit mine[UNITS], theirs[UNITS];
static unsigned mine_count, theirs_count;
static uint64_t my_christie, their_christie;
static RecompSelectGridHook grid_hook;
static RecompLiveContentHandler content;
static RecompLiveGuestFilter filter;
static uint64_t now = 1000u;
static bool here, answering, drop_next, matched_christie, pinned_christie, unshared;
static unsigned asks, pins;
static RecompCostumePin pin;
static RecompCostumeShare shared;
static uint32_t their_revision = 9u;
static char notice[200];
static bool chat_open = true;
static bool spectator;

unsigned recomp_extra_costumes_units(const RecompCostumeUnit **units) { *units = mine; return mine_count; }
void recomp_extra_costumes_share(const RecompCostumeShare *share) { shared = *share; unshared = false; }
void recomp_extra_costumes_unshare(bool christie) { (void)christie; unshared = true; }
bool recomp_extra_costumes_pin(unsigned character, unsigned id, RecompCostumePin *out)
{
    if (character != 5u || id != 83u) return false;
    *out = (RecompCostumePin){mine[0], 3u};
    return true;
}
void recomp_extra_costumes_show_pins(const RecompCostumePin *shown, unsigned count, bool christie)
{
    pins = count;
    pinned_christie = christie;
    if (count != 0u) pin = shown[0];
}
uint64_t recomp_christie_digest(void) { return my_christie; }
bool recomp_christie_enabled(void) { return matched_christie; }
bool recomp_christie_first_cat(char *path, size_t size) { snprintf(path, size, "cat"); return true; }
uint32_t recomp_mod_cat_bones(const char *path) { (void)path; return 77u; }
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
RecompLiveTvMode recomp_live_tv_mode(void) { return RECOMP_LIVE_TV_IDLE; }
static uint32_t session_players = 2u;
void recomp_game_live_screen(RecompGameLiveScreen *screen)
{
    memset(screen, 0, sizeof *screen);
    screen->session_players = session_players;
}
bool recomp_game_live_fight_pair(uint32_t *local, uint32_t *opponent)
{
    *local = ME;
    *opponent = THEM;
    return !spectator;
}
bool recomp_game_live_fighters(uint32_t pair[2])
{
    pair[0] = THEM;
    pair[1] = spectator ? THEM + 1u : ME;
    return true;
}
void recomp_live_transport_set_content_handler(RecompLiveContentHandler handler) { content = handler; }
void recomp_live_transport_set_guest_filter(RecompLiveGuestFilter with) { filter = with; }
uint32_t recomp_live_transport_local(void) { return ME; }
bool recomp_live_transport_wait_readable(unsigned milliseconds) { now += milliseconds; return false; }
void recomp_live_transport_pump(uint64_t now_ms) { (void)now_ms; }
unsigned recomp_live_transport_peers(uint32_t *virtual_inas, unsigned capacity)
{
    if (!here || capacity == 0u) return 0u;
    virtual_inas[0] = THEM;
    return 1u;
}

/* The other runner is this module over the other lists: asked for a part, it
   swaps them in and lets the module answer itself. */
static uint8_t answer[RECOMP_LIVE_CONTENT_BYTES];
static size_t answer_size;
static bool swapping;
bool recomp_live_transport_content_send(uint32_t virtual_ina, const uint8_t *data, size_t size)
{
    CHECK(virtual_ina == THEM && size <= RECOMP_LIVE_CONTENT_BYTES);
    if (data[0] == 2u) {
        memcpy(answer, data, size);
        answer_size = size;
        return true;
    }
    ++asks;
    if (!answering || swapping) return true;
    if (drop_next) { drop_next = false; return true; }
    /* An ask from a runner with another revision: the module's own lists are swapped, not its state. */
    RecompCostumeUnit kept[UNITS];
    const unsigned kept_count = mine_count;
    memcpy(kept, mine, sizeof kept);
    memcpy(mine, theirs, sizeof mine);
    mine_count = theirs_count;
    uint8_t ask[6];
    memcpy(ask, data, sizeof ask);
    memset(ask + 2u, 0, 4u);
    memcpy(ask + 2u, &their_revision, 4u);
    swapping = true;
    content(THEM, ask, sizeof ask);
    swapping = false;
    memcpy(mine, kept, sizeof mine);
    mine_count = kept_count;
    memcpy(answer + 3u, &their_revision, 4u);
    memcpy(answer + 7u, &their_christie, 8u);
    uint8_t part[RECOMP_LIVE_CONTENT_BYTES];
    const size_t part_size = answer_size;
    memcpy(part, answer, part_size);
    content(THEM, part, part_size);
    return true;
}

static void start(void)
{
    recomp_live_costumes_install();
    recomp_live_costumes_set_online(true);
    here = answering = true;
    asks = 0u;
    notice[0] = '\0';
    ++their_revision;
}

static void fill(RecompCostumeUnit *units, unsigned count, uint64_t base, uint8_t source)
{
    for (unsigned i = 0u; i < count; ++i)
        units[i] = (RecompCostumeUnit){.hash = base + i, .bones = i, .hairs = (uint16_t)(i * 3u), .character = (uint8_t)(i % 15u),
            .group = i % 2u != 0u ? 3u : RECOMP_COSTUME_STANDALONE, .variants = 1u, .source = source};
}

int main(void)
{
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
    recomp_live_costumes_tick(now);
    CHECK(strstr(notice, "DOA4 costumes you don't") != NULL && strstr(notice, "PC Settings") != NULL);
    notice[0] = '\0';
    recomp_live_costumes_tick(now);
    CHECK(notice[0] == '\0' && asks == 4u);

    /* Character Select: the lower address's list first, on both machines. */
    grid_hook(0u);
    CHECK(shared.units[0] == NULL); /* not an online select */
    grid_hook(0x12u);
    CHECK(shared.local == 1 && shared.count[0] == UNITS && shared.count[1] == 2u && shared.units[1] == mine);
    CHECK(memcmp(&shared.units[0][129], &theirs[129], sizeof theirs[0]) == 0 && !shared.christie);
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
    CHECK(shared.christie && matched_christie && shared.christie_bones == 77u);

    /* DOA TV: the note names the outfit at its ID, and a Christie fight needs her. */
    uint8_t note[RECOMP_LIVE_COSTUMES_NOTE];
    const uint8_t picks[4] = {5u, 83u, 6u, 2u}, her[4] = {20u, 0u, 6u, 2u};
    size_t size = recomp_live_costumes_tv_note(picks, 2u, note);
    CHECK(recomp_live_costumes_tv_show(picks, 2u, note, size) && pins == 1u && pin.first == 3u);
    CHECK(memcmp(&pin.unit, &mine[0], sizeof mine[0]) == 0 && pinned_christie);
    CHECK(recomp_live_costumes_tv_show(her, 2u, note, size));
    CHECK(!recomp_live_costumes_tv_show(her, 2u, note, size - 1u));
    note[0] ^= 1u;
    CHECK(!recomp_live_costumes_tv_show(her, 2u, note, size) && recomp_live_costumes_tv_show(picks, 2u, note, size));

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

    if (failures == 0) printf("live costumes: ok\n");
    return failures == 0 ? 0 : 1;
}
