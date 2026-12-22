/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "tag_stage.h"
#include "kernel_abi.h"
#include "xbox_memory_layout.h"

#include <math.h>
#include <string.h>

enum {
    BATTLE_PHASE = 0x00878394u,
    STAGE_SLOT = 0x008783a9u,
    STAGE_IDS = 0x0087cfa4u,
    STAGE_PARTNERS = 0x00695978u,
    STAGE_AREA = 0x0087d570u,
    PREVIOUS_AREA = 0x0087d571u,
    FALL_STATE = 0x0087d225u,
    FALL_PHASE = 0x00df38c4u,
    TAG_MATCH = 0x0087d49du,
    BATTLE_MODE = 0x0087cfa0u,
    TAG_ENTER_MASK = 0x00879bfdu,
    FIGHTER_POSITION = 0x0087ae34u,
    FIGHTER_YAW = 0x0087ae44u,
    FIGHTER_LIFE = 0x0087ae54u,
    FIGHTER_PENDING_MOVE = 0x0087ae64u,
    FIGHTER_FALL_AIR = 0x0087ae84u,
    FIGHTER_HIT_FLAGS = 0x0087ae8eu,
    FIGHTER_DANGER = 0x00df3bf0u,
    FIGHTER_FALL_HOLD = 0x00df3c6cu,
    TAG_ACTOR = 0x008a8c78u,
    TAG_POSE = 0x008a9454u,
    SINE_TABLE = 0x00e65f68u,
    REPLAY_HELD = 0x008a7f00u,
    REPLAY_CURRENT = 0x008a7edcu,
    REPLAY_NEXT = 0x008a7c98u,
};

extern void sub_001747F0(void);
extern void sub_0021F220(void);
extern void sub_000C5650(void);
extern void sub_000C5D40(void);
extern void sub_000E6AF0(void);
extern void sub_000FF5E0(void);
extern void sub_001000B0(void);
extern void sub_00100230(void);
extern void sub_00100310(void);
extern void sub_001027B0(void);
extern void sub_00102DC0(void);
extern void sub_0010A9C0(void);
extern void sub_0010BC40(void);
extern void sub_0010E830(void);
extern void sub_00144F70(void);

static uint8_t byte_at(uint32_t address) { return *recomp_memory(address, 1u); }

static uint8_t current_stage(void)
{
    return byte_at(STAGE_IDS + byte_at(STAGE_SLOT));
}

static bool original_tag_stage(void)
{
    const uint8_t id = current_stage();
    return id == 9u || id == 51u || id == 54u || id == 55u || id == 56u;
}

static bool four_fighters(void)
{
    return byte_at(TAG_MATCH) || byte_at(BATTLE_MODE) == 8u;
}

/* Stage fall in progress: do not check FIGHTER_DANGER alone, since non-fall
   danger-wall KOs (e.g. Bio Lab, Danger Zone) leave FIGHTER_DANGER set while
   FALL_STATE is 0, FALL_PHASE is -1, and FIGHTER_FALL_AIR is 0. */
static bool fall_in_progress(void)
{
    const int32_t phase = (int32_t)*recomp_memory_u32(FALL_PHASE);
    return byte_at(FALL_STATE) != 0u || phase != -1 ||
        byte_at(FIGHTER_FALL_AIR) != 0u || byte_at(FIGHTER_FALL_AIR + 0x94u) != 0u;
}

/* 0x10a9c0(void): retail Tag stages have no drops or slopes, so the KO
   partner-entry gate never checks stage fall state. Returning 1 mid-fall
   replaces the falling fighter before the winner follows down, stranding
   FALL_STATE (0x87d225) at 1 and FALL_PHASE (0xdf38c4) at 3: attacks stay
   wiped to 0xffff and Time Up deadlocks round end and the Start menu. */
static void tag_swap_ready(void)
{
    if (four_fighters() && !original_tag_stage() && fall_in_progress()) {
        kernel_return(0u, 0u);
        return;
    }
    sub_0010A9C0();
}

/* 0x10e830(void): executes queued partner entries in 0x879bfd. Clear any
   upper-tier floor lock (0xdf3c6c) left by a KO'd fighter who stayed above
   while the winner fell, before 0x10e6a0 -> 0x10bc40 queries floor height. */
