// SPDX-License-Identifier: GPL-3.0-or-later
/* Texture Pack 2.0 helpers (sidecar SRVs, BC7/DDS/PNG upload, hot reload and
   single-frame dump frame hook) for the Direct3D 11 presenter, included inside
   its anonymous namespace after TextureEntry and releaseCachedArray. */
#ifndef DOA2U_RECOMP_D3D_PACK_D3D11_H
#define DOA2U_RECOMP_D3D_PACK_D3D11_H

void releaseSidecars(RecompD3dPresenter *presenter, TextureEntry &entry)
{
    releaseCachedArray(presenter->bound.srvs, entry.sidecars.normal, &presenter->bound.has_srvs);
    releaseCachedArray(presenter->bound.srvs, entry.sidecars.material, &presenter->bound.has_srvs);
    releaseCachedArray(presenter->bound.srvs, entry.sidecars.emissive, &presenter->bound.has_srvs);
    entry.sidecars = {};
}

// Frees an entry's views; the caller unindexes it first when it is indexed.
void releaseTextureEntry(RecompD3dPresenter *presenter, TextureEntry &entry)
{
    releaseCachedArray(presenter->bound.srvs, entry.view, &presenter->bound.has_srvs);
    releaseSidecars(presenter, entry);
    entry.has_linear_upload = false;
    entry.used = false;
}

ID3D11ShaderResourceView *uploadPackImage(
    RecompD3dPresenter *presenter, const RecompTexturePackImage &replacement)
{
    if (replacement.levels.empty() || replacement.width == 0u || replacement.height == 0u)
        return nullptr;
    DXGI_FORMAT replacement_format = DXGI_FORMAT_UNKNOWN;
    switch (replacement.format) {
    case RECOMP_TEXTURE_PACK_BGRA8: replacement_format = DXGI_FORMAT_B8G8R8A8_UNORM; break;
    case RECOMP_TEXTURE_PACK_BC1: replacement_format = DXGI_FORMAT_BC1_UNORM; break;
    case RECOMP_TEXTURE_PACK_BC2: replacement_format = DXGI_FORMAT_BC2_UNORM; break;
    case RECOMP_TEXTURE_PACK_BC3: replacement_format = DXGI_FORMAT_BC3_UNORM; break;
    case RECOMP_TEXTURE_PACK_BC7:
        if (presenter->device->GetFeatureLevel() >= D3D_FEATURE_LEVEL_11_0)
            replacement_format = DXGI_FORMAT_BC7_UNORM;
        break;
    }
    if (replacement_format == DXGI_FORMAT_UNKNOWN ||
        replacement.width > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
        replacement.height > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION)
        return nullptr;
    D3D11_TEXTURE2D_DESC pack_desc{};
    pack_desc.Width = replacement.width;
    pack_desc.Height = replacement.height;
    pack_desc.MipLevels = static_cast<UINT>(replacement.levels.size());
    pack_desc.ArraySize = 1u;
    pack_desc.Format = replacement_format;
    pack_desc.SampleDesc.Count = 1u;
    pack_desc.Usage = D3D11_USAGE_IMMUTABLE;
    pack_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    std::vector<D3D11_SUBRESOURCE_DATA> pack_data(replacement.levels.size());
    for (size_t i = 0u; i < replacement.levels.size(); ++i) {
        pack_data[i].pSysMem = replacement.levels[i].bytes.data();
        pack_data[i].SysMemPitch = replacement.levels[i].pitch;
    }
    const bool generated = replacement.generate_mips;
    if (generated) {
        pack_desc.MipLevels = 0u;
        pack_desc.Usage = D3D11_USAGE_DEFAULT;
        pack_desc.BindFlags |= D3D11_BIND_RENDER_TARGET;
        pack_desc.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
    }
    ID3D11Texture2D *created = nullptr;
    if (FAILED(presenter->device->CreateTexture2D(&pack_desc,
            generated ? nullptr : pack_data.data(), &created)))
        return nullptr;
    if (generated) {
        presenter->context->UpdateSubresource(created, 0u, nullptr,
            replacement.levels[0].bytes.data(), replacement.levels[0].pitch, 0u);
    }
    ID3D11ShaderResourceView *pack_view = nullptr;
    const HRESULT view_result =
        presenter->device->CreateShaderResourceView(created, nullptr, &pack_view);
    releaseCom(created);
    if (FAILED(view_result) || pack_view == nullptr) {
        releaseCom(pack_view);
        return nullptr;
    }
    if (generated) presenter->context->GenerateMips(pack_view);
    return pack_view;
}

void ensurePackFrame(RecompD3dPresenter *presenter)
{
    if (presenter->pack_frame_started) return;
    presenter->pack_frame_started = true;
    recomp_texture_pack_consume_reload_request();
    // Replayed draws skip lookupTexture, which would find the reloaded pack's art.
    const uint32_t generation = recomp_texture_pack_generation();
    if (generation != presenter->pack_generation) ++resource_generation;
    presenter->pack_generation = generation;
    recomp_texture_pack_begin_frame(presenter->present_count + 1u);
}

#endif
