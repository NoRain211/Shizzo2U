// SPDX-License-Identifier: GPL-3.0-or-later
#include "d3d_draw_shader.h"
#include "d3d_vertex_program.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {

struct Viewport {
    float TopLeftX, TopLeftY, Width, Height, MinDepth, MaxDepth;
};

Viewport hostViewport(const RecompD3dDrawTargetState &target)
{
    return {target.viewport[0], target.viewport[1], target.viewport[2],
        target.viewport[3], target.viewport[4], target.viewport[5]};
}

/* Untransformed positions with a host-side world-view-projection composite.

   Vertex components other than position vary by FVF: this title draws both
   XYZ|NORMAL|TEX1 and XYZ|DIFFUSE|TEX1, whose texcoords sit at different
   offsets and whose colors come from different sources. One shader cannot
   serve both, so the shader is assembled per FVF from the decoded layout and
   cached with its matching input layout.

   Vertex color comes from the stream or the admitted fixed-function lighting
   path. Unsupported lighting configurations retain the earlier texture/normal
   fallback. Texture alpha remains independent of lit diffuse RGB. */
constexpr char kDrawProjectTexcoord[] = "    if (filter_texel.z > 2.5f) input.texcoord /= input.projected_q;\n";

constexpr char kDrawShaderPrologue[] =
    "cbuffer Transform : register(b0) {\n"
    "    row_major float4x4 wvp[4];\n"
    "    float4 draw_flags;\n"
    "    float4 blend_flags;\n"
    "    float4 texture_factor;\n"
    "    float4 lighting_flags;\n"
    "    float4 texture_flags;\n"
    "    float4 reflection_diffuse;\n"
    "    float4 reflection_flags;\n"
    "    float4 directional_flags;\n"
    "    float4 light_stage;\n"
    "    float4 filter_flags;\n"
    "    float4 filter_texel;\n"
    "    float4 filter_constants[4];\n"
    "    float4 bump_matrix[2];\n"
    "    float4 bump_fog;\n"
    "    float4 fog_color;\n"
    "    float4 reflection_stage2_flags;\n"
    "    float4 raster_bias;\n"
    "    float4 table_fog;\n"
    "    float4 table_fog_color;\n"
    "    float4 uv_clamp;\n"
    "    float4 taa_jitter;\n"
    "    float4 material_flags;\n"
    "}\n"
    "cbuffer ProgramConstants : register(b1) {\n"
    "    float4 vc[192];\n"
    "}\n"
    "cbuffer LightingConstants : register(b2) {\n"
    "    row_major float4x4 directional_normals[4];\n"
    "    row_major float4x4 light_world[4];\n"
    "    float4 directional_base;\n"
    "    float4 directional_material;\n"
    "    float4 directional_directions[8];\n"
    "    float4 directional_colors[8];\n"
    "    float4 light_positions[8];\n"
    "    float4 light_attenuation[8];\n"
    "    float4 light_ambient[8];\n"
    "    float4 light_specular[8];\n"
    "    float4 light_view;\n"
    "    float4 light_eye_pos;\n"
    "    row_major float4x4 shadow_light_vp;\n"
    "    float4 shadow_params;\n"
    "    float4 shadow_sun;\n"
    "}\n"
    "cbuffer ExtraTransform : register(b3) {\n"
    "    row_major float4x4 reflection_world_view;\n"
    "    row_major float4x4 reflection_normal;\n"
    "    row_major float4x4 reflection_transform;\n"
    "    row_major float4x4 reflection_transform1;\n"
    "    row_major float4x4 reflection_blend_world_view[3];\n"
    "    row_major float4x4 reflection_blend_normal[3];\n"
    "    row_major float4x4 reflection_transform2;\n"
    "    row_major float4x4 projected_transform[3];\n"
    "    float4 projected_stages;\n"
    "    float4 projected_slots;\n"
    "}\n"
    "Texture2D guest_texture : register(t0);\n"
    "Texture3D guest_volume : register(t3);\n"
    "SamplerState guest_sampler : register(s0);\n"
    "Texture2D alpha_mask : register(t1);\n"
    "SamplerState mask_sampler : register(s1);\n"
    "Texture2D bump_map : register(t2);\n"
    "SamplerState bump_sampler : register(s2);\n"
    "Texture2D pack_normal : register(t4);\n"
    "Texture2D pack_material : register(t5);\n"
    "Texture2D pack_emissive : register(t6);\n"
    "Texture2D<float> shadow_map : register(t7);\n"
    "SamplerState shadow_sampler : register(s3);\n"
    /* A 2D draw samples only inside its own piece of the texture sheet. */
    "float2 clamp_uv(float2 uv) { return uv_clamp.z >= uv_clamp.x ? clamp(uv, uv_clamp.xy, uv_clamp.zw) : uv; }\n";

/* Builds the draw shader for one decoded vertex layout. Only the components
   the layout actually carries appear in VSIn, so the input layout and the
   shader signature always agree. */
