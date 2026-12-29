// SPDX-License-Identifier: GPL-3.0-or-later
#include "d3d_smooth_normals.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {

struct Vec3 {
    float x, y, z;
    Vec3 operator+(Vec3 b) const { return {x + b.x, y + b.y, z + b.z}; }
    Vec3 operator-(Vec3 b) const { return {x - b.x, y - b.y, z - b.z}; }
    Vec3 operator*(float s) const { return {x * s, y * s, z * s}; }
};

float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

Vec3 cross(Vec3 a, Vec3 b)
{
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

Vec3 unit(Vec3 v)
{
    const float n = dot(v, v);
    return n > 1e-20f && std::isfinite(n) ? v * (1.0f / std::sqrt(n)) : Vec3{};
}

constexpr float kWeldTolerance = 1e-4f;

struct Cell {
    int x, y, z;
    uint32_t weights;
    bool operator==(const Cell &b) const { return x == b.x && y == b.y && z == b.z && weights == b.weights; }
};

struct CellHash {
    size_t operator()(Cell c) const
    {
        return static_cast<uint32_t>(c.x) * 73856093u ^
            static_cast<uint32_t>(c.y) * 19349663u ^
            static_cast<uint32_t>(c.z) * 83492791u ^
            c.weights * 0x9e3779b1u;
    }
};

struct CellSlot {
    Cell cell;
    uint32_t head;
};

} // namespace

