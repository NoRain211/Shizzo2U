// SPDX-License-Identifier: GPL-3.0-or-later
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11_4.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <memory>
#include <utility>

#include "d3d_rtgi_internal.h"
#include "d3d_rtgi_composite.h"
#include "rtgi_trace_shader.h"
#include "rtgi_temporal_shader.h"
#include "rtgi_spatial_shader.h"
#include "rtgi_reflect_shader.h"

// Each pass's descriptor table: SRVs t1-t20 (frameTextures textures first), then UAVs u0-u5.
constexpr UINT frameTextures = 10, frameSrvs = 20, frameUavs = 6, frameDescriptors = frameSrvs + frameUavs;

struct CompositeConstants {
    float fullSize[2], strength, split, traceSize[2], texelPixels;
    uint32_t reproject;
    Float4x4 reprojection;
};
static_assert(sizeof(CompositeConstants) == 96, "HLSL composite layout");

static void waitFence(D3dRtgi &r, ID3D12Fence *fence, UINT64 value)
{
    if (!fence || !value) return;
    const ULONGLONG start = GetTickCount64();
    for (;;) {
        const UINT64 completed = fence->GetCompletedValue();
        if (completed == UINT64_MAX) throw RtgiError{DXGI_ERROR_DEVICE_REMOVED, "fence device removed"};
        if (completed >= value) return;
        check(r.device12->GetDeviceRemovedReason(), "D3D12 device removed");
        check(r.device11->GetDeviceRemovedReason(), "D3D11 device removed");
        if (GetTickCount64() - start >= 10000)
            throw RtgiError{HRESULT_FROM_WIN32(WAIT_TIMEOUT), "GPU fence timed out after 10 s"};
        Sleep(1);
    }
}

static void ensureBuffer(D3dRtgi &r, ComPtr<ID3D12Resource> &resource,
    UINT64 size, bool upload, bool acceleration = false)
{
    if (resource && resource->GetDesc().Width >= size) return;
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = upload ? D3D12_HEAP_TYPE_UPLOAD : D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    const UINT64 oldSize = resource ? resource->GetDesc().Width : 0;
    desc.Width = (std::max(size, oldSize * 2) + 65535) & ~UINT64(65535);
    desc.Height = desc.DepthOrArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    desc.Flags = upload ? D3D12_RESOURCE_FLAG_NONE : D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    const auto state = upload ? D3D12_RESOURCE_STATE_GENERIC_READ : acceleration
        ? D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE : D3D12_RESOURCE_STATE_COMMON;
    ComPtr<ID3D12Resource> replacement;
    check(r.device12->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
        state, nullptr, IID_PPV_ARGS(&replacement)), "create frame buffer");
    resource = replacement;
}

static void upload(D3dRtgi &r, ComPtr<ID3D12Resource> &resource, const void *data, size_t size)
{
    ensureBuffer(r, resource, size, true);
    void *mapped = nullptr;
    const D3D12_RANGE noRead{0, 0};
    check(resource->Map(0, &noRead, &mapped), "map upload buffer");
    std::memcpy(mapped, data, size);
    const D3D12_RANGE written{0, size};
    resource->Unmap(0, &written);
}

static void texture(D3dRtgi &r, RtgiTexture &t, DXGI_FORMAT format, bool shared, bool renderTarget,
    UINT width = 0, UINT height = 0, UINT layers = 1)
{
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = width ? width : r.traceWidth;
    desc.Height = height ? height : r.traceHeight;
    desc.DepthOrArraySize = UINT16(layers);
    desc.MipLevels = desc.SampleDesc.Count = 1;
    desc.Format = format;
    desc.Flags = renderTarget ? D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET :
        D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    if (shared) desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET |
        D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS;
    check(r.device12->CreateCommittedResource(&heap,
        shared ? D3D12_HEAP_FLAG_SHARED : D3D12_HEAP_FLAG_NONE, &desc,
        D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&t.resource)), "create GI texture");
    if (!shared) return;
    HANDLE handle = nullptr;
    check(r.device12->CreateSharedHandle(t.resource.Get(), nullptr, GENERIC_ALL,
        nullptr, &handle), "share texture");
    const HRESULT opened = r.device11->OpenSharedResource1(handle, IID_PPV_ARGS(&t.imported));
    CloseHandle(handle);
    check(opened, "open shared texture in D3D11");
    check(r.device11->CreateShaderResourceView(t.imported.Get(), nullptr, &t.srv), "create shared SRV");
    if (renderTarget && layers == 1)
        check(r.device11->CreateRenderTargetView(t.imported.Get(), nullptr, &t.rtv), "create shared RTV");
}

static ComPtr<ID3DBlob> compile11(const char *entry, const char *target, bool msaa, int pass = 0)
{
    const D3D_SHADER_MACRO macros[] = {{"MULTISAMPLED", msaa ? "1" : "0"},
        {"PASS", pass ? "1" : "0"}, {nullptr, nullptr}};
    ComPtr<ID3DBlob> blob, errors;
    check(D3DCompile(fullscreenSource, sizeof fullscreenSource - 1, nullptr, macros,
        nullptr, entry, target, D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS,
        0, &blob, &errors), "compile D3D11 RTGI shader");
    return blob;
}

