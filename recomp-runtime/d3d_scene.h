// SPDX-License-Identifier: GPL-3.0-or-later
/* What counts as a depth-written scene draw, for the presenters' passes over
   the scene's depth. */
#ifndef DOA2U_RECOMP_D3D_SCENE_H
#define DOA2U_RECOMP_D3D_SCENE_H

#include "d3d_presenter_common.h"

/* A draw that writes the scene's depth into the main target is part of the
   scene. Everything else that follows one, before the frame ends, is a layer
   the game drew on top: the passes run before it so the HUD, menus, fonts and
   full-screen effects keep their pixels. */
inline bool recompD3dSceneDraw(
    const RecompD3dPresenterDrawCommand &draw, const RecompD3dVertexLayout &layout)
{
    return !draw.target.offscreen && !draw.target.no_depth && !draw.target.custom_depth &&
        !layout.pretransformed &&
        (draw.has_transform || draw.program_count != 0u) &&
        draw.depth.depth_test_enable && draw.depth.depth_write_enable;
}

#endif
