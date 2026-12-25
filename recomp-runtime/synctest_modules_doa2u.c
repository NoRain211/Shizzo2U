/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "synctest.h"

#include "big_xpr.h"
#include "combo_hud.h"
#include "costume_inject.h"
#include "hit_voice.h"
#include "hold_feedback.h"
#include "multi_cloth.h"

static void costume_cache_save(void *state) { (void)state; }

/* SyncTest replays frames on the same swap_counter; clear costume_inject's
   per-present pass cache so the suit draws again and does not alter flare
   visibility counts. Online rollback never enables SyncTest. */
static void costume_cache_restore(const void *state)
{
    (void)state;
    if (recomp_synctest_enabled()) recomp_costume_inject_reset_present_cache();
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
        /* Frames share immutable payloads until the last reference is dropped. */
        {"big_xpr", recomp_big_xpr_state_size(),
            recomp_big_xpr_state_save, recomp_big_xpr_state_restore, recomp_big_xpr_state_equal,
            recomp_big_xpr_state_restorable, false, recomp_big_xpr_state_release},
        /* Host-side Verlet/PBD cloth buffers for DOA4 multi-cloth add-on costumes. */
        {"multi_cloth", recomp_multi_cloth_state_size(),
            recomp_multi_cloth_state_save, recomp_multi_cloth_state_restore,
            recomp_multi_cloth_state_equal, recomp_multi_cloth_state_restorable, false,
            recomp_multi_cloth_state_release},
    };
    recomp_synctest_install_core_modules(modules, sizeof modules / sizeof *modules);
}
