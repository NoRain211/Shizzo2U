/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "overlay_d3d11.h"
#include "overlay_hud.h"
#include "overlay_imgui_panel.h"
#include "overlay_stage_select.h"
#include "stage_select_atlas.h"

#include "imgui.h"
#include "backends/imgui_impl_dx11.h"

#include <cstdio>
#include <vector>

namespace {

RecompOverlayImgui overlay;
ID3D11ShaderResourceView *stage_atlas_srv;
bool stage_atlas_attempted;
ID3D11Texture2D *scene_copy;
ID3D11ShaderResourceView *scene_srv;

void releaseScene()
{
    if (scene_srv != nullptr) scene_srv->Release();
    if (scene_copy != nullptr) scene_copy->Release();
    scene_srv = nullptr;
    scene_copy = nullptr;
    overlay.scene = 0u;
}

/* The swap chain's buffers cannot be sampled, so Stage Select's card reads a copy. */
void copyScene(ID3D11Device *device, ID3D11DeviceContext *context, ID3D11RenderTargetView *target)
{
    overlay.scene = 0u;
    if (!recomp_overlay_stage_select_shows_scene()) return;
    ID3D11Resource *resource = nullptr;
    target->GetResource(&resource);
    ID3D11Texture2D *window = nullptr;
    const HRESULT queried = resource->QueryInterface(IID_PPV_ARGS(&window));
    resource->Release();
    if (FAILED(queried)) return;
    D3D11_TEXTURE2D_DESC desc{};
    window->GetDesc(&desc);
    D3D11_TEXTURE2D_DESC copied{};
    if (scene_copy != nullptr) scene_copy->GetDesc(&copied);
    if (copied.Width != desc.Width || copied.Height != desc.Height || copied.Format != desc.Format) {
        releaseScene();
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        desc.CPUAccessFlags = 0u;
        desc.MiscFlags = 0u;
        if (FAILED(device->CreateTexture2D(&desc, nullptr, &scene_copy)) ||
            FAILED(device->CreateShaderResourceView(scene_copy, nullptr, &scene_srv))) {
            releaseScene();
        }
    }
    if (scene_srv != nullptr) {
        context->CopyResource(scene_copy, window);
        overlay.scene = reinterpret_cast<uint64_t>(scene_srv);
        overlay.scene_is_window = true;
    }
    window->Release();
}

void releaseStageAtlas()
{
    if (stage_atlas_srv != nullptr) {
        stage_atlas_srv->Release();
        stage_atlas_srv = nullptr;
    }
    stage_atlas_attempted = false;
    overlay.stage_atlas = 0u;
}

void ensureStageAtlas(ID3D11Device *device)
{
    if (stage_atlas_attempted || !recomp_overlay_stage_select_visible()) return;
    stage_atlas_attempted = true;

    const size_t bytes = static_cast<size_t>(RECOMP_STAGE_ATLAS_WIDTH) *
                         static_cast<size_t>(RECOMP_STAGE_ATLAS_HEIGHT) * 4u;
    std::vector<uint8_t> rgba(bytes);
    if (!recomp_stage_select_atlas_build_rgba(rgba.data(), rgba.size())) return;

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = RECOMP_STAGE_ATLAS_WIDTH;
    desc.Height = RECOMP_STAGE_ATLAS_HEIGHT;
    desc.MipLevels = 1u;
    desc.ArraySize = 1u;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1u;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    D3D11_SUBRESOURCE_DATA init{};
    init.pSysMem = rgba.data();
    init.SysMemPitch = RECOMP_STAGE_ATLAS_WIDTH * 4u;

    ID3D11Texture2D *tex = nullptr;
    if (FAILED(device->CreateTexture2D(&desc, &init, &tex)) || tex == nullptr) return;
    ID3D11ShaderResourceView *srv = nullptr;
    const HRESULT hr = device->CreateShaderResourceView(tex, nullptr, &srv);
    tex->Release();
    if (FAILED(hr) || srv == nullptr) return;

    stage_atlas_srv = srv;
    overlay.stage_atlas = reinterpret_cast<uint64_t>(stage_atlas_srv);
}

struct D3D11Init {
    ID3D11Device *device;
    ID3D11DeviceContext *context;
};

bool initBackend(void *user)
{
    const auto *init = static_cast<const D3D11Init *>(user);
    if (!ImGui_ImplDX11_Init(init->device, init->context)) {
        std::fprintf(stderr, "[overlay] ImGui D3D11 backend failed to start\n");
        return false;
    }
    return true;
}

void invalidateFonts(void *) { ImGui_ImplDX11_InvalidateDeviceObjects(); }
void newFrame(void *) { ImGui_ImplDX11_NewFrame(); }
void shutdownBackend(void *)
{
    releaseStageAtlas();
    releaseScene();
    ImGui_ImplDX11_Shutdown();
}

}  // namespace

void recomp_overlay_d3d11_draw(ID3D11Device *device, ID3D11DeviceContext *context,
    ID3D11RenderTargetView *target, UINT width, UINT height, float display_aspect,
    const RecompOverlayText *text)
{
    if (device == nullptr || context == nullptr || target == nullptr ||
        width == 0u || height == 0u || !recomp_overlay_imgui_has_content(text)) {
        return;
    }
    D3D11Init init{device, context};
    if (!recomp_overlay_imgui_start(overlay, height, initBackend, &init)) return;
    ensureStageAtlas(device);
    copyScene(device, context, target);
    ImDrawData *draw_data = recomp_overlay_imgui_render(overlay, width, height, display_aspect, text,
        invalidateFonts, newFrame, nullptr);
    if (draw_data == nullptr) return;

    const D3D11_VIEWPORT viewport = {0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f};
    context->OMSetRenderTargets(1u, &target, nullptr);
    context->RSSetViewports(1u, &viewport);
    ImGui_ImplDX11_RenderDrawData(draw_data);
}

void recomp_overlay_d3d11_shutdown(void)
{
    recomp_overlay_imgui_shutdown(overlay, shutdownBackend, nullptr);
}