std::vector<uint8_t> recomp_d3d_smooth_normals(
    const void *vertices, uint32_t count, uint32_t stride,
    const RecompD3dVertexLayout &layout,
    const uint16_t *indices, uint32_t index_count, uint32_t primitive, uint32_t first_vertex)
{
    if (!vertices || !indices || !count || count > 65536u || stride < 12u ||
        layout.pretransformed || layout.position_offset > stride - 12u ||
        layout.normal_offset == RECOMP_D3D_FVF_ABSENT || layout.normal_offset > stride - 12u ||
        layout.blend_weight_count > 3u ||
        (layout.blend_weight_count && stride < 12u + 4u * layout.blend_weight_count) ||
        index_count < 3u || primitive < 5u || primitive > 7u ||
        (primitive == 5u && (index_count % 3u) != 0u)) {
        return {};
    }

    const auto *bytes = static_cast<const uint8_t *>(vertices);
    std::vector<Vec3> positions(count), normals(count), sums(count);
    std::vector<bool> used(count);
    for (uint32_t i = 0u; i < index_count; ++i) {
        if (indices[i] < first_vertex || indices[i] - first_vertex >= count) return {};
        used[indices[i] - first_vertex] = true;
    }

    std::vector<uint32_t> welded(count), next(count, UINT32_MAX), heads(count, UINT32_MAX), sizes(count);
    const auto same_position = [&](uint32_t i, uint32_t j) {
        const Vec3 delta = positions[i] - positions[j];
        return dot(delta, delta) <= kWeldTolerance * kWeldTolerance &&
            (!layout.blend_weight_count || std::memcmp(
                bytes + static_cast<size_t>(i) * stride + 12u,
                bytes + static_cast<size_t>(j) * stride + 12u,
                4u * layout.blend_weight_count) == 0);
    };

    unsigned bits = 4u;
    while ((size_t(1) << bits) < 2u * static_cast<size_t>(count)) ++bits;
    const size_t capacity = size_t(1) << bits;
    std::vector<CellSlot> grid(capacity, CellSlot{{0, 0, 0, 0u}, UINT32_MAX});
    std::vector<uint32_t> same_cell(count, UINT32_MAX);
    const auto slot = [&](Cell c) -> CellSlot & {
        size_t i = static_cast<size_t>(
            (static_cast<uint64_t>(CellHash{}(c)) * 0x9E3779B97F4A7C15ull) >> (64u - bits));
        while (grid[i].head != UINT32_MAX && !(grid[i].cell == c)) i = (i + 1u) & (capacity - 1u);
        return grid[i];
    };
    const auto weight_hash = [&](uint32_t i) {
        uint32_t h = 0u;
        if (layout.blend_weight_count) {
            h = 2166136261u;
            const uint8_t *w = bytes + static_cast<size_t>(i) * stride + 12u;
            for (uint32_t k = 0u; k < 4u * layout.blend_weight_count; ++k) h = (h ^ w[k]) * 16777619u;
        }
        return h;
    };

    for (uint32_t i = 0u; i < count; ++i) {
        if (!used[i]) continue;
        std::memcpy(&positions[i], bytes + static_cast<size_t>(i) * stride + layout.position_offset, 12u);
        std::memcpy(&normals[i], bytes + static_cast<size_t>(i) * stride + layout.normal_offset, 12u);
        const Vec3 p = positions[i];
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) ||
            std::fabs(p.x) > 100000.0f || std::fabs(p.y) > 100000.0f || std::fabs(p.z) > 100000.0f) {
            return {};
        }
        normals[i] = unit(normals[i]);
        const uint32_t weights = weight_hash(i);
        const auto cell = [weights](Vec3 v) {
            constexpr double width = 2.0 * static_cast<double>(kWeldTolerance);
            const auto floor_int = [](double d) {
                const int t = static_cast<int>(d);
                return t - (static_cast<double>(t) > d ? 1 : 0);
            };
            return Cell{floor_int(v.x / width), floor_int(v.y / width), floor_int(v.z / width), weights};
        };
        const Vec3 tolerance{kWeldTolerance, kWeldTolerance, kWeldTolerance};
        const Cell low = cell(p - tolerance), high = cell(p + tolerance);
        welded[i] = i;
        for (int x = low.x; x <= high.x; ++x) {
            for (int y = low.y; y <= high.y; ++y) {
                for (int z = low.z; z <= high.z; ++z) {
                    uint32_t checked = 0u;
                    for (uint32_t j = slot({x, y, z, weights}).head; j != UINT32_MAX && checked < 256u; j = same_cell[j], ++checked) {
                        if (same_position(i, j) && j < welded[i]) welded[i] = j;
                    }
                }
            }
        }
        if (welded[i] == i) {
            const Cell own = cell(p);
            CellSlot &home = slot(own);
            home.cell = own;
            same_cell[i] = home.head;
            home.head = i;
        }
        next[i] = heads[welded[i]];
        heads[welded[i]] = i;
        ++sizes[welded[i]];
    }

    std::vector<uint32_t> edges;
    edges.reserve(primitive == 5u ? index_count : 3u * static_cast<size_t>(index_count - 2u));
    const auto edge = [&](uint32_t a, uint32_t b) {
        a = welded[a];
        b = welded[b];
        edges.push_back(a < b ? (a << 16u) | b : (b << 16u) | a);
    };
    const uint32_t triangles = primitive == 5u ? index_count / 3u : index_count - 2u;
    for (uint32_t t = 0u; t < triangles; ++t) {
        const uint32_t a = indices[primitive == 5u ? t * 3u : primitive == 7u ? 0u : t] - first_vertex;
        const uint32_t b = indices[primitive == 5u ? t * 3u + 1u : t + 1u] - first_vertex;
        const uint32_t c = indices[primitive == 5u ? t * 3u + 2u : t + 2u] - first_vertex;
        Vec3 face = cross(positions[b] - positions[a], positions[c] - positions[a]);
        if (primitive == 6u && (t & 1u) != 0u) face = face * -1.0f;
        if (dot(face, normals[a] + normals[b] + normals[c]) < 0.0f) face = face * -1.0f;
        const float area_squared = dot(face, face);
        if (!std::isfinite(area_squared) || area_squared <= 1e-20f) continue;
        edge(a, b);
        edge(b, c);
        edge(c, a);
        sums[a] = sums[a] + face;
        sums[b] = sums[b] + face;
        sums[c] = sums[c] + face;
    }

    std::vector<bool> boundary(count);
    std::vector<uint32_t> sorted(edges.size()), offsets(static_cast<size_t>(count) + 1u);
    for (const unsigned shift : {0u, 16u}) {
        std::fill(offsets.begin(), offsets.end(), 0u);
        for (const uint32_t e : edges) ++offsets[((e >> shift) & 65535u) + 1u];
        for (uint32_t v = 0u; v < count; ++v) offsets[v + 1u] += offsets[v];
        for (const uint32_t e : edges) sorted[offsets[(e >> shift) & 65535u]++] = e;
        edges.swap(sorted);
    }
    for (size_t begin = 0u, end; begin < edges.size(); begin = end) {
        for (end = begin + 1u; end < edges.size() && edges[end] == edges[begin]; ++end) {}
        if (end - begin != 2u) {
            boundary[edges[begin] >> 16u] = true;
            boundary[edges[begin] & 65535u] = true;
        }
    }

    std::vector<uint8_t> result(bytes, bytes + static_cast<size_t>(count) * stride);
    for (uint32_t i = 0u; i < count; ++i) {
        // Every vertex visits its whole group, so a mesh collapsed to a point would stall the frame.
        if (!used[i] || boundary[welded[i]] || sizes[welded[i]] > 256u || dot(normals[i], normals[i]) == 0.0f) continue;
        Vec3 sum{};
        for (uint32_t j = heads[welded[i]]; j != UINT32_MAX; j = next[j]) {
            if (same_position(i, j) && dot(normals[i], normals[j]) >= 0.5f) sum = sum + sums[j];
        }
        const Vec3 normal = unit(sum);
        if (dot(normal, normal) > 0.0f) {
            std::memcpy(result.data() + static_cast<size_t>(i) * stride + layout.normal_offset, &normal, 12u);
        }
    }
    return result;
}

void RecompSmoothNormalsCache::evict(std::list<Entry>::iterator entry)
{
    for (auto [it, end] = slots_.equal_range(entry->slot); it != end; ++it) {
        if (it->second == entry) {
            slots_.erase(it);
            break;
        }
    }
    bytes_ -= entry->cost();
    entries_.erase(entry);
}

