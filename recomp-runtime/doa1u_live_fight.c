/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "live_fight.h"

#include "game_state.h"
#include "kernel_abi.h"
#include "live_fight_rules.h"
#include "live_session.h"
#include "runtime.h"
#include "synctest.h"

#include <stdio.h>
#include <string.h>

/* DOA1U (Doa1.xbe) online rollback fight hooks and audited pure-draw skips.

   - sub_00033800 (battle_state_update, cdecl) tail-calls sub_00032D20
     (battle_setup_and_round_start) when g_battle_state (0x33227c) == 5.
     sub_00032D20 runs the native ready handshake and lockstep until
     g_lockstep_batch (0x903cf0) reaches 10 (fresh) or 20 (rematch), spawns
     fight tasks 5, 6, 7, 9, 10, and sets g_battle_state = 0 (fighter) or 6
     (spectator). Letting it finish natively keeps msg0f, lockstep token
     (0x903300), and asset loading in sync, then starts rollback for fighters.
   - sub_00075FF0 (online_lockstep_frame, cdecl, 1 arg) hands the fight its
     virtual pads (slots 7 and 8, stride 0x2c, at 0x6e9a90). During rollback
     we copy local/remote pads from g_pad_state[local_port/remote_port] into
     slots 7/8, clear g_lockstep_stalled (0x903ccc), and advance
     g_lockstep_batch (0x903cf0) by 1 so sub_00039B70's per-frame
     srand(token_lo + batch) stays identical on both peers and across rewinds.
   - sub_00070730 (online_lockstep_request_stop, cdecl) ends the fight's
     lockstep at match end; during rollback it rides the next session pad so
     both peers reset lockstep (0x70460) and hand back to Live on the same
     frame before the post-match rematch/lobby menu.
   - sub_00070830 / sub_00070860 (lockstep_set_delay / lockstep_set_frames)
     apply recomp_live_lockstep_shape to 0x903ecc / 0x9031c4. */

enum {
    PAD_STATE = 0x006e9a90u,            /* g_pad_state */
    PAD_BYTES = 0x2cu,
    LOCAL_PAD_SLOT = 7u,
    REMOTE_PAD_SLOT = 8u,
    GAME_MODE = 0x003139cbu,            /* g_game_mode: 1 = Xbox Live Online */
    BATTLE_STATE = 0x0033227cu,         /* g_battle_state: 0 = Intro, 5 = Setup, 6 = Spectator */
    LOCKSTEP_FLAGS = 0x00903cd4u,       /* g_online_lockstep_flags (bit 0 = rival lost, bit 31 = error/disconnect) */
    LOCKSTEP_STALLED = 0x00903cccu,     /* g_lockstep_stalled */
    LOCKSTEP_BATCH = 0x00903cf0u,       /* g_lockstep_batch */
    LOCKSTEP_TOKEN = 0x00903300u,       /* g_lockstep_token (8 bytes; low 32 bits seed srand) */
    LOCKSTEP_NEXT_DELAY = 0x00903eccu,  /* next start delay in batches */
    LOCKSTEP_NEXT_FRAMES = 0x009031c4u, /* next start frames per batch */
    LOCKSTEP_RESET = 0x00070460u,       /* online_lockstep_reset */
    LOCKSTEP_REQUEST_STOP = 0x00070730u, /* online_lockstep_request_stop */
    FIGHTER_BASE = 0x0030d9a0u,         /* g_fighters[2], stride 0x58, char_id at +1 */
    FIGHTER_STRIDE = 0x58u,
    BLINK_PERIOD_TABLE = 0x002ce30cu,   /* int16_t[char_id] blink trigger modulus */
    BLINK_INIT_TIMER = 0x002cdd50u,     /* uint32_t initial blink timer */
    BLINK_EXPR = 0x00336f1cu,           /* uint16_t[2] facial expression index */
    BLINK_TIMERS = 0x00347ebcu,         /* uint32_t[2] cosmetic blink timers */
    BLINK_ACTIVE = 0x00348bccu,         /* uint8_t[2] cosmetic blink active flags */
    BLINK_STATE = 0x00348d0cu,          /* uint8_t[2] cosmetic blink substate */
};

extern void sub_00033800(void); /* battle_state_update (cdecl, ret) */
extern void sub_0003F1F0(void); /* fighter_blink_update (cdecl, 1 arg, ret) */
extern void sub_00075FF0(void); /* online_lockstep_frame (cdecl, ret) */
extern void sub_00070730(void); /* online_lockstep_request_stop (cdecl, ret) */

