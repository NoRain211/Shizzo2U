// SPDX-License-Identifier: GPL-3.0-or-later
/* RTGI scene capture: copies each accepted draw's skinned triangles, materials
   and texture-cache slices into the frame's scene (d3d_rtgi.h). */
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11_4.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <exception>
#include <tuple>

#include "d3d_rtgi_internal.h"
#include "d3d_draw_model.h"
#include "texture_pack_codec.h"

// MSVC's std::isfinite is an out-of-line CRT call; this one runs per vertex.
static bool finite(float value)
{
    uint32_t bits;
    std::memcpy(&bits, &value, sizeof bits);
    return (bits & 0x7f800000u) != 0x7f800000u;
}

// hint: the slice this mesh's texture had last time, usually still its own.
static uint32_t textureSlice(D3dRtgi &r, ID3D11ShaderResourceView *source, bool color, uint32_t hint)
{
    auto &cache = color ? r.colorCache : r.alphaCache;
    const auto use = [&](UINT i) {
        cache[i].used = r.capture;
        cache[i].dirty |= cache[i].mutableSource;
        return i;
    };
    if (hint < alphaSlices && cache[hint].source.Get() == source) return use(hint);
    UINT oldest = alphaSlices;
    for (UINT i = 0; i < alphaSlices; ++i) {
        auto &slice = cache[i];
        if (slice.source.Get() == source) return use(i);
        if (slice.used != r.capture && (oldest == alphaSlices || !slice.source ||
            (cache[oldest].source && slice.used < cache[oldest].used))) oldest = i;
    }
    D3D11_SHADER_RESOURCE_VIEW_DESC view{};
    source->GetDesc(&view);
    if (view.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D) return opaqueMaterial;
    // Only display-domain color formats; never decode an sRGB view into this UNORM signal.
    if (color && view.Format != DXGI_FORMAT_R8G8B8A8_UNORM &&
        view.Format != DXGI_FORMAT_B8G8R8A8_UNORM && view.Format != DXGI_FORMAT_B8G8R8X8_UNORM &&
        view.Format != DXGI_FORMAT_BC1_UNORM && view.Format != DXGI_FORMAT_BC2_UNORM &&
        view.Format != DXGI_FORMAT_BC3_UNORM && view.Format != DXGI_FORMAT_BC7_UNORM) return opaqueMaterial;
    ComPtr<ID3D11Resource> resource;
    ComPtr<ID3D11Texture2D> texture;
    source->GetResource(&resource);
    if (FAILED(resource.As(&texture))) return opaqueMaterial;
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    if (oldest == alphaSlices) {
        bool &logged = color ? r.colorFullLogged : r.alphaFullLogged;
        if (!logged) std::fprintf(stderr, "recomp rtgi: %s cache full; excess draws use %s\n",
            color ? "color" : "alpha", color ? "contact fallback" : "opaque triangles");
        logged = true;
        return opaqueMaterial;
    }
    auto &slice = cache[oldest];
    slice.source = source;
    slice.used = r.capture;
    slice.dirty = true;
    // A texture pack image with generated mips is a DEFAULT render target, but never changes.
    slice.mutableSource = desc.Usage != D3D11_USAGE_IMMUTABLE &&
        !(desc.MiscFlags & D3D11_RESOURCE_MISC_GENERATE_MIPS);
    return oldest;
}

// The draw's camera in the whole target's clip space and depth, which the passes read:
// a sub-rect viewport (the select-screen portrait) covers only part of it.
static Float4x4 targetCamera(const D3dRtgi &r, const RecompD3dPresenterDrawCommand &draw)
{
    Float4x4 camera;
    std::memcpy(&camera, draw.view_projection, sizeof camera);
    const float *const view = draw.viewport;
    if (!(view[2] > 0 && view[3] > 0 && view[5] > view[4])) return camera;
    const float scaleX = view[2] / r.guestWidth, scaleY = view[3] / r.guestHeight;
    const float toTarget[16] = {
        scaleX, 0, 0, 0,
        0, scaleY, 0, 0,
        0, 0, view[5] - view[4], 0,
        2 * view[0] / r.guestWidth + scaleX - 1, 1 - 2 * view[1] / r.guestHeight - scaleY, view[4], 1};
    Float4x4 matrix;
    std::memcpy(&matrix, toTarget, sizeof matrix);
    return camera * matrix;
}

