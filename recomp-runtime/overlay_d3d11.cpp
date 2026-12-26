/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "overlay_d3d11.h"
#include "overlay_hud.h"
#include "overlay_imgui_panel.h"

#include "imgui.h"
#include "backends/imgui_impl_dx11.h"

#include <cstdio>

namespace {

RecompOverlayImgui overlay;
ID3D11Texture2D *pictures;
ID3D11ShaderResourceView *pictures_view;

struct D3D11Init {
    ID3D11Device *device;
    ID3D11DeviceContext *context;
};

void uploadPicture(void *user, uint32_t x, uint32_t y, const uint8_t *rgba)
{
    const D3D11_BOX box = {x, y, 0u, x + RECOMP_OVERLAY_PICTURE_WIDTH, y + RECOMP_OVERLAY_PICTURE_HEIGHT, 1u};
    static_cast<ID3D11DeviceContext *>(user)->UpdateSubresource(
        pictures, 0u, &box, rgba, RECOMP_OVERLAY_PICTURE_WIDTH * 4u, 0u);
}

bool initBackend(void *user)
{
    const auto *init = static_cast<const D3D11Init *>(user);
    if (!ImGui_ImplDX11_Init(init->device, init->context)) {
        std::fprintf(stderr, "[overlay] ImGui D3D11 backend failed to start\n");
        return false;
    }
    /* Without the texture the tiles keep their plain figures. */
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = RECOMP_OVERLAY_PICTURES_WIDTH;
    desc.Height = RECOMP_OVERLAY_PICTURES_HEIGHT;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1u;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (SUCCEEDED(init->device->CreateTexture2D(&desc, nullptr, &pictures)) &&
        SUCCEEDED(init->device->CreateShaderResourceView(pictures, nullptr, &pictures_view))) {
        overlay.picture_texture = reinterpret_cast<uintptr_t>(pictures_view);
        overlay.upload_picture = uploadPicture;
    }
    return true;
}

void invalidateFonts(void *) { ImGui_ImplDX11_InvalidateDeviceObjects(); }
void newFrame(void *) { ImGui_ImplDX11_NewFrame(); }
void shutdownBackend(void *)
{
    ImGui_ImplDX11_Shutdown();
    if (pictures_view != nullptr) pictures_view->Release();
    if (pictures != nullptr) pictures->Release();
    pictures_view = nullptr;
    pictures = nullptr;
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
    overlay.upload_user = context;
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