int buildDrawShaderSource(
    const RecompD3dVertexLayout &layout,
    char *out,
    size_t out_size, bool coverage_only, bool alpha_discard,
    bool has_program, bool projected_stages)
{
    const bool has_normal =
        layout.normal_offset != RECOMP_D3D_FVF_ABSENT;
    const bool has_diffuse =
        layout.diffuse_offset != RECOMP_D3D_FVF_ABSENT;
    const bool has_texcoord =
        layout.texcoord_offset != RECOMP_D3D_FVF_ABSENT;
    const bool has_lit = !has_program && recomp_d3d_draw_lit_layout(layout);
    const bool has_texgen = has_texcoord && !layout.pretransformed && !has_program;
    const bool has_refl = has_texcoord || has_program;
    const bool has_table_fog = !has_program;
    const bool four_coords = layout.texcoord_count == 4u;
    const char *extra_coords = four_coords
        ? "    float2 texcoord1 : TEXCOORD1;\n"
          "    float2 texcoord2 : TEXCOORD2;\n"
          "    float2 texcoord3 : TEXCOORD3;\n"
        : layout.texcoord_count == 2u ? "    float2 texcoord1 : TEXCOORD1;\n" : "";

    char position[768];
    if (layout.pretransformed) {
        /* The SDK's passthrough program (0x353240) never divides X, Y or Z by RHW, so RHW 0
           still draws: Tengu's season change (0x1df650) reveals the next ground that way. */
        std::snprintf(position, sizeof position,
            "    output.position = mul(float4(input.position.xyz, 1.0f), wvp[0]) /\n"
            "        (input.position.w == 0.0f ? 1.0f : input.position.w);\n");
    } else if (layout.blend_weight_count != 0u) {
        std::snprintf(position, sizeof position,
            "    if (blend_flags.x > 0.5f) {\n"
            "    output.position = float4(0, 0, 0, 0);\n"
            "    float remainder = 1.0f;\n"
            "    [unroll] for (uint i = 0; i < %u; ++i) {\n"
            "        output.position += input.weights[i] * mul(float4(input.position, 1), wvp[i]);\n"
            "        remainder -= input.weights[i];\n"
            "    }\n"
            "    output.position += remainder * mul(float4(input.position, 1), wvp[%u]);\n"
            "    } else { output.position = mul(float4(input.position, 1), wvp[0]); }\n",
            layout.blend_weight_count, layout.blend_weight_count);
    } else {
        std::snprintf(position, sizeof position,
            "    output.position = mul(float4(input.position, 1.0f), wvp[0]);\n");
    }
    if (coverage_only) {
        return std::snprintf(out, out_size,
            "%sstruct VSIn { float3 position : POSITION; %s };\n"
            "struct VSOut { float4 position : SV_POSITION; };\n"
            "VSOut vs_main(VSIn input) { VSOut output;\n%s return output; }\n"
            "float4 ps_main(VSOut input) : SV_TARGET { return 0; }\n",
            kDrawShaderPrologue,
            layout.blend_weight_count ? "float3 weights : BLENDWEIGHT;" : "", position);
    }
    return std::snprintf(
        out,
        out_size,
        "%s"
        "struct VSIn {\n"
        "    %s position : POSITION;\n"
        "%s%s%s%s%s"
        "};\n"
        "struct VSOut {\n"
        "    float4 position : SV_POSITION;\n"
        "    float4 color : COLOR0;\n"
        "    float2 texcoord : TEXCOORD0;\n"
        "%s%s%s%s%s%s%s"
        "%s"
        "};\n"
        "VSOut vs_main(VSIn input) {\n"
        "    VSOut output = (VSOut)0;\n"
        "%s"
        "%s"
        "%s"
        "%s"
        "%s"
        "%s"
        "%s"
        /* Planar eye depth for table fog, from clip w. */
        "%s"
        "    return output;\n"
        "}\n"
        "float4 ps_main(VSOut input) : SV_TARGET {\n"
        /* Projective texgen divides after interpolation, as NV2A does. */
        "%s"
        "    float4 shaded = input.color;\n"
        "    if (reflection_flags.x > 0.5f) {\n"
        "        float4 diffuse = %s;\n"
        "        if (directional_flags.x > 0.5f) diffuse.rgb = input.color.rgb;\n"
        "        float4 base = guest_texture.Sample(guest_sampler, input.texcoord);\n"
        "%s"
        "        base.a *= diffuse.a;\n"
        "        float4 env = alpha_mask.Sample(mask_sampler, %s);\n"
        "%s"
        /* w: bit 0 premultiplied blend, bit 1 stage-2 pass-through (no diffuse),
           bit 2 color-only blend (stage-1 alpha keeps CURRENT). */
        "        shaded = (fmod(reflection_flags.w, 2.0f) > 0.5f\n"
        "            ? saturate(env + base * (1.0f - env.a)) : lerp(base, env, env.a));\n"
        "        if (reflection_flags.w > 3.5f) shaded.a = base.a;\n"
        "        if (reflection_stage2_flags.x > 0.5f) {\n"
        "            float4 third = bump_map.Sample(bump_sampler, %s);\n"
        "            shaded = lerp(shaded, third, third.a);\n"
        "        }\n"
        "        shaded *= fmod(reflection_flags.w, 4.0f) > 1.5f ? 1.0f : diffuse;\n"
        "    } else\n"
        "%s"
        "    if (blend_flags.y == 1.0f) {\n"
        "        shaded = texture_factor;\n"
        "    } else if (draw_flags.x > 0.5f) {\n"
        "        float4 sampled = reflection_stage2_flags.z > 0.5f\n"
        "            ? guest_volume.Sample(guest_sampler, float3(input.texcoord, %s))\n"
        "            : guest_texture.Sample(guest_sampler, clamp_uv(input.texcoord * texture_flags.xy));\n"
        "%s"
        "        if (lighting_flags.y > 0.5f) sampled.rgb = 1.0f;\n"
        "        shaded %s sampled;\n"
        "        if (directional_flags.w > 0.5f) {\n"
        "            shaded.rgb = (light_stage.x > 0.5f ? sampled.rgb : 1.0f) *\n"
        "                (light_stage.y > 1.5f ? texture_factor.rgb : light_stage.y > 0.5f ? input.color.rgb : 1.0f);\n"
        "            shaded.a = (light_stage.z > 0.5f ? sampled.a : 1.0f) *\n"
        "                (light_stage.w > 1.5f ? texture_factor.a : light_stage.w > 0.5f ? input.color.a : 1.0f);\n"
        "        } else if (directional_flags.x > 0.5f) shaded.rgb *= input.color.rgb;\n"
        "        if (lighting_flags.x > 0.5f) shaded.rgb = 0.0f;\n"
        "        shaded.a = blend_flags.w > 2.5f ? input.color.a\n"
            "            : blend_flags.w > 1.5f ? sampled.a\n"
            "            : blend_flags.w > 0.5f ? blend_flags.z : shaded.a * blend_flags.z;\n"
        "        if (blend_flags.y > 5.5f) shaded.rgb = saturate(4.0f * shaded.rgb * texture_factor.rgb);\n"
        "        else if (blend_flags.y > 4.5f) shaded.rgb *= texture_factor.rgb;\n"
        "        else if (blend_flags.y > 3.5f) shaded.a *= texture_factor.a;\n"
        "        else if (blend_flags.y > 2.5f) shaded.rgb = saturate(2.0f * shaded.rgb * texture_factor.rgb);\n"
        "        else if (blend_flags.y > 1.5f) shaded *= texture_factor;\n"
        "    }\n"
        /* Projected ADD stages (0x257ee0) precede the final combiner's specular. */
        "%s"
        /* Fixed function adds specular after the texture stages, textured or not. */
        "%s"
        /* Optional texture pack emissive sidecar (t6) adds glow after lighting. */
        "    if (material_flags.z > 0.5f) {\n"
        "        shaded.rgb = saturate(shaded.rgb + pack_emissive.Sample(guest_sampler, clamp_uv(input.texcoord * texture_flags.xy)).rgb);\n"
        "    }\n"
        /* A stage-1 mask; z 2 adds its ALPHAKILL, z 3 only kills, and z 4
           multiplies at transformed UV0. */
        "    if (reflection_flags.z > 0.5f) {\n"
        "        float mask = alpha_mask.SampleBias(mask_sampler, %s, reflection_flags.w).a;\n"
        "%s"
        "        if (reflection_flags.z < 2.5f || reflection_flags.z > 3.5f) shaded.a *= mask;\n"
        "    }\n"
        /* Table fog per pixel: x 1 linear, 2 exp, 3 exp2; y end or density, z 1/(end - start). */
        "%s"
        /* NV2A compares rounded 8-bit alpha. Function values follow
           RecompD3dCompareFunc, from NEVER (0) to ALWAYS (7). */
        "%s"
        "    return shaded;\n"
        "}\n",
        kDrawShaderPrologue,
        layout.pretransformed ? "float4" : "float3",
        layout.blend_weight_count ? "    float3 weights : BLENDWEIGHT;\n" : "",
        has_normal ? "    float3 normal : NORMAL;\n" : "",
        has_diffuse ? "    float4 diffuse : COLOR0;\n" : "",
        has_texcoord ? "    float2 texcoord : TEXCOORD0;\n" : "",
        extra_coords,
        has_texgen ? "    float volume_coord : TEXCOORD11;\n" : "",
        has_refl ? "    float2 reflection_coord : TEXCOORD4;\n" : "",
        has_lit ? "    float3 lit_specular : TEXCOORD6;\n" : "",
        has_texgen ? "    float projected_q : TEXCOORD7;\n" : "",
        has_texgen ? "    float2 reflection_coord2 : TEXCOORD10;\n" : "",
        projected_stages ? "    float3 projected_eye : TEXCOORD12;\n" : "",
        has_table_fog ? "    float table_fog : TEXCOORD13;\n" : "",
        extra_coords,
        position,
        /* Guest vertex color when the stream has one; otherwise the normal
           stands in so surfaces remain distinguishable. */
        has_diffuse
            ? "    output.color = input.diffuse;\n"
            : (has_normal
                   ? "    output.color = "
                     "float4(abs(normalize(input.normal)), 1.0f);\n"
                   : "    output.color = float4(0.75f, 0.75f, 0.78f, 1.0f);\n"),
        has_texcoord
            ? "    output.texcoord = input.texcoord;\n"
            : "    output.texcoord = float2(0.0f, 0.0f);\n",
        four_coords
            ? "    output.texcoord1 = input.texcoord1;\n"
              "    output.texcoord2 = input.texcoord2;\n"
              "    output.texcoord3 = input.texcoord3;\n"
            : layout.texcoord_count == 2u ? "    output.texcoord1 = input.texcoord1;\n" : "",
        has_refl ? "    output.reflection_coord = float2(0, 0);\n" : "",
        /* z 3: a kill-only stage-1 mask reads UV0; z 4 reads UV0 through TEXTURE1 (COUNT2). */
        layout.texcoord_count == 2u
            ? "    if (reflection_flags.z > 0.5f) output.reflection_coord = reflection_flags.z > 3.5f\n"
              "        ? mul(float4(input.texcoord, 1, 0), reflection_transform1).xy\n"
              "        : reflection_flags.z > 2.5f ? input.texcoord : input.texcoord1;\n"
            : has_texcoord ? "    if (reflection_flags.z > 2.5f) output.reflection_coord = reflection_flags.z > 3.5f\n"
                             "        ? mul(float4(input.texcoord, 1, 0), reflection_transform1).xy : input.texcoord;\n" : "",
        has_texgen
            ? (has_normal
                /* Mesh-UV reflections (x == 2) may pair with stage-0 texgen. */
                ? (projected_stages
                    ? "    if (reflection_flags.x > 1.5f) output.reflection_coord = input.texcoord;\n"
                      "    if (reflection_stage2_flags.w > 0.5f) output.reflection_coord2 = input.texcoord;\n"
                      "    if (abs(filter_texel.z - 2.0f) < 0.5f) {\n"
                      "        float3 uv = mul(float4(input.texcoord, 1, 0), reflection_transform).xyz;\n"
                      "        output.texcoord = uv.xy; output.volume_coord = uv.z;\n"
                      "    }\n"
                      "    if (filter_texel.z > 2.5f) {\n"
                      "        float3 g = mul(mul(float4(input.position, 1), reflection_world_view), reflection_transform).xyz;\n"
                      "        output.texcoord = g.xy;\n"
                      "        output.volume_coord = g.z;\n"
                      "        output.projected_q = reflection_stage2_flags.z > 0.5f ? 1.0f : g.z;\n"
                      "        output.projected_eye = mul(float4(input.position, 1), reflection_world_view).xyz;\n"
                      "    }\n"
                      "    if (abs(reflection_flags.x - 1.0f) < 0.5f || abs(filter_texel.z - 1.0f) < 0.5f ||\n"
                      "        (reflection_stage2_flags.x > 0.5f && reflection_stage2_flags.w < 0.5f)) {\n"
                      "        float3 eye = mul(float4(input.position, 1), reflection_world_view).xyz;\n"
                      "        float3 n = mul(float4(input.normal, 0), reflection_normal).xyz;\n"
                      "        if (reflection_flags.y > 0.5f) n = normalize(n);\n"
                      "        float3 r = reflect(normalize(eye), n);\n"
                      "        float2 generated = mul(float4(r, 1), reflection_transform).xy;\n"
                      "        if (reflection_stage2_flags.x > 0.5f && reflection_stage2_flags.w < 0.5f)\n"
                      "            output.reflection_coord2 = mul(float4(r, 1), reflection_transform2).xy;\n"
                      "        if (filter_texel.z > 0.5f) output.texcoord = generated;\n"
                      "        if (abs(reflection_flags.x - 1.0f) < 0.5f) output.reflection_coord = filter_texel.z > 0.5f\n"
                      "            ? mul(float4(r, 1), reflection_transform1).xy : generated;\n"
                      "    }\n"
                    : "    if (reflection_flags.x > 1.5f) output.reflection_coord = input.texcoord;\n"
                      "    if (reflection_stage2_flags.w > 0.5f) output.reflection_coord2 = input.texcoord;\n"
                      "    if (abs(filter_texel.z - 2.0f) < 0.5f) {\n"
                      "        float3 uv = mul(float4(input.texcoord, 1, 0), reflection_transform).xyz;\n"
                      "        output.texcoord = uv.xy; output.volume_coord = uv.z;\n"
                      "    }\n"
                      "    if (filter_texel.z > 2.5f) {\n"
                      "        float3 g = mul(mul(float4(input.position, 1), reflection_world_view), reflection_transform).xyz;\n"
                      "        output.texcoord = g.xy;\n"
                      "        output.volume_coord = g.z;\n"
                      "        output.projected_q = reflection_stage2_flags.z > 0.5f ? 1.0f : g.z;\n"
                      "    }\n"
                      "    if (abs(reflection_flags.x - 1.0f) < 0.5f || abs(filter_texel.z - 1.0f) < 0.5f ||\n"
                      "        (reflection_stage2_flags.x > 0.5f && reflection_stage2_flags.w < 0.5f)) {\n"
                      "        float3 eye = mul(float4(input.position, 1), reflection_world_view).xyz;\n"
                      "        float3 n = mul(float4(input.normal, 0), reflection_normal).xyz;\n"
                      "        if (reflection_flags.y > 0.5f) n = normalize(n);\n"
                      "        float3 r = reflect(normalize(eye), n);\n"
                      "        float2 generated = mul(float4(r, 1), reflection_transform).xy;\n"
                      "        if (reflection_stage2_flags.x > 0.5f && reflection_stage2_flags.w < 0.5f)\n"
                      "            output.reflection_coord2 = mul(float4(r, 1), reflection_transform2).xy;\n"
                      "        if (filter_texel.z > 0.5f) output.texcoord = generated;\n"
                      "        if (abs(reflection_flags.x - 1.0f) < 0.5f) output.reflection_coord = filter_texel.z > 0.5f\n"
                      "            ? mul(float4(r, 1), reflection_transform1).xy : generated;\n"
                      "    }\n")
                /* shortcut: without a normal stream NV2A reads a zero inline normal, so
                   r is the eye direction; check the inline register if env maps look wrong. */
                : (projected_stages
                    ? "    if (reflection_flags.x > 1.5f) output.reflection_coord = input.texcoord;\n"
                      "    if (reflection_stage2_flags.w > 0.5f) output.reflection_coord2 = input.texcoord;\n"
                      "    if (abs(filter_texel.z - 2.0f) < 0.5f) {\n"
                      "        float3 uv = mul(float4(input.texcoord, 1, 0), reflection_transform).xyz;\n"
                      "        output.texcoord = uv.xy; output.volume_coord = uv.z;\n"
                      "    }\n"
                      "    if (filter_texel.z > 2.5f) {\n"
                      "        float3 g = mul(mul(float4(input.position, 1), reflection_world_view), reflection_transform).xyz;\n"
                      "        output.texcoord = g.xy;\n"
                      "        output.volume_coord = g.z;\n"
                      "        output.projected_q = reflection_stage2_flags.z > 0.5f ? 1.0f : g.z;\n"
                      "        output.projected_eye = mul(float4(input.position, 1), reflection_world_view).xyz;\n"
                      "    }\n"
                      "    if (abs(reflection_flags.x - 1.0f) < 0.5f || abs(filter_texel.z - 1.0f) < 0.5f ||\n"
                      "        (reflection_stage2_flags.x > 0.5f && reflection_stage2_flags.w < 0.5f)) {\n"
                      "        float3 eye = mul(float4(input.position, 1), reflection_world_view).xyz;\n"
                      "        float3 r = normalize(eye);\n"
                      "        float2 generated = mul(float4(r, 1), reflection_transform).xy;\n"
                      "        if (reflection_stage2_flags.x > 0.5f && reflection_stage2_flags.w < 0.5f)\n"
                      "            output.reflection_coord2 = mul(float4(r, 1), reflection_transform2).xy;\n"
                      "        if (filter_texel.z > 0.5f) output.texcoord = generated;\n"
                      "        if (abs(reflection_flags.x - 1.0f) < 0.5f) output.reflection_coord = filter_texel.z > 0.5f\n"
                      "            ? mul(float4(r, 1), reflection_transform1).xy : generated;\n"
                      "    }\n"
                    : "    if (reflection_flags.x > 1.5f) output.reflection_coord = input.texcoord;\n"
                      "    if (reflection_stage2_flags.w > 0.5f) output.reflection_coord2 = input.texcoord;\n"
                      "    if (abs(filter_texel.z - 2.0f) < 0.5f) {\n"
                      "        float3 uv = mul(float4(input.texcoord, 1, 0), reflection_transform).xyz;\n"
                      "        output.texcoord = uv.xy; output.volume_coord = uv.z;\n"
                      "    }\n"
                      "    if (filter_texel.z > 2.5f) {\n"
                      "        float3 g = mul(mul(float4(input.position, 1), reflection_world_view), reflection_transform).xyz;\n"
                      "        output.texcoord = g.xy;\n"
                      "        output.volume_coord = g.z;\n"
                      "        output.projected_q = reflection_stage2_flags.z > 0.5f ? 1.0f : g.z;\n"
                      "    }\n"
                      "    if (abs(reflection_flags.x - 1.0f) < 0.5f || abs(filter_texel.z - 1.0f) < 0.5f ||\n"
                      "        (reflection_stage2_flags.x > 0.5f && reflection_stage2_flags.w < 0.5f)) {\n"
                      "        float3 eye = mul(float4(input.position, 1), reflection_world_view).xyz;\n"
                      "        float3 r = normalize(eye);\n"
                      "        float2 generated = mul(float4(r, 1), reflection_transform).xy;\n"
                      "        if (reflection_stage2_flags.x > 0.5f && reflection_stage2_flags.w < 0.5f)\n"
                      "            output.reflection_coord2 = mul(float4(r, 1), reflection_transform2).xy;\n"
                      "        if (filter_texel.z > 0.5f) output.texcoord = generated;\n"
                      "        if (abs(reflection_flags.x - 1.0f) < 0.5f) output.reflection_coord = filter_texel.z > 0.5f\n"
                      "            ? mul(float4(r, 1), reflection_transform1).xy : generated;\n"
                      "    }\n"))
            : "",
        has_table_fog ? "    output.table_fog = output.position.w * table_fog.w + table_fog_color.w;\n" : "",
        has_texgen ? kDrawProjectTexcoord : "",
        has_diffuse ? "input.color" : "reflection_diffuse",
        alpha_discard ? "        if (filter_flags.w > 0.5f && base.a == 0.0f) discard;\n" : "",
        has_refl ? "input.reflection_coord" : "float2(0, 0)",
        alpha_discard ? "        if (reflection_stage2_flags.y > 0.5f && env.a == 0.0f) discard;\n" : "",
        has_texgen ? "input.reflection_coord2" : "float2(0, 0)",
        four_coords
            /* MINUS1_TO_1_D3D maps a texel byte b to (b - 128) / 127. */
            ? "    if (filter_texel.w > 0.5f) {\n"
              "        float3 n = (round(alpha_mask.Sample(mask_sampler, input.texcoord).rgb * 255.0f) - 128.0f) / 127.0f;\n"
              "        float2 st = float2(dot(float3(input.texcoord1, input.texcoord2.x), n),\n"
              "            dot(float3(input.texcoord2.y, input.texcoord3), n));\n"
              "        shaded = guest_texture.Sample(guest_sampler, st * texture_flags.xy);\n"
              "    } else if (texture_flags.z > 0.5f) {\n"
              "        float4 t0 = guest_texture.Sample(guest_sampler, input.texcoord * texture_flags.xy);\n"
              "        float4 t1 = guest_texture.Sample(guest_sampler, input.texcoord1 * texture_flags.xy);\n"
              "        float4 t2 = guest_texture.Sample(guest_sampler, input.texcoord2 * texture_flags.xy);\n"
              "        float4 t3 = guest_texture.Sample(guest_sampler, input.texcoord3 * texture_flags.xy);\n"
              "        shaded = saturate(filter_flags.z *\n"
              "            (saturate(filter_flags.y * (filter_constants[0] * t0 + filter_constants[1] * t1))\n"
              "           + saturate(filter_flags.y * (filter_constants[2] * t2 + filter_constants[3] * t3))));\n"
              "    } else\n"
            : layout.texcoord_count == 2u
            ? "    if (texture_flags.w > 0.5f) {\n"
              "        float3 rgb = guest_texture.Sample(guest_sampler, input.texcoord1 * texture_flags.xy).rgb;\n"
              "        float alpha = alpha_mask.Sample(mask_sampler, input.texcoord * lighting_flags.zw).a;\n"
              "        shaded = input.color * float4(rgb, alpha);\n"
              "    } else\n"
            : has_texcoord
            /* NV2A Gaussian-cubic: nine taps at one guest texel, 1-2-1 weights.
               When the scaled back buffer carries a mip chain, sample the matching
               box-averaged mip level (~9 taps at 4K instead of 270); fall back to
               explicit level-0 box averaging on single-level textures. */
            ? "    if (filter_flags.x > 1.5f) {\n"
              "        float l = dot(guest_texture.Sample(guest_sampler, input.texcoord * texture_flags.xy).rgb,\n"
              "            filter_constants[0].rgb);\n"
              "        shaded = saturate(filter_constants[1] * clamp(l, -1.0f, 1.0f));\n"
              "    } else if (filter_flags.x > 0.5f) {\n"
              "        float2 uv = input.texcoord * texture_flags.xy;\n"
              "        float tw, th, levels;\n"
              "        guest_texture.GetDimensions(0, tw, th, levels);\n"
              "        float2 ratio = float2(tw, th) * filter_texel.xy;\n"
              "        float mip = levels > 1.5f ? clamp(floor(log2(max(min(ratio.x, ratio.y), 1.0f))), 0.0f, levels - 1.0f) : 0.0f;\n"
              "        float2 rem = ratio * exp2(-mip);\n"
              "        int2 n = levels > 1.5f\n"
              "            ? clamp(int2(round(rem)), 1, 8)\n"
              "            : clamp(int2(ceil(ratio - 0.01f)), 1, 8);\n"
              "        float4 t0 = 0.0f;\n"
              "        [unroll] for (int y = -1; y <= 1; ++y)\n"
              "            [unroll] for (int x = -1; x <= 1; ++x)\n"
              "                [loop] for (int j = 0; j < n.y; ++j)\n"
              "                    [loop] for (int i = 0; i < n.x; ++i)\n"
              "                        t0 += (2 - abs(x)) * (2 - abs(y)) / (16.0f * n.x * n.y) *\n"
              "                            guest_texture.SampleLevel(guest_sampler, uv + (float2(x, y) +\n"
              "                                (float2(i, j) + 0.5f) / float2(n) - 0.5f) * filter_texel.xy, mip);\n"
              "        shaded = saturate(2.0f * (t0 - filter_constants[0]) - 1.0f);\n"
              "    } else\n" : "",
        has_texgen ? "input.volume_coord" : "0.0f",
        alpha_discard ? "        if (filter_flags.w > 0.5f && sampled.a == 0.0f) discard;\n" : "",
        /* The fixed-function diffuse default is white. Preserve texture alpha
           before the shared alpha test and SRC_ALPHA blending. */
        has_diffuse ? "*=" : "=",
        projected_stages
            ? "    if (projected_stages.x > 0.5f) {\n"
              "        [unroll] for (uint i = 0; i < 3; ++i) {\n"
              "            float slot = projected_slots[i];\n"
              "            if (i >= (uint)projected_stages.x || slot < -0.5f) continue;\n"
              "            float3 g = mul(float4(input.projected_eye, 1), projected_transform[i]).xyz;\n"
              "            float2 uv = g.xy / g.z;\n"
              "            float4 t;\n"
              "            if (slot < 0.5f) t = guest_texture.Sample(guest_sampler, uv);\n"
              "            else if (slot < 1.5f) t = alpha_mask.Sample(mask_sampler, uv);\n"
              "            else t = bump_map.Sample(bump_sampler, uv);\n"
              "            shaded.rgb = saturate(shaded.rgb + t.rgb);\n"
              "        }\n"
              "    }\n"
            : "",
        has_lit ? "    if (directional_flags.w > 0.5f) shaded.rgb += input.lit_specular;\n" : "",
        has_refl ? "input.reflection_coord" : "float2(0, 0)",
        alpha_discard ? "        if (reflection_flags.z > 1.5f && reflection_flags.z < 3.5f && mask == 0.0f) discard;\n" : "",
        has_table_fog
            ? "    if (table_fog.x > 0.5f) {\n"
              "        float d = max(input.table_fog, 0.0f);\n"
              "        float f = table_fog.x < 1.5f ? (table_fog.y - d) * table_fog.z\n"
              "            : table_fog.x < 2.5f ? exp(-d * table_fog.y) : exp(-d * d * table_fog.y * table_fog.y);\n"
              "        shaded.rgb = lerp(table_fog_color.rgb, shaded.rgb, saturate(f));\n"
              "    }\n"
            : "",
        alpha_discard
            ? "    if (draw_flags.y > 0.5f) {\n"
              "        float alpha = round(saturate(shaded.a) * 255.0f);\n"
              "        float ref = draw_flags.w;\n"
              "        int func = (int)draw_flags.z;\n"
              "        bool alpha_pass = func == 7 ||\n"
              "            (func == 1 && alpha < ref) ||\n"
              "            (func == 2 && alpha == ref) ||\n"
              "            (func == 3 && alpha <= ref) ||\n"
              "            (func == 4 && alpha > ref) ||\n"
              "            (func == 5 && alpha != ref) ||\n"
              "            (func == 6 && alpha >= ref);\n"
              "        if (!alpha_pass) discard;\n"
              "    }\n"
            : "");
}

