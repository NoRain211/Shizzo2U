// SPDX-License-Identifier: GPL-3.0-or-later
/* Shared CPU coverage-probe rasterizer for both presenter backends
   (d3d_presenter_d3d11.cpp and d3d_presenter_sdl_gpu.cpp). Avoids synchronous
   GPU occlusion-query readback stalls by transforming, clipping to
   0 <= z <= w, culling, and testing pixel centers (or D3D11 standard MSAA
   sample positions) inside the viewport, scissor, and target rectangle. */
#ifndef DOA2U_RECOMP_D3D_COVERAGE_H
#define DOA2U_RECOMP_D3D_COVERAGE_H

#include "d3d_draw_shader.h"
#include "d3d_presenter_common.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstring>

inline bool recompD3dTriangleCovers(
    const float (&clip)[3][4],
    RecompD3dCullMode cull,
    const float (&rect)[4],
    const float (&test)[4],
    uint32_t samples)
{
    // Clip against z >= 0, z <= w, and (only if any vertex has w <= 0) w >= scaled eps.
    struct ClipVertex { float v[4]; };
    ClipVertex buf[2][16];
    unsigned cur = 0u, count = 3u;
    float max_pos_w = 0.0f;
    bool all_pos_w = true;
    for (unsigned i = 0u; i < 3u; ++i) {
        std::memcpy(buf[0][i].v, clip[i], sizeof clip[i]);
        if (clip[i][3] > 0.0f) max_pos_w = (std::max)(max_pos_w, clip[i][3]);
        else all_pos_w = false;
    }
    if (max_pos_w <= 0.0f) return false;
    const float w_eps = (std::max)(max_pos_w * 1e-6f, 1e-30f);
    const unsigned plane_count = all_pos_w ? 2u : 3u;
    for (unsigned plane = 0u; plane < plane_count && count != 0u; ++plane) {
        const auto distance = [plane, w_eps](const ClipVertex &c) {
            return plane == 0u ? c.v[2] : plane == 1u ? c.v[3] - c.v[2] : c.v[3] - w_eps;
        };
        const unsigned next = cur ^ 1u;
        unsigned kept = 0u;
        for (unsigned i = 0u; i < count; ++i) {
            const ClipVertex &a = buf[cur][i], &b = buf[cur][(i + 1u) % count];
            const float da = distance(a), db = distance(b);
            if (da >= 0.0f && kept < 16u) buf[next][kept++] = a;
            if ((da >= 0.0f) != (db >= 0.0f) && kept < 16u) {
                const float t = da / (da - db);
                ClipVertex c;
                for (unsigned k = 0u; k < 4u; ++k) c.v[k] = a.v[k] + (b.v[k] - a.v[k]) * t;
                buf[next][kept++] = c;
            }
        }
        cur = next;
        count = kept;
    }
    if (count < 3u) return false;
    /* Window space with y down: x' = left + (x/w + 1) * width/2, y' = top + (1 - y/w) * height/2.
       Rasterizers snap vertices to 1/256 pixel (8 subpixel bits), which can
       give a collinear triangle area, so the probe snaps too. */
    const auto snap = [](double value) { return std::nearbyint(value * 256.0) / 256.0; };
    double screen[16][2];
    for (unsigned i = 0u; i < count; ++i) {
        const float *v = buf[cur][i].v;
        if (!(v[3] > 0.0f)) return false;
        const double inv_w = 1.0 / static_cast<double>(v[3]);
        screen[i][0] = snap(rect[0] + (static_cast<double>(v[0]) * inv_w + 1.0) * 0.5 * (rect[2] - rect[0]));
        screen[i][1] = snap(rect[1] + (1.0 - static_cast<double>(v[1]) * inv_w) * 0.5 * (rect[3] - rect[1]));
        if (!std::isfinite(screen[i][0]) || !std::isfinite(screen[i][1])) return false;
    }
    double area = 0.0;
    for (unsigned i = 1u; i + 1u < count; ++i) {
        const double ax = screen[i][0] - screen[0][0];
        const double ay = screen[i][1] - screen[0][1];
        const double bx = screen[i + 1u][0] - screen[0][0];
        const double by = screen[i + 1u][1] - screen[0][1];
        area += ax * by - ay * bx;
    }
    if (!std::isfinite(area) || area == 0.0) return false;
    /* With y down, a positive area is clockwise on screen. D3D11 culls
       clockwise triangles for CULL_CLOCKWISE (FrontCounterClockwise) and
       counterclockwise ones otherwise. */
    if (cull == RECOMP_D3D_CULL_CLOCKWISE && area > 0.0) return false;
    if (cull == RECOMP_D3D_CULL_COUNTER_CLOCKWISE && area < 0.0) return false;
    double min_x = test[2], min_y = test[3], max_x = test[0], max_y = test[1];
    for (unsigned i = 0u; i < count; ++i) {
        min_x = (std::min)(min_x, screen[i][0]);
        min_y = (std::min)(min_y, screen[i][1]);
        max_x = (std::max)(max_x, screen[i][0]);
        max_y = (std::max)(max_y, screen[i][1]);
    }
    // Pixels whose samples can lie inside both the triangle and the test rectangle.
    const double fx0 = std::floor((std::max)(min_x, static_cast<double>(test[0])));
    const double fy0 = std::floor((std::max)(min_y, static_cast<double>(test[1])));
    const double fx1 = std::ceil((std::min)(max_x, static_cast<double>(test[2])));
    const double fy1 = std::ceil((std::min)(max_y, static_cast<double>(test[3])));
    if (!std::isfinite(fx0) || !std::isfinite(fy0) || !std::isfinite(fx1) || !std::isfinite(fy1) ||
        !(fx0 < fx1 && fy0 < fy1) ||
        fx0 < static_cast<double>(INT_MIN) || fx1 > static_cast<double>(INT_MAX) ||
        fy0 < static_cast<double>(INT_MIN) || fy1 > static_cast<double>(INT_MAX)) {
        return false;
    }
    const int x0 = static_cast<int>(fx0);
    const int y0 = static_cast<int>(fy0);
    const int x1 = static_cast<int>(fx1);
    const int y1 = static_cast<int>(fy1);
    static const double centers[1][2] = {{0.5, 0.5}};
    static const double two[2][2] = {{0.75, 0.75}, {0.25, 0.25}};
    static const double four[4][2] = {{0.375, 0.125}, {0.875, 0.375}, {0.125, 0.625}, {0.625, 0.875}};
    static const double eight[8][2] = {{0.5625, 0.3125}, {0.4375, 0.6875}, {0.8125, 0.5625},
        {0.3125, 0.1875}, {0.1875, 0.8125}, {0.0625, 0.4375}, {0.6875, 0.9375}, {0.9375, 0.0625}};
    const double (*points)[2] = centers;
    unsigned point_count = 1u;
    if (samples == 2u) { points = two; point_count = 2u; }
    else if (samples == 4u) { points = four; point_count = 4u; }
    else if (samples >= 8u) { points = eight; point_count = 8u; }
    const double sign = area > 0.0 ? 1.0 : -1.0;
    for (int y = y0; y < y1; ++y) {
        for (int x = x0; x < x1; ++x) {
            for (unsigned s = 0u; s < point_count; ++s) {
                const double px = x + points[s][0], py = y + points[s][1];
                bool inside = px >= test[0] && px < test[2] && py >= test[1] && py < test[3];
                for (unsigned i = 0u; i < count && inside; ++i) {
                    const double *a = screen[i], *b = screen[(i + 1u) % count];
                    const double edx = sign * (b[0] - a[0]);
                    const double edy = sign * (b[1] - a[1]);
                    if (edx == 0.0 && edy == 0.0) continue;
                    const double edge = edx * (py - a[1]) - edy * (px - a[0]);
                    if (edge < 0.0 || (edge == 0.0 && !(edy < 0.0 || (edy == 0.0 && edx > 0.0)))) {
                        inside = false;
                    }
                }
                if (inside) return true;
            }
        }
    }
    return false;
}

