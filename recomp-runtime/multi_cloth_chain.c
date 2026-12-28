/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Bone-chain layers (MCL0 version 2) for converted DOA5 hair, skirts and
   ribbons. Static nodes follow a fighter bone; dynamic nodes are Verlet points
   that keep their rest length to the parent, are pulled toward the
   parent-relative rest pose, stay inside a bend cone and are pushed out of bone
   capsules. Each node gets a rotation from its link direction, and the owned
   objects are linear-blend skinned from those node frames. */
#include "multi_cloth_internal.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

enum {
    CHAIN_HEADER = 32u,
    CHAIN_NODE = 44u,
    CHAIN_LINK = 12u,
    CHAIN_COLLIDER = 48u,
    CHAIN_OBJECT = 8u,
    CHAIN_VERTEX = 36u,
    CHAIN_SETTLE_FRAMES = 24u,
    NO_NODE = 0xffffu,
};

static const float CHAIN_RESET_JUMP = 0.65f; /* meters of bone motion in one frame */
static const float CHAIN_MAX_SPEED = 0.10f;  /* meters per frame */
static const float CHAIN_SKIN_ROOM = 0.006f;   /* meters between drawn cloth and a limb */
static const float CHAIN_STEP_MOTION = 0.03f; /* a limb that moved further in one step could pass through cloth */

/* What a node keeps of its own speed in each of 2, 4 and 8 steps; the rest is its parent's (half, over a frame).
   Without this a wobble grows on its way down a long chain. */
static const float CHAIN_OWN_SPEED[MC_CHAIN_RATES] = { 0.7071f, 0.8409f, 0.9170f };

/* How much of the way back to its largest bend a link goes in each of 2, 4 and 8 steps (a fifth, over a frame).
   All at once, one push at the hip would snap the whole panel below it round. */
static const float CHAIN_UNBEND[MC_CHAIN_RATES] = { 0.1056f, 0.0543f, 0.0275f };

static uint16_t rd_u16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }

static uint32_t rd_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static float rd_f32(const uint8_t *p)
{
    const uint32_t bits = rd_u32(p);
    float v;
    memcpy(&v, &bits, sizeof v);
    return v;
}

static bool rd_vec(const uint8_t *p, float out[3], float limit)
{
    for (unsigned k = 0u; k < 3u; ++k) {
        out[k] = rd_f32(p + 4u * k);
        if (!isfinite(out[k]) || fabsf(out[k]) > limit) return false;
    }
    return true;
}

/* What each of 2, 4 and 8 steps leaves of a value of which a whole frame leaves `keep`. */
static void step_rates(float keep, float out[MC_CHAIN_RATES])
{
    for (unsigned r = 0u; r < MC_CHAIN_RATES; ++r) out[r] = keep = sqrtf(keep);
}

static bool in_range(float v, float lo, float hi) { return isfinite(v) && v >= lo && v <= hi; }

static void free_chain(McChain *c)
{
    for (uint32_t i = 0u; c->objects != NULL && i < c->object_count; ++i) {
        free(c->objects[i].vertices);
        free(c->objects[i].room);
    }
    free(c->room);
    free(c->mid_room);
    free(c->link_room);
    free(c->nodes);
    free(c->links);
    free(c->colliders);
    free(c->objects);
    free(c->pos);
    free(c->prev);
    free(c->frame);
    free(c->skin);
    memset(c, 0, sizeof *c);
}

void mc_chain_free(McSlot *slot)
{
    for (uint32_t i = 0u; i < slot->chain_count; ++i) free_chain(&slot->chains[i]);
    slot->chain_count = 0u;
}

/* A point's distance from a segment's nearest point, which is `t` of the way along it. */
static float segment_distance(const float x[3], const float a[3], const float ab[3], float inv_ab2, float d[3], float *t)
{
    const float ax[3] = { x[0] - a[0], x[1] - a[1], x[2] - a[2] };
    *t = fminf(fmaxf((ax[0] * ab[0] + ax[1] * ab[1] + ax[2] * ab[2]) * inv_ab2, 0.0f), 1.0f);
    for (unsigned k = 0u; k < 3u; ++k) d[k] = ax[k] - ab[k] * *t;
    return d[0] * d[0] + d[1] * d[1] + d[2] * d[2];
}

/* How far a point of the cloth stays from each collider's surface: `margin`, or as close as it rests. Colliders
   not in `mask`, and those that fill up the last four, never touch it. */
static void rest_room(const McChain *c, uint32_t mask, const float rest[3], float margin, float *room)
{
    for (uint32_t i = 0u; i < c->room_stride; ++i) {
        room[i] = -1000.0f;
        if (i >= c->collider_count || (mask >> i & 1u) == 0u) continue;
        const McChainCollider *col = &c->colliders[i];
        const float a[3] = { col->origin[0] + col->p0[0], col->origin[1] + col->p0[1], col->origin[2] + col->p0[2] };
        const float ab[3] = { col->p1[0] - col->p0[0], col->p1[1] - col->p0[1], col->p1[2] - col->p0[2] };
        const float ab2 = ab[0] * ab[0] + ab[1] * ab[1] + ab[2] * ab[2];
        float d[3], t;
        const float dist = sqrtf(segment_distance(rest, a, ab, ab2 > 1e-12f ? 1.0f / ab2 : 0.0f, d, &t));
        room[i] = fminf(margin, dist - col->radius[0] - (col->radius[1] - col->radius[0]) * t);
    }
}