/* Per-pixel lighting (raster_bias.w == 1) reruns Xbox lights on the
   interpolated normal; Realistic mode (raster_bias.w > 1.5) adds linear-space
   wrap diffuse, hemisphere ambient fill, local-viewer GGX/Fresnel specular,
   and soft filmic highlight roll-off. */
/* recomp_char_shadow samples the forward shadow map (d3d_shadow.h) on the smooth
   interpolated normal, so a lit fighter never takes the flat screen-space pass;
   the minimum clearance (~27 cm) keeps limbs and pose lag from self-shadowing. */
constexpr char kDrawLightFunctions[] =
    "float recompShadowMapAt(float2 uv) { return shadow_map.SampleLevel(shadow_sampler, uv, 0.0f).x; }\n"
    RECOMP_SHADOW_PCF_HLSL
    "float recomp_char_shadow(float3 smooth_n, float3 world_pos) {\n"
    "        if (shadow_params.x < 0.5f) return 1.0f;\n"
    "        float3 sp = world_pos + smooth_n * (shadow_params.z * 3.0f) + shadow_sun.xyz * (shadow_params.z * 4.0f);\n"
    "        float4 lp = mul(float4(sp, 1.0f), shadow_light_vp);\n"
    "        float2 suv = lp.xy * float2(0.5f, -0.5f) + 0.5f;\n"
    "        if (suv.x <= 0.0f || suv.x >= 1.0f || suv.y <= 0.0f || suv.y >= 1.0f || lp.z <= 0.0f || lp.z >= 1.0f) return 1.0f;\n"
    "        float edge = saturate(min(min(suv.x, 1.0f - suv.x), min(suv.y, 1.0f - suv.y)) * 8.0f);\n"
    "        float bias = max(0.0038f, shadow_params.z * 5.0f * shadow_params.w);\n"
    "        float occ = recompShadowOcclusion(suv, lp.z - bias, shadow_params.y);\n"
    "        return 1.0f - occ * edge;\n"
    "}\n"
    /* Only the sun's diffuse and specular dim in shadow; ambient and fill stay. */
    "float recomp_sun_scale(float3 l, float is_point, float sun_vis) {\n"
    "        return is_point < 0.5f && dot(l, shadow_sun.xyz) > 0.85f * length(l) ? lerp(shadow_sun.w, 1.0f, sun_vis) : 1.0f;\n"
    "}\n"
    "void fixed_lights(float3 n, float3 world_pos, float sun_vis, out float3 rgb, out float3 spec) {\n"
    "        rgb=directional_base.rgb; spec=0;\n"
    "        uint count=(uint)directional_flags.z;\n"
    "        bool want_spec=light_view.w > 0;\n"
    "        for (uint i=0; i<count; ++i) {\n"
    "            float3 l = directional_directions[i].xyz; float atten = 1;\n"
    "            if (light_positions[i].w > 0.5f) {\n"
    "                l = light_positions[i].xyz - world_pos;\n"
    "                float d2 = dot(l, l);\n"
    "                float d = sqrt(d2);\n"
    "                float denominator = dot(light_attenuation[i].xyz,float3(1,d,d2));\n"
    "                atten = d <= light_attenuation[i].w && denominator > 0 ? rcp(denominator) : 0;\n"
    "                l = d > 0 ? l * rcp(d) : float3(0,0,0);\n"
    "            }\n"
    "            float ndl = dot(n,l);\n"
    "            float sun_k = recomp_sun_scale(l, light_positions[i].w, sun_vis);\n"
    "            rgb += (directional_material.rgb * directional_colors[i].rgb * max(0.0f,ndl) * sun_k + light_ambient[i].rgb) * atten;\n"
    "            if (want_spec && ndl > 0.0f && any(light_specular[i].rgb > 0.0f)) {\n"
    "                float3 h = l + light_view.xyz;\n"
    "                float h2 = dot(h, h);\n"
    "                float ndh = h2 > 0.0f ? dot(n, h) * rsqrt(h2) : 0.0f;\n"
    "                if (ndh > 0.0f) spec += atten*sun_k*light_specular[i].rgb*pow(ndh,light_view.w);\n"
    "            }\n"
    "        }\n"
    "}\n"
    "float3 rl_to_lin(float3 c) { float3 m = max(c, 0.0f); return m * m; }\n"
    "float3 rl_to_srgb(float3 c) { return sqrt(max(c, 0.0f)); }\n"
    "float3 rl_filmic(float3 x) { return saturate((x * (2.51f * x + 0.03f)) / (x * (2.43f * x + 0.59f) + 0.14f)); }\n"
    "void realistic_lights(float3 n_in, float3 world_pos, float3 mat_p, float sun_vis, out float3 rgb, out float3 spec) {\n"
    "        float n_len = length(n_in);\n"
    "        float3 n = n_len > 1e-6f ? n_in / n_len : float3(0, 1, 0);\n"
    "        float3 v = light_eye_pos.w > 0.5f ? light_eye_pos.xyz - world_pos : light_view.xyz;\n"
    "        float v2 = dot(v, v);\n"
    "        v = v2 > 1e-8f ? v * rsqrt(v2) : float3(0, 0, 1);\n"
    "        float ndv = saturate(dot(n, v));\n"
    "        float mat_ao = mat_p.x;\n"
    "        float metallic = mat_p.z;\n"
    "        float3 hemi = lerp(float3(0.94f, 0.90f, 0.86f), float3(0.96f, 0.99f, 1.05f), n.y * 0.5f + 0.5f);\n"
    "        float3 amb_lin = rl_to_lin(directional_base.rgb) * hemi * mat_ao;\n"
    "        float3 mat_lin = rl_to_lin(directional_material.rgb);\n"
    "        float3 diff_lin = amb_lin;\n"
    "        float3 spec_lin = 0.0f;\n"
    "        uint count = (uint)directional_flags.z;\n"
    "        bool want_spec = light_view.w > 0.0f;\n"
    "        float rough = mat_p.y >= 0.0f ? mat_p.y\n"
    "            : (want_spec ? clamp(sqrt(2.0f / (light_view.w + 2.0f)), 0.12f, 0.92f) : 0.65f);\n"
    "        float a = rough * rough;\n"
    "        float a2 = a * a;\n"
    "        float F0 = lerp(0.04f, 0.85f, metallic);\n"
    "        float fresnel_rim = pow(1.0f - ndv, 4.0f);\n"
    "        for (uint i = 0; i < count; ++i) {\n"
    "            float3 l = directional_directions[i].xyz;\n"
    "            float atten = 1.0f;\n"
    "            if (light_positions[i].w > 0.5f) {\n"
    "                l = light_positions[i].xyz - world_pos;\n"
    "                float d2 = dot(l, l);\n"
    "                float d = sqrt(d2);\n"
    "                float denom = dot(light_attenuation[i].xyz, float3(1, d, d2));\n"
    "                atten = d <= light_attenuation[i].w && denom > 0.0f ? rcp(denom) : 0.0f;\n"
    "                l = d > 0.0f ? l * rcp(d) : float3(0, 0, 0);\n"
    "            }\n"
    "            float raw_ndl = dot(n, l);\n"
    "            float wrap_ndl = saturate((raw_ndl + 0.12f) / 1.12f);\n"
    "            float ndl = saturate(raw_ndl);\n"
    "            float3 lc = rl_to_lin(directional_colors[i].rgb);\n"
    "            float sun_k = recomp_sun_scale(l, light_positions[i].w, sun_vis);\n"
    "            sun_k *= sun_k;\n"
    "            diff_lin += (mat_lin * (1.0f - metallic * 0.75f) * lc * wrap_ndl * sun_k + rl_to_lin(light_ambient[i].rgb) * mat_ao) * atten;\n"
    "            if (ndl > 0.0f) {\n"
    "                float3 h = l + v;\n"
    "                float h2 = dot(h, h);\n"
    "                float ndh = h2 > 1e-8f ? saturate(dot(n, h) * rsqrt(h2)) : 0.0f;\n"
    "                float vdh = h2 > 1e-8f ? saturate(dot(v, h) * rsqrt(h2)) : 0.0f;\n"
    "                float d_denom = ndh * ndh * (a2 - 1.0f) + 1.0f;\n"
    "                float ggx_d = a2 / max(3.14159265f * d_denom * d_denom, 1e-4f);\n"
    "                float k = (rough + 1.0f); k = (k * k) * 0.125f;\n"
    "                float g_v = ndv / (ndv * (1.0f - k) + k + 1e-4f);\n"
    "                float g_l = ndl / (ndl * (1.0f - k) + k + 1e-4f);\n"
    "                float F = F0 + (1.0f - F0) * pow(1.0f - vdh, 5.0f);\n"
    "                float brdf = (ggx_d * g_v * g_l * F) / max(4.0f * ndv * ndl, 0.05f);\n"
    "                float3 sc = want_spec && any(light_specular[i].rgb > 0.0f)\n"
    "                    ? rl_to_lin(light_specular[i].rgb)\n"
    "                    : lerp(lc * (mat_p.y >= 0.0f ? 0.28f : 0.14f), mat_lin * lc, metallic);\n"
    "                spec_lin += atten * sun_k * sc * min(brdf * ndl * 1.35f, 1.5f);\n"
    "            }\n"
    "        }\n"
    "        spec_lin += amb_lin * fresnel_rim * lerp(0.08f, 0.22f, metallic);\n"
    "        float3 mapped_diff = lerp(saturate(diff_lin), rl_filmic(diff_lin * 1.12f), 0.35f);\n"
    "        float3 mapped_spec = rl_filmic(spec_lin);\n"
    "        rgb = rl_to_srgb(mapped_diff);\n"
    "        spec = rl_to_srgb(mapped_spec);\n"
    "}\n";

