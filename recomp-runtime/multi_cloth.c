/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "multi_cloth.h"
#include "kernel_abi.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    FN_PHYSICS_INIT = 0x000587f0u,
    FN_RENDER_TASK = 0x0005a740u,
    GUEST_PHYSICS_BASE = 0x0080b7a8u,
    GUEST_PHYSICS_STRIDE = 0x0000f994u,
    GUEST_OBJECTS_BASE = 0x00eb34a0u,
    GUEST_BONE_FWD_BASE = 0x00875c20u,
    GUEST_BONE_INV_BASE = 0x0087afa0u,
    GUEST_TASKS_SUSPENDED = 0x008783c9u,
    BONE_COUNT = 32u,
    CAT_HISTORY = 16u,
    COLLIDER_CAPSULE = 1u,
    COLLIDER_SPHERE = 2u,
    COLLIDER_ELLIPSOID = 4u,
    COLLIDER_OBB = 8u,
    PBD_ITERATIONS = 6u,
    MAX_NODES_PER_LAYER = 4096u,
    MAX_ITEMS_PER_ARRAY = 65536u,
};

extern void sub_000587F0(void);
extern void sub_0005A740(void);

typedef struct McNode {
    float rest[3];
    uint32_t is_free;
} McNode;

typedef struct McPin {
    uint16_t node;
    uint16_t bone;
    float local[3];
} McPin;

typedef struct McEdge {
    uint16_t a;
    uint16_t b;
    uint16_t kind;
    uint16_t pad;
    float rest_len;
} McEdge;

typedef struct McThreadLink {
    uint16_t parent;
    uint16_t child;
    float rest_len;
} McThreadLink;

typedef struct McTri {
    uint16_t a;
    uint16_t b;
    uint16_t c;
    uint16_t pad;
} McTri;

typedef struct McWrite {
    uint16_t obj;
    uint16_t node;
    uint32_t vb_offset;
} McWrite;

typedef struct McCollider {
    uint8_t type;
    uint8_t bone;
    uint8_t pad0;
    uint8_t pad1;
    float p0[3];
    float p1[3];
    float p2[3];
    float radius;
} McCollider;

typedef struct McCohesion {
    uint16_t a;
    uint16_t b;
    float rest_len;
    float stiff_pull;
    float stiff_push;
} McCohesion;

typedef struct McLayerLink {
    uint8_t layer_a;
    uint8_t layer_b;
    uint16_t node_a;
    uint16_t node_b;
    uint16_t pad;
    float rest_len;
    float pull_slack;
    float stiff_pull;
    float stiff_push;
} McLayerLink;

typedef struct McLayer {
    uint8_t target_bone;
    uint8_t substeps;
    uint16_t flags;
    uint32_t node_count;
    uint32_t pin_count;
    uint32_t edge_count;
    uint32_t thread_link_count;
    uint32_t tri_count;
    uint32_t write_count;
    uint32_t collider_count;
    uint32_t cohesion_count;
    float gravity;
    float damping;
    float stiff_struct;
    float stiff_shear;
    float stiff_bend;
    float wind_scale;

    McNode *nodes;
    McPin *pins;
    McEdge *edges;
    McThreadLink *thread_links;
    McTri *tris;
    McWrite *writes;
    McCollider *colliders;
    McCohesion *cohesions;

    /* Runtime world-space state (3 floats per node). */
    float *pos;
    float *prev;
    float *norm;
    float *root_stiff;
    float *root_dist;
    float last_anchor[3];
    bool initialized;
} McLayer;

typedef struct McSlot {
    uint32_t layer_count;
    uint32_t layer_link_count;
    McLayerLink *layer_links;
    McLayer layers[RECOMP_MULTI_CLOTH_MAX_LAYERS];
} McSlot;

typedef struct CatRecord {
    uint32_t start;
    uint32_t end;
    char mcl_path[512];
} CatRecord;

static McSlot g_slots[RECOMP_MULTI_CLOTH_SLOTS];
static CatRecord g_cats[CAT_HISTORY];
static unsigned g_cat_next;
static bool g_online;
static bool g_any_loaded;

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
    uint32_t bits = rd_u32(p);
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
    free(layer->pos);
    free(layer->prev);
    free(layer->norm);
    free(layer->root_stiff);
    free(layer->root_dist);
    memset(layer, 0, sizeof *layer);
}

static void clear_slot(unsigned slot)
{
    if (slot >= RECOMP_MULTI_CLOTH_SLOTS) return;
    for (uint32_t i = 0u; i < g_slots[slot].layer_count; ++i) {
        free_layer(&g_slots[slot].layers[i]);
    }
    free(g_slots[slot].layer_links);
    g_slots[slot].layer_links = NULL;
    g_slots[slot].layer_link_count = 0u;
    g_slots[slot].layer_count = 0u;
    g_any_loaded = false;
    for (unsigned s = 0u; s < RECOMP_MULTI_CLOTH_SLOTS; ++s) {
        if (g_slots[s].layer_count > 0u) {
            g_any_loaded = true;
            break;
        }
    }
}

void recomp_multi_cloth_reset(void)
{
    for (unsigned s = 0u; s < RECOMP_MULTI_CLOTH_SLOTS; ++s) {
        clear_slot(s);
    }
    memset(g_cats, 0, sizeof g_cats);
    g_cat_next = 0u;
    g_any_loaded = false;
}

void recomp_multi_cloth_set_online(bool online)
{
    g_online = online;
}

void recomp_multi_cloth_note_cat(uint32_t guest_address, uint32_t size, const char *cat_path)
{
    if (cat_path == NULL || size == 0u) {
        for (unsigned i = 0u; i < CAT_HISTORY; ++i) {
            if (g_cats[i].start != 0u &&
                (g_cats[i].start == guest_address ||
                 (guest_address >= g_cats[i].start && guest_address < g_cats[i].end))) {
                g_cats[i].start = 0u;
                g_cats[i].end = 0u;
                g_cats[i].mcl_path[0] = '\0';
            }
        }
        return;
    }
    const size_t len = strlen(cat_path);
    if (len < 4u || len + 1u > sizeof g_cats[0].mcl_path) return;
    const char *ext = cat_path + len - 4u;
    if ((ext[0] != '.') ||
        ((ext[1] != 'c' && ext[1] != 'C') ||
         (ext[2] != 'a' && ext[2] != 'A') ||
         (ext[3] != 't' && ext[3] != 'T'))) {
        return;
    }
    /* Reuse existing slot for the same guest buffer address if present. */
    unsigned idx = g_cat_next % CAT_HISTORY;
    for (unsigned i = 0u; i < CAT_HISTORY; ++i) {
        if (g_cats[i].start == guest_address) {
            idx = i;
            break;
        }
    }
    if (idx == (g_cat_next % CAT_HISTORY)) ++g_cat_next;
    g_cats[idx].start = guest_address;
    g_cats[idx].end = guest_address + size;
    memcpy(g_cats[idx].mcl_path, cat_path, len - 4u);
    memcpy(g_cats[idx].mcl_path + len - 4u, ".mcl", 5u);
}

