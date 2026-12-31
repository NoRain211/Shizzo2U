// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef DOA2U_RECOMP_D3D_RTGI_INTERNAL_H
#define DOA2U_RECOMP_D3D_RTGI_INTERNAL_H

/* RTGI state shared by d3d_rtgi.cpp (device, acceleration structures, trace and
   composite) and d3d_rtgi_capture.cpp (per-draw scene capture). Private to them. */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11_4.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <map>
#include <mutex>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <vector>

#include "d3d_rtgi.h"
#include "d3d_matrix.h"

using Microsoft::WRL::ComPtr;
struct Float2 { float x, y; };
struct Float3 { float x, y, z; };

inline constexpr UINT alphaSize = 256, alphaSlices = 256;
inline constexpr uint32_t opaqueMaterial = UINT32_MAX;
inline constexpr size_t ambiguousMesh = ~size_t(0);

struct RtgiError { HRESULT result; const char *operation; };

inline void check(HRESULT result, const char *operation)
{
    if (FAILED(result)) throw RtgiError{result, operation};
}

inline double elapsedMs(const LARGE_INTEGER &start)
{
    LARGE_INTEGER now, frequency;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&frequency);
    return 1000.0 * double(now.QuadPart - start.QuadPart) / double(frequency.QuadPart);
}

// Adds the scope's CPU time to total; a null total times nothing.
struct CpuClock {
    double *total;
    LARGE_INTEGER start{};
    explicit CpuClock(double *sum) : total(sum) { if (total) QueryPerformanceCounter(&start); }
    ~CpuClock() { if (total) *total += elapsedMs(start); }
};

struct RtgiTexture {
    ComPtr<ID3D12Resource> resource;
    ComPtr<ID3D11Texture2D> imported;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11RenderTargetView> rtv;
};

struct RtgiSlot {
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList4> commands;
    ComPtr<ID3D12DescriptorHeap> descriptors;
    ComPtr<ID3D12Resource> vertices, indices, instances, constants;
    ComPtr<ID3D12Resource> uvs, triangles, materials, normals, motions, tints;
    ComPtr<ID3D12Resource> bottom, top, scratch;
    UINT64 completion = 0;
    bool timed = false;  // its D3D12 timestamps await reading
};

struct RtgiCacheSlice {
    ComPtr<ID3D11ShaderResourceView> source;
    ComPtr<ID3D11RenderTargetView> target;
    UINT64 used = UINT64_MAX;
    bool dirty = false, mutableSource = false;
};

struct RtgiMaterial {
    uint32_t slice, test;
    float alpha, factor;
    uint32_t colorSlice = opaqueMaterial;
    float reflect = 0;  // how strongly it mirrors, where it is a floor
};
static_assert(sizeof(RtgiMaterial) == 24, "HLSL material layout");

// D3D11 timestamps around reduction, D3D12 wait and composite; read when reused.
struct RtgiTimer11 {
    ComPtr<ID3D11Query> disjoint, stamps[4];
    bool pending = false;
};
inline constexpr UINT stampsPerSlot = 5, timers11 = 6;

// Guest vertex buffer, compacted vertex_set, vertex count, stride and the vertices used.
using RtgiMeshKey = std::tuple<uint32_t, uint32_t, uint32_t, uint32_t, uint32_t>;

/* All that shapes a draw's scene geometry besides its vertices and indices. The
   skinning and index loops read only this, so equal inputs give an equal
   RtgiMesh. Zeroed before it is filled, as it is hashed as bytes. */
struct MeshInputs {
    uint32_t vertexAddress, vertexSet, indexAddress;
    uint32_t vertexCount, stride, indexCount, triangles, primitive, cull, weights;
    uint32_t normalOffset, texcoordOffset, diffuseOffset;
    uint32_t alphaTest, colorMaterial;
    Float2 uvScale;
    float world[4][16];
    // The rest only shapes a color material's tints.
    uint32_t lit, normalize, lights, black, factor;
    float normalMatrix[16], ambient[3], diffuse[3], directions[8][4], colors[8][4];
};
static_assert(sizeof(MeshInputs) ==
    20 * 4 + 2 * 4 + (4 * 16 + 16 + 3 + 3 + 32 + 32) * 4, "MeshInputs must have no hidden padding");

// What a draw adds to the scene, handed to the helper thread.
struct RtgiJob {
    MeshInputs inputs;
    const unsigned char *vertices = nullptr, *indices = nullptr;
    std::vector<unsigned char> copy;  // behind them, when the caller's own do not last
    RtgiMaterial material{opaqueMaterial, 0, 1, 1};
    ComPtr<ID3D11ShaderResourceView> alphaTexture, colorTexture;
    bool fighter = false;
};

/* Builds the scene beside the render thread, which submits the same draws meanwhile. Everything addMesh
   touches belongs to the helper from the first add until finish returns. */
struct RtgiHelper {
    static constexpr size_t batchSize = 32;
    std::mutex mutex;
    std::condition_variable wake, idle;
    std::vector<RtgiJob> jobs;
    bool busy = false, stop = false;
    double workMs = 0;  // read after finish
    std::thread thread;
    void start(D3dRtgi &r);
    void add(RtgiJob &&job);
    void finish();
    ~RtgiHelper();
};

