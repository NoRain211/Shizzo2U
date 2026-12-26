/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "d3d_draw_shader.h"
#include "d3d_ssgi.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <cstdio>
#include <cstring>

namespace {

constexpr uint32_t kStride = 28u; /* XYZRHW, diffuse, one texcoord. */
constexpr uint32_t kTexcoordOffset = 16u;
constexpr uint16_t kQuad[6] = {0u, 1u, 2u, 0u, 2u, 3u};

void set_uv(uint8_t *vertices, unsigned vertex, float u, float v)
{
    std::memcpy(vertices + vertex * kStride + kTexcoordOffset, &u, sizeof u);
    std::memcpy(vertices + vertex * kStride + kTexcoordOffset + 4u, &v, sizeof v);
}

bool near(float a, float b) { return std::fabs(a - b) < 1e-6f; }

bool expect(const char *label, const float out[4], float lo_u, float lo_v, float hi_u, float hi_v)
{
    if (near(out[0], lo_u) && near(out[1], lo_v) && near(out[2], hi_u) && near(out[3], hi_v)) return true;
    std::fprintf(stderr, "FAIL %s: got [%g %g %g %g]\n", label, out[0], out[1], out[2], out[3]);
    return false;
}

bool expect_off(const char *label, const float out[4])
{
    if (near(out[0], 1.0f) && near(out[1], 1.0f) && near(out[2], 0.0f) && near(out[3], 0.0f)) return true;
    std::fprintf(stderr, "FAIL %s: expected off, got [%g %g %g %g]\n", label, out[0], out[1], out[2], out[3]);
    return false;
}

bool expect_flag(const char *label, bool got, bool want)
{
    if (got == want) return true;
    std::fprintf(stderr, "FAIL %s: expected %s\n", label, want ? "true" : "false");
    return false;
}

} // namespace

