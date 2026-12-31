/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "custom_stage_vault.h"
#include "custom_stage_bundle.h"
#include "kernel_abi.h"

#include <math.h>
#include <string.h>

enum {
    SLOT_BIN = 0x0087d08cu, /* per slot: its _dat.bin buffer, */
    SLOT_WORK = 0x0087d094u, /* and its work buffer */
    SLOT_STRIDE = 20u,
    STATE_MAGIC = 0x544c4156u, /* "VALT" */
    SIDES = 0x0087ae30u,
    SIDE_STRIDE = 0x94u,
    SIDE_CHARACTER = 0x01u,
    SIDE_POSITION = 0x04u,
    SIDE_YAW = 0x14u,
    SIDE_MOVED = 0x23u,
    SIDE_MOVE = 0x32u,
    SIDE_PAIRED = 0x36u,
    AIMED_AT = 0x00df3bc8u,    /* per side, 16 bytes: where a knocked fighter hits the wall */
    FACING_SNAP = 0x00df3e08u, /* u8 per side; 2: a move does not turn toward the opponent any more (0x10e250) */
    BATTLE_PHASE = 0x00878394u,
    PHASE_FIGHT = 2u,
    MOVE_START = 0x0010cce0u,  /* fighter_move_start, cdecl (move, side, 0) */
    MOVE_DASH = 3u,
    MOVE_RUN = 5u,
    /* wall_reaction_move_lookup's row 10 */
    MOVE_FLIP_FIRST = 0x275u,
    MOVE_FLIP_LAST = 0x278u,
    /* The vault runs as this step, whose class (0xd) ends in the neutral stance as DOA4's vault does. Nothing in the game
       asks for this number, and its script is in the common table, so every fighter has it. */
    MOVE_VAULT = 0xc2u,
    MOTION_CHANNELS = 44u,
    SCRIPT_HEADER = 6u,
    SCRIPT_END = 0xffffu,
};

/* DOA4 0x824e5408: 60 degrees, and the ranges of its two moves. */
static const float STEEPEST = 0.5f, NEAR_REACH = 0.7f, FAR_REACH = 1.5f;
/* shortcut: a body's half width, chosen so that the far side's wall takes over without a jolt; measure DOA4's if it shows. */
static const float CLEAR = 0.45f;
static const float NUDGE = 0.08f; /* metres an update out of the rail, for one who was hit on top of it */

static float side_float(uint32_t side, uint32_t offset)
{
    float value;
    memcpy(&value, recomp_memory(SIDES + side * SIDE_STRIDE + offset, 4u), 4u);
    return value;
}

static uint16_t side_move(uint32_t side)
{
    uint16_t move;
    memcpy(&move, recomp_memory(SIDES + side * SIDE_STRIDE + SIDE_MOVE, 2u), 2u);
    return move;
}

static uint32_t state_at(uint32_t slot)
{
    return *recomp_memory_u32(SLOT_WORK + slot * SLOT_STRIDE) + CUSTOM_VAULT_WORK_OFFSET;
}

static bool load(const CustomVault *v, uint32_t stage_id, uint32_t slot, CustomVaultState *st)
{
    if (v->rail_count == 0u) return false;
    memcpy(st, recomp_memory(state_at(slot), sizeof *st), sizeof *st);
    return st->magic == STATE_MAGIC && st->stage_id == stage_id;
}

static void store(uint32_t slot, const CustomVaultState *st) { memcpy(recomp_memory(state_at(slot), sizeof *st), st, sizeof *st); }

bool custom_vault_valid(const CustomVault *v, const uint8_t *bin, size_t size)
{
    if (v->rail_count != 0u && v->fighter_count == 0u) return false;
    for (unsigned i = 0u; i < v->fighter_count * 2u; ++i) {
        const CustomVaultMotion *m = &v->fighters[i / 2u].motions[i % 2u];
        if (m->record % 4u != 0u || (uint64_t)m->record + MOTION_CHANNELS * 4u > size) return false;
        for (unsigned k = 0u; k < MOTION_CHANNELS; ++k) {
            const uint32_t at = custom_stage_le32(bin + m->record + k * 4u);
            if (at % 2u != 0u || at >= size) return false;
        }
        uint64_t at = (uint64_t)m->script + SCRIPT_HEADER;
        while (at + 2u <= size && (bin[at] | bin[at + 1u] << 8) != SCRIPT_END) at += 2u;
        if (m->script % 2u != 0u || at + 2u > size) return false;
    }
    return true;
}