/* Audited pure-draw passes in Doa1.xbe skipped on hidden rollback rerun frames
   (recomp_live_skip_hidden_draw). Each hook preserves any guest reset/flag side
   effect the caller or next frame expects.
   Note: 0x00065000 (submit_3d_model) and 0x00068200 (flush_3d_queues) are NOT
   skipped because sub_00067B30 leaves the last submitted object's matrix in
   0x00902800, which fiber slot 11 (sub_0001AFA0 at 0x0001B4FC) copies into
   0x0030AA70 -> 0x00302E20 -> 0x00303570; 0x00068C30 and 0x000361F0 are NOT
   skipped so D3D8 state cache and render state stay aligned with visible frames.
   Host GPU draw calls on hidden frames are still suppressed by
   recomp_d3d8_set_gpu_work_suppressed(true). */
extern void sub_000A06D0(void); /* draw_2d_hud_list (cdecl, ret) */
extern void sub_0009FA90(void); /* reset_2d_hud_list (cdecl, ret) */
extern void sub_00036240(void); /* draw_screen_fade (cdecl, ret) */

void recomp_live_stop_lockstep(void)
{
    const uint32_t delay = *recomp_memory_u32(LOCKSTEP_NEXT_DELAY);
    const uint32_t frames = *recomp_memory_u32(LOCKSTEP_NEXT_FRAMES);
    kernel_call_guest(LOCKSTEP_RESET, NULL, 0u);
    *recomp_memory_u32(LOCKSTEP_NEXT_DELAY) = delay;
    *recomp_memory_u32(LOCKSTEP_NEXT_FRAMES) = frames;
}

void recomp_live_send_lockstep_stop(void)
{
    kernel_call_guest(LOCKSTEP_REQUEST_STOP, NULL, 0u);
}

void recomp_live_reset_lockstep_batch(void)
{
    *recomp_memory_u32(LOCKSTEP_BATCH) = 0u;
}

RecompLiveSeedInputs recomp_live_seed_inputs(void)
{
    RecompLiveSeedInputs in;
    in.key0 = 0u;
    in.key1 = 0u;
    in.token = *recomp_memory_u32(LOCKSTEP_TOKEN);
    in.batch = *recomp_memory_u32(LOCKSTEP_BATCH);
    in.match_seq = *recomp_memory_u32(LOCKSTEP_TOKEN + 4u);
    in.setup = 0u;
    return in;
}

static void live_lockstep_frame(void)
{
    if (!recomp_live_rollback_active()) {
        sub_00075FF0();
        return;
    }
    const uint32_t local_port = recomp_game_active_pad();
    const uint32_t remote_port = local_port == 0u ? 1u : 0u;
    memcpy(recomp_memory(PAD_STATE + LOCAL_PAD_SLOT * PAD_BYTES, PAD_BYTES),
        recomp_memory(PAD_STATE + local_port * PAD_BYTES, PAD_BYTES), PAD_BYTES);
    memcpy(recomp_memory(PAD_STATE + REMOTE_PAD_SLOT * PAD_BYTES, PAD_BYTES),
        recomp_memory(PAD_STATE + remote_port * PAD_BYTES, PAD_BYTES), PAD_BYTES);
    *recomp_memory_u32(LOCKSTEP_STALLED) = 0u;
    ++*recomp_memory_u32(LOCKSTEP_BATCH);
    kernel_return_caller_cleanup(0u);
}

static void live_battle_state_update(void)
{
    const bool entering_setup =
        *recomp_memory(GAME_MODE, 1u) == 1u && *recomp_memory_u32(BATTLE_STATE) == 5u;
    sub_00033800();
    if (!entering_setup) return;
    if (*recomp_memory(GAME_MODE, 1u) != 1u || *recomp_memory_u32(BATTLE_STATE) != 0u) return;
    if (!recomp_game_in_fight()) return;
    /* The setup also ends when the rival is lost (bit 0) while it waits for the
       lockstep: there is no one to roll back with, as in live_fight.c. */
    if ((*recomp_memory_u32(LOCKSTEP_FLAGS) & 0x80000001u) != 0u) return;
    uint32_t local = 0u, opponent = 0u;
    if (recomp_game_live_fight_pair(&local, &opponent)) {
        recomp_live_round_started(opponent);
    } else {
        fprintf(stderr, "recomp live: DOA1U session names no lockstep fighter pair; "
            "the game keeps its own lockstep\n");
    }
}

