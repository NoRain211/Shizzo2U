/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Synthetic unit test for DOA1U rollback config (doa1u_rollback_config.c),
   game_state.c under DOA1U config, and DOA1U fight hooks (doa1u_live_fight.c). */
#include "doa1u_rollback_config.h"
#include "game_rollback_config.h"
#include "game_state.h"
#include "guest_snapshot.h"
#include "kernel_abi.h"
#include "live_fight.h"
#include "live_fight_rules.h"
#include "live_session.h"
#include "runtime.h"
#include "synctest.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            fprintf(stderr, "doa1u_live_fight_test: %s:%d: %s\n", __FILE__, __LINE__, #condition); \
            ++failures; \
        } \
    } while (0)

RecompRuntime recomp_runtime;
uint8_t *recomp_fast_ram;

uint8_t *recomp_memory(uint32_t address, size_t width)
{
    if (address >= RECOMP_XBOX_RAM_SIZE || width > RECOMP_XBOX_RAM_SIZE - address) {
        fprintf(stderr, "doa1u_live_fight_test: guest address %08x+%zu out of range\n", address, width);
        abort();
    }
    return recomp_fast_ram + address;
}

uint32_t *recomp_memory_u32_checked(uint32_t address)
{
    return (uint32_t *)(void *)recomp_memory(address, sizeof(uint32_t));
}

static void put32(uint32_t address, uint32_t value) { memcpy(recomp_memory(address, 4u), &value, 4u); }
static void put64(uint32_t address, uint64_t value) { memcpy(recomp_memory(address, 8u), &value, 8u); }

/* --- Stubs for netplay_session.cpp, synctest.c, and lifted Doa1.xbe bodies --- */

static bool live_on;
static bool session_enabled;
static bool synctest_on;
static bool session_active;
static bool skip_hidden_draw;
static uint32_t session_frame;
static unsigned round_starts;
static uint32_t started_opponent;
static unsigned stop_requests;
static unsigned lockstep_resets;

static unsigned orig_battle_state_calls;
static uint32_t battle_state_next_value;
static unsigned orig_lockstep_frame_calls;
static unsigned orig_request_stop_calls;
static unsigned orig_blink_calls;
static unsigned orig_hud_draw_calls;
static unsigned orig_hud_reset_calls;
static unsigned orig_fade_draw_calls;

bool recomp_netplay_session_live(void) { return live_on; }
bool recomp_netplay_session_enabled(void) { return session_enabled; }
bool recomp_synctest_enabled(void) { return synctest_on; }
bool recomp_live_rollback_active(void) { return session_active; }
bool recomp_live_rollback_hidden(void) { return false; }
bool recomp_live_skip_hidden_draw(void) { return skip_hidden_draw; }
uint32_t recomp_live_rollback_frame(void) { return session_frame; }
void recomp_live_round_started(uint32_t opponent_ina)
{
    ++round_starts;
    started_opponent = opponent_ina;
}
void recomp_live_request_stop(void) { ++stop_requests; }

void sub_00033800(void)
{
    ++orig_battle_state_calls;
    put32(0x0033227cu, battle_state_next_value);
    recomp_runtime.registers.esp += 4u;
}
void sub_00075FF0(void)
{
    ++orig_lockstep_frame_calls;
    recomp_runtime.registers.esp += 4u;
}
void sub_00070730(void)
{
    ++orig_request_stop_calls;
    recomp_runtime.registers.esp += 4u;
}
void sub_0003F1F0(void)
{
    ++orig_blink_calls;
    recomp_runtime.registers.esp += 4u;
}
void sub_000A06D0(void)
{
    ++orig_hud_draw_calls;
    recomp_runtime.registers.esp += 4u;
}
void sub_0009FA90(void)
{
    ++orig_hud_reset_calls;
    recomp_runtime.registers.esp += 4u;
}
void sub_00036240(void)
{
    ++orig_fade_draw_calls;
    recomp_runtime.registers.esp += 4u;
}

void recomp_dispatch_indirect_site(uint32_t address, uint32_t saved_esp, const char *member, int line)
{
    (void)saved_esp;
    (void)member;
    (void)line;
    if (address == 0x00070730u) {
        recomp_live_fight_lookup(address)();
        return;
    }
    if (address == 0x00070460u) {
        ++lockstep_resets;
        put32(0x00903eccu, 3u);
        put32(0x009031c4u, 1u);
    }
}

