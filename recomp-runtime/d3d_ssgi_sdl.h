// SPDX-License-Identifier: GPL-3.0-or-later
/* SDL_GPU cross-platform SSGI passes (d3d_ssgi.h has the math and HLSL),
   included inside d3d_presenter_sdl_gpu.cpp's anonymous namespace. */
#ifndef DOA2U_RECOMP_D3D_SSGI_SDL_H
#define DOA2U_RECOMP_D3D_SSGI_SDL_H

void releaseSsgi(RecompD3dPresenter *presenter)
{
    for (SDL_GPUGraphicsPipeline *p : {presenter->ssgi_pack_pipeline, presenter->ssgi_trace_pipeline,
            presenter->ssgi_blur_pipeline, presenter->ssgi_apply_ao_pipeline, presenter->ssgi_apply_bounce_pipeline}) {
        if (p != nullptr) SDL_ReleaseGPUGraphicsPipeline(presenter->device, p);
    }
    presenter->ssgi_pack_pipeline = presenter->ssgi_trace_pipeline = presenter->ssgi_blur_pipeline =
        presenter->ssgi_apply_ao_pipeline = presenter->ssgi_apply_bounce_pipeline = nullptr;
    for (SDL_GPUTexture *t : {presenter->ssgi_packed, presenter->ssgi_work[0], presenter->ssgi_work[1]}) {
        if (t != nullptr) SDL_ReleaseGPUTexture(presenter->device, t);
    }
    presenter->ssgi_packed = presenter->ssgi_work[0] = presenter->ssgi_work[1] = nullptr;
    presenter->ssgi_history = {};
    presenter->ssgi_failed = false;
    presenter->ssgi_width = presenter->ssgi_height = 0u;
    presenter->ssgi_samples = SDL_GPU_SAMPLECOUNT_1;
    presenter->ssgi_depth_reversed = false;
}

