/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_VS_CPU_H
#define DOA2U_RECOMP_VS_CPU_H

#include "runtime.h"

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Versus against the CPU with one controller (issue #116; vs_cpu.c). */
RecompFunction recomp_vs_cpu_lookup_manual(uint32_t guest_address);
/* True while Versus is running Sparring's character select as Versus against
   the CPU, so Sparring-only hooks leave the match alone. */
bool recomp_vs_cpu_active(void);

/* One-controller Versus is on: Character Select is Sparring's, the fight Versus's. */
bool recomp_vs_cpu_active(void);

#ifdef __cplusplus
}
#endif

#endif