static bool parse_chain(McChain *c, const uint8_t *data, size_t size, size_t *pos_io, uint32_t *slot_nodes,
    uint32_t *slot_vertices, uint32_t *slot_work)
{
    size_t pos = *pos_io;
    if (size - pos < CHAIN_HEADER) return false;
    const uint8_t *h = data + pos;
    c->node_count = rd_u32(h);
    c->link_count = rd_u32(h + 4u);
    c->collider_count = rd_u32(h + 8u);
    c->object_count = rd_u32(h + 12u);
    c->gravity = rd_f32(h + 16u);
    const float damping = rd_f32(h + 20u);
    c->carry = rd_f32(h + 24u);
    pos += CHAIN_HEADER;
    if (c->node_count == 0u || c->node_count > MC_CHAIN_MAX_NODES || c->link_count > MC_CHAIN_MAX_LINKS ||
        c->collider_count > MC_CHAIN_MAX_COLLIDERS || c->object_count > MC_CHAIN_MAX_OBJECTS ||
        rd_u32(h + 28u) != 0u || !in_range(c->gravity, -0.05f, 0.05f) || !in_range(damping, 0.0f, 1.0f) ||
        !in_range(c->carry, 0.0f, 1.0f)) {
        return false;
    }
    step_rates(damping, c->damping);
    *slot_nodes += c->node_count;
    if (*slot_nodes > MC_CHAIN_MAX_SLOT_NODES) return false;
    const size_t fixed = (size_t)c->node_count * CHAIN_NODE + (size_t)c->link_count * CHAIN_LINK +
        (size_t)c->collider_count * CHAIN_COLLIDER;
    if (size - pos < fixed) return false;

    c->nodes = (McChainNode *)calloc(c->node_count, sizeof *c->nodes);
    c->links = c->link_count ? (McChainLink *)calloc(c->link_count, sizeof *c->links) : NULL;
    c->colliders = c->collider_count ? (McChainCollider *)calloc(c->collider_count, sizeof *c->colliders) : NULL;
    c->objects = c->object_count ? (McChainObject *)calloc(c->object_count, sizeof *c->objects) : NULL;
    c->pos = (float *)calloc((size_t)c->node_count * 3u, sizeof(float));
    c->prev = (float *)calloc((size_t)c->node_count * 3u, sizeof(float));
    c->frame = (float *)calloc((size_t)c->node_count * 9u, sizeof(float));
    c->skin = (float *)calloc((size_t)c->node_count * 24u, sizeof(float));
    if (c->nodes == NULL || c->pos == NULL || c->prev == NULL || c->frame == NULL || c->skin == NULL ||
        (c->link_count && c->links == NULL) || (c->collider_count && c->colliders == NULL) ||
        (c->object_count && c->objects == NULL)) {
        return false;
    }

    uint32_t dynamic_count = 0u;
    for (uint32_t i = 0u; i < c->node_count; ++i, pos += CHAIN_NODE) {
        const uint8_t *p = data + pos;
        McChainNode *n = &c->nodes[i];
        n->parent = rd_u16(p);
        n->bone = p[2];
        n->dynamic = (p[3] & 1u) != 0u;
        n->child = NO_NODE;
        const float max_angle = rd_f32(p + 32u);
        const float stiff = rd_f32(p + 28u);
        n->radius = rd_f32(p + 36u);
        n->collide = rd_u32(p + 40u);
        c->meets |= n->collide;
        if ((p[3] & ~1u) != 0u || n->bone >= MC_BONE_COUNT || !rd_vec(p + 4u, n->rest, 10.0f) ||
            !rd_vec(p + 16u, n->local, 10.0f) || !in_range(stiff, 0.0f, 1.0f) ||
            !in_range(max_angle, 0.0f, 3.1f) || !in_range(n->radius, 0.0f, 0.5f)) {
            return false;
        }
        step_rates(1.0f - stiff, n->keep);
        n->cos_limit = cosf(max_angle);
        n->sin_limit = sinf(max_angle);
        if (n->dynamic) {
            /* Parents come first, so one pass from the roots solves a whole tree. */
            if (n->parent >= i) return false;
            const McChainNode *pn = &c->nodes[n->parent];
            const float d[3] = { n->rest[0] - pn->rest[0], n->rest[1] - pn->rest[1], n->rest[2] - pn->rest[2] };
            n->length = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
            if (n->length < 1e-4f) return false;
            n->root = pn->dynamic ? pn->root : n->parent;
            if (c->nodes[n->parent].child == NO_NODE) c->nodes[n->parent].child = (uint16_t)i;
            ++dynamic_count;
        } else {
            if (n->parent != NO_NODE) return false;
            n->root = (uint16_t)i;
        }
    }
    for (uint32_t i = 0u; i < c->link_count; ++i, pos += CHAIN_LINK) {
        const uint8_t *p = data + pos;
        McChainLink *l = &c->links[i];
        l->a = rd_u16(p);
        l->b = rd_u16(p + 2u);
        l->rest_len = rd_f32(p + 4u);
        const float stiff = rd_f32(p + 8u);
        if (l->a >= c->node_count || l->b >= c->node_count || l->a == l->b ||
            !in_range(l->rest_len, 0.0f, 10.0f) || !in_range(stiff, 0.0f, 1.0f)) {
            return false;
        }
        const float loose = 1.0f - stiff; /* the file's stiffness is per third of a frame */
        step_rates(loose * loose * loose, l->pull);
        for (unsigned r = 0u; r < MC_CHAIN_RATES; ++r) l->pull[r] = 1.0f - l->pull[r];
    }
    for (uint32_t i = 0u; i < c->collider_count; ++i, pos += CHAIN_COLLIDER) {
        const uint8_t *p = data + pos;
        McChainCollider *col = &c->colliders[i];
        col->bone = p[0];
        col->radius[0] = rd_f32(p + 28u);
        col->radius[1] = rd_f32(p + 32u);
        if (col->bone >= MC_BONE_COUNT || p[1] != 0u || p[2] != 0u || p[3] != 0u ||
            !rd_vec(p + 4u, col->p0, 10.0f) || !rd_vec(p + 16u, col->p1, 10.0f) || !in_range(col->radius[0], 0.0f, 1.0f) ||
            !in_range(col->radius[1], 0.0f, 1.0f) || !rd_vec(p + 36u, col->origin, 10.0f)) {
            return false;
        }
    }
    if (c->collider_count != 0u) {
        c->room_stride = (c->collider_count + 3u) & ~3u;
        c->room = (float *)malloc((size_t)c->node_count * c->room_stride * sizeof(float));
        c->mid_room = (float *)malloc((size_t)c->node_count * c->room_stride * sizeof(float));
        c->link_room = c->link_count ? (float *)malloc((size_t)c->link_count * c->room_stride * sizeof(float)) : NULL;
        if (c->room == NULL || c->mid_room == NULL || (c->link_count && c->link_room == NULL)) return false;
    }
    for (uint32_t i = 0u; i < c->node_count; ++i) {
        const McChainNode *n = &c->nodes[i];
        const float *up = n->dynamic ? c->nodes[n->parent].rest : n->rest;
        const float middle[3] = { 0.5f * (n->rest[0] + up[0]), 0.5f * (n->rest[1] + up[1]), 0.5f * (n->rest[2] + up[2]) };
        rest_room(c, n->collide, n->rest, n->radius, c->room + (size_t)i * c->room_stride);
        rest_room(c, n->collide, middle, n->radius, c->mid_room + (size_t)i * c->room_stride);
    }
    for (uint32_t i = 0u; i < c->link_count; ++i) {
        const McChainNode *a = &c->nodes[c->links[i].a], *b = &c->nodes[c->links[i].b];
        const float middle[3] = { 0.5f * (a->rest[0] + b->rest[0]), 0.5f * (a->rest[1] + b->rest[1]),
            0.5f * (a->rest[2] + b->rest[2]) };
        rest_room(c, a->collide & b->collide, middle, fminf(a->radius, b->radius),
            c->link_room + (size_t)i * c->room_stride);
    }
    *slot_work += dynamic_count * c->collider_count;
    if (*slot_work > MC_CHAIN_MAX_SLOT_COLLIDER_WORK) return false;

    for (uint32_t oi = 0u; oi < c->object_count; ++oi) {
        if (size - pos < CHAIN_OBJECT) return false;
        const uint8_t *p = data + pos;
        McChainObject *o = &c->objects[oi];
        o->obj = rd_u16(p);
        o->bone = p[2];
        o->vertex_count = rd_u32(p + 4u);
        pos += CHAIN_OBJECT;
        if (o->obj >= MC_MAX_OBJ_INDEX || o->bone >= MC_BONE_COUNT || p[3] != 0u || o->vertex_count == 0u ||
            o->vertex_count > MC_CHAIN_MAX_SLOT_VERTICES) {
            return false;
        }
        *slot_vertices += o->vertex_count;
        if (*slot_vertices > MC_CHAIN_MAX_SLOT_VERTICES || (size - pos) / CHAIN_VERTEX < o->vertex_count) return false;
        o->vertices = (McChainVertex *)malloc((size_t)o->vertex_count * sizeof *o->vertices);
        if (c->collider_count) o->room = (float *)malloc((size_t)o->vertex_count * c->room_stride * sizeof(float));
        if (o->vertices == NULL || (c->collider_count && o->room == NULL)) return false;
        for (uint32_t vi = 0u; vi < o->vertex_count; ++vi, pos += CHAIN_VERTEX) {
            const uint8_t *q = data + pos;
            McChainVertex *v = &o->vertices[vi];
            if (!rd_vec(q, v->pos, 10.0f) || !rd_vec(q + 12u, v->nrm, 2.0f)) return false;
            unsigned total = 0u;
            for (unsigned k = 0u; k < 4u; ++k) {
                v->node[k] = rd_u16(q + 24u + 2u * k);
                total += q[32u + k];
                if (q[32u + k] != 0u && v->node[k] >= c->node_count) return false;
                if (q[32u + k] == 0u) v->node[k] = 0u;
            }
            if (total == 0u) return false;
            uint32_t collide = 0u;
            for (unsigned k = 0u; k < 4u; ++k) {
                v->weight[k] = (float)q[32u + k] / (float)total;
                if (q[32u + k] != 0u) collide |= c->nodes[v->node[k]].collide;
            }
            if (o->room != NULL) rest_room(c, collide, v->pos, CHAIN_SKIN_ROOM, o->room + (size_t)vi * c->room_stride);
        }
    }
    *pos_io = pos;
    return true;
}

