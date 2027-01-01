/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "live_fight.h"

#include "d3d_presenter.h"
#include "live_session.h"

/* fighter_stencil_shadow_draw_hook (0x632e0, cdecl RET): consumes the pending
   flag at 0x854de0 and skips the stencil shadow passes. */
extern void sub_000632E0(void);
void recomp_fighter_ground_shadow(void)
{
    const bool hidden = recomp_netplay_session_enabled() && recomp_live_skip_hidden_draw();
    if (!hidden && !recomp_d3d_presenter_shadow_active()) {
        sub_000632E0();
        return;
    }
    *recomp_memory(0x00854de0u, 1u) = 0u;
    recomp_runtime.registers.esp += 4u;
}
