// SPDX-License-Identifier: GPL-3.0-or-later
/* A stand-in sl.interposer.dll for d3d_dlaa_test.cpp. It checks and records what
   the presenter hands Streamline, and "resolves" every frame to plain green. */
#define SL_INTERPOSER  // declares Streamline's functions as this DLL's exports
#include "d3d_dlaa_fake.h"

#include <windows.h>
#include <d3d11.h>

#include <cstring>

#define FAKE_EXPORT extern "C" __declspec(dllexport)

namespace {

FakeStreamline fake;
sl::PFun_LogMessageCallback *log_message;

struct Token final : sl::FrameToken {
    uint32_t index = 0u;
    operator uint32_t() const override { return index; }
} token;

ID3D11Texture2D *tagged(const sl::BaseStructure **inputs, uint32_t count, sl::BufferType type, D3D11_TEXTURE2D_DESC &desc)
{
    for (uint32_t i = 0u; i < count; ++i) {
        if (inputs[i]->structType != sl::ResourceTag::s_structType) continue;
        const auto &tag = *static_cast<const sl::ResourceTag *>(inputs[i]);
        if (tag.type != type || tag.resource == nullptr) continue;
        auto *texture = static_cast<ID3D11Texture2D *>(tag.resource->native);
        if (texture == nullptr) return nullptr;
        texture->GetDesc(&desc);
        return tag.extent.width == desc.Width && tag.extent.height == desc.Height ? texture : nullptr;
    }
    return nullptr;
}

} // namespace

FAKE_EXPORT FakeStreamline *fakeStreamline() { return &fake; }

FAKE_EXPORT sl::Result slInit(const sl::Preferences &pref, uint64_t version)
{
    ++fake.inits;
    fake.flags = pref.flags;
    fake.api = pref.renderAPI;
    fake.named_project = pref.projectId != nullptr && std::strlen(pref.projectId) == 36u && pref.engineVersion != nullptr;
    fake.plugin_folder = pref.numPathsToPlugins == 1u && wcsstr(pref.pathsToPlugins[0], L"dlaa") != nullptr;
    log_message = pref.logMessageCallback;
    return version == sl::kSDKVersion && pref.numFeaturesToLoad == 1u && pref.featuresToLoad[0] == sl::kFeatureDLSS
        ? sl::Result::eOk : sl::Result::eErrorInvalidParameter;
}

FAKE_EXPORT sl::Result slShutdown()
{
    ++fake.shutdowns;
    return sl::Result::eOk;
}

FAKE_EXPORT sl::Result slIsFeatureSupported(sl::Feature, const sl::AdapterInfo &adapter)
{
    if (adapter.deviceLUID == nullptr || adapter.deviceLUIDSizeInBytes != sizeof(LUID)) return sl::Result::eErrorInvalidParameter;
    return fake.unsupported ? sl::Result::eErrorAdapterNotSupported : sl::Result::eOk;
}

FAKE_EXPORT sl::Result slSetD3DDevice(void *device)
{
    return device != nullptr ? sl::Result::eOk : sl::Result::eErrorInvalidParameter;
}

FAKE_EXPORT sl::Result slUpgradeInterface(void **object)
{
    ++fake.upgrades;
    return object != nullptr && *object != nullptr ? sl::Result::eOk : sl::Result::eErrorMissingInputParameter;
}

static sl::Result setOptions(const sl::ViewportHandle &, const sl::DLSSOptions &options)
{
    fake.options = options;
    return sl::Result::eOk;
}

FAKE_EXPORT sl::Result slGetFeatureFunction(sl::Feature, const char *name, void *&function)
{
    if (std::strcmp(name, "slDLSSSetOptions") != 0) return sl::Result::eErrorMissingOrInvalidAPI;
    function = reinterpret_cast<void *>(&setOptions);
    return sl::Result::eOk;
}

FAKE_EXPORT sl::Result slGetNewFrameToken(sl::FrameToken *&out, const uint32_t *)
{
    token.index = ++fake.tokens;
    out = &token;
    return sl::Result::eOk;
}

