// SPDX-License-Identifier: GPL-3.0-or-later
/* Cross-platform Screen-Space Global Illumination (SSGI) + horizon contact
   occlusion (GTAO-style), shared by the SDL_GPU (Vulkan, Direct3D 12, Metal)
   and Direct3D 11 presenters (RECOMP_D3D_GI=ssgi).

   Runs at half resolution up to 1440p and quarter resolution above 1500p
   (720x540 at 4K) right after the 3D scene (stage + fighters) and before the
   2D HUD layer:
     1. Pack linear scene color + linear view-space Z into one RGBA16F texture.
     2. Trace 6 IGN-rotated directions x 4 exponential steps with thickness-
        bounded horizon testing for indirect color bounce + contact occlusion,
        attenuated by scene table fog.
     3. Separable 5-tap depth-aware bilateral blur (H + V).
     4. Multiplicative contact occlusion + soft additive bounce composite onto
        the main color target, preserving MSAA sub-sample edges and HUD pixels. */
#ifndef DOA2U_RECOMP_D3D_SSGI_H
#define DOA2U_RECOMP_D3D_SSGI_H

#include "d3d_scene.h"
#include "d3d_matrix.h"

#include <cstring>
#include <cstdio>

#include <algorithm>
#include <cmath>
#include <cstdint>

struct RecompSsgiConstants {
    float proj[4];       // 1/P00, 1/P11, P22, 1/P32
    float params[4];     // world_radius_scale, ao_strength, bounce_strength, thickness_scale
    float screen[4];     // full_w, full_h, work_w, work_h
    float blur_step[4];  // xy blur direction, z reproject the last trace
    float fog[4];        // RecompSceneFog encoding
    float fog_depth[4];  // x fog_depth[1], y the viewport's near depth, z 1 / its depth range
    float depth_map[4];  // depth texels per work cell (x, y), depth size (z, w)
    float view[4];       // the scene viewport in target UVs: xy origin, zw 1 / size
    Float4x4 previous_clip;  // current clip space to the last traced camera
};

// Keep the packed depth and filtered GI from the same scene. Reproject into
// the spare blur target so intermediate passes never feed back into history.
struct RecompSsgiHistory {
    Float4x4 camera{};
    float view[4]{};  // RecompSsgiConstants'
    bool valid = false;
    bool used = false;
    uint32_t traces = 0, reuses = 0;

    void report()
    {
        if (traces || reuses)
            std::fprintf(stderr, "recomp ssgi: traced=%u reprojected=%u\n", traces, reuses);
        traces = reuses = 0;
    }

    void reset(bool frame_end, bool had_scene)
    {
        if ((frame_end && !used) || (!frame_end && had_scene)) valid = false;
        used = false;
    }

    bool reproject(const float vp[16], RecompSsgiConstants &c) const
    {
        Float4x4 inverse;
        if (!valid || std::memcmp(view, c.view, sizeof view) != 0 || !matrixInverse(vp, &inverse.m[0][0])) return false;
        c.previous_clip = inverse * camera;
        if (!cameraContinues(c.previous_clip, c.proj[2], 1.0f / c.proj[3])) return false;
        c.blur_step[2] = 1.0f;
        return true;
    }

    void traced(const float vp[16], const RecompSsgiConstants &c, bool camera_valid)
    {
        std::memcpy(camera.m, vp, sizeof camera.m);
        std::memcpy(view, c.view, sizeof view);
        ++traces;
        valid = camera_valid;
        used = true;
    }
};

/* Caps the SSGI working target so 4K doesn't run its taps + bilateral
   blur over 1.55M pixels. Up through 1440p this stays exact half-res; above
   1500p (e.g. 4K 2880x2160) it steps to quarter-res (720x540), matching 1080p
   density while cutting shader work by ~4x. */
inline void recomp_ssgi_target_size(uint32_t main_width, uint32_t main_height,
    uint32_t &work_width, uint32_t &work_height)
{
    const uint32_t div = main_height > 1500u ? 4u : 2u;
    work_width = (main_width + div - 1u) / div;
    work_height = (main_height + div - 1u) / div;
}

