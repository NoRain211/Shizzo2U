// SPDX-License-Identifier: GPL-3.0-or-later
/* The SDL_GPU presenter's MSAA depth copy that dynamic shadows, SSGI and motion
   vectors read, included inside its anonymous namespace after the helpers it
   reuses. */
#ifndef DOA2U_RECOMP_D3D_DEPTH_COPY_SDL_H
#define DOA2U_RECOMP_D3D_DEPTH_COPY_SDL_H

/* SDL_GPU can neither sample nor resolve a multisampled depth target, so with
   MSAA the main target's draws also write their depth to a second color target
   (msaaDepthCopy) that these passes read after resolveDepthCopy. */
void releaseMsaaDepthCopy(RecompD3dPresenter *presenter)
{
    ++presenter->resource_generation;  // ResolvedDraw names the depth copy and its shaders
    for (SDL_GPUTexture *texture : {presenter->msaa_depth_copy, presenter->msaa_depth_copy_resolved}) {
        dropPendingClearFor(presenter, texture);
        if (texture != nullptr) SDL_ReleaseGPUTexture(presenter->device, texture);
    }
    presenter->msaa_depth_copy = presenter->msaa_depth_copy_resolved = nullptr;
    presenter->msaa_depth_copy_format = SDL_GPU_TEXTUREFORMAT_R32_FLOAT;
    presenter->msaa_depth_copy_reversed = false;
    presenter->msaa_depth_copy_failed = false;
    presenter->depth_copy_state = DepthCopyState::Discarded;
    presenter->segment.depth_copy = nullptr;
}

// Motion vectors, dynamic shadows and SSGI read the depth copy until each has run this frame.
bool depthCopyPending(const RecompD3dPresenter *p)
{
    return (p->motion.vectors && !p->motion_done) ||
        (recomp_d3d_draw_shadows_mode() == RECOMP_D3D_SHADOWS_MAP && !p->shadow_scene.done && !p->shadow_failed) ||
        (recomp_d3d_draw_gi_mode() != RECOMP_D3D_GI_OFF && !p->ssgi_done && !p->ssgi_failed);
}

// Whether the settings have draws write the depth copy at all.
bool depthCopyWanted(const RecompD3dPresenter *presenter)
{
    return presenter->msaa_count > 1u && (presenter->motion.vectors ||
        recomp_d3d_draw_shadows_mode() == RECOMP_D3D_SHADOWS_MAP || recomp_d3d_draw_gi_mode() != RECOMP_D3D_GI_OFF);
}

// Whether the main target's draws with MSAA also write the depth copy.
bool msaaDepthSink(const RecompD3dPresenter *presenter, SDL_GPUTexture *color, SDL_GPUTexture *depth)
{
    if (presenter->msaa_count <= 1u || color != presenter->main_color || depth == nullptr ||
        depth != presenter->main_depth) return false;
    return depthCopyPending(presenter) && !presenter->msaa_depth_copy_failed;
}

bool depthCopySupports(const RecompD3dPresenter *presenter, SDL_GPUTextureFormat format)
{
    return SDL_GPUTextureSupportsSampleCount(presenter->device, format, presenter->msaa) &&
        SDL_GPUTextureSupportsFormat(presenter->device, format, SDL_GPU_TEXTURETYPE_2D,
            SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER);
}

/* Without motion vectors, the copy stores 1 - z in R16_FLOAT: reversed float keeps
   ~0.1% relative depth precision all the way to the far plane while halving
   4K 8x MSAA VRAM & ROP traffic. */
bool depthCopyReversed(const RecompD3dPresenter *presenter)
{
    return presenter->msaa_count > 1u && !presenter->motion.vectors &&
        depthCopySupports(presenter, SDL_GPU_TEXTUREFORMAT_R16_FLOAT);
}

/* The draws write their depth to this second color target too, which the
   shadow, SSGI and motion passes resolve. Null when the device cannot make it. */
SDL_GPUTexture *msaaDepthCopy(RecompD3dPresenter *presenter)
{
    if (presenter->msaa_depth_copy != nullptr) {
        if (presenter->depth_copy_state == DepthCopyState::Discarded) {
            const float v = presenter->msaa_depth_copy_reversed ? (1.0f - presenter->last_depth_clear) : presenter->last_depth_clear;
            const SDL_FColor clear = {v, v, v, v};
            queueColorClear(presenter, presenter->msaa_depth_copy, clear);
            presenter->depth_copy_state = DepthCopyState::Dirty;
        }
        return presenter->msaa_depth_copy;
    }
    const bool reversed = depthCopyReversed(presenter);
    const SDL_GPUTextureFormat format = reversed ? SDL_GPU_TEXTUREFORMAT_R16_FLOAT : SDL_GPU_TEXTUREFORMAT_R32_FLOAT;
    const uint32_t width = mainWidth(presenter), height = mainHeight(presenter);
    if (depthCopySupports(presenter, format)) {
        presenter->msaa_depth_copy = createTexture(presenter, SDL_GPU_TEXTURETYPE_2D, format,
            SDL_GPU_TEXTUREUSAGE_COLOR_TARGET, width, height, 1u, 1u, presenter->msaa);
        presenter->msaa_depth_copy_resolved = createTexture(presenter, SDL_GPU_TEXTURETYPE_2D, format,
            SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER, width, height);
    }
    if (presenter->msaa_depth_copy == nullptr || presenter->msaa_depth_copy_resolved == nullptr) {
        std::fprintf(stderr, "recomp d3d presenter: no depth-copy target at MSAA %u;"
            " shadows, GI and motion vectors that need it stay off\n", presenter->msaa_count);
        releaseMsaaDepthCopy(presenter);
        presenter->msaa_depth_copy_failed = true;
        return nullptr;
    }
    presenter->msaa_depth_copy_format = format;
    presenter->msaa_depth_copy_reversed = reversed;
    // Match the active main depth clear value until the scene draws.
    const float v = reversed ? (1.0f - presenter->last_depth_clear) : presenter->last_depth_clear;
    const SDL_FColor clear = {v, v, v, v};
    queueColorClear(presenter, presenter->msaa_depth_copy, clear);
    presenter->depth_copy_state = DepthCopyState::Dirty;
    return presenter->msaa_depth_copy;
}