float custom_vault_reach(const CustomVault *v, const float at[3], uint32_t yaw, unsigned *rail)
{
    /* Forward is a quarter turn on from the yaw. */
    const float angle = (float)((yaw + 0x4000u) & 0xffffu) * (6.2831853f / 65536.0f), x = sinf(angle), z = cosf(angle);
    float nearest = -1.0f;
    for (unsigned i = 0u; i < v->rail_count; ++i) {
        const float *r = v->rails[i];
        const float out = at[0] > r[1] ? at[0] - r[1] : at[0] < r[0] ? at[0] - r[0] : 0.0f;
        if (out == 0.0f || (out > 0.0f ? -x : x) < STEEPEST) continue;
        const float along = fabsf(out / x), there = at[2] + z * along;
        if (there < r[2] || there > r[3] || (nearest >= 0.0f && along >= nearest)) continue;
        nearest = along;
        *rail = i;
    }
    return nearest;
}

void custom_stage_vault_reset(const CustomVault *v, uint32_t stage_id, uint32_t slot, const uint8_t *bin)
{
    if (v->rail_count == 0u) return;
    const uint32_t base = *recomp_memory_u32(SLOT_BIN + slot * SLOT_STRIDE);
    for (unsigned i = 0u; i < v->fighter_count * 2u; ++i) {
        const uint32_t record = v->fighters[i / 2u].motions[i % 2u].record;
        for (unsigned k = 0u; k < MOTION_CHANNELS; ++k) {
            const uint32_t at = custom_stage_le32(bin + record + k * 4u);
            *recomp_memory_u32(base + record + k * 4u) = at != 0u ? base + at : 0u;
        }
    }
    const CustomVaultState st = {.magic = STATE_MAGIC, .stage_id = stage_id};
    store(slot, &st);
}

bool custom_stage_vault_aimed(const CustomVault *v, uint32_t side, unsigned *rail)
{
    if (side > 1u) return false;
    float at[3];
    memcpy(at, recomp_memory(AIMED_AT + side * 16u, sizeof at), sizeof at);
    for (*rail = 0u; *rail < v->rail_count; ++*rail) {
        const float *r = v->rails[*rail];
        if (at[0] >= r[0] - CLEAR && at[0] <= r[1] + CLEAR && at[2] >= r[2] && at[2] <= r[3]) return true;
    }
    return false;
}

bool custom_stage_vault_flips(const CustomVault *v, uint32_t stage_id, uint32_t slot, uint32_t side)
{
    CustomVaultState st;
    unsigned rail;
    if (!custom_stage_vault_aimed(v, side, &rail) || !load(v, stage_id, slot, &st)) return false;
    const float *r = v->rails[rail];
    float x;
    memcpy(&x, recomp_memory(AIMED_AT + side * 16u, sizeof x), sizeof x);
    st.sides[side].kind = CUSTOM_CROSS_FLIP;
    st.sides[side].rail = (uint8_t)rail;
    st.sides[side].to = x > (r[0] + r[1]) * 0.5f ? -1.0f : 1.0f;
    store(slot, &st);
    return true;
}

bool custom_stage_vault_crossing(const CustomVault *v, uint32_t stage_id, uint32_t slot, uint32_t side)
{
    CustomVaultState st;
    return side < 2u && load(v, stage_id, slot, &st) && st.sides[side].kind != CUSTOM_CROSS_NONE;
}

