/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "sparring_dummy.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Synthetic guest RAM: the stand-in for frontend_selection_copy_to_side_setup
   applies the game's side and player flags from the pads assigned to sides,
   then the hook adds the second pad for Sparring. */
enum {
    COPY_TO_SIDE_SETUP = 0x00136370u,
    GAME_MODE = 0x00878392u,
    PLAYERS = 0x008783a8u,
    MATCH_SIDE_SETUP = 0x0087ae30u,
    SIDE_STRIDE = 0x94u,
    FRONTEND_SELECTED_MODE = 0x00df57b4u,
    SIDE_IN_USE = 0x008a56d4u,
    PAD_SIDE = 0x008a56f4u,
    PLAYER_PAD_INDEX = 0x008a56dcu,
    PLAYER_CONTROLLER_SLOT = 0x008a56c0u,
    CONTROLLER_SIDE = 0x008a575cu,
    CONNECTED_PADS = 0x00a94a68u,
    PAD_COUNT = 4u,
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
static uint32_t *u32(uint32_t address) { return recomp_memory_u32_checked(address); }

static unsigned original_calls;
static bool vs_cpu;

bool recomp_vs_cpu_active(void) { return vs_cpu; }

/* As battle_assign_pad_to_side: side, pad and controller slot (0xff: the pad). */
void sub_000D8E80(void)
{
    const uint32_t esp = recomp_runtime.registers.esp;
    const uint8_t side = *recomp_memory(esp + 4u, 1u);
    const uint8_t pad = *recomp_memory(esp + 8u, 1u);
    const uint8_t slot_arg = *recomp_memory(esp + 12u, 1u);
    if (side < 4u && pad < 7u && *b(SIDE_IN_USE + side) == 0u) {
        const uint8_t slot = slot_arg == 0xffu ? pad : slot_arg;
        *b(SIDE_IN_USE + side) = 1u;
        *b(PAD_SIDE + pad) = side;
        *b(PLAYER_PAD_INDEX + side) = pad;
        if (slot < 4u) {
            *b(PLAYER_CONTROLLER_SLOT + side) = slot;
            *b(CONTROLLER_SIDE + slot) = side;
        }
    }
    recomp_runtime.registers.esp += 4u;
}

/* As battle_set_side_human: side and human byte. */
void sub_000D8F60(void)
{
    const uint32_t esp = recomp_runtime.registers.esp;
    const uint8_t side = *recomp_memory(esp + 4u, 1u);
    const uint8_t human = *recomp_memory(esp + 8u, 1u);
    if (side < 2u) *b(MATCH_SIDE_SETUP + side * SIDE_STRIDE) = human == 1u ? 1u : 0u;
    recomp_runtime.registers.esp += 4u;
}

/* As 0x136370's side loop: each pad with a side marks that side human and
   frontend_selection_copy_to_side_setup sets the player flag from the flags. */
void sub_00136370(void)
{
    ++original_calls;
    *b(MATCH_SIDE_SETUP) = 0u;
    *b(MATCH_SIDE_SETUP + SIDE_STRIDE) = 0u;
    for (unsigned pad = 0u; pad < PAD_COUNT; ++pad) {
        const uint8_t side = *b(PAD_SIDE + pad);
        if (side < 4u && *b(SIDE_IN_USE + side) != 0u)
            *b(MATCH_SIDE_SETUP + (side & 1u) * SIDE_STRIDE) = 1u;
    }
    const uint8_t human0 = *b(MATCH_SIDE_SETUP), human1 = *b(MATCH_SIDE_SETUP + SIDE_STRIDE);
    *b(PLAYERS) = human0 == human1 ? (human0 == 1u ? 1u : 4u) : 0u;
}

static int failures;
static void expect(const char *name, int ok)
{
    if (!ok) {
        fprintf(stderr, "FAIL %s\n", name);
        ++failures;
    }
}

static void call(void)
{
    RecompFunction function = recomp_sparring_dummy_lookup_manual(COPY_TO_SIDE_SETUP);
    if (function == NULL) abort();
    function();
}

/* A fresh Sparring select with only pad 0 on side 0; pad 1 is connected but
   has no side until the hook gives it one. */
static void reset_sparring(void)
{
    memset(recomp_fast_ram, 0, RECOMP_XBOX_RAM_SIZE);
    memset(b(PAD_SIDE), 0xff, PAD_COUNT);
    memset(b(PLAYER_PAD_INDEX), 0xff, PAD_COUNT);
    memset(b(PLAYER_CONTROLLER_SLOT), 0xff, PAD_COUNT);
    memset(b(CONTROLLER_SIDE), 0xff, PAD_COUNT);
    *b(SIDE_IN_USE) = 1u;
    *b(PAD_SIDE) = 0u;
    *b(PLAYER_PAD_INDEX) = 0u;
    *b(PLAYER_CONTROLLER_SLOT) = 0u;
    *b(CONTROLLER_SIDE) = 0u;
    *b(GAME_MODE) = 9u;
    *u32(FRONTEND_SELECTED_MODE) = 6u;
    *u32(CONNECTED_PADS) = 0x3u; /* pad 0 and the second controller on pad 1 */
    vs_cpu = false;
    recomp_sparring_dummy_set_enabled(false);
    recomp_sparring_dummy_set_online(false);
}

int main(void)
{
    recomp_fast_ram = calloc(1u, RECOMP_XBOX_RAM_SIZE);
    if (recomp_fast_ram == NULL) return 1;
    recomp_runtime.registers.esp = 0x00f00000u;

    expect("other addresses", recomp_sparring_dummy_lookup_manual(0x00136371u) == NULL &&
        recomp_sparring_dummy_lookup_manual(0x000d8f60u) == NULL);

    /* Off by default: the original side setup is left alone. */
    reset_sparring();
    call();
    expect("disabled", original_calls == 1u && *b(MATCH_SIDE_SETUP + SIDE_STRIDE) == 0u &&
        *b(SIDE_IN_USE + 1u) == 0u && *b(PAD_SIDE + 1u) == 0xffu && *b(PLAYER_PAD_INDEX + 1u) == 0xffu &&
        *b(PLAYER_CONTROLLER_SLOT + 1u) == 0xffu && *b(CONTROLLER_SIDE + 1u) == 0xffu &&
        *b(PLAYERS) == 0u);

    /* On with a second pad: side 1 becomes human on pad 1, with the same
       fields battle_assign_pad_to_side writes, and both sides are human. */
    reset_sparring();
    recomp_sparring_dummy_set_enabled(true);
    call();
    expect("enabled", original_calls == 2u && *b(MATCH_SIDE_SETUP) == 1u &&
        *b(MATCH_SIDE_SETUP + SIDE_STRIDE) == 1u && *b(SIDE_IN_USE + 1u) == 1u &&
        *b(PAD_SIDE + 1u) == 1u && *b(PLAYER_PAD_INDEX + 1u) == 1u &&
        *b(PLAYER_CONTROLLER_SLOT + 1u) == 1u && *b(CONTROLLER_SIDE + 1u) == 1u &&
        *b(PLAYERS) == 1u && *b(PAD_SIDE) == 0u && *b(PLAYER_PAD_INDEX) == 0u);

    /* No second pad: the dummy stays on the CPU and nothing is changed. */
    reset_sparring();
    *u32(CONNECTED_PADS) = 0x1u;
    recomp_sparring_dummy_set_enabled(true);
    call();
    expect("one pad", original_calls == 3u && *b(MATCH_SIDE_SETUP + SIDE_STRIDE) == 0u &&
        *b(SIDE_IN_USE + 1u) == 0u && *b(PAD_SIDE + 1u) == 0xffu && *b(PLAYERS) == 0u);

    /* Only Sparring (frontend mode 6, game modes 9/10) uses it. */
    reset_sparring();
    *b(GAME_MODE) = 5u;
    recomp_sparring_dummy_set_enabled(true);
    call();
    expect("versus not changed", original_calls == 4u && *b(MATCH_SIDE_SETUP + SIDE_STRIDE) == 0u &&
        *b(SIDE_IN_USE + 1u) == 0u);
    reset_sparring();
    *u32(FRONTEND_SELECTED_MODE) = 5u;
    recomp_sparring_dummy_set_enabled(true);
    call();
    expect("other frontend mode", original_calls == 5u && *b(MATCH_SIDE_SETUP + SIDE_STRIDE) == 0u &&
        *b(SIDE_IN_USE + 1u) == 0u);
    reset_sparring();
    *b(GAME_MODE) = 10u; /* Tag Sparring */
    recomp_sparring_dummy_set_enabled(true);
    call();
    expect("tag sparring", original_calls == 6u && *b(MATCH_SIDE_SETUP + SIDE_STRIDE) == 1u &&
        *b(PLAYER_PAD_INDEX + 1u) == 1u && *b(PLAYERS) == 1u);

    /* Online and versus-as-Sparring leave the match to the game. */
    reset_sparring();
    recomp_sparring_dummy_set_enabled(true);
    recomp_sparring_dummy_set_online(true);
    call();
    expect("online", original_calls == 7u && *b(MATCH_SIDE_SETUP + SIDE_STRIDE) == 0u &&
        *b(SIDE_IN_USE + 1u) == 0u && *b(PLAYERS) == 0u);
    reset_sparring();
    vs_cpu = true;
    recomp_sparring_dummy_set_enabled(true);
    call();
    expect("versus as sparring", original_calls == 8u && *b(MATCH_SIDE_SETUP + SIDE_STRIDE) == 0u &&
        *b(SIDE_IN_USE + 1u) == 0u && *b(PLAYERS) == 0u);

    /* A pad already on a side is not reused; the next free connected pad is. */
    reset_sparring();
    *u32(CONNECTED_PADS) = 0x7u; /* pads 0, 1 and 2; pad 1 already joins side 0 */
    *b(PAD_SIDE + 1u) = 0u;
    *b(PLAYER_PAD_INDEX + 1u) = 1u;
    *b(PLAYER_CONTROLLER_SLOT + 1u) = 1u;
    *b(CONTROLLER_SIDE + 1u) = 0u;
    recomp_sparring_dummy_set_enabled(true);
    call();
    expect("next free pad", original_calls == 9u && *b(MATCH_SIDE_SETUP + SIDE_STRIDE) == 1u &&
        *b(PAD_SIDE + 1u) == 0u && *b(PAD_SIDE + 2u) == 1u && *b(PLAYER_PAD_INDEX + 1u) == 2u &&
        *b(PLAYER_CONTROLLER_SLOT + 1u) == 2u && *b(CONTROLLER_SIDE + 2u) == 1u && *b(PLAYERS) == 1u);

    /* The player may be on side 1; the second pad then takes side 0. */
    reset_sparring();
    *u32(CONNECTED_PADS) = 0x3u;
    *b(SIDE_IN_USE) = 0u;
    *b(PAD_SIDE) = 0xffu;
    *b(PLAYER_PAD_INDEX) = 0xffu;
    *b(PLAYER_CONTROLLER_SLOT) = 0xffu;
    *b(CONTROLLER_SIDE) = 0xffu;
    *b(SIDE_IN_USE + 1u) = 1u;
    *b(PAD_SIDE + 1u) = 1u;
    *b(PLAYER_PAD_INDEX + 1u) = 1u;
    *b(PLAYER_CONTROLLER_SLOT + 1u) = 1u;
    *b(CONTROLLER_SIDE + 1u) = 1u;
    recomp_sparring_dummy_set_enabled(true);
    call();
    expect("player on side 1", original_calls == 10u && *b(MATCH_SIDE_SETUP) == 1u &&
        *b(MATCH_SIDE_SETUP + SIDE_STRIDE) == 1u && *b(SIDE_IN_USE) == 1u && *b(PAD_SIDE) == 0u &&
        *b(PLAYER_PAD_INDEX) == 0u && *b(PLAYER_CONTROLLER_SLOT) == 0u && *b(CONTROLLER_SIDE) == 0u &&
        *b(PLAYERS) == 1u);

    /* Already two human sides: no third pad takes anything. */
    reset_sparring();
    *u32(CONNECTED_PADS) = 0x7u;
    *b(SIDE_IN_USE + 1u) = 1u;
    *b(PAD_SIDE + 1u) = 1u;
    *b(PLAYER_PAD_INDEX + 1u) = 1u;
    *b(PLAYER_CONTROLLER_SLOT + 1u) = 1u;
    *b(CONTROLLER_SIDE + 1u) = 1u;
    recomp_sparring_dummy_set_enabled(true);
    call();
    expect("both sides human", original_calls == 11u && *b(SIDE_IN_USE + 2u) == 0u &&
        *b(PAD_SIDE + 2u) == 0xffu && *b(PLAYER_PAD_INDEX + 1u) == 1u && *b(PLAYERS) == 1u);

    free(recomp_fast_ram);
    return failures == 0 ? 0 : 1;
}
