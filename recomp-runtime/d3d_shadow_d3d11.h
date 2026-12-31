// SPDX-License-Identifier: GPL-3.0-or-later
/* Direct3D 11 dynamic directional shadow map pass (d3d_shadow.h has the math
   and HLSL), included inside d3d_presenter_d3d11.cpp's anonymous namespace. */
#ifndef DOA2U_RECOMP_D3D_SHADOW_D3D11_H
#define DOA2U_RECOMP_D3D_SHADOW_D3D11_H

void releaseShadow(RecompD3dPresenter *presenter)
{
    releaseCom(presenter->shadow_caster_vs);
    releaseCom(presenter->shadow_caster_ps);
    releaseCom(presenter->shadow_caster_layout);
    releaseCom(presenter->shadow_caster_raster);
    releaseCom(presenter->shadow_caster_depth);
    releaseCom(presenter->shadow_apply_vs);
    releaseCom(presenter->shadow_apply_ps);
    releaseCom(presenter->shadow_apply_blend);
    releaseCom(presenter->shadow_apply_raster);
    releaseCom(presenter->shadow_apply_depth);
    if (presenter->shadow_sampler != nullptr && presenter->bound.samplers[3] == presenter->shadow_sampler) {
        if (presenter->context != nullptr) {
            ID3D11SamplerState *const none = nullptr;
            presenter->context->PSSetSamplers(3u, 1u, &none);
        }
        presenter->bound.samplers[3] = nullptr;
    }
    releaseCom(presenter->shadow_sampler);
    releaseCom(presenter->shadow_cb);
    releaseCom(presenter->shadow_dsv);
    releaseCom(presenter->shadow_srv);
    releaseCom(presenter->shadow_texture);
    releaseCom(presenter->shadow_vb);
    releaseCom(presenter->shadow_ib);
    presenter->shadow_vb_cap = presenter->shadow_ib_cap = 0u;
    presenter->shadow_samples = 0u;
    presenter->shadow_scene.has_last_map = false;
    presenter->shadow_scene.clearStageCache();
    presenter->shadow_map_ready = false;
    presenter->shadow_failed = false;
    recomp_d3d_publish_shadow_map(false);
}

bool ensureShadowBuffers(RecompD3dPresenter *presenter, UINT vb_bytes, UINT ib_bytes)
{
    if (vb_bytes > presenter->shadow_vb_cap) {
        releaseCom(presenter->shadow_vb);
        const UINT cap = (std::max)(vb_bytes, (std::max)(presenter->shadow_vb_cap * 2u, 262144u));
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = cap;
        desc.Usage = D3D11_USAGE_DYNAMIC;
        desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(presenter->device->CreateBuffer(&desc, nullptr, &presenter->shadow_vb))) {
            presenter->shadow_vb_cap = 0u;
            return false;
        }
        presenter->shadow_vb_cap = cap;
    }
    if (ib_bytes > presenter->shadow_ib_cap) {
        releaseCom(presenter->shadow_ib);
        const UINT cap = (std::max)(ib_bytes, (std::max)(presenter->shadow_ib_cap * 2u, 262144u));
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = cap;
        desc.Usage = D3D11_USAGE_DYNAMIC;
        desc.BindFlags = D3D11_BIND_INDEX_BUFFER;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(presenter->device->CreateBuffer(&desc, nullptr, &presenter->shadow_ib))) {
            presenter->shadow_ib_cap = 0u;
            return false;
        }
        presenter->shadow_ib_cap = cap;
    }
    return true;
}

