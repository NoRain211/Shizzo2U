// SPDX-License-Identifier: GPL-3.0-or-later
/* SDL_GPU dynamic directional shadow map pass (d3d_shadow.h has the math and
   HLSL), included inside d3d_presenter_sdl_gpu.cpp's anonymous namespace. */
#ifndef DOA2U_RECOMP_D3D_SHADOW_SDL_H
#define DOA2U_RECOMP_D3D_SHADOW_SDL_H

void releaseShadow(RecompD3dPresenter *presenter)
{
    for (SDL_GPUGraphicsPipeline *p : {presenter->shadow_caster_pipeline, presenter->shadow_apply_pipeline}) {
        if (p != nullptr) SDL_ReleaseGPUGraphicsPipeline(presenter->device, p);
    }
    presenter->shadow_caster_pipeline = presenter->shadow_apply_pipeline = nullptr;
    if (presenter->shadow_map != nullptr) SDL_ReleaseGPUTexture(presenter->device, presenter->shadow_map);
    presenter->shadow_map = nullptr;
    if (presenter->shadow_vb != nullptr) SDL_ReleaseGPUBuffer(presenter->device, presenter->shadow_vb);
    if (presenter->shadow_ib != nullptr) SDL_ReleaseGPUBuffer(presenter->device, presenter->shadow_ib);
    if (presenter->shadow_transfer != nullptr) SDL_ReleaseGPUTransferBuffer(presenter->device, presenter->shadow_transfer);
    presenter->shadow_vb = presenter->shadow_ib = nullptr;
    presenter->shadow_transfer = nullptr;
    presenter->shadow_vb_cap = presenter->shadow_ib_cap = presenter->shadow_transfer_cap = 0u;
    presenter->shadow_samples = SDL_GPU_SAMPLECOUNT_1;
    presenter->shadow_depth_reversed = false;
    presenter->shadow_scene.has_last_map = false;
    presenter->shadow_scene.clearStageCache();
    presenter->shadow_map_ready = false;
    presenter->shadow_failed = false;
    recomp_d3d_publish_shadow_map(false);
}

bool ensureShadowBuffers(RecompD3dPresenter *presenter, uint32_t vb_bytes, uint32_t ib_bytes)
{
    const uint32_t total = vb_bytes + ib_bytes;
    if (vb_bytes > presenter->shadow_vb_cap) {
        if (presenter->shadow_vb != nullptr) SDL_ReleaseGPUBuffer(presenter->device, presenter->shadow_vb);
        const uint32_t cap = std::max(vb_bytes, std::max(presenter->shadow_vb_cap * 2u, 262144u));
        SDL_GPUBufferCreateInfo info{SDL_GPU_BUFFERUSAGE_VERTEX, cap, 0u};
        presenter->shadow_vb = SDL_CreateGPUBuffer(presenter->device, &info);
        presenter->shadow_vb_cap = presenter->shadow_vb != nullptr ? cap : 0u;
        if (presenter->shadow_vb == nullptr) return false;
    }
    if (ib_bytes > presenter->shadow_ib_cap) {
        if (presenter->shadow_ib != nullptr) SDL_ReleaseGPUBuffer(presenter->device, presenter->shadow_ib);
        const uint32_t cap = std::max(ib_bytes, std::max(presenter->shadow_ib_cap * 2u, 262144u));
        SDL_GPUBufferCreateInfo info{SDL_GPU_BUFFERUSAGE_INDEX, cap, 0u};
        presenter->shadow_ib = SDL_CreateGPUBuffer(presenter->device, &info);
        presenter->shadow_ib_cap = presenter->shadow_ib != nullptr ? cap : 0u;
        if (presenter->shadow_ib == nullptr) return false;
    }
    if (total > presenter->shadow_transfer_cap) {
        if (presenter->shadow_transfer != nullptr)
            SDL_ReleaseGPUTransferBuffer(presenter->device, presenter->shadow_transfer);
        const uint32_t cap = std::max(total, std::max(presenter->shadow_transfer_cap * 2u, 524288u));
        SDL_GPUTransferBufferCreateInfo info{SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, cap, 0u};
        presenter->shadow_transfer = SDL_CreateGPUTransferBuffer(presenter->device, &info);
        presenter->shadow_transfer_cap = presenter->shadow_transfer != nullptr ? cap : 0u;
        if (presenter->shadow_transfer == nullptr) return false;
    }
    return true;
}

