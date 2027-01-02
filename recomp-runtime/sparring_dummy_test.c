/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "sparring_dummy.h"
#include "kernel_abi.h"
#include "sparring_record.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    STICK_BITS = 0x0001f4c0u,
    POPUP_UPDATE = 0x00011710u,
    BATTLE_MODE = 0x0087cfa0u,
    PLAYERS = 0x008783a8u,
    HUMAN = 0x0087ae30u,
    SIDE_STRIDE = 0x94u,
    FRONTEND_SELECTED_MODE = 0x00df57b4u,
    SIDE_IN_USE = 0x008a56d4u,
    PAD_SIDE = 0x008a56f4u,
    PLAYER_PAD_INDEX = 0x008a56dcu,
    PLAYER_PADS = 0x0087d260u,
    CONNECTED_PADS = 0x00a94a68u,
    PADS = 0x00a94a70u,
    PAD_SIZE = 0x30u,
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

static bool vs_cpu, in_fight;
static unsigned stick_calls, popup_calls, failures;
static RecompFunction stick_bits, popup_update;

bool recomp_vs_cpu_active(void) { return vs_cpu; }
bool recomp_game_in_fight(void) { return in_fight; }
bool recomp_game_in_active_fight(void) { return in_fight; }
bool recomp_sparring_record_step(uint8_t *player, uint8_t *lent, uint8_t camera_side)
{
    (void)player, (void)lent, (void)camera_side;
    return false; /* sparring_record_test.c covers the rest */
}

static void expect(const char *name, bool ok)
{
    if (!ok) {
        fprintf(stderr, "FAIL %s\n", name);
        ++failures;
    }
}

static unsigned dummy, expected_pad;
static uint8_t original_human, original_index;

static void check_input(const char *name, unsigned pad)
{
    const uint8_t human = *b(HUMAN + dummy * SIDE_STRIDE);
    const uint8_t index = *b(PLAYER_PAD_INDEX + dummy);
    if (pad == 0xffu) {
        expect(name, human == original_human && index == original_index);
        return;
    }
    expect(name, human == 1u && index == pad &&
        memcmp(b(PLAYER_PADS + dummy * PAD_SIZE), b(PADS + pad * PAD_SIZE), PAD_SIZE) == 0);
}

void sub_0001F4C0(void)
{
    const unsigned slot = kernel_arg(1u);
    expect("original stick order", slot == stick_calls++);
    if (slot == dummy) check_input("stick sees this frame's input", expected_pad);
    kernel_return_caller_cleanup(0u);
}

void sub_00011710(void)
{
    ++popup_calls;
    check_input("original side restored before popup", 0xffu);
    kernel_return_caller_cleanup(0u);
}

/* cpu_ai_task runs four stick updates, reads the sides' inputs, then
   updates the throw/hold popup. Use the same cached hooks across frames. */
static void frame(const char *name, unsigned pad)
{
    uint8_t sides[4], assignments[4], pads[4 * PAD_SIZE];
    memcpy(sides, b(SIDE_IN_USE), sizeof sides);
    memcpy(assignments, b(PAD_SIDE), sizeof assignments);
    memcpy(pads, b(PLAYER_PADS), sizeof pads);
    const uint8_t players = *b(PLAYERS);
    original_human = *b(HUMAN + dummy * SIDE_STRIDE);
    original_index = *b(PLAYER_PAD_INDEX + dummy);
    expected_pad = pad;
    stick_calls = popup_calls = 0u;
    for (uint32_t slot = 0u; slot < 4u; ++slot)
        kernel_call_lifted(stick_bits, &slot, 1u);
    check_input(name, pad);
    expect("joined players unchanged", *b(PLAYERS) == players &&
        memcmp(sides, b(SIDE_IN_USE), sizeof sides) == 0 &&
        memcmp(assignments, b(PAD_SIDE), sizeof assignments) == 0);
    kernel_call_lifted(popup_update, NULL, 0u);
    expect("original calls", stick_calls == 4u && popup_calls == 1u);
    expect("character select keeps its player and pads", *b(PLAYERS) == players &&
        *b(HUMAN + dummy * SIDE_STRIDE) == original_human && *b(HUMAN + (1u - dummy) * SIDE_STRIDE) == 1u &&
        memcmp(sides, b(SIDE_IN_USE), sizeof sides) == 0 &&
        memcmp(assignments, b(PAD_SIDE), sizeof assignments) == 0 &&
        memcmp(pads, b(PLAYER_PADS), sizeof pads) == 0);
}