bool ensureShadow(RecompD3dPresenter *presenter)
{
    if (presenter->shadow_apply_ps != nullptr && presenter->shadow_samples == presenter->msaa) return true;
    releaseShadow(presenter);

    static const char caster_hlsl[] =
        "cbuffer Shadow : register(b0) { " RECOMP_SHADOW_FIELDS " };\n"
        RECOMP_SHADOW_CASTER_HLSL
        "CasterOut vs(float3 pos : POSITION) { return recompShadowCaster(pos); }\n"
        "void ps(CasterOut i) { clip(i.inside); }\n";
    static const char apply_hlsl[] =
        "#ifdef RECOMP_SHADOW_MSAA\n"
        "Texture2DMS<float4> sh_depth : register(t0);\n"
        "float recompShadowDepthAt(int2 p) { return sh_depth.Load(p, 0).x; }\n"
        "#else\n"
        "Texture2D<float4> sh_depth : register(t0);\n"
        "float recompShadowDepthAt(int2 p) { return sh_depth.Load(int3(p, 0)).x; }\n"
        "#endif\n"
        "Texture2D<float> sh_map : register(t1);\n"
        "SamplerState sh_map_smp : register(s0);\n"
        "cbuffer Shadow : register(b0) { " RECOMP_SHADOW_FIELDS " };\n"
        "float recompShadowMapAt(float2 uv) { return sh_map.SampleLevel(sh_map_smp, uv, 0.0); }\n"
        RECOMP_SHADOW_APPLY_HLSL
        "float4 ps(float4 p : SV_Position) : SV_Target { return recompShadowApply(p); }\n";

    ID3DBlob *caster_blob = nullptr;
    HRESULT result = createCachedVertexShader(presenter->device, caster_hlsl, sizeof caster_hlsl - 1u,
        "vs", "vs_4_0", nullptr, D3DCOMPILE_OPTIMIZATION_LEVEL3, "shadow caster",
        &presenter->shadow_caster_vs, &caster_blob);
    if (SUCCEEDED(result)) {
        D3D11_INPUT_ELEMENT_DESC elem{};
        elem.SemanticName = "POSITION";
        elem.Format = DXGI_FORMAT_R32G32B32_FLOAT;
        elem.InputSlotClass = D3D11_INPUT_PER_VERTEX_DATA;
        result = presenter->device->CreateInputLayout(&elem, 1u, caster_blob->GetBufferPointer(),
            caster_blob->GetBufferSize(), &presenter->shadow_caster_layout);
    }
    releaseCom(caster_blob);
    if (SUCCEEDED(result)) {
        result = createCachedPixelShader(presenter->device, caster_hlsl, sizeof caster_hlsl - 1u,
            "ps", "ps_4_0", nullptr, D3DCOMPILE_OPTIMIZATION_LEVEL3, "shadow caster ps", &presenter->shadow_caster_ps);
    }
    if (SUCCEEDED(result)) {
        result = createCachedVertexShader(presenter->device, kFullscreenTriangleVsHlsl,
            sizeof kFullscreenTriangleVsHlsl - 1u, "vs", "vs_4_0", nullptr,
            D3DCOMPILE_OPTIMIZATION_LEVEL3, "shadow apply vs", &presenter->shadow_apply_vs);
    }
    if (SUCCEEDED(result)) {
        const D3D_SHADER_MACRO msaa_macro[] = {{"RECOMP_SHADOW_MSAA", "1"}, {nullptr, nullptr}};
        result = createCachedPixelShader(presenter->device, apply_hlsl, sizeof apply_hlsl - 1u,
            "ps", presenter->msaa > 1u ? "ps_4_1" : "ps_4_0",
            presenter->msaa > 1u ? msaa_macro : nullptr, D3DCOMPILE_OPTIMIZATION_LEVEL3,
            "shadow apply ps", &presenter->shadow_apply_ps);
    }
    if (SUCCEEDED(result)) {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = kRecompShadowMapSize * kRecompShadowTiles;
        td.Height = kRecompShadowMapSize;
        td.MipLevels = td.ArraySize = 1u;
        td.Format = DXGI_FORMAT_R32_TYPELESS;
        td.SampleDesc.Count = 1u;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
        result = presenter->device->CreateTexture2D(&td, nullptr, &presenter->shadow_texture);
    }
    if (SUCCEEDED(result)) {
        D3D11_DEPTH_STENCIL_VIEW_DESC dsvd{};
        dsvd.Format = DXGI_FORMAT_D32_FLOAT;
        dsvd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
        result = presenter->device->CreateDepthStencilView(presenter->shadow_texture, &dsvd, &presenter->shadow_dsv);
    }
    if (SUCCEEDED(result)) {
        D3D11_SHADER_RESOURCE_VIEW_DESC srvd{};
        srvd.Format = DXGI_FORMAT_R32_FLOAT;
        srvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        srvd.Texture2D.MipLevels = 1u;
        result = presenter->device->CreateShaderResourceView(presenter->shadow_texture, &srvd, &presenter->shadow_srv);
    }
    if (SUCCEEDED(result)) {
        D3D11_BUFFER_DESC cb{};
        cb.ByteWidth = sizeof(RecompShadowConstants);
        cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        result = presenter->device->CreateBuffer(&cb, nullptr, &presenter->shadow_cb);
    }
    if (SUCCEEDED(result)) {
        D3D11_SAMPLER_DESC smp{};
        smp.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
        smp.AddressU = smp.AddressV = smp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        smp.MaxLOD = D3D11_FLOAT32_MAX;
        result = presenter->device->CreateSamplerState(&smp, &presenter->shadow_sampler);
    }
    if (SUCCEEDED(result)) {
        D3D11_RASTERIZER_DESC rs{};
        rs.FillMode = D3D11_FILL_SOLID;
        rs.CullMode = D3D11_CULL_NONE;
        rs.DepthBias = kRecompShadowDepthBias;
        rs.DepthBiasClamp = kRecompShadowBiasClamp;
        rs.SlopeScaledDepthBias = kRecompShadowSlopeBias;
        rs.DepthClipEnable = FALSE;
        result = presenter->device->CreateRasterizerState(&rs, &presenter->shadow_caster_raster);
    }
    if (SUCCEEDED(result)) {
        D3D11_DEPTH_STENCIL_DESC ds{};
        ds.DepthEnable = TRUE;
        ds.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
        ds.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
        result = presenter->device->CreateDepthStencilState(&ds, &presenter->shadow_caster_depth);
    }
    if (SUCCEEDED(result)) {
        D3D11_RASTERIZER_DESC rs{};
        rs.FillMode = D3D11_FILL_SOLID;
        rs.CullMode = D3D11_CULL_NONE;
        result = presenter->device->CreateRasterizerState(&rs, &presenter->shadow_apply_raster);
    }
    if (SUCCEEDED(result)) {
        D3D11_DEPTH_STENCIL_DESC ds{};
        ds.DepthEnable = FALSE;
        ds.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
        result = presenter->device->CreateDepthStencilState(&ds, &presenter->shadow_apply_depth);
    }
    if (SUCCEEDED(result)) {
        D3D11_BLEND_DESC bd{};
        auto &rt = bd.RenderTarget[0];
        rt.BlendEnable = TRUE;
        rt.SrcBlend = D3D11_BLEND_ZERO;
        rt.DestBlend = D3D11_BLEND_SRC_COLOR;
        rt.BlendOp = D3D11_BLEND_OP_ADD;
        rt.SrcBlendAlpha = D3D11_BLEND_ZERO;
        rt.DestBlendAlpha = D3D11_BLEND_ONE;
        rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
        rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        result = presenter->device->CreateBlendState(&bd, &presenter->shadow_apply_blend);
    }
    if (FAILED(result)) {
        std::fprintf(stderr, "recomp d3d presenter: shadow map unavailable hr=0x%08lX\n",
            static_cast<unsigned long>(result));
        releaseShadow(presenter);
        return false;
    }
    presenter->shadow_samples = presenter->msaa;
    return true;
}

