/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "sparring_dummy.h"
#include "vs_cpu.h"

#include <stdbool.h>
#include <stdio.h>

/* Sparring Dummy control (issue #556). Retail Sparring (frontend mode 6, game
   modes 9 and 10) confirms the Normal/Tag screen with
   frontend_assign_confirming_pad_side's third argument 0, so only the active
   pad gets a side; its partner side has no human flag and the fight runs it on
   the Sparring dummy AI (0x28ad20). With PC SETTINGS' row set to 2P and a
   second controller connected, frontend_selection_copy_to_side_setup
   (0x136370) gives that pad the other side: the same side/pad fields
   battle_assign_pad_to_side (0xd8e80) writes, battle_set_side_human
   (0xd8f60) sets the side's human byte at 0x87ae30 / 0x87aec4, and the
   player flag becomes 1 (both sides human). The human input path
   (cpu_ai_task, 0x120e0) then reads the second pad for the dummy side.
   Character select still lets the first pad pick both fighters.

   The row stands down in online runs (Sparring is offline only) and while
   versus-as-Sparring (vs_cpu.c) owns the match. It applies at the next
   Sparring match. */

enum {
    COPY_TO_SIDE_SETUP = 0x00136370u,
    GAME_MODE = 0x00878392u,          /* 9/10: Sparring Normal/Tag */
    PLAYERS = 0x008783a8u,            /* 1 when both sides have a human pad */
    MATCH_SIDE_SETUP = 0x0087ae30u,   /* u8 human flag per match side, 0x94 apart */
    SIDE_STRIDE = 0x94u,
    FRONTEND_SELECTED_MODE = 0x00df57b4u,
    SIDE_IN_USE = 0x008a56d4u,        /* u8 per side 0..3 */
    PAD_SIDE = 0x008a56f4u,           /* u8 per pad: side, 0xff unassigned */
    PLAYER_PAD_INDEX = 0x008a56dcu,   /* u8 per side: its pad */
    PLAYER_CONTROLLER_SLOT = 0x008a56c0u,
    CONTROLLER_SIDE = 0x008a575cu,
    CONNECTED_PADS = 0x00a94a68u,     /* u32 bitmask of connected gamepads */
    SIDE_COUNT = 2u,
    PAD_COUNT = 4u,
    FRONTEND_SPARRING = 6u,
    GAME_SPARRING = 9u,
    GAME_TRAINING = 10u,
    PLAYERS_ONE = 0u,
    PLAYERS_TWO = 1u,
    NO_SIDE = 0xffu,
};

extern void sub_00136370(void);

static bool enabled, online_session;

static uint8_t *byte_at(uint32_t address) { return recomp_memory(address, 1u); }

void recomp_sparring_dummy_set_enabled(bool on)
{
    enabled = on;
}

void recomp_sparring_dummy_set_online(bool online)
{
    online_session = online;
}

static bool human_side(unsigned side)
{
    return *byte_at(MATCH_SIDE_SETUP + side * SIDE_STRIDE) == 1u;
}

/* Give the non-human side a connected pad not already assigned to a side. */
static void assign_dummy_side(void)
{
    const bool human[2] = {human_side(0u), human_side(1u)};
    if (human[0] == human[1]) return; /* need one human side, or both already human */
    const unsigned player = human[0] ? 0u : 1u;
    const unsigned dummy = player ^ 1u;
    if (*byte_at(SIDE_IN_USE + dummy) != 0u) return;
    if (*byte_at(SIDE_IN_USE + player) == 0u) return;
    const unsigned player_pad = *byte_at(PLAYER_PAD_INDEX + player);
    if (player_pad >= PAD_COUNT) return;
    const uint32_t connected = *recomp_memory_u32(CONNECTED_PADS) & ((1u << PAD_COUNT) - 1u);
    unsigned pad = PAD_COUNT;
    for (unsigned candidate = 0u; candidate < PAD_COUNT; ++candidate) {
        if (candidate == player_pad || (connected & (1u << candidate)) == 0u) continue;
        if (*byte_at(PAD_SIDE + candidate) != NO_SIDE) continue;
        pad = candidate;
        break;
    }
    if (pad == PAD_COUNT) return;

    /* battle_assign_pad_to_side(dummy, pad, 0xff) */
    *byte_at(SIDE_IN_USE + dummy) = 1u;
    *byte_at(PAD_SIDE + pad) = (uint8_t)dummy;
    *byte_at(PLAYER_PAD_INDEX + dummy) = (uint8_t)pad;
    *byte_at(PLAYER_CONTROLLER_SLOT + dummy) = (uint8_t)pad;
    *byte_at(CONTROLLER_SIDE + pad) = (uint8_t)dummy;
    /* battle_set_side_human(dummy, 1) and the two-human player flag. */
    *byte_at(MATCH_SIDE_SETUP + dummy * SIDE_STRIDE) = 1u;
    *byte_at(PLAYERS) = PLAYERS_TWO;
    fprintf(stderr, "recomp sparring dummy: controller %u controls side %u\n",
        pad + 1u, dummy + 1u);
}

static bool is_sparring(void)
{
    const uint8_t mode = *byte_at(GAME_MODE);
    return (mode == GAME_SPARRING || mode == GAME_TRAINING) &&
        *recomp_memory_u32(FRONTEND_SELECTED_MODE) == FRONTEND_SPARRING;
}

/* frontend_selection_copy_to_side_setup: the game copies the selection into
   both side records and sets the human flags and player flag from the pads
   that joined during select. Run it unchanged, then add the second pad for
   offline Sparring when the row is on. */
static void copy_to_side_setup(void)
{
    sub_00136370();
    if (!enabled || online_session || recomp_vs_cpu_active()) return;
    if (!is_sparring()) return;
    assign_dummy_side();
}

RecompFunction recomp_sparring_dummy_lookup_manual(uint32_t guest_address)
{
    return guest_address == COPY_TO_SIDE_SETUP ? copy_to_side_setup : NULL;
}
