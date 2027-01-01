// SPDX-License-Identifier: GPL-3.0-or-later
/* Direct3D 11 cross-platform SSGI passes (d3d_ssgi.h has the math and HLSL),
   included inside d3d_presenter_d3d11.cpp's anonymous namespace. */
#ifndef DOA2U_RECOMP_D3D_SSGI_D3D11_H
#define DOA2U_RECOMP_D3D_SSGI_D3D11_H

void releaseSsgi(RecompD3dPresenter *presenter)
{
    releaseCom(presenter->ssgi_vs);
    releaseCom(presenter->ssgi_pack_ps);
    releaseCom(presenter->ssgi_trace_ps);
    releaseCom(presenter->ssgi_blur_ps);
    releaseCom(presenter->ssgi_apply_ao_ps);
    releaseCom(presenter->ssgi_apply_bounce_ps);
    releaseCom(presenter->ssgi_cb);
    releaseCom(presenter->ssgi_linear_sampler);
    releaseCom(presenter->ssgi_raster);
    releaseCom(presenter->ssgi_depth_state);
    releaseCom(presenter->ssgi_mul_blend);
    releaseCom(presenter->ssgi_add_blend);
    releaseCom(presenter->ssgi_packed_tex);
    releaseCom(presenter->ssgi_packed_rtv);
    releaseCom(presenter->ssgi_packed_srv);
    releaseCom(presenter->ssgi_color_tex);
    releaseCom(presenter->ssgi_color_srv);
    presenter->ssgi_color_w = presenter->ssgi_color_h = 0u;
    for (int i = 0; i < 2; ++i) {
        releaseCom(presenter->ssgi_work_tex[i]);
        releaseCom(presenter->ssgi_work_rtv[i]);
        releaseCom(presenter->ssgi_work_srv[i]);
    }
    presenter->ssgi_history = {};
    presenter->ssgi_failed = false;
    presenter->ssgi_width = presenter->ssgi_height = 0u;
    presenter->ssgi_samples = 0u;
}

/* Single-sample copy of the main color target, shared by SSGI and DXR RTGI so
   hardware RTGI does not need to compile SSGI's pixel shaders. */
bool copyMainToSceneColor(RecompD3dPresenter *presenter)
{
    if (presenter->render_target_view == nullptr) return false;
    const uint32_t mw = mainWidth(presenter), mh = mainHeight(presenter);
    if (presenter->ssgi_color_tex == nullptr || presenter->ssgi_color_srv == nullptr ||
        presenter->ssgi_color_w != mw || presenter->ssgi_color_h != mh) {
        releaseCom(presenter->ssgi_color_tex);
        releaseCom(presenter->ssgi_color_srv);
        presenter->ssgi_color_w = presenter->ssgi_color_h = 0u;
        D3D11_TEXTURE2D_DESC cd{};
        cd.Width = mw;
        cd.Height = mh;
        cd.MipLevels = cd.ArraySize = 1u;
        cd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        cd.SampleDesc.Count = 1u;
        cd.Usage = D3D11_USAGE_DEFAULT;
        cd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        HRESULT hr = presenter->device->CreateTexture2D(&cd, nullptr, &presenter->ssgi_color_tex);
        if (SUCCEEDED(hr)) {
            hr = presenter->device->CreateShaderResourceView(
                presenter->ssgi_color_tex, nullptr, &presenter->ssgi_color_srv);
        }
        if (FAILED(hr)) {
            releaseCom(presenter->ssgi_color_tex);
            releaseCom(presenter->ssgi_color_srv);
            return false;
        }
        presenter->ssgi_color_w = mw;
        presenter->ssgi_color_h = mh;
    }
    ID3D11Resource *main_res = nullptr;
    presenter->render_target_view->GetResource(&main_res);
    if (presenter->msaa > 1u) {
        presenter->context->ResolveSubresource(presenter->ssgi_color_tex, 0u, main_res, 0u,
            DXGI_FORMAT_B8G8R8A8_UNORM);
    } else {
        presenter->context->CopySubresourceRegion(presenter->ssgi_color_tex, 0u, 0u, 0u, 0u,
            main_res, 0u, nullptr);
    }
    releaseCom(main_res);
    return true;
}