static void sparring(unsigned player)
{
    dummy = 1u - player;
    *b(BATTLE_MODE) = 9u;
    *u32(FRONTEND_SELECTED_MODE) = 6u;
    *u32(CONNECTED_PADS) = 3u;
    memset(b(PAD_SIDE), 0xff, 4u);
    memset(b(PLAYER_PAD_INDEX), 0xff, 4u);
    *b(SIDE_IN_USE + dummy) = 0u;
    *b(SIDE_IN_USE + player) = 1u;
    *b(PAD_SIDE + player) = (uint8_t)player;
    *b(PLAYER_PAD_INDEX + player) = (uint8_t)player;
    *b(HUMAN + dummy * SIDE_STRIDE) = 0u;
    *b(HUMAN + player * SIDE_STRIDE) = 1u;
    memset(b(PLAYER_PADS), 0x55, 4 * PAD_SIZE);
    for (unsigned i = 0; i < 4 * PAD_SIZE; ++i) *b(PADS + i) = (uint8_t)(i + 1u);
}

int main(void)
{
    recomp_fast_ram = calloc(1u, RECOMP_XBOX_RAM_SIZE);
    if (recomp_fast_ram == NULL) return 1;
    recomp_runtime.registers.esp = 0x00f00000u;
    stick_bits = recomp_sparring_dummy_lookup_manual(STICK_BITS);
    popup_update = recomp_sparring_dummy_lookup_manual(POPUP_UPDATE);
    expect("no character select hook", recomp_sparring_dummy_lookup_manual(0x00136370u) == NULL);
    if (stick_bits == NULL || popup_update == NULL) return 1;

    in_fight = true;
    sparring(0u);
    frame("CPU by default", 0xffu);
    recomp_sparring_dummy_set_enabled(true);
    frame("2P without reloading", 1u);
    *b(PADS + PAD_SIZE) ^= 0xffu;
    frame("new input each frame", 1u);
    recomp_sparring_dummy_set_enabled(false);
    frame("back to CPU without reloading", 0xffu);
    recomp_sparring_dummy_set_enabled(true);
    in_fight = false;
    frame("back to character select", 0xffu);
    in_fight = true;
    frame("next fight", 1u);
    *u32(CONNECTED_PADS) = 1u;
    frame("disconnected", 0xffu);
    *u32(CONNECTED_PADS) = 7u;
    *b(PAD_SIDE + 1u) = 0u;
    frame("skip assigned pad", 2u);
    sparring(1u);
    *b(BATTLE_MODE) = 10u;
    frame("Tag with player on right", 0u);
    recomp_sparring_dummy_set_online(true);
    frame("online", 0xffu);
    recomp_sparring_dummy_set_online(false);
    vs_cpu = true;
    frame("Versus as Sparring", 0xffu);
    vs_cpu = false;
    *b(BATTLE_MODE) = 5u;
    frame("Versus", 0xffu);
    *b(BATTLE_MODE) = 9u;
    *u32(FRONTEND_SELECTED_MODE) = 5u;
    frame("other frontend mode", 0xffu);
    sparring(0u);
    *b(PLAYER_PAD_INDEX + 1u) = 3u;
    frame("restore the original pad index", 1u);
    *b(SIDE_IN_USE + 1u) = 1u;
    frame("occupied side", 0xffu);
    *b(HUMAN + SIDE_STRIDE) = 1u;
    *b(PAD_SIDE + 3u) = 1u;
    *b(PLAYERS) = 1u;
    frame("two players already joined", 0xffu);

    free(recomp_fast_ram);
    return failures != 0u;
}