RecompSmoothNormalsResult RecompSmoothNormalsCache::lookup(
    const RecompD3dPresenterDrawCommand &draw,
    const RecompD3dVertexLayout &layout,
    bool enabled)
{
    RecompSmoothNormalsResult fallback{draw.vertex_bytes, 0u, UINT32_MAX, false};
    if (!enabled || !draw.directional.enabled || draw.program_count != 0u ||
        layout.pretransformed || layout.normal_offset == RECOMP_D3D_FVF_ABSENT ||
        draw.primitive_type < 5u || draw.primitive_type > 7u ||
        draw.vertex_bytes == nullptr || draw.index_bytes == nullptr ||
        draw.vertex_count == 0u || draw.index_count < 3u) {
        return fallback;
    }

    const auto *bytes = static_cast<const uint8_t *>(draw.vertex_bytes);
    const auto *indices = static_cast<const uint16_t *>(draw.index_bytes);
    const size_t index_size = static_cast<size_t>(draw.index_count) * sizeof(uint16_t);
    const uint32_t shape[] = {
        draw.interp_source.vertex_address, draw.interp_source.vertex_set,
        draw.interp_source.index_address,
        draw.vertex_count, draw.index_count,
        draw.fvf, draw.vertex_stride, draw.primitive_type
    };
    uint64_t slot = 0xcbf29ce484222325ull;
    for (const uint32_t value : shape) slot = (slot ^ value) * 0x100000001b3ull;

    constexpr size_t kSlotEntries = 8u;
    size_t candidates = 0u;
    auto found = entries_.end(), oldest = found;
    for (auto [it, end] = slots_.equal_range(slot); it != end; ++it, ++candidates) {
        const Entry &entry = *it->second;
        if (entry.address == draw.interp_source.vertex_address &&
            entry.vertex_set == draw.interp_source.vertex_set &&
            entry.vertex_count == draw.vertex_count &&
            entry.fvf == draw.fvf && entry.stride == draw.vertex_stride &&
            entry.primitive == draw.primitive_type &&
            entry.indices.size() == draw.index_count &&
            std::memcmp(entry.indices.data(), indices, index_size) == 0 &&
            std::memcmp(entry.source.data(),
                bytes + static_cast<size_t>(entry.first) * draw.vertex_stride,
                entry.source.size()) == 0) {
            found = it->second;
            break;
        }
        if (oldest == entries_.end() || entry.used < oldest->used) oldest = it->second;
    }

    if (found != entries_.end()) {
        ++hits_;
        thrash_.erase(slot);
        found->used = ++clock_;
        entries_.splice(entries_.end(), entries_, found);
    } else {
        /* Dynamic CPU-deformed cloth/hair or interpolated vertices change bytes every frame;
           stop re-welding a slot after 4 consecutive misses so it keeps the original vertex
           normals and does not stall 120-240 fps sub-frames or evict static fighter meshes. */
        auto thrash_it = thrash_.find(slot);
        if (thrash_it != thrash_.end() && thrash_it->second >= 4u) return fallback;
        if (thrash_.size() >= 2048u) thrash_.clear();
        uint8_t &misses = thrash_[slot];
        if (misses < 4u) ++misses;

        uint32_t first = UINT32_MAX, last = 0u;
        for (uint32_t i = 0u; i < draw.index_count; ++i) {
            first = std::min(first, static_cast<uint32_t>(indices[i]));
            last = std::max(last, static_cast<uint32_t>(indices[i]));
        }
        if (last >= draw.vertex_count) return fallback;
        ++misses_;
        const uint32_t count = last - first + 1u;
        const auto *source = bytes + static_cast<size_t>(first) * draw.vertex_stride;
        const size_t size = static_cast<size_t>(count) * draw.vertex_stride;
        auto vertices = recomp_d3d_smooth_normals(
            source, count, draw.vertex_stride, layout, indices, draw.index_count, draw.primitive_type, first);
        constexpr size_t kBudget = 32u * 1024u * 1024u;
        const size_t cost = size * 2u + index_size;
        if (!vertices.empty() && cost <= kBudget) {
            if (candidates >= kSlotEntries && oldest != entries_.end()) evict(oldest);
            while (!entries_.empty() && (bytes_ + cost > kBudget || entries_.size() >= 1024u)) {
                evict(entries_.begin());
            }
            entries_.push_back({
                slot, ++clock_, draw.interp_source.vertex_address, draw.interp_source.vertex_set,
                draw.vertex_count, first,
                draw.fvf, draw.vertex_stride, draw.primitive_type,
                {source, source + size}, std::move(vertices),
                {indices, indices + draw.index_count}
            });
            found = std::prev(entries_.end());
            slots_.emplace(slot, found);
            bytes_ += cost;
        }
    }

    if (found == entries_.end()) return fallback;
    return {
        found->vertices.data(),
        static_cast<uint32_t>(found->first * draw.vertex_stride),
        static_cast<uint32_t>(found->vertices.size()),
        true
    };
}