inline bool recompD3dCoverageTargetValid(
    const RecompD3dPresenterTarget &target,
    uint32_t config_width,
    uint32_t config_height,
    uint32_t max_dim)
{
    uint32_t width = config_width;
    uint32_t height = config_height;
    if (target.offscreen) {
        const RecompD3dTextureDesc &desc = target.color;
        if (desc.depth || desc.data == 0u || desc.width == 0u || desc.height == 0u ||
            desc.width > max_dim || desc.height > max_dim ||
            (desc.format_byte != RECOMP_D3D_TEXTURE_FORMAT_A8R8G8B8 &&
             desc.format_byte != 0x07u && desc.format_byte != 0x12u)) {
            return false;
        }
        width = desc.width;
        height = desc.height;
    }
    if (!target.no_depth) {
        const RecompD3dTextureDesc &desc = target.depth;
        const uint32_t dw = target.custom_depth ? desc.width : config_width;
        const uint32_t dh = target.custom_depth ? desc.height : config_height;
        if (dw != width || dh != height) return false;
        if (target.custom_depth &&
            (!desc.depth || desc.data == 0u || dw == 0u || dh == 0u ||
             dw > max_dim || dh > max_dim ||
             (desc.format_byte != 0x2au && desc.format_byte != 0x2eu))) {
            return false;
        }
    }
    return true;
}

