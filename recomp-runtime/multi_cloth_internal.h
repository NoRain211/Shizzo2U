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

enum {
    MC_CHAIN_MAX_NODES = 1024u,
    MC_CHAIN_MAX_LINKS = 8192u,
    MC_CHAIN_MAX_COLLIDERS = 32u,
    MC_CHAIN_MAX_OBJECTS = 32u,
    MC_CHAIN_MAX_SLOT_NODES = 2048u,
    MC_CHAIN_MAX_SLOT_VERTICES = 65536u,
    MC_CHAIN_MAX_SLOT_COLLIDER_WORK = 32768u, /* sum(dynamic nodes * colliders) */
    MC_CHAIN_RATES = 3u, /* a frame takes 2, 4 or 8 steps */
};

typedef struct McChainNode {
    uint16_t parent;   /* 0xffff, or an earlier node */
    uint16_t child;    /* first dynamic child, 0xffff when none (derived) */
    uint16_t root;     /* nearest static ancestor (derived) */
    uint8_t bone;      /* static nodes follow this bone */
    uint8_t dynamic;
    float rest[3];     /* T-pose model space */
    float local[3];    /* static nodes: offset in the bone's frame */
    float keep[MC_CHAIN_RATES]; /* distance from the parent-relative rest pose left after a step */
    float cos_limit;   /* cosine of the largest bend away from that pose */
    float sin_limit;
    float radius;
    uint32_t collide;  /* colliders this node is pushed out of, bit per collider */
    float length;      /* rest distance to the parent (derived) */
} McChainNode;

typedef struct McChainLink {
    uint16_t a;
    uint16_t b;
    float rest_len;
    float pull[MC_CHAIN_RATES]; /* share of the length error a step removes */
} McChainLink;

typedef struct McChainCollider {
    uint8_t bone;
    float p0[3]; /* capsule segment in the bone's frame */
    float p1[3];
    float radius[2]; /* at p0 and p1 */
    float origin[3]; /* the bone in the T-pose */
} McChainCollider;

typedef struct McChainVertex {
    float pos[3]; /* T-pose model space */
    float nrm[3];
    uint16_t node[4];
    float weight[4];
} McChainVertex;

typedef struct McChainObject {
    uint16_t obj;
    uint8_t bone; /* the bone the object is drawn with */
    uint32_t vertex_count;
    McChainVertex *vertices;
    float *room; /* per vertex and collider */
} McChainObject;

typedef struct McChain {
    uint32_t node_count;
    uint32_t link_count;
    uint32_t collider_count;
    uint32_t object_count;
    float gravity;
    float damping[MC_CHAIN_RATES];
    float carry;
    McChainNode *nodes;
    McChainLink *links;
    McChainCollider *colliders;
    McChainObject *objects;
    /* How far from each collider a node, and the middle of its link and of a cross link, must stay. */
    float *room, *mid_room, *link_room;
    uint32_t room_stride; /* colliders, rounded up to a multiple of four */
    uint32_t meets;       /* colliders that any node is pushed out of */
    /* Runtime state: pos/prev are rollback state, frame is derived each step. */
    float *pos;
    float *prev;
    float *frame; /* 9 floats per node, row-vector rotation */
    float *skin;  /* 2 x 12 floats per node (world, then object frame): rotation rows, translation */
    bool initialized;
} McChain;

typedef struct McSlot {
    uint32_t generation;
    bool fitted; /* the skirts' colliders match the body worn, so they need less padding */
    float floor_y; /* the ground under a fitted slot; others find it at the feet */
    uint32_t layer_count;
    uint32_t layer_link_count;
    McLayerLink *layer_links;
    McLayer layers[RECOMP_MULTI_CLOTH_MAX_LAYERS];
    uint32_t chain_count;
    McChain chains[RECOMP_MULTI_CLOTH_MAX_LAYERS];
    float chain_bones[MC_BONE_COUNT][16]; /* where the chains last saw the fighter: rollback state */
} McSlot;

extern McSlot mc_slots[RECOMP_MULTI_CLOTH_SLOTS];
extern bool mc_any_loaded;

/* The solver and its data on plain memory, for any owner of a zeroed McSlot. */
bool mc_load(McSlot *slot, const uint8_t *data, size_t size);
McSlot *mc_clone(const McSlot *slot);
void mc_free(McSlot *slot); /* the slot's contents */
/* One 60 Hz tick on row-vector bone matrices and their inverses. */
void mc_step(McSlot *slot, const float bone_fwd[MC_BONE_COUNT][16], const float bone_inv[MC_BONE_COUNT][16],
    bool force_reset, bool paused);
/* A written vertex's position and normal through `inverse`; false when they are not finite. */
bool mc_vertex(const McLayer *layer, const McWrite *write, const float inverse[16], float out[6]);

void mc_clear_slot(unsigned slot);
bool mc_load_mcl_file(unsigned slot, const char *path);
/* Runs every collider test, as the reference the culled solver must match bit for bit. */
void mc_disable_culling_for_test(bool disable);

/* Guest RAM offset and byte size of a fighter object's 32-byte vertex buffer,
   or false when the object table entry does not hold a valid one. */
bool mc_object_vertex_buffer(uint32_t obj_table, uint16_t obj, uint32_t *vb, uint32_t *vb_bytes);

/* Bone-chain layers (multi_cloth_chain.c). */
bool mc_chain_parse(McSlot *slot, const uint8_t *data, size_t size);
void mc_chain_free(McSlot *slot);
void mc_chain_step(McSlot *slot, const float bone_fwd[MC_BONE_COUNT][16], const float bone_inv[MC_BONE_COUNT][16],
    uint32_t obj_table, float floor_y, bool force_reset, bool paused, bool skin);
size_t mc_chain_state_bytes(const McSlot *slot);
uint8_t *mc_chain_state_save(const McSlot *slot, uint8_t *p);
const uint8_t *mc_chain_state_restore(McSlot *slot, const uint8_t *p);

#endif