static void probeDevices(ID3D11Device *device, ComPtr<ID3D11Device5> &device11,
    ComPtr<ID3D11DeviceContext4> &context11, ComPtr<ID3D12Device5> &device12)
{
    if (!device) throw RtgiError{E_INVALIDARG, "invalid device"};
    check(device->QueryInterface(IID_PPV_ARGS(&device11)), "ID3D11Device5 shared fences unavailable");
    ComPtr<ID3D11DeviceContext> context;
    device->GetImmediateContext(&context);
    check(context.As(&context11), "ID3D11DeviceContext4 shared fences unavailable");
    ComPtr<IDXGIDevice> dxgiDevice;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIAdapter1> adapter1;
    check(device->QueryInterface(IID_PPV_ARGS(&dxgiDevice)), "query DXGI device");
    check(dxgiDevice->GetAdapter(&adapter), "get D3D11 adapter");
    DXGI_ADAPTER_DESC1 adapterDesc{};
    check(adapter.As(&adapter1), "query DXGI 1.1 adapter");
    check(adapter1->GetDesc1(&adapterDesc), "describe D3D11 adapter");
    // Microsoft's software renderer reports DXR 1.1, but its rays hit nothing here, and it would be far too slow.
    // It can come without the software flag, as on CI machines, so its documented IDs count too.
    if ((adapterDesc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) ||
        (adapterDesc.VendorId == 0x1414 && adapterDesc.DeviceId == 0x8c))
        throw RtgiError{E_NOINTERFACE, "software renderer, no ray tracing"};
    check(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0,
        IID_PPV_ARGS(&device12)), "D3D12 device unavailable on D3D11 adapter");
    const LUID luid = device12->GetAdapterLuid();
    if (luid.LowPart != adapterDesc.AdapterLuid.LowPart || luid.HighPart != adapterDesc.AdapterLuid.HighPart)
        throw RtgiError{E_FAIL, "D3D11/D3D12 adapter LUID mismatch"};
    D3D12_FEATURE_DATA_D3D12_OPTIONS5 options{};
    check(device12->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5,
        &options, sizeof options), "query DXR 1.1 support");
    if (options.RaytracingTier < D3D12_RAYTRACING_TIER_1_1)
        throw RtgiError{E_NOINTERFACE, "DXR 1.1 unavailable"};
    D3D12_FEATURE_DATA_SHADER_MODEL model{D3D_SHADER_MODEL_6_5};
    check(device12->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &model, sizeof model),
        "query Shader Model 6.5 support");
    if (model.HighestShaderModel < D3D_SHADER_MODEL_6_5)
        throw RtgiError{E_NOINTERFACE, "Shader Model 6.5 unavailable"};
}

bool d3d_rtgi_supported(ID3D11Device *device)
{
    try {
        ComPtr<ID3D11Device5> device11;
        ComPtr<ID3D11DeviceContext4> context11;
        ComPtr<ID3D12Device5> device12;
        probeDevices(device, device11, context11, device12);
        return true;
    } catch (...) {
        return false;
    }
}