bool ensureSsgi(RecompD3dPresenter *presenter)
{
    uint32_t width = 0u, height = 0u;
    recomp_ssgi_target_size(mainWidth(presenter), mainHeight(presenter), width, height);
    const bool reversed = presenter->msaa_count > 1u && presenter->msaa_depth_copy_reversed;
    if (presenter->ssgi_pack_pipeline != nullptr && presenter->ssgi_width == width &&
        presenter->ssgi_height == height && presenter->ssgi_samples == presenter->msaa &&
        presenter->ssgi_depth_reversed == reversed) {
        return true;
    }
    releaseSsgi(presenter);

    const std::string pack_hlsl = std::string(
        "[[vk::binding(0, 2)]] Texture2D<float4> ssgi_depth : register(t0);\n"
        "[[vk::binding(0, 2)]] SamplerState ssgi_depth_smp : register(s0);\n"
        "[[vk::binding(1, 2)]] Texture2D<float4> ssgi_color : register(t1);\n"
        "[[vk::binding(1, 2)]] SamplerState ssgi_color_smp : register(s1);\n"
        "[[vk::binding(0, RECOMP_UNIFORM_SET)]] cbuffer Ssgi : register(b0) { " RECOMP_SSGI_FIELDS " };\n"
        "float recompSsgiDepthAt(int2 p) {\n"
        "#ifdef RECOMP_SSGI_REVERSED_DEPTH\n"
        " return 1.0 - ssgi_depth.Load(int3(p, 0)).x;\n"
        "#else\n"
        " return ssgi_depth.Load(int3(p, 0)).x;\n"
        "#endif\n"
        "}\n"
        "[[vk::binding(2, 2)]] Texture2D<float4> ssgi_history : register(t2);\n"
        "[[vk::binding(2, 2)]] SamplerState ssgi_history_smp : register(s2);\n"
        RECOMP_FULLSCREEN_TRIANGLE_VS RECOMP_SSGI_PACK_HLSL
        "float4 ps_main(float4 p : SV_Position) : SV_Target { return recompSsgiPack(p); }\n");

    const std::string trace_hlsl = std::string(
        "[[vk::binding(0, 2)]] Texture2D<float4> ssgi_packed : register(t0);\n"
        "[[vk::binding(0, 2)]] SamplerState ssgi_packed_smp : register(s0);\n"
        "[[vk::binding(0, RECOMP_UNIFORM_SET)]] cbuffer Ssgi : register(b0) { " RECOMP_SSGI_FIELDS " };\n"
        RECOMP_FULLSCREEN_TRIANGLE_VS RECOMP_SSGI_TRACE_HLSL
        "float4 ps_main(float4 p : SV_Position) : SV_Target { return recompSsgiTrace(p); }\n");

    const std::string blur_hlsl = std::string(
        "[[vk::binding(0, 2)]] Texture2D<float4> ssgi_packed : register(t0);\n"
        "[[vk::binding(0, 2)]] SamplerState ssgi_packed_smp : register(s0);\n"
        "[[vk::binding(1, 2)]] Texture2D<float4> ssgi_src : register(t1);\n"
        "[[vk::binding(1, 2)]] SamplerState ssgi_src_smp : register(s1);\n"
        "[[vk::binding(0, RECOMP_UNIFORM_SET)]] cbuffer Ssgi : register(b0) { " RECOMP_SSGI_FIELDS " };\n"
        RECOMP_FULLSCREEN_TRIANGLE_VS RECOMP_SSGI_BLUR_HLSL
        "float4 ps_main(float4 p : SV_Position) : SV_Target { return recompSsgiBlur(p); }\n");

    const std::string apply_ao_hlsl = std::string(
        "[[vk::binding(0, 2)]] Texture2D<float4> ssgi_value : register(t0);\n"
        "[[vk::binding(0, 2)]] SamplerState ssgi_sampler : register(s0);\n"
        RECOMP_FULLSCREEN_TRIANGLE_FN_HLSL
        "struct VSOut { float4 pos : SV_Position; [[vk::location(0)]] float2 uv : TEXCOORD0; };\n"
        "VSOut vs_main(uint id : SV_VertexID) { VSOut o; recompFullscreenTriangle(id, o.pos, o.uv); return o; }\n"
        RECOMP_SSGI_APPLY_AO_HLSL
        "float4 ps_main(VSOut i) : SV_Target { return recompSsgiApplyAo(i.uv); }\n");

    const std::string apply_bounce_hlsl = std::string(
        "[[vk::binding(0, 2)]] Texture2D<float4> ssgi_value : register(t0);\n"
        "[[vk::binding(0, 2)]] SamplerState ssgi_sampler : register(s0);\n"
        RECOMP_FULLSCREEN_TRIANGLE_FN_HLSL
        "struct VSOut { float4 pos : SV_Position; [[vk::location(0)]] float2 uv : TEXCOORD0; };\n"
        "VSOut vs_main(uint id : SV_VertexID) { VSOut o; recompFullscreenTriangle(id, o.pos, o.uv); return o; }\n"
        RECOMP_SSGI_APPLY_BOUNCE_HLSL
        "float4 ps_main(VSOut i) : SV_Target { return recompSsgiApplyBounce(i.uv); }\n");

    const auto makeBlend = [](SDL_GPUBlendFactor src, SDL_GPUBlendFactor dst) {
        SDL_GPUColorTargetBlendState blend{};
        blend.enable_blend = true;
        blend.src_color_blendfactor = src;
        blend.dst_color_blendfactor = dst;
        blend.color_blend_op = SDL_GPU_BLENDOP_ADD;
        blend.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
        blend.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        blend.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
        return blend;
    };
    const SDL_GPUColorTargetBlendState mul_blend =
        makeBlend(SDL_GPU_BLENDFACTOR_ZERO, SDL_GPU_BLENDFACTOR_SRC_COLOR);
    // Soft screen blend avoids clipping.
    const SDL_GPUColorTargetBlendState add_blend =
        makeBlend(SDL_GPU_BLENDFACTOR_ONE_MINUS_DST_COLOR, SDL_GPU_BLENDFACTOR_ONE);

    const std::vector<std::string> pack_defines =
        reversed ? std::vector<std::string>{"RECOMP_SSGI_REVERSED_DEPTH=1"} : std::vector<std::string>{};
    presenter->ssgi_pack_pipeline = createFullscreenPipeline(presenter, pack_hlsl, 3u, 1u,
        SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT, nullptr, SDL_GPU_SAMPLECOUNT_1, pack_defines);
    presenter->ssgi_trace_pipeline = createFullscreenPipeline(presenter, trace_hlsl, 1u, 1u,
        SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT);
    presenter->ssgi_blur_pipeline = createFullscreenPipeline(presenter, blur_hlsl, 2u, 1u,
        SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT);
    presenter->ssgi_apply_ao_pipeline = createFullscreenPipeline(presenter, apply_ao_hlsl, 1u, 0u,
        SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM, &mul_blend, presenter->msaa);
    presenter->ssgi_apply_bounce_pipeline = createFullscreenPipeline(presenter, apply_bounce_hlsl, 1u, 0u,
        SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM, &add_blend, presenter->msaa);

    const SDL_GPUTextureUsageFlags usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
    if (presenter->ssgi_pack_pipeline != nullptr && presenter->ssgi_trace_pipeline != nullptr &&
        presenter->ssgi_blur_pipeline != nullptr && presenter->ssgi_apply_ao_pipeline != nullptr &&
        presenter->ssgi_apply_bounce_pipeline != nullptr) {
        presenter->ssgi_packed = createTexture(presenter, SDL_GPU_TEXTURETYPE_2D,
            SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT, usage, width, height);
        presenter->ssgi_work[0] = createTexture(presenter, SDL_GPU_TEXTURETYPE_2D,
            SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT, usage, width, height);
        presenter->ssgi_work[1] = createTexture(presenter, SDL_GPU_TEXTURETYPE_2D,
            SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT, usage, width, height);
    }
    if (presenter->ssgi_packed == nullptr || presenter->ssgi_work[0] == nullptr ||
        presenter->ssgi_work[1] == nullptr) {
        std::fprintf(stderr, "recomp d3d presenter: SSGI unavailable: %s\n", SDL_GetError());
        releaseSsgi(presenter);
        return false;
    }
    presenter->ssgi_width = width;
    presenter->ssgi_height = height;
    presenter->ssgi_samples = presenter->msaa;
    presenter->ssgi_depth_reversed = reversed;
    return true;
}

