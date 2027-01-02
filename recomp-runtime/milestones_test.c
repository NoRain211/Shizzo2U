/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The acceptance milestones on synthetic guest state: what counts as progress,
   what a short flicker or a rewind must not count, and that nothing is written. */
#include "d3d8_adapter.h"
#include "game_guest_structs.h"
#include "game_rollback_config.h"
#include "milestones.h"
#include "runtime.h"
#include "synctest.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            fprintf(stderr, "milestones_test: %d: %s\n", __LINE__, #condition); \
            ++failures; \
        } \
    } while (0)

RecompRuntime recomp_runtime;
uint8_t *recomp_fast_ram;
static uint8_t *before;
enum { RAM_USED = 0x01000000u }; /* covers every address game_state.c reads */

uint8_t *recomp_memory(uint32_t address, size_t width)
{
    if (address >= RAM_USED || width > RAM_USED - address) abort();
    return recomp_fast_ram + address;
}

uint32_t *recomp_memory_u32_checked(uint32_t address)
{
    return (uint32_t *)(void *)recomp_memory(address, 4u);
}

uint32_t recomp_d3d8_swap_caller(void) { return 0x00282947u; }

static void put8(uint32_t address, uint8_t value) { recomp_fast_ram[address] = value; }
static void set_life(unsigned side, uint8_t value)
{
    put8(GUEST_FIELD_AT(GUEST_MATCH_SIDES, side, GuestMatchSide, life), value);
}

static uint32_t swap;

/* Runs swaps and returns the milestone that asked to stop, checking that guest RAM was only read. */
static const char *run(unsigned swaps)
{
    const char *stop = NULL;
    memcpy(before, recomp_fast_ram, RAM_USED);
    while (swaps-- != 0u && stop == NULL) stop = recomp_milestones_frame(++swap);
    CHECK(memcmp(before, recomp_fast_ram, RAM_USED) == 0);
    return stop;
}

static bool is(const char *stop, const char *name) { return stop != NULL && strcmp(stop, name) == 0; }

static void enter_menu(void) { put8(GUEST_GAME_MODE_STATE, GUEST_GAME_MODE_FRONTEND); }

static void enter_fight(uint8_t mode)
{
    put8(GUEST_GAME_MODE_STATE, 5u);
    put8(GUEST_BATTLE_GAME_MODE, mode);
    put8(GUEST_BATTLE_STATE, 2u);
    put8(GUEST_ROUND_TIMER, 60u);
    set_life(0u, 200u);
    set_life(1u, 200u);
}

static void begin(const char *spec)
{
    memset(recomp_fast_ram, 0, RAM_USED);
    recomp_synctest_configure(false, 1u, false);
    recomp_milestones_reset();
    CHECK(recomp_milestones_stop_on(spec));
}

static void test_spec(void)
{
    static const char *const bad[] = {"", "fight", "fight_startx", "fight_start:", "fight_start:0", "fight_start:-1",
        "fight_start:2x", ":2", "menu: 1"};
    for (size_t i = 0u; i < sizeof bad / sizeof bad[0]; ++i) CHECK(!recomp_milestones_stop_on(bad[i]));
    CHECK(recomp_milestones_stop_on("menu") && recomp_milestones_stop_on("round_end:12"));
}

static void test_progress(void)
{
    begin("menu");
    CHECK(run(500u) == NULL); /* the title screen is no milestone, however long */
    enter_menu();
    CHECK(is(run(RECOMP_MILESTONE_HOLD), "menu"));

    begin("fight_start");
    enter_menu();
    CHECK(run(100u) == NULL);
    enter_fight(3u);
    put8(recomp_game_rollback_doa2u.state.battle_demo_scene_addr, 1u);
    CHECK(run(100u) == NULL); /* the attract demo's fight */
    put8(recomp_game_rollback_doa2u.state.battle_demo_scene_addr, 0u);
    put8(recomp_game_rollback_doa2u.state.battle_players_addr, 4u);
    CHECK(run(100u) == NULL); /* a watched one */
    put8(recomp_game_rollback_doa2u.state.battle_players_addr, 0u);
    CHECK(is(run(RECOMP_MILESTONE_HOLD), "fight_start"));

    begin("match_end");
    enter_fight(7u);
    CHECK(run(100u) == NULL);
    enter_menu();
    CHECK(run(100u) == NULL); /* quit before a round ended */
    enter_fight(7u);
    CHECK(run(100u) == NULL);
    set_life(1u, 0u);
    CHECK(run(100u) == NULL);
    enter_menu();
    CHECK(is(run(100u), "match_end"));
}

static void test_counts(void)
{
    begin("round_end:2");
    enter_fight(6u);
    CHECK(run(100u) == NULL);
    set_life(0u, 0u);
    CHECK(run(RECOMP_MILESTONE_HOLD - 1u) == NULL); /* a KO that a rewind takes back */
    set_life(0u, 1u);
    CHECK(run(100u) == NULL);
    set_life(0u, 0u);
    CHECK(run(100u) == NULL);
    set_life(0u, 200u);
    CHECK(run(100u) == NULL);
    put8(GUEST_TASKS_SUSPENDED, 1u);
    CHECK(run(100u) == NULL); /* a pause ends no round */
    put8(GUEST_TASKS_SUSPENDED, 0u);
    CHECK(run(100u) == NULL);
    put8(GUEST_ROUND_TIMER, 0u); /* time over */
    CHECK(is(run(100u), "round_end"));
}