static uint32_t ina(uint8_t a, uint8_t b, uint8_t c, uint8_t d)
{
    const uint8_t bytes[4] = {a, b, c, d};
    uint32_t value;
    memcpy(&value, bytes, sizeof value);
    return value;
}

static void reset_ram(void)
{
    memset(recomp_fast_ram, 0, RECOMP_XBOX_RAM_SIZE);
    recomp_runtime.registers.esp = 0x00010000u;
    live_on = session_enabled = synctest_on = session_active = skip_hidden_draw = false;
    session_frame = 0u;
    round_starts = started_opponent = stop_requests = lockstep_resets = 0u;
    orig_battle_state_calls = orig_lockstep_frame_calls = orig_request_stop_calls = 0u;
    orig_blink_calls = orig_hud_draw_calls = orig_hud_reset_calls = orig_fade_draw_calls = 0u;
}

static void test_hash_ranges_and_equivalence(void)
{
    RecompRamRange ignored[RECOMP_SNAPSHOT_HASH_RANGES];
    const size_t count = recomp_live_hash_ignored(ignored, RECOMP_SNAPSHOT_HASH_RANGES);
    CHECK(count > 5u);

    const RecompRamRange *kept, *own;
    size_t kept_count, own_count;
    recomp_live_hash_spans(&kept, &kept_count, &own, &own_count);
    CHECK(kept_count > 20u && own_count == 0u);

    /* Kept and ignored ranges must all be strictly sorted and non-overlapping. */
    for (size_t i = 0u; i < kept_count; ++i) {
        CHECK(kept[i].stop > kept[i].start);
        if (i > 0u) CHECK(kept[i].start > kept[i - 1u].stop);
    }
    for (size_t i = 0u; i < count; ++i) {
        CHECK(ignored[i].stop > ignored[i].start);
        if (i > 0u) CHECK(ignored[i].start >= ignored[i - 1u].stop);
    }

    const RecompRamRange *const clear = recomp_game_rollback_doa1u.fight.session_clear_ranges;
    for (size_t i = 0u; i < recomp_game_rollback_doa1u.fight.session_clear_range_count; ++i) {
        CHECK(clear[i].stop > clear[i].start);
        if (i > 0u) CHECK(clear[i].start >= clear[i - 1u].stop);
    }

    /* Fast range hash must equal whole-RAM hash with ignored ranges zeroed. */
    uint64_t x = 0x9e3779b97f4a7c15ull;
    for (size_t i = 0u; i < RECOMP_XBOX_RAM_SIZE; i += 8u) {
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        memcpy(recomp_fast_ram + i, &x, sizeof x);
    }
    RecompGuestSnapshots snapshots;
    uint64_t slow = 0u, fast = 1u;
    CHECK(recomp_snapshots_init(&snapshots, recomp_fast_ram, RECOMP_XBOX_RAM_SIZE, false, 1u));
    CHECK(recomp_snapshots_hash(&snapshots, ignored, count, &slow));
    CHECK(recomp_snapshots_hash_ranges(recomp_fast_ram, RECOMP_XBOX_RAM_SIZE, kept, kept_count, own, own_count, &fast));
    CHECK(slow == fast);

    /* What each PC keeps from before the match must not affect the hash; the fight must. */
    static const uint32_t local[] = {
        0x002bf294u, /* stage tile animation */
        0x002c6a0cu, /* title screen logo tiles, random on each PC */
        0x002cef0cu, /* hair and cloth angles in the model trees */
        0x00301fb0u, /* computer opponent state from an offline fight */
        0x003047f8u, /* camera */
        0x0030d8e9u, 0x0030d8ebu, /* either side of the round timer */
        0x0030f9b4u, /* g_player_pad_index */
        0x003321e0u, /* g_local_fighter_side */
        0x006ea960u, /* effect particles */
        0x00900000u, /* the Live layer */
    };
    for (size_t i = 0u; i < sizeof local / sizeof *local; ++i) recomp_fast_ram[local[i]] ^= 1u;
    CHECK(recomp_snapshots_hash_ranges(recomp_fast_ram, RECOMP_XBOX_RAM_SIZE, kept, kept_count, own, own_count, &fast) &&
        fast == slow);

    static const uint32_t fight[] = {
        0x00301e78u, /* input history */
        0x0030ae18u, /* g_fight_phase */
        0x0030d8eau, /* g_round_timer_seconds */
        0x0030d9c0u, 0x0030da18u, /* both fighters' life */
        0x0030c258u, /* bone positions */
        0x0033227cu, /* g_battle_state */
        0x0033759bu, /* KO replay ring */
        0x00348900u, 0x00348960u, /* active attack hitboxes */
    };
    for (size_t i = 0u; i < sizeof fight / sizeof *fight; ++i) {
        recomp_fast_ram[fight[i]] ^= 1u;
        CHECK(recomp_snapshots_hash_ranges(recomp_fast_ram, RECOMP_XBOX_RAM_SIZE, kept, kept_count, own, own_count, &fast) &&
            fast != slow);
        recomp_fast_ram[fight[i]] ^= 1u;
    }
    recomp_snapshots_free(&snapshots);
}