inline RecompD3dPresenterError recompD3dCoverageRasterize(
    const RecompD3dPresenterDrawCommand &draw,
    const RecompD3dVertexLayout &layout,
    uint32_t host_width,
    uint32_t host_height,
    float scale_x,
    float scale_y,
    uint32_t samples,
    bool *covered)
{
    constexpr float kViewportMin = -32768.0f;
    constexpr float kViewportMax = 32767.0f;
    float rect[4] = {0.0f, 0.0f, static_cast<float>(host_width), static_cast<float>(host_height)};
    float clip_rect[4] = {rect[0], rect[1], rect[2], rect[3]};
    if (draw.has_scissor) {
        if (draw.scissor[0] < 0 || draw.scissor[1] < 0 ||
            draw.scissor[2] < draw.scissor[0] || draw.scissor[3] < draw.scissor[1]) {
            return RECOMP_D3D_PRESENTER_UNSUPPORTED_COMMAND;
        }
        for (unsigned i = 0u; i < 4u; ++i) {
            const double edge = draw.scissor[i] * static_cast<double>(i % 2u == 0u ? scale_x : scale_y);
            if (!std::isfinite(edge) || edge > kViewportMax) {
                return RECOMP_D3D_PRESENTER_UNSUPPORTED_COMMAND;
            }
            const float rounded = static_cast<float>(std::floor(edge + 0.5));
            clip_rect[i] = i < 2u ? (std::max)(clip_rect[i], rounded) : (std::min)(clip_rect[i], rounded);
        }
    }
    if (draw.viewport[2] > 0.0f) {
        const float guest[4] = {draw.viewport[0] * scale_x, draw.viewport[1] * scale_y,
            draw.viewport[2] * scale_x, draw.viewport[3] * scale_y};
        if (guest[0] < kViewportMin || guest[1] < kViewportMin ||
            guest[0] + guest[2] > kViewportMax || guest[1] + guest[3] > kViewportMax ||
            !std::isfinite(guest[0] + guest[2]) || !std::isfinite(guest[1] + guest[3])) {
            return RECOMP_D3D_PRESENTER_UNSUPPORTED_COMMAND;
        }
        rect[0] = guest[0];
        rect[1] = guest[1];
        rect[2] = guest[0] + guest[2];
        rect[3] = guest[1] + guest[3];
        // The viewport clips too, as D3D8 clips to it.
        clip_rect[0] = (std::max)(clip_rect[0], rect[0]);
        clip_rect[1] = (std::max)(clip_rect[1], rect[1]);
        clip_rect[2] = (std::min)(clip_rect[2], rect[2]);
        clip_rect[3] = (std::min)(clip_rect[3], rect[3]);
    }
    // The shared constants compose the screen offset into every transform.
    RecompD3dPresenterDrawCommand geometry{};
    geometry.fvf = draw.fvf;
    geometry.has_transform = true;
    geometry.blend_weight_count = draw.blend_weight_count;
    std::memcpy(geometry.transform, draw.transform, sizeof geometry.transform);
    const uint32_t blend_count = (std::min)(draw.blend_weight_count, 3u);
    if (blend_count != 0u) {
        std::memcpy(geometry.blend_transforms, draw.blend_transforms,
            blend_count * 16u * sizeof(float));
    }
    std::memcpy(geometry.viewport, draw.viewport, sizeof geometry.viewport);
    std::memcpy(geometry.screen_space_offset, draw.screen_space_offset, sizeof geometry.screen_space_offset);
    RecompD3dDrawTargetState target_state{};
    target_state.viewport[2] = static_cast<float>(host_width);
    target_state.viewport[3] = static_cast<float>(host_height);
    target_state.viewport[5] = 1.0f;
    target_state.scale_x = scale_x;
    target_state.scale_y = scale_y;
    RecompD3dDrawConstants constants;
    if (!recomp_d3d_draw_constants(geometry, layout, target_state, false, false, constants)) {
        return RECOMP_D3D_PRESENTER_UNSUPPORTED_COMMAND;
    }
    if (clip_rect[2] <= clip_rect[0] || clip_rect[3] <= clip_rect[1]) {
        *covered = false;
        return RECOMP_D3D_PRESENTER_OK;
    }
    const auto *indices = static_cast<const uint16_t *>(draw.index_bytes);
    const auto transform = [&](uint16_t index, float (&clip)[4]) {
        const auto *vertex = static_cast<const uint8_t *>(draw.vertex_bytes) +
            static_cast<size_t>(index) * draw.vertex_stride;
        float position[3], weights[3] = {};
        std::memcpy(position, vertex, sizeof position);
        if (blend_count != 0u) {
            std::memcpy(weights, vertex + 12u, blend_count * sizeof(float));
        }
        const auto apply = [&](const float *matrix, float weight) {
            for (unsigned column = 0u; column < 4u; ++column) {
                clip[column] += weight * (position[0] * matrix[column] + position[1] * matrix[4u + column] +
                    position[2] * matrix[8u + column] + matrix[12u + column]);
            }
        };
        std::fill(clip, clip + 4, 0.0f);
        if (blend_count == 0u) {
            apply(constants.core, 1.0f);
            return;
        }
        float remainder = 1.0f;
        for (uint32_t i = 0u; i < blend_count; ++i) {
            apply(constants.core + 16u * i, weights[i]);
            remainder -= weights[i];
        }
        apply(constants.core + 16u * blend_count, remainder);
    };
    bool hit = false;
    for (uint32_t t = 0u; t < draw.triangle_count && !hit; ++t) {
        uint16_t corner[3];
        if (draw.primitive_type == RECOMP_D3D_PT_TRIANGLELIST) {
            corner[0] = indices[t * 3u]; corner[1] = indices[t * 3u + 1u]; corner[2] = indices[t * 3u + 2u];
        } else if (draw.primitive_type == RECOMP_D3D_PT_TRIANGLESTRIP) {
            // Odd strip triangles swap two corners to keep their winding.
            corner[0] = indices[t]; corner[1] = indices[t + 1u + (t & 1u)]; corner[2] = indices[t + 2u - (t & 1u)];
        } else {
            corner[0] = indices[0]; corner[1] = indices[t + 1u]; corner[2] = indices[t + 2u];
        }
        float clip[3][4];
        for (unsigned i = 0u; i < 3u; ++i) transform(corner[i], clip[i]);
        hit = recompD3dTriangleCovers(clip, draw.cull_mode, rect, clip_rect, samples);
    }
    *covered = hit;
    return RECOMP_D3D_PRESENTER_OK;
}

#endif
