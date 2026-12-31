/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_CHRISTIE_UNLOCKS_H
#define DOA2U_RECOMP_CHRISTIE_UNLOCKS_H

#include "runtime.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Earn Added Costumes for Christie; otherwise all of hers are open and clears
   earn nothing. The profile has no costume count for her, so a file per profile
   holds it: two DOA3 outfits to start, then one outfit for each single Time
   Attack clear, a DOA3 one and an added one in turn as costume_unlocks.c does
   for the others. A recolor opens with its outfit once she has added or replaced
   costumes; without any, each color is its own line. */

/* Forgets the loaded profile and answers for her added lines; each boot. */
void christie_unlocks_init(void);
/* Online every costume is open, as both machines need the same list. */
void recomp_christie_unlocks_set_online(bool online);
/* How many of her DOA3 costumes are open, of the given total. */
unsigned christie_unlocks_stock_open(unsigned total);
/* Counts one single Time Attack clear and queues the results screen's notice. */
void christie_unlocks_clear(void);
/* 0xdbe10 names her in that notice. */
RecompFunction christie_lookup_unlocks(uint32_t guest_address);

/* christie_records.c: the active profile's name, false without one. */
bool christie_active_profile(uint8_t out[30]);
uint64_t christie_profile_hash(const uint8_t key[30]);

#ifdef __cplusplus
}
#endif

#endif
