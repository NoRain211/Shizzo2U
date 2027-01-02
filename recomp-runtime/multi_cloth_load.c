/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "multi_cloth_internal.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static uint16_t rd_u16(const uint8_t *p)
{
    return (uint16_t)p[0] | (uint16_t)((uint16_t)p[1] << 8);
}

static uint32_t rd_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static float rd_f32(const uint8_t *p)
{
    const uint32_t bits = rd_u32(p);
    float value = 0.0f;
    memcpy(&value, &bits, sizeof value);
    return value;
}

static void free_layer(McLayer *layer)
{
    free(layer->nodes);
    free(layer->pins);
    free(layer->edges);
    free(layer->thread_links);
    free(layer->tris);
    free(layer->writes);
    free(layer->colliders);
    free(layer->cohesions);
    free(layer->free_nodes);
    free(layer->pos);
    free(layer->prev);
    free(layer->norm);
    free(layer->root_stiff);
    memset(layer, 0, sizeof *layer);
}

void mc_free(McSlot *slot)
{
    for (uint32_t i = 0u; i < slot->layer_count; ++i) free_layer(&slot->layers[i]);
    free(slot->layer_links);
    slot->layer_links = NULL;
    slot->layer_link_count = 0u;
    slot->layer_count = 0u;
}

static uint16_t uf_find(uint16_t *comp, uint16_t x)
{
    while (comp[x] != x) {
        comp[x] = comp[comp[x]];
        x = comp[x];
    }
    return x;
}

typedef struct DistAdj {
    uint16_t to;
    float w;
} DistAdj;

static void heap_sift_up(uint16_t *heap, uint16_t *hpos, const float *dist, uint32_t idx)
{
    const uint16_t node = heap[idx];
    const float d = dist[node];
    while (idx > 0u) {
        const uint32_t parent = (idx - 1u) >> 1;
        if (dist[heap[parent]] <= d) break;
        heap[idx] = heap[parent];
        hpos[heap[idx]] = (uint16_t)idx;
        idx = parent;
    }
    heap[idx] = node;
    hpos[node] = (uint16_t)idx;
}

static uint16_t heap_pop(uint16_t *heap, uint16_t *hpos, const float *dist, uint32_t *size_io)
{
    const uint16_t top = heap[0];
    hpos[top] = 0xffffu;
    const uint32_t n = --(*size_io);
    if (n == 0u) return top;
    const uint16_t last = heap[n];
    const float ld = dist[last];
    uint32_t idx = 0u;
    for (;;) {
        uint32_t left = idx * 2u + 1u;
        if (left >= n) break;
        uint32_t right = left + 1u;
        uint32_t best = (right < n && dist[heap[right]] < dist[heap[left]]) ? right : left;
        if (dist[heap[best]] >= ld) break;
        heap[idx] = heap[best];
        hpos[heap[idx]] = (uint16_t)idx;
        idx = best;
    }
    heap[idx] = last;
    hpos[last] = (uint16_t)idx;
    return top;
}

/* Order-independent geodesic distance in meters from pinned roots via Dijkstra,
   stopping beyond 0.45 m (the largest distance consumed by guidance or cohesion). */
