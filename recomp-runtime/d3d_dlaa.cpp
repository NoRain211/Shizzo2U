// SPDX-License-Identifier: GPL-3.0-or-later
#include "d3d_dlaa.h"
#include "d3d_matrix.h"
#include "d3d_scene.h"

#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>

#include "streamline/sl.h"
#include "streamline/sl_dlss.h"
// It reports to stdout; the reason goes on this file's one log line instead.
#define printf(...) static_cast<void>(0)
#include "streamline/sl_security.h"
#undef printf

/* NVIDIA's DLLs are built with MSVC, this with it or llvm-mingw. Only these
   structures cross the boundary, so their layout must be the one upstream asserts. */
#ifdef __clang__
#pragma clang diagnostic ignored "-Winvalid-offsetof"
#endif
static_assert(offsetof(sl::Preferences, renderAPI) == 136, "Streamline Preferences layout");
static_assert(offsetof(sl::Resource, internalFlags) == 104, "Streamline Resource layout");
static_assert(offsetof(sl::ResourceTag, extent) == 48, "Streamline ResourceTag layout");
static_assert(offsetof(sl::Constants, motionVectorsJittered) == 450, "Streamline Constants layout");

namespace {

// Streamline runs NGX only for a named project: this port's own random id.
constexpr char kProjectId[] = "6f1d0c52-8a3e-4f0b-9b57-2c1e64d7a9f3";
constexpr const wchar_t *kFiles[] = {
    L"sl.interposer.dll", L"sl.common.dll", L"sl.dlss.dll", L"nvngx_dlss.dll"};

struct Streamline {
    std::filesystem::path folder;
    bool (*verify)(const wchar_t *) = nullptr;
    HMODULE module = nullptr;  // never freed: Streamline leaves hooks and threads behind
    bool running = false;
    PFun_slInit *init = nullptr;
    PFun_slShutdown *shutdown = nullptr;
    PFun_slIsFeatureSupported *is_supported = nullptr;
    PFun_slSetD3DDevice *set_device = nullptr;
    PFun_slUpgradeInterface *upgrade = nullptr;
    PFun_slGetFeatureFunction *get_function = nullptr;
    PFun_slGetNewFrameToken *new_token = nullptr;
    PFun_slSetConstants *set_constants = nullptr;
    PFun_slEvaluateFeature *evaluate = nullptr;
    PFun_slFreeResources *free_resources = nullptr;
    PFun_slDLSSSetOptions *set_options = nullptr;
};
Streamline streamline;

// Streamline logs from a thread of its own.
std::mutex log_lock;
std::string last_problem;
std::atomic<bool> evaluation_failed{false};

void onLog(sl::LogType type, const char *message)
{
    static const bool verbose = recompD3dEnvFlag("RECOMP_D3D_DLAA_LOG", false);
    if (message == nullptr) return;
    if (verbose) std::fprintf(stderr, "recomp streamline: %s\n", message);
    if (type == sl::LogType::eInfo) return;
    // slEvaluateFeature returns eOk even when the DLSS network did not run; only the log says so.
    if (std::strstr(message, "NGX evaluate feature failed") != nullptr) evaluation_failed = true;
    std::lock_guard<std::mutex> lock(log_lock);
    last_problem = message;
    while (!last_problem.empty() && std::strchr("\r\n ", last_problem.back()) != nullptr) last_problem.pop_back();
}

bool unavailable(const std::string &reason)
{
    std::lock_guard<std::mutex> lock(log_lock);
    std::fprintf(stderr, "recomp d3d presenter: DLAA unavailable, using the other anti-aliasing: %s%s%s\n",
        reason.c_str(), last_problem.empty() ? "" : "; Streamline: ", last_problem.c_str());
    return false;
}

// Runs one Streamline call and names it when it fails.
bool succeeded(const char *call, sl::Result result)
{
    return result == sl::Result::eOk ||
        unavailable(std::string(call) + " failed with result " + std::to_string(static_cast<int>(result)));
}

template <typename Function>
bool load(Function *&function, const char *name)
{
    function = reinterpret_cast<Function *>(reinterpret_cast<void *>(GetProcAddress(streamline.module, name)));
    return function != nullptr || unavailable(std::string("sl.interposer.dll has no ") + name);
}

bool loadInterposer()
{
    if (streamline.module != nullptr) return true;
    if (streamline.folder.empty()) return unavailable("no DLSS folder is set");
    std::error_code error;
    for (const wchar_t *file : kFiles) {
        if (!std::filesystem::is_regular_file(streamline.folder / file, error))
            return unavailable("the dlss folder has no " + std::filesystem::path(file).u8string());
    }
    // Streamline checks the other DLLs' signatures itself before it loads them.
    const std::filesystem::path path = streamline.folder / kFiles[0];
    if (!(streamline.verify != nullptr ? streamline.verify : sl::security::verifyEmbeddedSignature)(path.c_str()))
        return unavailable("sl.interposer.dll is not signed by NVIDIA");
    // A damaged DLL would otherwise stop the game behind Windows' "Bad Image" dialog.
    DWORD mode = 0u;
    SetThreadErrorMode(SEM_FAILCRITICALERRORS, &mode);
    streamline.module = LoadLibraryExW(path.c_str(), nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    const DWORD failure = GetLastError();
    SetThreadErrorMode(mode, nullptr);
    if (streamline.module == nullptr)
        return unavailable("sl.interposer.dll did not load, error " + std::to_string(failure));
    if (load(streamline.init, "slInit") && load(streamline.shutdown, "slShutdown") &&
        load(streamline.is_supported, "slIsFeatureSupported") && load(streamline.set_device, "slSetD3DDevice") &&
        load(streamline.upgrade, "slUpgradeInterface") && load(streamline.get_function, "slGetFeatureFunction") &&
        load(streamline.new_token, "slGetNewFrameToken") && load(streamline.set_constants, "slSetConstants") &&
        load(streamline.evaluate, "slEvaluateFeature") && load(streamline.free_resources, "slFreeResources"))
        return true;
    FreeLibrary(streamline.module);  // nothing in it ran yet
    streamline.module = nullptr;
    return false;
}

bool deviceLuid(ID3D11Device *device, LUID &luid)
{
    IDXGIDevice *dxgi = nullptr;
    IDXGIAdapter *adapter = nullptr;
    DXGI_ADAPTER_DESC desc{};
    const bool found = SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&dxgi))) &&
        SUCCEEDED(dxgi->GetAdapter(&adapter)) && SUCCEEDED(adapter->GetDesc(&desc));
    if (adapter != nullptr) adapter->Release();
    if (dxgi != nullptr) dxgi->Release();
    luid = desc.AdapterLuid;
    return found;
}

