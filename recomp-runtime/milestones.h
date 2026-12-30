/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_MILESTONES_H
#define DOA2U_RECOMP_MILESTONES_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* How far a run has come, for tools/run_acceptance.py. Each milestone prints
   one stderr line:

     [milestone] fight_start count=1 swap=2411 mode=Story

   menu            the frontend (main menu, character select) is up
   fight_start     a round the player fights in is live
   round_end       that round ended by KO or time
   match_end       the match was left after a round ended
   synctest_fight  a SyncTest frame matched during a live round

   Everything is read through game_state.c; nothing writes guest RAM. */

/* Swaps a phase must hold before it counts. Longer than a rollback window or a
   SyncTest replay, so a rewound frame never counts as a new round. */
enum { RECOMP_MILESTONE_HOLD = 20u };

/* "name" or "name:count": reaching that milestone the count-th time ends the
   run. False for an unknown name or a bad count. */
bool recomp_milestones_stop_on(const char *spec);
/* Call once a Swap. The milestone to stop on once it is reached, else NULL. */
const char *recomp_milestones_frame(uint32_t swap);
/* Call for each SyncTest frame that matched; same result. */
const char *recomp_milestones_synctest_match(uint32_t swap);
/* Back to the start of a boot, with no stop milestone. */
void recomp_milestones_reset(void);

#ifdef __cplusplus
}
#endif

#endif