/* A KO freeze shorter than the hold runs straight into the replay (4), as Survival's does. */
static void test_short_ko(void)
{
    begin("round_end");
    enter_fight(6u);
    CHECK(run(100u) == NULL);
    set_life(0u, 0u);
    put8(GUEST_BATTLE_STATE, 3u);
    CHECK(run(15u) == NULL);
    put8(GUEST_BATTLE_STATE, 4u);
    CHECK(is(run(RECOMP_MILESTONE_HOLD), "round_end"));
}

static void test_pause(void)
{
    begin("fight_start:2");
    enter_fight(3u);
    CHECK(run(100u) == NULL);
    put8(GUEST_PAUSE_MENU_OPEN, 1u);
    CHECK(run(100u) == NULL);
    put8(GUEST_PAUSE_MENU_OPEN, 0u);
    CHECK(run(100u) == NULL); /* the same round goes on */
    set_life(1u, 0u);
    CHECK(run(100u) == NULL);
    set_life(1u, 200u);
    CHECK(is(run(100u), "fight_start"));
}

static void test_synctest(void)
{
    begin("synctest_fight:3");
    enter_menu();
    CHECK(run(100u) == NULL);
    for (unsigned i = 0u; i < 10u; ++i) CHECK(recomp_milestones_synctest_match(swap) == NULL);
    enter_fight(3u);
    /* A brief transition into FIGHT must not count before the phase has held. */
    CHECK(run(RECOMP_MILESTONE_HOLD - 1u) == NULL);
    CHECK(recomp_milestones_synctest_match(swap) == NULL);
    CHECK(run(1u) == NULL);
    CHECK(recomp_milestones_synctest_match(swap) == NULL && recomp_milestones_synctest_match(swap) == NULL);
    /* After KO or while paused, current progress is no longer FIGHT even while the held phase lags. */
    set_life(1u, 0u);
    CHECK(run(1u) == NULL);
    CHECK(recomp_milestones_synctest_match(swap) == NULL);
    set_life(1u, 200u);
    put8(GUEST_PAUSE_MENU_OPEN, 1u);
    CHECK(run(1u) == NULL);
    CHECK(recomp_milestones_synctest_match(swap) == NULL);
    put8(GUEST_PAUSE_MENU_OPEN, 0u);
    CHECK(run(1u) == NULL);
    CHECK(is(recomp_milestones_synctest_match(swap), "synctest_fight"));
}

static uint32_t stub_state;
static void stub_save(void *out) { memcpy(out, &stub_state, sizeof stub_state); }
static void stub_restore(const void *in) { memcpy(&stub_state, in, sizeof stub_state); }

/* A SyncTest window longer than RECOMP_MILESTONE_HOLD can commit a round end and
   enter the next round before rewinding; replaying that window must not count the
   round end twice, while the next forward round must still advance the count. */
static void test_synctest_long_replay(void)
{
    static const RecompSyncTestModule mod = {"stub", sizeof stub_state, stub_save, stub_restore};
    enum { WINDOW = RECOMP_MILESTONE_HOLD * 2u + 10u };

    begin("round_end:2");
    recomp_synctest_set_modules(&mod, 1u);
    recomp_synctest_set_guest_ram(NULL, 0u, false);
    enter_fight(3u);
    CHECK(run(RECOMP_MILESTONE_HOLD) == NULL);

    recomp_synctest_configure(true, WINDOW, true);
    CHECK(recomp_synctest_frame(++swap) == RECOMP_SYNCTEST_RUNNING); /* baseline */
    CHECK(!recomp_synctest_replaying());

    /* Forward window: round 1 ends (commits round_end:1), then round 2 starts. */
    for (unsigned f = 0u; f < WINDOW; ++f) {
        set_life(1u, f < RECOMP_MILESTONE_HOLD + 5u ? 0u : 200u);
        CHECK(recomp_milestones_frame(++swap) == NULL);
        CHECK(recomp_synctest_frame(swap) == RECOMP_SYNCTEST_RUNNING);
    }
    CHECK(recomp_synctest_replaying());

    /* Replay of the same window: must not commit round_end:2. */
    RecompSyncTestResult res = RECOMP_SYNCTEST_RUNNING;
    for (unsigned f = 0u; f < WINDOW; ++f) {
        set_life(1u, f < RECOMP_MILESTONE_HOLD + 5u ? 0u : 200u);
        CHECK(recomp_milestones_frame(++swap) == NULL);
        res = recomp_synctest_frame(swap);
        CHECK(res == (f + 1u == WINDOW ? RECOMP_SYNCTEST_MATCH : RECOMP_SYNCTEST_RUNNING));
    }
    CHECK(!recomp_synctest_replaying());

    /* Next forward round ends: must now reach round_end:2. */
    set_life(1u, 0u);
    CHECK(is(run(RECOMP_MILESTONE_HOLD), "round_end"));
    recomp_synctest_configure(false, 1u, false);
}

int main(void)
{
    recomp_fast_ram = calloc(1u, RAM_USED);
    before = malloc(RAM_USED);
    if (recomp_fast_ram == NULL || before == NULL) return 1;
    test_spec();
    test_progress();
    test_counts();
    test_short_ko();
    test_pause();
    test_synctest();
    test_synctest_long_replay();
    if (failures == 0) puts("milestones_test: all checks passed");
    return failures != 0;
}