bool ensureSsgi(RecompD3dPresenter *presenter)
{
    uint32_t width = 0u, height = 0u;
    recomp_ssgi_target_size(mainWidth(presenter), mainHeight(presenter), width, height);
    if (presenter->ssgi_pack_ps != nullptr && presenter->ssgi_width == width &&
        presenter->ssgi_height == height && presenter->ssgi_samples == presenter->msaa) {
        return true;
    }
    releaseSsgi(presenter);

    static const char pack_hlsl[] =
        "#ifdef RECOMP_SSGI_MSAA\n"
        "Texture2DMS<float4> ssgi_depth : register(t0);\n"
        "float recompSsgiDepthAt(int2 p) { return ssgi_depth.Load(p, 0).x; }\n"
        "#else\n"
        "Texture2D<float4> ssgi_depth : register(t0);\n"
        "float recompSsgiDepthAt(int2 p) { return ssgi_depth.Load(int3(p, 0)).x; }\n"
        "#endif\n"
        "Texture2D<float4> ssgi_color : register(t1);\n"
        "SamplerState ssgi_color_smp : register(s0);\n"
        "cbuffer Ssgi : register(b0) { " RECOMP_SSGI_FIELDS " };\n"
        "Texture2D<float4> ssgi_history : register(t2);\n"
        RECOMP_SSGI_PACK_HLSL
        "float4 ps(float4 p : SV_Position) : SV_Target { return recompSsgiPack(p); }\n";

    static const char trace_hlsl[] =
        "Texture2D<float4> ssgi_packed : register(t0);\n"
        "cbuffer Ssgi : register(b0) { " RECOMP_SSGI_FIELDS " };\n"
        RECOMP_SSGI_TRACE_HLSL
        "float4 ps(float4 p : SV_Position) : SV_Target { return recompSsgiTrace(p); }\n";

    static const char blur_hlsl[] =
        "Texture2D<float4> ssgi_packed : register(t0);\n"
        "Texture2D<float4> ssgi_src : register(t1);\n"
        "cbuffer Ssgi : register(b0) { " RECOMP_SSGI_FIELDS " };\n"
        RECOMP_SSGI_BLUR_HLSL
        "float4 ps(float4 p : SV_Position) : SV_Target { return recompSsgiBlur(p); }\n";

    static const char apply_ao_hlsl[] =
        "Texture2D<float4> ssgi_value : register(t0);\n"
        "SamplerState ssgi_sampler : register(s0);\n"
        RECOMP_SSGI_APPLY_AO_HLSL
        "float4 ps(float4 p : SV_Position, float2 uv : TEXCOORD0) : SV_Target { return recompSsgiApplyAo(uv); }\n";

    static const char apply_bounce_hlsl[] =
        "Texture2D<float4> ssgi_value : register(t0);\n"
        "SamplerState ssgi_sampler : register(s0);\n"
        RECOMP_SSGI_APPLY_BOUNCE_HLSL
        "float4 ps(float4 p : SV_Position, float2 uv : TEXCOORD0) : SV_Target { return recompSsgiApplyBounce(uv); }\n";

    const D3D_SHADER_MACRO msaa_macro[] = {{"RECOMP_SSGI_MSAA", "1"}, {nullptr, nullptr}};
    HRESULT result = createCachedVertexShader(presenter->device, kFullscreenTriangleVsHlsl,
        sizeof kFullscreenTriangleVsHlsl - 1u, "vs", "vs_4_0", nullptr,
        D3DCOMPILE_OPTIMIZATION_LEVEL3, "ssgi vs", &presenter->ssgi_vs);
    struct PixelShaderDesc {
        const char *source;
        size_t size;
        const char *target;
        const D3D_SHADER_MACRO *defines;
        const char *label;
        ID3D11PixelShader **shader;
    };
    const bool msaa = presenter->msaa > 1u;
    const PixelShaderDesc pixel_shaders[] = {
        {pack_hlsl, sizeof pack_hlsl - 1u, msaa ? "ps_4_1" : "ps_4_0", msaa ? msaa_macro : nullptr,
            "ssgi pack", &presenter->ssgi_pack_ps},
        {trace_hlsl, sizeof trace_hlsl - 1u, "ps_4_0", nullptr, "ssgi trace", &presenter->ssgi_trace_ps},
        {blur_hlsl, sizeof blur_hlsl - 1u, "ps_4_0", nullptr, "ssgi blur", &presenter->ssgi_blur_ps},
        {apply_ao_hlsl, sizeof apply_ao_hlsl - 1u, "ps_4_0", nullptr, "ssgi ao", &presenter->ssgi_apply_ao_ps},
        {apply_bounce_hlsl, sizeof apply_bounce_hlsl - 1u, "ps_4_0", nullptr, "ssgi bounce",
            &presenter->ssgi_apply_bounce_ps},
    };
    for (const PixelShaderDesc &desc : pixel_shaders) {
        if (FAILED(result)) break;
        result = createCachedPixelShader(presenter->device, desc.source, desc.size, "ps", desc.target,
            desc.defines, D3DCOMPILE_OPTIMIZATION_LEVEL3, desc.label, desc.shader);
    }
    const auto makeTex = [&](ID3D11Texture2D **tex, ID3D11RenderTargetView **rtv, ID3D11ShaderResourceView **srv) {
        if (FAILED(result)) return;
        D3D11_TEXTURE2D_DESC td{};
        td.Width = width; td.Height = height;
        td.MipLevels = td.ArraySize = 1u;
        td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        td.SampleDesc.Count = 1u;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        result = presenter->device->CreateTexture2D(&td, nullptr, tex);
        if (SUCCEEDED(result)) result = presenter->device->CreateRenderTargetView(*tex, nullptr, rtv);
        if (SUCCEEDED(result)) result = presenter->device->CreateShaderResourceView(*tex, nullptr, srv);
    };
    makeTex(&presenter->ssgi_packed_tex, &presenter->ssgi_packed_rtv, &presenter->ssgi_packed_srv);
    makeTex(&presenter->ssgi_work_tex[0], &presenter->ssgi_work_rtv[0], &presenter->ssgi_work_srv[0]);
    makeTex(&presenter->ssgi_work_tex[1], &presenter->ssgi_work_rtv[1], &presenter->ssgi_work_srv[1]);
    if (SUCCEEDED(result)) {
        D3D11_BUFFER_DESC cb{};
        cb.ByteWidth = sizeof(RecompSsgiConstants);
        cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        result = presenter->device->CreateBuffer(&cb, nullptr, &presenter->ssgi_cb);
    }
    if (SUCCEEDED(result)) {
        D3D11_SAMPLER_DESC smp{};
        smp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        smp.AddressU = smp.AddressV = smp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        smp.MaxLOD = D3D11_FLOAT32_MAX;
        result = presenter->device->CreateSamplerState(&smp, &presenter->ssgi_linear_sampler);
    }
    if (SUCCEEDED(result)) {
        D3D11_RASTERIZER_DESC rs{};
        rs.FillMode = D3D11_FILL_SOLID;
        rs.CullMode = D3D11_CULL_NONE;
        result = presenter->device->CreateRasterizerState(&rs, &presenter->ssgi_raster);
    }
    if (SUCCEEDED(result)) {
        D3D11_DEPTH_STENCIL_DESC ds{};
        ds.DepthEnable = FALSE;
        ds.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
        result = presenter->device->CreateDepthStencilState(&ds, &presenter->ssgi_depth_state);
    }
    const auto makeBlend = [&](D3D11_BLEND src, D3D11_BLEND dst, ID3D11BlendState **blend) {
        D3D11_BLEND_DESC bd{};
        auto &rt = bd.RenderTarget[0];
        rt.BlendEnable = TRUE;
        rt.SrcBlend = src;
        rt.DestBlend = dst;
        rt.BlendOp = D3D11_BLEND_OP_ADD;
        rt.SrcBlendAlpha = D3D11_BLEND_ZERO;
        rt.DestBlendAlpha = D3D11_BLEND_ONE;
        rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
        rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        return presenter->device->CreateBlendState(&bd, blend);
    };
    if (SUCCEEDED(result)) {
        result = makeBlend(D3D11_BLEND_ZERO, D3D11_BLEND_SRC_COLOR, &presenter->ssgi_mul_blend);
    }
    if (SUCCEEDED(result)) {
        result = makeBlend(D3D11_BLEND_INV_DEST_COLOR, D3D11_BLEND_ONE, &presenter->ssgi_add_blend);
    }
    if (FAILED(result)) {
        std::fprintf(stderr, "recomp d3d presenter: SSGI unavailable hr=0x%08lX\n",
            static_cast<unsigned long>(result));
        releaseSsgi(presenter);
        return false;
    }
    presenter->ssgi_width = width;
    presenter->ssgi_height = height;
    presenter->ssgi_samples = presenter->msaa;
    return true;
}

