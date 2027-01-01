// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef DOA2U_RECOMP_D3D_SMOOTH_NORMALS_H
#define DOA2U_RECOMP_D3D_SMOOTH_NORMALS_H

#include "d3d_draw_model.h"
#include "d3d_presenter.h"

#include <cstddef>
#include <cstdint>
#include <list>
#include <unordered_map>
#include <vector>

/* Rebuilds area-weighted smooth vertex normals across welded positions (matching
   skin weights and honoring hard-edge creases and open patch boundaries).
   Ported from doaxbv-re so lit characters and props shade smoothly under
   Realistic lighting (or RECOMP_D3D_SMOOTH_NORMALS=1) without touching guest RAM. */
std::vector<uint8_t> recomp_d3d_smooth_normals(
    const void *vertices, uint32_t count, uint32_t stride,
    const RecompD3dVertexLayout &layout,
    const uint16_t *indices, uint32_t index_count, uint32_t primitive,
    uint32_t first_vertex = 0u);

/* Bounded LRU cache shared by the SDL_GPU and Direct3D 11 presenters. Returns a
   pointer to smoothed vertex bytes (or the original draw.vertex_bytes when
   disabled/unsupported) together with the byte range [skip, skip + size) that
   holds the rebuilt slice. */
struct RecompSmoothNormalsResult {
    const void *bytes = nullptr;
    uint32_t skip = 0u;
    uint32_t size = UINT32_MAX;
    bool smoothed = false;
};

class RecompSmoothNormalsCache {
public:
    RecompSmoothNormalsResult lookup(
        const RecompD3dPresenterDrawCommand &draw,
        const RecompD3dVertexLayout &layout,
        bool enabled);

    uint64_t hits() const { return hits_; }
    uint64_t misses() const { return misses_; }

private:
    struct Entry {
        uint64_t slot = 0u;
        uint64_t used = 0u;
        uint32_t address = 0u;
        uint32_t vertex_set = 0u;
        uint32_t vertex_count = 0u;
        uint32_t first = 0u;
        uint32_t fvf = 0u;
        uint32_t stride = 0u;
        uint32_t primitive = 0u;
        std::vector<uint8_t> source;
        std::vector<uint8_t> vertices;
        std::vector<uint16_t> indices;

        size_t cost() const
        {
            return source.size() + vertices.size() + indices.size() * sizeof(uint16_t);
        }
    };

    void evict(std::list<Entry>::iterator entry);

    std::list<Entry> entries_;
    std::unordered_multimap<uint64_t, std::list<Entry>::iterator> slots_;
    std::unordered_map<uint64_t, uint8_t> thrash_;
    size_t bytes_ = 0u;
    uint64_t clock_ = 0u;
    uint64_t hits_ = 0u;
    uint64_t misses_ = 0u;
};

#endif