constexpr char kDrawPixelRelight[] =
    "\n    if (raster_bias.w > 0.5f && directional_flags.x > 0.5f && input.pixel_normal.w > 0) {\n"
    "        float3 p_n = normalize(input.pixel_normal.xyz);\n"
    "        float sun_vis = recomp_char_shadow(p_n, input.pixel_world);\n"
    "        float2 p_uv = clamp_uv(input.texcoord * texture_flags.xy);\n"
    "        if (material_flags.x > 0.5f) {\n"
    "            float3 dp1 = ddx(input.pixel_world);\n"
    "            float3 dp2 = ddy(input.pixel_world);\n"
    "            float2 duv1 = ddx(p_uv);\n"
    "            float2 duv2 = ddy(p_uv);\n"
    "            float3 dp2p = cross(dp2, p_n);\n"
    "            float3 dp1p = cross(p_n, dp1);\n"
    "            float3 t_v = dp2p * duv1.x + dp1p * duv2.x;\n"
    "            float3 b_v = dp2p * duv1.y + dp1p * duv2.y;\n"
    "            float im = max(dot(t_v, t_v), dot(b_v, b_v));\n"
    // Judge the coordinate step alone: near surfaces span little world per pixel, while a constant
    // coordinate still differs by its rounding, which would give every pixel quad a random normal.
    "            if (im > 1e-30f && max(dot(duv1, duv1), dot(duv2, duv2)) > 1e-12f) {\n"
    "                im = rsqrt(im);\n"
    "                float2 nxy = (pack_normal.Sample(guest_sampler, p_uv).rg * 2.0f - 1.0f) * material_flags.w;\n"
    "                float nz = sqrt(saturate(1.0f - dot(nxy, nxy)));\n"
    "                float3 pn = t_v * (nxy.x * im) + b_v * (nxy.y * im) + p_n * nz;\n"
    "                float pn2 = dot(pn, pn);\n"
    "                if (pn2 > 1e-8f) p_n = pn * rsqrt(pn2);\n"
    "            }\n"
    "        }\n"
    "        float3 p_mat = float3(1.0f, -1.0f, 0.0f);\n"
    "        if (material_flags.y > 0.5f) {\n"
    "            float3 ms = pack_material.Sample(guest_sampler, p_uv).rgb;\n"
    "            if (material_flags.y > 1.5f) p_mat = float3(ms.r, clamp(ms.g, 0.06f, 0.98f), saturate(ms.b));\n"
    "            else p_mat = float3(1.0f, clamp(ms.r, 0.06f, 0.98f), 0.0f);\n"
    "        }\n"
    "        float3 rgb, spec;\n"
    "        if (raster_bias.w > 1.5f)\n"
    "            realistic_lights(p_n * input.pixel_normal.w, input.pixel_world, p_mat, sun_vis, rgb, spec);\n"
    "        else {\n"
    "            fixed_lights(p_n * input.pixel_normal.w, input.pixel_world, sun_vis, rgb, spec);\n"
    "            if (material_flags.y > 0.5f) {\n"
    "                rgb *= lerp(1.0f, p_mat.x, 0.5f);\n"
    "                spec *= saturate(1.2f - p_mat.y);\n"
    "            }\n"
    "        }\n"
    "        input.color.rgb = saturate(rgb);\n"
    "        input.lit_specular = saturate(spec);\n"
    "    }\n";

} // namespace

