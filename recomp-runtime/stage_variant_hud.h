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

/* Formats the Character Select Random shortcut hint pill. Returns false
   (clearing *out) when hidden or when no unshadowed key/button label exists. */
bool recomp_select_random_hud_format(
    bool allowed,
    RecompInputPromptMode mode,
    const char *kb_key,
    RecompOverlayRandomHint *out);

/* Publishes or clears the Character Select Random shortcut hint pill.
   Wired into Character Select's hint hook once both stacks merge. */
void recomp_stage_variant_hud_on_random_hint(bool visible);

/* Registers or removes the stage_select variant hook, clearing any stale cues. */
void recomp_stage_variant_hud_install(bool enabled);

/* Called once per presented frame (runner.cpp onSwap) to clear cues cleanly
   once Stage Select / Character Select stop polling input. */
void recomp_stage_variant_hud_on_frame(void);

#ifdef __cplusplus
}
#endif

#endif
