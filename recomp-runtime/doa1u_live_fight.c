/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "live_fight.h"

#include "live_session.h"
#include "runtime.h"
#include "synctest.h"

/* Audited pure-draw passes in Doa1.xbe skipped on hidden rollback / SyncTest
   rerun frames (recomp_live_skip_hidden_draw). Each hook preserves any guest
   reset/flag side effect the caller or next frame expects.
   Note: 0x00068200 (flush_3d_queues) is NOT skipped because sub_00067B30
   leaves the last object's matrix in 0x00902800, which fiber slot 11
   (sub_0001AFA0 at 0x0001B4FC) reads into 0x0030AA70 -> 0x00302E20 -> 0x00303570;
   0x00068C30 and 0x000361F0 are NOT skipped so D3D8 state cache and render
   state stay aligned with the visible frame. */

extern void sub_00065000(void); /* submit_3d_model (__thiscall, ret) */
extern void sub_000A06D0(void); /* draw_2d_hud_list (cdecl, ret) */
extern void sub_0009FA90(void); /* reset_2d_hud_list (cdecl, ret) */
extern void sub_00036240(void); /* draw_screen_fade (cdecl, ret) */

static void skip_00065000(void)
{
    if (!recomp_live_skip_hidden_draw()) {
        sub_00065000();
        return;
    }
    recomp_runtime.registers.esp += 4u;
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
    if (!recomp_synctest_enabled() && !recomp_netplay_session_enabled()) return NULL;
    switch (guest_address) {
    case 0x00065000u: return skip_00065000;
    case 0x000a06d0u: return skip_000A06D0;
    case 0x00036240u: return skip_00036240;
    default: return NULL;
    }
}
