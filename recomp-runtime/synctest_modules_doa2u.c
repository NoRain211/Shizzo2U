/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "synctest.h"

#include "big_xpr.h"
#include "combo_hud.h"
#include "costume_inject.h"
#include "hit_voice.h"
#include "hold_feedback.h"
#include "multi_cloth.h"

static void costume_cache_save(void *state) { (void)state; }

/* Every rewind reuses swap_counter values that costume_inject's per-present
   caches may already hold: SyncTest replays the same frame, and an online
   rewind that stops early can draw a visible frame on an abandoned frame's
   counter. Clear them so the suit is posed and drawn again. */
static void costume_cache_restore(const void *state)
{
    (void)state;
    recomp_costume_inject_reset_present_cache();
}

void recomp_synctest_install_default_modules(void)
{
    const RecompSyncTestModule modules[] = {
        {"costume_cache", 0u, costume_cache_save, costume_cache_restore, NULL, NULL, true},
        /* The overlays' trackers: host state that follows the fight, rewound with it
           so a rollback's frames run again count once. Each player's own choice. */
        {"frame_data", recomp_combo_hud_frame_state_size(),
            recomp_combo_hud_frame_state_save, recomp_combo_hud_frame_state_restore, NULL, NULL, true},
        {"combo_hud", recomp_combo_hud_state_size(),
            recomp_combo_hud_state_save, recomp_combo_hud_state_restore, NULL, NULL, true},
        {"hit_voice", recomp_hit_voice_state_size(),
            recomp_hit_voice_state_save, recomp_hit_voice_state_restore, NULL, NULL, true},
        {"hold_feedback", recomp_hold_feedback_state_size(),
            recomp_hold_feedback_state_save, recomp_hold_feedback_state_restore, NULL, NULL, true},
        /* Only the table of blocks; the blocks themselves rewind with guest RAM. */
        {"big_xpr", recomp_big_xpr_state_size(),
            recomp_big_xpr_state_save, recomp_big_xpr_state_restore},
        /* Host-side Verlet/PBD cloth buffers for DOA4 multi-cloth add-on costumes. */
        {"multi_cloth", recomp_multi_cloth_state_size(),
            recomp_multi_cloth_state_save, recomp_multi_cloth_state_restore,
            recomp_multi_cloth_state_equal, recomp_multi_cloth_state_restorable, false,
            recomp_multi_cloth_state_release},
    };
    recomp_guest_ram_set_end(recomp_big_xpr_ram_end);
    recomp_synctest_install_core_modules(modules, sizeof modules / sizeof *modules);
}