/* Builds the HLSL for one FVF, plus its vertex program when it has one. */
bool recomp_d3d_draw_shader_source(
    const RecompD3dDrawShaderKey &pipeline, RecompD3dVertexLayout &layout,
    std::string &compiled_source)
{
    const uint32_t fvf = pipeline.fvf;
    if (!recomp_d3d_fvf_layout(fvf, &layout)) {
        return false;
    }

    const bool has_program = pipeline.program_count != 0u;
    const int source_size = buildDrawShaderSource(layout, nullptr, 0u, pipeline.coverage_only,
        pipeline.alpha_discard, has_program, pipeline.projected_stages);
    if (source_size < 0) return false;
    compiled_source.resize(static_cast<size_t>(source_size) + 1u);
    if (buildDrawShaderSource(layout, compiled_source.data(), compiled_source.size(),
            pipeline.coverage_only, pipeline.alpha_discard, has_program, pipeline.projected_stages) != source_size)
        return false;
    compiled_source.resize(static_cast<size_t>(source_size));
    if (pipeline.coverage_only) return true;
    if (!has_program && layout.blend_weight_count != 0u && !layout.pretransformed &&
        layout.texcoord_offset != RECOMP_D3D_FVF_ABSENT) {
        std::string reflection = "        if (blend_flags.x > 0.5f) {\n"
            "            eye *= input.weights[0];\n";
        const bool normal = layout.normal_offset != RECOMP_D3D_FVF_ABSENT;
        if (normal) reflection += "            n *= input.weights[0];\n";
        reflection += "            float remainder = 1.0f - input.weights[0];\n";
        for (uint32_t i = 1u; i <= layout.blend_weight_count; ++i) {
            const auto matrix = std::to_string(i - 1u);
            const auto weight = i == layout.blend_weight_count ? "remainder" :
                "input.weights[" + std::to_string(i) + "]";
            reflection += "            eye += " + weight + " * mul(float4(input.position, 1), reflection_blend_world_view[" + matrix + "]).xyz;\n";
            if (normal) reflection += "            n += " + weight + " * mul(float4(input.normal, 0), reflection_blend_normal[" + matrix + "]).xyz;\n";
            if (i != layout.blend_weight_count) reflection += "            remainder -= " + weight + ";\n";
        }
        reflection += "        }\n";
        const auto point = compiled_source.find(normal ? "        if (reflection_flags.y" : "        float3 r = normalize(eye);");
        if (point == std::string::npos) return false;
        compiled_source.insert(point, reflection);
    }
    if (pipeline.program_count == 0u && recomp_d3d_draw_lit_layout(layout)) {
        std::string lighting = "    if (directional_flags.x > 0.5f) {\n"
            "        float3 n = mul(float4(input.normal,0),directional_normals[0]).xyz;\n"
            "        float3 world_pos = mul(float4(input.position,1),light_world[0]).xyz;\n";
        if (layout.blend_weight_count) {
            lighting += "        if (blend_flags.x > 0.5f) { n=0; world_pos=0; float remainder=1;\n";
            for (uint32_t i=0; i<layout.blend_weight_count; ++i) {
                const auto index=std::to_string(i);
                lighting += "n += input.weights["+index+"] * mul(float4(input.normal,0),directional_normals["+index+"]).xyz;\n"
                    "world_pos += input.weights["+index+"] * mul(float4(input.position,1),light_world["+index+"]).xyz;\n"
                    "remainder -= input.weights["+index+"];\n";
            }
            lighting += "n += remainder * mul(float4(input.normal,0),directional_normals["+
                std::to_string(layout.blend_weight_count)+"]).xyz;\n"
                "world_pos += remainder * mul(float4(input.position,1),light_world["+
                std::to_string(layout.blend_weight_count)+"]).xyz; }\n";
        }
        lighting += "        if (directional_flags.y > 0.5f && dot(n,n)>0) n *= rsqrt(dot(n,n));\n";
        if (pipeline.per_pixel_lighting) {
            lighting += "        float n_len = length(n);\n"
                "        output.pixel_normal = float4(n, n_len);\n"
                "        output.pixel_world = world_pos;\n";
        }
        lighting += "        if (directional_flags.w > 0.5f) output.color.a=directional_material.a;\n";
        // A per-pixel draw lights in ps_main unless raster_bias.w is off or its normal is zero.
        lighting += pipeline.per_pixel_lighting ? "        if (raster_bias.w < 0.5f || n_len <= 0) {\n" : "        {\n";
        lighting += "            float3 rgb, spec;\n"
            "            fixed_lights(n, world_pos, 1.0f, rgb, spec);\n"
            "            output.color.rgb=saturate(rgb);\n"
            "            output.lit_specular=saturate(spec);\n"
            "        }\n"
            "    }\n";
        const auto uv = compiled_source.find("    output.texcoord =");
        if (uv == std::string::npos) return false;
        compiled_source.insert(uv, lighting);
        const auto vs = compiled_source.find("VSOut vs_main(");
        if (vs == std::string::npos) return false;
        compiled_source.insert(vs, kDrawLightFunctions);
        if (pipeline.per_pixel_lighting) {
            const std::string declaration = "struct VSOut {";
            const auto fields = compiled_source.find(declaration);
            if (fields == std::string::npos) return false;
            compiled_source.insert(fields + declaration.size(),
                "\n    float4 pixel_normal : TEXCOORD14;\n    float3 pixel_world : TEXCOORD15;\n");
            const std::string pixel = "float4 ps_main(VSOut input) : SV_TARGET {";
            const auto ps = compiled_source.find(pixel);
            if (ps == std::string::npos) return false;
            // The pack's maps sample the projected coordinate, as the texture itself does.
            const auto project = compiled_source.find(kDrawProjectTexcoord, ps);
            compiled_source.insert(project == std::string::npos ? ps + pixel.size()
                : project + sizeof kDrawProjectTexcoord - 1u, kDrawPixelRelight);
        }
    }
    if (pipeline.program_count != 0u) {
        if (pipeline.program == nullptr || pipeline.program_count > RECOMP_D3D_BOOT_PROGRAM_TOKENS) return false;
        if (fvf != 0x112u && fvf != 0x012u && fvf != 0x142u && fvf != 0x442u) return false;
        std::string body;
        if (!recomp_d3d_vertex_program_source(pipeline.program, pipeline.program_count, fvf, body)) {
            std::fprintf(stderr, "recomp d3d presenter: vertex program untranslated fvf=%03x count=%u\n",
                fvf, pipeline.program_count);
            return false;
        }
        const auto begin = compiled_source.find("VSOut vs_main(");
        const auto end = compiled_source.find("float4 ps_main(", begin);
        if (begin == std::string::npos || end == std::string::npos) return false;
        compiled_source.replace(begin, end-begin, "VSOut vs_main(VSIn input) { VSOut output = (VSOut)0;\n" + body + "return output; }\n");
        // Preserve q until the pixel shader so projection follows interpolation.
        const std::string declaration = "struct VSOut {";
        const auto fields = compiled_source.find(declaration);
        if (fields == std::string::npos) return false;
        compiled_source.insert(fields + declaration.size(), "\n    float2 program_q : TEXCOORD5;\n"
            "    float program_fog : TEXCOORD8;\n    float4 program_t23 : TEXCOORD9;\n"
            "    float4 program_d1 : COLOR1;\n");
        const std::string pixel = "float4 ps_main(VSOut input) : SV_TARGET {";
        const auto sample = compiled_source.find(pixel);
        if (sample == std::string::npos) return false;
        compiled_source.insert(sample + pixel.size(),
            "\n    input.texcoord /= input.program_q.x;\n"
            "    if (reflection_flags.z > 0.5f) input.reflection_coord /= input.program_q.y;\n");
        // The stage effect's bump combiner; see RecompD3dPresenterDrawCommand::bump_env.
        const std::string shaded = "    float4 shaded = input.color;\n";
        const auto branch = compiled_source.find(shaded);
        if (branch == std::string::npos) return false;
        compiled_source.insert(branch + shaded.size(),
            "    if (bump_fog.w > 1.5f) {\n"
            "        float2 n = bump_map.Sample(bump_sampler, input.texcoord).rg;\n"
            "        float4 t1 = guest_texture.Sample(guest_sampler, (input.reflection_coord +\n"
            "            float2(dot(bump_matrix[0].xz, n), dot(bump_matrix[0].yw, n))) * texture_flags.xy);\n"
            "        float4 t3 = alpha_mask.Sample(mask_sampler, input.program_t23.zw +\n"
            "            float2(dot(bump_matrix[1].xz, n), dot(bump_matrix[1].yw, n)));\n"
            "        float4 v0 = saturate(input.color), v1 = saturate(input.program_d1);\n"
            "        float s = saturate(dot(v0.rgb * 2.0f - 1.0f, t3.rgb * 2.0f - 1.0f));\n"
            "        s *= s; s *= s; s *= s;\n"
            "        float3 r0 = clamp(s + v1.rgb * t1.a - 1.0f, -1.0f, 1.0f);\n"
            "        r0 = clamp(max(r0, 0.0f) + t3.a * t1.rgb, -1.0f, 1.0f);\n"
            "        float f = bump_fog.z > 0.5f ? saturate(bump_fog.x + bump_fog.y * input.program_fog) : 1.0f;\n"
            "        shaded = float4(lerp(fog_color.rgb, saturate(r0), f), t3.a * v0.a);\n"
            "    } else if (bump_fog.w > 0.5f) {\n"
            "        float2 n = bump_map.Sample(bump_sampler, input.texcoord).rg;\n"
            "        float4 t2 = guest_texture.Sample(guest_sampler, (input.program_t23.xy +\n"
            "            float2(dot(bump_matrix[0].xz, n), dot(bump_matrix[0].yw, n))) * texture_flags.xy);\n"
            "        float4 t3 = alpha_mask.Sample(mask_sampler, input.program_t23.zw +\n"
            "            float2(dot(bump_matrix[1].xz, n), dot(bump_matrix[1].yw, n)));\n"
            "        float k = t3.a * t3.a; k *= k;\n"
            "        float4 v0 = saturate(input.color);\n"
            "        float f = bump_fog.z > 0.5f ? saturate(bump_fog.x + bump_fog.y * input.program_fog) : 1.0f;\n"
            "        shaded = float4(lerp(fog_color.rgb, t2.rgb * (1.0f - k) * v0.rgb, f), v0.a);\n"
            "    } else\n");
    }
    if (fvf == 0x42u && pipeline.program_count == 0u) {
        /* shortcut: trapezoidal alpha coverage and square caps approximate NV2A's
           line filter, calibrate against hardware when comparing the line effect. */
        compiled_source +=
            "\n[maxvertexcount(8)] void gs_main(line VSOut v[2], inout TriangleStream<VSOut> output) {\n"
            "    float4 style = filter_constants[0];\n"
            "    if (style.x <= 0) return;\n"
            "    VSOut a = v[0], b = v[1];\n"
            "    [unroll] for (uint plane=0; plane<3; ++plane) {\n"
            "        float da = plane==0 ? a.position.z : plane==1 ? a.position.w-a.position.z : a.position.w-1e-6f;\n"
            "        float db = plane==0 ? b.position.z : plane==1 ? b.position.w-b.position.z : b.position.w-1e-6f;\n"
            "        if (da<0 && db<0) return;\n"
            "        if (da<0 || db<0) {\n"
            "            float t=da/(da-db); VSOut c=(VSOut)0;\n"
            "            c.position=lerp(a.position,b.position,t); c.color=lerp(a.color,b.color,t);\n"
            "            c.table_fog=lerp(a.table_fog,b.table_fog,t);\n"
            "            if (da<0) a=c; else b=c;\n"
            "        }\n"
            "    }\n"
            "    float2 delta=(b.position.xy/b.position.w-a.position.xy/a.position.w)/style.zw;\n"
            "    float len=length(delta); if (len<1e-6f) return;\n"
            "    float2 side=style.y>0 ? float2(-delta.y,delta.x)/len :\n"
            "        (abs(delta.x)>=abs(delta.y) ? float2(0,1) : float2(1,0));\n"
            "    uint layers=style.y>0 ? 4 : 2;\n"
            "    for (uint i=0; i<layers; ++i) {\n"
            "        float offset=style.y>0 ? (i==0 ? -(style.x+1)*0.5f : i==1 ? -abs(style.x-1)*0.5f :\n"
            "            i==2 ? abs(style.x-1)*0.5f : (style.x+1)*0.5f) : (i==0 ? -style.x*0.5f : style.x*0.5f);\n"
            "        float coverage=style.y>0 ? (i==0 || i==3 ? 0 : min(style.x,1)) : 1;\n"
            "        VSOut p=a; p.position.xy+=side*offset*style.zw*p.position.w; p.color.a*=coverage; output.Append(p);\n"
            "        p=b; p.position.xy+=side*offset*style.zw*p.position.w; p.color.a*=coverage; output.Append(p);\n"
            "    }\n"
            "}\n";
    }
    if (pipeline.scaled_depth_bias) {
        const auto entry = compiled_source.find("float4 ps_main(");
        if (entry == std::string::npos) return false;
        compiled_source.replace(entry, 15, "float4 ps_color(");
        compiled_source +=
            "\nstruct DepthOutput { float4 color : SV_TARGET; float depth : SV_Depth; };\n"
            "DepthOutput ps_main(VSOut input";
        if (pipeline.sample_depth_bias) compiled_source += ", uint sample_index : SV_SampleIndex";
        compiled_source +=
            ") {\n"
            "    DepthOutput output;\n"
            "    float2 gradient = float2(ddx(input.position.z), ddy(input.position.z));\n"
            "    float depth = input.position.z;\n";
        // SV_Position already includes viewport mapping and native constant bias.
        // Only depth moves to the sample; color/UV/discard retain pixel-center inputs.
        if (pipeline.sample_depth_bias) compiled_source +=
            "    depth += dot(gradient, GetRenderTargetSamplePosition(sample_index));\n";
        compiled_source +=
            "    float slope = max(abs(gradient.x) * raster_bias.x, abs(gradient.y) * raster_bias.y);\n"
            "    output.depth = saturate(depth + raster_bias.z * slope);\n"
            "    output.color = ps_color(input); return output;\n}\n";
    }
    /* Every vertex path ends in vs_main; it becomes vs_body and the entry adds
       the scene jitter (d3d_motion.h) in clip space, so a pixel moves by the
       same host offset at any depth. */
    const std::string entry = "VSOut vs_main(VSIn input)";
    const auto at = compiled_source.find(entry);
    if (at == std::string::npos) return false;
    compiled_source.replace(at, entry.size(), "VSOut vs_body(VSIn input)");
    compiled_source +=
        "\nVSOut vs_main(VSIn input) {\n"
        "    VSOut output = vs_body(input);\n"
        "    if (taa_jitter.z > 0.5f) output.position.xy += taa_jitter.xy * output.position.w;\n"
        "    return output;\n}\n";
    return true;
}

