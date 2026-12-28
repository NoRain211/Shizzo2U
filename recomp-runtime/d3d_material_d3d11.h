// SPDX-License-Identifier: GPL-3.0-or-later
/* The Direct3D 11 presenter's texture pack images and material maps
   (texture_pack.h), included inside its anonymous namespace before its
   texture lookup. */
#ifndef DOA2U_RECOMP_D3D_MATERIAL_D3D11_H
#define DOA2U_RECOMP_D3D_MATERIAL_D3D11_H

/* A texture pack image as a host texture: a PNG gets a generated mip chain,
   a DDS keeps the levels it carries. Null when it cannot be created. */
ID3D11ShaderResourceView *createPackTexture(RecompD3dPresenter *presenter,
    const RecompTexturePackImage &replacement)
{
    DXGI_FORMAT replacement_format = DXGI_FORMAT_UNKNOWN;
    switch (replacement.format) {
    case RECOMP_TEXTURE_PACK_BGRA8: replacement_format = DXGI_FORMAT_B8G8R8A8_UNORM; break;
    case RECOMP_TEXTURE_PACK_BC1: replacement_format = DXGI_FORMAT_BC1_UNORM; break;
    case RECOMP_TEXTURE_PACK_BC2: replacement_format = DXGI_FORMAT_BC2_UNORM; break;
    case RECOMP_TEXTURE_PACK_BC3: replacement_format = DXGI_FORMAT_BC3_UNORM; break;
    }
    if (replacement_format == DXGI_FORMAT_UNKNOWN || replacement.levels.empty() ||
        replacement.width == 0u || replacement.height == 0u ||
        replacement.width > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
        replacement.height > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION) return nullptr;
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
            generated ? nullptr : pack_data.data(), &created))) return nullptr;
    if (generated) presenter->context->UpdateSubresource(created, 0u, nullptr,
        replacement.levels[0].bytes.data(), replacement.levels[0].pitch, 0u);
    ID3D11ShaderResourceView *pack_view = nullptr;
    const HRESULT view_result = presenter->device->CreateShaderResourceView(created, nullptr, &pack_view);
    releaseCom(created);
    if (SUCCEEDED(view_result) && pack_view != nullptr) {
        if (generated) presenter->context->GenerateMips(pack_view);
        return pack_view;
    }
    releaseCom(pack_view);
    return nullptr;
}

/* The material maps of the texture with this pack key, loaded on first use;
   null without any. */
const MaterialMaps *materialMaps(RecompD3dPresenter *presenter, uint64_t key)
{
    if (key == 0u || !recomp_texture_pack_materials()) return nullptr;
    MaterialMaps *maps = nullptr;
    bool inserted = false;
    try {
        const auto result = presenter->materials.try_emplace(key);
        maps = &result.first->second;
        inserted = result.second;
    } catch (const std::bad_alloc &) {
        return nullptr;
    }
    for (const bool specular : {false, true}) {
        RecompTexturePackImage image;
        if (!inserted || !recomp_texture_pack_find_material(key, specular, image)) continue;
        ID3D11ShaderResourceView *view = createPackTexture(presenter, image);
        if (view == nullptr) {
            std::fprintf(stderr, "recomp d3d presenter: material map of %016llx did not upload\n",
                static_cast<unsigned long long>(key));
            continue;
        }
        (specular ? maps->specular : maps->normal) = view;
        maps->flags |= !specular ? RECOMP_D3D_MATERIAL_NORMAL : RECOMP_D3D_MATERIAL_SPECULAR |
            (image.format != RECOMP_TEXTURE_PACK_BC1 ? RECOMP_D3D_MATERIAL_GLOSS : 0u);
    }
    return maps->flags != 0u ? maps : nullptr;
}

#endif
