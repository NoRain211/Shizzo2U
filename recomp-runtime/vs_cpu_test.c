/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "vs_cpu.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Synthetic guest RAM: the stand-ins for the game's functions record the
   modes they ran under, as the game's own code would read them. */
enum {
    STACK = 0x00f00000u,
    VERSUS_SLOT = 0x00df5d84u,
    SELECTED_MODE = 0x00df57b4u,
    TAG_CHOICE = 0x00df57bfu,
    TAG_MATCH = 0x0087d49du,
    SIDE_IN_USE = 0x008a56d4u,
    GAME_MODE = 0x00878392u,
    BATTLE_MODE = 0x0087cfa0u,
    GAME_MODE_STATE = 0x008a56d0u,
    HANDOFF_PENDING = 0x00877ea8u,
    PLAYERS = 0x008783a8u,
    OPPONENT_INDEX = 0x008783ecu,
    HUMAN_SIDES = 0x0087cfb0u,
    RANDOM_FLAGS = 0x00e0c664u,
    CPU_LEVEL = 0x0087d0d4u,
    HUMAN = 0x0087ae30u,
    PROFILE = 0x0087cfa8u,
    OPTIONS = 0x00100000u,
    STORY_LEVELS = 0x00692438u,
};

RecompRuntime recomp_runtime;
uint8_t *recomp_fast_ram;

uint8_t *recomp_memory(uint32_t address, size_t width)
{
    if (address + width > RECOMP_XBOX_RAM_SIZE) abort();
    return recomp_fast_ram + address;
}
uint32_t *recomp_memory_u32_checked(uint32_t address)
{
    return (uint32_t *)(void *)recomp_memory(address, 4u);
}

static uint8_t *b(uint32_t address) { return recomp_memory(address, 1u); }
static uint32_t *u(uint32_t address) { return recomp_memory_u32_checked(address); }

static unsigned pads = 1u, slot_calls, rematch_calls;
static uint32_t seen_mode, seen_game;
static uint8_t seen_human_sides, next_random_char = 10u, next_random_costume = 3u;

void sub_00127CE0(void) { recomp_runtime.registers.eax = pads; }
void sub_00134570(void) { ++slot_calls; *u(VERSUS_SLOT) = 0u; }
/* The Normal/Tag confirm: Versus refuses one pad, Sparring and Watch take it. */
void sub_001389F0(void)
{
    seen_mode = *u(SELECTED_MODE);
    if (seen_mode == 5u && pads < 2u) {
        recomp_runtime.registers.eax = 0xffffffffu;
        return;
    }
    *b(TAG_MATCH) = *b(TAG_CHOICE);
    if (seen_mode == 6u) *b(GAME_MODE) = (uint8_t)(9u + *b(TAG_CHOICE));
    if (seen_mode == 8u) *b(GAME_MODE) = (uint8_t)(11u + *b(TAG_CHOICE));
    recomp_runtime.registers.eax = 3u;
}
void sub_00138E10(void) { seen_mode = *u(SELECTED_MODE); seen_game = *b(GAME_MODE); }
void sub_000A3EE0(void) { seen_mode = *u(SELECTED_MODE); }
/* The hand-off: one human makes the player flag 0. */
void sub_000D87C0(void)
{
    seen_game = *b(GAME_MODE);
    if (*b(HANDOFF_PENDING) != 1u) return;
    *b(BATTLE_MODE) = seen_game;
    *b(PLAYERS) = 0u;
}
/* 0x121580: wipes non-human sides, then re-rolls sides flagged as Random. */
void sub_00121580(void)
{
    ++rematch_calls;
    seen_human_sides = *b(HUMAN_SIDES);
    for (uint32_t side = 0u; side < 2u; ++side) {
        const bool wiped = (seen_human_sides & (1u << side)) == 0u;
        const bool random = *b(RANDOM_FLAGS + side * 7u) != 0u;
        if (wiped || random) {
            *b(HUMAN + side * 0x94u + 1u) = next_random_char++;
            *b(HUMAN + side * 0x94u + 2u) = next_random_costume++;
        }
    }
}

static int failures;
static void expect(const char *name, int ok)
{
    if (!ok) {
        fprintf(stderr, "FAIL %s\n", name);
        ++failures;
    }
}

static void call(uint32_t address)
{
    RecompFunction function = recomp_vs_cpu_lookup_manual(address);
    if (function == NULL) abort();
    function();
}

static void pick(uint32_t side, uint8_t character, uint8_t costume)
{
    *b(HUMAN + side * 0x94u + 1u) = character;
    *b(HUMAN + side * 0x94u + 2u) = costume;
}