static void initialize(D3dRtgi &r, ID3D11Device *device)
{
    if (!device || !r.width || !r.height) throw RtgiError{E_INVALIDARG, "invalid device or dimensions"};
    probeDevices(device, r.device11, r.context11, r.device12);

    D3D12_COMMAND_QUEUE_DESC queueDesc{};
    queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    check(r.device12->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&r.queue)), "create D3D12 queue");
    auto sharedFence = [&](ComPtr<ID3D12Fence> &f12, ComPtr<ID3D11Fence> &f11) {
        check(r.device12->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&f12)), "create shared fence");
        HANDLE handle = nullptr;
        check(r.device12->CreateSharedHandle(f12.Get(), nullptr, GENERIC_ALL, nullptr, &handle), "share fence");
        const HRESULT opened = r.device11->OpenSharedFence(handle, IID_PPV_ARGS(&f11));
        CloseHandle(handle);
        check(opened, "open shared fence in D3D11");
    };
    sharedFence(r.ready12, r.ready11);
    sharedFence(r.done12, r.done11);

    D3D12_DESCRIPTOR_RANGE ranges[2]{};
    ranges[0] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, frameSrvs, 1, 0, 0};
    ranges[1] = {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, frameUavs, 0, 0, frameSrvs};
    D3D12_ROOT_PARAMETER parameters[4]{};
    parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    parameters[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[2].DescriptorTable = {2, ranges};
    D3D12_ROOT_SIGNATURE_DESC rootDesc{};
    parameters[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[3].Constants = {1, 0, 1};
    rootDesc.NumParameters = 4;
    rootDesc.pParameters = parameters;
    D3D12_STATIC_SAMPLER_DESC alphaSampler{};
    alphaSampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    alphaSampler.AddressU = alphaSampler.AddressV = alphaSampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
    alphaSampler.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    alphaSampler.MaxLOD = D3D12_FLOAT32_MAX;
    rootDesc.NumStaticSamplers = 1;
    rootDesc.pStaticSamplers = &alphaSampler;
    ComPtr<ID3DBlob> blob, errors;
    check(D3D12SerializeRootSignature(&rootDesc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors),
        "serialize RTGI root signature");
    check(r.device12->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
        IID_PPV_ARGS(&r.root)), "create RTGI root signature");
    auto pipeline = [&](const void *bytes, size_t size, ComPtr<ID3D12PipelineState> &out) {
        D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
        desc.pRootSignature = r.root.Get();
        desc.CS = {bytes, size};
        check(r.device12->CreateComputePipelineState(&desc, IID_PPV_ARGS(&out)), "create RTGI compute pipeline");
    };
    pipeline(kRtgiTraceShader, sizeof kRtgiTraceShader, r.trace);
    pipeline(kRtgiTemporalShader, sizeof kRtgiTemporalShader, r.temporal);
    pipeline(kRtgiSpatialShader, sizeof kRtgiSpatialShader, r.spatial);
    pipeline(kRtgiReflectShader, sizeof kRtgiReflectShader, r.reflect);
    for (auto &slot : r.slots) {
        check(r.device12->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
            IID_PPV_ARGS(&slot.allocator)), "create frame allocator");
        check(r.device12->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, slot.allocator.Get(),
            nullptr, IID_PPV_ARGS(&slot.commands)), "create frame command list");
        check(slot.commands->Close(), "close initial command list");
        D3D12_DESCRIPTOR_HEAP_DESC desc{};
        desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        desc.NumDescriptors = 7 * frameDescriptors;
        desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        check(r.device12->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&slot.descriptors)), "create frame descriptors");
    }
    texture(r, r.depth, DXGI_FORMAT_R32_FLOAT, true, true);
    texture(r, r.color, DXGI_FORMAT_R8G8B8A8_UNORM, true, true);
    texture(r, r.gi, DXGI_FORMAT_R16G16B16A16_FLOAT, true, false);
    texture(r, r.raw, DXGI_FORMAT_R16G16B16A16_FLOAT, false, false);
    texture(r, r.filtered, DXGI_FORMAT_R16G16B16A16_FLOAT, false, false);
    texture(r, r.motion, DXGI_FORMAT_R16G16B16A16_FLOAT, false, false);
    texture(r, r.reflection, DXGI_FORMAT_R16G16B16A16_FLOAT, true, false);
    for (auto *t : {&r.reflectRaw, &r.reflectFiltered, &r.reflectHistory[0], &r.reflectHistory[1]})
        texture(r, *t, DXGI_FORMAT_R16G16B16A16_FLOAT, false, false);
    // ponytail: 256-square alpha is enough for cutouts; raise the size if fine nets lose coverage.
    texture(r, r.alpha, DXGI_FORMAT_R8_UNORM, true, true, alphaSize, alphaSize, alphaSlices);
    // ponytail: one 256-square mip is the color proxy; add mips if aliasing is visible.
    texture(r, r.albedo, DXGI_FORMAT_R8G8B8A8_UNORM, true, true, alphaSize, alphaSize, alphaSlices);
    for (UINT i = 0; i < alphaSlices; ++i) {
        D3D11_RENDER_TARGET_VIEW_DESC view{};
        view.Format = DXGI_FORMAT_R8_UNORM;
        view.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DARRAY;
        view.Texture2DArray.FirstArraySlice = i;
        view.Texture2DArray.ArraySize = 1;
        check(device->CreateRenderTargetView(r.alpha.imported.Get(), &view,
            &r.alphaCache[i].target), "create alpha slice target");
        view.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        check(device->CreateRenderTargetView(r.albedo.imported.Get(), &view,
            &r.colorCache[i].target), "create color slice target");
    }
    for (unsigned i = 0; i < 2; ++i) {
        texture(r, r.history[i], DXGI_FORMAT_R16G16B16A16_FLOAT, false, false);
        texture(r, r.position[i], DXGI_FORMAT_R32G32B32A32_FLOAT, false, false);
        texture(r, r.normal[i], DXGI_FORMAT_R16G16B16A16_FLOAT, false, false);
    }
    auto vs = compile11("vs", "vs_5_0", false);
    check(device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr,
        &r.fullscreen), "create fullscreen vertex shader");
    auto pixelShader = [&](const char *entry, bool msaa, int pass, ComPtr<ID3D11PixelShader> &out,
        const char *operation) {
        auto blob = compile11(entry, "ps_5_0", msaa, pass);
        check(device->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &out), operation);
    };
    pixelShader("alphaPS", false, 0, r.copyAlpha, "create alpha copy shader");
    pixelShader("colorPS", false, 0, r.copyColor, "create color copy shader");
    for (unsigned i = 0; i < 2; ++i) pixelShader("reducePS", i != 0, 0, r.reduce[i], "create reduction shader");
    for (unsigned i = 0; i < 3; ++i)
        pixelShader("compositePS", i != 0, i == 2, r.composite[i], "create composite shader");
    for (unsigned i = 0; i < 3; ++i)
        pixelShader("reflectPS", i != 0, i == 2, r.reflectComposite[i], "create reflection shader");
    D3D11_SAMPLER_DESC sampler{};
    sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.MaxLOD = D3D11_FLOAT32_MAX;
    check(device->CreateSamplerState(&sampler, &r.linear), "create bilinear sampler");
    D3D11_BUFFER_DESC constants{};
    constants.ByteWidth = sizeof(CompositeConstants);
    constants.Usage = D3D11_USAGE_DEFAULT;
    constants.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    // RECOMP_D3D_RTGI_SPLIT=1 leaves the left half unlit for side-by-side comparison.
    const char *split = std::getenv("RECOMP_D3D_RTGI_SPLIT");
    r.split = split && *split == '1';
    check(device->CreateBuffer(&constants, nullptr, &r.constants11), "create composite constants");
    D3D11_BLEND_DESC blend{};
    auto &target = blend.RenderTarget[0];
    target.BlendEnable = true;
    target.SrcBlend = D3D11_BLEND_DEST_COLOR;
    target.DestBlend = D3D11_BLEND_SRC1_COLOR;
    target.BlendOp = D3D11_BLEND_OP_ADD;
    target.SrcBlendAlpha = D3D11_BLEND_ZERO;
    target.DestBlendAlpha = D3D11_BLEND_ONE;
    target.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    target.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN |
        D3D11_COLOR_WRITE_ENABLE_BLUE;
    check(device->CreateBlendState(&blend, &r.blend), "create GI blend state");
    // Screen: adds light without passing white.
    target.SrcBlend = D3D11_BLEND_INV_DEST_COLOR;
    target.DestBlend = D3D11_BLEND_ONE;
    check(device->CreateBlendState(&blend, &r.screenBlend), "create reflection blend state");
    if (!r.timing) return;
    D3D12_QUERY_HEAP_DESC heapDesc{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 3 * stampsPerSlot, 0};
    check(r.device12->CreateQueryHeap(&heapDesc, IID_PPV_ARGS(&r.stamps12)), "create timestamp heap");
    D3D12_HEAP_PROPERTIES readback{};
    readback.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = 3 * stampsPerSlot * sizeof(UINT64);
    desc.Height = desc.DepthOrArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    check(r.device12->CreateCommittedResource(&readback, D3D12_HEAP_FLAG_NONE, &desc,
        D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&r.stampReadback)), "create timestamp readback");
    UINT64 frequency = 0;
    check(r.queue->GetTimestampFrequency(&frequency), "query D3D12 timestamp frequency");
    r.tickMs12 = 1000.0 / double(frequency);
    for (auto &timer : r.timer11) {
        D3D11_QUERY_DESC query{D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
        check(device->CreateQuery(&query, &timer.disjoint), "create disjoint query");
        query.Query = D3D11_QUERY_TIMESTAMP;
        for (auto &stamp : timer.stamps) check(device->CreateQuery(&query, &stamp), "create timestamp query");
    }
}

D3dRtgi *d3d_rtgi_create(ID3D11Device *device, uint32_t width, uint32_t height,
    uint32_t guest_width, uint32_t guest_height, bool timing)
{
    try {
        auto r = std::make_unique<D3dRtgi>();
        r->width = width;
        r->height = height;
        r->guestWidth = float(guest_width);
        r->guestHeight = float(guest_height);
        r->timing = timing;
        auto setting = [](const char *name, float fallback, float low, float high) {
            const char *text = std::getenv(name);
            char *end = nullptr;
            const float value = text ? std::strtof(text, &end) : fallback;
            return text && (end == text || *end != '\0' || !std::isfinite(value))
                ? fallback : std::clamp(value, low, high);
        };
        r->strength = setting("RECOMP_D3D_RTGI_STRENGTH", 1, 0, 4);
        // Trace one ray per scale x scale pixels; the composite upsamples by depth.
        // Scale automatically with resolution (1080p: 1/2, 1440p: 1/3, 4K: 1/4) so heavy stages keep frame pacing.
        const float defaultScale = height > 1500u ? 4.0f : height > 1080u ? 3.0f : 2.0f;
        r->scale = UINT(setting("RECOMP_D3D_RTGI_SCALE", defaultScale, 1, 4));
        r->traceWidth = (width + r->scale - 1) / r->scale;
        r->traceHeight = (height + r->scale - 1) / r->scale;
        const char *hitColor = std::getenv("RECOMP_D3D_RTGI_HITCOLOR");
        r->hitColor = !hitColor || std::strcmp(hitColor, "0") != 0;
        const char *reflections = std::getenv("RECOMP_D3D_RTR");
        r->reflections = !reflections || std::strcmp(reflections, "0") != 0;
        initialize(*r, device);
        r->helper.start(*r);
        std::fprintf(stderr, "recomp rtgi: tracing %ux%u (1/%u scale)\n",
            r->traceWidth, r->traceHeight, r->scale);
        return r.release();
    } catch (const RtgiError &error) {
        std::fprintf(stderr, "recomp rtgi: %s (0x%08lX)\n", error.operation,
            static_cast<unsigned long>(error.result));
    } catch (const std::exception &error) {
        std::fprintf(stderr, "recomp rtgi: %s\n", error.what());
    }
    return nullptr;
}