inline RecompSsgiConstants recomp_ssgi_constants(
    const float projection[16],
    uint32_t full_width, uint32_t full_height,
    uint32_t work_width, uint32_t work_height,
    const RecompSceneFog &fog = {}, const float *viewport = nullptr) // RecompMotionCamera's; null: all
{
    RecompSsgiConstants c{};
    c.proj[0] = 1.0f / projection[0];
    c.proj[1] = 1.0f / projection[5];
    c.proj[2] = projection[10];
    c.proj[3] = 1.0f / projection[14];
    c.params[0] = 0.14f;  // world bounce/occlusion radius per unit view depth
    c.params[1] = 0.85f;  // contact occlusion strength
    c.params[2] = 0.42f;  // indirect bounce strength (subtle, realistic, avoids neon washout)
    c.params[3] = 0.22f;  // thickness factor relative to world radius
    c.screen[0] = static_cast<float>(full_width);
    c.screen[1] = static_cast<float>(full_height);
    c.screen[2] = static_cast<float>(work_width);
    c.screen[3] = static_cast<float>(work_height);
    c.depth_map[0] = static_cast<float>(full_width) / std::max(static_cast<float>(work_width), 1.0f);
    c.depth_map[1] = static_cast<float>(full_height) / std::max(static_cast<float>(work_height), 1.0f);
    c.depth_map[2] = static_cast<float>(full_width);
    c.depth_map[3] = static_cast<float>(full_height);
    c.view[2] = c.view[3] = c.fog_depth[2] = 1.0f;
    if (viewport != nullptr && viewport[2] > 0.0f && viewport[3] > 0.0f && viewport[5] > viewport[4]) {
        c.view[0] = viewport[0] / c.screen[0];
        c.view[1] = viewport[1] / c.screen[1];
        c.view[2] = c.screen[0] / viewport[2];
        c.view[3] = c.screen[1] / viewport[3];
        c.fog_depth[1] = viewport[4];
        c.fog_depth[2] = 1.0f / (viewport[5] - viewport[4]);
    }
    if (fog.mode == 1u && std::isfinite(fog.start) && std::isfinite(fog.end) &&
        fog.end != fog.start && std::isfinite(fog.depth[0]) && std::isfinite(fog.depth[1])) {
        c.fog[0] = 1.0f;
        c.fog[1] = fog.end;
        c.fog[2] = 1.0f / (fog.end - fog.start);
        c.fog[3] = fog.depth[0];
        c.fog_depth[0] = fog.depth[1];
    } else if ((fog.mode == 2u || fog.mode == 3u) && std::isfinite(fog.density) &&
        fog.density >= 0.0f && std::isfinite(fog.depth[0]) && std::isfinite(fog.depth[1])) {
        c.fog[0] = static_cast<float>(fog.mode);
        c.fog[1] = fog.density;
        c.fog[3] = fog.depth[0];
        c.fog_depth[0] = fog.depth[1];
    }
    return c;
}

#define RECOMP_SSGI_FIELDS \
    "float4 gi_proj; float4 gi_params; float4 gi_screen; float4 gi_blur_step; " \
    "float4 gi_fog; float4 gi_fog_depth; float4 gi_depth_map; float4 gi_view; row_major float4x4 gi_previous_clip;"

/* Each pass macro defines the texture accessors it uses, so the backend declares
   the textures (ssgi_color + ssgi_color_smp, ssgi_packed, ssgi_src) before it. The
   pack pass also needs the backend's recompSsgiDepthAt. */

/* Pass 0: Downsample resolved color (linearized) + linear view-space depth into RGBA16F. */
#define RECOMP_SSGI_PACK_HLSL \
    "float3 recompSsgiColorAt(float2 uv) { return ssgi_color.SampleLevel(ssgi_color_smp, uv, 0.0).rgb; }\n" \
    "int2 recompSsgiDepthTexel(int2 c) {\n" \
    " return min(int2((float2(c) + 0.5) * gi_depth_map.xy), int2(gi_depth_map.zw) - 1); }\n" \
    "float4 recompSsgiPack(float4 pos) {\n" \
    " int2 c = int2(pos.xy);\n" \
    " int2 dp = recompSsgiDepthTexel(c);\n" \
    " float d = recompSsgiDepthAt(dp);\n" \
    " float2 uv = (float2(c) + 0.5) / gi_screen.zw;\n" \
    " if (gi_blur_step.z > 0.5) {\n" \
    "  float4 neutral = float4(0, 0, 0, 1);\n" \
    "  if (d >= 0.9999) return neutral;\n" \
    "  d = (d - gi_fog_depth.y) * gi_fog_depth.z;\n" \
    "  float2 ndc = (uv - gi_view.xy) * gi_view.zw * float2(2, -2) + float2(-1, 1);\n" \
    "  float4 prev = mul(float4(ndc, d, 1), gi_previous_clip);\n" \
    "  if (prev.w <= 0.0) return neutral;\n" \
    "  float2 old_uv = prev.xy / prev.w * float2(0.5, -0.5) + 0.5;\n" \
    "  if (any(old_uv < 0.0) || any(old_uv >= 1.0)) return neutral;\n" \
    "  old_uv = old_uv / gi_view.zw + gi_view.xy;\n" \
    "  float old_z = ssgi_history.Load(int3(int2(old_uv * gi_screen.zw), 0)).a;\n" \
    "  float expected = prev.w / max((d - gi_proj.z) * gi_proj.w, 1.0e-6);\n" \
    "  if (abs(old_z - expected) > max(0.04, expected * 0.035)) return neutral;\n" \
    "  return ssgi_color.SampleLevel(ssgi_color_smp, old_uv, 0.0);\n" \
    " }\n" \
    " float3 col = pow(saturate(recompSsgiColorAt(uv)), 2.2);\n" \
    " if (d >= 0.9999) return float4(col, 0.0);\n" \
    " float invz = ((d - gi_fog_depth.y) * gi_fog_depth.z - gi_proj.z) * gi_proj.w;\n" \
    " float z = min(1.0 / max(invz, 1.0e-6), 65000.0);\n" \
    " return float4(col, z); }\n"