static bool compute_root_distances(McLayer *l, float *root_dist)
{
    const uint32_t n = l->node_count;
    uint32_t head[MC_MAX_NODES_PER_LAYER + 1u];
    memset(head, 0, (size_t)(n + 1u) * sizeof(uint32_t));
    for (uint32_t t = 0u; t < l->thread_link_count; ++t) ++head[l->thread_links[t].parent + 1u];
    for (uint32_t e = 0u; e < l->edge_count; ++e) {
        if (l->edges[e].kind != 1u) continue;
        ++head[l->edges[e].a + 1u];
        ++head[l->edges[e].b + 1u];
    }
    for (uint32_t i = 1u; i <= n; ++i) head[i] += head[i - 1u];

    const uint32_t total_adj = head[n];
    DistAdj *adj = total_adj > 0u ? (DistAdj *)malloc((size_t)total_adj * sizeof *adj) : NULL;
    if (total_adj > 0u && adj == NULL) return false;

    uint32_t cursor[MC_MAX_NODES_PER_LAYER];
    memcpy(cursor, head, (size_t)n * sizeof(uint32_t));
    for (uint32_t t = 0u; t < l->thread_link_count; ++t) {
        const uint16_t pa = l->thread_links[t].parent;
        adj[cursor[pa]++] = (DistAdj){ l->thread_links[t].child, l->thread_links[t].rest_len };
    }
    for (uint32_t e = 0u; e < l->edge_count; ++e) {
        if (l->edges[e].kind != 1u) continue;
        const uint16_t a = l->edges[e].a, b = l->edges[e].b;
        const float rl = l->edges[e].rest_len;
        adj[cursor[a]++] = (DistAdj){ b, rl };
        adj[cursor[b]++] = (DistAdj){ a, rl };
    }

    uint16_t heap[MC_MAX_NODES_PER_LAYER];
    uint16_t hpos[MC_MAX_NODES_PER_LAYER];
    uint32_t hsize = 0u;
    for (uint32_t i = 0u; i < n; ++i) {
        if (l->nodes[i].is_free) {
            root_dist[i] = 1e6f;
            hpos[i] = 0xffffu;
        } else {
            root_dist[i] = 0.0f;
            heap[hsize] = (uint16_t)i;
            hpos[i] = (uint16_t)hsize++;
        }
    }

    const float max_need = 0.45f;
    while (hsize > 0u) {
        const uint16_t u = heap_pop(heap, hpos, root_dist, &hsize);
        const float du = root_dist[u];
        if (du >= max_need) break;
        for (uint32_t ai = head[u]; ai < head[u + 1u]; ++ai) {
            const uint16_t v = adj[ai].to;
            const float nd = du + adj[ai].w;
            if (nd < root_dist[v] && nd < max_need) {
                root_dist[v] = nd;
                if (hpos[v] == 0xffffu) {
                    heap[hsize] = v;
                    hpos[v] = (uint16_t)hsize++;
                }
                heap_sift_up(heap, hpos, root_dist, hpos[v]);
            }
        }
    }
    free(adj);

    const float crown_len = (l->target_bone == 1u) ? 0.085f
        : (l->target_bone == 2u) ? 0.220f : 0.030f;
    const float crown_peak = (l->target_bone == 1u) ? 0.20f
        : (l->target_bone == 2u) ? 0.14f : 0.08f;
    for (uint32_t i = 0u; i < n; ++i) {
        if (!l->nodes[i].is_free || root_dist[i] >= crown_len) {
            l->root_stiff[i] = 0.0f;
        } else {
            const float t = 1.0f - root_dist[i] / crown_len;
            l->root_stiff[i] = crown_peak * t * t;
        }
    }
    return true;
}

/* Link adjacent free nodes across disconnected ribbons in bone-1 hair layers
   so multi-strip hair moves as one sheet instead of splitting apart. */