int main(void)
{
    recomp_fast_ram = calloc(1u, RECOMP_XBOX_RAM_SIZE);
    if (recomp_fast_ram == NULL) return 1;
    recomp_runtime.registers.esp = STACK;
    *u(PROFILE) = OPTIONS;
    /* Retail Story bout 5 (index 4): 1, 5, 6, 7 across Easy..Very Hard. */
    static const uint8_t bout5[4] = {1u, 5u, 6u, 7u};
    for (uint32_t d = 0u; d < 4u; ++d) *b(STORY_LEVELS + d * 11u + 4u) = bout5[d];

    expect("other addresses", recomp_vs_cpu_lookup_manual(0x00134571u) == NULL);
    call(0x00134570u);
    expect("versus open", slot_calls == 1u && *u(VERSUS_SLOT) == 2u);

    /* Tag with one pad confirms as Watch's tag select (issue #509), under
       Versus's banner. Watch's select leaves no side human, so the hand-off
       gives the pad's side its flag back, and Versus its tag fight. */
    *u(SELECTED_MODE) = 5u;
    *b(TAG_CHOICE) = 1u;
    call(0x001389f0u);
    expect("watch tag select", seen_mode == 8u && *u(SELECTED_MODE) == 8u && *b(GAME_MODE) == 12u);
    call(0x000a3ee0u);
    expect("versus banner over tag", seen_mode == 5u && *u(SELECTED_MODE) == 8u);
    *b(SIDE_IN_USE) = 1u;
    *b(OPTIONS) = 1u;
    *b(HANDOFF_PENDING) = 1u;
    call(0x000d87c0u);
    expect("versus tag fight", seen_game == 5u && *b(GAME_MODE) == 5u && *u(SELECTED_MODE) == 5u &&
        *b(TAG_MATCH) == 1u && *b(PLAYERS) == 1u && *b(HUMAN) == 1u && *b(HUMAN + 0x94u) == 0u &&
        *b(CPU_LEVEL) == 5u && *b(OPPONENT_INDEX) == 5u);
    *b(HANDOFF_PENDING) = 0u;
    call(0x00138e10u);
    expect("tag character", seen_game == 12u && seen_mode == 8u);

    /* Back to the Normal/Tag screen: Versus's again, opponent index cleared,
       and Normal with one pad confirms as Sparring. */
    *b(HUMAN) = 0u;
    *b(TAG_CHOICE) = 0u;
    call(0x001389f0u);
    expect("sparring select", seen_mode == 6u && *u(SELECTED_MODE) == 6u && *b(GAME_MODE) == 9u &&
        *b(OPPONENT_INDEX) == 0u);
    call(0x000a3ee0u);
    expect("versus banner", seen_mode == 5u && *u(SELECTED_MODE) == 6u);

    /* The hand-off puts Versus back, with its player flag and CPU level + AI parameter row. */
    pick(0u, 3u, 1u);
    pick(1u, 7u, 2u);
    *b(OPTIONS) = 2u;
    *b(HANDOFF_PENDING) = 1u;
    call(0x000d87c0u);
    expect("versus fight options", seen_game == 5u && *b(GAME_MODE) == 5u && *u(SELECTED_MODE) == 5u &&
        *b(PLAYERS) == 1u && *b(CPU_LEVEL) == 6u && *b(OPPONENT_INDEX) == 6u);

    /* A Story table byte above 7 clamps to 7, matching battle_update_cpu_ai_level. */
    *b(STORY_LEVELS + 3u * 11u + 4u) = 12u;
    *b(OPTIONS) = 3u;
    *u(SELECTED_MODE) = 6u;
    *b(GAME_MODE) = 9u;
    call(0x000d87c0u);
    expect("clamped options level", *b(CPU_LEVEL) == 7u && *b(OPPONENT_INDEX) == 7u);
    *b(STORY_LEVELS + 3u * 11u + 4u) = 7u;

    /* A difficulty out of range leaves the CPU level and opponent index as they were. */
    *b(OPTIONS) = 4u;
    *b(CPU_LEVEL) = 3u;
    *b(OPPONENT_INDEX) = 2u;
    *u(SELECTED_MODE) = 6u;
    *b(GAME_MODE) = 9u;
    call(0x000d87c0u);
    expect("bad difficulty", *b(PLAYERS) == 1u && *b(CPU_LEVEL) == 3u && *b(OPPONENT_INDEX) == 2u);

    /* Explicit Versus CPU Level 1..8 overrides Options (even with bad/null profile)
       without altering the global Options difficulty byte. */
    *u(PROFILE) = 0u;
    for (unsigned choice = 1u; choice <= 8u; ++choice) {
        recomp_vs_cpu_set_level(choice);
        *u(SELECTED_MODE) = 6u;
        *b(GAME_MODE) = 9u;
        call(0x000d87c0u);
        expect("explicit level handoff", *b(PLAYERS) == 1u &&
            *b(CPU_LEVEL) == choice - 1u && *b(OPPONENT_INDEX) == choice - 1u && *b(OPTIONS) == 4u);
    }
    *u(PROFILE) = OPTIONS;
    *b(OPTIONS) = 0u; /* Easy -> bout 5 level 1 */
    *b(HANDOFF_PENDING) = 0u;

    /* Live Quick Settings update during a paused offline Versus vs CPU fight
       updates both CPU_LEVEL and OPPONENT_INDEX immediately; switching back to
       Options (0) or an out-of-range choice follows the Options difficulty again. */
    *b(GAME_MODE_STATE) = 5u;
    *b(GAME_MODE) = 5u;
    *b(BATTLE_MODE) = 5u;
    *b(PLAYERS) = 1u;
    recomp_vs_cpu_set_level(3u); /* Level 3 -> internal 2 */
    expect("quick settings live level", *b(CPU_LEVEL) == 2u && *b(OPPONENT_INDEX) == 2u);
    recomp_vs_cpu_set_level(99u); /* out-of-range normalizes to Options -> Easy level 1 */
    expect("quick settings live options", *b(CPU_LEVEL) == 1u && *b(OPPONENT_INDEX) == 1u);
    recomp_vs_cpu_set_level(8u); /* Level 8 -> internal 7 */
    expect("quick settings live level 8", *b(CPU_LEVEL) == 7u && *b(OPPONENT_INDEX) == 7u);

    /* Live setter leaves other battle modes untouched (Story, Time Attack, Survival, Sparring). */
    *b(CPU_LEVEL) = 4u;
    *b(OPPONENT_INDEX) = 3u;
    *b(BATTLE_MODE) = 3u; /* Story */
    *b(GAME_MODE) = 3u;
    *b(PLAYERS) = 0u;
    recomp_vs_cpu_set_level(1u);
    expect("live setter ignores story", *b(CPU_LEVEL) == 4u && *b(OPPONENT_INDEX) == 3u);
    *b(BATTLE_MODE) = 9u; /* Sparring */
    *b(GAME_MODE) = 9u;
    recomp_vs_cpu_set_level(6u);
    expect("live setter ignores sparring", *b(CPU_LEVEL) == 4u && *b(OPPONENT_INDEX) == 3u);
    *b(BATTLE_MODE) = 5u;
    *b(GAME_MODE) = 5u;
    *b(PLAYERS) = 1u;
    *b(GAME_MODE_STATE) = 0u;

    /* AGAIN with fixed picks: 0x121580 restores PLAYERS = 1, sees both sides
       human so neither pick is wiped, restores the human side mask, and
       re-applies the configured Versus CPU level (Level 6 -> internal 5). */
    *b(HUMAN_SIDES) = 1u;
    *b(RANDOM_FLAGS) = 0u;
    *b(RANDOM_FLAGS + 7u) = 0u;
    *b(PLAYERS) = 0u;
    *b(CPU_LEVEL) = 0u;
    *b(OPPONENT_INDEX) = 0u;
    call(0x00121580u);
    expect("again fixed", seen_human_sides == 3u && *b(HUMAN_SIDES) == 1u && *b(PLAYERS) == 1u &&
        *b(CPU_LEVEL) == 5u && *b(OPPONENT_INDEX) == 5u &&
        *b(HUMAN + 1u) == 3u && *b(HUMAN + 2u) == 1u &&
        *b(HUMAN + 0x94u + 1u) == 7u && *b(HUMAN + 0x94u + 2u) == 2u);
    recomp_vs_cpu_set_level(RECOMP_VS_CPU_LEVEL_OPTIONS);

    /* AGAIN with CPU Random (issue #454): CPU cycles to a new character and
       costume on each rematch while P1 stays fixed. */
    *b(RANDOM_FLAGS + 7u) = 1u;
    *b(PLAYERS) = 0u;
    call(0x00121580u);
    expect("again random cpu 1", *b(PLAYERS) == 1u && *b(HUMAN + 1u) == 3u && *b(HUMAN + 2u) == 1u &&
        *b(HUMAN + 0x94u + 1u) == 10u && *b(HUMAN + 0x94u + 2u) == 3u);
    *b(PLAYERS) = 0u;
    call(0x00121580u);
    expect("again random cpu 2", *b(PLAYERS) == 1u && *b(HUMAN + 1u) == 3u && *b(HUMAN + 2u) == 1u &&
        *b(HUMAN + 0x94u + 1u) == 11u && *b(HUMAN + 0x94u + 2u) == 4u);

    /* AGAIN with P1 Random and fixed CPU: P1 cycles while CPU stays fixed. */
    pick(1u, 7u, 2u);
    *b(RANDOM_FLAGS) = 1u;
    *b(RANDOM_FLAGS + 7u) = 0u;
    *b(PLAYERS) = 0u;
    call(0x00121580u);
    expect("again random p1", *b(PLAYERS) == 1u && *b(HUMAN + 1u) == 12u && *b(HUMAN + 2u) == 5u &&
        *b(HUMAN + 0x94u + 1u) == 7u && *b(HUMAN + 0x94u + 2u) == 2u);

    /* CHARACTER: the select runs as Sparring again. While active in a non-Versus
       game mode (9), 0x121580 passes through without changing PLAYERS or the mask. */
    call(0x00138e10u);
    expect("character", seen_game == 9u && seen_mode == 6u);
    *b(PLAYERS) = 0u;
    *b(HUMAN_SIDES) = 1u;
    call(0x00121580u);
    expect("rematch untouched in non-versus mode", rematch_calls == 5u && seen_human_sides == 1u &&
        *b(HUMAN_SIDES) == 1u && *b(PLAYERS) == 0u);

    /* Back to the Normal/Tag screen with two pads: plain Versus (active is false). */
    pads = 2u;
    call(0x001389f0u);
    expect("two pads", seen_mode == 5u && *u(SELECTED_MODE) == 5u);
    *b(GAME_MODE) = 5u;
    *b(PLAYERS) = 0u;
    *b(HUMAN_SIDES) = 1u;
    call(0x00121580u);
    expect("rematch untouched outside vs cpu", rematch_calls == 6u && seen_human_sides == 1u &&
        *b(HUMAN_SIDES) == 1u && *b(PLAYERS) == 0u);

    /* Real Sparring is left alone. */
    *u(SELECTED_MODE) = 6u;
    call(0x000a3ee0u);
    expect("sparring banner", seen_mode == 6u);

    /* Returning to the main menu resets OPPONENT_INDEX and deactivates vs-CPU. */
    pads = 1u;
    *u(SELECTED_MODE) = 5u;
    *b(TAG_CHOICE) = 0u;
    call(0x001389f0u);
    recomp_vs_cpu_set_level(7u);
    *b(HANDOFF_PENDING) = 1u;
    call(0x000d87c0u);
    expect("active before menu return", recomp_vs_cpu_active() && *b(OPPONENT_INDEX) == 6u);
    call(0x00134570u);
    expect("menu return clears opponent index", !recomp_vs_cpu_active() && *b(OPPONENT_INDEX) == 0u);

    /* Online session: never opens Versus slot, never activates vs-CPU, and never
       writes CPU_LEVEL or OPPONENT_INDEX. */
    recomp_vs_cpu_set_online(true);
    *u(VERSUS_SLOT) = 0u;
    call(0x00134570u);
    expect("online leaves versus slot alone", *u(VERSUS_SLOT) == 0u);
    *u(SELECTED_MODE) = 5u;
    *b(TAG_CHOICE) = 0u;
    call(0x001389f0u);
    expect("online refuses one-pad versus", !recomp_vs_cpu_active() && seen_mode == 5u &&
        recomp_runtime.registers.eax == 0xffffffffu);
    *b(GAME_MODE_STATE) = 5u;
    *b(GAME_MODE) = 5u;
    *b(BATTLE_MODE) = 5u;
    *b(PLAYERS) = 1u;
    *b(CPU_LEVEL) = 0u;
    *b(OPPONENT_INDEX) = 0u;
    recomp_vs_cpu_set_level(8u);
    expect("online live setter touches nothing", *b(CPU_LEVEL) == 0u && *b(OPPONENT_INDEX) == 0u);
    recomp_vs_cpu_set_online(false);

    /* Leaving online keeps the saved choice for the next offline Versus match. */
    *b(GAME_MODE_STATE) = 0u;
    *u(SELECTED_MODE) = 5u;
    *b(TAG_CHOICE) = 0u;
    call(0x001389f0u);
    *b(HANDOFF_PENDING) = 1u;
    call(0x000d87c0u);
    expect("offline resumes with saved level 8", recomp_vs_cpu_active() &&
        *b(CPU_LEVEL) == 7u && *b(OPPONENT_INDEX) == 7u);

    free(recomp_fast_ram);
    return failures == 0 ? 0 : 1;
}