// The camera is the draw adding most triangles. Reused frames weigh draws without
// skinning, double-sided draws counting both windings, so traced frames weigh them
// the same way to pick the same draw.
static void chooseCamera(D3dRtgi &r, const RecompD3dPresenterDrawCommand &draw)
{
    const size_t weight = size_t(draw.triangle_count) * (draw.cull_mode == RECOMP_D3D_CULL_NONE ? 2 : 1);
    if (weight > r.cameraTriangles) {
        r.cameraTriangles = weight;
        r.camera = targetCamera(r, draw);
        const float *const view = draw.viewport;
        const bool sub = view[2] > 0 && view[3] > 0 && view[5] > view[4];
        const float dz = sub ? view[5] - view[4] : 1.0f;
        const float z0 = sub ? view[4] : 0.0f;
        r.cameraDepthScale = draw.projection[10] * dz + z0;
        r.cameraDepthOffset = draw.projection[14] * dz;
    }
}

/* Appends the used vertices to the scene in world space, with their UVs and tints
   when a material reads them. Clears alphaTest or colorMaterial when a vertex
   cannot carry it; false when a position is not finite. */
static bool skinVertices(D3dRtgi &r, const MeshInputs &in, const unsigned char *vertexBytes,
    const std::vector<uint16_t> &used, size_t base, bool &alphaTest, bool &colorMaterial)
{
    // ponytail: CPU skinning is sufficient here; move to compute above roughly 1M vertices/frame.
    const uint32_t vertexCount = uint32_t(used.size());
    // Presized outputs: per-vertex push_back costs more than the skinning.
    r.positions.resize(base + vertexCount);
    r.normals.resize(base + vertexCount);
    r.uvs.resize(base + vertexCount);
    r.tints.resize(base + vertexCount, Float3{1, 1, 1});
    Float3 *const positions = r.positions.data() + base, *const normals = r.normals.data() + base;
    Float2 *const uvs = r.uvs.data() + base;
    Float3 *const tints = r.tints.data() + base;
    const uint32_t weightCount = in.weights, stride = in.stride;
    const bool hasNormal = in.normalOffset != RECOMP_D3D_FVF_ABSENT;
    float world[4][16];
    std::memcpy(world, in.world, sizeof world);
    for (uint32_t v = 0; v < vertexCount; ++v) {
        const auto *bytes = vertexBytes + size_t(used[v]) * stride;
        float p[3], weights[3]{};
        std::memcpy(p, bytes, sizeof p);
        // Fixed-size copies inline; a variable-length memcpy is a CRT call per vertex.
        for (uint32_t i = 0; i < weightCount; ++i) std::memcpy(&weights[i], bytes + 12 + 4 * i, sizeof(float));
        float n[3]{};
        if (hasNormal) std::memcpy(n, bytes + in.normalOffset, sizeof n);
        // Blend the matrices, then transform once: whole-matrix loops vectorize.
        float m[16]{};
        float remainder = 1;
        for (uint32_t i = 0; i <= weightCount; ++i) {
            const float weight = i == weightCount ? remainder : weights[i];
            remainder -= weight;
            for (int k = 0; k < 16; ++k) m[k] += weight * world[i][k];
        }
        // ponytail: the world 3x3 stands in for its inverse transpose; exact for rotation and uniform scale.
        const Float3 transformed{p[0] * m[0] + p[1] * m[4] + p[2] * m[8] + m[12],
            p[0] * m[1] + p[1] * m[5] + p[2] * m[9] + m[13], p[0] * m[2] + p[1] * m[6] + p[2] * m[10] + m[14]};
        Float3 normal{n[0] * m[0] + n[1] * m[4] + n[2] * m[8],
            n[0] * m[1] + n[1] * m[5] + n[2] * m[9], n[0] * m[2] + n[1] * m[6] + n[2] * m[10]};
        if (!finite(transformed.x) || !finite(transformed.y) || !finite(transformed.z)) return false;
        positions[v] = transformed;
        if (!finite(normal.x) || !finite(normal.y) || !finite(normal.z)) normal = {};
        normals[v] = normal;
        if (alphaTest || colorMaterial) {
            Float2 uv;
            std::memcpy(&uv, bytes + in.texcoordOffset, sizeof uv);
            uv.x *= in.uvScale.x;
            uv.y *= in.uvScale.y;
            const bool usable = finite(uv.x) && finite(uv.y);
            alphaTest &= usable;
            colorMaterial &= usable;
            uvs[v] = uv;
        }
        if (colorMaterial) {
            Float3 tint{1, 1, 1};
            if (in.diffuseOffset != RECOMP_D3D_FVF_ABSENT) {
                uint32_t diffuse;
                std::memcpy(&diffuse, bytes + in.diffuseOffset, sizeof diffuse);
                tint = {((diffuse >> 16) & 255) / 255.0f,
                    ((diffuse >> 8) & 255) / 255.0f, (diffuse & 255) / 255.0f};
            } else if (in.lit) {
                const float *m = in.normalMatrix;
                float ln[3] = {n[0] * m[0] + n[1] * m[4] + n[2] * m[8],
                    n[0] * m[1] + n[1] * m[5] + n[2] * m[9], n[0] * m[2] + n[1] * m[6] + n[2] * m[10]};
                const float lengthSq = ln[0] * ln[0] + ln[1] * ln[1] + ln[2] * ln[2];
                if (in.normalize && lengthSq > 0)
                    for (float &value : ln) value /= std::sqrt(lengthSq);
                tint = {in.ambient[0], in.ambient[1], in.ambient[2]};
                for (uint32_t i = 0; i < in.lights; ++i) {
                    const float *direction = in.directions[i], *color = in.colors[i];
                    const float lambert = std::max(0.0f,
                        ln[0] * direction[0] + ln[1] * direction[1] + ln[2] * direction[2]);
                    tint.x += in.diffuse[0] * color[0] * lambert;
                    tint.y += in.diffuse[1] * color[1] * lambert;
                    tint.z += in.diffuse[2] * color[2] * lambert;
                }
            }
            colorMaterial &= std::isfinite(tint.x) && std::isfinite(tint.y) && std::isfinite(tint.z);
            tint = {std::clamp(tint.x, 0.0f, 1.0f), std::clamp(tint.y, 0.0f, 1.0f), std::clamp(tint.z, 0.0f, 1.0f)};
            if (in.black) tint = {};
            if (in.factor != UINT32_MAX) {
                tint.x *= ((in.factor >> 16) & 255) / 255.0f;
                tint.y *= ((in.factor >> 8) & 255) / 255.0f;
                tint.z *= (in.factor & 255) / 255.0f;
            }
            tints[v] = tint;
        }
    }
    return true;
}

