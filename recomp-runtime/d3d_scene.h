// SPDX-License-Identifier: GPL-3.0-or-later
/* Scene helpers shared by dynamic shadows, SSGI/RTGI and motion vectors: what
   counts as a depth-written scene draw, the table fog they fade with and the
   projection that reconstructs view space. */
#ifndef DOA2U_RECOMP_D3D_SCENE_H
#define DOA2U_RECOMP_D3D_SCENE_H

#include "d3d_presenter_common.h"

#include <cmath>
#include <cstdint>

/* Table fog captured from the scene's fixed-function draws so shadows and SSGI fade
   with atmospheric fog instead of darkening fogged bright surfaces (issue #433).
   This is an intentional per-frame heuristic: reset on main-target clear and
   present, and updated only by fogged prelit draws (`fog_mode != 0`) so an
   unfogged skybox or prop draw in the same opaque pass does not wipe out the
   stage's atmospheric fog attenuation. */
struct RecompSceneFog {
    uint32_t mode = 0u;
    float start = 0.0f;
    float end = 0.0f;
    float density = 0.0f;
    float depth[2]{1.0f, 0.0f};
};

/* False when the projection cannot reconstruct view space: a matrix that
   mixes eye x/y into w, or zeros from a draw whose state was never captured. */
inline bool recomp_scene_projection(const float projection[16])
{
    const float p00 = projection[0], p11 = projection[5];
    const float p22 = projection[10], p32 = projection[14];
    if (!(p00 > 0.0f) || !(p11 > 0.0f) || !(p22 >= 1.0f) || !(p32 < 0.0f)) return false;
    if (!std::isfinite(p00) || !std::isfinite(p11) || !std::isfinite(p22) || !std::isfinite(p32)) return false;
    // clip.w must be the eye depth: the fourth column is (0, 0, 1, 0).
    return std::fabs(projection[3]) <= 1.0e-4f && std::fabs(projection[7]) <= 1.0e-4f &&
        std::fabs(projection[11] - 1.0f) <= 1.0e-4f && std::fabs(projection[15]) <= 1.0e-4f;
}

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