bool ensureShadow(RecompD3dPresenter *presenter)
{
    // A packet's map is made before its first draw makes the copy; one already made keeps its format.
    const bool reversed = presenter->msaa_depth_copy != nullptr
        ? presenter->msaa_depth_copy_reversed : depthCopyReversed(presenter);
    if (presenter->shadow_caster_pipeline != nullptr && presenter->shadow_apply_pipeline != nullptr &&
        presenter->shadow_map != nullptr && presenter->shadow_samples == presenter->msaa &&
        presenter->shadow_depth_reversed == reversed) {
        return true;
    }
    releaseShadow(presenter);

    SDL_GPUTextureFormat map_format = SDL_GPU_TEXTUREFORMAT_INVALID;
    for (const SDL_GPUTextureFormat fmt : {SDL_GPU_TEXTUREFORMAT_D32_FLOAT, SDL_GPU_TEXTUREFORMAT_D24_UNORM,
            SDL_GPU_TEXTUREFORMAT_D16_UNORM}) {
        if (SDL_GPUTextureSupportsFormat(presenter->device, fmt, SDL_GPU_TEXTURETYPE_2D,
                SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER)) {
            map_format = fmt;
            break;
        }
    }
    if (map_format == SDL_GPU_TEXTUREFORMAT_INVALID) {
        std::fprintf(stderr, "recomp d3d presenter: shadow map depth format unsupported\n");
        return false;
    }
    presenter->shadow_map = createTexture(presenter, SDL_GPU_TEXTURETYPE_2D, map_format,
        SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER,
        kRecompShadowMapSize * kRecompShadowTiles, kRecompShadowMapSize);
    if (presenter->shadow_map == nullptr) {
        std::fprintf(stderr, "recomp d3d presenter: shadow map create failed: %s\n", SDL_GetError());
        releaseShadow(presenter);
        return false;
    }

    const std::string caster_hlsl =
        "[[vk::binding(0, RECOMP_UNIFORM_SET)]] cbuffer Shadow : register(b0) { " RECOMP_SHADOW_FIELDS " };\n"
        "struct VSIn { [[vk::location(0)]] float3 pos : POSITION; };\n"
        RECOMP_SHADOW_CASTER_HLSL
        "CasterOut vs_main(VSIn input) { return recompShadowCaster(input.pos); }\n"
        "void ps_main(CasterOut input) { clip(input.inside); }\n";
    SDL_GPUShader *caster_vs = createShader(presenter, caster_hlsl, true, {}, 0u, 1u, "vs_main");
    SDL_GPUShader *caster_ps = createShader(presenter, caster_hlsl, false, {}, 0u, 0u, "ps_main");
    if (caster_vs != nullptr && caster_ps != nullptr) {
        SDL_GPUVertexBufferDescription vb_desc{};
        vb_desc.slot = 0u;
        vb_desc.pitch = 12u;
        vb_desc.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;
        SDL_GPUVertexAttribute attr{};
        attr.location = 0u;
        attr.buffer_slot = 0u;
        attr.format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3;
        attr.offset = 0u;
        SDL_GPUGraphicsPipelineCreateInfo info{};
        info.vertex_shader = caster_vs;
        info.fragment_shader = caster_ps;
        info.vertex_input_state.vertex_buffer_descriptions = &vb_desc;
        info.vertex_input_state.num_vertex_buffers = 1u;
        info.vertex_input_state.vertex_attributes = &attr;
        info.vertex_input_state.num_vertex_attributes = 1u;
        info.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
        info.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
        info.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
        info.rasterizer_state.enable_depth_bias = true;
        // A D16 step is 256 times as large.
        info.rasterizer_state.depth_bias_constant_factor =
            kRecompShadowDepthBias / (map_format == SDL_GPU_TEXTUREFORMAT_D16_UNORM ? 256.0f : 1.0f);
        info.rasterizer_state.depth_bias_clamp = kRecompShadowBiasClamp;
        info.rasterizer_state.depth_bias_slope_factor = kRecompShadowSlopeBias;
        info.depth_stencil_state.enable_depth_test = true;
        info.depth_stencil_state.enable_depth_write = true;
        info.depth_stencil_state.compare_op = SDL_GPU_COMPAREOP_LESS_OR_EQUAL;
        info.target_info.has_depth_stencil_target = true;
        info.target_info.depth_stencil_format = map_format;
        presenter->shadow_caster_pipeline = SDL_CreateGPUGraphicsPipeline(presenter->device, &info);
    }
    if (caster_vs != nullptr) SDL_ReleaseGPUShader(presenter->device, caster_vs);
    if (caster_ps != nullptr) SDL_ReleaseGPUShader(presenter->device, caster_ps);

    const std::string apply_hlsl = std::string(
        "[[vk::binding(0, 2)]] Texture2D<float4> sh_depth : register(t0);\n"
        "[[vk::binding(0, 2)]] SamplerState sh_depth_smp : register(s0);\n"
        "[[vk::binding(1, 2)]] Texture2D<float4> sh_map : register(t1);\n"
        "[[vk::binding(1, 2)]] SamplerState sh_map_smp : register(s1);\n"
        "[[vk::binding(0, RECOMP_UNIFORM_SET)]] cbuffer Shadow : register(b0) { " RECOMP_SHADOW_FIELDS " };\n"
        "float recompShadowDepthAt(int2 p) {\n"
        "#ifdef RECOMP_SHADOW_REVERSED_DEPTH\n"
        " return 1.0 - sh_depth.Load(int3(p, 0)).x;\n"
        "#else\n"
        " return sh_depth.Load(int3(p, 0)).x;\n"
        "#endif\n"
        "}\n"
        "float recompShadowMapAt(float2 uv) { return sh_map.SampleLevel(sh_map_smp, uv, 0.0).x; }\n"
        RECOMP_FULLSCREEN_TRIANGLE_VS RECOMP_SHADOW_APPLY_HLSL
        "float4 ps_main(float4 p : SV_Position) : SV_Target { return recompShadowApply(p); }\n");
    SDL_GPUColorTargetBlendState mul_blend{};
    mul_blend.enable_blend = true;
    mul_blend.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
    mul_blend.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_COLOR;
    mul_blend.color_blend_op = SDL_GPU_BLENDOP_ADD;
    mul_blend.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
    mul_blend.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
    mul_blend.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
    const std::vector<std::string> defines =
        reversed ? std::vector<std::string>{"RECOMP_SHADOW_REVERSED_DEPTH=1"} : std::vector<std::string>{};
    presenter->shadow_apply_pipeline = createFullscreenPipeline(presenter, apply_hlsl, 2u, 1u,
        SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM, &mul_blend, presenter->msaa, defines);

    if (presenter->shadow_caster_pipeline == nullptr || presenter->shadow_apply_pipeline == nullptr) {
        std::fprintf(stderr, "recomp d3d presenter: shadow map pipelines unavailable: %s\n", SDL_GetError());
        releaseShadow(presenter);
        return false;
    }
    presenter->shadow_samples = presenter->msaa;
    presenter->shadow_depth_reversed = reversed;
    return true;
}