namespace {
// -1 until the first draw or setter: env vars are read then, after the host set them.
std::atomic<int> lighting_mode{-1};
std::atomic<int> anisotropy_level{-1};
std::atomic<int> shadows_mode{-1};
std::atomic<bool> shadow_available{false};
std::atomic<int> gi_mode{-1};
std::atomic<int> smooth_normals_env{-1};

uint32_t currentLightingMode()
{
    int mode = lighting_mode.load(std::memory_order_relaxed);
    if (mode < 0) {
        mode = static_cast<int>(recomp_d3d_parse_lighting(std::getenv("RECOMP_D3D_LIGHTING")));
        int unset = -1;
        if (!lighting_mode.compare_exchange_strong(unset, mode, std::memory_order_relaxed)) mode = unset;
    }
    return static_cast<uint32_t>(mode);
}

uint32_t currentShadowsMode()
{
    int mode = shadows_mode.load(std::memory_order_relaxed);
    if (mode < 0) {
        mode = static_cast<int>(recomp_d3d_parse_shadows(std::getenv("RECOMP_D3D_SHADOWS")));
        int unset = -1;
        if (!shadows_mode.compare_exchange_strong(unset, mode, std::memory_order_relaxed)) mode = unset;
    }
    return static_cast<uint32_t>(mode);
}

/* Realistic lighting is per pixel. Shadows: Map lights fighters per pixel even in
   Original lighting, so they take the forward shadow (recomp_char_shadow) instead
   of the screen-space pass. */
bool perPixelLighting()
{
    return currentLightingMode() == RECOMP_D3D_LIGHTING_REALISTIC || currentShadowsMode() == RECOMP_D3D_SHADOWS_MAP;
}

bool smoothNormalsEnv()
{
    int on = smooth_normals_env.load(std::memory_order_relaxed);
    if (on < 0) {
        const char *value = std::getenv("RECOMP_D3D_SMOOTH_NORMALS");
        on = value != nullptr && std::strcmp(value, "1") == 0 ? 1 : 0;
        int unset = -1;
        if (!smooth_normals_env.compare_exchange_strong(unset, on, std::memory_order_relaxed)) on = unset;
    }
    return on == 1;
}

uint32_t currentAnisotropy()
{
    int level = anisotropy_level.load(std::memory_order_relaxed);
    if (level < 0) {
        level = static_cast<int>(recomp_d3d_parse_anisotropy(std::getenv("RECOMP_D3D_ANISOTROPY")));
        int unset = -1;
        if (!anisotropy_level.compare_exchange_strong(unset, level, std::memory_order_relaxed)) level = unset;
    }
    return static_cast<uint32_t>(level);
}

uint32_t currentGiMode()
{
    int mode = gi_mode.load(std::memory_order_relaxed);
    if (mode < 0) {
        mode = static_cast<int>(recomp_d3d_parse_gi(std::getenv("RECOMP_D3D_GI"), std::getenv("RECOMP_D3D_RTGI")));
        int unset = -1;
        if (!gi_mode.compare_exchange_strong(unset, mode, std::memory_order_relaxed)) mode = unset;
    }
    return static_cast<uint32_t>(mode);
}
}

uint32_t recomp_d3d_parse_lighting(const char *value)
{
    return value != nullptr && std::strcmp(value, "realistic") == 0
        ? RECOMP_D3D_LIGHTING_REALISTIC : RECOMP_D3D_LIGHTING_ORIGINAL;
}

uint32_t recomp_d3d_parse_shadows(const char *value)
{
    return value != nullptr && (std::strcmp(value, "map") == 0 || std::strcmp(value, "1") == 0 ||
        std::strcmp(value, "on") == 0) ? RECOMP_D3D_SHADOWS_MAP : RECOMP_D3D_SHADOWS_ORIGINAL;
}

/* RECOMP_D3D_RTGI=1 only counts when RECOMP_D3D_GI is unset or empty. */
uint32_t recomp_d3d_parse_gi(const char *gi, const char *rtgi)
{
    if (gi != nullptr && *gi != '\0') {
        if (std::strcmp(gi, "rtgi") == 0 || std::strcmp(gi, "dxr") == 0) return RECOMP_D3D_GI_RTGI;
        if (std::strcmp(gi, "ssgi") == 0 || std::strcmp(gi, "1") == 0) return RECOMP_D3D_GI_SSGI;
        return RECOMP_D3D_GI_OFF;
    }
    return rtgi != nullptr && std::strcmp(rtgi, "1") == 0 ? RECOMP_D3D_GI_RTGI : RECOMP_D3D_GI_OFF;
}

uint32_t recomp_d3d_parse_anisotropy(const char *value)
{
    if (value == nullptr || value[0] == '\0' || std::strcmp(value, "0") == 0 || std::strcmp(value, "off") == 0)
        return 0u;
    if (std::strcmp(value, "1") == 0 || std::strcmp(value, "on") == 0) return 16u;
    const long parsed = std::strtol(value, nullptr, 10);
    return parsed >= 2 ? static_cast<uint32_t>(std::clamp(parsed, 2l, 16l)) : 0u;
}

void recomp_d3d_presenter_set_lighting_mode(uint32_t mode)
{
    const int clamped = mode <= RECOMP_D3D_LIGHTING_REALISTIC ? static_cast<int>(mode)
        : static_cast<int>(RECOMP_D3D_LIGHTING_ORIGINAL);
    lighting_mode.store(clamped, std::memory_order_relaxed);
}

bool recomp_d3d_draw_per_pixel_lighting()
{
    return perPixelLighting();
}

uint32_t recomp_d3d_draw_lighting_mode()
{
    return currentLightingMode();
}

bool recomp_d3d_draw_smooth_normals()
{
    return smoothNormalsEnv() || currentLightingMode() == RECOMP_D3D_LIGHTING_REALISTIC;
}

void recomp_d3d_presenter_set_anisotropy(uint32_t max_aniso)
{
    const int clamped = max_aniso >= 2u ? static_cast<int>(std::min(max_aniso, 16u)) : 0;
    anisotropy_level.store(clamped, std::memory_order_relaxed);
}

uint32_t recomp_d3d_draw_anisotropy()
{
    return currentAnisotropy();
}

void recomp_d3d_presenter_set_shadows_mode(uint32_t mode)
{
    if (mode != RECOMP_D3D_SHADOWS_MAP) recomp_d3d_publish_shadow_map(false);
    shadows_mode.store(mode == RECOMP_D3D_SHADOWS_MAP ? RECOMP_D3D_SHADOWS_MAP : RECOMP_D3D_SHADOWS_ORIGINAL,
        std::memory_order_relaxed);
}