// Which of a draw's vertices its triangles use, and the triangles between those. A mesh keeps its own while
// its vertices move, so this is worked out once.
struct RtgiTopology {
    std::vector<uint16_t> vertices;
    std::vector<uint32_t> indices;  // into vertices
    uint32_t usedHash = 0;
    UINT64 used = 0;  // the trace it was last seen in
};

/* A draw's finished scene geometry, kept so that a draw repeated from the same
   inputs copies it instead of skinning again. Empty until its second sight: a
   moving mesh has new inputs every frame, and would only fill the cache. */
struct RtgiMesh {
    std::vector<Float3> positions, normals, tints;
    std::vector<Float2> uvs;
    std::vector<uint32_t> indices;  // from its own first vertex
    bool alphaTest = false, colorMaterial = false;
    uint32_t alphaSlice = 0, colorSlice = 0;  // where its textures were last cached
    UINT64 used = 0;  // the trace it was last seen in
};

struct D3dRtgi {
    ComPtr<ID3D11Device5> device11;
    ComPtr<ID3D11DeviceContext4> context11;
    ComPtr<ID3D12Device5> device12;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12Fence> ready12, done12;
    ComPtr<ID3D11Fence> ready11, done11;
    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12PipelineState> trace, temporal, spatial, reflect;
    ComPtr<ID3D11VertexShader> fullscreen;
    // composite: single-sample, then the two per-pixel MSAA passes.
    ComPtr<ID3D11PixelShader> reduce[2], composite[3], reflectComposite[3];
    ComPtr<ID3D11PixelShader> copyAlpha, copyColor;
    ComPtr<ID3D11SamplerState> linear;
    ComPtr<ID3D11BlendState> blend, screenBlend;
    ComPtr<ID3D11Buffer> constants11;
    RtgiTexture depth, color, gi, raw, filtered, motion, history[2], position[2], normal[2];
    RtgiTexture reflectRaw, reflectHistory[2], reflectFiltered, reflection;
    RtgiTexture alpha, albedo;
    RtgiCacheSlice alphaCache[alphaSlices], colorCache[alphaSlices];
    RtgiSlot slots[3];
    std::vector<Float3> positions;
    std::vector<Float3> normals;  // skinned vertex normals; zero when the draw has none
    // World motion since the previous frame, so moving meshes keep their GI history.
    // Repeated draws sharing a key are marked ambiguousMesh rather than paired by order.
    std::vector<Float3> motions, previousPositions;
    std::map<RtgiMeshKey, size_t> meshes, previousMeshes;
    std::unordered_map<uint64_t, RtgiMesh> meshCache;  // by the hash of everything it is made from
    std::unordered_map<uint64_t, RtgiTopology> topologies;  // by the hash of everything it is made from
    std::vector<uint32_t> indices;
    // A frame whose triangles match the last traced frame's refits that BLAS.
    std::vector<uint32_t> previousIndices;
    RtgiSlot *lastBuilt = nullptr;
    UINT refits = 0;
    std::vector<Float2> uvs;
    std::vector<Float3> tints;
    std::vector<uint32_t> triangles;
    std::vector<RtgiMaterial> materials;
    Float4x4 camera{}, previousCamera{};
    float cameraDepthScale = 0, cameraDepthOffset = 0;
    // The first draw's camera in this capture and in the last traced one: a cut shows in
    // it before the capture chooses between reusing and tracing.
    Float4x4 openCamera{}, previousOpenCamera{};
    size_t cameraTriangles = 0;
    UINT width = 0, height = 0, scale = 2, traceWidth = 0, traceHeight = 0;
    float guestWidth = 1, guestHeight = 1;  // the target's size in draw viewport units
    UINT64 frame = 0, readyValue = 0, doneValue = 0;
    UINT64 capture = 0;
    float strength = 1;
    bool split = false;
    bool hitColor = true;
    bool reflections = true, reflected = false;  // wanted; in the last traced frame
    std::atomic<bool> failed{false};
    bool unawaitedWork = false, historyValid = false, alphaFullLogged = false, colorFullLogged = false;
    bool timing = false;
    // reuse: a display pass between 60 Hz ticks reprojects the last traced GI.
    bool captureOpen = false, reuse = false;
    size_t reuseDraws = 0;
    ComPtr<ID3D12QueryHeap> stamps12;
    ComPtr<ID3D12Resource> stampReadback;
    double tickMs12 = 0;
    RtgiTimer11 timer11[timers11];
    UINT64 passes = 0;
    D3dRtgiStats stats;
    RtgiHelper helper;  // last, so that its thread ends before what it works on
};

inline void fail(D3dRtgi &r, const char *operation, HRESULT result = E_FAIL)
{
    if (!r.failed.exchange(true))
        std::fprintf(stderr, "recomp rtgi: %s (0x%08lX)\n", operation,
            static_cast<unsigned long>(result));
}

#endif