bool mc_chain_parse(McSlot *slot, const uint8_t *data, size_t size)
{
    const uint32_t count = rd_u32(data + 8u);
    if (count == 0u || count > RECOMP_MULTI_CLOTH_MAX_LAYERS || rd_u32(data + 12u) != 0u) return false;
    size_t pos = 16u;
    uint32_t nodes = 0u, vertices = 0u, work = 0u;
    for (uint32_t i = 0u; i < count; ++i) {
        slot->chain_count = i + 1u;
        if (!parse_chain(&slot->chains[i], data, size, &pos, &nodes, &vertices, &work)) return false;
    }
    return pos == size;
}

/* Row-vector rotations: out = v * r, r[row * 3 + col]. */
static void rot_apply(const float v[3], const float r[9], float out[3])
{
    const float x = v[0], y = v[1], z = v[2];
    out[0] = x * r[0] + y * r[3] + z * r[6];
    out[1] = x * r[1] + y * r[4] + z * r[7];
    out[2] = x * r[2] + y * r[5] + z * r[8];
}

static void rot_mul(const float a[9], const float b[9], float out[9])
{
    for (unsigned r = 0u; r < 3u; ++r) {
        for (unsigned k = 0u; k < 3u; ++k) {
            out[r * 3u + k] = a[r * 3u] * b[k] + a[r * 3u + 1u] * b[3u + k] + a[r * 3u + 2u] * b[6u + k];
        }
    }
}