/* Stage draws index a few vertices scattered over a large shared buffer. Skin and
   upload only those, in buffer order; usedHash tells which they were, as they
   pair up with the last frame's by position in the mesh. Parts of one buffer can use
   alike vertices, so the index address tells them apart. */
static void findTopology(const MeshInputs &in, const unsigned char *indexBytes, RtgiTopology &out)
{
    const auto indexAt = [&](uint32_t i) {
        uint16_t index;
        std::memcpy(&index, indexBytes + size_t(i) * 2, 2);
        return uint32_t(index);
    };
    uint64_t marks[65536 / 64];
    uint16_t remap[65536];
    const uint32_t markWords = (std::min(in.vertexCount, 65536u) + 63) / 64;
    std::memset(marks, 0, markWords * sizeof marks[0]);
    for (uint32_t i = 0; i < in.indexCount; ++i) {
        const uint32_t index = indexAt(i);
        if (index < in.vertexCount) marks[index / 64] |= 1ull << (index % 64);
    }
    uint64_t hash = 14695981039346656037ull ^ uint64_t(in.indexAddress) << 32;
    for (uint32_t w = 0; w < markWords; ++w) {
        hash = (hash ^ marks[w]) * 1099511628211ull;
        for (uint64_t bits = marks[w]; bits != 0; bits &= bits - 1) {
            unsigned long bit;
            _BitScanForward64(&bit, bits);
            const uint32_t index = w * 64 + uint32_t(bit);
            remap[index] = uint16_t(out.vertices.size());
            out.vertices.push_back(uint16_t(index));
        }
    }
    out.usedHash = uint32_t(hash ^ hash >> 32);
    for (uint32_t t = 0; t < in.triangles; ++t) {
        uint32_t a, b, c;
        if (in.primitive == 5) { a = indexAt(t * 3); b = indexAt(t * 3 + 1); c = indexAt(t * 3 + 2); }
        else if (in.primitive == 6) {
            a = indexAt(t); b = indexAt(t + 1); c = indexAt(t + 2);
            if (t & 1) std::swap(a, b);
        } else { a = indexAt(0); b = indexAt(t + 1); c = indexAt(t + 2); }
        if (a >= in.vertexCount || b >= in.vertexCount || c >= in.vertexCount ||
            a == b || b == c || a == c) continue;
        a = remap[a]; b = remap[b]; c = remap[c];
        /* Keep zero-area triangles: DXR never intersects them, and dropping them
           would change the triangle list whenever skinning flattens one, which
           prevents refitting the last BLAS. */
        // Rays skip back faces, as DXR sees clockwise triangles from the front. Match
        // the raster: CCW-front draws flip, and double-sided draws get both windings.
        if (in.cull == RECOMP_D3D_CULL_CLOCKWISE) std::swap(b, c);
        out.indices.insert(out.indices.end(), {a, b, c});
        if (in.cull == RECOMP_D3D_CULL_NONE) out.indices.insert(out.indices.end(), {a, c, b});
    }
}