static const char *find_mcl_for_phys(uint32_t phys_table)
{
    if (phys_table == 0u) return NULL;
    for (unsigned i = 0u; i < CAT_HISTORY; ++i) {
        if (g_cats[i].start != 0u && phys_table >= g_cats[i].start && phys_table < g_cats[i].end) {
            return g_cats[i].mcl_path;
        }
    }
    return NULL;
}

bool recomp_multi_cloth_load_bytes(unsigned slot, const uint8_t *data, size_t size)
{
    if (slot >= RECOMP_MULTI_CLOTH_SLOTS || data == NULL || size < 16u) return false;
    if (rd_u32(data) != RECOMP_MULTI_CLOTH_MAGIC || rd_u32(data + 4u) != RECOMP_MULTI_CLOTH_VERSION) {
        return false;
    }
    const uint32_t layer_count = rd_u32(data + 8u);
    if (layer_count == 0u || layer_count > RECOMP_MULTI_CLOTH_MAX_LAYERS) return false;

    clear_slot(slot);
    size_t pos = 16u;
    for (uint32_t li = 0u; li < layer_count; ++li) {
        if (pos + 56u > size) {
            clear_slot(slot);
            return false;
        }
        McLayer *l = &g_slots[slot].layers[li];
        l->target_bone = data[pos + 0u];
        l->substeps = data[pos + 1u];
        if (l->substeps == 0u) l->substeps = 1u;
        if (l->substeps > 4u) l->substeps = 4u;
        l->flags = rd_u16(data + pos + 2u);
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
        l->wind_scale = rd_f32(data + pos + 52u);
        pos += 56u;

        if (l->target_bone >= BONE_COUNT || l->node_count == 0u || l->node_count > MAX_NODES_PER_LAYER ||
            l->pin_count > l->node_count || l->edge_count > MAX_ITEMS_PER_ARRAY ||
            l->thread_link_count > MAX_ITEMS_PER_ARRAY || l->tri_count > MAX_ITEMS_PER_ARRAY ||
            l->write_count > MAX_ITEMS_PER_ARRAY || l->collider_count > 128u) {
            clear_slot(slot);
            return false;
        }

        const size_t need =
            (size_t)l->node_count * 16u +
            (size_t)l->pin_count * 16u +
            (size_t)l->edge_count * 12u +
            (size_t)l->thread_link_count * 8u +
            (size_t)l->tri_count * 8u +
            (size_t)l->write_count * 8u +
            (size_t)l->collider_count * 44u;
        if (pos + need > size) {
            clear_slot(slot);
            return false;
        }

        l->nodes = (McNode *)calloc(l->node_count, sizeof *l->nodes);
        l->pins = l->pin_count ? (McPin *)calloc(l->pin_count, sizeof *l->pins) : NULL;
        l->edges = l->edge_count ? (McEdge *)calloc(l->edge_count, sizeof *l->edges) : NULL;
        l->thread_links = l->thread_link_count
            ? (McThreadLink *)calloc(l->thread_link_count, sizeof *l->thread_links) : NULL;
        l->tris = l->tri_count ? (McTri *)calloc(l->tri_count, sizeof *l->tris) : NULL;
        l->writes = l->write_count ? (McWrite *)calloc(l->write_count, sizeof *l->writes) : NULL;
        l->colliders = l->collider_count
            ? (McCollider *)calloc(l->collider_count, sizeof *l->colliders) : NULL;
        l->pos = (float *)calloc((size_t)l->node_count * 3u, sizeof(float));
        l->prev = (float *)calloc((size_t)l->node_count * 3u, sizeof(float));
        l->norm = (float *)calloc((size_t)l->node_count * 3u, sizeof(float));
        l->root_stiff = (float *)calloc(l->node_count, sizeof(float));
        l->root_dist = (float *)calloc(l->node_count, sizeof(float));
        g_slots[slot].layer_count = li + 1u;

        if (l->nodes == NULL || l->pos == NULL || l->prev == NULL || l->norm == NULL ||
            l->root_stiff == NULL || l->root_dist == NULL ||
            (l->pin_count && l->pins == NULL) || (l->edge_count && l->edges == NULL) ||
            (l->thread_link_count && l->thread_links == NULL) || (l->tri_count && l->tris == NULL) ||
            (l->write_count && l->writes == NULL) || (l->collider_count && l->colliders == NULL)) {
            clear_slot(slot);
            return false;
        }

        for (uint32_t i = 0u; i < l->node_count; ++i, pos += 16u) {
            l->nodes[i].rest[0] = rd_f32(data + pos + 0u);
            l->nodes[i].rest[1] = rd_f32(data + pos + 4u);
            l->nodes[i].rest[2] = rd_f32(data + pos + 8u);
            l->nodes[i].is_free = rd_u32(data + pos + 12u) != 0u ? 1u : 0u;
        }
        for (uint32_t i = 0u; i < l->pin_count; ++i, pos += 16u) {
            l->pins[i].node = rd_u16(data + pos + 0u);
            l->pins[i].bone = rd_u16(data + pos + 2u);
            l->pins[i].local[0] = rd_f32(data + pos + 4u);
            l->pins[i].local[1] = rd_f32(data + pos + 8u);
            l->pins[i].local[2] = rd_f32(data + pos + 12u);
            if (l->pins[i].node >= l->node_count || l->pins[i].bone >= BONE_COUNT) {
                clear_slot(slot);
                return false;
            }
            l->nodes[l->pins[i].node].is_free = 0u;
        }
        for (uint32_t i = 0u; i < l->edge_count; ++i, pos += 12u) {
            l->edges[i].a = rd_u16(data + pos + 0u);
            l->edges[i].b = rd_u16(data + pos + 2u);
            l->edges[i].kind = rd_u16(data + pos + 4u);
            l->edges[i].pad = rd_u16(data + pos + 6u);
            l->edges[i].rest_len = rd_f32(data + pos + 8u);
            if (l->edges[i].a >= l->node_count || l->edges[i].b >= l->node_count) {
                clear_slot(slot);
                return false;
            }
        }
        for (uint32_t i = 0u; i < l->thread_link_count; ++i, pos += 8u) {
            l->thread_links[i].parent = rd_u16(data + pos + 0u);
            l->thread_links[i].child = rd_u16(data + pos + 2u);
            l->thread_links[i].rest_len = rd_f32(data + pos + 4u);
            if (l->thread_links[i].parent >= l->node_count || l->thread_links[i].child >= l->node_count) {
                clear_slot(slot);
                return false;
            }
        }
        for (uint32_t i = 0u; i < l->tri_count; ++i, pos += 8u) {
            l->tris[i].a = rd_u16(data + pos + 0u);
            l->tris[i].b = rd_u16(data + pos + 2u);
            l->tris[i].c = rd_u16(data + pos + 4u);
            l->tris[i].pad = rd_u16(data + pos + 6u);
            if (l->tris[i].a >= l->node_count || l->tris[i].b >= l->node_count || l->tris[i].c >= l->node_count) {
                clear_slot(slot);
                return false;
            }
        }
        for (uint32_t i = 0u; i < l->write_count; ++i, pos += 8u) {
            l->writes[i].obj = rd_u16(data + pos + 0u);
            l->writes[i].node = rd_u16(data + pos + 2u);
            l->writes[i].vb_offset = rd_u32(data + pos + 4u);
            if (l->writes[i].node >= l->node_count) {
                clear_slot(slot);
                return false;
            }
        }
        for (uint32_t i = 0u; i < l->collider_count; ++i, pos += 44u) {
            l->colliders[i].type = data[pos + 0u];
            l->colliders[i].bone = data[pos + 1u];
            l->colliders[i].pad0 = data[pos + 2u];
            l->colliders[i].pad1 = data[pos + 3u];
            for (unsigned k = 0u; k < 3u; ++k) l->colliders[i].p0[k] = rd_f32(data + pos + 4u + k * 4u);
            for (unsigned k = 0u; k < 3u; ++k) l->colliders[i].p1[k] = rd_f32(data + pos + 16u + k * 4u);
            for (unsigned k = 0u; k < 3u; ++k) l->colliders[i].p2[k] = rd_f32(data + pos + 28u + k * 4u);
            l->colliders[i].radius = rd_f32(data + pos + 40u);
            if (l->colliders[i].bone >= BONE_COUNT) {
                clear_slot(slot);
                return false;
            }
        }

        /* Compute geodesic distance in meters from pinned roots for smooth crown/seam guidance
           and length-tapered hair cohesion. */
        for (uint32_t i = 0u; i < l->node_count; ++i) {
            l->root_dist[i] = l->nodes[i].is_free ? 1e6f : 0.0f;
        }
        for (unsigned pass = 0u; pass < 32u; ++pass) {
            bool changed = false;
            for (uint32_t t = 0u; t < l->thread_link_count; ++t) {
                const uint16_t pa = l->thread_links[t].parent;
                const uint16_t ch = l->thread_links[t].child;
                const float nd = l->root_dist[pa] + l->thread_links[t].rest_len;
                if (nd + 1e-6f < l->root_dist[ch]) {
                    l->root_dist[ch] = nd;
                    changed = true;
                }
            }
            for (uint32_t e = 0u; e < l->edge_count; ++e) {
                if (l->edges[e].kind != 1u) continue;
                const uint16_t a = l->edges[e].a;
                const uint16_t b = l->edges[e].b;
                const float rl = l->edges[e].rest_len;
                if (l->root_dist[a] + rl + 1e-6f < l->root_dist[b]) {
                    l->root_dist[b] = l->root_dist[a] + rl;
                    changed = true;
                }
                if (l->root_dist[b] + rl + 1e-6f < l->root_dist[a]) {
                    l->root_dist[a] = l->root_dist[b] + rl;
                    changed = true;
                }
            }
            if (!changed) break;
        }
        const float crown_len = (l->target_bone == 1u) ? 0.085f : 0.030f;
        const float crown_peak = (l->target_bone == 1u) ? 0.20f : 0.08f;
        for (uint32_t i = 0u; i < l->node_count; ++i) {
            if (!l->nodes[i].is_free || l->root_dist[i] >= crown_len) {
                l->root_stiff[i] = 0.0f;
            } else {
                const float t = 1.0f - l->root_dist[i] / crown_len;
                l->root_stiff[i] = crown_peak * t * t;
            }
        }

        /* Build within-layer cross-strip cohesion links for multi-strip hair layers (bone 1)
           so independent 2-column ribbons stay cohesive as a flowing sheet instead of parting. */
        if (l->target_bone == 1u && l->node_count > 2u) {
            uint16_t comp[MAX_NODES_PER_LAYER];
            for (uint32_t i = 0u; i < l->node_count; ++i) comp[i] = (uint16_t)i;
            for (uint32_t e = 0u; e < l->edge_count; ++e) {
                uint16_t ra = l->edges[e].a;
                uint16_t rb = l->edges[e].b;
                while (comp[ra] != ra) { comp[ra] = comp[comp[ra]]; ra = comp[ra]; }
                while (comp[rb] != rb) { comp[rb] = comp[comp[rb]]; rb = comp[rb]; }
                if (ra != rb) comp[ra] = rb;
            }
            uint32_t comp_count = 0u;
            for (uint32_t i = 0u; i < l->node_count; ++i) {
                uint16_t r = (uint16_t)i;
                while (comp[r] != r) { comp[r] = comp[comp[r]]; r = comp[r]; }
                comp[i] = r;
                if (r == (uint16_t)i) ++comp_count;
            }
            if (comp_count > 1u) {
                const uint32_t max_coh = l->node_count * 2u;
                l->cohesions = (McCohesion *)calloc(max_coh, sizeof *l->cohesions);
                if (l->cohesions == NULL) {
                    clear_slot(slot);
                    return false;
                }
                const float max_d2 = 0.030f * 0.030f;
                const float max_dy = 0.015f;
                for (uint32_t i = 0u; i < l->node_count; ++i) {
                    if (!l->nodes[i].is_free) continue;
                    const float *ri = l->nodes[i].rest;
                    uint16_t best_c[2] = {0xffffu, 0xffffu};
                    uint16_t best_j[2] = {0xffffu, 0xffffu};
                    float best_d2[2] = {max_d2, max_d2};
                    for (uint32_t j = 0u; j < l->node_count; ++j) {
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
                            if (d2 < best_d2[0]) { best_j[0] = (uint16_t)j; best_d2[0] = d2; }
                        } else if (cj == best_c[1]) {
                            if (d2 < best_d2[1]) {
                                best_j[1] = (uint16_t)j; best_d2[1] = d2;
                                if (best_d2[1] < best_d2[0]) {
                                    uint16_t tc = best_c[0], tj = best_j[0]; float td = best_d2[0];
                                    best_c[0] = best_c[1]; best_j[0] = best_j[1]; best_d2[0] = best_d2[1];
                                    best_c[1] = tc; best_j[1] = tj; best_d2[1] = td;
                                }
                            }
                        } else if (d2 < best_d2[0]) {
                            best_c[1] = best_c[0]; best_j[1] = best_j[0]; best_d2[1] = best_d2[0];
                            best_c[0] = cj; best_j[0] = (uint16_t)j; best_d2[0] = d2;
                        } else {
                            best_c[1] = cj; best_j[1] = (uint16_t)j; best_d2[1] = d2;
                        }
                    }
                    for (unsigned k = 0u; k < 2u; ++k) {
                        if (best_j[k] == 0xffffu || l->cohesion_count >= max_coh) continue;
                        uint16_t a = (uint16_t)i, b = best_j[k];
                        if (a > b) { uint16_t tmp = a; a = b; b = tmp; }
                        bool dup = false;
                        for (uint32_t q = 0u; q < l->cohesion_count; ++q) {
                            if (l->cohesions[q].a == a && l->cohesions[q].b == b) { dup = true; break; }
                        }
                        if (dup) continue;
                        const float rd = fmaxf(l->root_dist[a], l->root_dist[b]);
                        float u = rd / 0.45f;
                        if (u > 1.0f) u = 1.0f;
                        const float pull = 0.38f * (1.0f - 0.55f * u);
                        McCohesion *ch = &l->cohesions[l->cohesion_count++];
                        ch->a = a;
                        ch->b = b;
                        ch->rest_len = sqrtf(best_d2[k]);
                        ch->stiff_pull = pull;
                        ch->stiff_push = pull * 0.15f;
                    }
                }
            }
        }
        l->initialized = false;
    }

    /* Build cross-layer hair cohesion links between hair layers (bone 1) in this slot:
       stitches left/right back centerlines seamlessly and keeps inner/outer hair curtains
       moving together as one cohesive volume. */
    uint32_t max_ll = 0u;
    for (uint32_t a = 0u; a < layer_count; ++a) {
        if (g_slots[slot].layers[a].target_bone != 1u) continue;
        for (uint32_t b = a + 1u; b < layer_count; ++b) {
            if (g_slots[slot].layers[b].target_bone == 1u) {
                max_ll += g_slots[slot].layers[a].node_count;
            }
        }
    }
    if (max_ll > 0u) {
        McLayerLink *links = (McLayerLink *)calloc(max_ll, sizeof *links);
        if (links == NULL) {
            clear_slot(slot);
            return false;
        }
        uint32_t lcnt = 0u;
        for (uint32_t a = 0u; a < layer_count; ++a) {
            const McLayer *la = &g_slots[slot].layers[a];
            if (la->target_bone != 1u) continue;
            for (uint32_t b = a + 1u; b < layer_count; ++b) {
                const McLayer *lb = &g_slots[slot].layers[b];
                if (lb->target_bone != 1u) continue;
                for (uint32_t ia = 0u; ia < la->node_count; ++ia) {
                    if (!la->nodes[ia].is_free) continue;
                    const float *ra = la->nodes[ia].rest;
                    uint32_t best_ib = UINT32_MAX;
                    float best_d2 = 0.020f * 0.020f;
                    for (uint32_t ib = 0u; ib < lb->node_count; ++ib) {
                        if (!lb->nodes[ib].is_free) continue;
                        const float *rb = lb->nodes[ib].rest;
                        const float dy = rb[1] - ra[1];
                        if (fabsf(dy) > 0.015f) continue;
                        const float dx = rb[0] - ra[0];
                        const float dz = rb[2] - ra[2];
                        const float d2 = dx * dx + dy * dy + dz * dz;
                        if (d2 < best_d2) {
                            best_d2 = d2;
                            best_ib = ib;
                        }
                    }
                    if (best_ib == UINT32_MAX) continue;
                    const float dist = sqrtf(best_d2);
                    const float *rb = lb->nodes[best_ib].rest;
                    const bool centerline = (dist <= 0.012f && ra[0] * rb[0] <= 0.0004f);
                    if (!centerline) continue;
                    const float rd = fmaxf(la->root_dist[ia], lb->root_dist[best_ib]);
                    if (rd > 0.16f) continue;
                    const float u = rd / 0.16f;
                    McLayerLink *ll = &links[lcnt++];
                    ll->layer_a = (uint8_t)a;
                    ll->layer_b = (uint8_t)b;
                    ll->node_a = (uint16_t)ia;
                    ll->node_b = (uint16_t)best_ib;
                    ll->rest_len = dist;
                    ll->pull_slack = 0.0f;
                    ll->stiff_pull = 0.32f * (1.0f - 0.65f * u);
                    ll->stiff_push = 0.0f;
                }
            }
        }
        if (lcnt > 0u) {
            McLayerLink *shrunk = (McLayerLink *)realloc(links, (size_t)lcnt * sizeof *links);
            g_slots[slot].layer_links = shrunk != NULL ? shrunk : links;
            g_slots[slot].layer_link_count = lcnt;
        } else {
            free(links);
        }
    }

    g_any_loaded = true;
    return true;
}