/* Resolves the MSAA depth copy once per scene/draw batch; discards the MSAA
   source once no pass still needs it this frame. False when it could not: the
   resolved copy still holds an older frame. */
bool resolveDepthCopy(RecompD3dPresenter *presenter)
{
    if (presenter->depth_copy_state != DepthCopyState::Dirty) return true;
    const bool discard = !depthCopyPending(presenter);
    if (!resolveTarget(presenter, presenter->msaa_depth_copy, presenter->msaa_depth_copy_resolved, discard))
        return false;
    presenter->depth_copy_state = discard ? DepthCopyState::Discarded : DepthCopyState::Resolved;
    return true;
}

/* A draw whose depth-copy shader failed draws on without it, and the copy is
   freed; it stays off until a quality change. */
void dropMsaaDepthSink(RecompD3dPresenter *presenter, SDL_GPUTexture *color, SDL_GPUTexture *depth)
{
    presenter->msaa_depth_copy_failed = true;
    useTarget(presenter, color, depth);  // flushes the draws that wrote the copy
    releaseMsaaDepthCopy(presenter);
    presenter->msaa_depth_copy_failed = true;
}

/* At creation and on a live quality change (scale, MSAA, or depth copy): restart
   precompilation of draw shaders and saved pipelines off the render thread for
   the active settings, copied because a later quality change writes them. */
void restartPrecompile(RecompD3dPresenter *presenter)
{
    presenter->precompile_stop = true;
    if (presenter->precompile.joinable()) presenter->precompile.join();
    presenter->precompile_stop = false;
    presenter->depth_copy_wanted = depthCopyWanted(presenter);
    try {
        presenter->precompile = std::thread([presenter, scale = presenter->scale, msaa = presenter->msaa_count,
                depth_copy = presenter->depth_copy_wanted, motion = presenter->motion.vectors] {
            precompileDrawShaders(presenter, scale != 1.0f && !presenter->native_depth_bias, msaa, depth_copy, motion);
            precompilePipelines(presenter, scale, msaa);
        });
    } catch (const std::system_error &) {
        // They then compile on first use.
    }
}

/* Shadows and GI switch live, between frames: compile the depth copy's shaders when
   something starts to read it, and free it when nothing does. */
void updateMsaaDepthCopy(RecompD3dPresenter *presenter)
{
    if (depthCopyWanted(presenter) == presenter->depth_copy_wanted) return;
    if (!presenter->depth_copy_wanted) return restartPrecompile(presenter);
    presenter->depth_copy_wanted = false;
    flushAllSegments(presenter);
    releaseMsaaDepthCopy(presenter);
}

/* The draw shader's color as usual and, in a second target, the depth it writes.
   When reversed is true (R16_FLOAT depth copy), stores 1 - z for float precision. */
bool msaaDepthCopySource(std::string &hlsl, bool reversed)
{
    // A scaled depth bias already writes SV_Depth; the copy takes the same value.
    static const std::string biased = "struct DepthOutput { float4 color : SV_TARGET; float depth : SV_Depth; };";
    const size_t at = hlsl.find(biased);
    if (at != std::string::npos) {
        hlsl.replace(at, biased.size(),
            "struct DepthOutput { float4 color : SV_TARGET0; float copy : SV_TARGET1; float depth : SV_Depth; };");
        const size_t result = hlsl.rfind("    output.color = ps_color(input); return output;");
        if (result == std::string::npos) return false;
        hlsl.insert(result, reversed ? "    output.copy = 1.0f - output.depth;\n" : "    output.copy = output.depth;\n");
    } else {
        const size_t entry = hlsl.find("float4 ps_main(");
        if (entry == std::string::npos) return false;
        hlsl.replace(entry, 15u, "float4 ps_color(");
        hlsl += "\nstruct DepthCopyOutput { float4 color : SV_TARGET0; float copy : SV_TARGET1; };\n"
            "DepthCopyOutput ps_main(VSOut input) {\n"
            "    DepthCopyOutput output;\n"
            "    output.color = ps_color(input);\n"
            "    output.copy = ";
        hlsl += reversed ? "1.0f - input.position.z;\n" : "input.position.z;\n";
        hlsl += "    return output;\n}\n";
    }
    return true;
}

#endif