static void bone_rot(const float m[16], float r[9])
{
    for (unsigned row = 0u; row < 3u; ++row) {
        for (unsigned k = 0u; k < 3u; ++k) r[row * 3u + k] = m[row * 4u + k];
    }
}

/* Shortest-arc rotation taking unit `a` to unit `b`, so that a * s == b. */
static void swing(const float a[3], const float b[3], float s[9])
{
    const float c = a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    if (c < -0.9999f) {
        memset(s, 0, 9u * sizeof(float));
        s[0] = s[4] = s[8] = 1.0f;
        return;
    }
    const float vx = a[1] * b[2] - a[2] * b[1];
    const float vy = a[2] * b[0] - a[0] * b[2];
    const float vz = a[0] * b[1] - a[1] * b[0];
    const float k = 1.0f / (1.0f + c);
    /* Transpose of the column-vector form c*I + v*v^T*k + [v]x. */
    s[0] = c + vx * vx * k; s[3] = vx * vy * k - vz; s[6] = vx * vz * k + vy;
    s[1] = vx * vy * k + vz; s[4] = c + vy * vy * k; s[7] = vy * vz * k - vx;
    s[2] = vx * vz * k - vy; s[5] = vy * vz * k + vx; s[8] = c + vz * vz * k;
}

static float len3(const float v[3]) { return sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); }

/* Every collider's capsule in the world, by field: a point is tested against four at once. */
typedef struct ChainCapsules {
    uint32_t count; /* a multiple of four */
    float a[3][MC_CHAIN_MAX_COLLIDERS];
    float ab[3][MC_CHAIN_MAX_COLLIDERS];
    float inv_ab2[MC_CHAIN_MAX_COLLIDERS];
    float radius[MC_CHAIN_MAX_COLLIDERS];
    float taper[MC_CHAIN_MAX_COLLIDERS];
} ChainCapsules;

static void place_colliders(const McChain *c, const float bone_fwd[MC_BONE_COUNT][16], ChainCapsules *caps)
{
    memset(caps, 0, sizeof *caps);
    caps->count = c->room_stride;
    for (uint32_t i = 0u; i < c->collider_count; ++i) {
        const McChainCollider *col = &c->colliders[i];
        const float *m = bone_fwd[col->bone];
        float ab2 = 0.0f;
        for (unsigned k = 0u; k < 3u; ++k) {
            const float a = col->p0[0] * m[k] + col->p0[1] * m[4u + k] + col->p0[2] * m[8u + k] + m[12u + k];
            const float b = col->p1[0] * m[k] + col->p1[1] * m[4u + k] + col->p1[2] * m[8u + k] + m[12u + k];
            caps->a[k][i] = a;
            caps->ab[k][i] = b - a;
            ab2 += (b - a) * (b - a);
        }
        caps->inv_ab2[i] = ab2 > 1e-12f ? 1.0f / ab2 : 0.0f;
        caps->radius[i] = col->radius[0];
        caps->taper[i] = col->radius[1] - col->radius[0];
    }
}

static void place_static(McChain *c, const float bone_fwd[MC_BONE_COUNT][16])
{
    for (uint32_t i = 0u; i < c->node_count; ++i) {
        const McChainNode *n = &c->nodes[i];
        if (n->dynamic) continue;
        const float *m = bone_fwd[n->bone];
        float *x = &c->pos[i * 3u];
        float *delta = &c->prev[i * 3u]; /* static nodes keep their last motion here */
        for (unsigned k = 0u; k < 3u; ++k) {
            const float w = n->local[0] * m[k] + n->local[1] * m[4u + k] + n->local[2] * m[8u + k] + m[12u + k];
            delta[k] = w - x[k];
            x[k] = w;
        }
        bone_rot(m, &c->frame[i * 9u]);
    }
}

/* Rest link of node i from its parent, in the parent's current frame. */
static void rest_offset(const McChain *c, uint32_t i, float out[3])
{
    const McChainNode *n = &c->nodes[i];
    const float *pr = c->nodes[n->parent].rest;
    const float d[3] = { n->rest[0] - pr[0], n->rest[1] - pr[1], n->rest[2] - pr[2] };
    rot_apply(d, &c->frame[(size_t)n->parent * 9u], out);
}

static void set_frame(McChain *c, uint32_t i, const float d0[3], const float *x, const float *xp)
{
    const McChainNode *n = &c->nodes[i];
    const float inv = 1.0f / n->length;
    const float a[3] = { d0[0] * inv, d0[1] * inv, d0[2] * inv };
    float u[3] = { x[0] - xp[0], x[1] - xp[1], x[2] - xp[2] };
    const float l = len3(u);
    float s[9];
    if (l > 1e-6f) {
        u[0] /= l; u[1] /= l; u[2] /= l;
        swing(a, u, s);
    } else {
        swing(a, a, s);
    }
    rot_mul(&c->frame[(size_t)n->parent * 9u], s, &c->frame[(size_t)i * 9u]);
}

static void pose_rest(McChain *c)
{
    for (uint32_t i = 0u; i < c->node_count; ++i) {
        const McChainNode *n = &c->nodes[i];
        if (!n->dynamic) continue;
        float d0[3];
        rest_offset(c, i, d0);
        const float *xp = &c->pos[(size_t)n->parent * 3u];
        float *x = &c->pos[(size_t)i * 3u];
        for (unsigned k = 0u; k < 3u; ++k) x[k] = xp[k] + d0[k];
        memcpy(&c->frame[(size_t)i * 9u], &c->frame[(size_t)n->parent * 9u], 9u * sizeof(float));
    }
}