static bool load_mcl_file(unsigned slot, const char *path)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL) return false;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return false;
    }
    const long end = ftell(f);
    if (end < 16 || end > 8 * 1024 * 1024 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return false;
    }
    uint8_t *buf = (uint8_t *)malloc((size_t)end);
    if (buf == NULL) {
        fclose(f);
        return false;
    }
    const bool ok = fread(buf, 1u, (size_t)end, f) == (size_t)end;
    fclose(f);
    const bool loaded = ok && recomp_multi_cloth_load_bytes(slot, buf, (size_t)end);
    free(buf);
    if (loaded) {
        fprintf(stderr, "recomp multi-cloth: slot %u loaded %u layers from %s\n",
            slot, g_slots[slot].layer_count, path);
    }
    return loaded;
}

/* Row-major 4x4 point transform: out = in * M (translation in row 3). */
static void xform_point(const float m[16], const float in[3], float out[3])
{
    const float x = in[0], y = in[1], z = in[2];
    out[0] = x * m[0] + y * m[4] + z * m[8] + m[12];
    out[1] = x * m[1] + y * m[5] + z * m[9] + m[13];
    out[2] = x * m[2] + y * m[6] + z * m[10] + m[14];
}

/* Row-major 4x4 direction transform: out = in * R (no translation). */
static void xform_dir(const float m[16], const float in[3], float out[3])
{
    const float x = in[0], y = in[1], z = in[2];
    out[0] = x * m[0] + y * m[4] + z * m[8];
    out[1] = x * m[1] + y * m[5] + z * m[9];
    out[2] = x * m[2] + y * m[6] + z * m[10];
}