// Everything after slInit; a failure shuts Streamline down again.
bool attach(ID3D11Device *device, IDXGISwapChain **swap_chain)
{
    LUID luid{};
    if (!deviceLuid(device, luid)) return unavailable("the GPU has no adapter id");
    sl::AdapterInfo adapter;
    adapter.deviceLUID = reinterpret_cast<uint8_t *>(&luid);
    adapter.deviceLUIDSizeInBytes = sizeof luid;
    void *set_options = nullptr;
    if (!succeeded("the DLSS support check (an RTX GPU and a current driver)",
            streamline.is_supported(sl::kFeatureDLSS, adapter)) ||
        !succeeded("slSetD3DDevice", streamline.set_device(device)) ||
        !succeeded("slGetFeatureFunction",
            streamline.get_function(sl::kFeatureDLSS, "slDLSSSetOptions", set_options))) return false;
    streamline.set_options = reinterpret_cast<PFun_slDLSSSetOptions *>(set_options);
    if (streamline.set_options == nullptr) return unavailable("sl.dlss.dll has no slDLSSSetOptions");
    return succeeded("slUpgradeInterface", streamline.upgrade(reinterpret_cast<void **>(swap_chain)));
}

sl::float4x4 matrix(const Float4x4 &from)
{
    sl::float4x4 to;
    static_assert(sizeof to == sizeof from, "both are 16 row-major floats");
    std::memcpy(static_cast<void *>(&to), &from, sizeof to);
    return to;
}

/* DLSS itself reads the jitter, vector scale, depth direction and reset; the
   camera is filled in because Streamline asks for all of it. */
sl::Constants constantsFor(const RecompDlaaFrame &frame)
{
    const Float4x4 identity{{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}}};
    Float4x4 projection = identity, unproject = identity, to_previous = identity, from_previous = identity;
    Float4x4 camera_world = identity;
    sl::Constants constants;
    constants.cameraNear = 0.1f;
    constants.cameraFar = 1000.0f;
    constants.cameraFOV = 1.0f;
    constants.cameraAspectRatio = static_cast<float>(frame.width) / static_cast<float>(frame.height);
    Float4x4 view_projection, previous, clip_to_world, previous_to_world;
    std::memcpy(&view_projection, frame.camera.view_projection, sizeof view_projection);
    std::memcpy(&previous, frame.previous.view_projection, sizeof previous);
    if (frame.camera.valid && recomp_scene_projection(frame.camera.projection) &&
        matrixInverse(view_projection, clip_to_world)) {
        std::memcpy(&projection, frame.camera.projection, sizeof projection);
        const float scale = projection.m[2][2], offset = projection.m[3][2];
        matrixInverse(projection, unproject);
        camera_world = projection * clip_to_world;
        constants.cameraNear = -offset / scale;
        if (scale > 1.0f) constants.cameraFar = offset / (1.0f - scale);
        constants.cameraFOV = 2.0f * std::atan(1.0f / projection.m[1][1]);
        constants.cameraAspectRatio = projection.m[1][1] / projection.m[0][0];
        if (frame.previous.valid && matrixInverse(previous, previous_to_world)) {
            to_previous = clip_to_world * previous;
            from_previous = previous_to_world * view_projection;
        }
    }
    const auto row = [&](int r) {
        return sl::float3(camera_world.m[r][0], camera_world.m[r][1], camera_world.m[r][2]);
    };
    constants.cameraViewToClip = matrix(projection);
    constants.clipToCameraView = matrix(unproject);
    constants.clipToPrevClip = matrix(to_previous);
    constants.prevClipToClip = matrix(from_previous);
    constants.cameraRight = row(0);
    constants.cameraUp = row(1);
    constants.cameraFwd = row(2);
    constants.cameraPos = row(3);
    constants.cameraPinholeOffset = sl::float2(0.0f, 0.0f);
    constants.jitterOffset = sl::float2(frame.jitter[0], frame.jitter[1]);
    // The vectors are in pixels, from this frame to the last one, without the jitter.
    constants.mvecScale = sl::float2(1.0f / static_cast<float>(frame.width), 1.0f / static_cast<float>(frame.height));
    constants.depthInverted = sl::Boolean::eFalse;
    constants.cameraMotionIncluded = sl::Boolean::eTrue;
    constants.motionVectors3D = sl::Boolean::eFalse;
    constants.reset = frame.reset ? sl::Boolean::eTrue : sl::Boolean::eFalse;
    return constants;
}

} // namespace

