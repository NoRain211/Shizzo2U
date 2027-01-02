/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "sparring_dummy.h"
#include "game_state.h"
#include "kernel_abi.h"
#include "sparring_record.h"
#include "vs_cpu.h"

#include <string.h>

/* Joining a second player at 0x136370 leaves Sparring's character select
   with two joined pads when it expects one. Instead, lend the dummy a pad
   only during cpu_ai_task's input pass (0x120e0). It calls 0x1f4c0 for
   slots 0..3, processes both sides, then calls 0x11710 before yielding.
   No other task sees the temporary input or human flag. */
enum {
    STICK_BITS = 0x0001f4c0u,
    POPUP_UPDATE = 0x00011710u,
    BATTLE_MODE = 0x0087cfa0u,       /* 9/10: Sparring Normal/Tag */
    FRONTEND_SELECTED_MODE = 0x00df57b4u,
    HUMAN = 0x0087ae30u,
    SIDE_STRIDE = 0x94u,
    SIDE_IN_USE = 0x008a56d4u,
    PAD_SIDE = 0x008a56f4u,          /* 0xff unassigned */
    PLAYER_PAD_INDEX = 0x008a56dcu,  /* selects the pad's button mapping */
    PLAYER_PADS = 0x0087d260u,
    CONNECTED_PADS = 0x00a94a68u,
    PADS = 0x00a94a70u,
    PAD_SIZE = 0x30u,
    PAD_COUNT = 4u,
    CAMERA_SIDE = 0x0087d49fu,       /* the game reads left and right as forward or back by it */
};

extern void sub_0001F4C0(void);
extern void sub_00011710(void);

static bool enabled, online_session;
static struct {
    bool active;
    unsigned side;
    uint8_t index, inputs[2u * PAD_SIZE]; /* both sides' records */
} saved;

static uint8_t *byte_at(uint32_t address) { return recomp_memory(address, 1u); }

void recomp_sparring_dummy_set_enabled(bool on)
{
    enabled = on;
}

void recomp_sparring_dummy_set_online(bool online)
{
    online_session = online;
}

bool recomp_sparring_dummy_fight(void)
{
    const uint8_t mode = *byte_at(BATTLE_MODE);
    return !online_session && (mode == 9u || mode == 10u) &&
        *recomp_memory_u32(FRONTEND_SELECTED_MODE) == 6u &&
        recomp_game_in_fight() && !recomp_vs_cpu_active();
}

/* Copies the first free pad's input to the dummy's record; PAD_COUNT for none. */
static unsigned copy_free_pad(uint8_t *input)
{
    const uint32_t connected = *recomp_memory_u32(CONNECTED_PADS);
    unsigned pad = 0u;
    while (pad < PAD_COUNT && (!(connected & (1u << pad)) || *byte_at(PAD_SIDE + pad) != 0xffu)) ++pad;
    /* Same pad copy as fight_copy_player_pads (0xda080), which skips
       unoccupied sides. The stick and button readers need the full record. */
    if (pad < PAD_COUNT) memcpy(input, recomp_memory(PADS + pad * PAD_SIZE, PAD_SIZE), PAD_SIZE);
    return pad;
}

static void begin_input(void)
{
    if (!recomp_sparring_dummy_fight()) return;

    const uint8_t left = *byte_at(HUMAN), right = *byte_at(HUMAN + SIDE_STRIDE);
    if (left + right != 1u) return;
    const unsigned side = left == 1u ? 1u : 0u;
    if (*byte_at(SIDE_IN_USE + side) != 0u) return;

    uint8_t *inputs = recomp_memory(PLAYER_PADS, 2u * PAD_SIZE);
    uint8_t *dummy = inputs + side * PAD_SIZE, *player = inputs + (1u - side) * PAD_SIZE;
    memcpy(saved.inputs, inputs, sizeof saved.inputs);
    unsigned pad = PAD_COUNT;
    if (recomp_game_in_active_fight() && recomp_sparring_record_step(player, dummy, *byte_at(CAMERA_SIDE)))
        pad = *byte_at(PLAYER_PAD_INDEX + 1u - side); /* the player's button mapping */
    else if (enabled)
        pad = copy_free_pad(dummy);
    if (pad >= PAD_COUNT) {
        memcpy(inputs, saved.inputs, sizeof saved.inputs);
        return;
    }
    uint8_t *index = byte_at(PLAYER_PAD_INDEX + side);
    saved.active = true;
    saved.side = side;
    saved.index = *index;
    *index = (uint8_t)pad;
    *byte_at(HUMAN + side * SIDE_STRIDE) = 1u;
}

static void stick_bits(void)
{
    if (kernel_arg(1u) == 0u) begin_input();
    sub_0001F4C0();
}

static void popup_update(void)
{
    if (saved.active) {
        *byte_at(HUMAN + saved.side * SIDE_STRIDE) = 0u;
        *byte_at(PLAYER_PAD_INDEX + saved.side) = saved.index;
        memcpy(recomp_memory(PLAYER_PADS, sizeof saved.inputs), saved.inputs, sizeof saved.inputs);
        saved.active = false;
    }
    sub_00011710();
}

RecompFunction recomp_sparring_dummy_lookup_manual(uint32_t guest_address)
{
    switch (guest_address) {
    case STICK_BITS: return stick_bits;
    case POPUP_UPDATE: return popup_update;
    default: return NULL;
    }
}
