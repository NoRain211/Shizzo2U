/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_EXTRA_COSTUMES_H
#define DOA2U_RECOMP_EXTRA_COSTUMES_H

#include "runtime.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Offline, each complete costumes/CC/NN.xpr + .cat pair adds one group
   after character CC's unlocked groups. Both numbers are decimal. */
void recomp_extra_costumes_install(void);
void recomp_extra_costumes_set_online(bool online);
/* Remember Picks stores stock groups as before and additions by stable ID.
   IDs 80..127 stay below the game's signed byte boundary. */
enum { RECOMP_EXTRA_COSTUME_FIRST = 80u, RECOMP_EXTRA_COSTUME_SLOTS = 48u };
uint8_t recomp_extra_costume_group(unsigned character, unsigned id, unsigned unlocked);
bool recomp_extra_costumes_try_start_read(void);
RecompFunction recomp_extra_costumes_lookup_manual(uint32_t address);

#ifdef __cplusplus
}
#endif

#endif
