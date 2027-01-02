// SPDX-License-Identifier: GPL-3.0-or-later
/* The output pass both presenters run on the finished picture, after SMAA:
   AMD FidelityFX CAS sharpening, then the game's gamma ramp. The filter
   follows CasFilter in ffx_cas.h (GPUOpen-Effects/FidelityFX-CAS 9fabcc9,
   MIT, licenses/FidelityFX-CAS.txt) without scaling and with
   CAS_BETTER_DIAGONALS. */
#ifndef DOA2U_RECOMP_D3D_CAS_H
#define DOA2U_RECOMP_D3D_CAS_H

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>

/* HLSL for float4 outputPixel(float4 position) and applyGammaRamp(float4 c).
   Needs cbuffer RECOMP_OUTPUT_PASS_FIELDS laid out as RecompOutputPass. */
#define RECOMP_OUTPUT_PASS_FIELDS "uint4 ramp[64]; float4 output_pass; float4 output_origin; float4 output_hdr;"
#define RECOMP_GAMMA_RAMP_HLSL \
    "float rampValue(uint index, uint shift) {\n" \
    " return float((ramp[index >> 2][index & 3u] >> shift) & 255u) / 255.0; }\n" \
    "float rampSample(float x, uint shift) {\n" \
    " float pos = saturate(x) * 255.0;\n" \
    " uint lo = (uint)floor(pos);\n" \
    " uint hi = min(lo + 1u, 255u);\n" \
    " return lerp(rampValue(lo, shift), rampValue(hi, shift), pos - (float)lo); }\n" \
    "float3 rampSrgbToLinear(float3 c) {\n" \
    " c = max(c, 0.0);\n" \
    " return lerp(c / 12.92, pow(max((c + 0.055) / 1.055, 1.0e-6), 2.4), step(0.04045, c)); }\n" \
    "float3 rampLinearToSrgb(float3 c) {\n" \
    " c = saturate(c);\n" \
    " return lerp(12.92 * c, 1.055 * lerp(float3(0.0, 0.0, 0.0), pow(max(c, 1.0e-12), 1.0 / 2.4), step(1.0e-12, c)) - 0.055, step(0.0031308, c)); }\n" \
    "float4 applyGammaRamp(float4 c) {\n" \
    " if (output_pass.y != 0.0) {\n" \
    "  if (output_hdr.x > 1.0) {\n" \
    "   float h = output_hdr.x;\n" \
    "   float3 lin = lerp(float3(0.0, 0.0, 0.0), pow(max(c.rgb, 1.0e-12), 2.2), step(1.0e-12, c.rgb)) * h;\n" \
    "   float3 sdr = rampLinearToSrgb(lin);\n" \
    "   float3 mapped_sdr = rampSrgbToLinear(float3(rampSample(sdr.r, 0u), rampSample(sdr.g, 8u), rampSample(sdr.b, 16u)));\n" \
    "   float3 white_gain = rampSrgbToLinear(float3(rampValue(255u, 0u), rampValue(255u, 8u), rampValue(255u, 16u)));\n" \
    "   float3 lin_out = lerp(mapped_sdr, lin * white_gain, step(1.0, lin));\n" \
    "   float3 norm = saturate(lin_out / h);\n" \
    "   c.rgb = lerp(float3(0.0, 0.0, 0.0), pow(max(norm, 1.0e-12), 1.0 / 2.2), step(1.0e-12, norm));\n" \
    "  } else {\n" \
    "   c.rgb = float3(rampSample(c.r, 0u), rampSample(c.g, 8u), rampSample(c.b, 16u));\n" \
    "  }\n" \
    " }\n" \
    " return c; }\n"
