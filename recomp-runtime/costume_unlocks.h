/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_COSTUME_UNLOCKS_H
#define DOA2U_RECOMP_COSTUME_UNLOCKS_H

#include "runtime.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The launchers' Earn Added Costumes, with Unlocks: Earn: each Story or single
   Time Attack clear opens one costume, a stock one and an added one
   (extra_costumes.c) in turn. When a fighter has all of one kind, the other
   continues. The profile holds the stock count; the added count is kept here,
   in a file per profile. Otherwise every added line is open and the game's own
   awards run. */

/* Forgets the loaded profile; call at each boot. */
void recomp_costume_unlocks_reset(void);
/* True offline while Unlocks is Earn and Earn Added Costumes is on. */
void recomp_costume_unlocks_set_earn(bool earn);
bool recomp_costume_unlocks_earn(void);
/* How many of a fighter's added lines are open, of the given total. Offline. */
unsigned recomp_costume_unlocks_added_open(unsigned character, unsigned total);
/* Christie has no profile count, so her own code says how many of her added
   lines are open while earned. Without a hook all are. */
typedef unsigned (*RecompChristieAddedOpen)(unsigned total);
void recomp_costume_unlocks_set_christie_hook(RecompChristieAddedOpen hook);
/* profile_award_costume_unlocks (0xdc640), cdecl (cleared). base runs for all
   but a Story or single Time Attack cleared while costumes are earned. */
void recomp_costume_unlocks_award(RecompFunction base);

#ifdef __cplusplus
}
#endif

#endif