void recomp_d3d_publish_shadow_map(bool ready)
{
    shadow_available.store(ready, std::memory_order_relaxed);
}

bool recomp_d3d_presenter_shadow_active()
{
    return currentShadowsMode() == RECOMP_D3D_SHADOWS_MAP && shadow_available.load(std::memory_order_relaxed);
}

uint32_t recomp_d3d_draw_shadows_mode()
{
    return currentShadowsMode();
}

void recomp_d3d_presenter_set_gi_mode(uint32_t mode)
{
    const int clamped = mode <= RECOMP_D3D_GI_RTGI ? static_cast<int>(mode)
        : static_cast<int>(RECOMP_D3D_GI_OFF);
    gi_mode.store(clamped, std::memory_order_relaxed);
}

uint32_t recomp_d3d_draw_gi_mode()
{
    return currentGiMode();
}

bool recomp_d3d_draw_constants(
    const RecompD3dPresenterDrawCommand &draw, const RecompD3dVertexLayout &layout,
    const RecompD3dDrawTargetState &target, bool texture_bound, bool scaled_depth_bias,
    RecompD3dDrawConstants &out)
{
    const bool screen_offset = draw.screen_space_offset[0] != 0.0f || draw.screen_space_offset[1] != 0.0f;
    const bool geometry_line = recomp_d3d_draw_geometry_line(draw);
    const bool sub_viewport = draw.has_transform && !draw.program_count && draw.viewport[2] > 0.0f;
    float *const core = out.core;
    std::fill(core, core + kRecompD3dDrawCoreFloats, 0.0f);
    out.has_program = false;
    out.has_lighting = false;
    out.has_pixel_lighting = false;
    out.has_extra_vs = false;
    out.has_extra_ps = false;

    /* Restore depth slope per guest pixel after anisotropic host scaling.
       Constant bias stays in the native D24 rasterizer, after clipping. */
    if (scaled_depth_bias) {
        core[144] = target.scale_x;
        core[145] = target.scale_y;
        core[146] = draw.slope_scaled_depth_bias;
    }
    if (draw.texture.volume_depth != 0u) {
        if (draw.fvf != 0x142u || draw.program_count || draw.has_reflection || draw.has_alpha_mask ||
            draw.stage1_alpha_mask || draw.bump_env || draw.distortion || draw.four_tap_filter ||
            draw.bright_pass || draw.texgen_reflection)
            return false;
        core[142] = 1.0f;
    }
    std::memcpy(core, draw.transform, sizeof draw.transform);
    if (draw.blend_weight_count != 0u) {
        const uint32_t blend_count = (std::min)(draw.blend_weight_count, 3u);
        std::memcpy(core + 16, draw.blend_transforms, blend_count * 16u * sizeof(float));
    }
    if (layout.pretransformed || draw.program_count || screen_offset) {
        Viewport viewport = hostViewport(target);
        /* Guest pixel coordinates stay in guest units on a scaled target. */
        viewport.TopLeftX /= target.scale_x;
        viewport.TopLeftY /= target.scale_y;
        viewport.Width /= target.scale_x;
        viewport.Height /= target.scale_y;
        if (viewport.Width <= 0.0f || viewport.Height <= 0.0f ||
            viewport.MaxDepth <= viewport.MinDepth) {
            return false;
        }
        if (layout.pretransformed || draw.program_count) {
            /* Undo the bound viewport; legacy pixel centers are integers, while
               D3D11 centers are half integers. The shader restores clip W from RHW. */
            std::memset(core, 0, sizeof draw.transform);
            core[0] = 2.0f / viewport.Width;
            core[5] = -2.0f / viewport.Height;
            core[10] = 1.0f / (viewport.MaxDepth - viewport.MinDepth);
            core[12] = -1.0f + (0.5f - viewport.TopLeftX) * core[0];
            core[13] = 1.0f + (0.5f - viewport.TopLeftY) * core[5];
            core[14] = -viewport.MinDepth * core[10];
            core[15] = 1.0f;
            // The 2D layer's fit to the screen shape scales clip X and Y about the viewport center.
            for (unsigned axis = 0; axis < 2; ++axis) {
                const float scale = draw.layer_scale[axis];
                if (!layout.pretransformed || scale <= 0.0f) continue;
                for (unsigned row = 0; row < 16; row += 4) core[row + axis] *= scale;
            }
        }
        if (screen_offset) {
            const float width = sub_viewport ? draw.viewport[2] : viewport.Width;
            const float height = sub_viewport ? draw.viewport[3] : viewport.Height;
            const float dx = 2.0f * draw.screen_space_offset[0] / width;
            const float dy = -2.0f * draw.screen_space_offset[1] / height;
            if (width <= 0.0f || height <= 0.0f || !std::isfinite(dx) || !std::isfinite(dy))
                return false;
            // Post-compose every WVP so the displacement survives perspective division and blending.
            const uint32_t blend_count = (std::min)(draw.blend_weight_count, 3u);
            const unsigned matrix_floats = (1u + blend_count) * 16u;
            for (unsigned row = 0; row < matrix_floats; row += 4) {
                core[row] += dx * core[row + 3];
                core[row + 1] += dy * core[row + 3];
            }
        }
    }
    if (draw.program_count != 0u) {
        if (draw.program == nullptr || draw.program_count > RECOMP_D3D_BOOT_PROGRAM_TOKENS) return false;
        std::memcpy(out.program, draw.program->constants, sizeof draw.program->constants);
        out.has_program = true;
        /* Undo the guest sample grid, which may differ from the host target. */
        for (unsigned axis = 0; axis < 2; ++axis) {
            const float scale = draw.program->constants[58][axis];
            if (!std::isfinite(scale) || scale == 0) return false;
            core[axis * 5] = 1.0f / scale;
            core[12 + axis] = -draw.program->constants[59][axis] / scale;
        }
        const float depth_scale = draw.program->constants[58][2];
        if (!std::isfinite(depth_scale) || depth_scale <= 0) return false;
        core[10] = 1.0f / depth_scale;
        core[14] = -draw.program->constants[59][2] / depth_scale;
        core[90] = draw.program_alpha_mask ? 1.0f : 0.0f;
        core[91] = draw.program_mask_lod_bias;
    }
    if (draw.directional.enabled && !draw.program_count) {
        const auto &light = draw.directional;
        if (light.count > 8u) return false;
        const uint32_t lmode = currentLightingMode();
        const bool ppl = perPixelLighting();
        out.has_lighting = true;
        out.has_pixel_lighting = ppl;
        core[92] = 1.0f;
        core[93] = light.normalize ? 1.0f : 0.0f;
        core[94] = static_cast<float>(light.count);
        core[95] = light.stage_mode ? 1.0f : 0.0f;
        std::memcpy(core + 96, light.stage, sizeof light.stage);
        core[147] = lmode == RECOMP_D3D_LIGHTING_REALISTIC ? 2.0f : ppl ? 1.0f : 0.0f;
        float *const dst = out.lighting;
        std::memcpy(dst + 0, light.normal_transforms, sizeof light.normal_transforms);
        std::memcpy(dst + 64, light.world_transforms, sizeof light.world_transforms);
        std::memcpy(dst + 128, light.ambient_emissive, sizeof light.ambient_emissive);
        std::memcpy(dst + 132, light.material_diffuse, sizeof light.material_diffuse);
        std::memcpy(dst + 136, light.directions, sizeof light.directions);
        std::memcpy(dst + 168, light.colors, sizeof light.colors);
        std::memcpy(dst + 200, light.positions, sizeof light.positions);
        std::memcpy(dst + 232, light.attenuation, sizeof light.attenuation);
        std::memcpy(dst + 264, light.ambient, sizeof light.ambient);
        std::memcpy(dst + 296, light.specular, sizeof light.specular);
        std::memcpy(dst + 328, light.view, sizeof light.view);
        /* Extract world-space camera position from row-vector rigid VIEW matrix
           (V = [R 0; T 1] -> eye = -T * R^T) for local-viewer specular in Realistic mode. */
        std::fill(dst + kRecompD3dDrawEyeOffset, dst + kRecompD3dDrawLightingFloats, 0.0f);
        if (draw.has_interp_transforms) {
            const float *v = draw.interp_view;
            const float ex = -(v[12] * v[0] + v[13] * v[1] + v[14] * v[2]);
            const float ey = -(v[12] * v[4] + v[13] * v[5] + v[14] * v[6]);
            const float ez = -(v[12] * v[8] + v[13] * v[9] + v[14] * v[10]);
            if (std::isfinite(ex) && std::isfinite(ey) && std::isfinite(ez)) {
                float *const eye = dst + kRecompD3dDrawEyeOffset;
                eye[0] = ex;
                eye[1] = ey;
                eye[2] = ez;
                eye[3] = 1.0f;
            }
        }
    } else if (draw.directional.stage_mode) {
        // Unlit stage-0 selection: input.color is the vertex diffuse or a program's oD0.
        core[95] = 1.0f;
        std::memcpy(core + 96, draw.directional.stage, sizeof draw.directional.stage);
    }
    core[64] = texture_bound ? 1.0f : 0.0f;
    core[65] = draw.depth.alpha_test_enable ? 1.0f : 0.0f;
    core[66] = static_cast<float>(draw.depth.alpha_func);
    core[67] = static_cast<float>(draw.depth.alpha_ref);
    core[68] = draw.blend_weight_count != 0u ? 1.0f : 0.0f;
    core[69] = draw.use_texture_factor ? 1.0f : draw.texture_factor_modulate ? 5.0f
        : draw.modulate_texture_factor_alpha ? 4.0f
        : draw.modulate_texture_factor ? 2.0f : draw.texture_factor_color_scale == 4u ? 6.0f
        : draw.texture_factor_color_scale == 2u ? 3.0f : 0.0f;
    core[70] = draw.material_alpha_mode == RECOMP_D3D_MATERIAL_ALPHA_NONE
        ? 1.0f : draw.material_alpha;
    core[71] = draw.material_alpha_mode == RECOMP_D3D_MATERIAL_ALPHA_SELECT_VERTEX_DIFFUSE
        ? 3.0f : draw.material_alpha_mode == RECOMP_D3D_MATERIAL_ALPHA_SELECT_TEXTURE
        ? 2.0f : draw.material_alpha_mode == RECOMP_D3D_MATERIAL_ALPHA_SELECT_DIFFUSE
        ? 1.0f : 0.0f;
    core[72] = ((draw.texture_factor >> 16u) & 0xffu) / 255.0f;
    core[73] = ((draw.texture_factor >> 8u) & 0xffu) / 255.0f;
    core[74] = (draw.texture_factor & 0xffu) / 255.0f;
    core[75] = ((draw.texture_factor >> 24u) & 0xffu) / 255.0f;
    core[76] = draw.zero_diffuse_rgb ? 1.0f : 0.0f;
    /* NV2A A8 supplies white RGB; DXGI A8 supplies only alpha. */
    core[77] = draw.texture.format_byte == RECOMP_D3D_TEXTURE_FORMAT_A8 ||
        draw.texture_alpha_only ? 1.0f : 0.0f;
    core[78] = draw.alpha_mask.linear && draw.alpha_mask.width
        ? 1.0f / draw.alpha_mask.width : 1.0f;
    core[79] = draw.alpha_mask.linear && draw.alpha_mask.height
        ? 1.0f / draw.alpha_mask.height : 1.0f;
    core[80] = draw.texture.linear && draw.texture.width != 0u
        ? 1.0f / draw.texture.width : 1.0f;
    core[81] = draw.texture.linear && draw.texture.height != 0u
        ? 1.0f / draw.texture.height : 1.0f;
    core[82] = draw.four_tap_filter ? 1.0f : 0.0f;
    core[83] = draw.has_alpha_mask ? 1.0f : 0.0f;
    {
        float *const filter = core + 100;
        const auto unpack = [](uint32_t argb, float *rgba) {
            rgba[0] = ((argb >> 16u) & 0xffu) / 255.0f;
            rgba[1] = ((argb >> 8u) & 0xffu) / 255.0f;
            rgba[2] = (argb & 0xffu) / 255.0f;
            rgba[3] = (argb >> 24u) / 255.0f;
        };
        if (draw.bright_pass) {
            filter[0] = 1.0f;
            filter[4] = 1.0f / draw.texture.width;
            filter[5] = 1.0f / draw.texture.height;
            unpack(draw.bright_pass_threshold, filter + 8);
        }
        if (draw.luminance_tint) {
            filter[0] = 2.0f;
            unpack(draw.luminance_tint_factors[0], filter + 8);
            unpack(draw.luminance_tint_factors[1], filter + 12);
        }
        filter[3] = draw.alpha_kill ? 1.0f : 0.0f;
        filter[6] = draw.texgen_reflection ? 1.0f : draw.texture_transform_uv ? 2.0f
            : draw.texgen_projected ? 3.0f : 0.0f;
        filter[7] = draw.distortion ? 1.0f : 0.0f;
        if (draw.four_tap_filter) {
            filter[1] = draw.four_tap_scale;
            filter[2] = draw.four_tap_sum_scale;
            for (unsigned i = 0u; i < 4u; ++i) unpack(draw.four_tap_factors[i], filter + 8 + i * 4);
        }
    }
    const bool need_extra_vs = draw.has_reflection || draw.texgen_reflection || draw.texture_transform_uv ||
        draw.texgen_projected || draw.reflection_stage2 || draw.stage1_mask_transform;
    const bool need_extra_ps = draw.projected_stage_count != 0u;
    if (need_extra_vs || need_extra_ps) {
        std::fill(out.extra, out.extra + kRecompD3dDrawExtraFloats, 0.0f);
        out.has_extra_vs = need_extra_vs;
        out.has_extra_ps = need_extra_ps;
    }
    if (draw.has_reflection || draw.texgen_reflection || draw.texture_transform_uv || draw.texgen_projected) {
        std::memcpy(out.extra + 0, draw.reflection_world_view, 64u);
        std::memcpy(out.extra + 16, draw.reflection_normal, 64u);
        std::memcpy(out.extra + 32, draw.reflection_transform, 64u);
        core[89] = draw.reflection_normalize ? 1.0f : 0.0f;
        std::memcpy(out.extra + 64, draw.reflection_blend_world_view,
            sizeof draw.reflection_blend_world_view);
        std::memcpy(out.extra + 112, draw.reflection_blend_normal,
            sizeof draw.reflection_blend_normal);
    }
    if (draw.has_reflection) {
        core[141] = draw.reflection_alpha_kill ? 1.0f : 0.0f;
        std::memcpy(core + 84, draw.reflection_diffuse, 16u);
        core[88] = draw.reflection_mesh_uv ? 2.0f : 1.0f;
        core[91] = (draw.reflection_premultiplied ? 1.0f : 0.0f) +
            (draw.reflection_skip_diffuse ? 2.0f : 0.0f) + (draw.reflection_color_only ? 4.0f : 0.0f);
        if (draw.texgen_reflection && !draw.reflection_mesh_uv)
            std::memcpy(out.extra + 48, draw.reflection_stage1_transform, 64u);
    }
    if (draw.reflection_stage2) {
        std::memcpy(out.extra + 160, draw.reflection_stage2_transform, 64u);
        core[140] = 1.0f;
        core[143] = draw.reflection_stage2_mesh_uv ? 1.0f : 0.0f;
    }
    if (need_extra_ps) {
        const uint32_t proj_count = (std::min)(draw.projected_stage_count, 3u);
        if (proj_count != 0u) {
            std::memcpy(out.extra + 176, draw.projected_transforms,
                proj_count * 16u * sizeof(float));
        }
        out.extra[224] = static_cast<float>(draw.projected_stage_count);
        for (unsigned i = 0u; i < 3u; ++i) out.extra[228 + i] = static_cast<float>(draw.projected_slots[i]);
    }
    if (draw.fog_mode != 0u && !draw.program_count) {
        float *const fog = core + 148;
        fog[0] = static_cast<float>(draw.fog_mode);
        fog[1] = draw.fog_mode == 1u ? draw.fog_end : draw.fog_density;
        fog[2] = draw.fog_mode == 1u ? 1.0f / (draw.fog_end - draw.fog_start) : 0.0f;
        fog[3] = draw.fog_depth[0];
        fog[4] = ((draw.fog_color >> 16u) & 0xffu) / 255.0f;
        fog[5] = ((draw.fog_color >> 8u) & 0xffu) / 255.0f;
        fog[6] = (draw.fog_color & 0xffu) / 255.0f;
        fog[7] = draw.fog_depth[1];
    }
    if (draw.stage1_alpha_mask)
        core[90] = draw.stage1_mask_transform ? 4.0f
            : draw.stage1_kill_only ? 3.0f : draw.stage1_alpha_kill ? 2.0f : 1.0f;
    if (draw.stage1_mask_transform)
        std::memcpy(out.extra + 48, draw.reflection_stage1_transform, 64u);
    if (draw.bump_env) {
        float *const bump = core + 124;
        std::memcpy(bump, draw.bump_matrices, sizeof draw.bump_matrices);
        std::memcpy(bump + 8, draw.bump_fog, sizeof draw.bump_fog);
        bump[11] = draw.bump_water ? 2.0f : 1.0f;
        bump[12] = ((draw.fog_color >> 16u) & 0xffu) / 255.0f;
        bump[13] = ((draw.fog_color >> 8u) & 0xffu) / 255.0f;
        bump[14] = (draw.fog_color & 0xffu) / 255.0f;
    }

    if (geometry_line) {
        const Viewport viewport = hostViewport(target);
        if (viewport.Width <= 0 || viewport.Height <= 0)
            return false;
        float *const style = core + kRecompD3dDrawStyleOffset;
        style[0] = draw.line_width;
        style[1] = draw.line_antialias ? 1.0f : 0.0f;
        style[2] = sub_viewport ? 2.0f / draw.viewport[2]
            : 2.0f * target.scale_x / viewport.Width;
        style[3] = sub_viewport ? -2.0f / draw.viewport[3]
            : -2.0f * target.scale_y / viewport.Height;
    }
    recomp_d3d_draw_uv_clamp(draw, layout, texture_bound, core + 156);
    if (target.jitter[0] != 0.0f || target.jitter[1] != 0.0f) {
        // Host pixels to clip space over the viewport the draw rasterizes with.
        const float width = sub_viewport ? draw.viewport[2] * target.scale_x : target.viewport[2];
        const float height = sub_viewport ? draw.viewport[3] * target.scale_y : target.viewport[3];
        if (width > 0.0f && height > 0.0f) {
            float *const jitter = core + 160;
            jitter[0] = 2.0f * target.jitter[0] / width;
            jitter[1] = -2.0f * target.jitter[1] / height;
            jitter[2] = 1.0f;
        }
    }
    return true;
}

