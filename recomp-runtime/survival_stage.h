/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_SURVIVAL_STAGE_H
#define DOA2U_SURVIVAL_STAGE_H

#include "runtime.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Enables Stage Select and Survival item support across all stages in offline
   Single and Tag Survival (mode 6), keeping Stage 2's item pack in a dedicated
   4 MiB host buffer so two-tier stages retain both retail stage slots. */
RecompFunction recomp_survival_stage_lookup_manual(uint32_t address);

/* Called from tag_stage.c after stage_area_shift_fighters (0x102dc0) shifts
   fighters to another tier so Survival items on the previous tier are cleared
   and the next-frame item spawn origin follows the shifted opponent. */
void recomp_survival_stage_on_tier_shift(void);

/* Resets host-side Stage 2 resident state (for tests and fresh boots). */
void recomp_survival_stage_reset(void);

#ifdef __cplusplus
}
#endif

#endif