static void live_request_stop(void)
{
    if (!recomp_live_rollback_active()) {
        sub_00070730();
        return;
    }
    recomp_live_request_stop();
    kernel_return_caller_cleanup(0u);
}

static void live_lockstep_set_delay(void)
{
    uint32_t frames, delay;
    recomp_live_lockstep_shape((int32_t)kernel_arg(1u), &frames, &delay);
    *recomp_memory_u32(LOCKSTEP_NEXT_DELAY) = delay;
    *recomp_memory_u32(LOCKSTEP_NEXT_FRAMES) = frames;
    kernel_return_caller_cleanup(delay);
}

static void live_lockstep_set_batch_frames(void)
{
    kernel_return_caller_cleanup(*recomp_memory_u32(LOCKSTEP_NEXT_FRAMES));
}

/* sub_0003F1F0 triggers cosmetic eye blinks using XNetRandom when g_game_mode
   == 1, which feeds 0x336f1c and every frame of the 68 KiB KO replay ring
   buffer (0x337198[2][0xd2]+0x2b). During rollback, drive the same blink
   trigger deterministically from the rollback frame and fighter side without
   touching the gameplay PRNG so both peers and KO replays stay identical. */
static void live_fighter_blink(void)
{
    if (!recomp_live_rollback_active()) {
        sub_0003F1F0();
        return;
    }
    const uint32_t side = kernel_arg(1u);
    if (side < 2u) {
        const uint8_t char_id = *recomp_memory(FIGHTER_BASE + side * FIGHTER_STRIDE + 1u, 1u);
        if (char_id == 1u || char_id == 5u || char_id == 10u || char_id == 12u) {
            int16_t raw_period = 0;
            memcpy(&raw_period, recomp_memory(BLINK_PERIOD_TABLE + (uint32_t)char_id * 2u, 2u), 2u);
            const uint32_t period = (uint32_t)(int32_t)raw_period;
            uint32_t h = recomp_live_rollback_frame() ^ (side * 0x9e3779b9u) ^ 0x85ebca6bu;
            h = (h ^ (h >> 16)) * 0x85ebca6bu;
            h = (h ^ (h >> 13)) * 0xc2b2ae35u;
            h ^= h >> 16;
            uint16_t expr = 0u;
            memcpy(&expr, recomp_memory(BLINK_EXPR + side * 2u, 2u), 2u);
            if (period != 0u && (h % period) == 0u &&
                *recomp_memory(BLINK_ACTIVE + side, 1u) == 0u && expr == 0u) {
                *recomp_memory(BLINK_ACTIVE + side, 1u) = 1u;
                *recomp_memory_u32(BLINK_TIMERS + side * 4u) = *recomp_memory_u32(BLINK_INIT_TIMER);
                *recomp_memory(BLINK_STATE + side, 1u) = 0u;
            }
        }
    }
    kernel_return_caller_cleanup(0u);
}

static void skip_000A06D0(void)
{
    if (!recomp_live_skip_hidden_draw()) {
        sub_000A06D0();
        return;
    }
    /* Preserve 2D display-list reset so the next visible frame starts clean. */
    sub_0009FA90();
}

static void skip_00036240(void)
{
    if (!recomp_live_skip_hidden_draw()) {
        sub_00036240();
        return;
    }
    if (*recomp_memory_u32(0x0033480cu) != 0u) *recomp_memory_u32(0x00334804u) = 0u;
    recomp_runtime.registers.esp += 4u;
}

RecompFunction recomp_live_fight_lookup(uint32_t guest_address)
{
    if (recomp_netplay_session_live()) {
        switch (guest_address) {
        case 0x00075ff0u: return live_lockstep_frame;
        case 0x00033800u: return live_battle_state_update;
        case 0x0003f1f0u: return live_fighter_blink;
        case 0x00070730u: return live_request_stop;
        case 0x00070830u: return live_lockstep_set_delay;
        case 0x00070860u: return live_lockstep_set_batch_frames;
        default: break;
        }
    }
    if (!recomp_synctest_enabled() && !recomp_netplay_session_enabled()) return NULL;
    switch (guest_address) {
    case 0x000a06d0u: return skip_000A06D0;
    case 0x00036240u: return skip_00036240;
    default: return NULL;
    }
}