bool runSsgi(RecompD3dPresenter *presenter)
{
    presenter->ssgi_done = true;
    if (!presenter->shadow_scene.has_projection || !recomp_scene_projection(presenter->shadow_scene.projection))
        return false;
    if (presenter->depth_sample == nullptr || !ensureSsgi(presenter)) {
        presenter->ssgi_failed = true;
        return false;
    }

    auto *context = presenter->context;
    const uint32_t mw = mainWidth(presenter), mh = mainHeight(presenter);
    const auto &camera = presenter->shadow_scene.camera;
    RecompSsgiConstants constants = recomp_ssgi_constants(presenter->shadow_scene.projection,
        mw, mh, presenter->ssgi_width, presenter->ssgi_height, presenter->shadow_scene.fog,
        camera.valid ? camera.viewport : nullptr);
    const bool reuse = presenter->shadow_reuse_map && camera.valid &&
        presenter->ssgi_history.reproject(camera.view_projection, constants);
    if (!reuse) presenter->ssgi_history.valid = false;

    const D3D11_VIEWPORT work_vp = fullViewport(presenter->ssgi_width, presenter->ssgi_height);
    const D3D11_VIEWPORT full_vp = fullViewport(mw, mh);
    const D3D11_RECT scissor = {0, 0, static_cast<LONG>(mw), static_cast<LONG>(mh)};
    ID3D11ShaderResourceView *null_srvs[3]{};
    if (!reuse && !copyMainToSceneColor(presenter)) return false;

    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->IASetInputLayout(nullptr);
    context->VSSetShader(presenter->ssgi_vs, nullptr, 0u);
    context->GSSetShader(nullptr, nullptr, 0u);
    context->RSSetState(presenter->ssgi_raster);
    context->RSSetScissorRects(1u, &scissor);
    context->OMSetDepthStencilState(presenter->ssgi_depth_state, 0u);
    context->PSSetSamplers(0u, 1u, &presenter->ssgi_linear_sampler);
    context->PSSetConstantBuffers(0u, 1u, &presenter->ssgi_cb);

    context->UpdateSubresource(presenter->ssgi_cb, 0u, nullptr, &constants, 0u, 0u);
    context->OMSetBlendState(nullptr, nullptr, 0xffffffffu);
    context->RSSetViewports(1u, &work_vp);

    // Pack a fresh scene or reproject the retained trace into the spare target.
    auto *destination = reuse ? presenter->ssgi_work_rtv[1] : presenter->ssgi_packed_rtv;
    context->OMSetRenderTargets(1u, &destination, nullptr);
    context->PSSetShader(presenter->ssgi_pack_ps, nullptr, 0u);
    ID3D11ShaderResourceView *pack_srvs[] = {presenter->depth_sample,
        reuse ? presenter->ssgi_work_srv[0] : presenter->ssgi_color_srv,
        reuse ? presenter->ssgi_packed_srv : nullptr};
    context->PSSetShaderResources(0u, 3u, pack_srvs);
    context->Draw(3u, 0u);
    context->PSSetShaderResources(0u, 3u, null_srvs);

    if (!reuse) {
        // Pass 1: trace
        context->OMSetRenderTargets(1u, &presenter->ssgi_work_rtv[0], nullptr);
        context->PSSetShader(presenter->ssgi_trace_ps, nullptr, 0u);
        context->PSSetShaderResources(0u, 1u, &presenter->ssgi_packed_srv);
        context->Draw(3u, 0u);
        context->PSSetShaderResources(0u, 1u, null_srvs);

        // Pass 2: H blur
        constants.blur_step[0] = 1.0f; constants.blur_step[1] = 0.0f;
        context->UpdateSubresource(presenter->ssgi_cb, 0u, nullptr, &constants, 0u, 0u);
        context->OMSetRenderTargets(1u, &presenter->ssgi_work_rtv[1], nullptr);
        context->PSSetShader(presenter->ssgi_blur_ps, nullptr, 0u);
        ID3D11ShaderResourceView *bh[2] = {presenter->ssgi_packed_srv, presenter->ssgi_work_srv[0]};
        context->PSSetShaderResources(0u, 2u, bh);
        context->Draw(3u, 0u);
        context->PSSetShaderResources(0u, 2u, null_srvs);

        // Pass 3: V blur
        constants.blur_step[0] = 0.0f; constants.blur_step[1] = 1.0f;
        context->UpdateSubresource(presenter->ssgi_cb, 0u, nullptr, &constants, 0u, 0u);
        context->OMSetRenderTargets(1u, &presenter->ssgi_work_rtv[0], nullptr);
        ID3D11ShaderResourceView *bv[2] = {presenter->ssgi_packed_srv, presenter->ssgi_work_srv[1]};
        context->PSSetShaderResources(0u, 2u, bv);
        context->Draw(3u, 0u);
        context->PSSetShaderResources(0u, 2u, null_srvs);
        presenter->ssgi_history.traced(camera.view_projection, constants, camera.valid);
    } else {
        ++presenter->ssgi_history.reuses;
        presenter->ssgi_history.used = true;
    }

    // Pass 4A + 4B: composite AO + bounce
    context->OMSetRenderTargets(1u, &presenter->render_target_view, nullptr);
    context->RSSetViewports(1u, &full_vp);
    context->PSSetShaderResources(0u, 1u, &presenter->ssgi_work_srv[reuse ? 1 : 0]);

    context->OMSetBlendState(presenter->ssgi_mul_blend, nullptr, 0xffffffffu);
    context->PSSetShader(presenter->ssgi_apply_ao_ps, nullptr, 0u);
    context->Draw(3u, 0u);

    context->OMSetBlendState(presenter->ssgi_add_blend, nullptr, 0xffffffffu);
    context->PSSetShader(presenter->ssgi_apply_bounce_ps, nullptr, 0u);
    context->Draw(3u, 0u);

    context->PSSetShaderResources(0u, 2u, null_srvs);
    invalidateBoundState(presenter);
    presenter->main_dirty = true;
    return true;
}