static bool build_strip_cohesion(McLayer *l, const float *root_dist, uint32_t *checks_left)
{
    if (l->target_bone != 1u || l->node_count <= 2u) return true;

    uint16_t comp[MC_MAX_NODES_PER_LAYER];
    for (uint32_t i = 0u; i < l->node_count; ++i) comp[i] = (uint16_t)i;
    for (uint32_t e = 0u; e < l->edge_count; ++e) {
        const uint16_t ra = uf_find(comp, l->edges[e].a);
        const uint16_t rb = uf_find(comp, l->edges[e].b);
        if (ra != rb) comp[ra] = rb;
    }
    uint32_t comp_count = 0u;
    for (uint32_t i = 0u; i < l->node_count; ++i) {
        comp[i] = uf_find(comp, (uint16_t)i);
        if (comp[i] == (uint16_t)i) ++comp_count;
    }
    if (comp_count <= 1u) return true;

    const uint32_t max_coh = l->node_count * 2u;
    l->cohesions = (McCohesion *)calloc(max_coh, sizeof *l->cohesions);
    if (l->cohesions == NULL) return false;

    uint16_t chosen[MC_MAX_NODES_PER_LAYER][2];
    for (uint32_t i = 0u; i < l->node_count; ++i) {
        chosen[i][0] = 0xffffu;
        chosen[i][1] = 0xffffu;
    }

    const float max_d2 = 0.030f * 0.030f;
    const float max_dy = 0.015f;
    for (uint32_t i = 0u; i < l->node_count; ++i) {
        if (!l->nodes[i].is_free) continue;
        const float *ri = l->nodes[i].rest;
        uint16_t best_c[2] = { 0xffffu, 0xffffu };
        uint16_t best_j[2] = { 0xffffu, 0xffffu };
        float best_d2[2] = { max_d2, max_d2 };
        for (uint32_t j = 0u; j < l->node_count; ++j) {
            if (*checks_left == 0u) return false;
            --(*checks_left);
            if (!l->nodes[j].is_free || comp[j] == comp[i]) continue;
            const float *rj = l->nodes[j].rest;
            const float dy = rj[1] - ri[1];
            if (fabsf(dy) > max_dy) continue;
            const float dx = rj[0] - ri[0];
            const float dz = rj[2] - ri[2];
            const float d2 = dx * dx + dy * dy + dz * dz;
            if (d2 >= best_d2[1]) continue;
            const uint16_t cj = comp[j];
            if (cj == best_c[0]) {
                if (d2 >= best_d2[0]) continue;
                best_j[0] = (uint16_t)j;
                best_d2[0] = d2;
            } else {
                best_c[1] = cj;
                best_j[1] = (uint16_t)j;
                best_d2[1] = d2;
                if (best_d2[1] < best_d2[0]) {
                    const uint16_t tc = best_c[0], tj = best_j[0];
                    const float td = best_d2[0];
                    best_c[0] = best_c[1]; best_j[0] = best_j[1]; best_d2[0] = best_d2[1];
                    best_c[1] = tc; best_j[1] = tj; best_d2[1] = td;
                }
            }
        }
        for (unsigned k = 0u; k < 2u; ++k) {
            if (best_j[k] == 0xffffu || l->cohesion_count >= max_coh) continue;
            chosen[i][k] = best_j[k];
            uint16_t a = (uint16_t)i, b = best_j[k];
            if (a > b) {
                if (chosen[b][0] == a || chosen[b][1] == a) continue;
                const uint16_t tmp = a; a = b; b = tmp;
            }
            float u = fmaxf(root_dist[a], root_dist[b]) / 0.45f;
            if (u > 1.0f) u = 1.0f;
            const float pull = 0.38f * (1.0f - 0.55f * u);
            l->cohesions[l->cohesion_count++] = (McCohesion){
                a, b, sqrtf(best_d2[k]), pull, pull * 0.15f
            };
        }
    }
    return true;
}