/* True when a point is inside any capsule. Most of the time none is, so this has no branches. */
static bool touches(const ChainCapsules *caps, const float *room, const float x[3])
{
    unsigned any = 0u;
    for (uint32_t i = 0u; i < caps->count; ++i) {
        const float px = x[0] - caps->a[0][i], py = x[1] - caps->a[1][i], pz = x[2] - caps->a[2][i];
        float t = (px * caps->ab[0][i] + py * caps->ab[1][i] + pz * caps->ab[2][i]) * caps->inv_ab2[i];
        t = t < 0.0f ? 0.0f : t;
        t = t > 1.0f ? 1.0f : t;
        const float dx = px - caps->ab[0][i] * t, dy = py - caps->ab[1][i] * t, dz = pz - caps->ab[2][i] * t;
        const float r = caps->radius[i] + caps->taper[i] * t + room[i];
        any |= (unsigned)(r > 0.0f) & (unsigned)(dx * dx + dy * dy + dz * dz < r * r);
    }
    return any != 0u;
}

/* Moves a point out of the capsules, adding up the way it went. */
static bool push_out(const ChainCapsules *caps, const float *room, float x[3], float moved[3])
{
    if (!touches(caps, room, x)) return false;
    for (uint32_t i = 0u; i < caps->count; ++i) {
        const float a[3] = { caps->a[0][i], caps->a[1][i], caps->a[2][i] };
        const float ab[3] = { caps->ab[0][i], caps->ab[1][i], caps->ab[2][i] };
        float d[3], t;
        const float d2 = segment_distance(x, a, ab, caps->inv_ab2[i], d, &t);
        const float r = caps->radius[i] + caps->taper[i] * t + room[i];
        if (r <= 0.0f || d2 >= r * r || d2 <= 1e-12f) continue;
        const float push = r / sqrtf(d2) - 1.0f;
        for (unsigned k = 0u; k < 3u; ++k) {
            x[k] += d[k] * push;
            moved[k] += d[k] * push;
        }
    }
    return true;
}

/* Moves a node and leaves its speed as it was: a limb does not throw the cloth, and pulling the cloth back
   into shape does not make it swing for ever. */
static void shove(McChain *c, uint32_t i, const float moved[3])
{
    for (unsigned k = 0u; k < 3u; ++k) {
        c->pos[(size_t)i * 3u + k] += moved[k];
        c->prev[(size_t)i * 3u + k] += moved[k];
    }
}

/* Cloth between two nodes: what its middle needs, both ends do. */
static bool push_middle(McChain *c, const ChainCapsules *caps, uint32_t a, uint32_t b, const float *room)
{
    const float *pa = &c->pos[(size_t)a * 3u], *pb = &c->pos[(size_t)b * 3u];
    float x[3] = { 0.5f * (pa[0] + pb[0]), 0.5f * (pa[1] + pb[1]), 0.5f * (pa[2] + pb[2]) };
    float moved[3] = { 0.0f, 0.0f, 0.0f };
    if (!push_out(caps, room, x, moved)) return false;
    if (c->nodes[a].dynamic) shove(c, a, moved);
    if (c->nodes[b].dynamic) shove(c, b, moved);
    return true;
}

static void solve_links(McChain *c, unsigned rate, const ChainCapsules *caps)
{
    for (uint32_t li = 0u; li < c->link_count; ++li) {
        const McChainLink *l = &c->links[li];
        const bool fa = c->nodes[l->a].dynamic, fb = c->nodes[l->b].dynamic;
        if (!fa && !fb) continue;
        const float *pa = &c->pos[(size_t)l->a * 3u];
        const float *pb = &c->pos[(size_t)l->b * 3u];
        const float d[3] = { pb[0] - pa[0], pb[1] - pa[1], pb[2] - pa[2] };
        const float dist = len3(d);
        if (dist <= 1e-6f) continue;
        const float diff = (dist - l->rest_len) / dist * l->pull[rate] * (fa && fb ? 0.5f : 1.0f);
        const float ma[3] = { d[0] * diff, d[1] * diff, d[2] * diff }, mb[3] = { -ma[0], -ma[1], -ma[2] };
        if (fa) shove(c, l->a, ma);
        if (fb) shove(c, l->b, mb);
        push_middle(c, caps, l->a, l->b, c->link_room + (size_t)li * c->room_stride);
    }
}

/* One root-to-tip pass: shape pull, bend cone, colliders, length. */
static void solve_chain(McChain *c, unsigned rate, const ChainCapsules *caps)
{
    for (uint32_t i = 0u; i < c->node_count; ++i) {
        const McChainNode *n = &c->nodes[i];
        if (!n->dynamic) continue;
        float d0[3];
        rest_offset(c, i, d0);
        const float *xp = &c->pos[(size_t)n->parent * 3u];
        float *x = &c->pos[(size_t)i * 3u];
        const float pull = 1.0f - n->keep[rate];
        const float back[3] = { (xp[0] + d0[0] - x[0]) * pull, (xp[1] + d0[1] - x[1]) * pull,
            (xp[2] + d0[2] - x[2]) * pull };
        shove(c, i, back);
        const float inv = 1.0f / n->length;
        const float dn[3] = { d0[0] * inv, d0[1] * inv, d0[2] * inv };
        float u[3] = { x[0] - xp[0], x[1] - xp[1], x[2] - xp[2] };
        float l = len3(u);
        if (l > 1e-6f) {
            u[0] /= l; u[1] /= l; u[2] /= l;
        } else {
            memcpy(u, dn, sizeof u);
        }
        const float cs = u[0] * dn[0] + u[1] * dn[1] + u[2] * dn[2];
        if (cs < n->cos_limit) {
            float w[3] = { u[0] - dn[0] * cs, u[1] - dn[1] * cs, u[2] - dn[2] * cs };
            const float wl = len3(w);
            const float side = wl > 1e-6f ? n->sin_limit / wl : 0.0f;
            for (unsigned k = 0u; k < 3u; ++k) {
                u[k] += (dn[k] * n->cos_limit + w[k] * side - u[k]) * CHAIN_UNBEND[rate];
            }
            l = len3(u);
            for (unsigned k = 0u; k < 3u; ++k) u[k] = l > 1e-6f ? u[k] / l : dn[k];
        }
        for (unsigned k = 0u; k < 3u; ++k) x[k] = xp[k] + u[k] * n->length;

        const float *room = c->room + (size_t)i * c->room_stride;
        float moved[3] = { 0.0f, 0.0f, 0.0f };
        const float at[3] = { x[0], x[1], x[2] };
        bool hit = push_out(caps, room, x, moved);
        if (hit) {
            memcpy(x, at, sizeof at);
            shove(c, i, moved);
        }
        hit |= push_middle(c, caps, n->parent, i, c->mid_room + (size_t)i * c->room_stride);
        if (hit) {
            const float v[3] = { x[0] - xp[0], x[1] - xp[1], x[2] - xp[2] };
            l = len3(v);
            if (l > 1e-6f) {
                for (unsigned k = 0u; k < 3u; ++k) x[k] = xp[k] + v[k] * (n->length / l);
            }
            /* Rather a little long until the next step than through the leg. */
            push_out(caps, room, x, moved);
        }
        set_frame(c, i, d0, x, xp);
    }
}