void d3d_rtgi_destroy(D3dRtgi *r)
{
    if (!r) return;
    r->helper.finish();  // also when the tracer is leaked below
    const auto removed12 = [r] { return FAILED(r->device12->GetDeviceRemovedReason()); };
    // ExecuteCommandLists ran without a following Signal; leaking beats freeing live GPU resources.
    if (r->unawaitedWork && !removed12()) return;
    try {
        r->context11->Flush();
        waitFence(*r, r->done12.Get(), r->doneValue);
        waitFence(*r, r->ready12.Get(), r->readyValue);
    } catch (const RtgiError &error) {
        // A removed device runs nothing. Otherwise the GPU may still use these
        // resources; leaking them beats a use-after-free.
        if (!removed12() && (r->done12->GetCompletedValue() < r->doneValue ||
                SUCCEEDED(r->device11->GetDeviceRemovedReason()))) {
            fail(*r, error.operation, error.result);
            return;
        }
    }
    delete r;
}

D3dRtgiStats d3d_rtgi_take_stats(D3dRtgi *r)
{
    if (!r) return {};
    r->helper.finish();
    D3dRtgiStats stats = r->stats;
    stats.helperMs = std::exchange(r->helper.workMs, 0.0);
    r->stats = {};
    return stats;
}

static void stamp12(D3dRtgi &r, ID3D12GraphicsCommandList *commands, UINT index)
{
    if (r.stamps12) commands->EndQuery(r.stamps12.Get(), D3D12_QUERY_TYPE_TIMESTAMP,
        UINT(r.frame % 3) * stampsPerSlot + index);
}

// The slot's GPU work has completed, so its timestamps can be read without waiting.
static void readStamps12(D3dRtgi &r, RtgiSlot &slot)
{
    if (!slot.timed) return;
    slot.timed = false;
    const size_t first = size_t(&slot - r.slots) * stampsPerSlot * sizeof(UINT64);
    const D3D12_RANGE range{first, first + stampsPerSlot * sizeof(UINT64)}, none{0, 0};
    void *mapped = nullptr;
    if (FAILED(r.stampReadback->Map(0, &range, &mapped))) return;
    UINT64 t[stampsPerSlot];
    std::memcpy(t, static_cast<const char *>(mapped) + first, sizeof t);
    r.stampReadback->Unmap(0, &none);
    for (UINT i = 1; i < stampsPerSlot; ++i) if (t[i] < t[i - 1]) return;
    r.stats.buildMs += (t[1] - t[0]) * r.tickMs12;
    r.stats.traceMs += (t[2] - t[1]) * r.tickMs12;
    r.stats.temporalMs += (t[3] - t[2]) * r.tickMs12;
    r.stats.spatialMs += (t[4] - t[3]) * r.tickMs12;
}

// Drops, without waiting, a timer whose results are not ready yet.
static void readTimer11(D3dRtgi &r, RtgiTimer11 &timer)
{
    if (!timer.pending) return;
    timer.pending = false;
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT frequency{};
    UINT64 t[4];
    constexpr UINT flags = D3D11_ASYNC_GETDATA_DONOTFLUSH;
    if (r.context11->GetData(timer.disjoint.Get(), &frequency, sizeof frequency, flags) != S_OK ||
        frequency.Disjoint || !frequency.Frequency) return;
    for (UINT i = 0; i < 4; ++i)
        if (r.context11->GetData(timer.stamps[i].Get(), &t[i], sizeof t[i], flags) != S_OK ||
            (i && t[i] < t[i - 1])) return;
    const double tick = 1000.0 / double(frequency.Frequency);
    r.stats.compositeMs += double(t[1] - t[0] + t[3] - t[2]) * tick;
    r.stats.syncMs += double(t[2] - t[1]) * tick;
}