static void test_game_state_predicates(void)
{
    reset_ram();
    CHECK(!recomp_game_in_fight());
    CHECK(!recomp_game_round_live());
    CHECK(!recomp_game_in_active_fight());
    CHECK(!recomp_game_live_overlay_saves());

    /* Battle scene, non-attract submode, fighting state + phase 1 + live timer & HP. */
    *recomp_memory(0x0030c680u, 1u) = 1u;
    *recomp_memory(0x0030ae30u, 1u) = 0u;
    put32(0x0033227cu, 1u);
    *recomp_memory(0x0030ae18u, 1u) = 1u;
    *recomp_memory(0x0030d8eau, 1u) = 60u;
    *recomp_memory(0x0030d9c0u, 1u) = 160u;
    *recomp_memory(0x0030d9c0u + 0x58u, 1u) = 160u;
    CHECK(recomp_game_in_fight());
    CHECK(recomp_game_round_live());
    CHECK(recomp_game_in_active_fight());

    /* Attract demo (g_battle_submode == 4) is excluded from fights. */
    *recomp_memory(0x0030ae30u, 1u) = 4u;
    CHECK(!recomp_game_in_fight());
    CHECK(!recomp_game_in_active_fight());
    *recomp_memory(0x0030ae30u, 1u) = 0u;

    /* Online pause menu (0x9237e0 != 0) marks overlay save active (closes rollback window)
       and drops out of active fight. */
    put32(0x009237e0u, 2u);
    CHECK(recomp_game_live_overlay_saves());
    CHECK(!recomp_game_in_active_fight());
    CHECK(recomp_live_window(true, recomp_game_live_overlay_saves(), 100u) == 0u);
    put32(0x009237e0u, 0u);
    CHECK(!recomp_game_live_overlay_saves());
    CHECK(recomp_live_window(true, recomp_game_live_overlay_saves(), 100u) == RECOMP_ROLLBACK_WINDOW);

    /* Session pair and leave action with DOA1U's 0x5e-stride session table. */
    const uint64_t p0_xuid = 0x0009111122223333ull;
    const uint64_t p1_xuid = 0x0009444455556666ull;
    const uint32_t p0_ina = ina(10u, 0u, 0u, 1u);
    const uint32_t p1_ina = ina(10u, 0u, 0u, 2u);
    put32(0x0090315cu, 2u);
    put32(0x00912a40u, 0x00902e68u);
    put32(0x00912a44u, 0x00902e68u + 0x5eu);
    put64(0x00902e68u, p0_xuid);
    put32(0x00902e68u + 0x18u, p0_ina);
    *recomp_memory(0x00902e68u + 0x2cu, 1u) = 1u;
    *recomp_memory(0x00902ec4u, 1u) = 0x80u; /* host bit */
    put64(0x00902e68u + 0x5eu, p1_xuid);
    put32(0x00902e68u + 0x5eu + 0x18u, p1_ina);
    *recomp_memory(0x00902e68u + 0x5eu + 0x2cu, 1u) = 0u;
    put64(0x0091298cu, p0_xuid);
    put64(0x00902da8u, p0_xuid);
    put64(0x00902db0u, p1_xuid);
    put32(0x00903cd4u, 1u); /* the rival left: the lockstep's ids name the pair */
    put32(0x009150ccu, 0x1234u); /* host task active */

    uint32_t local = 0u, opponent = 0u;
    CHECK(recomp_game_live_fight_pair(&local, &opponent));
    CHECK(local == p0_ina && opponent == p1_ina);

    RecompGameLiveLeave leave = recomp_game_live_leave_action(p1_ina);
    CHECK(leave.kind == RECOMP_GAME_LIVE_LEAVE_LOCAL && leave.opponent_xuid == p1_xuid);
}

