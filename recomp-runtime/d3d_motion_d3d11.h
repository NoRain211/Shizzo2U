// SPDX-License-Identifier: GPL-3.0-or-later
/* The Direct3D 11 presenter's motion vector passes, and how a frame ends,
   included inside its anonymous namespace (d3d_motion.h has the HLSL).
   d3d_motion_sdl.h is the SDL_GPU presenter's. */
#ifndef DOA2U_RECOMP_D3D_MOTION_D3D11_H
#define DOA2U_RECOMP_D3D_MOTION_D3D11_H

/* Motion vectors (d3d_motion.h): the reprojection and debug passes, built
   for the current main target size and sample count. */
bool ensureMotion(RecompD3dPresenter *presenter)
{
    const uint32_t width = mainWidth(presenter), height = mainHeight(presenter);
    if (presenter->motion_pixel != nullptr && presenter->motion_width == width &&
        presenter->motion_height == height && presenter->motion_samples == presenter->msaa) return true;
    releaseMotion(presenter);
    static const char motion_source[] =
        "#ifdef RECOMP_MOTION_MSAA\nTexture2DMS<float4> motion_depth_texture : register(t0);\n"
        "float recompMotionDepthAt(int2 p) { return motion_depth_texture.Load(p, 0).x; }\n"
        "#else\nTexture2D<float4> motion_depth_texture : register(t0);\n"
        "float recompMotionDepthAt(int2 p) { return motion_depth_texture.Load(int3(p, 0)).x; }\n#endif\n"
        "cbuffer Motion : register(b0) { " RECOMP_MOTION_FIELDS " };\n"
        RECOMP_MOTION_HLSL
        "float4 ps(float4 p : SV_Position) : SV_Target { return float4(recompMotion(p), 0, 0); }\n";
    static const char debug_source[] =
        "Texture2D<float4> motion_value : register(t0);\n"
        "float2 recompMotionAt(int2 p) { return motion_value.Load(int3(p, 0)).xy; }\n"
        RECOMP_MOTION_DEBUG_HLSL
        "float4 ps(float4 p : SV_Position) : SV_Target { return recompMotionDebug(p); }\n";
    const D3D_SHADER_MACRO msaa_macro[] = {{"RECOMP_MOTION_MSAA", "1"}, {nullptr, nullptr}};
    HRESULT result = createCachedVertexShader(presenter->device,
        kFullscreenTriangleVsHlsl, sizeof kFullscreenTriangleVsHlsl - 1u,
        "vs", "vs_4_0", nullptr, D3DCOMPILE_OPTIMIZATION_LEVEL3, "motion",
        &presenter->motion_vertex_shader);
    // An unsized Texture2DMS needs shader model 4.1, as the shadow and SSGI depth reads do.
    if (SUCCEEDED(result)) {
        result = createCachedPixelShader(presenter->device,
            motion_source, sizeof motion_source - 1u,
            "ps", presenter->msaa > 1u ? "ps_4_1" : "ps_4_0",
            presenter->msaa > 1u ? msaa_macro : nullptr, D3DCOMPILE_OPTIMIZATION_LEVEL3,
            "motion", &presenter->motion_pixel);
    }
    if (SUCCEEDED(result)) {
        result = createCachedPixelShader(presenter->device,
            debug_source, sizeof debug_source - 1u,
            "ps", "ps_4_0", nullptr, D3DCOMPILE_OPTIMIZATION_LEVEL3,
            "motion debug", &presenter->motion_debug_pixel);
    }
    if (SUCCEEDED(result)) {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = width;
        desc.Height = height;
        desc.MipLevels = desc.ArraySize = 1u;
        desc.Format = DXGI_FORMAT_R16G16_FLOAT;
        desc.SampleDesc.Count = 1u;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        result = presenter->device->CreateTexture2D(&desc, nullptr, &presenter->motion_texture);
        if (SUCCEEDED(result)) result = presenter->device->CreateRenderTargetView(
            presenter->motion_texture, nullptr, &presenter->motion_target);
        if (SUCCEEDED(result)) result = presenter->device->CreateShaderResourceView(
            presenter->motion_texture, nullptr, &presenter->motion_view);
    }
    if (SUCCEEDED(result)) {
        D3D11_BUFFER_DESC buffer{};
        buffer.ByteWidth = sizeof(RecompMotionConstants);
        buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        result = presenter->device->CreateBuffer(&buffer, nullptr, &presenter->motion_buffer);
    }
    if (SUCCEEDED(result)) {
        D3D11_RASTERIZER_DESC raster{};
        raster.FillMode = D3D11_FILL_SOLID;
        raster.CullMode = D3D11_CULL_NONE;
        result = presenter->device->CreateRasterizerState(&raster, &presenter->motion_raster);
    }
    if (SUCCEEDED(result)) {
        // The debug view blends over the scene by its alpha and keeps the target's alpha.
        D3D11_BLEND_DESC blend{};
        D3D11_RENDER_TARGET_BLEND_DESC &target = blend.RenderTarget[0];
        target.BlendEnable = TRUE;
        target.SrcBlend = D3D11_BLEND_SRC_ALPHA;
        target.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        target.BlendOp = D3D11_BLEND_OP_ADD;
        target.SrcBlendAlpha = D3D11_BLEND_ZERO;
        target.DestBlendAlpha = D3D11_BLEND_ONE;
        target.BlendOpAlpha = D3D11_BLEND_OP_ADD;
        target.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        result = presenter->device->CreateBlendState(&blend, &presenter->motion_blend);
    }
    if (SUCCEEDED(result)) {
        D3D11_DEPTH_STENCIL_DESC depth{};
        depth.DepthEnable = FALSE;
        depth.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
        result = presenter->device->CreateDepthStencilState(&depth, &presenter->motion_depth_state);
    }
    if (FAILED(result)) {
        std::fprintf(stderr, "recomp d3d presenter: motion vectors unavailable hr=0x%08lX\n",
            static_cast<unsigned long>(result));
        releaseMotion(presenter);
        return false;
    }
    presenter->motion_width = width;
    presenter->motion_height = height;
    presenter->motion_samples = presenter->msaa;
    return true;
}