static void transition(ID3D12GraphicsCommandList *commands, ID3D12Resource *resource,
    D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
{
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
    commands->ResourceBarrier(1, &barrier);
}

static void uavBarrier(ID3D12GraphicsCommandList *commands, ID3D12Resource *resource)
{
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    barrier.UAV.pResource = resource;
    commands->ResourceBarrier(1, &barrier);
}

static void buildScene(D3dRtgi &r, RtgiSlot &slot)
{
    upload(r, slot.vertices, r.positions.data(), r.positions.size() * sizeof(Float3));
    upload(r, slot.normals, r.normals.data(), r.normals.size() * sizeof(Float3));
    upload(r, slot.motions, r.motions.data(), r.motions.size() * sizeof(Float3));
    upload(r, slot.indices, r.indices.data(), r.indices.size() * sizeof(uint32_t));
    upload(r, slot.tints, r.tints.data(), r.tints.size() * sizeof(Float3));
    upload(r, slot.uvs, r.uvs.data(), r.uvs.size() * sizeof(Float2));
    upload(r, slot.triangles, r.triangles.data(), r.triangles.size() * sizeof(uint32_t));
    const RtgiMaterial empty{};
    upload(r, slot.materials, r.materials.empty() ? &empty : r.materials.data(),
        std::max(size_t(1), r.materials.size()) * sizeof(RtgiMaterial));
    D3D12_RAYTRACING_GEOMETRY_DESC geometry{};
    geometry.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
    geometry.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_NONE;
    geometry.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
    geometry.Triangles.VertexCount = UINT(r.positions.size());
    geometry.Triangles.VertexBuffer = {slot.vertices->GetGPUVirtualAddress(), sizeof(Float3)};
    geometry.Triangles.IndexFormat = DXGI_FORMAT_R32_UINT;
    geometry.Triangles.IndexCount = UINT(r.indices.size());
    geometry.Triangles.IndexBuffer = slot.indices->GetGPUVirtualAddress();
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS bottom{};
    bottom.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
    bottom.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD |
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_UPDATE;
    bottom.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    bottom.NumDescs = 1;
    bottom.pGeometryDescs = &geometry;
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO bottomSize{}, topSize{};
    r.device12->GetRaytracingAccelerationStructurePrebuildInfo(&bottom, &bottomSize);
    if (!bottomSize.ResultDataMaxSizeInBytes) throw RtgiError{E_FAIL, "invalid BLAS prebuild size"};
    // The next slot's last refit may still read this BLAS, so growing must not free it before that ends.
    if (slot.bottom && slot.bottom->GetDesc().Width < bottomSize.ResultDataMaxSizeInBytes)
        waitFence(r, r.done12.Get(), r.slots[(r.frame + 1) % 3].completion);
    ensureBuffer(r, slot.bottom, bottomSize.ResultDataMaxSizeInBytes, false, true);
    D3D12_RAYTRACING_INSTANCE_DESC instance{};
    instance.Transform[0][0] = instance.Transform[1][1] = instance.Transform[2][2] = 1;
    instance.InstanceMask = 0xff;
    instance.AccelerationStructure = slot.bottom->GetGPUVirtualAddress();
    upload(r, slot.instances, &instance, sizeof instance);
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS top{};
    top.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
    top.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD;
    top.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    top.NumDescs = 1;
    top.InstanceDescs = slot.instances->GetGPUVirtualAddress();
    r.device12->GetRaytracingAccelerationStructurePrebuildInfo(&top, &topSize);
    if (!topSize.ResultDataMaxSizeInBytes) throw RtgiError{E_FAIL, "invalid TLAS prebuild size"};
    ensureBuffer(r, slot.top, topSize.ResultDataMaxSizeInBytes, false, true);
    ensureBuffer(r, slot.scratch, std::max({bottomSize.ScratchDataSizeInBytes,
        bottomSize.UpdateScratchDataSizeInBytes, topSize.ScratchDataSizeInBytes}), false);
    /* Moving skinned meshes keep their triangles, so refit the last BLAS: much
       cheaper than a build. Rebuild periodically, as refits loosen the BVH. */
    const bool refit = r.lastBuilt && r.refits < 30 && r.indices == r.previousIndices &&
        r.positions.size() == r.previousPositions.size();
    r.refits = refit ? r.refits + 1 : 0;
    if (refit) {
        bottom.Flags |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PERFORM_UPDATE;
        if (r.timing) ++r.stats.refitted;
    }
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC build{};
    build.Inputs = bottom;
    build.DestAccelerationStructureData = slot.bottom->GetGPUVirtualAddress();
    if (refit) build.SourceAccelerationStructureData = r.lastBuilt->bottom->GetGPUVirtualAddress();
    build.ScratchAccelerationStructureData = slot.scratch->GetGPUVirtualAddress();
    auto *commands = slot.commands.Get();
    // Reused result and scratch buffers were read/written by an earlier frame.
    uavBarrier(commands, nullptr);
    commands->BuildRaytracingAccelerationStructure(&build, 0, nullptr);
    uavBarrier(commands, slot.bottom.Get());
    uavBarrier(commands, slot.scratch.Get());
    build.Inputs = top;
    build.DestAccelerationStructureData = slot.top->GetGPUVirtualAddress();
    build.SourceAccelerationStructureData = 0;
    commands->BuildRaytracingAccelerationStructure(&build, 0, nullptr);
    uavBarrier(commands, slot.top.Get());
}

static void traceFrame(D3dRtgi &r, RtgiSlot &slot, const Float4x4 &inverse)
{
    struct Constants {
        Float4x4 inverse, camera, previous;
        UINT width, height, fullWidth, fullHeight, frame, history;
        float padding[2];
        Float4x4 rayInverse;
        Float4 eye;
    };
    static_assert(sizeof(Constants) == 304, "HLSL frame layout");
    Constants constants{inverse, r.camera, r.previousCamera, r.traceWidth, r.traceHeight,
        r.width, r.height, UINT(r.frame), UINT(r.historyValid), {0, 0}};
    Float4 eye = Float4{0, 0, 1, 0} * inverse;
    if (std::abs(eye.w) > 1e-8f) eye = {eye.x / eye.w, eye.y / eye.w, eye.z / eye.w, 1};
    else eye = {};
    constants.eye = eye;
    // Unproject relative to the eye: subtracting two near-plane world points
    // loses the ray direction when the camera is far from the world origin.
    const Float4x4 translation{{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {eye.x, eye.y, eye.z, 1}}};
    // A partial matrix would put NaNs into the GI history; fall back to D3D11 instead.
    if (!matrixInverse(translation * r.camera, constants.rayInverse))
        throw RtgiError{E_INVALIDARG, "invert the eye-relative camera"};
    upload(r, slot.constants, &constants, sizeof constants);
    const unsigned current = unsigned(r.frame & 1), previous = current ^ 1;
    ID3D12Resource *reads[frameTextures] = {r.depth.resource.Get(), r.color.resource.Get(),
        r.history[previous].resource.Get(), r.position[previous].resource.Get(),
        r.raw.resource.Get(), r.history[current].resource.Get(),
        r.position[current].resource.Get(), r.normal[current].resource.Get(),
        r.normal[previous].resource.Get(), r.motion.resource.Get()};
    ID3D12Resource *writes[frameUavs] = {r.raw.resource.Get(), r.history[current].resource.Get(),
        r.gi.resource.Get(), r.position[current].resource.Get(), r.normal[current].resource.Get(),
        r.motion.resource.Get()};
    auto descriptor = slot.descriptors->GetCPUDescriptorHandleForHeapStart();
    const UINT stride = r.device12->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    ID3D12Resource *filterInputs[] = {writes[1], r.filtered.resource.Get(), writes[0], r.filtered.resource.Get()};
    ID3D12Resource *filterOutputs[] = {r.filtered.resource.Get(), writes[0], r.filtered.resource.Get(), writes[2]};
    auto bufferView = [&](ID3D12Resource *resource, size_t count, UINT elementSize) {
        D3D12_SHADER_RESOURCE_VIEW_DESC view{};
        view.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        view.Buffer.NumElements = UINT(count);
        view.Buffer.StructureByteStride = elementSize;
        r.device12->CreateShaderResourceView(resource, &view, descriptor);
        descriptor.ptr += stride;
    };
    const bool reflectedBefore = std::exchange(r.reflected,
        std::any_of(r.materials.begin(), r.materials.end(), [](const RtgiMaterial &m) { return m.reflect > 0; }));
    /* Tables 0-3 are GI's, one for each filter pass. 4 traces and accumulates the reflections, 5 and 6 filter them. */
    ID3D12Resource *reflectRaw = r.reflectRaw.resource.Get(), *reflectNow = r.reflectHistory[current].resource.Get(),
        *reflectBefore = r.reflectHistory[previous].resource.Get(), *reflectFiltered = r.reflectFiltered.resource.Get(),
        *reflection = r.reflection.resource.Get();
    for (unsigned pass = 0; pass < (r.reflected ? 7u : 4u); ++pass) {
        for (unsigned i = 0; i < frameTextures; ++i) {
            auto *resource = i == 5 && pass < 4 ? filterInputs[pass] : reads[i];
            if (pass >= 4 && i == 2) resource = reflectBefore;
            if (pass >= 4 && i == 4) resource = reflectRaw;
            if (pass >= 4 && i == 5) resource = pass == 6 ? reflectFiltered : reflectNow;
            D3D12_SHADER_RESOURCE_VIEW_DESC view{};
            view.Format = resource->GetDesc().Format;
            view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            view.Texture2D.MipLevels = 1;
            r.device12->CreateShaderResourceView(resource, &view, descriptor);
            descriptor.ptr += stride;
        }
        bufferView(slot.vertices.Get(), r.positions.size(), sizeof(Float3));
        bufferView(slot.indices.Get(), r.indices.size(), sizeof(uint32_t));
        bufferView(slot.uvs.Get(), r.uvs.size(), sizeof(Float2));
        bufferView(slot.triangles.Get(), r.triangles.size(), sizeof(uint32_t));
        bufferView(slot.materials.Get(), std::max(size_t(1), r.materials.size()), sizeof(RtgiMaterial));
        bufferView(slot.normals.Get(), r.normals.size(), sizeof(Float3));
        bufferView(slot.motions.Get(), r.motions.size(), sizeof(Float3));
        D3D12_SHADER_RESOURCE_VIEW_DESC alpha{};
        alpha.Format = DXGI_FORMAT_R8_UNORM;
        alpha.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
        alpha.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        alpha.Texture2DArray.MipLevels = 1;
        alpha.Texture2DArray.ArraySize = alphaSlices;
        r.device12->CreateShaderResourceView(r.alpha.resource.Get(), &alpha, descriptor);
        descriptor.ptr += stride;
        alpha.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        r.device12->CreateShaderResourceView(r.albedo.resource.Get(), &alpha, descriptor);
        descriptor.ptr += stride;
        bufferView(slot.tints.Get(), r.tints.size(), sizeof(Float3));
        for (unsigned i = 0; i < frameUavs; ++i) {
            auto *resource = i == 2 && pass < 4 ? filterOutputs[pass] : writes[i];
            if (pass >= 4 && i == 0) resource = reflectRaw;
            if (pass >= 4 && i == 1) resource = reflectNow;
            if (pass >= 4 && i == 2) resource = pass == 5 ? reflectFiltered : reflection;
            D3D12_UNORDERED_ACCESS_VIEW_DESC view{};
            view.Format = resource->GetDesc().Format;
            view.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
            r.device12->CreateUnorderedAccessView(resource, nullptr, &view, descriptor);
            descriptor.ptr += stride;
        }
    }
    auto *commands = slot.commands.Get();
    constexpr auto common = D3D12_RESOURCE_STATE_COMMON;
    constexpr auto srv = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    constexpr auto uav = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    for (unsigned i = 0; i < 4; ++i) transition(commands, reads[i], common, srv);
    transition(commands, reads[8], common, srv);
    transition(commands, r.alpha.resource.Get(), common, srv);
    transition(commands, r.albedo.resource.Get(), common, srv);
    for (unsigned i : {0u, 1u, 3u, 4u, 5u}) transition(commands, writes[i], common, uav);
    commands->SetComputeRootSignature(r.root.Get());
    commands->SetDescriptorHeaps(1, slot.descriptors.GetAddressOf());
    commands->SetComputeRootShaderResourceView(0, slot.top->GetGPUVirtualAddress());
    commands->SetComputeRootConstantBufferView(1, slot.constants->GetGPUVirtualAddress());
    commands->SetComputeRootDescriptorTable(2, slot.descriptors->GetGPUDescriptorHandleForHeapStart());
    const UINT x = (r.traceWidth + 7) / 8, y = (r.traceHeight + 7) / 8;
    commands->SetPipelineState(r.trace.Get());
    commands->Dispatch(x, y, 1);
    transition(commands, writes[0], uav, srv);
    transition(commands, writes[3], uav, srv);
    transition(commands, writes[4], uav, srv);
    transition(commands, writes[5], uav, srv);
    stamp12(r, commands, 2);
    commands->SetPipelineState(r.temporal.Get());
    commands->SetComputeRoot32BitConstant(3, 1, 0);
    commands->Dispatch(x, y, 1);
    transition(commands, writes[1], uav, srv);
    stamp12(r, commands, 3);
    commands->SetPipelineState(r.spatial.Get());
    auto table = slot.descriptors->GetGPUDescriptorHandleForHeapStart();
    for (unsigned pass = 0; pass < 4; ++pass) {
        // raw is no longer needed by temporal; reuse it as a filter scratch image.
        transition(commands, filterOutputs[pass], pass == 0 || pass == 3 ? common : srv, uav);
        commands->SetComputeRootDescriptorTable(2, table);
        commands->SetComputeRoot32BitConstant(3, 1u << pass, 0);
        commands->Dispatch(x, y, 1);
        transition(commands, filterOutputs[pass], uav, pass == 3 ? common : srv);
        table.ptr += frameDescriptors * stride;
    }
    if (r.reflected) {
        const auto run = [&](ID3D12PipelineState *state, ID3D12Resource *output, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
            transition(commands, output, before, uav);
            commands->SetPipelineState(state);
            commands->Dispatch(x, y, 1);
            transition(commands, output, uav, after);
        };
        transition(commands, reflectBefore, common, srv);
        commands->SetComputeRootDescriptorTable(2, table);
        run(r.reflect.Get(), reflectRaw, common, srv);
        commands->SetComputeRoot32BitConstant(3, reflectedBefore, 0);
        run(r.temporal.Get(), reflectNow, common, srv);
        for (unsigned pass = 0; pass < 2; ++pass) {
            table.ptr += frameDescriptors * stride;
            commands->SetComputeRootDescriptorTable(2, table);
            commands->SetComputeRoot32BitConstant(3, 1u << pass, 0);
            run(r.spatial.Get(), pass ? reflection : reflectFiltered, common, pass ? common : srv);
        }
        for (auto *resource : {reflectRaw, reflectNow, reflectBefore, reflectFiltered}) transition(commands, resource, srv, common);
    }
    stamp12(r, commands, 4);
    for (auto *resource : reads) transition(commands, resource, srv, common);
    transition(commands, r.filtered.resource.Get(), srv, common);
    transition(commands, r.alpha.resource.Get(), srv, common);
    transition(commands, r.albedo.resource.Get(), srv, common);
}

static void fullscreen(D3dRtgi &r, ID3D11DeviceContext *context, ID3D11PixelShader *shader,
    UINT width, UINT height, ID3D11ShaderResourceView *const *inputs, UINT inputCount,
    ID3D11RenderTargetView *const *targets, UINT targetCount, ID3D11BlendState *blend = nullptr)
{
    // d3d_rtgi_apply clears the context once; each pass rebinds what it uses and unbinds its views.
    ID3D11ShaderResourceView *const unbound[4] = {};
    const D3D11_VIEWPORT viewport{0, 0, float(width), float(height), 0, 1};
    context->RSSetViewports(1, &viewport);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(r.fullscreen.Get(), nullptr, 0);
    context->PSSetShader(shader, nullptr, 0);
    context->PSSetConstantBuffers(0, 1, r.constants11.GetAddressOf());
    context->PSSetSamplers(0, 1, r.linear.GetAddressOf());
    context->PSSetShaderResources(0, inputCount, inputs);
    context->OMSetRenderTargets(targetCount, targets, nullptr);
    context->OMSetBlendState(blend, nullptr, UINT_MAX);
    context->Draw(3, 0);
    // The next pass may write these inputs or read these targets.
    context->PSSetShaderResources(0, inputCount, unbound);
    context->OMSetRenderTargets(0, nullptr, nullptr);
}

// reprojection: null for a traced frame, else this frame's clip space to the traced one's.
static void setConstants(D3dRtgi &r, ID3D11DeviceContext *context, const Float4x4 *reprojection)
{
    const CompositeConstants values{{float(r.width), float(r.height)}, r.strength,
        r.split ? 0.5f : 0.0f, {float(r.traceWidth), float(r.traceHeight)}, float(r.scale),
        reprojection != nullptr, reprojection ? *reprojection : Float4x4{}};
    context->UpdateSubresource(r.constants11.Get(), 0, nullptr, &values, 0, 0);
}

static void composite(D3dRtgi &r, ID3D11DeviceContext *context, ID3D11RenderTargetView *target,
    ID3D11ShaderResourceView *depth, uint32_t depthSamples)
{
    // The reduced color stands in for the target, which cannot be read while bound.
    ID3D11ShaderResourceView *inputs[] = {r.color.srv.Get(), depth, r.gi.srv.Get(), r.depth.srv.Get()};
    for (UINT pass = depthSamples > 1 ? 1 : 0; pass < (depthSamples > 1 ? 3u : 1u); ++pass)
        fullscreen(r, context, r.composite[pass].Get(), r.width, r.height, inputs, 4, &target, 1, r.blend.Get());
    if (!r.reflected) return;
    inputs[2] = r.reflection.srv.Get();
    for (UINT pass = depthSamples > 1 ? 1 : 0; pass < (depthSamples > 1 ? 3u : 1u); ++pass)
        fullscreen(r, context, r.reflectComposite[pass].Get(), r.width, r.height, inputs, 4, &target, 1, r.screenBlend.Get());
}

static void traceAndComposite(D3dRtgi &r, ID3D11DeviceContext *context, ID3D11RenderTargetView *target,
    ID3D11ShaderResourceView *color, ID3D11ShaderResourceView *depth, uint32_t depthSamples,
    const Float4x4 &inverse, RtgiTimer11 *timer, bool &wroteTarget)
{
    setConstants(r, context, nullptr);
    auto &slot = r.slots[r.frame % 3];
    {
        const CpuClock wait(r.timing ? &r.stats.waitMs : nullptr);
        waitFence(r, r.done12.Get(), slot.completion);
    }
    readStamps12(r, slot);
    check(slot.allocator->Reset(), "reset frame allocator");
    check(slot.commands->Reset(slot.allocator.Get(), nullptr), "reset frame commands");
    stamp12(r, slot.commands.Get(), 0);
    buildScene(r, slot);
    stamp12(r, slot.commands.Get(), 1);
    traceFrame(r, slot, inverse);
    if (r.stamps12) {
        const UINT first = UINT(r.frame % 3) * stampsPerSlot;
        slot.commands->ResolveQueryData(r.stamps12.Get(), D3D12_QUERY_TYPE_TIMESTAMP, first,
            stampsPerSlot, r.stampReadback.Get(), first * sizeof(UINT64));
        slot.timed = true;
    }
    check(slot.commands->Close(), "close frame commands");

    if (timer) {
        context->Begin(timer->disjoint.Get());
        context->End(timer->stamps[0].Get());
    }
    for (bool color : {false, true}) for (UINT i = 0; i < alphaSlices; ++i) {
        auto &slice = color ? r.colorCache[i] : r.alphaCache[i];
        if (slice.used != r.capture || !slice.dirty) continue;
        fullscreen(r, context, color ? r.copyColor.Get() : r.copyAlpha.Get(), alphaSize, alphaSize,
            slice.source.GetAddressOf(), 1, slice.target.GetAddressOf(), 1);
        slice.dirty = false;
    }
    ID3D11ShaderResourceView *inputs[] = {color, depth};
    ID3D11RenderTargetView *targets[] = {r.depth.rtv.Get(), r.color.rtv.Get()};
    fullscreen(r, context, r.reduce[depthSamples > 1].Get(), r.traceWidth, r.traceHeight, inputs, 2, targets, 2);
    if (timer) context->End(timer->stamps[1].Get());
    const UINT64 inputValue = r.frame * 2 + 1, doneValue = r.frame + 1;
    check(r.context11->Signal(r.ready11.Get(), inputValue), "signal D3D11 input ready");
    r.readyValue = inputValue;
    context->Flush();
    check(r.queue->Wait(r.ready12.Get(), inputValue), "D3D12 wait for input");
    ID3D12CommandList *lists[] = {slot.commands.Get()};
    r.queue->ExecuteCommandLists(1, lists);
    r.unawaitedWork = true;
    check(r.queue->Signal(r.done12.Get(), doneValue), "signal GI ready");
    r.unawaitedWork = false;
    r.doneValue = slot.completion = doneValue;
    r.lastBuilt = &slot;
    check(r.device12->GetDeviceRemovedReason(), "D3D12 device removed before D3D11 wait");
    check(r.context11->Wait(r.done11.Get(), doneValue), "D3D11 wait for GI");
    if (timer) context->End(timer->stamps[2].Get());
    composite(r, context, target, depth, depthSamples);
    wroteTarget = true;
    if (timer) context->End(timer->stamps[3].Get());
    check(r.context11->Signal(r.ready11.Get(), inputValue + 1), "signal GI consumed");
    r.readyValue = inputValue + 1;
    context->Flush();
    check(r.device12->GetDeviceRemovedReason(), "D3D12 frame execution");
    check(r.device11->GetDeviceRemovedReason(), "D3D11 frame execution");
    r.previousCamera = r.camera;
    r.previousOpenCamera = r.openCamera;
    r.historyValid = true;
    if (r.timing) {
        ++r.stats.traced;
        r.stats.triangles += r.indices.size() / 3;
    }
    ++r.frame;
}

// A frame between traces lights itself with the last traced GI, reprojected
// from that frame's camera. D3D12 is idle: its last work finished before the
// last composite, and the next trace waits for this frame's D3D11 work.
static void reuseAndComposite(D3dRtgi &r, ID3D11DeviceContext *context, ID3D11RenderTargetView *target,
    ID3D11ShaderResourceView *depth, uint32_t depthSamples, const Float4x4 &inverse, RtgiTimer11 *timer)
{
    const Float4x4 reprojection = inverse * r.previousCamera;
    setConstants(r, context, &reprojection);
    if (timer) {
        context->Begin(timer->disjoint.Get());
        context->End(timer->stamps[0].Get());
        context->End(timer->stamps[1].Get());
        context->End(timer->stamps[2].Get());
    }
    composite(r, context, target, depth, depthSamples);
    if (timer) context->End(timer->stamps[3].Get());
    if (r.timing) ++r.stats.reused;
}

// Drops the capture's geometry. History and motion stay on the last traced frame.
static void closeCapture(D3dRtgi &r)
{
    r.meshes.clear();
    r.motions.clear();
    r.positions.clear();
    r.normals.clear();
    r.indices.clear();
    r.uvs.clear();
    r.tints.clear();
    r.triangles.clear();
    r.materials.clear();
    // Let go of textures no draw used lately, or a reloaded pack's old ones stay in video memory.
    for (auto *cache : {r.alphaCache, r.colorCache})
        for (UINT i = 0; i < alphaSlices; ++i)
            if (cache[i].source && r.capture - cache[i].used > 600) cache[i].source.Reset();
    // Forget meshes that moved on at once, and ones out of sight for a few seconds.
    if (r.frame % 8 == 0) {
        for (auto mesh = r.meshCache.begin(); mesh != r.meshCache.end();)
            if (mesh->second.used + (mesh->second.positions.empty() ? 1 : 240) < r.frame) mesh = r.meshCache.erase(mesh);
            else ++mesh;
        for (auto topology = r.topologies.begin(); topology != r.topologies.end();)
            if (topology->second.used + 240 < r.frame) topology = r.topologies.erase(topology);
            else ++topology;
    }
    ++r.capture;
    r.cameraTriangles = 0;
    r.captureOpen = r.reuse = false;
    r.reuseDraws = 0;
}

void d3d_rtgi_finish(D3dRtgi *r)
{
    if (r != nullptr) r->helper.finish();
}

void d3d_rtgi_discard(D3dRtgi *r, bool forget)
{
    if (r == nullptr) return;
    r->helper.finish();
    if (r->captureOpen) closeCapture(*r);
    if (forget) r->historyValid = false;
}

bool d3d_rtgi_failed(const D3dRtgi *r)
{
    return r->failed;
}

bool d3d_rtgi_is_reusing(const D3dRtgi *r)
{
    return r != nullptr && r->captureOpen && r->reuse;
}

bool d3d_rtgi_apply(D3dRtgi *r, ID3D11DeviceContext *context, ID3D11RenderTargetView *target,
    ID3D11ShaderResourceView *color, ID3D11ShaderResourceView *depth, uint32_t depthSamples)
{
    bool applied = false, wroteTarget = false;
    if (r) {
        const CpuClock clock(r->timing ? &r->stats.collectMs : nullptr);
        r->helper.finish();
    }
    const bool recorded = r && (r->reuse ? r->reuseDraws != 0 : !r->indices.empty());
    if (recorded && !r->failed && context && target && (color || r->reuse) && depth) {
        try {
            if (context != r->context11.Get()) throw RtgiError{E_INVALIDARG, "unexpected D3D11 context"};
            check(r->device12->GetDeviceRemovedReason(), "D3D12 device removed");
            check(r->device11->GetDeviceRemovedReason(), "D3D11 device removed");
            Float4x4 inverse;
            if (matrixInverse(r->camera, inverse) &&
                (!r->reuse || cameraContinues(inverse * r->previousCamera, r->cameraDepthScale, r->cameraDepthOffset))) {
                context->ClearState();
                RtgiTimer11 *timer = r->timing ? &r->timer11[r->passes++ % timers11] : nullptr;
                if (timer) readTimer11(*r, *timer);
                if (r->reuse) {
                    reuseAndComposite(*r, context, target, depth, depthSamples, inverse, timer);
                    wroteTarget = true;
                } else {
                    traceAndComposite(*r, context, target, color, depth, depthSamples, inverse, timer, wroteTarget);
                }
                if (timer) {
                    context->End(timer->disjoint.Get());
                    timer->pending = true;
                }
                applied = true;
            }
        } catch (const RtgiError &error) { fail(*r, error.operation, error.result); }
        catch (const std::exception &error) { fail(*r, error.what()); }
    }
    if (r) {
        // Motion and history stay relative to the last traced frame.
        if (!r->reuse) {
            r->previousPositions.swap(r->positions);
            r->previousMeshes.swap(r->meshes);
            r->previousIndices.swap(r->indices);
            if (!applied) r->lastBuilt = nullptr;
        }
        closeCapture(*r);
        if (!applied) r->historyValid = false;
    }
    if (context) context->ClearState();
    // If composite already blended onto target before a late signal failed, report true
    // so the presenter does not also run SSGI on top of this frame.
    return applied || wroteTarget;
}
