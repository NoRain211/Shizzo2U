/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_CUSTOM_STAGE_SCREEN_H
#define DOA2U_RECOMP_CUSTOM_STAGE_SCREEN_H

#include "custom_stage_bundle.h"

#include <stdint.h>

/* A custom stage's passes over whole images, through the game's own floor mirror
   and bloom (docs/stages.md, section 4.1). */

/* At a slot load, and before what it held goes: the glow's two pixel shaders. */
void custom_stage_screen_load(const CustomStage *s, uint32_t slot);
void custom_stage_screen_unload(uint32_t slot);
/* Before a stage update's models: draws the mirror image a wet road shows, and
   asks for custom_stage_glow once the frame's scene is drawn. */
void custom_stage_screen_update(const CustomStage *s, uint32_t slot, uint32_t model_table, uint32_t model_count);
/* The frame hook (0x25ef80, void): adds the light that spills from bright pixels. */
void custom_stage_glow(const CustomStage *s, uint32_t slot);

/* ---- Pure part, for tests -------------------------------------------------- */

enum { CUSTOM_GLOW_TAPS = 12 };
/* Weights and offsets of a blur whose deviation is sigma texels; they add up to 1. */
void custom_glow_taps(float sigma, float weights[CUSTOM_GLOW_TAPS], float offsets[CUSTOM_GLOW_TAPS]);

#endif