static void update_frames(McChain *c)
{
    for (uint32_t i = 0u; i < c->node_count; ++i) {
        const McChainNode *n = &c->nodes[i];
        if (!n->dynamic) continue;
        float d0[3];
        rest_offset(c, i, d0);
        set_frame(c, i, d0, &c->pos[(size_t)i * 3u], &c->pos[(size_t)n->parent * 3u]);
    }
}

static void integrate(McChain *c, unsigned rate, bool carry)
{
    const float gravity = c->gravity / (float)(4u << (2u * rate)); /* per step squared */
    for (uint32_t i = 0u; i < c->node_count; ++i) {
        const McChainNode *n = &c->nodes[i];
        if (!n->dynamic) continue;
        float *x = &c->pos[(size_t)i * 3u];
        float *pr = &c->prev[(size_t)i * 3u];
        if (carry) {
            const float *delta = &c->prev[(size_t)n->root * 3u];
            for (unsigned k = 0u; k < 3u; ++k) {
                x[k] += delta[k] * c->carry;
                pr[k] += delta[k] * c->carry;
            }
        }
        const float *xp = &c->pos[(size_t)n->parent * 3u], *pp = &c->prev[(size_t)n->parent * 3u];
        const float own = CHAIN_OWN_SPEED[rate], other = c->nodes[n->parent].dynamic ? 1.0f - own : 0.0f;
        for (unsigned k = 0u; k < 3u; ++k) {
            const float v = ((x[k] - pr[k]) * own + (xp[k] - pp[k]) * other) * c->damping[rate];
            pr[k] = x[k];
            x[k] += v;
        }
        x[1] += gravity;
    }
}

static void finish_step(McChain *c, unsigned rate, float floor_y)
{
    const float max_speed = CHAIN_MAX_SPEED / (float)(2u << rate);
    for (uint32_t i = 0u; i < c->node_count; ++i) {
        const McChainNode *n = &c->nodes[i];
        if (!n->dynamic) continue;
        float *x = &c->pos[(size_t)i * 3u];
        float *pr = &c->prev[(size_t)i * 3u];
        const float lo = floor_y + n->radius;
        if (x[1] < lo) {
            pr[1] += lo - x[1];
            x[1] = lo;
        }
        const float v[3] = { x[0] - pr[0], x[1] - pr[1], x[2] - pr[2] };
        const float speed = len3(v);
        if (speed > max_speed) {
            const float s = max_speed / speed;
            for (unsigned k = 0u; k < 3u; ++k) pr[k] = x[k] - v[k] * s;
        }
    }
}

static bool chain_finite(const McChain *c)
{
    for (uint32_t i = 0u; i < c->node_count * 3u; ++i) {
        if (!isfinite(c->pos[i]) || !isfinite(c->prev[i])) return false;
    }
    return true;
}

