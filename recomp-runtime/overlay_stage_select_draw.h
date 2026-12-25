/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_OVERLAY_STAGE_SELECT_DRAW_H
#define DOA2U_RECOMP_OVERLAY_STAGE_SELECT_DRAW_H

#include "overlay_hud_draw.h"
#include "overlay_imgui_panel.h"
#include "overlay_stage_select.h"

#include "imgui.h"

/* Draws the Stage Select layout state.style names, Wide Hero or the
   Shattered Glass Voronoi crystal UI, over the game's
   live 3D rotating stage camera. `atlas_tex` may be 0 when running headless
   (unit tests or missing disc); shards then draw as tinted translucent crystal
   facets without textures. */
void recomp_overlay_stage_select_draw(ImDrawList *dl, const RecompOverlayImgui &ui,
    const RecompOverlayStageSelect &state, const RecompOverlayHudLayout &layout,
    ImTextureID atlas_tex, float dt_sec);

#endif