FAKE_EXPORT sl::Result slSetConstants(const sl::Constants &values, const sl::FrameToken &, const sl::ViewportHandle &)
{
    fake.constants = values;
    return sl::Result::eOk;
}

FAKE_EXPORT sl::Result slFreeResources(sl::Feature, const sl::ViewportHandle &)
{
    ++fake.frees;
    return sl::Result::eOk;
}

FAKE_EXPORT sl::Result slEvaluateFeature(sl::Feature, const sl::FrameToken &, const sl::BaseStructure **inputs,
    uint32_t count, sl::CommandBuffer *commands)
{
    ++fake.evaluations;
    if (fake.evaluate_error) return sl::Result::eErrorNGXFailed;
    if (fake.network_error) {
        log_message(sl::LogType::eError, "[sl.dlss] NGX evaluate feature failed 0xbad00000\n");
        return sl::Result::eOk;
    }
    auto *context = static_cast<ID3D11DeviceContext *>(commands);
    D3D11_TEXTURE2D_DESC color_desc{}, output_desc{}, depth_desc{}, motion_desc{};
    ID3D11Texture2D *color = tagged(inputs, count, sl::kBufferTypeScalingInputColor, color_desc);
    ID3D11Texture2D *output = tagged(inputs, count, sl::kBufferTypeScalingOutputColor, output_desc);
    ID3D11Texture2D *depth = tagged(inputs, count, sl::kBufferTypeDepth, depth_desc);
    ID3D11Texture2D *motion = tagged(inputs, count, sl::kBufferTypeMotionVectors, motion_desc);
    // Nothing DLSS reads or writes may still be bound for drawing.
    ID3D11RenderTargetView *bound = nullptr;
    ID3D11DepthStencilView *bound_depth = nullptr;
    context->OMGetRenderTargets(1u, &bound, &bound_depth);
    fake.inputs_valid = inputs[0]->structType == sl::ViewportHandle::s_structType &&
        color != nullptr && output != nullptr && depth != nullptr && motion != nullptr &&
        bound == nullptr && bound_depth == nullptr &&
        color_desc.SampleDesc.Count == 1u && depth_desc.SampleDesc.Count == 1u &&
        (color_desc.BindFlags & D3D11_BIND_SHADER_RESOURCE) != 0u &&
        (depth_desc.BindFlags & D3D11_BIND_SHADER_RESOURCE) != 0u &&
        (output_desc.BindFlags & D3D11_BIND_UNORDERED_ACCESS) != 0u &&
        motion_desc.Format == DXGI_FORMAT_R16G16_FLOAT &&
        output_desc.Width == color_desc.Width && output_desc.Height == color_desc.Height;
    if (bound != nullptr) bound->Release();
    if (bound_depth != nullptr) bound_depth->Release();
    if (!fake.inputs_valid) return sl::Result::eErrorInvalidParameter;

    ID3D11Device *device = nullptr;
    context->GetDevice(&device);
    D3D11_TEXTURE2D_DESC desc = color_desc;
    desc.Width = desc.Height = desc.MipLevels = 1u;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = desc.MiscFlags = 0u;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D *staging = nullptr;
    if (SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &staging))) {
        const D3D11_BOX box{fake.probe_x, fake.probe_y, 0u, fake.probe_x + 1u, fake.probe_y + 1u, 1u};
        context->CopySubresourceRegion(staging, 0u, 0u, 0u, 0u, color, 0u, &box);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(context->Map(staging, 0u, D3D11_MAP_READ, 0u, &mapped))) {
            std::memcpy(fake.probe, mapped.pData, sizeof fake.probe);
            context->Unmap(staging, 0u);
        }
        staging->Release();
    }
    ID3D11UnorderedAccessView *view = nullptr;
    if (SUCCEEDED(device->CreateUnorderedAccessView(output, nullptr, &view))) {
        const float green[4] = {0.0f, 1.0f, 0.0f, 1.0f};
        context->ClearUnorderedAccessViewFloat(view, green);
        context->CSSetUnorderedAccessViews(0u, 1u, &view, nullptr);  // left bound, as Streamline may
        view->Release();
    }
    device->Release();
    return sl::Result::eOk;
}