bool runSsgi(RecompD3dPresenter *presenter)
{
    presenter->ssgi_done = true;
    if (recomp_d3d_draw_gi_mode() == RECOMP_D3D_GI_RTGI && !presenter->rtgi_fallback_logged) {
        presenter->rtgi_fallback_logged = true;
        std::fprintf(stderr,
            "recomp d3d presenter: DXR RTGI requires Windows Direct3D 11 + DXR 1.1; "
            "falling back to cross-platform SSGI on SDL_GPU\n");
    }
    if (!presenter->shadow_scene.has_projection || !recomp_scene_projection(presenter->shadow_scene.projection))
        return false;
    const bool copy = presenter->msaa_count > 1u;
    if (copy && (presenter->msaa_depth_copy == nullptr || presenter->msaa_depth_copy_failed)) return false;
    if (!ensureSsgi(presenter)) {
        presenter->ssgi_failed = true;
        return false;
    }

    flushSegment(presenter);
    SDL_GPUCommandBuffer *commands = commandBuffer(presenter);
    if (commands == nullptr) return false;

    const uint32_t mw = mainWidth(presenter), mh = mainHeight(presenter);
    const auto &camera = presenter->shadow_scene.camera;
    RecompSsgiConstants constants = recomp_ssgi_constants(presenter->shadow_scene.projection,
        mw, mh, presenter->ssgi_width, presenter->ssgi_height, presenter->shadow_scene.fog,
        camera.valid ? camera.viewport : nullptr);
    const bool reuse = presenter->shadow_reuse_map && camera.valid &&
        presenter->ssgi_history.reproject(camera.view_projection, constants);
    if (!reuse) presenter->ssgi_history.valid = false;

    SDL_GPUTexture *const depth_src = copy ? presenter->msaa_depth_copy_resolved : presenter->main_depth;
    if (copy && !resolveDepthCopy(presenter)) return false;
    if (!copy) flushPendingClearFor(presenter, depth_src);
    if (!reuse) resolveMain(presenter);
    SDL_GPUTexture *const color_src = reuse ? presenter->ssgi_work[0] : presenter->main_resolve;
    if (color_src == nullptr) return false;

    // Pack a fresh scene or reproject the retained trace into the spare target.
    const SDL_GPUTextureSamplerBinding pack_in[3] = {
        {depth_src, presenter->point_sampler},
        {color_src, presenter->filter_sampler},
        {reuse ? presenter->ssgi_packed : presenter->white_texture, presenter->point_sampler}
    };
    SDL_GPUColorTargetInfo target{};
    target.texture = reuse ? presenter->ssgi_work[1] : presenter->ssgi_packed;
    target.load_op = SDL_GPU_LOADOP_DONT_CARE;
    target.store_op = SDL_GPU_STOREOP_STORE;
    if (SDL_GPURenderPass *pass = SDL_BeginGPURenderPass(commands, &target, 1u, nullptr)) {
        SDL_BindGPUGraphicsPipeline(pass, presenter->ssgi_pack_pipeline);
        SDL_BindGPUFragmentSamplers(pass, 0u, pack_in, 3u);
        SDL_PushGPUFragmentUniformData(commands, 0u, &constants, sizeof constants);
        SDL_DrawGPUPrimitives(pass, 3u, 1u, 0u, 0u);
        SDL_EndGPURenderPass(pass);
    } else return false;

    if (!reuse) {
        // Pass 1: trace SSGI + contact occlusion -> ssgi_work[0]
        const SDL_GPUTextureSamplerBinding trace_in = {presenter->ssgi_packed, presenter->point_sampler};
        target.texture = presenter->ssgi_work[0];
        if (SDL_GPURenderPass *pass = SDL_BeginGPURenderPass(commands, &target, 1u, nullptr)) {
            SDL_BindGPUGraphicsPipeline(pass, presenter->ssgi_trace_pipeline);
            SDL_BindGPUFragmentSamplers(pass, 0u, &trace_in, 1u);
            SDL_PushGPUFragmentUniformData(commands, 0u, &constants, sizeof constants);
            SDL_DrawGPUPrimitives(pass, 3u, 1u, 0u, 0u);
            SDL_EndGPURenderPass(pass);
        } else return false;

        // Pass 2: H bilateral blur -> ssgi_work[1]
        constants.blur_step[0] = 1.0f; constants.blur_step[1] = 0.0f;
        const SDL_GPUTextureSamplerBinding blur_h[2] = {
            {presenter->ssgi_packed, presenter->point_sampler},
            {presenter->ssgi_work[0], presenter->point_sampler}
        };
        target.texture = presenter->ssgi_work[1];
        if (SDL_GPURenderPass *pass = SDL_BeginGPURenderPass(commands, &target, 1u, nullptr)) {
            SDL_BindGPUGraphicsPipeline(pass, presenter->ssgi_blur_pipeline);
            SDL_BindGPUFragmentSamplers(pass, 0u, blur_h, 2u);
            SDL_PushGPUFragmentUniformData(commands, 0u, &constants, sizeof constants);
            SDL_DrawGPUPrimitives(pass, 3u, 1u, 0u, 0u);
            SDL_EndGPURenderPass(pass);
        } else return false;

        // Pass 3: V bilateral blur -> ssgi_work[0]
        constants.blur_step[0] = 0.0f; constants.blur_step[1] = 1.0f;
        const SDL_GPUTextureSamplerBinding blur_v[2] = {
            {presenter->ssgi_packed, presenter->point_sampler},
            {presenter->ssgi_work[1], presenter->point_sampler}
        };
        target.texture = presenter->ssgi_work[0];
        if (SDL_GPURenderPass *pass = SDL_BeginGPURenderPass(commands, &target, 1u, nullptr)) {
            SDL_BindGPUGraphicsPipeline(pass, presenter->ssgi_blur_pipeline);
            SDL_BindGPUFragmentSamplers(pass, 0u, blur_v, 2u);
            SDL_PushGPUFragmentUniformData(commands, 0u, &constants, sizeof constants);
            SDL_DrawGPUPrimitives(pass, 3u, 1u, 0u, 0u);
            SDL_EndGPURenderPass(pass);
        } else return false;
        presenter->ssgi_history.traced(camera.view_projection, constants, camera.valid);
    } else {
        ++presenter->ssgi_history.reuses;
        presenter->ssgi_history.used = true;
    }

    // Pass 4A + 4B: composite AO + bounce onto main_color inside one render pass
    const SDL_GPUTextureSamplerBinding gi_tex = {presenter->ssgi_work[reuse ? 1 : 0], presenter->filter_sampler};
    target = SDL_GPUColorTargetInfo{};
    target.texture = presenter->main_color;
    SDL_FColor pending_clear{};
    const bool had_clear = takeColorClear(presenter, presenter->main_color, pending_clear);
    if (had_clear) {
        target.load_op = SDL_GPU_LOADOP_CLEAR;
        target.clear_color = pending_clear;
    } else {
        target.load_op = SDL_GPU_LOADOP_LOAD;
    }
    target.store_op = SDL_GPU_STOREOP_STORE;
    if (SDL_GPURenderPass *pass = SDL_BeginGPURenderPass(commands, &target, 1u, nullptr)) {
        SDL_BindGPUGraphicsPipeline(pass, presenter->ssgi_apply_ao_pipeline);
        SDL_BindGPUFragmentSamplers(pass, 0u, &gi_tex, 1u);
        SDL_DrawGPUPrimitives(pass, 3u, 1u, 0u, 0u);

        SDL_BindGPUGraphicsPipeline(pass, presenter->ssgi_apply_bounce_pipeline);
        SDL_BindGPUFragmentSamplers(pass, 0u, &gi_tex, 1u);
        SDL_DrawGPUPrimitives(pass, 3u, 1u, 0u, 0u);
        SDL_EndGPURenderPass(pass);
        markMainWritten(presenter);
    } else {
        if (had_clear) queueColorClear(presenter, presenter->main_color, pending_clear);
        return false;
    }
    return true;
}

#endif