// Renders the frame's caster batch into the shadow map with light_vp from constants.
bool rasterizeShadow(RecompD3dPresenter *presenter, const RecompShadowConstants &constants)
{
    auto *context = presenter->context;
    const RecompShadowScene &scene = presenter->shadow_scene;
    const UINT vb_bytes = static_cast<UINT>(scene.vertices.size() * sizeof(float));
    const UINT ib_bytes = static_cast<UINT>(scene.indices.size() * sizeof(uint32_t));
    if (vb_bytes == 0u || ib_bytes == 0u || !ensureShadowBuffers(presenter, vb_bytes, ib_bytes)) return false;
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context->Map(presenter->shadow_vb, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped))) return false;
    std::memcpy(mapped.pData, scene.vertices.data(), vb_bytes);
    context->Unmap(presenter->shadow_vb, 0u);
    if (FAILED(context->Map(presenter->shadow_ib, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped))) return false;
    std::memcpy(mapped.pData, scene.indices.data(), ib_bytes);
    context->Unmap(presenter->shadow_ib, 0u);

    // The map may still be bound at t7 (forward fighter shadows) or t1 (the apply pass).
    ID3D11ShaderResourceView *null_srvs[8]{};
    context->PSSetShaderResources(0u, 8u, null_srvs);
    context->ClearDepthStencilView(presenter->shadow_dsv, D3D11_CLEAR_DEPTH, 1.0f, 0u);
    context->OMSetRenderTargets(0u, nullptr, presenter->shadow_dsv);
    context->RSSetState(presenter->shadow_caster_raster);
    context->OMSetDepthStencilState(presenter->shadow_caster_depth, 0u);
    context->OMSetBlendState(nullptr, nullptr, 0xffffffffu);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->IASetInputLayout(presenter->shadow_caster_layout);
    const UINT stride = 12u, offset = 0u;
    context->IASetVertexBuffers(0u, 1u, &presenter->shadow_vb, &stride, &offset);
    context->IASetIndexBuffer(presenter->shadow_ib, DXGI_FORMAT_R32_UINT, 0u);
    context->VSSetShader(presenter->shadow_caster_vs, nullptr, 0u);
    context->GSSetShader(nullptr, nullptr, 0u);
    context->VSSetConstantBuffers(0u, 1u, &presenter->shadow_cb);
    for (uint32_t tile = 0u; tile < kRecompShadowTiles; ++tile) {
        D3D11_VIEWPORT map_vp = fullViewport(kRecompShadowMapSize, kRecompShadowMapSize);
        map_vp.TopLeftX = static_cast<float>(kRecompShadowMapSize * tile);
        context->RSSetViewports(1u, &map_vp);
        const RecompShadowConstants tile_constants = recomp_shadow_tile_constants(constants, tile);
        context->UpdateSubresource(presenter->shadow_cb, 0u, nullptr, &tile_constants, 0u, 0u);
        // The first tile clips nothing, and is faster with depth alone.
        context->PSSetShader(tile == 0u ? nullptr : presenter->shadow_caster_ps, nullptr, 0u);
        context->DrawIndexed(static_cast<UINT>(scene.indices.size()), 0u, 0);
    }
    invalidateBoundState(presenter);
    return true;
}