/* Writes this frame's vectors from the main depth, then with the debug view
   blends them over the scene. Without a readable depth or the passes, motion
   vectors and jitter turn off for the run. */
bool runMotion(RecompD3dPresenter *presenter)
{
    presenter->motion_done = true;
    if (presenter->depth_sample == nullptr || !ensureMotion(presenter)) {
        // A lost device's recovery rebuilds it; only a healthy failure disables motion.
        if (presenter->device != nullptr && FAILED(presenter->device->GetDeviceRemovedReason())) return false;
        std::fprintf(stderr, "recomp d3d presenter: motion vectors cannot read this depth buffer;"
            " they and the jitter stay off\n");
        if (presenter->dlaa_on) failDlaa(presenter);
        presenter->motion = {};
        presenter->motion_jitter[0] = presenter->motion_jitter[1] = 0.0f;
        return false;
    }
    auto *context = presenter->context;
    const RecompMotionConstants constants =
        recomp_motion_constants(presenter->motion_camera, presenter->motion_previous);
    context->UpdateSubresource(presenter->motion_buffer, 0u, nullptr, &constants, 0u, 0u);
    const D3D11_VIEWPORT full = fullViewport(mainWidth(presenter), mainHeight(presenter));
    // The depth view doubles as a texture, so it must leave the output merger first.
    context->OMSetRenderTargets(1u, &presenter->motion_target, nullptr);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->IASetInputLayout(nullptr);
    context->VSSetShader(presenter->motion_vertex_shader, nullptr, 0u);
    context->GSSetShader(nullptr, nullptr, 0u);
    context->PSSetShader(presenter->motion_pixel, nullptr, 0u);
    context->PSSetConstantBuffers(0u, 1u, &presenter->motion_buffer);
    context->PSSetShaderResources(0u, 1u, &presenter->depth_sample);
    context->OMSetDepthStencilState(presenter->motion_depth_state, 0u);
    context->OMSetBlendState(nullptr, nullptr, 0xffffffffu);
    context->RSSetState(presenter->motion_raster);
    context->RSSetViewports(1u, &full);
    context->Draw(3u, 0u);
    drawObjectMotion(presenter);
    ID3D11ShaderResourceView *none = nullptr;
    context->PSSetShaderResources(0u, 1u, &none);
    if (presenter->motion.debug) {
        context->OMSetRenderTargets(1u, &presenter->render_target_view, nullptr);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->IASetInputLayout(nullptr);
        context->VSSetShader(presenter->motion_vertex_shader, nullptr, 0u);
        context->RSSetState(presenter->motion_raster);
        context->RSSetViewports(1u, &full);
        context->PSSetShader(presenter->motion_debug_pixel, nullptr, 0u);
        context->PSSetShaderResources(0u, 1u, &presenter->motion_view);
        context->OMSetBlendState(presenter->motion_blend, nullptr, 0xffffffffu);
        context->Draw(3u, 0u);
        context->PSSetShaderResources(0u, 1u, &none);
        presenter->main_dirty = true;
    }
    invalidateBoundState(presenter);
    if (presenter->dlaa_on) runDlaa(presenter);
    return true;
}

