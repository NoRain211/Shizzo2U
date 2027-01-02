// SPDX-License-Identifier: GPL-3.0-or-later
/* Shared HDR tone mapping constants, environment parsing, and HLSL helpers
   for the SDL_GPU presenter (Vulkan, Direct3D 12, Metal).

   When enabled, scene and offscreen color targets promote to FP16
   (R16G16B16A16_FLOAT) while staying in DOA2U's native gamma-encoded shading
   and blending space. Values above 1.0 from lighting, specular, bloom, and
   additive effects survive into this pass, which decodes extended sRGB to
   linear light, applies Neutral (shoulder-preserving) or Filmic (AgX inset
   and outset with filmic S-curve) tone mapping for the active display
   headroom, and encodes either SDR sRGB or a perceptual [0, 1] HDR working
   space so SMAA and FidelityFX CAS operate without clipping. */
#ifndef DOA2U_RECOMP_D3D_TONEMAP_H
#define DOA2U_RECOMP_D3D_TONEMAP_H

#include "d3d_env.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>

enum RecompD3dTonemapMode : uint32_t {
    RECOMP_D3D_TONEMAP_OFF = 0u,
    RECOMP_D3D_TONEMAP_NEUTRAL = 1u,
    RECOMP_D3D_TONEMAP_FILMIC = 2u,
};

inline uint32_t recomp_tonemap_parse(const char *value)
{
    if (value == nullptr || value[0] == '\0') return RECOMP_D3D_TONEMAP_OFF;
    const auto eq = [value](const char *word) {
        const char *a = value, *b = word;
        while (*a != '\0' && *b != '\0') {
            unsigned char ca = static_cast<unsigned char>(*a++);
            unsigned char cb = static_cast<unsigned char>(*b++);
            if (ca >= 'A' && ca <= 'Z') ca = static_cast<unsigned char>(ca - 'A' + 'a');
            if (cb >= 'A' && cb <= 'Z') cb = static_cast<unsigned char>(cb - 'A' + 'a');
            if (ca != cb) return false;
        }
        return *a == '\0' && *b == '\0';
    };
    if (eq("neutral") || eq("1")) return RECOMP_D3D_TONEMAP_NEUTRAL;
    if (eq("filmic") || eq("agx") || eq("2")) return RECOMP_D3D_TONEMAP_FILMIC;
    return RECOMP_D3D_TONEMAP_OFF;
}

inline const char *recomp_tonemap_mode_name(uint32_t mode)
{
    switch (mode) {
    case RECOMP_D3D_TONEMAP_NEUTRAL: return "neutral";
    case RECOMP_D3D_TONEMAP_FILMIC: return "filmic";
    default: return "off";
    }
}

/* RECOMP_D3D_TONEMAP: off (0), neutral (1), or filmic / agx (2). */
inline uint32_t recomp_tonemap_env_mode()
{
    return recomp_tonemap_parse(std::getenv("RECOMP_D3D_TONEMAP"));
}

/* RECOMP_D3D_HDR_OUTPUT: true by default so tone mapping uses HDR swapchains
   when the display supports HDR; 0 forces SDR tone-mapped output. */
inline bool recomp_hdr_output_env_enabled()
{
    return recompD3dEnvFlag("RECOMP_D3D_HDR", true) &&
        recompD3dEnvFlag("RECOMP_D3D_HDR_OUTPUT", true);
}

/* Optional RECOMP_D3D_HDR_HEADROOM override for displays with missing metadata
   or testing; returns 0.0f when unset. */
inline float recomp_hdr_headroom_env_override()
{
    const char *value = std::getenv("RECOMP_D3D_HDR_HEADROOM");
    if (value == nullptr || value[0] == '\0') return 0.0f;
    const float parsed = std::strtof(value, nullptr);
    return std::isfinite(parsed) && parsed >= 1.0f ? std::clamp(parsed, 1.0f, 16.0f) : 0.0f;
}

/* Uniform payload for the tone-map and SDR readback passes (16 bytes).
   params.x: RecompD3dTonemapMode (0 = clamp/passthrough, 1 = Neutral, 2 = Filmic)
   params.y: target display headroom in SDR-white units (1.0 for SDR, >1.0 for HDR)
   params.z: output encoding (0.0 = SDR sRGB, 1.0 = HDR perceptual working space)
   params.w: input mode (0.0 = raw FP16 scene gamma, 1.0 = HDR working space to SDR) */
struct RecompTonemapConstants {
    float params[4];
};

/* Shared HLSL math for extended sRGB, Neutral and Filmic (AgX) tone mapping,
   perceptual HDR working-space encode/decode, and BT.2020 PQ output. */