int main()
{
    static RecompD3dPresenterDrawCommand draw;
    static uint8_t vertices[64u * kStride];
    RecompD3dVertexLayout layout = {};
    layout.stride = kStride;
    layout.texcoord_offset = kTexcoordOffset;
    layout.texcoord_count = 1u;
    layout.pretransformed = true;
    const auto reset = [&]() {
        draw = {};
        draw.has_texture = true;
        draw.texture.width = 64u;
        draw.texture.height = 32u;
        draw.address_u = draw.address_v = 3u; /* D3DTADDRESS_CLAMP */
        draw.vertex_bytes = vertices;
        draw.vertex_stride = kStride;
        draw.vertex_count = 4u;
        draw.index_bytes = kQuad;
        draw.index_count = 6u;
    };
    std::memset(vertices, 0, sizeof vertices);
    float out[4];
    bool ok = true;

    /* One quad of a sheet: the box is pulled in by half a texel on each side. */
    set_uv(vertices, 0u, 0.25f, 0.5f);
    set_uv(vertices, 1u, 0.5f, 0.5f);
    set_uv(vertices, 2u, 0.25f, 0.75f);
    set_uv(vertices, 3u, 0.5f, 0.75f);
    reset();
    recomp_d3d_draw_uv_clamp(draw, layout, true, out);
    ok &= expect("quad", out, 0.25f + 0.5f / 64.0f, 0.5f + 0.5f / 32.0f,
        0.5f - 0.5f / 64.0f, 0.75f - 0.5f / 32.0f);

    /* A piece narrower than one texel samples its centre instead of inverting. */
    set_uv(vertices, 1u, 0.25f + 1.0f / 128.0f, 0.5f);
    set_uv(vertices, 3u, 0.25f + 1.0f / 128.0f, 0.75f);
    reset();
    recomp_d3d_draw_uv_clamp(draw, layout, true, out);
    ok &= expect("subtexel", out, 0.25f + 0.5f / 128.0f, 0.5f + 0.5f / 32.0f,
        0.25f + 0.5f / 128.0f, 0.75f - 0.5f / 32.0f);

    /* Linear textures carry texel coordinates, scaled by width and height. */
    set_uv(vertices, 0u, 16.0f, 16.0f);
    set_uv(vertices, 1u, 32.0f, 16.0f);
    set_uv(vertices, 2u, 16.0f, 24.0f);
    set_uv(vertices, 3u, 32.0f, 24.0f);
    reset();
    draw.texture.linear = true;
    recomp_d3d_draw_uv_clamp(draw, layout, true, out);
    ok &= expect("linear", out, 0.25f + 0.5f / 64.0f, 0.5f + 0.5f / 32.0f,
        0.5f - 0.5f / 64.0f, 0.75f - 0.5f / 32.0f);

    /* Back to the sheet quad for the remaining state checks. */
    set_uv(vertices, 0u, 0.25f, 0.5f);
    set_uv(vertices, 1u, 0.5f, 0.5f);
    set_uv(vertices, 2u, 0.25f, 0.75f);
    set_uv(vertices, 3u, 0.5f, 0.75f);

    /* A draw that leaves the texture, or uses many vertices, is not one piece. */
    reset();
    set_uv(vertices, 0u, -0.1f, 0.5f);
    recomp_d3d_draw_uv_clamp(draw, layout, true, out);
    ok &= expect_off("outside", out);
    set_uv(vertices, 0u, 0.25f, 0.5f);
    reset();
    draw.index_bytes = nullptr;
    draw.index_count = 0u;
    draw.vertex_count = 65u;
    recomp_d3d_draw_uv_clamp(draw, layout, true, out);
    ok &= expect_off("many-vertices", out);

    /* Only a pretransformed draw under a clamp address mode is inset. */
    reset();
    layout.pretransformed = false;
    recomp_d3d_draw_uv_clamp(draw, layout, true, out);
    ok &= expect_off("transformed", out);
    layout.pretransformed = true;
    reset();
    recomp_d3d_draw_uv_clamp(draw, layout, false, out);
    ok &= expect_off("unbound", out);
    reset();
    draw.has_texture = false;
    recomp_d3d_draw_uv_clamp(draw, layout, true, out);
    ok &= expect_off("untextured", out);

    /* Wrapped, mirrored and unknown modes read across the box on purpose. */
    reset();
    draw.address_u = 0u;
    recomp_d3d_draw_uv_clamp(draw, layout, true, out);
    ok &= expect_off("address-unknown", out);
    reset();
    draw.address_u = 1u;
    recomp_d3d_draw_uv_clamp(draw, layout, true, out);
    ok &= expect_off("address-wrap-u", out);
    reset();
    draw.address_v = 2u;
    recomp_d3d_draw_uv_clamp(draw, layout, true, out);
    ok &= expect_off("address-mirror-v", out);
    reset();
    draw.address_u = draw.address_v = 1u;
    recomp_d3d_draw_uv_clamp(draw, layout, true, out);
    ok &= expect_off("address-wrap", out);
    reset();
    draw.address_u = draw.address_v = 4u; /* D3DTADDRESS_BORDER */
    recomp_d3d_draw_uv_clamp(draw, layout, true, out);
    ok &= expect("address-border", out, 0.25f + 0.5f / 64.0f, 0.5f + 0.5f / 32.0f,
        0.5f - 0.5f / 64.0f, 0.75f - 0.5f / 32.0f);
    reset();
    draw.address_u = draw.address_v = 5u; /* D3DTADDRESS_MIRRORONCE */
    recomp_d3d_draw_uv_clamp(draw, layout, true, out);
    ok &= expect("address-mirroronce", out, 0.25f + 0.5f / 64.0f, 0.5f + 0.5f / 32.0f,
        0.5f - 0.5f / 64.0f, 0.75f - 0.5f / 32.0f);

    /* Only these draws can discard; the rest take the opaque shader. */
    reset();
    ok &= expect_flag("discard-none", recomp_d3d_draw_uses_discard(draw), false);
    reset();
    draw.depth.alpha_test_enable = true;
    ok &= expect_flag("discard-alpha-test", recomp_d3d_draw_uses_discard(draw), true);
    reset();
    draw.alpha_kill = true;
    ok &= expect_flag("discard-alpha-kill", recomp_d3d_draw_uses_discard(draw), true);
    reset();
    draw.reflection_alpha_kill = true;
    ok &= expect_flag("discard-reflection-kill", recomp_d3d_draw_uses_discard(draw), true);
    reset();
    draw.stage1_alpha_mask = true;
    ok &= expect_flag("discard-stage1-mask", recomp_d3d_draw_uses_discard(draw), false);
    draw.stage1_kill_only = true;
    ok &= expect_flag("discard-stage1-kill-only", recomp_d3d_draw_uses_discard(draw), true);
    reset();
    draw.stage1_alpha_kill = true;
    ok &= expect_flag("discard-stage1-kill-no-mask", recomp_d3d_draw_uses_discard(draw), false);

    /* The opaque shader has no discard; the default keeps every one. */
    RecompD3dDrawShaderKey key{0x142u, 0u, nullptr, false, false, false, false};
    RecompD3dVertexLayout shader_layout = {};
    std::string source;
    ok &= expect_flag("shader-default", recomp_d3d_draw_shader_source(key, shader_layout, source), true);
    ok &= expect_flag("shader-discard-kept", source.find("discard;") != std::string::npos, true);
    key.alpha_discard = false;
    ok &= expect_flag("shader-opaque", recomp_d3d_draw_shader_source(key, shader_layout, source), true);
    ok &= expect_flag("shader-discard-omitted", source.find("discard") == std::string::npos, true);

    /* Vertex lighting always runs in VS; per-pixel lighting adds the normal interpolant and the PS relight. */
    RecompD3dDrawShaderKey lit{0x012u, 0u, nullptr, false, false, false, false};
    lit.per_pixel_lighting = true;
    ok &= expect_flag("lit-per-pixel", recomp_d3d_draw_shader_source(lit, shader_layout, source), true);
    ok &= expect_flag("lit-per-pixel-relight",
        source.find("float3 p_n = normalize(input.pixel_normal.xyz);") != std::string::npos &&
        source.find("fixed_lights(p_n * input.pixel_normal.w") != std::string::npos, true);
    // The forward fighter shadow samples on the smooth normal, before any normal map perturbs it.
    const size_t char_shadow_at = source.find("float sun_vis = recomp_char_shadow(p_n, input.pixel_world);");
    ok &= expect_flag("lit-per-pixel-forward-shadow", char_shadow_at != std::string::npos &&
        char_shadow_at < source.find("pack_normal.Sample(guest_sampler") &&
        source.find("Texture2D<float> shadow_map : register(t7);") != std::string::npos &&
        source.find("SamplerState shadow_sampler : register(s3);") != std::string::npos, true);
    // A pack's maps sample the projected coordinate, as the texture itself does.
    {
        RecompD3dDrawShaderKey textured{0x112u, 0u, nullptr, false, false, false, false};
        textured.per_pixel_lighting = true;
        ok &= expect_flag("lit-projected", recomp_d3d_draw_shader_source(textured, shader_layout, source), true);
        const size_t divide = source.find("input.texcoord /= input.projected_q;");
        ok &= expect_flag("lit-projected-maps", divide != std::string::npos &&
            divide < source.find("float2 p_uv = clamp_uv(input.texcoord"), true);
    }
    lit.per_pixel_lighting = false;
    ok &= expect_flag("lit-vertex", recomp_d3d_draw_shader_source(lit, shader_layout, source), true);
    ok &= expect_flag("lit-vertex-no-normal", source.find("pixel_normal") == std::string::npos, true);
    ok &= expect_flag("lit-vertex-lights", source.find("fixed_lights(n, world_pos, 1.0f, rgb, spec);") != std::string::npos, true);
    const size_t ps_at = source.find("float4 ps_main(");
    ok &= expect_flag("lit-vertex-ps-no-lights", ps_at != std::string::npos && source.find("fixed_lights", ps_at) == std::string::npos, true);
    ok &= expect_flag("no-projected-eye-default", source.find("projected_eye") == std::string::npos, true);

    /* Pretransformed 2D FVFs trim unused 3D texgen/lit interpolants and keep VSOut directive-free. */
    RecompD3dDrawShaderKey hud{0x144u, 0u, nullptr, false, false, false, false};
    ok &= expect_flag("hud-shader", recomp_d3d_draw_shader_source(hud, shader_layout, source), true);
    ok &= expect_flag("hud-no-volume", source.find("volume_coord") == std::string::npos, true);
    ok &= expect_flag("hud-no-projected-q", source.find("projected_q") == std::string::npos, true);
    ok &= expect_flag("hud-no-lit-specular", source.find("lit_specular") == std::string::npos, true);
    ok &= expect_flag("hud-no-ifdef", source.find("#ifdef") == std::string::npos, true);

    RecompD3dDrawShaderKey proj{0x142u, 0u, nullptr, false, false, false, true};
    ok &= expect_flag("proj-shader", recomp_d3d_draw_shader_source(proj, shader_layout, source), true);
    ok &= expect_flag("proj-has-eye", source.find("projected_eye") != std::string::npos, true);
    ok &= expect_flag("proj-no-ifdef", source.find("#ifdef") == std::string::npos, true);

    /* A scaled MSAA slope bias writes depth per sample; the native-bias key
       (RECOMP_D3D_NATIVE_DEPTH_BIAS) is the plain shader and keeps early-Z. */
    RecompD3dDrawShaderKey biased{0x142u, 0u, nullptr, false, true, true, false};
    ok &= expect_flag("bias-shader", recomp_d3d_draw_shader_source(biased, shader_layout, source), true);
    ok &= expect_flag("bias-sv-depth", source.find("SV_Depth") != std::string::npos, true);
    ok &= expect_flag("bias-sample-index", source.find("SV_SampleIndex") != std::string::npos, true);
    biased.scaled_depth_bias = biased.sample_depth_bias = false;
    ok &= expect_flag("native-bias-shader", recomp_d3d_draw_shader_source(biased, shader_layout, source), true);
    ok &= expect_flag("native-bias-no-sv-depth", source.find("SV_Depth") == std::string::npos, true);
    ok &= expect_flag("native-bias-no-sample-index", source.find("SV_SampleIndex") == std::string::npos, true);
    /* A backend may skip a fragment core push that matches from
       kRecompD3dDrawFragmentCoreOffset on, so wvp[4] must stay vertex-only. */
    static_assert(kRecompD3dDrawFragmentCoreOffset == 64u, "wvp[4] is the core block's first 64 floats");
    for (const RecompD3dBootDrawShader &boot : kRecompD3dBootDrawShaders) {
        for (unsigned variant = 0u; variant < 4u; ++variant) {
            RecompD3dDrawShaderKey boot_key{boot.fvf, 0u, nullptr, false, boot.depth_bias, boot.depth_bias,
                boot.projected_stages, (variant & 1u) == 0u, (variant & 2u) == 0u};
            bool vertex_only = recomp_d3d_draw_shader_source(boot_key, shader_layout, source);
            const size_t vs = source.find("VSOut vs_body(");
            const size_t ps_color = source.find("float4 ps_"), ps_depth = source.find("DepthOutput ps_main");
            const size_t ps = ps_color < ps_depth ? ps_color : ps_depth;
            const std::string declaration = "float4x4 wvp[4];";
            const size_t declared = source.find(declaration);
            vertex_only &= declared != std::string::npos;
            for (size_t at = source.find("wvp[", declared + declaration.size()); vertex_only && at != std::string::npos;
                    at = source.find("wvp[", at + 1u)) {
                vertex_only &= vs != std::string::npos && at > vs && at < ps;
            }
            if (!vertex_only) std::fprintf(stderr, "fvf=0x%03X variant=%u reads wvp outside vertex code\n", boot.fvf, variant);
            ok &= expect_flag("fragment-core-wvp-vertex-only", vertex_only, true);
        }
    }
    /* 4K 4:3 scales 720x480 by 4.0x4.5: the larger scale, so no axis biases less than the guest. */
    ok &= expect_flag("native-slope-4k", near(recomp_d3d_native_slope_bias(-0.25f, 4.0f, 4.5f), -1.125f), true);
    ok &= expect_flag("native-slope-wide", near(recomp_d3d_native_slope_bias(0.5f, 3.0f, 2.0f), 1.5f), true);

    /* Only lit fixed-function draws with normals bind the per-pixel lighting variant; Shadows: Map
       turns it on in Original lighting. */
    recomp_d3d_presenter_set_shadows_mode(RECOMP_D3D_SHADOWS_MAP);
    reset();
    draw.fvf = 0x112u;
    draw.directional.enabled = false;
    ok &= expect_flag("ppl-unlit-stage", recomp_d3d_draw_uses_per_pixel_lighting(draw), false);
    draw.directional.enabled = true;
    ok &= expect_flag("ppl-lit-fighter", recomp_d3d_draw_uses_per_pixel_lighting(draw), true);
    draw.fvf = 0x142u;
    ok &= expect_flag("ppl-diffuse-fvf", recomp_d3d_draw_uses_per_pixel_lighting(draw), false);
    draw.fvf = 0x112u;
    recomp_d3d_presenter_set_shadows_mode(RECOMP_D3D_SHADOWS_ORIGINAL);
    ok &= expect_flag("ppl-disabled", recomp_d3d_draw_uses_per_pixel_lighting(draw), false);

    /* Realistic lighting enables per-pixel lighting, emits realistic_lights, packs raster_bias.w=2
       and extracts the camera world eye position from draw.interp_view. */
    recomp_d3d_presenter_set_lighting_mode(RECOMP_D3D_LIGHTING_REALISTIC);
    ok &= expect_flag("realistic-uses-ppl", recomp_d3d_draw_uses_per_pixel_lighting(draw), true);
    ok &= expect_flag("realistic-mode", recomp_d3d_draw_lighting_mode() == RECOMP_D3D_LIGHTING_REALISTIC, true);
    lit.per_pixel_lighting = true;
    ok &= expect_flag("realistic-shader-src", recomp_d3d_draw_shader_source(lit, shader_layout, source), true);
    ok &= expect_flag("realistic-fn-present", source.find("realistic_lights(") != std::string::npos, true);
    ok &= expect_flag("pack-sidecar-decls",
        source.find("Texture2D pack_normal : register(t4);") != std::string::npos &&
        source.find("Texture2D pack_material : register(t5);") != std::string::npos &&
        source.find("Texture2D pack_emissive : register(t6);") != std::string::npos &&
        source.find("material_flags") != std::string::npos, true);
    ok &= expect_flag("material-offset-fits", kRecompD3dDrawMaterialOffset + 4u <= kRecompD3dDrawCoreFloats, true);
    {
        RecompD3dPresenterDrawCommand rdraw{};
        rdraw.fvf = 0x112u;
        rdraw.directional.enabled = true;
        rdraw.directional.count = 1u;
        rdraw.has_interp_transforms = true;
        /* Pure translation view matrix: camera at world (1, 2, -5) -> V row 3 = (-1, -2, 5, 1). */
        rdraw.interp_view[0] = rdraw.interp_view[5] = rdraw.interp_view[10] = rdraw.interp_view[15] = 1.0f;
        rdraw.interp_view[12] = -1.0f; rdraw.interp_view[13] = -2.0f; rdraw.interp_view[14] = 5.0f;
        RecompD3dVertexLayout rlayout{};
        recomp_d3d_fvf_layout(rdraw.fvf, &rlayout);
        RecompD3dDrawTargetState target{};
        target.viewport[2] = 640.0f; target.viewport[3] = 480.0f;
        target.scale_x = target.scale_y = 1.0f;
        RecompD3dDrawConstants c{};
        ok &= expect_flag("realistic-constants", recomp_d3d_draw_constants(rdraw, rlayout, target, false, false, c), true);
        ok &= expect_flag("realistic-bias-w", near(c.core[147], 2.0f), true);
        const float *eye = c.lighting + kRecompD3dDrawEyeOffset;
        ok &= expect_flag("realistic-eye-pos", near(eye[0], 1.0f) && near(eye[1], 2.0f) &&
            near(eye[2], -5.0f) && near(eye[3], 1.0f), true);
    }
    recomp_d3d_presenter_set_lighting_mode(RECOMP_D3D_LIGHTING_ORIGINAL);

    /* Live setters for anisotropy, shadows and GI clamp/round-trip cleanly. */
    recomp_d3d_presenter_set_anisotropy(16u);
    ok &= expect_flag("aniso-16", recomp_d3d_draw_anisotropy() == 16u, true);
    recomp_d3d_presenter_set_anisotropy(0u);
    ok &= expect_flag("aniso-0", recomp_d3d_draw_anisotropy() == 0u, true);
    recomp_d3d_presenter_set_shadows_mode(RECOMP_D3D_SHADOWS_MAP);
    ok &= expect_flag("shadows-map", recomp_d3d_draw_shadows_mode() == RECOMP_D3D_SHADOWS_MAP, true);
    ok &= expect_flag("stencil until first map", recomp_d3d_presenter_shadow_active(), false);
    recomp_d3d_publish_shadow_map(true);
    ok &= expect_flag("map replaces stencil", recomp_d3d_presenter_shadow_active(), true);
    recomp_d3d_publish_shadow_map(false);
    ok &= expect_flag("stencil after map loss", recomp_d3d_presenter_shadow_active(), false);
    /* Shadows: Map relights fighters per pixel even in Original lighting, and the
       forward shadow constants start off until the presenter has a map. */
    ok &= expect_flag("shadows-map-per-pixel", recomp_d3d_draw_per_pixel_lighting(), true);
    {
        RecompD3dPresenterDrawCommand sdraw{};
        sdraw.fvf = 0x112u;
        sdraw.directional.enabled = true;
        sdraw.directional.count = 1u;
        RecompD3dVertexLayout slayout{};
        recomp_d3d_fvf_layout(sdraw.fvf, &slayout);
        RecompD3dDrawTargetState target{};
        target.viewport[2] = 640.0f; target.viewport[3] = 480.0f;
        target.scale_x = target.scale_y = 1.0f;
        RecompD3dDrawConstants c{};
        std::fill(std::begin(c.lighting), std::end(c.lighting), 7.0f);
        ok &= expect_flag("shadow-forward-constants", recomp_d3d_draw_constants(sdraw, slayout, target, false, false, c), true);
        ok &= expect_flag("shadow-forward-pixel", c.has_pixel_lighting && near(c.core[147], 1.0f), true);
        bool zeroed = true;
        for (uint32_t i = kRecompD3dDrawShadowOffset; i < kRecompD3dDrawLightingFloats; ++i) zeroed &= c.lighting[i] == 0.0f;
        ok &= expect_flag("shadow-forward-zeroed", zeroed, true);
    }
    recomp_d3d_presenter_set_shadows_mode(RECOMP_D3D_SHADOWS_ORIGINAL);
    recomp_d3d_presenter_set_gi_mode(RECOMP_D3D_GI_RTGI);
    ok &= expect_flag("gi-rtgi", recomp_d3d_draw_gi_mode() == RECOMP_D3D_GI_RTGI, true);
    recomp_d3d_presenter_set_gi_mode(RECOMP_D3D_GI_SSGI);
    ok &= expect_flag("gi-ssgi", recomp_d3d_draw_gi_mode() == RECOMP_D3D_GI_SSGI, true);
    recomp_d3d_presenter_set_gi_mode(RECOMP_D3D_GI_OFF);

    /* One spelling per environment value, shared by the presenter defaults and the runner. */
    ok &= expect_flag("parse-lighting", recomp_d3d_parse_lighting("realistic") == RECOMP_D3D_LIGHTING_REALISTIC &&
        recomp_d3d_parse_lighting("on") == RECOMP_D3D_LIGHTING_ORIGINAL &&
        recomp_d3d_parse_lighting(nullptr) == RECOMP_D3D_LIGHTING_ORIGINAL, true);
    ok &= expect_flag("parse-shadows", recomp_d3d_parse_shadows("map") == RECOMP_D3D_SHADOWS_MAP &&
        recomp_d3d_parse_shadows("1") == RECOMP_D3D_SHADOWS_MAP && recomp_d3d_parse_shadows("on") == RECOMP_D3D_SHADOWS_MAP &&
        recomp_d3d_parse_shadows("off") == RECOMP_D3D_SHADOWS_ORIGINAL &&
        recomp_d3d_parse_shadows(nullptr) == RECOMP_D3D_SHADOWS_ORIGINAL, true);
    ok &= expect_flag("parse-gi", recomp_d3d_parse_gi("rtgi", nullptr) == RECOMP_D3D_GI_RTGI &&
        recomp_d3d_parse_gi("dxr", nullptr) == RECOMP_D3D_GI_RTGI &&
        recomp_d3d_parse_gi("ssgi", nullptr) == RECOMP_D3D_GI_SSGI &&
        recomp_d3d_parse_gi("1", nullptr) == RECOMP_D3D_GI_SSGI &&
        recomp_d3d_parse_gi("bogus", nullptr) == RECOMP_D3D_GI_OFF, true);
    /* RTGI=1 counts only while GI is unset or empty. */
    ok &= expect_flag("parse-gi-rtgi", recomp_d3d_parse_gi(nullptr, "1") == RECOMP_D3D_GI_RTGI &&
        recomp_d3d_parse_gi("", "1") == RECOMP_D3D_GI_RTGI &&
        recomp_d3d_parse_gi("bogus", "1") == RECOMP_D3D_GI_OFF &&
        recomp_d3d_parse_gi(nullptr, "0") == RECOMP_D3D_GI_OFF, true);
    ok &= expect_flag("parse-aniso", recomp_d3d_parse_anisotropy("on") == 16u &&
        recomp_d3d_parse_anisotropy("1") == 16u && recomp_d3d_parse_anisotropy("4") == 4u &&
        recomp_d3d_parse_anisotropy("64") == 16u && recomp_d3d_parse_anisotropy("off") == 0u &&
        recomp_d3d_parse_anisotropy("0") == 0u && recomp_d3d_parse_anisotropy("") == 0u &&
        recomp_d3d_parse_anisotropy(nullptr) == 0u && recomp_d3d_parse_anisotropy("bogus") == 0u, true);

    /* SSGI stays half-res up to 1440p and steps to quarter-res at 4K. */
    uint32_t ssgi_w = 0u, ssgi_h = 0u;
    recomp_ssgi_target_size(1440u, 1080u, ssgi_w, ssgi_h);
    ok &= expect_flag("ssgi-1080p", ssgi_w == 720u && ssgi_h == 540u, true);
    recomp_ssgi_target_size(1920u, 1440u, ssgi_w, ssgi_h);
    ok &= expect_flag("ssgi-1440p", ssgi_w == 960u && ssgi_h == 720u, true);
    recomp_ssgi_target_size(2880u, 2160u, ssgi_w, ssgi_h);
    ok &= expect_flag("ssgi-4k", ssgi_w == 720u && ssgi_h == 540u, true);

    if (!ok) return 1;
    std::puts("PASS 2D texcoord clamp and draw shader variants");
    return 0;
}