/* 2D art is cut from texture sheets: a button's caps and middle, a panel's
   strips. At the guest's own size every pixel samples a texel's centre, but
   a larger target samples between texels at a piece's edges, and the
   filter mixes in whatever lies beside the piece on the sheet: a dark line
   where two pieces meet. A pretransformed draw under a clamp address mode
   that stays inside the texture therefore samples only within its texcoords'
   box, pulled in by half a texel; a piece narrower than a texel samples its
   centre.
   Draws of many vertices, and draws whose address modes wrap or mirror the
   sample across the box, are left alone; the D3D8 adapter sends text and
   other lists of separate pieces one piece at a time. */
void recomp_d3d_draw_uv_clamp(const RecompD3dPresenterDrawCommand &draw, const RecompD3dVertexLayout &layout,
    bool texture_bound, float out[4])
{
    out[0] = out[1] = 1.0f;
    out[2] = out[3] = 0.0f; /* off: max below min */
    /* D3DTADDRESS: 1 wraps, 2 mirrors, 3 clamps, 4 borders, 5 mirrors once;
       0 is an unknown mode and wraps like the D3D8 default. */
    const auto clamps = [](uint32_t mode) { return mode >= 3u && mode <= 5u; };
    if (!layout.pretransformed || !texture_bound || !draw.has_texture ||
        !clamps(draw.address_u) || !clamps(draw.address_v) ||
        layout.texcoord_offset == RECOMP_D3D_FVF_ABSENT ||
        draw.vertex_bytes == nullptr || draw.vertex_count == 0u ||
        draw.texture.width == 0u || draw.texture.height == 0u || draw.texture.volume_depth != 0u ||
        draw.vertex_stride < layout.texcoord_offset + 8u)
        return;
    const float scale_u = draw.texture.linear ? 1.0f / draw.texture.width : 1.0f;
    const float scale_v = draw.texture.linear ? 1.0f / draw.texture.height : 1.0f;
    /* The vertices the draw's indices use (d3d8_draw_adapter.c sends a list of
       separate pieces one piece at a time); a draw of more than 64 is not one piece. */
    const auto *index = static_cast<const uint16_t *>(draw.index_bytes);
    const uint32_t used = index != nullptr && draw.index_count != 0u ? draw.index_count : draw.vertex_count;
    if (used > 64u) return;
    float lo[2] = {1e30f, 1e30f}, hi[2] = {-1e30f, -1e30f};
    const auto *bytes = static_cast<const uint8_t *>(draw.vertex_bytes);
    for (uint32_t i = 0; i < used; ++i) {
        const uint32_t v = index != nullptr && draw.index_count != 0u ? index[i] : i;
        if (v >= draw.vertex_count) return;
        float uv[2];
        std::memcpy(uv, bytes + static_cast<size_t>(v) * draw.vertex_stride + layout.texcoord_offset, sizeof uv);
        uv[0] *= scale_u;
        uv[1] *= scale_v;
        for (unsigned axis = 0; axis < 2; ++axis) {
            if (!std::isfinite(uv[axis])) return;
            lo[axis] = std::min(lo[axis], uv[axis]);
            hi[axis] = std::max(hi[axis], uv[axis]);
        }
    }
    const float slack = 1e-4f;
    if (lo[0] < -slack || lo[1] < -slack || hi[0] > 1.0f + slack || hi[1] > 1.0f + slack) return;
    const float half[2] = {0.5f / draw.texture.width, 0.5f / draw.texture.height};
    for (unsigned axis = 0; axis < 2; ++axis) {
        float a = lo[axis] + half[axis], b = hi[axis] - half[axis];
        if (a > b) a = b = 0.5f * (lo[axis] + hi[axis]);
        out[axis] = a;
        out[axis + 2] = b;
    }
}