/* Pass 1: 6-direction x 4-step horizon SSGI + contact occlusion. */
#define RECOMP_SSGI_TRACE_HLSL \
    "float4 recompSsgiPackedAt(int2 p) { return ssgi_packed.Load(int3(p, 0)); }\n" \
    "float3 recompSsgiViewPos(int2 c, float z) {\n" \
    " float2 uv = ((float2(c) + 0.5) / gi_screen.zw - gi_view.xy) * gi_view.zw;\n" \
    " return float3((uv.x * 2.0 - 1.0) * z * gi_proj.x, (1.0 - uv.y * 2.0) * z * gi_proj.y, z); }\n" \
    "float recompSsgiFogFactor(float z) {\n" \
    " if (gi_fog.x < 0.5) return 1.0;\n" \
    " float d = max(z * gi_fog.w + gi_fog_depth.x, 0.0);\n" \
    " float f = gi_fog.x < 1.5 ? (gi_fog.y - d) * gi_fog.z\n" \
    "  : gi_fog.x < 2.5 ? exp(-d * gi_fog.y) : exp(-d * d * gi_fog.y * gi_fog.y);\n" \
    " return saturate(f); }\n" \
    "float4 recompSsgiTrace(float4 pos) {\n" \
    " int2 c = int2(pos.xy);\n" \
    " int2 sz = int2(gi_screen.zw);\n" \
    " float4 center = recompSsgiPackedAt(c);\n" \
    " float zc = center.a;\n" \
    " if (zc <= 0.0) return float4(0.0, 0.0, 0.0, 1.0);\n" \
    " float sky_z = 1.0 / max((1.0 - gi_proj.z) * gi_proj.w, 1.0e-6);\n" \
    " float3 P = recompSsgiViewPos(c, zc);\n" \
    " int2 xl = clamp(c - int2(1, 0), int2(0, 0), sz - 1);\n" \
    " int2 xr = clamp(c + int2(1, 0), int2(0, 0), sz - 1);\n" \
    " int2 yu = clamp(c - int2(0, 1), int2(0, 0), sz - 1);\n" \
    " int2 yd = clamp(c + int2(0, 1), int2(0, 0), sz - 1);\n" \
    " float zxl = recompSsgiPackedAt(xl).a, zxr = recompSsgiPackedAt(xr).a;\n" \
    " float zyu = recompSsgiPackedAt(yu).a, zyd = recompSsgiPackedAt(yd).a;\n" \
    " float3 dxl = P - recompSsgiViewPos(xl, zxl > 0.0 ? zxl : sky_z);\n" \
    " float3 dxr = recompSsgiViewPos(xr, zxr > 0.0 ? zxr : sky_z) - P;\n" \
    " float3 dyu = P - recompSsgiViewPos(yu, zyu > 0.0 ? zyu : sky_z);\n" \
    " float3 dyd = recompSsgiViewPos(yd, zyd > 0.0 ? zyd : sky_z) - P;\n" \
    " float jump = P.z * 0.25;\n" \
    " float3 dx = (c.x > 0 && (c.x == sz.x - 1 || ((zxr <= 0.0 || abs(dxr.z) > jump) && abs(dxl.z) < abs(dxr.z)))) ? dxl : dxr;\n" \
    " float3 dy = (c.y > 0 && (c.y == sz.y - 1 || ((zyd <= 0.0 || abs(dyd.z) > jump) && abs(dyu.z) < abs(dyd.z)))) ? dyu : dyd;\n" \
    " float3 N = cross(dx, dy);\n" \
    " float nlen = length(N);\n" \
    " if (nlen <= 1.0e-7) return float4(0.0, 0.0, 0.0, 1.0);\n" \
    " N /= nlen;\n" \
    " if (dot(N, P) > 0.0) N = -N;\n" \
    " float world_r = clamp(P.z * gi_params.x, 0.18, 4.5);\n" \
    " float px_radius = clamp(world_r * (gi_screen.w * 0.5) / (gi_view.w * gi_proj.y * max(P.z, 1.0e-3)), 4.0, 96.0);\n" \
    " float ign = frac(52.9829189 * frac(dot(float2(c), float2(0.06711056, 0.00583715))));\n" \
    " float base_ang = ign * 1.04719755;\n" \
    " float3 bounce = 0.0;\n" \
    " float occ = 0.0;\n" \
    " [unroll] for (int dir = 0; dir < 6; ++dir) {\n" \
    "  float ang = base_ang + float(dir) * 1.04719755;\n" \
    "  float2 d2 = float2(cos(ang), sin(ang));\n" \
    "  float max_sin = 0.22;\n" \
    "  [unroll] for (int s = 1; s <= 4; ++s) {\n" \
    "   float frac_r = (float(s) - 0.35 + 0.35 * ign) * 0.25;\n" \
    "   float step_px = max(1.5, frac_r * frac_r * px_radius);\n" \
    "   int2 q = clamp(c + int2(round(d2 * step_px)), int2(0, 0), sz - 1);\n" \
    "   float4 sample_val = recompSsgiPackedAt(q);\n" \
    "   if (sample_val.a <= 0.0) continue;\n" \
    "   float3 v = recompSsgiViewPos(q, sample_val.a) - P;\n" \
    "   float dist2 = dot(v, v);\n" \
    "   if (dist2 < 1.0e-6 || dist2 > world_r * world_r) continue;\n" \
    "   float inv_d = rsqrt(dist2);\n" \
    "   float dist = dist2 * inv_d;\n" \
    "   float ndv = dot(N, v) * inv_d;\n" \
    "   if (ndv > max_sin) {\n" \
    "    float delta_sin = ndv - max_sin;\n" \
    "    float falloff = saturate(1.0 - dist / world_r);\n" \
    "    float thick = saturate(1.0 - max(0.0, dist - world_r * gi_params.w) / (world_r * 0.75));\n" \
    "    occ += delta_sin * falloff * thick;\n" \
    "    float3 rad = min(sample_val.rgb, float3(1.2, 1.2, 1.2));\n" \
    "    bounce += rad * (delta_sin * ndv * falloff * falloff);\n" \
    "    max_sin = ndv;\n" \
    "   }\n" \
    "  }\n" \
    " }\n" \
    " float fog = recompSsgiFogFactor(zc);\n" \
    " float ao = saturate(1.0 - gi_params.y * (occ / 6.0) * 1.45);\n" \
    " ao = lerp(1.0, ao, fog);\n" \
    " bounce = pow(max(bounce * (gi_params.z / 2.2) * fog, 0.0), 1.0 / 2.2);\n" \
    " return float4(saturate(bounce), ao); }\n"