void releaseRtgi(RecompD3dPresenter *presenter)
{
#ifdef RECOMP_RTGI
    if (presenter->rtgi != nullptr) {
        d3d_rtgi_destroy(presenter->rtgi);
        presenter->rtgi = nullptr;
    }
#endif
    presenter->rtgi_failed = presenter->rtgi_applied = presenter->rtgi_has_draws = false;
}

/* The scene starts again (main clear, present). A capture d3d_rtgi_apply did
   not take, because GI fell back to SSGI or the scene was cleared first, must
   not be traced with the next scene's draws. */
void resetRtgiCapture(RecompD3dPresenter *presenter, bool frame_end)
{
#ifdef RECOMP_RTGI
    // Turned off or failed, it must not keep its video memory.
    if (presenter->rtgi != nullptr &&
        (recomp_d3d_draw_gi_mode() != RECOMP_D3D_GI_RTGI || d3d_rtgi_failed(presenter->rtgi))) {
        const bool failed = d3d_rtgi_failed(presenter->rtgi);
        releaseRtgi(presenter);
        presenter->rtgi_failed = failed;
    }
    d3d_rtgi_discard(presenter->rtgi, frame_end && !presenter->rtgi_has_draws);
#endif
    presenter->rtgi_has_draws = false;
}

bool runRtgiOrFallback(RecompD3dPresenter *presenter)
{
    // The scene-lighting callers only run this with GI on.
    presenter->rtgi_applied = false;
    const uint32_t gi = recomp_d3d_draw_gi_mode();
#ifdef RECOMP_RTGI
    if (gi == RECOMP_D3D_GI_RTGI && !presenter->rtgi_failed && presenter->rtgi != nullptr &&
        presenter->rtgi_has_draws && presenter->depth_sample != nullptr &&
        presenter->render_target_view != nullptr) {
        ID3D11ShaderResourceView *color_srv = nullptr;
        if (!d3d_rtgi_is_reusing(presenter->rtgi)) {
            if (!copyMainToSceneColor(presenter)) {
                presenter->ssgi_done = true;
                return false;
            }
            color_srv = presenter->ssgi_color_srv;
        }
        const bool applied = d3d_rtgi_apply(presenter->rtgi, presenter->context, presenter->render_target_view,
            color_srv, presenter->depth_sample, presenter->msaa);
        invalidateBoundState(presenter);
        presenter->rtgi_applied = applied;
        if (applied) {
            presenter->main_dirty = true;
            presenter->ssgi_done = true;
            return true;
        }
    }
#else
    if (gi == RECOMP_D3D_GI_RTGI && !presenter->rtgi_failed) {
        presenter->rtgi_failed = true;
        std::fprintf(stderr,
            "recomp d3d presenter: this build has no DXR RTGI shaders; falling back to SSGI\n");
    }
#endif
    if (!presenter->ssgi_failed) return runSsgi(presenter);
    return false;
}