/* Keep neighboring hair layers together, tapering the pull toward the tips. */
static bool build_hair_layer_links(McSlot *slot, float *const *layer_root_dist, uint32_t room)
{
    uint32_t max_ll = 0u;
    for (uint32_t a = 0u; a < slot->layer_count; ++a) {
        if (slot->layers[a].target_bone != 1u) continue;
        for (uint32_t b = a + 1u; b < slot->layer_count; ++b) {
            if (slot->layers[b].target_bone == 1u) max_ll += slot->layers[a].free_node_count;
        }
    }
    if (max_ll > room) max_ll = room;
    if (max_ll == 0u) return true;

    McLayerLink *links = (McLayerLink *)calloc(max_ll, sizeof *links);
    if (links == NULL) return false;

    uint32_t lcnt = 0u;
    uint32_t checks_left = 4000000u;
    for (uint32_t a = 0u; a < slot->layer_count; ++a) {
        const McLayer *la = &slot->layers[a];
        if (la->target_bone != 1u) continue;
        for (uint32_t b = a + 1u; b < slot->layer_count; ++b) {
            const McLayer *lb = &slot->layers[b];
            if (lb->target_bone != 1u) continue;
            for (uint32_t i = 0u; i < la->free_node_count; ++i) {
                /* These links are optional. Only start a complete nearest-node search
                   if it fits, so a large hair mesh keeps its structural cloth. */
                if (lcnt == max_ll || lb->free_node_count > checks_left) goto finish;
                checks_left -= lb->free_node_count;
                const uint32_t ia = la->free_nodes[i];
                const float *ra = la->nodes[ia].rest;
                uint32_t best_ib = UINT32_MAX;
                float best_d2 = 0.018f * 0.018f;
                for (uint32_t j = 0u; j < lb->free_node_count; ++j) {
                    const uint32_t ib = lb->free_nodes[j];
                    const float *rb = lb->nodes[ib].rest;
                    const float dy = rb[1] - ra[1];
                    if (dy * dy > best_d2) continue;
                    const float dx = rb[0] - ra[0];
                    const float dz = rb[2] - ra[2];
                    const float d2 = dx * dx + dy * dy + dz * dz;
                    if (d2 <= best_d2) {
                        best_d2 = d2;
                        best_ib = ib;
                    }
                }
                if (best_ib == UINT32_MAX) continue;
                const float dist = sqrtf(best_d2);
                const float rd = fmaxf(layer_root_dist[a][ia], layer_root_dist[b][best_ib]);
                links[lcnt++] = (McLayerLink){
                    (uint8_t)a, (uint8_t)b, (uint16_t)ia, (uint16_t)best_ib,
                    dist, 0.32f * (1.0f - 0.65f * fminf(rd / 0.45f, 1.0f))
                };
            }
        }
    }
finish:
    if (lcnt > 0u) {
        McLayerLink *shrunk = (McLayerLink *)realloc(links, (size_t)lcnt * sizeof *links);
        slot->layer_links = shrunk != NULL ? shrunk : links;
        slot->layer_link_count = lcnt;
    } else {
        free(links);
    }
    return true;
}

static bool finite3(const float v[3])
{
    return isfinite(v[0]) && isfinite(v[1]) && isfinite(v[2]);
}

static void init_obb_basis(McCollider *col)
{
    const float *axis = col->p1;
    const bool x_major = fabsf(axis[0]) > fabsf(axis[1]) && fabsf(axis[0]) > fabsf(axis[2]);
    float *primary = x_major ? col->obb_x : col->obb_y;
    primary[0] = axis[0]; primary[1] = axis[1]; primary[2] = axis[2];
    const float len2 = primary[0] * primary[0] + primary[1] * primary[1] + primary[2] * primary[2];
    if (len2 > 1e-12f) {
        const float inv = 1.0f / sqrtf(len2);
        primary[0] *= inv; primary[1] *= inv; primary[2] *= inv;
    } else {
        primary[0] = x_major ? 1.0f : 0.0f;
        primary[1] = x_major ? 0.0f : 1.0f;
        primary[2] = 0.0f;
    }
    float ref[3] = { 0.0f, 0.0f, 1.0f };
    if (fabsf(primary[2]) > 0.99f) {
        ref[0] = x_major ? 0.0f : 1.0f;
        ref[1] = x_major ? 1.0f : 0.0f;
        ref[2] = 0.0f;
    }
    float *sec = x_major ? col->obb_y : col->obb_x;
    const float *a = x_major ? ref : col->obb_y;
    const float *b = x_major ? col->obb_x : ref;
    sec[0] = a[1] * b[2] - a[2] * b[1];
    sec[1] = a[2] * b[0] - a[0] * b[2];
    sec[2] = a[0] * b[1] - a[1] * b[0];
    const float s2 = sec[0] * sec[0] + sec[1] * sec[1] + sec[2] * sec[2];
    if (s2 > 1e-12f) {
        const float inv = 1.0f / sqrtf(s2);
        sec[0] *= inv; sec[1] *= inv; sec[2] *= inv;
    }
    col->obb_z[0] = col->obb_x[1] * col->obb_y[2] - col->obb_x[2] * col->obb_y[1];
    col->obb_z[1] = col->obb_x[2] * col->obb_y[0] - col->obb_x[0] * col->obb_y[2];
    col->obb_z[2] = col->obb_x[0] * col->obb_y[1] - col->obb_x[1] * col->obb_y[0];
}