/* Pass 2 & 3: Separable 5-tap depth-aware bilateral blur over RGBA16F (bounce.rgb, ao). */
#define RECOMP_SSGI_BLUR_HLSL \
    "float4 recompSsgiPackedAt(int2 p) { return ssgi_packed.Load(int3(p, 0)); }\n" \
    "float4 recompSsgiSampleAt(int2 p) { return ssgi_src.Load(int3(p, 0)); }\n" \
    "float4 recompSsgiBlur(float4 pos) {\n" \
    " int2 c = int2(pos.xy);\n" \
    " int2 sz = int2(gi_screen.zw);\n" \
    " float zc = recompSsgiPackedAt(c).a;\n" \
    " if (zc <= 0.0) return float4(0.0, 0.0, 0.0, 1.0);\n" \
    " int2 dir = int2(gi_blur_step.xy);\n" \
    " float4 sum = 0.0;\n" \
    " float total = 0.0;\n" \
    " [unroll] for (int i = -2; i <= 2; ++i) {\n" \
    "  int2 q = clamp(c + dir * i, int2(0, 0), sz - 1);\n" \
    "  float zq = recompSsgiPackedAt(q).a;\n" \
    "  if (zq > 0.0) {\n" \
    "   float w = exp(-float(i * i) * 0.28) / (1.0 + abs(zq - zc) / max(zc * 0.025, 1.0e-4));\n" \
    "   sum += recompSsgiSampleAt(q) * w;\n" \
    "   total += w;\n" \
    "  }\n" \
    " }\n" \
    " return sum / total; }\n"

#define RECOMP_SSGI_APPLY_AO_HLSL \
    "float4 recompSsgiApplyAo(float2 uv) {\n" \
    " float ao = ssgi_value.Sample(ssgi_sampler, uv).a;\n" \
    " if (ao >= 0.999) discard;\n" \
    " return float4(ao, ao, ao, 1.0); }\n"

#define RECOMP_SSGI_APPLY_BOUNCE_HLSL \
    "float4 recompSsgiApplyBounce(float2 uv) {\n" \
    " float3 b = ssgi_value.Sample(ssgi_sampler, uv).rgb;\n" \
    " if (max(b.r, max(b.g, b.b)) <= 0.002) discard;\n" \
    " return float4(b, 1.0); }\n"

#endif