static bool vec3_normalize(float v[3])
{
    const float len2 = v[0] * v[0] + v[1] * v[1] + v[2] * v[2];
    if (len2 <= 1e-12f) return false;
    const float inv = 1.0f / sqrtf(len2);
    v[0] *= inv;
    v[1] *= inv;
    v[2] *= inv;
    return true;
}

static void vec3_cross(const float a[3], const float b[3], float out[3])
{
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

static bool collide_point_local(const McCollider *c, float p[3])
{
    if (c->type == COLLIDER_SPHERE) {
        const float dx = p[0] - c->p0[0];
        const float dy = p[1] - c->p0[1];
        const float dz = p[2] - c->p0[2];
        const float r = c->radius;
        const float d2 = dx * dx + dy * dy + dz * dz;
        if (d2 >= r * r) return false;
        if (d2 > 1e-12f) {
            const float inv = r / sqrtf(d2);
            p[0] = c->p0[0] + dx * inv;
            p[1] = c->p0[1] + dy * inv;
            p[2] = c->p0[2] + dz * inv;
        } else {
            p[1] = c->p0[1] + r;
        }
        return true;
    }
    if (c->type == COLLIDER_CAPSULE) {
        const float ax = c->p1[0], ay = c->p1[1], az = c->p1[2];
        const float wx = p[0] - c->p0[0], wy = p[1] - c->p0[1], wz = p[2] - c->p0[2];
        const float a2 = ax * ax + ay * ay + az * az;
        float t = a2 > 1e-12f ? (wx * ax + wy * ay + wz * az) / a2 : 0.0f;
        if (t < 0.0f) t = 0.0f;
        else if (t > 1.0f) t = 1.0f;
        const float qx = c->p0[0] + ax * t;
        const float qy = c->p0[1] + ay * t;
        const float qz = c->p0[2] + az * t;
        const float dx = p[0] - qx, dy = p[1] - qy, dz = p[2] - qz;
        const float r = c->radius;
        const float d2 = dx * dx + dy * dy + dz * dz;
        if (d2 >= r * r) return false;
        if (d2 > 1e-12f) {
            const float inv = r / sqrtf(d2);
            p[0] = qx + dx * inv;
            p[1] = qy + dy * inv;
            p[2] = qz + dz * inv;
        } else {
            p[2] = qz - r;
        }
        return true;
    }
    if (c->type == COLLIDER_ELLIPSOID) {
        const float rx = c->p1[0], ry = c->p1[1], rz = c->p1[2];
        if (rx <= 1e-6f || ry <= 1e-6f || rz <= 1e-6f) return false;
        const float ux = (p[0] - c->p0[0]) / rx;
        const float uy = (p[1] - c->p0[1]) / ry;
        const float uz = (p[2] - c->p0[2]) / rz;
        const float d2 = ux * ux + uy * uy + uz * uz;
        if (d2 >= 1.0f) return false;
        if (d2 > 1e-12f) {
            const float inv = 1.0f / sqrtf(d2);
            p[0] = c->p0[0] + ux * inv * rx;
            p[1] = c->p0[1] + uy * inv * ry;
            p[2] = c->p0[2] + uz * inv * rz;
        } else {
            p[2] = c->p0[2] - rz;
        }
        return true;
    }
    if (c->type == COLLIDER_OBB) {
        const float hx = c->p2[0], hy = c->p2[1], hz = c->p2[2];
        if (hx <= 1e-6f || hy <= 1e-6f || hz <= 1e-6f) return false;
        float bx[3], by[3], bz[3];
        if (fabsf(c->p1[0]) > fabsf(c->p1[1]) && fabsf(c->p1[0]) > fabsf(c->p1[2])) {
            bx[0] = c->p1[0]; bx[1] = c->p1[1]; bx[2] = c->p1[2];
            if (!vec3_normalize(bx)) {
                bx[0] = 1.0f; bx[1] = 0.0f; bx[2] = 0.0f;
            }
            float ref[3] = {0.0f, 0.0f, 1.0f};
            if (fabsf(bx[2]) > 0.99f) {
                ref[0] = 0.0f; ref[1] = 1.0f; ref[2] = 0.0f;
            }
            vec3_cross(ref, bx, by);
            vec3_normalize(by);
            vec3_cross(bx, by, bz);
        } else {
            by[0] = c->p1[0]; by[1] = c->p1[1]; by[2] = c->p1[2];
            if (!vec3_normalize(by)) {
                by[0] = 0.0f; by[1] = 1.0f; by[2] = 0.0f;
            }
            float ref[3] = {0.0f, 0.0f, 1.0f};
            if (fabsf(by[2]) > 0.99f) {
                ref[0] = 1.0f; ref[1] = 0.0f; ref[2] = 0.0f;
            }
            vec3_cross(by, ref, bx);
            vec3_normalize(bx);
            vec3_cross(bx, by, bz);
        }

        const float rel[3] = {p[0] - c->p0[0], p[1] - c->p0[1], p[2] - c->p0[2]};
        float lx = rel[0] * bx[0] + rel[1] * bx[1] + rel[2] * bx[2];
        float ly = rel[0] * by[0] + rel[1] * by[1] + rel[2] * by[2];
        float lz = rel[0] * bz[0] + rel[1] * bz[1] + rel[2] * bz[2];
        if (fabsf(lx) >= hx || fabsf(ly) >= hy || fabsf(lz) >= hz) return false;

        const float px = hx - fabsf(lx);
        const float py = hy - fabsf(ly);
        const float pz = hz - fabsf(lz);
        if (px <= py && px <= pz) {
            lx = lx >= 0.0f ? hx : -hx;
        } else if (py <= pz) {
            ly = ly >= 0.0f ? hy : -hy;
        } else {
            lz = lz >= 0.0f ? hz : -hz;
        }
        p[0] = c->p0[0] + lx * bx[0] + ly * by[0] + lz * bz[0];
        p[1] = c->p0[1] + lx * bx[1] + ly * by[1] + lz * bz[1];
        p[2] = c->p0[2] + lx * bx[2] + ly * by[2] + lz * bz[2];
        return true;
    }
    return false;
}

static void solve_distance(McLayer *l, uint16_t ia, uint16_t ib, float rest_len, float stiffness, bool one_way)
{
    const uint32_t fa = l->nodes[ia].is_free;
    const uint32_t fb = l->nodes[ib].is_free;
    if (!fa && !fb) return;
    float *pa = &l->pos[(size_t)ia * 3u];
    float *pb = &l->pos[(size_t)ib * 3u];
    const float dx = pb[0] - pa[0];
    const float dy = pb[1] - pa[1];
    const float dz = pb[2] - pa[2];
    const float d2 = dx * dx + dy * dy + dz * dz;
    if (d2 <= 1e-12f) return;
    const float dist = sqrtf(d2);
    if (one_way && dist <= rest_len) return;
    const float diff = (dist - rest_len) / dist * stiffness;
    if (one_way || !fa) {
        if (fb) {
            pb[0] -= dx * diff;
            pb[1] -= dy * diff;
            pb[2] -= dz * diff;
        }
    } else if (!fb) {
        pa[0] += dx * diff;
        pa[1] += dy * diff;
        pa[2] += dz * diff;
    } else {
        const float h = 0.5f * diff;
        pa[0] += dx * h;
        pa[1] += dy * h;
        pa[2] += dz * h;
        pb[0] -= dx * h;
        pb[1] -= dy * h;
        pb[2] -= dz * h;
    }
}

static void solve_cohesion_pair(float *pa, uint32_t fa, float *pb, uint32_t fb,
    float rest_len, float pull_slack, float stiff_pull, float stiff_push)
{
    if (!fa && !fb) return;
    const float dx = pb[0] - pa[0];
    const float dy = pb[1] - pa[1];
    const float dz = pb[2] - pa[2];
    const float d2 = dx * dx + dy * dy + dz * dz;
    if (d2 <= 1e-12f) return;
    const float dist = sqrtf(d2);
    const float max_len = rest_len + pull_slack;
    const float min_len = rest_len * 0.92f;
    float diff = 0.0f;
    if (dist > max_len && stiff_pull > 0.0f) {
        diff = (dist - max_len) / dist * stiff_pull;
    } else if (dist < min_len && stiff_push > 0.0f) {
        diff = (dist - min_len) / dist * stiff_push;
    } else {
        return;
    }
    if (!fa) {
        pb[0] -= dx * diff;
        pb[1] -= dy * diff;
        pb[2] -= dz * diff;
    } else if (!fb) {
        pa[0] += dx * diff;
        pa[1] += dy * diff;
        pa[2] += dz * diff;
    } else {
        const float h = 0.5f * diff;
        pa[0] += dx * h;
        pa[1] += dy * h;
        pa[2] += dz * h;
        pb[0] -= dx * h;
        pb[1] -= dy * h;
        pb[2] -= dz * h;
    }
}

static bool prepare_layer(McLayer *l, const float bone_fwd[BONE_COUNT][16], bool force_reset, bool paused,
    bool *out_reset)
{
    const float *m_target = bone_fwd[l->target_bone];

    /* Compute current anchor world position to detect round/cut teleports. */
    float anchor[3];
    if (l->pin_count > 0u) {
        xform_point(bone_fwd[l->pins[0].bone], l->pins[0].local, anchor);
    } else {
        xform_point(m_target, l->nodes[0].rest, anchor);
    }

    bool reset = force_reset || !l->initialized;
    float head_dx = 0.0f, head_dy = 0.0f, head_dz = 0.0f;
    if (!reset) {
        head_dx = anchor[0] - l->last_anchor[0];
        head_dy = anchor[1] - l->last_anchor[1];
        head_dz = anchor[2] - l->last_anchor[2];
        if (head_dx * head_dx + head_dy * head_dy + head_dz * head_dz > 0.65f * 0.65f) reset = true;
    }
    l->last_anchor[0] = anchor[0];
    l->last_anchor[1] = anchor[1];
    l->last_anchor[2] = anchor[2];
    *out_reset = reset;

    if (reset) {
        for (uint32_t i = 0u; i < l->node_count; ++i) {
            float w[3];
            xform_point(m_target, l->nodes[i].rest, w);
            l->pos[i * 3u + 0u] = l->prev[i * 3u + 0u] = w[0];
            l->pos[i * 3u + 1u] = l->prev[i * 3u + 1u] = w[1];
            l->pos[i * 3u + 2u] = l->prev[i * 3u + 2u] = w[2];
        }
        for (uint32_t i = 0u; i < l->pin_count; ++i) {
            float w[3];
            xform_point(bone_fwd[l->pins[i].bone], l->pins[i].local, w);
            const uint32_t ni = l->pins[i].node;
            l->pos[ni * 3u + 0u] = l->prev[ni * 3u + 0u] = w[0];
            l->pos[ni * 3u + 1u] = l->prev[ni * 3u + 1u] = w[1];
            l->pos[ni * 3u + 2u] = l->prev[ni * 3u + 2u] = w[2];
        }
        return true;
    }

    if (paused) return false;

    /* Carry part of the head/root translation directly into free nodes so fast dashes,
       spins and launches flow smoothly instead of whipping violently in world space. */
    float carry_dx = head_dx * 0.45f;
    float carry_dy = head_dy * 0.45f;
    float carry_dz = head_dz * 0.45f;
    const float rem_dx = head_dx - carry_dx;
    const float rem_dy = head_dy - carry_dy;
    const float rem_dz = head_dz - carry_dz;
    const float rem_len = sqrtf(rem_dx * rem_dx + rem_dy * rem_dy + rem_dz * rem_dz);
    const float max_lag = 0.035f;
    if (rem_len > max_lag) {
        const float extra = (rem_len - max_lag) / rem_len;
        carry_dx += rem_dx * extra;
        carry_dy += rem_dy * extra;
        carry_dz += rem_dz * extra;
    }

    float damp = l->damping * 0.90f;
    if (damp < 0.50f) damp = 0.50f;
    if (damp > 0.84f) damp = 0.84f;
    const float grav_y = l->gravity * 0.78f;
    const float max_vel = 0.035f;

    /* 1. Verlet integration for free nodes + smooth crown/scalp rest-pose guidance. */
    for (uint32_t i = 0u; i < l->node_count; ++i) {
        if (!l->nodes[i].is_free) continue;
        float *p = &l->pos[i * 3u];
        float *pr = &l->prev[i * 3u];
        p[0] += carry_dx; p[1] += carry_dy; p[2] += carry_dz;
        pr[0] += carry_dx; pr[1] += carry_dy; pr[2] += carry_dz;
        float vx = (p[0] - pr[0]) * damp;
        float vy = (p[1] - pr[1]) * damp;
        float vz = (p[2] - pr[2]) * damp;
        const float v2 = vx * vx + vy * vy + vz * vz;
        if (v2 > max_vel * max_vel) {
            const float s = max_vel / sqrtf(v2);
            vx *= s; vy *= s; vz *= s;
        }
        pr[0] = p[0]; pr[1] = p[1]; pr[2] = p[2];
        p[0] += vx;
        p[1] += vy + grav_y;
        p[2] += vz;
        const float rs = l->root_stiff[i];
        if (rs > 0.0f) {
            float rw[3];
            xform_point(m_target, l->nodes[i].rest, rw);
            p[0] += (rw[0] - p[0]) * rs;
            p[1] += (rw[1] - p[1]) * rs;
            p[2] += (rw[2] - p[2]) * rs;
        }
    }

    /* 2. Update pinned nodes from their bone matrices. */
    for (uint32_t i = 0u; i < l->pin_count; ++i) {
        float w[3];
        xform_point(bone_fwd[l->pins[i].bone], l->pins[i].local, w);
        const uint32_t ni = l->pins[i].node;
        l->pos[ni * 3u + 0u] = l->prev[ni * 3u + 0u] = w[0];
        l->pos[ni * 3u + 1u] = l->prev[ni * 3u + 1u] = w[1];
        l->pos[ni * 3u + 2u] = l->prev[ni * 3u + 2u] = w[2];
    }
    return true;
}

static void solve_layer_constraints(McLayer *l, bool is_reset)
{
    const bool is_hair = (l->target_bone == 1u);
    const float st_struct = is_hair ? fmaxf(l->stiff_struct * 0.88f, 0.84f) : l->stiff_struct * 0.85f;
    const float st_shear = is_hair ? fmaxf(l->stiff_shear, 0.52f) : l->stiff_shear * 0.70f;
    const float st_bend = is_hair ? fmaxf(l->stiff_bend, 0.26f) : l->stiff_bend * 0.70f;

    for (uint32_t e = 0u; e < l->edge_count; ++e) {
        const McEdge *ed = &l->edges[e];
        const float st = ed->kind == 1u ? st_struct
            : ed->kind == 2u ? st_shear : st_bend;
        if (st > 0.0f) solve_distance(l, ed->a, ed->b, ed->rest_len, st, false);
    }
    if (!is_reset) {
        /* Forward root-to-tip thread tether prevents rubbery over-stretching. */
        for (uint32_t t = 0u; t < l->thread_link_count; ++t) {
            const McThreadLink *tl = &l->thread_links[t];
            solve_distance(l, tl->parent, tl->child, tl->rest_len * 1.02f, 0.82f, true);
        }
    }
    /* Within-layer cross-strip cohesion keeps adjacent hair strips flowing as a unified sheet. */
    for (uint32_t c = 0u; c < l->cohesion_count; ++c) {
        const McCohesion *ch = &l->cohesions[c];
        solve_cohesion_pair(&l->pos[(size_t)ch->a * 3u], l->nodes[ch->a].is_free,
            &l->pos[(size_t)ch->b * 3u], l->nodes[ch->b].is_free,
            ch->rest_len, 0.0f, ch->stiff_pull, ch->stiff_push);
    }
}

static void solve_layer_colliders(McLayer *l, const float bone_fwd[BONE_COUNT][16],
    const float bone_inv[BONE_COUNT][16], float floor_y, bool is_reset, bool last_iter)
{
    for (uint32_t c = 0u; c < l->collider_count; ++c) {
        const McCollider *col = &l->colliders[c];
        const float *mf = bone_fwd[col->bone];
        const float *mi = bone_inv[col->bone];
        for (uint32_t i = 0u; i < l->node_count; ++i) {
            if (!l->nodes[i].is_free) continue;
            float *wp = &l->pos[i * 3u];
            float lp[3];
            xform_point(mi, wp, lp);
            if (collide_point_local(col, lp)) {
                const float ox = wp[0], oy = wp[1], oz = wp[2];
                xform_point(mf, lp, wp);
                if (!is_reset) {
                    float *pr = &l->prev[i * 3u];
                    pr[0] += wp[0] - ox;
                    pr[1] += wp[1] - oy;
                    pr[2] += wp[2] - oz;
                    if (last_iter) {
                        pr[0] += (wp[0] - pr[0]) * 0.18f;
                        pr[1] += (wp[1] - pr[1]) * 0.18f;
                        pr[2] += (wp[2] - pr[2]) * 0.18f;
                    }
                }
            }
        }
    }
    if (!is_reset) {
        for (uint32_t i = 0u; i < l->node_count; ++i) {
            if (l->nodes[i].is_free && l->pos[i * 3u + 1u] < floor_y) {
                const float dy = floor_y - l->pos[i * 3u + 1u];
                l->pos[i * 3u + 1u] = floor_y;
                l->prev[i * 3u + 1u] += dy;
            }
        }
    }
}

static void finalize_layer(McLayer *l, const float bone_inv[BONE_COUNT][16], uint32_t obj_table,
    bool is_reset, bool active)
{
    const float *m_target_inv = bone_inv[l->target_bone];

    if (is_reset) {
        memcpy(l->prev, l->pos, (size_t)l->node_count * 3u * sizeof(float));
        l->initialized = true;
    } else if (active) {
        /* Clamp post-PBD implicit velocity (pos - prev) so large constraint corrections
           cannot inject explosive momentum into the next frame. */
        const float max_post_vel = 0.032f;
        for (uint32_t i = 0u; i < l->node_count; ++i) {
            if (!l->nodes[i].is_free) continue;
            const float *p = &l->pos[i * 3u];
            float *pr = &l->prev[i * 3u];
            const float vx = p[0] - pr[0];
            const float vy = p[1] - pr[1];
            const float vz = p[2] - pr[2];
            const float v2 = vx * vx + vy * vy + vz * vz;
            if (v2 > max_post_vel * max_post_vel) {
                const float s = max_post_vel / sqrtf(v2);
                pr[0] = p[0] - vx * s;
                pr[1] = p[1] - vy * s;
                pr[2] = p[2] - vz * s;
            }
        }
    }

    /* 4. Smooth area-weighted vertex normal recomputation in world space. */
    memset(l->norm, 0, (size_t)l->node_count * 3u * sizeof(float));
    for (uint32_t t = 0u; t < l->tri_count; ++t) {
        const float *pa = &l->pos[(size_t)l->tris[t].a * 3u];
        const float *pb = &l->pos[(size_t)l->tris[t].b * 3u];
        const float *pc = &l->pos[(size_t)l->tris[t].c * 3u];
        const float e1[3] = {pb[0] - pa[0], pb[1] - pa[1], pb[2] - pa[2]};
        const float e2[3] = {pc[0] - pa[0], pc[1] - pa[1], pc[2] - pa[2]};
        float n[3];
        vec3_cross(e1, e2, n);
        const uint16_t idx[3] = {l->tris[t].a, l->tris[t].b, l->tris[t].c};
        for (unsigned k = 0u; k < 3u; ++k) {
            float *dst = &l->norm[(size_t)idx[k] * 3u];
            dst[0] += n[0];
            dst[1] += n[1];
            dst[2] += n[2];
        }
    }
    for (uint32_t i = 0u; i < l->node_count; ++i) {
        if (!vec3_normalize(&l->norm[i * 3u])) {
            l->norm[i * 3u + 0u] = 0.0f;
            l->norm[i * 3u + 1u] = 1.0f;
            l->norm[i * 3u + 2u] = 0.0f;
        }
    }

    /* 5. Write positions & smooth normals back into target OBJ vertex buffers
          in target_bone's local space. */
    uint16_t cached_obj = 0xffffu;
    uint32_t cached_vb = 0u;
    for (uint32_t w = 0u; w < l->write_count; ++w) {
        const McWrite *wr = &l->writes[w];
        if (wr->obj != cached_obj) {
            cached_obj = wr->obj;
            cached_vb = 0u;
            const uint32_t obj_ptr = *recomp_memory_u32(obj_table + (uint32_t)wr->obj * 4u);
            if (obj_ptr != 0u) {
                const uint32_t vb_handle = *recomp_memory_u32(obj_ptr + 0x24u);
                if (vb_handle != 0u) {
                    cached_vb = *recomp_memory_u32(vb_handle + 4u) & 0x0fffffffu;
                }
            }
        }
        if (cached_vb == 0u) continue;
        float lp[3], ln[3];
        xform_point(m_target_inv, &l->pos[(size_t)wr->node * 3u], lp);
        xform_dir(m_target_inv, &l->norm[(size_t)wr->node * 3u], ln);
        vec3_normalize(ln);
        if ((wr->vb_offset & 0x80000000u) != 0u) {
            ln[0] = -ln[0];
            ln[1] = -ln[1];
            ln[2] = -ln[2];
        }
        float *dst = (float *)recomp_memory(cached_vb + (wr->vb_offset & 0x7fffffffu), 24u);
        dst[0] = lp[0];
        dst[1] = lp[1];
        dst[2] = lp[2];
        dst[3] = ln[0];
        dst[4] = ln[1];
        dst[5] = ln[2];
    }
}

void recomp_multi_cloth_step_slot(unsigned bone_slot, unsigned phys_slot, bool force_reset)
{
    if (g_online || phys_slot >= RECOMP_MULTI_CLOTH_SLOTS || bone_slot >= RECOMP_MULTI_CLOTH_SLOTS) return;
    McSlot *slot = &g_slots[phys_slot];
    if (slot->layer_count == 0u) return;

    const bool paused = *recomp_memory(GUEST_TASKS_SUSPENDED, 1u) != 0u;
    const uint32_t obj_table = GUEST_OBJECTS_BASE + (phys_slot << 9);
    const uint32_t fwd_base = GUEST_BONE_FWD_BASE + (bone_slot << 11);
    const uint32_t inv_base = GUEST_BONE_INV_BASE + (bone_slot << 11);

    float bone_fwd[BONE_COUNT][16];
    float bone_inv[BONE_COUNT][16];
    memcpy(bone_fwd, recomp_memory(fwd_base, sizeof bone_fwd), sizeof bone_fwd);
    memcpy(bone_inv, recomp_memory(inv_base, sizeof bone_inv), sizeof bone_inv);

    /* Estimate fighter floor Y from the lowest foot bone (3, 9) minus margin. */
    float floor_y = bone_fwd[3][13];
    if (bone_fwd[9][13] < floor_y) floor_y = bone_fwd[9][13];
    floor_y -= 0.04f;

    bool layer_reset[RECOMP_MULTI_CLOTH_MAX_LAYERS];
    bool layer_active[RECOMP_MULTI_CLOTH_MAX_LAYERS];
    bool any_active = false;
    bool any_reset = false;
    for (uint32_t i = 0u; i < slot->layer_count; ++i) {
        layer_active[i] = prepare_layer(&slot->layers[i], bone_fwd, force_reset, paused, &layer_reset[i]);
        if (layer_active[i]) any_active = true;
        if (layer_reset[i]) any_reset = true;
    }

    if (any_active) {
        /* On reset (first frame / intro cut / teleport), pre-settle hair calmly under gravity
           and colliders so the fighter enters the frame already draped at rest instead of
           creeping down from T-pose during the fight intro. */
        if (any_reset) {
            for (unsigned pass = 0u; pass < 30u; ++pass) {
                for (uint32_t i = 0u; i < slot->layer_count; ++i) {
                    if (!layer_reset[i]) continue;
                    McLayer *l = &slot->layers[i];
                    const float *m_target = bone_fwd[l->target_bone];
                    const float grav_y = l->gravity * 0.78f;
                    for (uint32_t n = 0u; n < l->node_count; ++n) {
                        if (!l->nodes[n].is_free) continue;
                        float *p = &l->pos[n * 3u];
                        p[1] += grav_y;
                        const float rs = l->root_stiff[n];
                        if (rs > 0.0f) {
                            float rw[3];
                            xform_point(m_target, l->nodes[n].rest, rw);
                            p[0] += (rw[0] - p[0]) * rs;
                            p[1] += (rw[1] - p[1]) * rs;
                            p[2] += (rw[2] - p[2]) * rs;
                        }
                    }
                    for (unsigned iter = 0u; iter < 3u; ++iter) {
                        solve_layer_constraints(l, false);
                    }
                }
                for (uint32_t k = 0u; k < slot->layer_link_count; ++k) {
                    const McLayerLink *ll = &slot->layer_links[k];
                    if (!layer_reset[ll->layer_a] || !layer_reset[ll->layer_b]) continue;
                    McLayer *la = &slot->layers[ll->layer_a];
                    McLayer *lb = &slot->layers[ll->layer_b];
                    solve_cohesion_pair(&la->pos[(size_t)ll->node_a * 3u], la->nodes[ll->node_a].is_free,
                        &lb->pos[(size_t)ll->node_b * 3u], lb->nodes[ll->node_b].is_free,
                        ll->rest_len, ll->pull_slack, ll->stiff_pull, ll->stiff_push);
                }
                for (uint32_t i = 0u; i < slot->layer_count; ++i) {
                    if (!layer_reset[i]) continue;
                    solve_layer_colliders(&slot->layers[i], bone_fwd, bone_inv, floor_y, true, false);
                }
            }
        }
        for (unsigned iter = 0u; iter < PBD_ITERATIONS; ++iter) {
            const bool last_iter = (iter + 1u == PBD_ITERATIONS);
            for (uint32_t i = 0u; i < slot->layer_count; ++i) {
                if (!layer_active[i] || layer_reset[i]) continue;
                solve_layer_constraints(&slot->layers[i], false);
            }
            for (uint32_t k = 0u; k < slot->layer_link_count; ++k) {
                const McLayerLink *ll = &slot->layer_links[k];
                if (!layer_active[ll->layer_a] || !layer_active[ll->layer_b]) continue;
                if (layer_reset[ll->layer_a] && layer_reset[ll->layer_b]) continue;
                McLayer *la = &slot->layers[ll->layer_a];
                McLayer *lb = &slot->layers[ll->layer_b];
                solve_cohesion_pair(&la->pos[(size_t)ll->node_a * 3u], la->nodes[ll->node_a].is_free,
                    &lb->pos[(size_t)ll->node_b * 3u], lb->nodes[ll->node_b].is_free,
                    ll->rest_len, ll->pull_slack, ll->stiff_pull, ll->stiff_push);
            }
            for (uint32_t i = 0u; i < slot->layer_count; ++i) {
                if (!layer_active[i] || layer_reset[i]) continue;
                solve_layer_colliders(&slot->layers[i], bone_fwd, bone_inv, floor_y, false, last_iter);
            }
        }
    }

    for (uint32_t i = 0u; i < slot->layer_count; ++i) {
        finalize_layer(&slot->layers[i], bone_inv, obj_table, layer_reset[i], layer_active[i]);
    }
}

static void physics_init_hook(void)
{
    const uint32_t slot = kernel_arg(1u);
    const uint32_t phys_table = kernel_arg(2u);
    sub_000587F0();
    if (g_online || slot >= RECOMP_MULTI_CLOTH_SLOTS) return;
    const char *mcl = find_mcl_for_phys(phys_table);
    if (mcl == NULL || !load_mcl_file(slot, mcl)) {
        clear_slot(slot);
    }
}

static void render_task_hook(void)
{
    const unsigned bone_slot = (uint8_t)kernel_arg(1u);
    const unsigned phys_slot = (uint8_t)kernel_arg(2u);
    bool force_reset = false;
    if (!g_online && phys_slot < RECOMP_MULTI_CLOTH_SLOTS && g_slots[phys_slot].layer_count > 0u) {
        force_reset = *recomp_memory(GUEST_PHYSICS_BASE + phys_slot * GUEST_PHYSICS_STRIDE, 1u) == 0xffu;
    }
    sub_0005A740();
    if (g_any_loaded) {
        recomp_multi_cloth_step_slot(bone_slot, phys_slot, force_reset);
    }
}

RecompFunction recomp_multi_cloth_lookup_manual(uint32_t guest_address)
{
    if (g_online) return NULL;
    switch (guest_address) {
    case FN_PHYSICS_INIT: return physics_init_hook;
    case FN_RENDER_TASK: return render_task_hook;
    default: return NULL;
    }
}