static void tag_partner_enter_step(void)
{
    if (four_fighters() && !original_tag_stage()) {
        const uint8_t mask = byte_at(TAG_ENTER_MASK);
        for (uint32_t side = 0u; side < 2u; ++side) {
            if (mask & (1u << side)) *recomp_memory(FIGHTER_FALL_HOLD + side, 1u) = 0u;
        }
    }
    sub_0010E830();
}

/* 0x1027b0(side): makes the upper-tier fighter follow down after a drop.
   In battle phase 3 (Tag/Team KO wait), a KO'd fighter left on the upper
   tier returns early without settling as phase 5 does at 0x102a60. Once
   the fallen side reaches danger state 2, settle the KO'd side so 0x1018e0
   clears FALL_STATE and the partner can enter on the lower tier. */
static void ledge_fall_follow(void)
{
    const uint32_t side = kernel_arg(1u) & 0xffu;
    if (side < 2u && byte_at(FALL_STATE) == 1u) {
        const uint32_t other = side ^ 1u;
        const uint32_t stride = side * 0x94u;
        const uint8_t stage = current_stage();
        const uint8_t area = byte_at(STAGE_AREA);
        const int32_t phase = (int32_t)*recomp_memory_u32(FALL_PHASE);
        const bool stage_ready = !(phase >= 0 && phase < 2) &&
            !(stage == 0x21u && area == 3u && phase < 4);
        if (four_fighters() && !original_tag_stage() &&
            byte_at(BATTLE_PHASE) == 3u && stage_ready &&
            *recomp_memory_u16(FIGHTER_LIFE + stride) == 0u &&
            byte_at(FIGHTER_DANGER + side) == 0u &&
            byte_at(FIGHTER_FALL_AIR + stride) == 0u &&
            byte_at(FIGHTER_DANGER + other) == 2u) {
            *recomp_memory(FIGHTER_DANGER + side, 1u) = 2u;
            *recomp_memory(FIGHTER_FALL_HOLD + side, 1u) = 1u;
            *recomp_memory_u16(FIGHTER_PENDING_MOVE + stride) = 0xffffu;
            *recomp_memory(FIGHTER_HIT_FLAGS + stride, 1u) = 0u;
            kernel_return(0u, 0u);
            return;
        }
    }
    sub_001027B0();
}

/* 0xc5650 loads optional stage actors from 0x693350 into the inactive
   fighter bank (0xd4fe0 / 0xd53f0). Tag and Team need that bank for the
   selected partner. Report no extra actor just as on the retail Tag stages. */
static void stage_actor(void)
{
    if (four_fighters()) kernel_return(0u, 0u);
    else sub_000C5650();
}

/* Stages 24 (0x1747f0) and 57 (0x21f220) drive their optional stage actor
   through g_tag_actor (0x8a8c78) and clear it via 0xee020 on phase resets
   (g_stage_context+0x87), view-cone culls, and failed 0xc5710 lookups.
   When four_fighters() skips loading that actor in 0xc5650, those updates
   otherwise wipe the tag partner during intros, victories, and tags. */
static void stage24_actor_update(void)
{
    if (four_fighters()) kernel_return(0u, 0u);
    else sub_001747F0();
}

static void stage57_actor_update(void)
{
    if (four_fighters()) kernel_return(0u, 0u);
    else sub_0021F220();
}

/* 0xc5d40(evict, size_out) borrows the other stage slot in four-bank
   matches. Keep the partner loaded for 0xc91e0, including when Battle
   Record opens from the lower tier (partner marker 0xfe). The first flag
   evicts a resident bank, which the dedicated scratch region never holds. */
static void stage_scratch(void)
{
    if (four_fighters() && byte_at(STAGE_PARTNERS + current_stage()) != 0xffu) {
        const uint32_t size = kernel_arg(2u);
        if (size) *recomp_memory_u32(size) = XBOX_STAGE_SCRATCH_SIZE;
        kernel_return(0u, XBOX_STAGE_SCRATCH_BASE);
        return;
    }
    sub_000C5D40();
}

typedef struct Position { float x, y, z; } Position;

static Position position(uint32_t address)
{
    Position value;
    memcpy(&value, recomp_memory(address, sizeof value), sizeof value);
    return value;
}

/* 0x10bd70 tries the authored points first. Its wall fallback takes
   (entry, side, landing) and reuses the landing argument as scratch.
   Failure puts the new fighter straight into idle, skipping both move
   0x35 and the pending-command reset in 0x10e910. */