/* Creates the DXR tracer when RTGI is on. That takes half a second or more, so the
   presenter does it at startup; after a live change the next draw does. */
void prepareRtgi(RecompD3dPresenter *presenter)
{
#ifdef RECOMP_RTGI
    if (recomp_d3d_draw_gi_mode() != RECOMP_D3D_GI_RTGI || presenter->rtgi_failed ||
        presenter->rtgi != nullptr || presenter->device == nullptr) return;
    presenter->rtgi = d3d_rtgi_create(presenter->device, mainWidth(presenter), mainHeight(presenter),
        presenter->config.width, presenter->config.height, presenter->performance_counter);
    if (presenter->rtgi == nullptr) {
        presenter->rtgi_failed = true;
        std::fprintf(stderr,
            "recomp d3d presenter: DXR 1.1 RTGI unavailable on this GPU/driver; falling back to SSGI\n");
    }
#else
    (void)presenter;
#endif
}

// Adds a submitted draw to the DXR scene.
void collectRtgiDraw(RecompD3dPresenter *presenter, const RecompD3dPresenterDrawCommand &draw,
    ID3D11ShaderResourceView *texture, ID3D11ShaderResourceView *mask, bool stable)
{
#ifdef RECOMP_RTGI
    if (recomp_d3d_draw_gi_mode() == RECOMP_D3D_GI_RTGI &&
        !presenter->rtgi_failed && !presenter->ssgi_done) {  // GI already ran: nothing would trace these
        prepareRtgi(presenter);
        if (presenter->rtgi != nullptr) {
            const bool plain = !draw.program_count && !draw.has_reflection && !draw.four_tap_filter &&
                !draw.bright_pass && !draw.luminance_tint && !draw.distortion && !draw.bump_env &&
                !draw.texgen_reflection && !draw.texgen_projected && !draw.texture_transform_uv;
            // RTGI caches texture content, so it must not see what this frame renders.
            if (draw.texture_is_backbuffer || findRenderTarget(presenter, draw.texture) != nullptr) texture = nullptr;
            if (draw.has_alpha_mask && findRenderTarget(presenter, draw.alpha_mask) != nullptr) mask = nullptr;
            if (d3d_rtgi_add_draw(presenter->rtgi, draw, texture, mask, plain, presenter->shadow_reuse_map, stable))
                presenter->rtgi_has_draws = true;
        }
    }
#else
    (void)presenter; (void)draw; (void)texture; (void)mask; (void)stable;
#endif
}