static void test_fight_hooks(void)
{
    reset_ram();

    /* Offline: no hooks bind. */
    CHECK(recomp_live_fight_lookup(0x00075ff0u) == NULL);
    CHECK(recomp_live_fight_lookup(0x00033800u) == NULL);
    CHECK(recomp_live_fight_lookup(0x0003f1f0u) == NULL);
    CHECK(recomp_live_fight_lookup(0x000a06d0u) == NULL);
    CHECK(recomp_live_fight_lookup(0x00036240u) == NULL);

    /* SyncTest / loopback: only audited pure-draw skips bind; 0x65000 and 0x68200 stay unbound. */
    synctest_on = true;
    CHECK(recomp_live_fight_lookup(0x00075ff0u) == NULL);
    CHECK(recomp_live_fight_lookup(0x000a06d0u) != NULL);
    CHECK(recomp_live_fight_lookup(0x00036240u) != NULL);
    CHECK(recomp_live_fight_lookup(0x00065000u) == NULL);
    CHECK(recomp_live_fight_lookup(0x00068200u) == NULL);

    /* Pure-draw skips preserve side effects. */
    skip_hidden_draw = true;
    recomp_runtime.registers.esp = 0x00010000u;
    recomp_live_fight_lookup(0x000a06d0u)();
    CHECK(orig_hud_draw_calls == 0u && orig_hud_reset_calls == 1u && recomp_runtime.registers.esp == 0x00010004u);

    put32(0x0033480cu, 1u);
    put32(0x00334804u, 7u);
    recomp_runtime.registers.esp = 0x00010000u;
    recomp_live_fight_lookup(0x00036240u)();
    CHECK(orig_fade_draw_calls == 0u && *recomp_memory_u32(0x00334804u) == 0u &&
        recomp_runtime.registers.esp == 0x00010004u);

    /* Live hooks bind when Live session is on. */
    live_on = true;
    session_enabled = true;
    CHECK(recomp_live_fight_lookup(0x00075ff0u) != NULL);
    CHECK(recomp_live_fight_lookup(0x00033800u) != NULL);
    CHECK(recomp_live_fight_lookup(0x0003f1f0u) != NULL);
    CHECK(recomp_live_fight_lookup(0x00070730u) != NULL);
    CHECK(recomp_live_fight_lookup(0x00070830u) != NULL);
    CHECK(recomp_live_fight_lookup(0x00070860u) != NULL);

    /* live_battle_state_update starts rollback on 5 -> 0 for fighters, not 5 -> 6 (spectator). */
    const uint64_t p0_xuid = 0x0009111122223333ull;
    const uint64_t p1_xuid = 0x0009444455556666ull;
    const uint32_t p0_ina = ina(10u, 0u, 0u, 1u);
    const uint32_t p1_ina = ina(10u, 0u, 0u, 2u);
    put32(0x0090315cu, 2u);
    put32(0x00912a40u, 0x00902e68u);
    put32(0x00912a44u, 0x00902e68u + 0x5eu);
    put64(0x00902e68u, p0_xuid);
    put32(0x00902e68u + 0x18u, p0_ina);
    put64(0x00902e68u + 0x5eu, p1_xuid);
    put32(0x00902e68u + 0x5eu + 0x18u, p1_ina);
    put64(0x0091298cu, p0_xuid);
    put64(0x00902da8u, p0_xuid);
    put64(0x00902db0u, p1_xuid);
    *recomp_memory(0x00902e68u + 0x2cu, 1u) = 1u; /* slot 0 is this console's */
    *recomp_memory(0x003139cbu, 1u) = 1u; /* g_game_mode = Online */
    *recomp_memory(0x0030c680u, 1u) = 1u; /* g_scene_mode = Battle */

    put32(0x0033227cu, 5u);
    battle_state_next_value = 6u; /* spectator */
    recomp_runtime.registers.esp = 0x00010000u;
    recomp_live_fight_lookup(0x00033800u)();
    CHECK(round_starts == 0u);

    /* The setup gave up because the rival left: no session waits for them. */
    put32(0x0033227cu, 5u);
    put32(0x00903cd4u, 1u);
    battle_state_next_value = 0u;
    recomp_runtime.registers.esp = 0x00010000u;
    recomp_live_fight_lookup(0x00033800u)();
    CHECK(round_starts == 0u);
    put32(0x00903cd4u, 0u);

    put32(0x0033227cu, 5u);
    battle_state_next_value = 0u; /* fighter */
    recomp_runtime.registers.esp = 0x00010000u;
    recomp_live_fight_lookup(0x00033800u)();
    CHECK(round_starts == 1u && started_opponent == p1_ina);

    /* live_lockstep_frame copies active/spare ports into slots 7/8, clears stalled, increments batch. */
    session_active = true;
    put32(0x0033489cu, 0u); /* active pad = 0, remote = 1 */
    memset(recomp_memory(0x006e9a90u, 0x2cu), 0x11, 0x2cu);
    memset(recomp_memory(0x006e9a90u + 0x2cu, 0x2cu), 0x22, 0x2cu);
    put32(0x00903cccu, 1u);
    put32(0x00903cf0u, 10u);
    recomp_runtime.registers.esp = 0x00010000u;
    recomp_live_fight_lookup(0x00075ff0u)();
    CHECK(orig_lockstep_frame_calls == 0u);
    CHECK(*recomp_memory(0x006e9a90u + 7u * 0x2cu, 1u) == 0x11u);
    CHECK(*recomp_memory(0x006e9a90u + 8u * 0x2cu, 1u) == 0x22u);
    CHECK(*recomp_memory_u32(0x00903cccu) == 0u);
    CHECK(*recomp_memory_u32(0x00903cf0u) == 11u);

    /* live_fighter_blink (0x0003f1f0) is deterministic during rollback and passes through outside. */
    *recomp_memory(0x0030d9a0u + 1u, 1u) = 1u; /* eligible char_id */
    const int16_t period_one = 1;
    memcpy(recomp_memory(0x002ce30cu + 2u, 2u), &period_one, 2u);
    put32(0x002cdd50u, 0x1234u);
    *recomp_memory(0x00348bccu, 1u) = 0u;
    *recomp_memory(0x00336f1cu, 2u) = 0u;
    session_frame = 42u;
    recomp_runtime.registers.esp = 0x00010000u;
    put32(0x00010004u, 0u);
    recomp_live_fight_lookup(0x0003f1f0u)();
    CHECK(orig_blink_calls == 0u);
    CHECK(*recomp_memory(0x00348bccu, 1u) == 1u);
    CHECK(*recomp_memory_u32(0x00347ebcu) == 0x1234u);

    /* live_request_stop requests rollback stop during session, passes through otherwise. */
    recomp_runtime.registers.esp = 0x00010000u;
    recomp_live_fight_lookup(0x00070730u)();
    CHECK(stop_requests == 1u && orig_request_stop_calls == 0u);

    session_active = false;
    recomp_runtime.registers.esp = 0x00010000u;
    recomp_live_fight_lookup(0x00070730u)();
    CHECK(orig_request_stop_calls == 1u);

    /* recomp_live_stop_lockstep preserves next delay/frames across online_lockstep_reset. */
    put32(0x00903eccu, 5u);
    put32(0x009031c4u, 2u);
    recomp_live_stop_lockstep();
    CHECK(lockstep_resets == 1u);
    CHECK(*recomp_memory_u32(0x00903eccu) == 5u && *recomp_memory_u32(0x009031c4u) == 2u);

    /* A session that ends before the stop ran sends the game's own request, not a reset. */
    recomp_live_send_lockstep_stop();
    CHECK(orig_request_stop_calls == 2u && lockstep_resets == 1u);
}

int main(void)
{
    recomp_fast_ram = calloc(1u, RECOMP_XBOX_RAM_SIZE);
    if (recomp_fast_ram == NULL) return 1;
    recomp_game_rollback_set_config(&recomp_game_rollback_doa1u);
    test_hash_ranges_and_equivalence();
    test_game_state_predicates();
    test_fight_hooks();
    recomp_game_rollback_set_config(&recomp_game_rollback_doa2u);
    free(recomp_fast_ram);
    if (failures != 0) {
        fprintf(stderr, "doa1u_live_fight_test: %d failure(s)\n", failures);
        return 1;
    }
    printf("doa1u_live_fight_test: all checks passed\n");
    return 0;
}