static bool parse_layer(McLayer *l, const uint8_t *data, size_t size, size_t *pos_io)
{
    size_t pos = *pos_io;
    if (pos + 56u > size) return false;
    l->target_bone = data[pos + 0u];
    /* Bytes [1..3] (substeps, flags) and [52..55] (wind_scale) are kept in the
       MCL0 v1 wire header for format compatibility but unused by the solver. */
    l->node_count = rd_u32(data + pos + 4u);
    l->pin_count = rd_u32(data + pos + 8u);
    l->edge_count = rd_u32(data + pos + 12u);
    l->thread_link_count = rd_u32(data + pos + 16u);
    l->tri_count = rd_u32(data + pos + 20u);
    l->write_count = rd_u32(data + pos + 24u);
    l->collider_count = rd_u32(data + pos + 28u);
    l->gravity = rd_f32(data + pos + 32u);
    l->damping = rd_f32(data + pos + 36u);
    l->stiff_struct = rd_f32(data + pos + 40u);
    l->stiff_shear = rd_f32(data + pos + 44u);
    l->stiff_bend = rd_f32(data + pos + 48u);
    pos += 56u;

    if (!isfinite(l->gravity) || fabsf(l->gravity) > 1.0f ||
        !isfinite(l->damping) || l->damping < 0.0f || l->damping > 1.0f ||
        !isfinite(l->stiff_struct) || l->stiff_struct < 0.0f || l->stiff_struct > 1.0f ||
        !isfinite(l->stiff_shear) || l->stiff_shear < 0.0f || l->stiff_shear > 1.0f ||
        !isfinite(l->stiff_bend) || l->stiff_bend < 0.0f || l->stiff_bend > 1.0f) {
        return false;
    }

    if (l->target_bone >= MC_BONE_COUNT || l->node_count == 0u || l->node_count > MC_MAX_NODES_PER_LAYER ||
        l->pin_count > l->node_count || l->edge_count > MC_MAX_ITEMS_PER_ARRAY ||
        l->thread_link_count > MC_MAX_ITEMS_PER_ARRAY || l->tri_count > MC_MAX_ITEMS_PER_ARRAY ||
        l->write_count > MC_MAX_ITEMS_PER_ARRAY || l->collider_count > MC_MAX_LAYER_COLLIDERS) {
        return false;
    }

    const size_t need =
        (size_t)l->node_count * 16u + (size_t)l->pin_count * 16u +
        (size_t)l->edge_count * 12u + (size_t)l->thread_link_count * 8u +
        (size_t)l->tri_count * 8u + (size_t)l->write_count * 8u +
        (size_t)l->collider_count * 44u;
    if (pos + need > size) return false;

    l->nodes = (McNode *)calloc(l->node_count, sizeof *l->nodes);
    l->pins = l->pin_count ? (McPin *)calloc(l->pin_count, sizeof *l->pins) : NULL;
    l->edges = l->edge_count ? (McEdge *)calloc(l->edge_count, sizeof *l->edges) : NULL;
    l->thread_links = l->thread_link_count ? (McThreadLink *)calloc(l->thread_link_count, sizeof *l->thread_links) : NULL;
    l->tris = l->tri_count ? (McTri *)calloc(l->tri_count, sizeof *l->tris) : NULL;
    l->writes = l->write_count ? (McWrite *)calloc(l->write_count, sizeof *l->writes) : NULL;
    l->colliders = l->collider_count ? (McCollider *)calloc(l->collider_count, sizeof *l->colliders) : NULL;
    l->pos = (float *)calloc((size_t)l->node_count * 3u, sizeof(float));
    l->prev = (float *)calloc((size_t)l->node_count * 3u, sizeof(float));
    l->norm = (float *)calloc((size_t)l->node_count * 3u, sizeof(float));
    /* Trailing node_count * 3 floats store precomputed normalized rest_pref
       vectors (rx/rlen, 0, rz/rlen) without altering multi_cloth_internal.h. */
    l->root_stiff = (float *)calloc((size_t)l->node_count * 4u, sizeof(float));

    if (l->nodes == NULL || l->pos == NULL || l->prev == NULL || l->norm == NULL || l->root_stiff == NULL ||
        (l->pin_count && l->pins == NULL) || (l->edge_count && l->edges == NULL) ||
        (l->thread_link_count && l->thread_links == NULL) || (l->tri_count && l->tris == NULL) ||
        (l->write_count && l->writes == NULL) || (l->collider_count && l->colliders == NULL)) {
        return false;
    }

    float *pref_base = l->root_stiff + (size_t)l->node_count;
    for (uint32_t i = 0u; i < l->node_count; ++i, pos += 16u) {
        l->nodes[i].rest[0] = rd_f32(data + pos + 0u);
        l->nodes[i].rest[1] = rd_f32(data + pos + 4u);
        l->nodes[i].rest[2] = rd_f32(data + pos + 8u);
        l->nodes[i].is_free = rd_u32(data + pos + 12u) != 0u ? 1u : 0u;
        if (!finite3(l->nodes[i].rest)) return false;
        const float rx = l->nodes[i].rest[0];
        const float rz = l->nodes[i].rest[2];
        const float rlen = hypotf(rx, rz);
        if (rlen > 1e-4f) {
            pref_base[i * 3u + 0u] = rx / rlen;
            pref_base[i * 3u + 1u] = 0.0f;
            pref_base[i * 3u + 2u] = rz / rlen;
        }
    }
    for (uint32_t i = 0u; i < l->pin_count; ++i, pos += 16u) {
        l->pins[i].node = rd_u16(data + pos + 0u);
        l->pins[i].bone = rd_u16(data + pos + 2u);
        l->pins[i].local[0] = rd_f32(data + pos + 4u);
        l->pins[i].local[1] = rd_f32(data + pos + 8u);
        l->pins[i].local[2] = rd_f32(data + pos + 12u);
        if (l->pins[i].node >= l->node_count || l->pins[i].bone >= MC_BONE_COUNT || !finite3(l->pins[i].local)) {
            return false;
        }
        l->nodes[l->pins[i].node].is_free = 0u;
    }
    uint32_t free_count = 0u;
    for (uint32_t i = 0u; i < l->node_count; ++i) {
        if (l->nodes[i].is_free) ++free_count;
    }
    if (free_count > 0u) {
        l->free_nodes = (uint16_t *)malloc((size_t)free_count * sizeof(uint16_t));
        if (l->free_nodes == NULL) return false;
        uint32_t fi = 0u;
        for (uint32_t i = 0u; i < l->node_count; ++i) {
            if (l->nodes[i].is_free) l->free_nodes[fi++] = (uint16_t)i;
        }
        l->free_node_count = free_count;
    }
    for (uint32_t i = 0u; i < l->edge_count; ++i, pos += 12u) {
        l->edges[i].a = rd_u16(data + pos + 0u);
        l->edges[i].b = rd_u16(data + pos + 2u);
        l->edges[i].kind = rd_u16(data + pos + 4u);
        l->edges[i].rest_len = rd_f32(data + pos + 8u);
        if (l->edges[i].a >= l->node_count || l->edges[i].b >= l->node_count ||
            !isfinite(l->edges[i].rest_len) || l->edges[i].rest_len < 0.0f) {
            return false;
        }
    }
    for (uint32_t i = 0u; i < l->thread_link_count; ++i, pos += 8u) {
        l->thread_links[i].parent = rd_u16(data + pos + 0u);
        l->thread_links[i].child = rd_u16(data + pos + 2u);
        l->thread_links[i].rest_len = rd_f32(data + pos + 4u);
        if (l->thread_links[i].parent >= l->node_count || l->thread_links[i].child >= l->node_count ||
            !isfinite(l->thread_links[i].rest_len) || l->thread_links[i].rest_len < 0.0f) {
            return false;
        }
    }
    for (uint32_t i = 0u; i < l->tri_count; ++i, pos += 8u) {
        l->tris[i].a = rd_u16(data + pos + 0u);
        l->tris[i].b = rd_u16(data + pos + 2u);
        l->tris[i].c = rd_u16(data + pos + 4u);
        if (l->tris[i].a >= l->node_count || l->tris[i].b >= l->node_count || l->tris[i].c >= l->node_count) return false;
    }
    for (uint32_t i = 0u; i < l->write_count; ++i, pos += 8u) {
        l->writes[i].obj = rd_u16(data + pos + 0u);
        l->writes[i].node = rd_u16(data + pos + 2u);
        l->writes[i].vb_offset = rd_u32(data + pos + 4u);
        const uint32_t vb_off = l->writes[i].vb_offset & 0x7fffffffu;
        if (l->writes[i].obj >= MC_MAX_OBJ_INDEX || l->writes[i].node >= l->node_count ||
            (vb_off & 31u) != 0u || vb_off > RECOMP_XBOX_RAM_SIZE - 24u) {
            return false;
        }
    }
    for (uint32_t i = 0u; i < l->collider_count; ++i, pos += 44u) {
        l->colliders[i].type = data[pos + 0u];
        l->colliders[i].bone = data[pos + 1u];
        for (unsigned k = 0u; k < 3u; ++k) l->colliders[i].p0[k] = rd_f32(data + pos + 4u + k * 4u);
        for (unsigned k = 0u; k < 3u; ++k) l->colliders[i].p1[k] = rd_f32(data + pos + 16u + k * 4u);
        for (unsigned k = 0u; k < 3u; ++k) l->colliders[i].p2[k] = rd_f32(data + pos + 28u + k * 4u);
        l->colliders[i].radius = rd_f32(data + pos + 40u);
        if (l->colliders[i].bone >= MC_BONE_COUNT || !finite3(l->colliders[i].p0) ||
            !finite3(l->colliders[i].p1) || !finite3(l->colliders[i].p2) || !isfinite(l->colliders[i].radius)) {
            return false;
        }
        if ((l->colliders[i].type == MC_COLLIDER_SPHERE || l->colliders[i].type == MC_COLLIDER_CAPSULE) &&
            l->colliders[i].radius < 0.0f) {
            return false;
        }
        if (l->colliders[i].type == MC_COLLIDER_OBB) init_obb_basis(&l->colliders[i]);
    }
    l->initialized = false;
    *pos_io = pos;
    return true;
}