/* A frame with no scene draw has no motion: zero what the last scene frame left. */
void clearMotion(RecompD3dPresenter *presenter)
{
    if (presenter->motion_target == nullptr) return;
    const float zero[4] = {};
    presenter->context->ClearRenderTargetView(presenter->motion_target, zero);
}

/* A 3D draw into the main target and its depth, outside a visibility test:
   the scene, including its blended effects, which an upscaler resolves too. */
bool motionJitters(const RecompD3dPresenter *presenter, const RecompD3dPresenterDrawCommand &draw,
    const RecompD3dVertexLayout &layout)
{
    return presenter->motion.jitter && presenter->visibility_active == nullptr && !draw.target.offscreen &&
        !draw.target.no_depth && !draw.target.custom_depth && !layout.pretransformed &&
        (draw.has_transform || draw.program_count != 0u) && draw.depth.depth_test_enable;
}

void motionDrawBoundary(RecompD3dPresenter *presenter, const RecompD3dPresenterDrawCommand &draw,
    const RecompD3dVertexLayout &layout)
{
    if (!presenter->motion.vectors) return;
    if (recompD3dSceneDraw(draw, layout)) {
        presenter->motion_scene = true;
        if (!draw.has_transform || draw.program_count != 0u) return;
        /* The camera's viewport in host pixels, as submitDraw sets it. The main
           target is not bound yet, so its scale comes from its size. */
        const float width = static_cast<float>(mainWidth(presenter));
        const float height = static_cast<float>(mainHeight(presenter));
        float viewport[6] = {0.0f, 0.0f, width, height, 0.0f, 1.0f};
        if (draw.viewport[2] > 0.0f) {
            const float scale_x = width / presenter->config.width, scale_y = height / presenter->config.height;
            viewport[0] = draw.viewport[0] * scale_x;
            viewport[1] = draw.viewport[1] * scale_y;
            viewport[2] = draw.viewport[2] * scale_x;
            viewport[3] = draw.viewport[3] * scale_y;
            viewport[4] = draw.viewport[4];
            viewport[5] = draw.viewport[5];
        }
        recomp_motion_offer_camera(presenter->motion_camera, draw.view_projection, viewport,
            presenter->motion_jitter, draw.index_count != 0u ? draw.index_count : draw.vertex_count);
    } else if (presenter->motion_scene && !presenter->motion_done && !draw.target.offscreen &&
        layout.pretransformed) {
        runMotion(presenter);
    }
}

/* Keeps the ended guest frame for GetBackBuffer(-1) once a draw has used it.
   Mips are generated lazily when sampled with mips. */
void keepGuestFrame(RecompD3dPresenter *presenter)
{
    if (presenter->previous_frame == nullptr) return;
    unbindSrv(presenter, presenter->previous_frame_sample);
    copyGuestBuffer(presenter, presenter->previous_frame);
    presenter->previous_frame_mips_valid = false;
}

/* Ends a frame's motion: its camera is the next one's previous, and a frame
   without one breaks the history. An interpolated frame (advance false) counts
   only for DLAA, whose history has every frame it evaluated in it. */
void endMotionFrame(RecompD3dPresenter *presenter, bool advance)
{
    presenter->motion_scene = presenter->motion_done = false;
    if (presenter->motion.vectors) endMotionObjects(presenter, advance || presenter->dlaa_on);
    if (advance || presenter->dlaa_on) {
        presenter->motion_previous = presenter->motion_camera;
        if (presenter->motion.jitter) recomp_motion_jitter(++presenter->motion_frame, presenter->motion_jitter);
    }
    presenter->motion_camera = {};
    presenter->dlaa_history = presenter->dlaa_evaluations == 1u;
    presenter->dlaa_evaluations = 0u;
}

/* What submitPresent leaves for the next frame, without its flip. */
void discardFrame(RecompD3dPresenter *presenter)
{
    finishSceneLighting(presenter);
    recompSceneLightingReset(*presenter, true);
    resetRtgiCapture(presenter, true);
    keepGuestFrame(presenter);
    recomp_texture_pack_end_frame();
    presenter->pack_frame_started = false;
    endMotionFrame(presenter, false);
    presenter->fingerprint_memo.clear();
}

#endif