static void appendIndices(D3dRtgi &r, const std::vector<uint32_t> &indices, size_t base)
{
    const size_t first = r.indices.size();
    if (first + indices.size() > UINT32_MAX) throw RtgiError{E_OUTOFMEMORY, "too many scene indices"};
    r.indices.resize(first + indices.size());
    for (size_t i = 0; i < indices.size(); ++i) r.indices[first + i] = indices[i] + uint32_t(base);
}

// The rest of a draw's work, on the helper thread: its triangles and vertices join the scene.
static void addMesh(D3dRtgi &r, RtgiJob &job)
{
    if (r.failed) return;
    const MeshInputs &in = job.inputs;
    bool alphaTest = in.alphaTest != 0, colorMaterial = in.colorMaterial != 0;
    const size_t base = r.positions.size(), firstIndex = r.indices.size(), firstMaterial = r.materials.size();
    const auto rollback = [&] {
        r.positions.resize(base);
        r.normals.resize(base);
        r.uvs.resize(base);
        r.tints.resize(base);
        r.indices.resize(firstIndex);
        r.triangles.resize(firstIndex / 3);
        r.materials.resize(firstMaterial);
    };
    if (uint64_t(base) + in.vertexCount > UINT32_MAX) return;
    try {
        using recomp_texture_pack_codec::Hash;
        const uint32_t shape[] = {in.indexAddress, in.vertexCount, in.triangles, in.primitive, in.cull};
        const uint64_t topologyKey = Hash(job.indices, size_t(in.indexCount) * 2, Hash(shape, sizeof shape));
        const auto shaped = r.topologies.try_emplace(topologyKey);
        RtgiTopology &topology = shaped.first->second;
        topology.used = r.frame;
        if (shaped.second) findTopology(in, job.indices, topology);
        if (topology.indices.empty()) return;
        const uint32_t vertexCount = uint32_t(topology.vertices.size());
        // A fighter's own parts move every frame, so looking them up would only cost time.
        RtgiMesh unkept, *kept = &unkept;
        bool hit = false, keep = false;
        if (!job.fighter) {
            uint64_t key = Hash(&in, colorMaterial ? sizeof in : offsetof(MeshInputs, lit), topologyKey);
            if (in.vertexCount <= in.indexCount) {
                key = Hash(job.vertices, size_t(in.vertexCount) * in.stride, key);
            } else {
                for (const uint16_t v : topology.vertices) key = Hash(job.vertices + size_t(v) * in.stride, in.stride, key);
            }
            const auto cached = r.meshCache.try_emplace(key);
            kept = &cached.first->second;
            kept->used = r.frame;
            hit = !kept->positions.empty();
            keep = !cached.second && !hit;
        }
        RtgiMesh &mesh = *kept;
        if (hit) {
            alphaTest = mesh.alphaTest;
            colorMaterial = mesh.colorMaterial;
            const auto append = [](auto &to, const auto &from) { to.insert(to.end(), from.begin(), from.end()); };
            append(r.positions, mesh.positions);
            append(r.normals, mesh.normals);
            append(r.uvs, mesh.uvs);
            append(r.tints, mesh.tints);
        } else if (!hit && !skinVertices(r, in, job.vertices, topology.vertices, base, alphaTest, colorMaterial)) {
            rollback();
            return;
        }
        appendIndices(r, topology.indices, base);
        if (keep) {
            mesh.normals.assign(r.normals.begin() + base, r.normals.end());
            mesh.uvs.assign(r.uvs.begin() + base, r.uvs.end());
            mesh.tints.assign(r.tints.begin() + base, r.tints.end());
            mesh.indices = topology.indices;
            mesh.alphaTest = alphaTest;
            mesh.colorMaterial = colorMaterial;
            mesh.positions.assign(r.positions.begin() + base, r.positions.end());
        }
        uint32_t material = opaqueMaterial;
        RtgiMaterial value = job.material;
        // A vertex that cannot carry its UVs leaves the mesh opaque.
        if (!alphaTest) value = {opaqueMaterial, value.test & (15u << 11), 1, 1, opaqueMaterial, value.reflect};
        else if (job.alphaTexture)
            value.slice = mesh.alphaSlice = textureSlice(r, job.alphaTexture.Get(), false, mesh.alphaSlice);
        if (colorMaterial && job.colorTexture)
            value.colorSlice = mesh.colorSlice = textureSlice(r, job.colorTexture.Get(), true, mesh.colorSlice);
        if (value.slice != opaqueMaterial || value.colorSlice != opaqueMaterial || value.reflect > 0) {
            material = UINT(r.materials.size());
            r.materials.push_back(value);
        }
        r.triangles.resize(r.indices.size() / 3, material);
        if (in.vertexAddress) {
            const RtgiMeshKey meshKey{in.vertexAddress, in.vertexSet,
                vertexCount, in.stride, topology.usedHash};
            r.motions.resize(r.positions.size());
            const auto inserted = r.meshes.emplace(meshKey, base);
            if (!inserted.second) {
                if (inserted.first->second != ambiguousMesh) {
                    std::fill_n(r.motions.data() + inserted.first->second, vertexCount, Float3{});
                    inserted.first->second = ambiguousMesh;
                }
            } else {
                const auto previous = r.previousMeshes.find(meshKey);
                if (previous != r.previousMeshes.end() && previous->second != ambiguousMesh &&
                    previous->second + vertexCount <= r.previousPositions.size() &&
                    std::memcmp(&r.positions[base], &r.previousPositions[previous->second],
                        vertexCount * sizeof(Float3)) != 0) {
                    for (uint32_t v = 0; v < vertexCount; ++v) {
                        const Float3 &now = r.positions[base + v], &then = r.previousPositions[previous->second + v];
                        r.motions[base + v] = {now.x - then.x, now.y - then.y, now.z - then.z};
                    }
                }
            }
        }
        r.motions.resize(r.positions.size());
        return;
    } catch (const RtgiError &error) { fail(r, error.operation, error.result); }
    catch (const std::exception &error) { fail(r, error.what()); }
    rollback();
}