void recomp_dlaa_configure(const std::string &folder, bool (*verify)(const wchar_t *path))
{
    std::error_code error;
    streamline.folder = folder.empty() ? std::filesystem::path{}
        : std::filesystem::absolute(std::filesystem::u8path(folder), error);
    streamline.verify = verify;
}

bool recomp_dlaa_start(ID3D11Device *device, IDXGISwapChain **swap_chain)
{
    {
        std::lock_guard<std::mutex> lock(log_lock);
        last_problem.clear();
    }
    evaluation_failed = false;
    if (streamline.running) return true;
    if (!loadInterposer()) return false;
    const wchar_t *folders[] = {streamline.folder.c_str()};
    const sl::Feature features[] = {sl::kFeatureDLSS};
    sl::Preferences preferences;
    preferences.pathsToPlugins = folders;
    preferences.numPathsToPlugins = 1u;
    preferences.logMessageCallback = onLog;
    /* Without eAllowOTA and eLoadDownloadedPlugins, only the player's own files
       run. Manual hooking: slUpgradeInterface below is the only object it wraps. */
    preferences.flags = sl::PreferenceFlags::eDisableCLStateTracking | sl::PreferenceFlags::eDisableDebugText |
        sl::PreferenceFlags::eUseManualHooking;
    preferences.featuresToLoad = features;
    preferences.numFeaturesToLoad = 1u;
    preferences.engine = sl::EngineType::eCustom;
    preferences.engineVersion = "1.0";
    preferences.projectId = kProjectId;
    preferences.renderAPI = sl::RenderAPI::eD3D11;
    if (!succeeded("slInit", streamline.init(preferences, sl::kSDKVersion))) return false;
    if (!attach(device, swap_chain)) {
        streamline.shutdown();
        return false;
    }
    streamline.running = true;
    return true;
}

bool recomp_dlaa_evaluate(const RecompDlaaFrame &frame)
{
    if (!streamline.running) return false;
    const sl::ViewportHandle viewport(0u);
    sl::DLSSOptions options;
    options.mode = sl::DLSSMode::eDLAA;
    options.outputWidth = frame.width;
    options.outputHeight = frame.height;
    options.colorBuffersHDR = sl::Boolean::eFalse;
    sl::Resource color(sl::ResourceType::eTex2d, frame.color, 0u), output(sl::ResourceType::eTex2d, frame.output, 0u);
    sl::Resource depth(sl::ResourceType::eTex2d, frame.depth, 0u), motion(sl::ResourceType::eTex2d, frame.motion, 0u);
    const sl::Extent whole{0u, 0u, frame.width, frame.height};
    const auto lifetime = sl::ResourceLifecycle::eValidUntilEvaluate;  // the HUD is drawn over the colour next
    const sl::ResourceTag color_tag(&color, sl::kBufferTypeScalingInputColor, lifetime, &whole);
    const sl::ResourceTag output_tag(&output, sl::kBufferTypeScalingOutputColor, lifetime, &whole);
    const sl::ResourceTag depth_tag(&depth, sl::kBufferTypeDepth, lifetime, &whole);
    const sl::ResourceTag motion_tag(&motion, sl::kBufferTypeMotionVectors, lifetime, &whole);
    const sl::BaseStructure *inputs[] = {&viewport, &color_tag, &output_tag, &depth_tag, &motion_tag};
    sl::FrameToken *token = nullptr;
    if (!succeeded("slGetNewFrameToken", streamline.new_token(token, nullptr)) ||
        !succeeded("slSetConstants", streamline.set_constants(constantsFor(frame), *token, viewport)) ||
        !succeeded("slDLSSSetOptions", streamline.set_options(viewport, options)) ||
        !succeeded("slEvaluateFeature", streamline.evaluate(sl::kFeatureDLSS, *token, inputs,
            static_cast<uint32_t>(std::size(inputs)), frame.context))) return false;
    return !evaluation_failed || unavailable("DLSS could not run");
}

void recomp_dlaa_release()
{
    if (streamline.running) streamline.free_resources(sl::kFeatureDLSS, sl::ViewportHandle(0u));
}

void recomp_dlaa_stop()
{
    if (streamline.running) streamline.shutdown();
    streamline.running = false;
}
