/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "sparring_dummy.h"
#include "kernel_abi.h"
#include "vs_cpu.h"

#include <stdbool.h>
#include <stdio.h>

/* Sparring Dummy control (issue #556). Retail Sparring (frontend mode 6, game
   modes 9 and 10) confirms the Normal/Tag screen with
   frontend_assign_confirming_pad_side's third argument 0, so only the active
   pad gets a side; its partner side has no human flag and the fight runs it on
   the Sparring dummy AI (0x28ad20). With PC SETTINGS' row set to 2P and a
   second controller connected, frontend_selection_copy_to_side_setup
   (0x136370) gives that pad the other side before the original runs: the same
   battle_assign_pad_to_side (0xd8e80) and battle_set_side_human (0xd8f60)
   calls the game makes for a joined pad. The original then copies the
   selection and computes the human and player flags with both sides human.
   The human input path (cpu_ai_task, 0x120e0) reads the second pad for the
   dummy side; Character Select still lets the first pad pick both fighters.

   The row stands down in online runs (Sparring is offline only) and while
   versus-as-Sparring (vs_cpu.c) owns the match. It applies at the next
   Sparring match. */

enum {
    COPY_TO_SIDE_SETUP = 0x00136370u,
    GAME_MODE = 0x00878392u,          /* 9/10: Sparring Normal/Tag */
    FRONTEND_SELECTED_MODE = 0x00df57b4u,
    SIDE_IN_USE = 0x008a56d4u,        /* u8 per side 0..3 */
    PAD_SIDE = 0x008a56f4u,           /* u8 per pad: side, 0xff unassigned */
    CONNECTED_PADS = 0x00a94a68u,     /* u32 bitmask of connected gamepads */
    PAD_COUNT = 4u,
    FRONTEND_SPARRING = 6u,
    GAME_SPARRING = 9u,
    GAME_TRAINING = 10u,
    NO_SIDE = 0xffu,
};

extern void sub_00136370(void);
extern void sub_000D8E80(void); /* battle_assign_pad_to_side(side, pad, slot) */
extern void sub_000D8F60(void); /* battle_set_side_human(side, human) */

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

/* Give the empty side a connected pad that has no side yet. */
static void assign_dummy_side(void)
{
    const bool used0 = *byte_at(SIDE_IN_USE) != 0u;
    const bool used1 = *byte_at(SIDE_IN_USE + 1u) != 0u;
    if (used0 == used1) return; /* need one occupied human side */
    const uint8_t dummy = used0 ? 1u : 0u;
    const uint32_t connected = *recomp_memory_u32(CONNECTED_PADS) & ((1u << PAD_COUNT) - 1u);
    unsigned pad = PAD_COUNT;
    for (unsigned candidate = 0u; candidate < PAD_COUNT; ++candidate) {
        if ((connected & (1u << candidate)) != 0u && *byte_at(PAD_SIDE + candidate) == NO_SIDE) {
            pad = candidate;
            break;
        }
    }
    if (pad == PAD_COUNT) return;

    const uint32_t assign[3] = {dummy, pad, 0xffu};
    kernel_call_lifted(sub_000D8E80, assign, 3u);
    const uint32_t human[2] = {dummy, 1u};
    kernel_call_lifted(sub_000D8F60, human, 2u);
    fprintf(stderr, "recomp sparring dummy: controller %u controls side %u\n",
        pad + 1u, dummy + 1u);
}

static bool is_sparring(void)
{
    const uint8_t mode = *byte_at(GAME_MODE);
    return (mode == GAME_SPARRING || mode == GAME_TRAINING) &&
        *recomp_memory_u32(FRONTEND_SELECTED_MODE) == FRONTEND_SPARRING;
}

/* frontend_selection_copy_to_side_setup: give Sparring's dummy side a second
   pad first, then let the game copy the selection and set its human and player
   flags from the pads that joined. */
static void copy_to_side_setup(void)
{
    if (enabled && !online_session && !recomp_vs_cpu_active() && is_sparring())
        assign_dummy_side();
    sub_00136370();
}

RecompFunction recomp_sparring_dummy_lookup_manual(uint32_t guest_address)
{
    return guest_address == COPY_TO_SIDE_SETUP ? copy_to_side_setup : NULL;
}
