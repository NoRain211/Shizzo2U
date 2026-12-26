// SPDX-License-Identifier: GPL-3.0-or-later
#include "d3d_smooth_normals.h"

#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

int main()
{
    struct Vertex { float position[3], normal[3], uv[2]; };
    Vertex v[] = {
        {{0, 0, 0}, {0, 0, 1}, {0, 0}},
        {{1, 0, 0}, {0, 0, 1}, {1, 0}},
        {{0, 1, 0}, {0, 0, 1}, {0, 1}},
        {{-1, 0, 1}, {0, 0, 1}, {0, 0}},
        {{0, -2, 1}, {0, 0, 1}, {0, 1}},
        {{-0.000002f, 0, 0}, {0.70710678f, 0, 0.70710678f}, {1, 1}}
    };
    const uint16_t indices[] = {0, 1, 2, 0, 2, 3, 5, 3, 4, 5, 4, 1};
    RecompD3dVertexLayout layout{};
    layout.normal_offset = 12u;
    auto smooth = [&] {
        return recomp_d3d_smooth_normals(v, 6u, sizeof(Vertex), layout, indices, 12u, 5u);
    };
    auto normal = [](const std::vector<uint8_t> &bytes, unsigned i, unsigned axis) {
        float value = 0.0f;
        std::memcpy(&value, bytes.data() + i * sizeof(Vertex) + 12u + axis * 4u, 4u);
        return value;
    };

    const auto result = smooth();
    if (result.size() != sizeof v) return 1;
    for (unsigned i : {0u, 5u}) {
        if (std::fabs(normal(result, i, 0u) - 3.0f / 7.0f) > 1e-5f ||
            std::fabs(normal(result, i, 2u) - 6.0f / 7.0f) > 1e-5f) return 2;
    }
    for (unsigned i = 0u; i < 6u; ++i) {
        if (std::memcmp(result.data() + i * sizeof(Vertex), v[i].position, 12u) != 0 ||
            std::memcmp(result.data() + i * sizeof(Vertex) + 24u, v[i].uv, 8u) != 0) return 3;
    }
    if (v[0].normal[0] != 0.0f || v[0].normal[2] != 1.0f) return 4;

    uint16_t based[12];
    for (unsigned i = 0u; i < 12u; ++i) based[i] = static_cast<uint16_t>(indices[i] + 37u);
    const auto slice = recomp_d3d_smooth_normals(v, 6u, sizeof(Vertex), layout, based, 12u, 5u, 37u);
    if (slice != result) return 12;

    /* Cache lookup hit/miss and mutation invalidation. */
    RecompSmoothNormalsCache cache;
    RecompD3dPresenterDrawCommand draw{};
    draw.directional.enabled = true;
    draw.primitive_type = 5u;
    draw.fvf = 0x112u;
    draw.vertex_bytes = v;
    draw.vertex_count = 6u;
    draw.vertex_stride = sizeof(Vertex);
    draw.index_bytes = indices;
    draw.index_count = 12u;
    const auto first_lookup = cache.lookup(draw, layout, true);
    if (!first_lookup.smoothed || cache.misses() != 1u || cache.hits() != 0u) return 13;
    const auto second_lookup = cache.lookup(draw, layout, true);
    if (!second_lookup.smoothed || cache.hits() != 1u || second_lookup.bytes != first_lookup.bytes) return 14;
    const auto off_lookup = cache.lookup(draw, layout, false);
    if (off_lookup.smoothed || off_lookup.bytes != v) return 15;

    /* Draws left with alike shapes by compaction (vertex_set) take separate slots, so more than
       a slot's eight of them from one buffer stay cached instead of evicting each other. */
    {
        RecompSmoothNormalsCache parts_cache;
        std::vector<std::array<Vertex, 6>> parts(12u);
        for (uint32_t pass = 0u; pass < 6u; ++pass) {
            for (uint32_t i = 0u; i < 12u; ++i) {
                std::memcpy(parts[i].data(), v, sizeof v);
                for (Vertex &vertex : parts[i]) vertex.position[0] += static_cast<float>(i);
                RecompD3dPresenterDrawCommand part = draw;
                part.vertex_bytes = parts[i].data();
                part.interp_source.vertex_set = i + 1u;
                if (!parts_cache.lookup(part, layout, true).smoothed) return 18;
            }
        }
        if (parts_cache.misses() != 12u) return 19;
    }

    /* Dynamic CPU-deformed meshes that mutate every frame bypass welding after 4 consecutive misses. */
    Vertex dyn[6];
    std::memcpy(dyn, v, sizeof dyn);
    RecompD3dPresenterDrawCommand dyn_draw = draw;
    dyn_draw.vertex_bytes = dyn;
    dyn_draw.interp_source.vertex_address = 0x123400u;
    const uint64_t misses_before = cache.misses();
    for (int step = 0; step < 6; ++step) {
        dyn[0].position[0] = 0.01f * static_cast<float>(step + 1);
        const auto res = cache.lookup(dyn_draw, layout, true);
        if (step < 4 && !res.smoothed) return 16;
        if (step >= 4 && (res.smoothed || res.bytes != dyn)) return 17;
    }
    if (cache.misses() != misses_before + 4u) return 18;

    v[5].normal[0] = 1.0f;
    v[5].normal[2] = 0.0f;
    const auto hard = smooth();
    if (std::fabs(normal(hard, 0u, 0u) - 1.0f / std::sqrt(5.0f)) > 1e-5f ||
        std::fabs(normal(hard, 5u, 0u) - 2.0f / std::sqrt(24.0f)) > 1e-5f) return 5;

    v[1].position[2] = 1.0f;
    const auto moved = smooth();
    if (std::fabs(normal(moved, 0u, 0u)) > 1e-5f) return 6;

    const uint16_t bad[] = {0, 1, 6};
    if (!recomp_d3d_smooth_normals(v, 6u, sizeof(Vertex), layout, bad, 3u, 5u).empty()) return 7;
    const uint16_t degenerate[] = {0, 0, 0};
    const auto unchanged = recomp_d3d_smooth_normals(v, 6u, sizeof(Vertex), layout, degenerate, 3u, 5u);
    if (unchanged.size() != sizeof v || std::memcmp(unchanged.data(), v, sizeof v) != 0) return 8;

    // A mesh collapsed to one point keeps its normals. Smoothing it would visit every vertex once per vertex.
    {
        const std::vector<Vertex> point(65535u, Vertex{{1, 2, 3}, {0, 0, 1}, {}});
        std::vector<uint16_t> each(65535u);
        for (size_t i = 0u; i < each.size(); ++i) each[i] = static_cast<uint16_t>(i);
        const auto start = std::chrono::steady_clock::now();
        const auto kept = recomp_d3d_smooth_normals(point.data(), 65535u, sizeof(Vertex), layout, each.data(), 65535u, 5u);
        if (kept.size() != 65535u * sizeof(Vertex) || std::memcmp(kept.data(), point.data(), kept.size()) != 0 ||
            std::chrono::steady_clock::now() - start > std::chrono::seconds(2)) return 20;
    }

    const Vertex quad[] = {
        {{0, 0, 0}, {0, 0, 1}, {}}, {{1, 0, 0}, {0, 0, 1}, {}},
        {{0, 1, 0}, {0, 0, 1}, {}}, {{1, 1, 0}, {0, 0, 1}, {}}
    };
    for (uint32_t primitive : {6u, 7u}) {
        const uint16_t strip[] = {0, 1, 2, 3}, fan[] = {0, 1, 3, 2};
        const auto flat = recomp_d3d_smooth_normals(quad, 4u, sizeof(Vertex), layout,
            primitive == 6u ? strip : fan, 4u, primitive);
        if (flat.size() != sizeof quad || std::memcmp(flat.data(), quad, sizeof quad) != 0) return 9;
    }

    struct Skinned { float position[3], weight, normal[3]; };
    Skinned skinned[6];
    for (unsigned i = 0u; i < 6u; ++i) {
        std::memcpy(skinned[i].position, v[i].position, 12u);
        skinned[i].weight = i == 5u ? 1.0f : 0.0f;
        skinned[i].normal[0] = 0.0f;
        skinned[i].normal[1] = 0.0f;
        skinned[i].normal[2] = 1.0f;
    }
    layout.normal_offset = 16u;
    layout.blend_weight_count = 1u;
    const auto separate = recomp_d3d_smooth_normals(skinned, 6u, sizeof(Skinned), layout, indices, 12u, 5u);
    Skinned first;
    std::memcpy(&first, separate.data(), sizeof first);
    if (first.weight != 0.0f || first.normal[0] != 0.0f || first.normal[2] != 1.0f) return 10;

    layout.normal_offset = 12u;
    layout.blend_weight_count = 0u;
    const auto patch = recomp_d3d_smooth_normals(v, 6u, sizeof(Vertex), layout, indices, 6u, 5u);
    if (std::memcmp(patch.data(), v, sizeof v) != 0) return 11;

    std::puts("PASS smooth normals: weighted seam, hard edge, animation, cache, invalid and degenerate triangles");
    return 0;
}