void RtgiHelper::start(D3dRtgi &r)
{
    thread = std::thread([this, &r] {
        std::vector<RtgiJob> batch;
        std::unique_lock<std::mutex> lock(mutex);
        for (;;) {
            busy = false;
            idle.notify_one();
            wake.wait(lock, [this] { return stop || !jobs.empty(); });
            if (jobs.empty()) return;
            batch.swap(jobs);
            busy = true;
            lock.unlock();
            {
                const CpuClock clock(r.timing ? &workMs : nullptr);
                for (RtgiJob &job : batch) addMesh(r, job);
                batch.clear();
            }
            lock.lock();
        }
    });
}

void RtgiHelper::add(RtgiJob &&job)
{
    std::unique_lock<std::mutex> lock(mutex);
    jobs.push_back(std::move(job));
    const bool enough = jobs.size() == batchSize;  // waking it costs more than one draw's work
    lock.unlock();
    if (enough) wake.notify_one();
}

void RtgiHelper::finish()
{
    std::unique_lock<std::mutex> lock(mutex);
    if (!jobs.empty()) wake.notify_one();
    idle.wait(lock, [this] { return jobs.empty() && !busy; });
}

RtgiHelper::~RtgiHelper()
{
    if (!thread.joinable()) return;
    {
        const std::lock_guard<std::mutex> lock(mutex);
        stop = true;
    }
    wake.notify_one();
    thread.join();
}