bool mc_load(McSlot *slot, const uint8_t *data, size_t size)
{
    if (data == NULL || size < 16u) return false;
    if (rd_u32(data) != RECOMP_MULTI_CLOTH_MAGIC || rd_u32(data + 4u) != RECOMP_MULTI_CLOTH_VERSION) {
        return false;
    }
    const uint32_t layer_count = rd_u32(data + 8u);
    if (layer_count == 0u || layer_count > RECOMP_MULTI_CLOTH_MAX_LAYERS) return false;

    mc_free(slot);
    float *layer_root_dist[RECOMP_MULTI_CLOTH_MAX_LAYERS] = { NULL };
    size_t pos = 16u;
    bool ok = true;
    uint64_t total_collider_work = 0u;
    uint64_t total_edges = 0u;
    uint32_t cohesion_checks_left = 4000000u;

    for (uint32_t li = 0u; li < layer_count; ++li) {
        McLayer *l = &slot->layers[li];
        slot->layer_count = li + 1u;
        if (!parse_layer(l, data, size, &pos)) { ok = false; break; }
        total_collider_work += (uint64_t)l->free_node_count * l->collider_count;
        total_edges += (uint64_t)l->edge_count + l->thread_link_count;
        if (total_collider_work > MC_MAX_SLOT_COLLIDER_WORK || total_edges > MC_MAX_SLOT_EDGES) {
            ok = false;
            break;
        }
        layer_root_dist[li] = (float *)malloc((size_t)l->node_count * sizeof(float));
        if (layer_root_dist[li] == NULL) { ok = false; break; }
        if (!compute_root_distances(l, layer_root_dist[li])) { ok = false; break; }
        if (!build_strip_cohesion(l, layer_root_dist[li], &cohesion_checks_left)) { ok = false; break; }
        total_edges += l->cohesion_count;
        if (total_edges > MC_MAX_SLOT_EDGES) { ok = false; break; }
    }
    if (ok) ok = build_hair_layer_links(slot, layer_root_dist, MC_MAX_SLOT_EDGES - (uint32_t)total_edges);

    for (uint32_t li = 0u; li < layer_count; ++li) free(layer_root_dist[li]);
    if (!ok) mc_free(slot);
    return ok;
}