/* Ends a crossing once the fighter is past the rail. One who was hit out of it is put down on the nearer side. */
static void cross(const CustomVault *v, CustomVaultState *st, uint32_t side)
{
    const float *r = v->rails[st->sides[side].rail < v->rail_count ? st->sides[side].rail : 0u];
    const uint16_t move = side_move(side);
    const bool goes_on = st->sides[side].kind == CUSTOM_CROSS_VAULT ? move == MOVE_VAULT
                                                                    : move >= MOVE_FLIP_FIRST && move <= MOVE_FLIP_LAST;
    const float middle = (r[0] + r[1]) * 0.5f, half = (r[1] - r[0]) * 0.5f + CLEAR, to = st->sides[side].to;
    float x = side_float(side, SIDE_POSITION);
    const float z = side_float(side, SIDE_POSITION + 8u);
    if (goes_on ? (x - middle) * to < half : fabsf(x - middle) < half && z > r[2] - CLEAR && z < r[3] + CLEAR) {
        if (goes_on) return;
        x += x > middle ? NUDGE : -NUDGE;
        memcpy(recomp_memory(SIDES + side * SIDE_STRIDE + SIDE_POSITION, 4u), &x, 4u);
        *recomp_memory(SIDES + side * SIDE_STRIDE + SIDE_MOVED, 1u) = 1u;
        return;
    }
    st->sides[side].kind = CUSTOM_CROSS_NONE;
}

/* DOA4 0x824e5408: anyone who dashes or runs at the rail goes over it, the computer's fighters too. */
static void start(const CustomVault *v, CustomVaultState *st, uint32_t slot, uint32_t side)
{
    const uint16_t move = side_move(side);
    if (st->sides[side ^ 1u].kind == CUSTOM_CROSS_VAULT || (move != MOVE_DASH && move != MOVE_RUN) ||
        *recomp_memory(SIDES + side * SIDE_STRIDE + SIDE_PAIRED, 1u) != 0u ||
        *recomp_memory(BATTLE_PHASE, 1u) != PHASE_FIGHT)
        return;
    float at[3];
    memcpy(at, recomp_memory(SIDES + side * SIDE_STRIDE + SIDE_POSITION, sizeof at), sizeof at);
    unsigned rail = 0u;
    const float reach = custom_vault_reach(v, at, *recomp_memory_u32(SIDES + side * SIDE_STRIDE + SIDE_YAW), &rail);
    if (reach < 0.0f || reach > (move == MOVE_DASH ? NEAR_REACH : FAR_REACH)) return;
    st->sides[side].kind = CUSTOM_CROSS_VAULT;
    st->sides[side].rail = (uint8_t)rail;
    st->sides[side].far = reach > NEAR_REACH;
    st->sides[side].to = at[0] > v->rails[rail][1] ? -1.0f : 1.0f;
    store(slot, st);
    const uint32_t args[3] = {MOVE_VAULT, side, 0u};
    kernel_call_guest(MOVE_START, args, 3u);
    *recomp_memory(FACING_SNAP + side, 1u) = 2u;
}

void custom_stage_vault_update(const CustomVault *v, uint32_t stage_id, uint32_t slot)
{
    CustomVaultState st;
    if (!load(v, stage_id, slot, &st)) return;
    for (uint32_t side = 0u; side < 2u; ++side) {
        if (st.sides[side].kind != CUSTOM_CROSS_NONE) cross(v, &st, side);
        else start(v, &st, slot, side);
    }
    store(slot, &st);
}

bool custom_stage_vault_motion(const CustomVault *v, uint32_t stage_id, uint32_t slot, uint32_t side, uint32_t *script,
    uint32_t *record)
{
    CustomVaultState st;
    if (side > 1u || side_move(side) != MOVE_VAULT || !load(v, stage_id, slot, &st) ||
        st.sides[side].kind != CUSTOM_CROSS_VAULT)
        return false;
    const uint32_t character = *recomp_memory(SIDES + side * SIDE_STRIDE + SIDE_CHARACTER, 1u);
    const CustomVaultFighter *f = v->fighters;
    for (unsigned i = 0u; i < v->fighter_count; ++i)
        if (v->fighters[i].character == character) f = &v->fighters[i];
    const CustomVaultMotion *m = &f->motions[st.sides[side].far != 0u];
    const uint32_t base = *recomp_memory_u32(SLOT_BIN + slot * SLOT_STRIDE);
    *script = base + m->script + SCRIPT_HEADER;
    *record = base + m->record;
    return true;
}