static void skin_objects(McChain *c, const float bone_fwd[MC_BONE_COUNT][16], const float bone_inv[MC_BONE_COUNT][16],
    uint32_t obj_table)
{
    for (uint32_t i = 0u; i < c->node_count; ++i) {
        const McChainNode *n = &c->nodes[i];
        const uint32_t src = n->dynamic && n->child != NO_NODE ? n->child : i;
        float *s = &c->skin[(size_t)i * 12u];
        memcpy(s, &c->frame[(size_t)src * 9u], 9u * sizeof(float));
        float rr[3];
        rot_apply(n->rest, s, rr);
        for (unsigned k = 0u; k < 3u; ++k) s[9u + k] = c->pos[(size_t)i * 3u + k] - rr[k];
    }
    for (uint32_t oi = 0u; oi < c->object_count; ++oi) {
        const McChainObject *o = &c->objects[oi];
        uint32_t vb = 0u, vb_bytes = 0u;
        if (!mc_object_vertex_buffer(obj_table, o->obj, &vb, &vb_bytes)) continue;
        const size_t bytes = (size_t)o->vertex_count * 32u;
        if (bytes > vb_bytes || vb > RECOMP_XBOX_RAM_SIZE - bytes) continue;
        float *dst = (float *)(void *)recomp_memory(vb, bytes);
        /* Node transforms straight into the object's bone frame. */
        const float *m = bone_inv[o->bone];
        float m3[9];
        bone_rot(m, m3);
        ChainCapsules caps;
        place_colliders(c, bone_fwd, &caps);
        for (uint32_t i = 0u; i < c->collider_count; ++i) {
            const float a[3] = { caps.a[0][i], caps.a[1][i], caps.a[2][i] };
            const float ab[3] = { caps.ab[0][i], caps.ab[1][i], caps.ab[2][i] };
            float p[3], q[3];
            rot_apply(a, m3, p);
            rot_apply(ab, m3, q);
            for (unsigned k = 0u; k < 3u; ++k) {
                caps.a[k][i] = p[k] + m[12u + k];
                caps.ab[k][i] = q[k];
            }
        }
        float *obj_skin = c->skin + (size_t)c->node_count * 12u;
        for (uint32_t i = 0u; i < c->node_count; ++i) {
            const float *s = &c->skin[(size_t)i * 12u];
            float *t = &obj_skin[(size_t)i * 12u];
            rot_mul(s, m3, t);
            rot_apply(s + 9u, m3, t + 9u);
            for (unsigned k = 0u; k < 3u; ++k) t[9u + k] += m[12u + k];
        }
        for (uint32_t vi = 0u; vi < o->vertex_count; ++vi, dst += 8) {
            const McChainVertex *v = &o->vertices[vi];
            float lp[3] = { 0.0f, 0.0f, 0.0f }, ln[3] = { 0.0f, 0.0f, 0.0f };
            for (unsigned k = 0u; k < 4u; ++k) {
                const float w = v->weight[k];
                if (w == 0.0f) continue;
                const float *t = &obj_skin[(size_t)v->node[k] * 12u];
                float a[3], b[3];
                rot_apply(v->pos, t, a);
                rot_apply(v->nrm, t, b);
                for (unsigned j = 0u; j < 3u; ++j) {
                    lp[j] += (a[j] + t[9u + j]) * w;
                    ln[j] += b[j] * w;
                }
            }
            float moved[3] = { 0.0f, 0.0f, 0.0f };
            push_out(&caps, o->room + (size_t)vi * c->room_stride, lp, moved);
            const float nl = len3(ln);
            if (!(nl > 1e-12f) || !isfinite(lp[0]) || !isfinite(lp[1]) || !isfinite(lp[2])) continue;
            dst[0] = lp[0]; dst[1] = lp[1]; dst[2] = lp[2];
            dst[3] = ln[0] / nl; dst[4] = ln[1] / nl; dst[5] = ln[2] / nl;
        }
    }
}

/* The furthest a static node is from where these bones put it. */
static float static_jump(const McChain *c, const float bone_fwd[MC_BONE_COUNT][16])
{
    float most = 0.0f;
    for (uint32_t i = 0u; i < c->node_count; ++i) {
        const McChainNode *n = &c->nodes[i];
        if (n->dynamic) continue;
        const float *m = bone_fwd[n->bone], *x = &c->pos[(size_t)i * 3u];
        float d[3];
        for (unsigned k = 0u; k < 3u; ++k) {
            d[k] = n->local[0] * m[k] + n->local[1] * m[4u + k] + n->local[2] * m[8u + k] + m[12u + k] - x[k];
        }
        const float jump = len3(d);
        if (!(jump <= most)) most = jump; /* NaN also counts as a jump */
    }
    return most;
}

/* A bone part of the way between two poses. */
static void blend_bone(const float from[16], const float to[16], float t, float out[16])
{
    for (unsigned k = 0u; k < 16u; ++k) out[k] = from[k] + (to[k] - from[k]) * t;
    float *a = out, *b = out + 4, *c = out + 8;
    const float la = len3(a), side = c[0] * (a[1] * b[2] - a[2] * b[1]) + c[1] * (a[2] * b[0] - a[0] * b[2]) +
        c[2] * (a[0] * b[1] - a[1] * b[0]);
    if (la > 0.1f) {
        for (unsigned k = 0u; k < 3u; ++k) a[k] /= la;
        const float ab = a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
        for (unsigned k = 0u; k < 3u; ++k) b[k] -= a[k] * ab;
        const float lb = len3(b);
        if (lb > 0.1f && fabsf(side) > 0.01f) {
            for (unsigned k = 0u; k < 3u; ++k) b[k] /= lb;
            const float s = side < 0.0f ? -1.0f : 1.0f;
            c[0] = (a[1] * b[2] - a[2] * b[1]) * s;
            c[1] = (a[2] * b[0] - a[0] * b[2]) * s;
            c[2] = (a[0] * b[1] - a[1] * b[0]) * s;
            return;
        }
    }
    memcpy(out, to, 12u * sizeof(float)); /* turned about half way round: no way between */
}

/* Rescales the dynamic nodes' last motion, which is per frame between frames. */
static void scale_speed(McChain *c, float scale)
{
    for (uint32_t i = 0u; i < c->node_count; ++i) {
        if (!c->nodes[i].dynamic) continue;
        const float *x = &c->pos[(size_t)i * 3u];
        float *pr = &c->prev[(size_t)i * 3u];
        for (unsigned k = 0u; k < 3u; ++k) pr[k] = x[k] - (x[k] - pr[k]) * scale;
    }
}

static void solve_step(McChain *c, unsigned rate, const ChainCapsules *caps, float floor_y, bool carry)
{
    integrate(c, rate, carry);
    solve_links(c, rate, caps);
    solve_chain(c, rate, caps);
    finish_step(c, rate, floor_y);
}

static void reset_chain(McChain *c, const float bone_fwd[MC_BONE_COUNT][16], float floor_y)
{
    ChainCapsules caps;
    place_colliders(c, bone_fwd, &caps);
    place_static(c, bone_fwd);
    for (uint32_t i = 0u; i < c->node_count; ++i) {
        if (!c->nodes[i].dynamic) memset(&c->prev[(size_t)i * 3u], 0, 3u * sizeof(float));
    }
    pose_rest(c);
    for (uint32_t i = 0u; i < c->node_count; ++i) {
        if (c->nodes[i].dynamic) memcpy(&c->prev[(size_t)i * 3u], &c->pos[(size_t)i * 3u], 3u * sizeof(float));
    }
    /* Let the chains hang before the first visible frame. */
    for (unsigned s = 0u; s < 2u * CHAIN_SETTLE_FRAMES; ++s) solve_step(c, 0u, &caps, floor_y, false);
    for (uint32_t i = 0u; i < c->node_count; ++i) {
        if (c->nodes[i].dynamic) memcpy(&c->prev[(size_t)i * 3u], &c->pos[(size_t)i * 3u], 3u * sizeof(float));
    }
    c->initialized = true;
}