/* Fills a lit draw's forward fighter shadow constants and returns bindings, or
   for a fighter its copy in shadowed with the live map at t7: the resolved ones
   keep white there, as they are cached. */
const DrawBindings &applyShadowForward(const RecompD3dPresenter *presenter, const DrawBindings &bindings,
    DrawBindings &shadowed, RecompD3dDrawConstants &constants)
{
    if (!constants.has_pixel_lighting) return bindings;
    // Zeroed, not skipped, without a map and for stage props: consecutive draws reuse these constants.
    const bool fighters = presenter->shadow_map_ready && presenter->shadow_map != nullptr &&
        recomp_shadow_fighters_drawing(presenter->shadow_scene);
    recomp_shadow_forward_constants(presenter->shadow_scene, fighters, constants.lighting + kRecompD3dDrawShadowOffset);
    if (!fighters) return bindings;
    shadowed = bindings;
    shadowed.textures[7] = presenter->shadow_map;
    return shadowed;
}

// Renders the frame's caster batch into the shadow map with light_vp from constants.
bool rasterizeShadow(RecompD3dPresenter *presenter, const RecompShadowConstants &constants)
{
    const RecompShadowScene &scene = presenter->shadow_scene;
    const uint32_t vb_bytes = static_cast<uint32_t>(scene.vertices.size() * sizeof(float));
    const uint32_t ib_bytes = static_cast<uint32_t>(scene.indices.size() * sizeof(uint32_t));
    if (vb_bytes == 0u || ib_bytes == 0u || !ensureShadowBuffers(presenter, vb_bytes, ib_bytes)) return false;
    // Queued draws may sample the map at t7; they draw before it changes.
    flushSegment(presenter);
    SDL_GPUCommandBuffer *commands = commandBuffer(presenter);
    if (commands == nullptr) return false;
    void *mapped = SDL_MapGPUTransferBuffer(presenter->device, presenter->shadow_transfer, true);
    if (mapped == nullptr) return false;
    std::memcpy(mapped, scene.vertices.data(), vb_bytes);
    std::memcpy(static_cast<uint8_t *>(mapped) + vb_bytes, scene.indices.data(), ib_bytes);
    SDL_UnmapGPUTransferBuffer(presenter->device, presenter->shadow_transfer);

    SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(commands);
    if (cp == nullptr) return false;
    SDL_GPUTransferBufferLocation vsrc{presenter->shadow_transfer, 0u};
    SDL_GPUBufferRegion vdst{presenter->shadow_vb, 0u, vb_bytes};
    SDL_UploadToGPUBuffer(cp, &vsrc, &vdst, true);
    SDL_GPUTransferBufferLocation isrc{presenter->shadow_transfer, vb_bytes};
    SDL_GPUBufferRegion idst{presenter->shadow_ib, 0u, ib_bytes};
    SDL_UploadToGPUBuffer(cp, &isrc, &idst, true);
    SDL_EndGPUCopyPass(cp);

    SDL_GPUDepthStencilTargetInfo ds{};
    ds.texture = presenter->shadow_map;
    ds.clear_depth = 1.0f;
    ds.load_op = SDL_GPU_LOADOP_CLEAR;
    ds.store_op = SDL_GPU_STOREOP_STORE;
    ds.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
    ds.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
    SDL_GPURenderPass *pass = SDL_BeginGPURenderPass(commands, nullptr, 0u, &ds);
    if (pass == nullptr) return false;
    SDL_BindGPUGraphicsPipeline(pass, presenter->shadow_caster_pipeline);
    SDL_GPUBufferBinding vbind{presenter->shadow_vb, 0u};
    SDL_GPUBufferBinding ibind{presenter->shadow_ib, 0u};
    SDL_BindGPUVertexBuffers(pass, 0u, &vbind, 1u);
    SDL_BindGPUIndexBuffer(pass, &ibind, SDL_GPU_INDEXELEMENTSIZE_32BIT);
    for (uint32_t tile = 0u; tile < kRecompShadowTiles; ++tile) {
        const float size = static_cast<float>(kRecompShadowMapSize);
        const SDL_GPUViewport vp{size * static_cast<float>(tile), 0.0f, size, size, 0.0f, 1.0f};
        const RecompShadowConstants tile_constants = recomp_shadow_tile_constants(constants, tile);
        SDL_SetGPUViewport(pass, &vp);
        SDL_PushGPUVertexUniformData(commands, 0u, &tile_constants, sizeof tile_constants);
        SDL_DrawGPUIndexedPrimitives(pass, static_cast<uint32_t>(scene.indices.size()), 1u, 0u, 0, 0u);
    }
    SDL_EndGPURenderPass(pass);
    return true;
}