static bool copy_array(void **array, size_t count, size_t size)
{
    if (count == 0u || *array == NULL) {
        *array = NULL;
        return true;
    }
    void *copy = malloc(count * size);
    if (copy != NULL) memcpy(copy, *array, count * size);
    *array = copy;
    return copy != NULL;
}

McSlot *mc_clone(const McSlot *slot)
{
    McSlot *out = (McSlot *)malloc(sizeof *out);
    if (out == NULL) return NULL;
    *out = *slot;
    bool ok = copy_array((void **)&out->layer_links, out->layer_link_count, sizeof *out->layer_links);
    for (uint32_t i = 0u; i < out->layer_count; ++i) {
        McLayer *l = &out->layers[i];
        const size_t nodes = l->node_count;
        /* Every array is copied or cleared even after a failure, so that none is freed twice. */
        ok &= copy_array((void **)&l->nodes, nodes, sizeof *l->nodes);
        ok &= copy_array((void **)&l->pins, l->pin_count, sizeof *l->pins);
        ok &= copy_array((void **)&l->edges, l->edge_count, sizeof *l->edges);
        ok &= copy_array((void **)&l->thread_links, l->thread_link_count, sizeof *l->thread_links);
        ok &= copy_array((void **)&l->tris, l->tri_count, sizeof *l->tris);
        ok &= copy_array((void **)&l->writes, l->write_count, sizeof *l->writes);
        ok &= copy_array((void **)&l->colliders, l->collider_count, sizeof *l->colliders);
        ok &= copy_array((void **)&l->cohesions, l->cohesion_count, sizeof *l->cohesions);
        ok &= copy_array((void **)&l->free_nodes, l->free_node_count, sizeof *l->free_nodes);
        ok &= copy_array((void **)&l->pos, nodes * 3u, sizeof(float));
        ok &= copy_array((void **)&l->prev, nodes * 3u, sizeof(float));
        ok &= copy_array((void **)&l->norm, nodes * 3u, sizeof(float));
        ok &= copy_array((void **)&l->root_stiff, nodes * 4u, sizeof(float));
    }
    if (!ok) {
        mc_free(out);
        free(out);
        return NULL;
    }
    return out;
}
