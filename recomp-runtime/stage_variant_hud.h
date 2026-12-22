/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_STAGE_VARIANT_HUD_H
#define DOA2U_RECOMP_STAGE_VARIANT_HUD_H

#include "input_host_win32.h"
#include "overlay_hud.h"
#include "stage_select.h"

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Active prompt device and live unshadowed keyboard Up/Down labels for
   formatting the Stage Select variant discoverability cue. */
typedef struct RecompStageVariantInputPrompt {
    RecompInputPromptMode mode;
    const char *kb_up;
    const char *kb_down;
} RecompStageVariantInputPrompt;

/* Maps a Stage Select variant state and input prompt into a presenter HUD
   snapshot. Returns false (clearing *out) when state has no supported variant. */
bool recomp_stage_variant_hud_format(
    const RecompStageVariantState *state,
    const RecompStageVariantInputPrompt *prompt,
    RecompOverlayStageVariant *out);

/* Registers or removes the stage_select variant hook and clears any stale cue. */
void recomp_stage_variant_hud_install(bool enabled);

/* Called once per presented frame (runner.cpp onSwap) to clear the cue cleanly
   once Stage Select stops polling confirm input. */
void recomp_stage_variant_hud_on_frame(void);

#ifdef __cplusplus
}
#endif

#endif