static void tag_wall_entry(void)
{
    if (!four_fighters() || original_tag_stage()) {
        sub_0010BC40();
        return;
    }
    const uint32_t out = kernel_arg(1u), side = kernel_arg(2u);
    const Position landing = position(kernel_arg(3u));
    sub_0010BC40();
    if (recomp_runtime.registers.eax == 1u) {
        const Position entry = position(out);
        /* A point beyond a ledge can sample another tier or the height
           grid's out-of-bounds sentinel. Use the usual three-unit rise. */
        const float rise = entry.y - landing.y;
        if (rise > 0.0f && rise <= 6.0f) return;
    }
    /* If the wall lookup missed or sampled a different floor, build the
       approach from the landing point instead of keeping the unsafe X/Z. */
    const Position opponent = position(FIGHTER_POSITION + (side ^ 1u) * 0x94u);
    const float dx = landing.x - opponent.x, dz = landing.z - opponent.z;
    const float distance = sqrtf(dx * dx + dz * dz);
    Position entry = landing;
    if (distance > 0.0f) {
        entry.x += 2.0f * (dx / distance);
        entry.z += 2.0f * (dz / distance);
    } else {
        entry.x += side ? 2.0f : -2.0f;
    }
    entry.y = landing.y + 3.0f;
    memcpy(recomp_memory(out, sizeof entry), &entry, sizeof entry);
    recomp_runtime.registers.eax = 1u;
}

static float sine(uint16_t angle)
{
    float value;
    memcpy(&value, recomp_memory(SINE_TABLE + angle * 4u, sizeof value), sizeof value);
    return value;
}

static void shift_position(uint32_t address, Position before, Position after, float s, float c)
{
    Position p = position(address);
    const float x = p.x - before.x, z = p.z - before.z;
    p.x = after.x + (x * c + z * s);
    p.y += after.y - before.y;
    p.z = after.z + (z * c - x * s);
    memcpy(recomp_memory(address, sizeof p), &p, sizeof p);
}

/* 0x102dc0(side) moves both fighters. Their common transform can be
   recovered from side 0 even for a reverse shift or a fixed landing.
   The third actor's live pose and its stream copy (0xefc90) are separate. */
static void shift_fighters(void)
{
    if (!byte_at(TAG_MATCH) || !*recomp_memory_u32(TAG_ACTOR)) {
        sub_00102DC0();
        return;
    }
    const Position before = position(FIGHTER_POSITION);
    const uint16_t yaw = *recomp_memory_u16(FIGHTER_YAW);
    sub_00102DC0();
    const Position after = position(FIGHTER_POSITION);
    const uint16_t turn = (uint16_t)(*recomp_memory_u16(FIGHTER_YAW) - yaw);
    if (turn == 0u && before.x == after.x && before.y == after.y && before.z == after.z) return;
    const float s = turn ? sine(turn) : 0.0f;
    const float c = turn ? sine((uint16_t)(turn + 0x4000u)) : 1.0f;
    shift_position(TAG_ACTOR + 0x10u, before, after, s, c);
    *recomp_memory_u16(TAG_ACTOR + 0x38u) += turn;
    *recomp_memory_u16(TAG_ACTOR + 0x3au) += turn;
    if (byte_at(TAG_POSE + 0x10u) & 7u) {
        shift_position(TAG_POSE, before, after, s, c);
        *recomp_memory_u16(TAG_POSE + 0xcu) += turn;
    }
}

/* 0xe6af0(interpolate) skips 0xe6b29..0xe6b90 in Tag. Restore the
   recorded tier before its partner swaps, disabling interpolation across
   boundaries just as singles does. Keep the Tag flag set for those swaps. */
static void replay_frame(void)
{
    if (byte_at(TAG_MATCH) && *recomp_memory_u16(REPLAY_HELD)) {
        const uint8_t *frame = recomp_memory(*recomp_memory_u32(REPLAY_CURRENT), 4u);
        const uint8_t *next = recomp_memory(*recomp_memory_u32(REPLAY_NEXT), 4u);
        const uint8_t slot = frame[0] & 15u;
        const bool changed = slot != byte_at(STAGE_SLOT) || frame[2] != byte_at(STAGE_AREA);
        if (changed || slot != (next[0] & 15u) || frame[2] != next[2])
            *recomp_memory_u32(recomp_runtime.registers.esp + 4u) = 0u;
        *recomp_memory(STAGE_SLOT, 1u) = slot;
        *recomp_memory(STAGE_AREA, 1u) = frame[2];
        *recomp_memory(PREVIOUS_AREA, 1u) = frame[3];
        *recomp_memory(FALL_STATE, 1u) = frame[0] >> 4u;
        if (changed) kernel_call_lifted(sub_00144F70, NULL, 0u);
    }
    sub_000E6AF0();
}