bool d3d_rtgi_add_draw(D3dRtgi *r, const RecompD3dPresenterDrawCommand &draw,
    ID3D11ShaderResourceView *texture, ID3D11ShaderResourceView *alphaMask, bool colorMaterial, bool reuse,
    bool stable)
{
    const CpuClock clock(r && r->timing ? &r->stats.collectMs : nullptr);
    // Vertex-program draws (water) move vertices in their program; WORLD alone would misplace them.
    // Skip unlit alpha-blended layers (fire, smoke, glows) so fluctuating particle draws never break BLAS refit.
    if (!r || r->failed || !draw.has_transform || draw.target.offscreen || draw.target.no_depth ||
        draw.target.custom_depth || draw.program_count ||
        (!draw.directional.enabled && draw.blend.blend_enable) ||
        !draw.depth.depth_test_enable || !draw.depth.depth_write_enable || !draw.triangle_count || !draw.vertex_count ||
        !draw.vertex_bytes || !draw.index_bytes || draw.primitive_type < 5 || draw.primitive_type > 7) return false;
    RecompD3dVertexLayout layout{};
    if (!recomp_d3d_fvf_layout(draw.fvf, &layout) || layout.pretransformed ||
        draw.blend_weight_count > 3 || draw.blend_weight_count > layout.blend_weight_count ||
        draw.vertex_stride < 12 + 4 * layout.blend_weight_count) return false;
    for (float value : draw.view_projection) if (!std::isfinite(value)) return false;
    if (!r->captureOpen) {
        r->captureOpen = true;
        std::memcpy(&r->openCamera, draw.view_projection, sizeof r->openCamera);
        Float4x4 inverse;
        r->reuse = r->historyValid && reuse &&
            matrixInverse(r->openCamera, inverse) &&
            cameraContinues(inverse * r->previousOpenCamera, draw.projection[10], draw.projection[14]);
    }
    if (r->reuse) {
        // Only the camera is needed.
        chooseCamera(*r, draw);
        ++r->reuseDraws;
        return true;
    }
    try {
        const bool alphaKill = draw.alpha_kill && !draw.has_alpha_mask;
        bool alphaTest = (draw.depth.alpha_test_enable || alphaKill) && texture &&
            (!draw.has_alpha_mask || alphaMask) && layout.texcoord_count &&
            uint64_t(layout.texcoord_offset) + sizeof(Float2) <= draw.vertex_stride &&
            (!draw.depth.alpha_test_enable || (unsigned(draw.depth.alpha_func) < 8 && draw.depth.alpha_ref <= 255));
        // The caller must classify the original stages/pixel shader, not just the host shader.
        colorMaterial &= r->hitColor && texture && draw.has_texture && layout.texcoord_count == 1 &&
            uint64_t(layout.texcoord_offset) + sizeof(Float2) <= draw.vertex_stride &&
            !draw.has_reflection && !draw.four_tap_filter && !draw.has_alpha_mask &&
            !draw.use_texture_factor && !draw.texture_factor_modulate && !draw.texture_factor_color_scale &&
            !draw.blend.blend_enable && !draw.blend_weight_count &&
            (!draw.directional.stage_mode || (draw.directional.stage[0] == 1 && draw.directional.stage[1] == 1)) &&
            !draw.texture.render_target && !draw.texture_is_backbuffer &&
            (!draw.texture.linear || (draw.texture.width && draw.texture.height)) &&
            (!draw.directional.enabled || (draw.directional.count <= 8 &&
                layout.normal_offset != RECOMP_D3D_FVF_ABSENT &&
                uint64_t(layout.normal_offset) + 12 <= draw.vertex_stride &&
                layout.diffuse_offset == RECOMP_D3D_FVF_ABSENT)) &&
            (layout.diffuse_offset == RECOMP_D3D_FVF_ABSENT ||
                uint64_t(layout.diffuse_offset) + 4 <= draw.vertex_stride);
        // The presenter also admits point lights; this proxy evaluates only directional lights.
        if (colorMaterial && draw.directional.enabled)
            for (uint32_t i = 0; i < draw.directional.count; ++i)
                colorMaterial &= draw.directional.positions[i][3] == 0;
        // ponytail: these need more than UV0 as it is; keep those draws opaque.
        alphaTest &= !draw.has_reflection && !draw.four_tap_filter && !draw.texture_transform_uv;
        const auto &source = draw.has_alpha_mask ? draw.alpha_mask : draw.texture;
        const Float2 scale{source.linear && source.width ? 1.0f / source.width : 1.0f,
            source.linear && source.height ? 1.0f / source.height : 1.0f};
        const float (*srcWorld)[16] = draw.directional.enabled
            ? draw.directional.world_transforms
            : draw.has_interp_transforms ? draw.interp_world : nullptr;
        if (!srcWorld) return false;
        RtgiJob job;
        MeshInputs &in = job.inputs;
        std::memset(&in, 0, sizeof in);
        in.vertexAddress = draw.interp_source.vertex_address;
        in.vertexSet = draw.interp_source.vertex_set;
        in.indexAddress = draw.interp_source.index_address;
        in.vertexCount = draw.vertex_count;
        in.stride = draw.vertex_stride;
        in.indexCount = draw.index_count;
        in.triangles = std::min(draw.triangle_count,
            recomp_d3d_draw_triangle_count(draw.primitive_type, draw.index_count));
        in.primitive = draw.primitive_type;
        in.cull = uint32_t(draw.cull_mode);
        in.weights = draw.blend_weight_count;
        in.normalOffset = layout.normal_offset != RECOMP_D3D_FVF_ABSENT &&
            uint64_t(layout.normal_offset) + 12 <= draw.vertex_stride ? layout.normal_offset : RECOMP_D3D_FVF_ABSENT;
        in.texcoordOffset = layout.texcoord_offset;
        in.diffuseOffset = layout.diffuse_offset;
        in.alphaTest = alphaTest;
        in.colorMaterial = colorMaterial;
        in.uvScale = scale;
        std::memcpy(in.world, srcWorld, (in.weights + 1) * sizeof in.world[0]);
        if (colorMaterial) {
            const auto &light = draw.directional;
            in.black = draw.zero_diffuse_rgb;
            in.factor = draw.modulate_texture_factor ? draw.texture_factor : UINT32_MAX;
            in.lit = light.enabled;
            if (light.enabled) {
                in.normalize = light.normalize;
                in.lights = light.count;
                std::memcpy(in.normalMatrix, light.normal_transforms[0], sizeof in.normalMatrix);
                std::memcpy(in.ambient, light.ambient_emissive, sizeof in.ambient);
                std::memcpy(in.diffuse, light.material_diffuse, sizeof in.diffuse);
                std::memcpy(in.directions, light.directions, light.count * sizeof in.directions[0]);
                std::memcpy(in.colors, light.colors, light.count * sizeof in.colors[0]);
            }
        }
        RtgiMaterial &value = job.material;
        const auto address = [](uint32_t mode) { return mode == 2 ? 1u : mode == 3 || mode == 5 ? 2u : 0u; };
        const UINT u = draw.has_alpha_mask ? 2 : address(draw.address_u);
        const UINT v = draw.has_alpha_mask ? 2 : address(draw.address_v);
        value.test = (u << 11) | (v << 13);
        if (r->reflections) value.reflect = draw.reflectance;
        if (alphaTest) {
            // ponytail: vertex diffuse alpha is 1; upload it if vertex-faded cutouts need tracing.
            // The separate mask path bypasses material and texture-factor alpha in ps_main.
            if (!draw.has_alpha_mask) {
                // Only these modes read material_alpha; the adapter leaves it 0 for the others.
                const auto mode = draw.material_alpha_mode;
                value.alpha = mode == RECOMP_D3D_MATERIAL_ALPHA_MODULATE_TEXTURE ||
                    mode == RECOMP_D3D_MATERIAL_ALPHA_SELECT_DIFFUSE ? draw.material_alpha : 1.0f;
                // The other modes replace the alpha stage 0 selected.
                const bool stageAlpha = draw.directional.stage_mode && (mode == RECOMP_D3D_MATERIAL_ALPHA_NONE ||
                    mode == RECOMP_D3D_MATERIAL_ALPHA_MODULATE_TEXTURE);
                if (stageAlpha && draw.directional.enabled && draw.directional.stage[3] == 1.0f)
                    value.alpha *= draw.directional.material_diffuse[3];
                if (draw.use_texture_factor || draw.modulate_texture_factor || draw.modulate_texture_factor_alpha ||
                    (stageAlpha && draw.directional.stage[3] > 1.5f))
                    value.factor = ((draw.texture_factor >> 24) & 255) / 255.0f;
                if (mode == RECOMP_D3D_MATERIAL_ALPHA_SELECT_DIFFUSE ||
                    mode == RECOMP_D3D_MATERIAL_ALPHA_SELECT_VERTEX_DIFFUSE ||
                    (stageAlpha && draw.directional.stage[2] <= 0.5f)) value.test |= 1u << 15;
                if (draw.use_texture_factor) value.test |= 1u << 16;
                if (alphaKill) value.test |= 1u << 17;
            }
            if (draw.depth.alpha_test_enable)
                value.test |= UINT(draw.depth.alpha_func) | (draw.depth.alpha_ref << 3);
            else
                value.test |= UINT(RECOMP_D3D_COMPARE_ALWAYS);
            if (std::isfinite(value.alpha) && std::isfinite(value.factor))
                job.alphaTexture = draw.has_alpha_mask ? alphaMask : texture;
        }
        // Border and mirror-once need different sampling; leave them unsupported for color.
        if (colorMaterial && draw.address_u <= 3 && draw.address_v <= 3) job.colorTexture = texture;
        job.fighter = draw.fighter == RECOMP_D3D_FIGHTER_DRAW;
        job.vertices = static_cast<const unsigned char *>(draw.vertex_bytes);
        job.indices = static_cast<const unsigned char *>(draw.index_bytes);
        if (!stable) {
            const size_t vertexBytes = size_t(in.vertexCount) * in.stride, indexBytes = size_t(in.indexCount) * 2;
            job.copy.resize(vertexBytes + indexBytes);
            std::memcpy(job.copy.data(), job.vertices, vertexBytes);
            std::memcpy(job.copy.data() + vertexBytes, job.indices, indexBytes);
            job.vertices = job.copy.data();
            job.indices = job.vertices + vertexBytes;
        }
        chooseCamera(*r, draw);
        r->helper.add(std::move(job));
        return true;
    } catch (const std::exception &error) { fail(*r, error.what()); }
    return false;
}
