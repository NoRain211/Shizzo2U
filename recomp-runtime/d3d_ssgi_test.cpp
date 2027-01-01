// SPDX-License-Identifier: GPL-3.0-or-later
#include "d3d_ssgi.h"

#include <cmath>
#include <cstdio>
#include <limits>

int main()
{
    const float persp[16] = {
        1.25f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.8f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.001f, 1.0f,
        0.0f, 0.0f, -0.1f, 0.0f
    };
    RecompSceneFog fog{};
    fog.mode = 1u;
    fog.start = 5.0f;
    fog.end = 55.0f;
    fog.depth[0] = 1.0f;
    fog.depth[1] = 0.0f;

    uint32_t ww = 0u, wh = 0u;
    recomp_ssgi_target_size(3840u, 2160u, ww, wh);
    if (ww != 960u || wh != 540u) return 1;

    const RecompSsgiConstants c = recomp_ssgi_constants(persp, 3840u, 2160u, ww, wh, fog);
    if (std::fabs(c.proj[0] - 0.8f) > 1e-5f) return 2;
    if (std::fabs(c.depth_map[0] - 4.0f) > 1e-5f || std::fabs(c.depth_map[1] - 4.0f) > 1e-5f) return 3;
    if (std::fabs(c.fog[0] - 1.0f) > 1e-5f || std::fabs(c.fog[2] - 0.02f) > 1e-5f) return 4;

    if (c.view[0] != 0.0f || c.view[3] != 1.0f || c.fog_depth[1] != 0.0f || c.fog_depth[2] != 1.0f) return 11;
    // A half-height viewport on the near half of the depth range: z 5 comes back from its stored depth.
    const float viewport[6] = {0.0f, 540.0f, 3840.0f, 1080.0f, 0.0f, 0.5f};
    const RecompSsgiConstants v = recomp_ssgi_constants(persp, 3840u, 2160u, ww, wh, fog, viewport);
    const float stored = 0.5f * (persp[10] + persp[14] / 5.0f);
    const float z = 1.0f / (((stored - v.fog_depth[1]) * v.fog_depth[2] - v.proj[2]) * v.proj[3]);
    if (std::fabs(z - 5.0f) > 0.01f || v.view[1] != 0.25f || v.view[3] != 2.0f) return 12;

    RecompSsgiHistory history;
    auto reuse = c;
    if (history.reproject(persp, reuse)) return 6;
    history.traced(persp, c, true);
    history.reset(true, true);
    history.reset(false, false); // ordinary start-of-frame clear
    if (!history.reproject(persp, reuse) || reuse.blur_step[2] != 1.0f) return 7;
    auto moved = v;  // another viewport
    if (history.reproject(persp, moved)) return 15;
    float cut[16];
    std::memcpy(cut, persp, sizeof cut);
    cut[12] = 20.0f;
    if (history.reproject(cut, reuse)) return 8;
    // Swinging to the far side of the point five metres ahead is a cut too: view (x, y, z) -> (-x, y, 10 - z).
    const Float4x4 swing = {{{-1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, -1, 0}, {0, 0, 10, 1}}};
    Float4x4 across;
    std::memcpy(across.m, persp, sizeof across.m);
    across = swing * across;
    if (history.reproject(&across.m[0][0], reuse)) return 13;
    history.reset(false, true); // second main scene
    if (history.reproject(persp, reuse)) return 9;
    history.traced(persp, c, true);
    history.reset(true, true);
    history.reset(true, false); // menu
    if (history.reproject(persp, reuse)) return 10;

    RecompSceneFog exp_fog{};
    exp_fog.mode = 2u;
    exp_fog.density = 0.05f;
    exp_fog.depth[0] = 2.0f;
    exp_fog.depth[1] = 3.0f;
    const RecompSsgiConstants e = recomp_ssgi_constants(persp, 3840u, 2160u, ww, wh, exp_fog);
    if (e.fog[0] != 2.0f || std::fabs(e.fog[1] - 0.05f) > 1e-6f || e.fog[2] != 0.0f ||
        e.fog[3] != 2.0f || e.fog_depth[0] != 3.0f) return 5;

    // A non-finite density is rejected and leaves fog off.
    exp_fog.density = std::numeric_limits<float>::quiet_NaN();
    const RecompSsgiConstants n = recomp_ssgi_constants(persp, 3840u, 2160u, ww, wh, exp_fog);
    if (n.fog[0] != 0.0f || n.fog[1] != 0.0f || n.fog[3] != 0.0f || n.fog_depth[0] != 0.0f) return 14;

    std::puts("PASS ssgi: 4K quarter-res sizing, projection constants, depth map scale and fog packing");
    return 0;
}