#define RECOMP_TONEMAP_COLOR_HLSL \
    "float3 recompSafePow(float3 v, float e) {\n" \
    " return lerp(float3(0.0, 0.0, 0.0), pow(max(v, 1.0e-12), e), step(1.0e-12, v)); }\n" \
    "float3 recompSrgbToLinearExtended(float3 c) {\n" \
    " c = clamp(c, 0.0, 64.0);\n" \
    " return lerp(c / 12.92, pow(max((c + 0.055) / 1.055, 1.0e-6), 2.4), step(0.04045, c)); }\n" \
    "float3 recompLinearToSrgb(float3 c) {\n" \
    " c = saturate(c);\n" \
    " return lerp(12.92 * c, 1.055 * recompSafePow(c, 1.0 / 2.4) - 0.055, step(0.0031308, c)); }\n" \
    "float3 recompHdrWorkEncode(float3 linear_rgb, float headroom) {\n" \
    " float h = max(headroom, 1.0);\n" \
    " return recompSafePow(saturate(linear_rgb / h), 1.0 / 2.2); }\n" \
    "float3 recompHdrWorkDecode(float3 work_rgb, float headroom) {\n" \
    " float h = max(headroom, 1.0);\n" \
    " return recompSafePow(max(work_rgb, 0.0), 2.2) * h; }\n" \
    "float3 recompLinearToPq2020(float3 linear_bt709, float white) {\n" \
    " float3 sc = max(linear_bt709, 0.0) * white * 0.008;\n" \
    " float3 bt2020 = float3(\n" \
    "  dot(sc, float3(0.6274040, 0.3292820, 0.0433136)),\n" \
    "  dot(sc, float3(0.0690970, 0.9195400, 0.0113612)),\n" \
    "  dot(sc, float3(0.0163916, 0.0880132, 0.8955950)));\n" \
    " float3 y = recompSafePow(saturate(bt2020), 0.1593017578125);\n" \
    " float3 num = 0.8359375 + 18.8515625 * y;\n" \
    " float3 den = 1.0 + 18.6875 * y;\n" \
    " return recompSafePow(saturate(num / den), 78.84375); }\n"

#define RECOMP_TONEMAP_CURVES_HLSL \
    /* Neutral: linear identity below ks = 0.76 * headroom, then a C1 hyperbolic
       shoulder rolling highlights smoothly into [ks, headroom] with gentle
       highlight desaturation. Preserves midtones accurately (on SDR, white 1.0
       rolls off gently to ~0.88 linear; on HDR >= 1.32 headroom, white 1.0 is
       untouched). */ \
    "float3 recompTonemapNeutral(float3 color, float headroom) {\n" \
    " color = max(color, 0.0);\n" \
    " float h = max(headroom, 1.0);\n" \
    " float ks = 0.76 * h;\n" \
    " float peak = max(color.r, max(color.g, color.b));\n" \
    " if (peak <= ks) return color;\n" \
    " float d = h - ks;\n" \
    " float new_peak = h - (d * d) / (peak - ks + d);\n" \
    " color *= new_peak / peak;\n" \
    " float g = 1.0 - 1.0 / (0.15 * (peak - new_peak) / h + 1.0);\n" \
    " return clamp(lerp(color, float3(new_peak, new_peak, new_peak), g), 0.0, h); }\n" \
    /* Filmic (AgX-inspired): AgX inset/outset primary rotation around a custom
       filmic shadow toe, anchored mid-grey linear middle, and C1 hyperbolic
       highlight shoulder. Scales smoothly from SDR (headroom = 1.0) to HDR. */ \
    "float recompFilmicChannel(float x, float h) {\n" \
    " const float m = 0.22;\n" \
    " const float toe_c = 1.33;\n" \
    " float s0 = m + (h - m) * 0.35;\n" \
    " float d = h - s0;\n" \
    " if (x < m) {\n" \
    "  float t = saturate(x / m);\n" \
    "  float w0 = 1.0 - t * t * (3.0 - 2.0 * t);\n" \
    "  float toe = m * (x > 1.0e-12 ? pow(max(x, 1.0e-12) / m, toe_c) : 0.0);\n" \
    "  return toe * w0 + x * (1.0 - w0);\n" \
    " }\n" \
    " if (x < s0) return x;\n" \
    " return h - (d * d) / (x - s0 + d); }\n" \
    "float3 recompTonemapFilmic(float3 color, float headroom) {\n" \
    " color = max(color, 0.0);\n" \
    " float h = max(headroom, 1.0);\n" \
    " float3 v = float3(\n" \
    "  dot(color, float3(0.842479062253094, 0.0784335999999992, 0.0792237451477643)),\n" \
    "  dot(color, float3(0.0423282422610123, 0.878468636469772, 0.0791661274605434)),\n" \
    "  dot(color, float3(0.0423756549057051, 0.0784336, 0.879142973793104)));\n" \
    " v = max(v, 0.0);\n" \
    " v = float3(recompFilmicChannel(v.r, h), recompFilmicChannel(v.g, h), recompFilmicChannel(v.b, h));\n" \
    " float3 out_rgb = float3(\n" \
    "  dot(v, float3(1.19687900512017, -0.0980208811401368, -0.0990297440797205)),\n" \
    "  dot(v, float3(-0.0528968517574562, 1.15190312990417, -0.0989611768448433)),\n" \
    "  dot(v, float3(-0.0529716355144438, -0.0980434501171241, 1.15107367264116)));\n" \
    " return clamp(out_rgb, 0.0, h); }\n" \
    "float3 recompTonemapApply(float3 linear_rgb, float mode, float headroom) {\n" \
    " if (mode > 1.5) return recompTonemapFilmic(linear_rgb, headroom);\n" \
    " if (mode > 0.5) return recompTonemapNeutral(linear_rgb, headroom);\n" \
    " return clamp(linear_rgb, 0.0, max(headroom, 1.0)); }\n"

#endif