/* The longest way that any end of the colliders this cloth meets goes between two poses. */
static float collider_motion(const McChain *c, const float from[MC_BONE_COUNT][16], const float to[MC_BONE_COUNT][16])
{
    float most = 0.0f;
    for (uint32_t i = 0u; i < c->collider_count; ++i) {
        const McChainCollider *col = &c->colliders[i];
        const float *f = from[col->bone], *g = to[col->bone];
        if ((c->meets >> i & 1u) == 0u) continue;
        for (unsigned end = 0u; end < 2u; ++end) {
            const float *p = end ? col->p1 : col->p0;
            float d[3];
            for (unsigned k = 0u; k < 3u; ++k) {
                d[k] = p[0] * (g[k] - f[k]) + p[1] * (g[4u + k] - f[4u + k]) + p[2] * (g[8u + k] - f[8u + k]) +
                    g[12u + k] - f[12u + k];
            }
            most = fmaxf(most, len3(d));
        }
    }
    return most;
}

/* One frame. The fighter moves through it in small steps, so that no limb jumps through the cloth. */
static void move_chain(McChain *c, const float from[MC_BONE_COUNT][16], const float to[MC_BONE_COUNT][16], float floor_y)
{
    const float motion = collider_motion(c, from, to);
    const unsigned rate = motion <= 2.0f * CHAIN_STEP_MOTION ? 0u : motion <= 4.0f * CHAIN_STEP_MOTION ? 1u : 2u;
    const unsigned steps = 2u << rate;
    scale_speed(c, 1.0f / (float)steps);
    for (unsigned s = 1u; s <= steps; ++s) {
        float bones[MC_BONE_COUNT][16];
        ChainCapsules caps;
        if (s == steps) {
            memcpy(bones, to, sizeof bones);
        } else {
            for (unsigned b = 0u; b < MC_BONE_COUNT; ++b) blend_bone(from[b], to[b], (float)s / (float)steps, bones[b]);
        }
        place_colliders(c, (const float (*)[16])bones, &caps);
        place_static(c, (const float (*)[16])bones);
        solve_step(c, rate, &caps, floor_y, true);
    }
    scale_speed(c, (float)steps);
}

void mc_chain_step(McSlot *slot, const float bone_fwd[MC_BONE_COUNT][16], const float bone_inv[MC_BONE_COUNT][16],
    uint32_t obj_table, float floor_y, bool force_reset, bool paused, bool skin)
{
    /* Knockdowns lift both feet: keep the floor under the lowest body joint too. */
    const float body_y = fminf(bone_fwd[0][13], fminf(bone_fwd[1][13], bone_fwd[2][13]));
    floor_y = fminf(floor_y, body_y - 0.10f);
    for (uint32_t ci = 0u; ci < slot->chain_count; ++ci) {
        McChain *c = &slot->chains[ci];
        if (force_reset || !c->initialized || !(static_jump(c, bone_fwd) <= CHAIN_RESET_JUMP)) {
            reset_chain(c, bone_fwd, floor_y);
        } else if (paused) {
            place_static(c, bone_fwd);
        } else {
            move_chain(c, (const float (*)[16])slot->chain_bones, bone_fwd, floor_y);
        }
        if (!chain_finite(c)) {
            c->initialized = false;
        } else if (skin) {
            update_frames(c);
            skin_objects(c, bone_fwd, bone_inv, obj_table);
        }
    }
    memcpy(slot->chain_bones, bone_fwd, sizeof slot->chain_bones);
}

size_t mc_chain_state_bytes(const McSlot *slot)
{
    size_t total = slot->chain_count != 0u ? sizeof slot->chain_bones : 0u;
    for (uint32_t i = 0u; i < slot->chain_count; ++i) {
        total += 4u + (size_t)slot->chains[i].node_count * 6u * sizeof(float);
    }
    return total;
}

uint8_t *mc_chain_state_save(const McSlot *slot, uint8_t *p)
{
    if (slot->chain_count == 0u) return p;
    memcpy(p, slot->chain_bones, sizeof slot->chain_bones); p += sizeof slot->chain_bones;
    for (uint32_t i = 0u; i < slot->chain_count; ++i) {
        const McChain *c = &slot->chains[i];
        const uint32_t init_flag = c->initialized ? 1u : 0u;
        const size_t bytes = (size_t)c->node_count * 3u * sizeof(float);
        memcpy(p, &init_flag, 4u); p += 4u;
        memcpy(p, c->pos, bytes); p += bytes;
        memcpy(p, c->prev, bytes); p += bytes;
    }
    return p;
}

const uint8_t *mc_chain_state_restore(McSlot *slot, const uint8_t *p)
{
    if (slot->chain_count == 0u) return p;
    memcpy(slot->chain_bones, p, sizeof slot->chain_bones); p += sizeof slot->chain_bones;
    for (uint32_t i = 0u; i < slot->chain_count; ++i) {
        McChain *c = &slot->chains[i];
        uint32_t init_flag = 0u;
        const size_t bytes = (size_t)c->node_count * 3u * sizeof(float);
        memcpy(&init_flag, p, 4u); p += 4u;
        c->initialized = init_flag != 0u;
        memcpy(c->pos, p, bytes); p += bytes;
        memcpy(c->prev, p, bytes); p += bytes;
    }
    return p;
}