bool runShadow(RecompD3dPresenter *presenter)
{
    presenter->shadow_scene.done = true;
    if (recomp_d3d_draw_shadows_mode() != RECOMP_D3D_SHADOWS_MAP) return false;
    // A prepared packet shades only the stage here; the fighters take the map forward.
    const bool prepared = presenter->shadow_packet_prepared;
    if (prepared && (!presenter->shadow_map_ready || !presenter->shadow_scene.has_stage)) return false;
    if (presenter->depth_sample == nullptr || !ensureShadow(presenter)) {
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

    auto *context = presenter->context;
    context->UpdateSubresource(presenter->shadow_cb, 0u, nullptr, &constants, 0u, 0u);
    ID3D11ShaderResourceView *null_srvs[2] = {nullptr, nullptr};
    context->PSSetShaderResources(0u, 2u, null_srvs);

    const D3D11_VIEWPORT full_vp = fullViewport(mw, mh);
    const D3D11_RECT scissor = {0, 0, static_cast<LONG>(mw), static_cast<LONG>(mh)};
    context->OMSetRenderTargets(1u, &presenter->render_target_view, nullptr);
    context->RSSetViewports(1u, &full_vp);
    context->RSSetScissorRects(1u, &scissor);
    context->RSSetState(presenter->shadow_apply_raster);
    context->OMSetDepthStencilState(presenter->shadow_apply_depth, 0u);
    context->OMSetBlendState(presenter->shadow_apply_blend, nullptr, 0xffffffffu);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->IASetInputLayout(nullptr);
    context->VSSetShader(presenter->shadow_apply_vs, nullptr, 0u);
    context->GSSetShader(nullptr, nullptr, 0u);
    context->PSSetShader(presenter->shadow_apply_ps, nullptr, 0u);
    context->PSSetConstantBuffers(0u, 1u, &presenter->shadow_cb);
    ID3D11ShaderResourceView *srvs[2] = {presenter->depth_sample, presenter->shadow_srv};
    context->PSSetShaderResources(0u, 2u, srvs);
    context->PSSetSamplers(0u, 1u, &presenter->shadow_sampler);
    context->Draw(3u, 0u);
    context->PSSetShaderResources(0u, 2u, null_srvs);
    invalidateBoundState(presenter);
    presenter->main_dirty = true;
    return true;
}

#endif
