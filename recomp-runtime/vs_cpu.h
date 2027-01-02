/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_VS_CPU_H
#define DOA2U_RECOMP_VS_CPU_H

#include "runtime.h"

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Offline Versus CPU difficulty choice (RECOMP_PC_VERSUS_CPU):
   0 follows the game's Options difficulty (Story bout 5: levels 1, 5, 6, 7);
   1..8 select explicit CPU levels 1..8 (internal AI levels 0..7). */
enum {
    RECOMP_VS_CPU_LEVEL_OPTIONS = 0u,
    RECOMP_VS_CPU_LEVEL_CHOICES = 9u,
};

/* Versus against the CPU with one controller (issue #116; vs_cpu.c). */
RecompFunction recomp_vs_cpu_lookup_manual(uint32_t guest_address);
/* One-controller Versus is on: Character Select is Sparring's, the fight Versus's,
   so Sparring-only hooks leave the match alone. */
bool recomp_vs_cpu_active(void);
void recomp_vs_cpu_set_level(unsigned choice);
void recomp_vs_cpu_set_online(bool online);

#ifdef __cplusplus
}
#endif

#endif