/* 0x100690 and 0x100970 share the last 12 bytes (+0x41) of a 77-byte
   spectator frame between partner and stage state. Keep the frame stride
   and the game's own three-byte singles codec, including relative tier
   (the two machines can load the same stage into opposite slots).
   Bit 7 of the six-bit partner flags marks an extended frame. With no
   partner on screen, its relative position is unused. During a tag, use
   four low mantissa bits of each spectator xyz float (0xffbb0) instead.
   No fighter simulation state or partner data is quantized. */
enum { TAG_TAIL = 0x41u, STAGE_PRESENT = 0x80u };
static const uint8_t stream_xyz[] = {4u, 8u, 12u, 31u, 35u, 39u};

static void pack_tag(void)
{
    const uint32_t tail = kernel_arg(1u);
    if (original_tag_stage()) {
        sub_000FF5E0();
        return;
    }
    recomp_runtime.registers.esp -= 4u;
    const uint32_t temp = recomp_runtime.registers.esp;
    *recomp_memory_u32(temp) = 0u;
    kernel_call_lifted(sub_00100230, &temp, 1u);
    const uint32_t stage = *recomp_memory_u32(temp);
    recomp_runtime.registers.esp += 4u;
    sub_000FF5E0();
    uint8_t *frame = recomp_memory(tail - TAG_TAIL, TAG_TAIL + 12u);
    uint8_t *tag = frame + TAG_TAIL;
    tag[11] |= STAGE_PRESENT;
    if ((tag[0] & 7u) == 0u) {
        memcpy(tag + 3u, &stage, 3u);
    } else {
        for (unsigned i = 0u; i < sizeof stream_xyz; ++i) {
            uint8_t *part = frame + stream_xyz[i];
            *part = (uint8_t)((*part & 0xf0u) | ((stage >> (4u * i)) & 15u));
        }
    }
}

static void apply_tag(void)
{
    const uint32_t tail = kernel_arg(1u);
    uint8_t *tag = recomp_memory(tail, 12u);
    if (!(tag[11] & STAGE_PRESENT)) {
        sub_001000B0();
        return;
    }
    uint32_t stage = 0u;
    const bool idle = (tag[0] & 7u) == 0u;
    if (idle) {
        memcpy(&stage, tag + 3u, 3u);
        memset(tag + 3u, 0, 3u);
    } else {
        const uint8_t *frame = recomp_memory(tail - TAG_TAIL, TAG_TAIL);
        for (unsigned i = 0u; i < sizeof stream_xyz; ++i)
            stage |= (uint32_t)(frame[stream_xyz[i]] & 15u) << (4u * i);
    }
    recomp_runtime.registers.esp -= 4u;
    const uint32_t temp = recomp_runtime.registers.esp;
    *recomp_memory_u32(temp) = stage;
    kernel_call_lifted(sub_00100310, &temp, 1u);
    recomp_runtime.registers.esp += 4u;
    sub_001000B0();
    if (idle) memcpy(tag + 3u, &stage, 3u);
}

RecompFunction recomp_tag_stage_lookup_manual(uint32_t address)
{
    switch (address) {
    case 0x001747f0u: return stage24_actor_update;
    case 0x0021f220u: return stage57_actor_update;
    case 0x000c5650u: return stage_actor;
    case 0x000c5d40u: return stage_scratch;
    case 0x000e6af0u: return replay_frame;
    case 0x000ff5e0u: return pack_tag;
    case 0x001000b0u: return apply_tag;
    case 0x001027b0u: return ledge_fall_follow;
    case 0x00102dc0u: return shift_fighters;
    case 0x0010a9c0u: return tag_swap_ready;
    case 0x0010bc40u: return tag_wall_entry;
    case 0x0010e830u: return tag_partner_enter_step;
    default: return NULL;
    }
}
