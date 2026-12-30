/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef RECOMP_MULTI_CLOTH_INTERNAL_H
#define RECOMP_MULTI_CLOTH_INTERNAL_H

#include "multi_cloth.h"

enum {
    MC_BONE_COUNT = 32u,
    MC_MAX_OBJ_INDEX = 128u, /* 512-byte fighter object table holds 128 pointers */
    MC_COLLIDER_CAPSULE = 1u,
    MC_COLLIDER_SPHERE = 2u,
    MC_COLLIDER_ELLIPSOID = 4u,
    MC_COLLIDER_OBB = 8u,
    MC_MAX_NODES_PER_LAYER = 4096u,
    MC_MAX_LAYER_COLLIDERS = 128u,
    MC_MAX_ITEMS_PER_ARRAY = 65536u,
    MC_MAX_SLOT_COLLIDER_WORK = 250000u, /* sum(free_nodes * colliders) across layers */
    MC_MAX_SLOT_EDGES = 65536u, /* sum(edges + thread_links + cohesions + layer_links) across layers */
};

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
} McTri;

typedef struct McWrite {
    uint16_t obj;
    uint16_t node;
    uint32_t vb_offset;
} McWrite;

typedef struct McCollider {
    uint8_t type;
    uint8_t bone;
    float p0[3];
    float p1[3];
    float p2[3];
    float radius;
    float obb_x[3];
    float obb_y[3];
    float obb_z[3];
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
    float rest_len;
    float stiff_pull;
} McLayerLink;

typedef struct McLayer {
    uint8_t target_bone;
    uint32_t node_count;
    uint32_t pin_count;
    uint32_t edge_count;
    uint32_t thread_link_count;
    uint32_t tri_count;
    uint32_t write_count;
    uint32_t collider_count;
    uint32_t cohesion_count;
    uint32_t free_node_count;
    float gravity;
    float damping;
    float stiff_struct;
    float stiff_shear;
    float stiff_bend;

    McNode *nodes;
    McPin *pins;
    McEdge *edges;
    McThreadLink *thread_links;
    McTri *tris;
    McWrite *writes;
    McCollider *colliders;
    McCohesion *cohesions;
    uint16_t *free_nodes;

    /* Runtime world-space state (3 floats per node). */
    float *pos;
    float *prev;
    float *norm;
    float *root_stiff;
    float last_anchor[3];
    bool initialized;
} McLayer;

typedef struct McSlot {
    uint32_t generation;
    uint32_t layer_count;
    uint32_t layer_link_count;
    McLayerLink *layer_links;
    McLayer layers[RECOMP_MULTI_CLOTH_MAX_LAYERS];
} McSlot;

extern McSlot mc_slots[RECOMP_MULTI_CLOTH_SLOTS];
extern bool mc_any_loaded;

void mc_clear_slot(unsigned slot);
bool mc_load_mcl_file(unsigned slot, const char *path);
/* Runs every collider test, as the reference the culled solver must match bit for bit. */
void mc_disable_culling_for_test(bool disable);

#endif