bool runShadow(RecompD3dPresenter *presenter)
{
    presenter->shadow_scene.done = true;
    if (recomp_d3d_draw_shadows_mode() != RECOMP_D3D_SHADOWS_MAP) return false;
    // A prepared packet shades only the stage here; the fighters take the map forward.
    const bool prepared = presenter->shadow_packet_prepared;
    if (prepared && (!presenter->shadow_map_ready || !presenter->shadow_scene.has_stage)) return false;
    const bool copy = presenter->msaa_count > 1u;
    if (copy && (presenter->msaa_depth_copy == nullptr || presenter->msaa_depth_copy_failed)) {
        presenter->shadow_failed = true;
        presenter->shadow_map_ready = false;
        return false;
    }
    if (!ensureShadow(presenter)) {
        presenter->shadow_failed = true;
        return false;
    }

    const uint32_t mw = mainWidth(presenter), mh = mainHeight(presenter);
    const bool reuse = prepared || (presenter->shadow_reuse_map && presenter->shadow_scene.has_last_map);
    RecompShadowConstants constants{};
    if (!recomp_shadow_prepare(presenter->shadow_scene, mw, mh, reuse, constants)) return false;
    if (!reuse && !rasterizeShadow(presenter, constants)) {
        presenter->shadow_scene.has_last_map = false;  // a map that was not drawn must not be reused
        return false;
    }

    flushSegment(presenter);
    SDL_GPUCommandBuffer *commands = commandBuffer(presenter);
    if (commands == nullptr) return false;

    SDL_GPUTexture *const depth_src = copy ? presenter->msaa_depth_copy_resolved : presenter->main_depth;
    if (copy && !resolveDepthCopy(presenter)) return false;
    if (!copy) flushPendingClearFor(presenter, depth_src);

    const SDL_GPUTextureSamplerBinding bindings[2] = {
        {depth_src, presenter->point_sampler},
        {presenter->shadow_map, presenter->point_sampler}
    };
    SDL_GPUColorTargetInfo target{};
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
        SDL_BindGPUGraphicsPipeline(pass, presenter->shadow_apply_pipeline);
        SDL_BindGPUFragmentSamplers(pass, 0u, bindings, 2u);
        SDL_PushGPUFragmentUniformData(commands, 0u, &constants, sizeof constants);
        SDL_DrawGPUPrimitives(pass, 3u, 1u, 0u, 0u);
        SDL_EndGPURenderPass(pass);
        markMainWritten(presenter);
        return true;
    }
    if (had_clear) queueColorClear(presenter, presenter->main_color, pending_clear);
    return false;
}

#endif