// Prints and resets the DXR counters once a second, after the performance line.
void reportRtgiStats(RecompD3dPresenter *presenter)
{
#ifdef RECOMP_RTGI
    if (presenter->rtgi != nullptr) {
        const D3dRtgiStats gi = d3d_rtgi_take_stats(presenter->rtgi);
        if (gi.traced || gi.reused) {
            std::fprintf(stderr, "recomp rtgi: traced=%u refitted=%u reused=%u tris=%llu "
                "collect_ms=%.2f helper_ms=%.2f build_ms=%.2f trace_ms=%.2f temporal_ms=%.2f spatial_ms=%.2f "
                "composite_ms=%.2f sync_ms=%.2f wait_ms=%.2f\n",
                gi.traced, gi.refitted, gi.reused, static_cast<unsigned long long>(gi.triangles),
                gi.collectMs, gi.helperMs, gi.buildMs, gi.traceMs, gi.temporalMs, gi.spatialMs,
                gi.compositeMs, gi.syncMs, gi.waitMs);
        }
    }
#else
    (void)presenter;
#endif
}

void sceneLightingBoundary(RecompD3dPresenter *presenter, const RecompD3dPresenterDrawCommand &draw,
    const RecompD3dVertexLayout &layout)
{
    const bool want_gi = recomp_d3d_draw_gi_mode() != RECOMP_D3D_GI_OFF &&
        (!presenter->ssgi_failed || (recomp_d3d_draw_gi_mode() == RECOMP_D3D_GI_RTGI && !presenter->rtgi_failed));
    recompSceneLightingBoundary(*presenter, draw, layout, mainWidth(presenter), mainHeight(presenter),
        want_gi,
        [presenter] { return runShadow(presenter); }, [presenter] { runRtgiOrFallback(presenter); });
}

void finishSceneLighting(RecompD3dPresenter *presenter)
{
    recompSceneLightingFinish(*presenter, recomp_d3d_draw_gi_mode() != RECOMP_D3D_GI_OFF,
        [presenter] { return runShadow(presenter); }, [presenter] { runRtgiOrFallback(presenter); });
}

#endif