#define RECOMP_OUTPUT_PASS_HLSL \
    RECOMP_GAMMA_RAMP_HLSL \
    "float3 casLoad(int2 p, int2 offset, int2 last) {\n" \
    " return pixels.Load(int3(clamp(p + offset, int2(0, 0), last), 0)).rgb; }\n" \
    "float4 outputPixel(float4 position) {\n" \
    " int2 p = int2(position.xy - output_origin.xy);\n" \
    " float4 c = pixels.Load(int3(p, 0));\n" \
    " if (output_pass.x != 0.0) {\n" \
    "  int2 last = int2(output_pass.zw);\n" \
    "  float3 a = casLoad(p, int2(-1, -1), last), b = casLoad(p, int2(0, -1), last);\n" \
    "  float3 cc = casLoad(p, int2(1, -1), last), d = casLoad(p, int2(-1, 0), last);\n" \
    "  float3 f = casLoad(p, int2(1, 0), last), g = casLoad(p, int2(-1, 1), last);\n" \
    "  float3 hh = casLoad(p, int2(0, 1), last), i = casLoad(p, int2(1, 1), last);\n" \
    "  float3 mn = min(min(min(d, c.rgb), min(f, b)), hh);\n" \
    "  float3 mx = max(max(max(d, c.rgb), max(f, b)), hh);\n" \
    "  mn += min(min(min(mn, a), min(cc, g)), i);\n" \
    "  mx += max(max(max(mx, a), max(cc, g)), i);\n" \
    "  float3 amp = sqrt(saturate(min(mn, 2.0 - mx) / max(mx, 1.0e-5)));\n" \
    "  float3 weight = amp * output_pass.x;\n" \
    "  c.rgb = saturate(((b + d + f + hh) * weight + c.rgb) / (1.0 + 4.0 * weight));\n" \
    " }\n" \
    " return applyGammaRamp(c); }\n"

/* The output pass's constants. The ramp packs one 0x00BBGGRR word per entry:
   SDL_GPU's Vulkan backend binds only 4 KiB of a uniform buffer. pass holds
   CAS's peak (0 for off), 1 to apply the ramp, and the picture's last column
   and row. origin holds the destination viewport origin (0, 0 for offscreen
   targets, or the letterbox/pillarbox offset when fused into swapchain present). */
struct RecompOutputPass {
    uint32_t ramp[256];
    float pass[4];
    float origin[4];
    float hdr[4];
};

/* CAS's peak weight for a sharpness from 0 to 1 (CasSetup); 0 turns it off. */
inline float recomp_cas_peak(float sharpness)
{
    if (!(sharpness > 0.0f)) return 0.0f;
    return -1.0f / (8.0f - 3.0f * (std::min)(sharpness, 1.0f));
}

/* Packs each channel's 0-1 value per entry into 0x00BBGGRR words. */
inline void recomp_pack_gamma_ramp(const float (&ramp)[256][4], uint32_t out[256])
{
    for (unsigned i = 0u; i < 256u; ++i) {
        uint32_t word = 0u;
        for (unsigned channel = 0u; channel < 3u; ++channel) {
            const float value = std::clamp(ramp[i][channel], 0.0f, 1.0f) * 255.0f + 0.5f;
            word |= static_cast<uint32_t>(value) << (channel * 8u);
        }
        out[i] = word;
    }
}

inline RecompOutputPass recomp_output_pass_packed(const uint32_t (&packed_ramp)[256], bool gamma,
    float sharpness, uint32_t width, uint32_t height, float origin_x = 0.0f, float origin_y = 0.0f,
    float hdr_headroom = 0.0f)
{
    RecompOutputPass constants{};
    std::memcpy(constants.ramp, packed_ramp, sizeof constants.ramp);
    constants.pass[0] = recomp_cas_peak(sharpness);
    constants.pass[1] = gamma ? 1.0f : 0.0f;
    constants.pass[2] = static_cast<float>(width) - 1.0f;
    constants.pass[3] = static_cast<float>(height) - 1.0f;
    constants.origin[0] = origin_x;
    constants.origin[1] = origin_y;
    constants.hdr[0] = hdr_headroom;
    return constants;
}

/* ramp holds each channel's 0-1 value per entry, as the presenters keep it. */
inline RecompOutputPass recomp_output_pass(const float (&ramp)[256][4], bool gamma, float sharpness,
    uint32_t width, uint32_t height, float origin_x = 0.0f, float origin_y = 0.0f)
{
    uint32_t packed[256];
    recomp_pack_gamma_ramp(ramp, packed);
    return recomp_output_pass_packed(packed, gamma, sharpness, width, height, origin_x, origin_y);
}

/* RECOMP_D3D_SHARPEN: CAS sharpness from 0 to 1; unset or 0 is off. */
inline float recomp_cas_env_sharpness()
{
    const char *value = std::getenv("RECOMP_D3D_SHARPEN");
    const float sharpness = value != nullptr ? std::strtof(value, nullptr) : 0.0f;
    return std::isfinite(sharpness) ? std::clamp(sharpness, 0.0f, 1.0f) : 0.0f;
}

#endif
