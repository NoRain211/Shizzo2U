/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Synthetic unit tests for cross-character DOAXBV swimsuit refitting
   (no game data). Verifies UV-landmark RBF warping, normal Jacobian transform,
   skin clearance preservation, multi-bone offset rebinding, chain/skirt/collider
   warping, exact-fit identity shortcut, warp cache reuse, and live posing. */
#include "suit_refit.h"
#include "costume_asset.h"
#include "costume_pose.h"
#include "d3d_draw_model.h"
#include "multi_cloth_internal.h"
#include "suit_recipe.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

typedef struct Vtx1 {
    float x, y, z;
    float nx, ny, nz;
    float u, v;
} Vtx1;

typedef struct Vtx2 {
    float x, y, z;
    float w0;
    float nx, ny, nz;
    float u, v;
} Vtx2;

static RecompCostumePart make_rigid_part(float rx, float rz, float y0, float y1,
    uint32_t bone, int32_t tex, uint32_t flags, float clearance, const float offset_t[3])
{
    enum { NU = 9, NV = 5 };
    RecompCostumePart p;
    memset(&p, 0, sizeof p);
    p.stride = sizeof(Vtx1);
    p.fvf = 0x112u; /* XYZ | NORMAL | TEX1 */
    p.primitive = RECOMP_D3D_PT_TRIANGLELIST;
    p.vertex_count = NU * NV;
    p.index_count = (NU - 1) * (NV - 1) * 6;
    p.texture = tex;
    p.flags = flags;
    p.world_count = 1u;
    p.bones[0] = bone;
    p.offsets[0][0] = p.offsets[0][5] = p.offsets[0][10] = p.offsets[0][15] = 1.0f;
    if (offset_t) { p.offsets[0][12] = offset_t[0]; p.offsets[0][13] = offset_t[1]; p.offsets[0][14] = offset_t[2]; }
    p.has_material = true;
    p.material[0] = p.material[1] = p.material[2] = p.material[3] = 1.0f;
    p.material[4] = p.material[5] = p.material[6] = p.material[7] = 1.0f;

    Vtx1 *verts = calloc(p.vertex_count, sizeof *verts);
    uint16_t *idx = calloc(p.index_count, sizeof *idx);
    p.vertices = (uint8_t *)verts;
    p.indices = idx;
    p.skinned = calloc((size_t)p.vertex_count * 8u, sizeof(float));

    const float pi = 3.14159265f;
    for (int iv = 0; iv < NV; ++iv) {
        const float tv = (float)iv / (float)(NV - 1);
        const float y = y0 + tv * (y1 - y0);
        for (int iu = 0; iu < NU; ++iu) {
            const float tu = (float)iu / (float)(NU - 1);
            const float ang = -0.45f * pi + tu * 0.90f * pi;
            const float sn = sinf(ang), cs = cosf(ang);
            float nx = sn / rx, nz = cs / rz;
            const float nl = sqrtf(nx * nx + nz * nz);
            nx /= nl; nz /= nl;
            Vtx1 *v = &verts[iv * NU + iu];
            v->x = rx * sn + clearance * nx;
            v->y = y;
            v->z = rz * cs + clearance * nz;
            v->nx = nx; v->ny = 0.0f; v->nz = nz;
            v->u = 0.1f + 0.8f * tu;
            v->v = 0.1f + 0.8f * tv;
        }
    }
    uint32_t at = 0u;
    for (int iv = 0; iv < NV - 1; ++iv) {
        for (int iu = 0; iu < NU - 1; ++iu) {
            const uint16_t a = (uint16_t)(iv * NU + iu);
            const uint16_t b = (uint16_t)(a + 1u);
            const uint16_t c = (uint16_t)(a + NU);
            const uint16_t d = (uint16_t)(c + 1u);
            idx[at++] = a; idx[at++] = b; idx[at++] = d;
            idx[at++] = a; idx[at++] = d; idx[at++] = c;
        }
    }
    return p;
}

typedef struct OutBuf { uint8_t *p; size_t n, cap; } OutBuf;
static void buf_put(OutBuf *b, const void *d, size_t n)
{
    if (b->n + n > b->cap) { b->cap = (b->n + n) * 2u + 64u; b->p = realloc(b->p, b->cap); }
    memcpy(b->p + b->n, d, n); b->n += n;
}
static void buf_u32(OutBuf *b, uint32_t v) { buf_put(b, &v, 4u); }
static void buf_f32(OutBuf *b, float v) { buf_put(b, &v, 4u); }

enum { CLOTH_AT = 27 }; /* half way up her front, clear of the floor under her */

/* One MULTI_CLOTH layer: two vertices, the first pinned, of a part modelled on bone 0. */
static OutBuf serialize_cloth(const RecompCostumeAsset *a, uint32_t part)
{
    const Vtx2 *v = (const Vtx2 *)a->parts[part].vertices + CLOTH_AT;
    OutBuf b = {0};
    buf_put(&b, "MCL0", 4u); buf_u32(&b, 1u); buf_u32(&b, 1u); buf_u32(&b, 0u);
    buf_u32(&b, 0u); /* bone 0 */
    const uint32_t counts[7] = {2u, 1u, 1u, 0u, 0u, 2u, 0u};
    buf_put(&b, counts, sizeof counts);
    const float solver[6] = {-0.003f, 0.88f, 0.95f, 0.5f, 0.2f, 0.25f};
    buf_put(&b, solver, sizeof solver);
    for (uint32_t i = 0; i < 2u; ++i) { buf_put(&b, &v[i].x, 12u); buf_u32(&b, i); }
    buf_u32(&b, 0u); buf_put(&b, &v[0].x, 12u);
    const float across[3] = {v[1].x - v[0].x, v[1].y - v[0].y, v[1].z - v[0].z};
    buf_u32(&b, 1u << 16); buf_u32(&b, 0u);
    buf_f32(&b, sqrtf(across[0] * across[0] + across[1] * across[1] + across[2] * across[2]));
    for (uint32_t i = 0; i < 2u; ++i) { buf_u32(&b, part | i << 16); buf_u32(&b, (CLOTH_AT + i) * 32u); }
    return b;
}

static OutBuf serialize_dxc1(const RecompCostumeAsset *a, const OutBuf *cloth)
{
    OutBuf b = {0};
    bool has_breast = false;
    for (uint32_t i = 0; i < a->part_count; ++i)
        if (a->parts[i].breast_morph_count) has_breast = true;
    buf_put(&b, "DXC1", 4u);
    buf_u32(&b, has_breast ? 12u : (cloth ? 11u : 7u));
    buf_u32(&b, a->relative_count);
    buf_u32(&b, a->texture_count);
    buf_u32(&b, a->part_count);
    for (uint32_t i = 0; i < a->relative_count; ++i) {
        buf_u32(&b, a->relative_bone[i]);
        buf_u32(&b, a->relative_parent[i]);
        buf_put(&b, a->relative[i], 64u);
    }
    buf_u32(&b, a->hierarchy_count);
    for (uint32_t i = 0; i < a->hierarchy_count; ++i) {
        buf_u32(&b, a->hierarchy_bone[i]);
        buf_u32(&b, a->hierarchy_parent[i]);
        buf_put(&b, a->hierarchy_offset[i], 12u);
    }
    for (uint32_t i = 0; i < a->texture_count; ++i) {
        const RecompCostumeTexture *t = &a->textures[i];
        uint32_t h[9] = {t->desc.format_byte, t->desc.width, t->desc.height, t->desc.mip_levels,
            t->desc.bits_per_pixel, t->desc.linear ? 1u : 0u, t->desc.pitch, t->byte_count, t->palette_count};
        buf_put(&b, h, sizeof h);
        buf_put(&b, t->bytes, t->byte_count);
        if (t->palette_count) buf_put(&b, t->palette, t->palette_count);
    }
    for (uint32_t i = 0; i < a->part_count; ++i) {
        const RecompCostumePart *p = &a->parts[i];
        uint32_t h[8] = {p->stride, p->fvf, p->primitive, p->vertex_count, p->index_count,
            (uint32_t)p->texture, (p->flags & ~4u) | (p->breast_morph_count ? 32u : 0u), p->world_count};
        buf_put(&b, h, sizeof h);
        for (uint32_t w = 0; w < p->world_count; ++w) {
            buf_u32(&b, p->bones[w]);
            buf_put(&b, p->offsets[w], 64u);
        }
        buf_u32(&b, p->has_material ? 1u : 0u);
        buf_put(&b, p->material, sizeof p->material);
        uint32_t alpha[3] = {p->alpha_test ? 1u : 0u, p->alpha_func, p->alpha_ref};
        buf_put(&b, alpha, sizeof alpha);
        if (has_breast && p->breast_morph_count) {
            float scale = 0.0f;
            for (uint32_t m = 0; m < p->breast_morph_count; ++m)
                for (unsigned t = 0; t < 6u; ++t)
                    for (unsigned c = 0; c < 3u; ++c)
                        if (fabsf(p->breast_morph[m].delta[t][c]) > scale)
                            scale = fabsf(p->breast_morph[m].delta[t][c]);
            if (scale < 1e-6f) scale = 1e-4f;
            buf_f32(&b, scale);
            buf_u32(&b, p->breast_morph_count);
            for (uint32_t m = 0; m < p->breast_morph_count; ++m) {
                buf_u32(&b, p->breast_morph[m].vertex);
                int16_t q[18];
                for (unsigned t = 0; t < 6u; ++t)
                    for (unsigned c = 0; c < 3u; ++c) {
                        const float v = roundf(p->breast_morph[m].delta[t][c] * (32767.0f / scale));
                        q[t * 3u + c] = (int16_t)(v < -32767.0f ? -32767.0f : (v > 32767.0f ? 32767.0f : v));
                    }
                buf_put(&b, q, sizeof q);
            }
        }
        buf_put(&b, p->vertices, (size_t)p->vertex_count * p->stride);
        buf_put(&b, p->indices, (size_t)p->index_count * 2u);
    }
    /* Empty v7 tail: 0 joints, 0 hands, 2 unfitted legs, 0 leg parts. */
    uint8_t tail[8 + 2 * 68 + 4] = {0};
    buf_put(&b, tail, sizeof tail);
    if (cloth) {
        buf_u32(&b, 0u); /* no skirts */
        buf_u32(&b, a->chain_count);
        for (uint32_t i = 0; i < a->chain_count; ++i) {
            buf_put(&b, &a->chains[i].shape, sizeof a->chains[i].shape);
            buf_u32(&b, a->chains[i].ref_count);
            buf_put(&b, a->chains[i].ref, a->chains[i].ref_count * sizeof *a->chains[i].ref);
        }
        buf_u32(&b, (uint32_t)cloth->n);
        buf_put(&b, cloth->p, cloth->n);
        buf_u32(&b, 1u); buf_u32(&b, 0u); /* the first chain is a rope */
        buf_put(&b, &a->chains[0].rope, sizeof a->chains[0].rope);
    } else if (has_breast) {
        buf_u32(&b, 0u); /* skirts */
        buf_u32(&b, 0u); /* chains */
        buf_u32(&b, 0u); /* cloth */
        buf_u32(&b, 0u); /* ropes */
    }
    return b;
}

static void set_trans(float m[16], float x, float y, float z)
{
    memset(m, 0, 16 * sizeof(float));
    m[0] = m[5] = m[10] = m[15] = 1.0f;
    m[12] = x; m[13] = y; m[14] = z;
}

static RecompCostumeTexture make_tex(uint32_t seed)
{
    RecompCostumeTexture t;
    memset(&t, 0, sizeof t);
    t.desc.format_byte = 0x06u;
    t.desc.width = 4u;
    t.desc.height = 4u;
    t.desc.mip_levels = 1u;
    t.desc.bits_per_pixel = 32u;
    t.byte_count = 64u;
    t.bytes = calloc(64u, 1u);
    if (t.bytes) t.bytes[0] = (uint8_t)seed;
    return t;
}

/* Builds a synthetic parametric cylinder torso (front z > 0, back z < 0)
   with exact shared UVs across different radius/height scales. */
static RecompCostumePart make_torso_part(float rx, float rz, float y0, float y1,
    float bone0_y, float bone23_y, bool front, int32_t tex, uint32_t flags, float clearance)
{
    enum { NU = 9, NV = 7 };
    RecompCostumePart p;
    memset(&p, 0, sizeof p);
    p.stride = sizeof(Vtx2);
    p.fvf = 0x116u; /* XYZB1 | NORMAL | TEX1 */
    p.primitive = RECOMP_D3D_PT_TRIANGLELIST;
    p.vertex_count = NU * NV;
    p.index_count = (NU - 1) * (NV - 1) * 6;
    p.texture = tex;
    p.flags = flags;
    p.world_count = 2u;
    p.bones[0] = 0u;
    p.bones[1] = 23u;
    set_trans(p.offsets[0], 0.0f, 0.0f, 0.0f);
    set_trans(p.offsets[1], 0.0f, bone0_y - bone23_y, 0.0f);
    p.has_material = true;
    p.material[0] = p.material[1] = p.material[2] = p.material[3] = 1.0f;
    p.material[4] = p.material[5] = p.material[6] = p.material[7] = 1.0f;

    Vtx2 *verts = calloc(p.vertex_count, sizeof *verts);
    uint16_t *idx = calloc(p.index_count, sizeof *idx);
    p.vertices = (uint8_t *)verts;
    p.indices = idx;
    p.skinned = calloc((size_t)p.vertex_count * 8u, sizeof(float));

    const float pi = 3.14159265f;
    for (int iv = 0; iv < NV; ++iv) {
        const float tv = (float)iv / (float)(NV - 1);
        const float y_world = y0 + tv * (y1 - y0);
        for (int iu = 0; iu < NU; ++iu) {
            const float tu = (float)iu / (float)(NU - 1);
            const float ang = front ? (-0.45f * pi + tu * 0.90f * pi)
                                    : (0.55f * pi + tu * 0.90f * pi);
            const float sn = sinf(ang), cs = cosf(ang);
            float nx = sn / rx, nz = cs / rz;
            const float nl = sqrtf(nx * nx + nz * nz);
            nx /= nl; nz /= nl;
            const float wx = rx * sn + clearance * nx;
            const float wz = rz * cs + clearance * nz;
            Vtx2 *v = &verts[iv * NU + iu];
            v->x = wx;
            v->y = y_world - bone0_y;
            v->z = wz;
            v->w0 = tv;
            v->nx = nx;
            v->ny = 0.0f;
            v->nz = nz;
            v->u = 0.1f + 0.8f * tu;
            v->v = 0.1f + 0.8f * tv;
        }
    }
    uint32_t at = 0u;
    for (int iv = 0; iv < NV - 1; ++iv) {
        for (int iu = 0; iu < NU - 1; ++iu) {
            const uint16_t a = (uint16_t)(iv * NU + iu);
            const uint16_t b = (uint16_t)(a + 1u);
            const uint16_t c = (uint16_t)(a + NU);
            const uint16_t d = (uint16_t)(c + 1u);
            idx[at++] = a; idx[at++] = b; idx[at++] = d;
            idx[at++] = a; idx[at++] = d; idx[at++] = c;
        }
    }
    if (flags & 4u) {
        p.soft = true;
        p.hang = true;
        p.soft_params[0] = 110.0f; p.soft_params[1] = 6.0f; p.soft_params[2] = 0.32f; p.soft_params[3] = 0.045f;
        p.anchor[0] = 0.0f; p.anchor[1] = (0.5f * (y0 + y1)) - bone0_y; p.anchor[2] = rz;
        p.mask = calloc(p.vertex_count, sizeof(float));
        for (uint32_t i = 0; i < p.vertex_count; ++i) p.mask[i] = 0.5f;
    }
    return p;
}

static RecompCostumeAsset *make_girl_asset(float rx, float rz, float y0, float y1,
    float bone0_y, float bone23_y, float neck_y, float head_up, bool with_suit)
{
    RecompCostumeAsset *a = calloc(1, sizeof *a);
    a->head_up = head_up;
    a->head_forward = 0.02f;
    a->hierarchy_count = 3u;
    a->hierarchy_bone[0] = 23u; a->hierarchy_parent[0] = 2u; a->hierarchy_offset[0][1] = bone23_y;
    a->hierarchy_bone[1] = 0u;  a->hierarchy_parent[1] = 23u; a->hierarchy_offset[1][1] = bone0_y - bone23_y;
    a->hierarchy_bone[2] = 19u; a->hierarchy_parent[2] = 0u;  a->hierarchy_offset[2][1] = neck_y - bone0_y;

    a->texture_count = with_suit ? 3u : 2u;
    a->textures = calloc(a->texture_count, sizeof *a->textures);
    a->textures[0] = make_tex(10u); /* front skin */
    a->textures[1] = make_tex(20u); /* back skin */
    if (with_suit) a->textures[2] = make_tex(30u); /* suit fabric */

    a->part_count = with_suit ? 4u : 2u;
    a->parts = calloc(a->part_count, sizeof *a->parts);
    a->parts[0] = make_torso_part(rx, rz, y0, y1, bone0_y, bone23_y, true,  0, 0x02u, 0.0f);
    a->parts[1] = make_torso_part(rx, rz, y0, y1, bone0_y, bone23_y, false, 1, 0x02u, 0.0f);
    a->parts[0].file_index = 0u;
    a->parts[1].file_index = 1u;

    if (with_suit) {
        /* Front chest soft-cloth bikini top + back strap, 2 mm outside skin. */
        a->parts[2] = make_torso_part(rx, rz, y0 + 0.04f, y1 - 0.02f, bone0_y, bone23_y, true,  2, 0x16u, 0.002f);
        a->parts[3] = make_torso_part(rx, rz, y0 + 0.06f, y1 - 0.06f, bone0_y, bone23_y, false, 2, 0x13u, 0.002f);
        a->parts[2].file_index = 2u;
        a->parts[3].file_index = 3u;

        /* One physics chain hanging off the front chest center + capsule collider. */
        a->chain_count = 1u;
        a->chains = calloc(1, sizeof *a->chains);
        a->chains[0].shape.bone = 0u;
        a->chains[0].shape.nodes = 2u;
        a->chains[0].shape.length = 0.02f;
        a->chains[0].shape.gravity = 0.005f;
        a->chains[0].shape.damping = 0.8f;
        a->chains[0].shape.root[0] = 0.0f;
        a->chains[0].shape.root[1] = (y0 + 0.08f) - bone0_y;
        a->chains[0].shape.root[2] = rz + 0.002f;
        a->chains[0].shape.collider_count = 1u;
        a->chains[0].shape.collider[0].bone = 0u;
        a->chains[0].shape.collider[0].type = 3u;
        a->chains[0].shape.collider[0].p[0] = 1.0f; /* along y */
        a->chains[0].shape.collider[0].p[1] = 0.0f;
        a->chains[0].shape.collider[0].p[2] = 0.0f;
        a->chains[0].shape.collider[0].p[3] = rx;
        a->chains[0].shape.collider[0].p[4] = y0 - bone0_y;
        a->chains[0].shape.collider[0].p[5] = y1 - bone0_y;
        a->chains[0].ref_count = 1u;
        a->chains[0].ref = calloc(1, sizeof *a->chains[0].ref);
        a->chains[0].ref[0].node = 0u;
        a->chains[0].ref[0].part = 2u;
        a->chains[0].ref[0].vertex = 0u;
        a->chains[0].tied = true; /* to a point on her side */
        a->chains[0].rope.end[0] = rx + 0.002f;
        a->chains[0].rope.end[1] = (y0 + 0.08f) - bone0_y;

        /* One closed skirt around waist + ellipsoid collider. */
        a->skirt_count = 1u;
        a->skirts = calloc(1, sizeof *a->skirts);
        RecompSuitSkirtShape *sk = &a->skirts[0].shape;
        sk->bone = 2u;
        sk->ring_mode = 0u;
        sk->cols = 4u;
        sk->rows = 2u;
        sk->spacing[0] = 2.0f * rx;
        sk->spacing[1] = 2.0f * rx;
        for (uint32_t c = 0; c < 4u; ++c) {
            const float ang = (float)c * 1.5707963f;
            sk->length[c] = 0.05f;
            sk->root[c][0] = rx * sinf(ang);
            sk->root[c][1] = y0 + 0.05f;
            sk->root[c][2] = rz * cosf(ang);
            sk->rest[c][1] = -1.0f;
        }
        sk->collider_count = 1u;
        sk->collider[0].bone = 2u;
        sk->collider[0].type = 5u; /* ellipsoid */
        sk->collider[0].p[0] = 0.0f; sk->collider[0].p[1] = y0 + 0.05f; sk->collider[0].p[2] = 0.0f;
        sk->collider[0].p[3] = rx;   sk->collider[0].p[4] = 0.10f;      sk->collider[0].p[5] = rz;
        /* Two vertices sharing physics point 0 with symmetric authored offsets. */
        const Vtx2 *sv3 = (const Vtx2 *)a->parts[3].vertices;
        a->skirts[0].ref_count = 2u;
        a->skirts[0].ref = calloc(2, sizeof *a->skirts[0].ref);
        a->skirts[0].ref[0].point = 0u;
        a->skirts[0].ref[0].part = 3u;
        a->skirts[0].ref[0].vertex = 0u;
        a->skirts[0].ref[1].point = 0u;
        a->skirts[0].ref[1].part = 3u;
        a->skirts[0].ref[1].vertex = 1u;
        for (unsigned q = 0; q < 3u; ++q) {
            const float p0 = (&sv3[0].x)[q], p1 = (&sv3[1].x)[q];
            const float mid = 0.5f * (p0 + p1);
            a->skirts[0].ref[0].offset[q] = p0 - mid;
            a->skirts[0].ref[1].offset[q] = p1 - mid;
        }
    }
    return a;
}

int main(void)
{
    recomp_suit_refit_clear_cache();

    /* Girl A (tall/wide owner) vs Girl B (smaller target). */
    const float rxA = 0.130f, rzA = 0.110f, y0A = 0.12f, y1A = 0.44f, b0A = 0.25f, b23A = 0.13f, nA = 0.51f;
    const float rxB = 0.105f, rzB = 0.090f, y0B = 0.10f, y1B = 0.38f, b0B = 0.21f, b23B = 0.11f, nB = 0.45f;
    RecompCostumeAsset *girlA = make_girl_asset(rxA, rzA, y0A, y1A, b0A, b23A, nA, 0.07f, true);
    RecompCostumeAsset *girlB = make_girl_asset(rxB, rzB, y0B, y1B, b0B, b23B, nB, 0.05f, false);
    RecompCostumeAsset *girlC = make_girl_asset(rxA, rzA, y0A, y1A, b0A, b23A, nA, 0.07f, false);

    /* 1. Cross-body refit: Girl A's exclusive suit onto Girl B's body. */
    RecompCostumeAsset *out = calloc(1, sizeof *out);
    CHECK(recomp_suit_refit_compose(girlB, girlA, 2u, out));
    CHECK(out->part_count == 4u && out->texture_count == 3u);
    CHECK(fabsf(out->head_up - 0.05f) < 1e-6f);
    CHECK(out->textures[0].desc.data == 0xd0000000u + 2u * 0x00800000u);

    /* Verify opaque parts sorted before alpha-blended parts, and chain/skirt refs remapped. */
    CHECK((out->parts[out->part_count - 1u].flags & 1u) == 1u);
    CHECK(out->chain_count == 1u && out->chains[0].ref[0].part < out->part_count);
    CHECK((out->parts[out->chains[0].ref[0].part].flags & 16u) != 0u);
    CHECK(out->skirt_count == 1u && out->skirts[0].ref[0].part < out->part_count);
    CHECK((out->parts[out->skirts[0].ref[0].part].flags & 16u) != 0u);

    /* Verify warped suit vertices hug Girl B's smaller elliptical torso outside her skin,
       with re-bound target bone offsets and unit normals. */
    uint32_t suit_parts_checked = 0u;
    for (uint32_t i = 0; i < out->part_count; ++i) {
        const RecompCostumePart *p = &out->parts[i];
        if ((p->flags & 16u) == 0u) continue;
        ++suit_parts_checked;
        /* Offsets must match Girl B's bone 0 - bone 23 translation (0.21 - 0.11 = 0.10). */
        CHECK(fabsf(p->offsets[0][13] - 0.0f) < 1e-5f);
        CHECK(fabsf(p->offsets[1][13] - (b0B - b23B)) < 1e-5f);
        const Vtx2 *vs = (const Vtx2 *)p->vertices;
        for (uint32_t v = 0; v < p->vertex_count; ++v) {
            const float wx = vs[v].x;
            const float wy = vs[v].y + b0B;
            const float wz = vs[v].z;
            /* Elliptical radius on Girl B: >= 1.0 (outside skin) and close to target surface. */
            const float ell = sqrtf((wx / rxB) * (wx / rxB) + (wz / rzB) * (wz / rzB));
            CHECK(ell >= 0.995f && ell <= 1.10f);
            CHECK(wy >= y0B - 0.01f && wy <= y1B + 0.01f);
            const float nl = sqrtf(vs[v].nx * vs[v].nx + vs[v].ny * vs[v].ny + vs[v].nz * vs[v].nz);
            CHECK(fabsf(nl - 1.0f) < 1e-3f);
        }
        if (p->soft && p->hang) {
            /* Warped chest hang anchor must move inward to Girl B's smaller rzB. */
            CHECK(fabsf(p->anchor[2] - rzB) < 0.008f);
        }
    }
    CHECK(suit_parts_checked == 2u);

    /* Chain root and capsule collider must shrink to Girl B's chest dimensions. */
    CHECK(fabsf(out->chains[0].shape.root[2] - (rzB + 0.002f)) < 0.008f);
    CHECK(out->chains[0].tied && fabsf(out->chains[0].rope.end[0] - (rxB + 0.002f)) < 0.008f);
    CHECK(out->chains[0].shape.collider[0].p[3] < rxA &&
          fabsf(out->chains[0].shape.collider[0].p[3] - rxB) < 0.012f);

    /* Skirt roots, link lengths, spacing, and ellipsoid collider must shrink to Girl B. */
    CHECK(fabsf(out->skirts[0].shape.root[1][0] - rxB) < 0.008f);
    CHECK(out->skirts[0].shape.length[0] < 0.05f && out->skirts[0].shape.length[0] > 0.035f);
    CHECK(out->skirts[0].shape.spacing[0] < 2.0f * rxA);
    CHECK(fabsf(out->skirts[0].shape.collider[0].p[3] - rxB) < 0.012f);

    /* Pose the refitted asset through the real pose engine to ensure finite outputs
       and verify posed skirt vertices preserve their refitted separation. */
    float bones[RECOMP_COSTUME_DOAX_BONES][16];
    for (unsigned b = 0; b < RECOMP_COSTUME_DOAX_BONES; ++b) set_trans(bones[b], 0.0f, 0.0f, 0.0f);
    set_trans(bones[23], 0.0f, b23B, 0.0f);
    set_trans(bones[0],  0.0f, b0B,  0.0f);
    set_trans(bones[19], 0.0f, nB,   0.0f);
    RecompCostumeFighterPose pose;
    memset(&pose, 0, sizeof pose);
    const float relaxed[2] = {0.0f, 0.0f};
    recomp_costume_pose_fighter(&pose, out, bones, 1u, false, false, relaxed, relaxed, NULL);
    for (uint32_t i = 0; i < out->part_count; ++i) {
        const RecompCostumePart *p = &out->parts[i];
        for (uint32_t v = 0; v < p->vertex_count * 8u; ++v)
            CHECK(isfinite(p->skinned[v]));
    }
    {
        const RecompCostumeAssetSkirt *sk_out = &out->skirts[0];
        const RecompCostumePart *sp_out = &out->parts[sk_out->ref[0].part];
        const float *q0 = sp_out->skinned + (size_t)sk_out->ref[0].vertex * 8u;
        const float *q1 = sp_out->skinned + (size_t)sk_out->ref[1].vertex * 8u;
        const float posed_sep = sqrtf((q1[0] - q0[0]) * (q1[0] - q0[0]) +
            (q1[1] - q0[1]) * (q1[1] - q0[1]) + (q1[2] - q0[2]) * (q1[2] - q0[2]));
        const Vtx2 *src_v = (const Vtx2 *)girlA->parts[3].vertices;
        const float src_sep = sqrtf((src_v[1].x - src_v[0].x) * (src_v[1].x - src_v[0].x) +
            (src_v[1].y - src_v[0].y) * (src_v[1].y - src_v[0].y) +
            (src_v[1].z - src_v[0].z) * (src_v[1].z - src_v[0].z));
        const Vtx2 *dst_v = (const Vtx2 *)sp_out->vertices;
        const float refit_sep = sqrtf((dst_v[1].x - dst_v[0].x) * (dst_v[1].x - dst_v[0].x) +
            (dst_v[1].y - dst_v[0].y) * (dst_v[1].y - dst_v[0].y) +
            (dst_v[1].z - dst_v[0].z) * (dst_v[1].z - dst_v[0].z));
        CHECK(refit_sep < src_sep - 0.004f);
        CHECK(fabsf(posed_sep - refit_sep) < 1e-4f);
    }
    recomp_costume_pose_free(&pose);

    /* 2. Cache hit produces identical result; changing non-first body vertices must
       invalidate the cache key rather than reusing Girl B's warp. */
    RecompCostumeAsset *out2 = calloc(1, sizeof *out2);
    CHECK(recomp_suit_refit_compose(girlB, girlA, 2u, out2));
    CHECK(out2->part_count == out->part_count);
    for (uint32_t i = 0; i < out->part_count; ++i)
        CHECK(memcmp(out->parts[i].vertices, out2->parts[i].vertices,
            (size_t)out->parts[i].vertex_count * out->parts[i].stride) == 0);

    RecompCostumeAsset *girlB_mod = make_girl_asset(rxB, rzB, y0B, y1B, b0B, b23B, nB, 0.05f, false);
    Vtx2 *mod_front = (Vtx2 *)girlB_mod->parts[0].vertices;
    for (uint32_t v = 1u; v < girlB_mod->parts[0].vertex_count; ++v) mod_front[v].z += 0.020f;
    RecompCostumeAsset *mod_warm = calloc(1, sizeof *mod_warm);
    CHECK(recomp_suit_refit_compose(girlB_mod, girlA, 2u, mod_warm));
    recomp_suit_refit_clear_cache();
    RecompCostumeAsset *mod_cold = calloc(1, sizeof *mod_cold);
    CHECK(recomp_suit_refit_compose(girlB_mod, girlA, 2u, mod_cold));
    bool mod_differs_from_orig = false;
    for (uint32_t i = 0; i < mod_warm->part_count; ++i) {
        const size_t bytes = (size_t)mod_warm->parts[i].vertex_count * mod_warm->parts[i].stride;
        CHECK(memcmp(mod_warm->parts[i].vertices, mod_cold->parts[i].vertices, bytes) == 0);
        if ((mod_warm->parts[i].flags & 16u) != 0u &&
            memcmp(mod_warm->parts[i].vertices, out->parts[i].vertices, bytes) != 0)
            mod_differs_from_orig = true;
    }
    CHECK(mod_differs_from_orig);

    /* 3. Exact-fit pair (Girl C shares Girl A's exact body): zero warp drift. */
    RecompCostumeAsset *exact = calloc(1, sizeof *exact);
    CHECK(recomp_suit_refit_compose(girlC, girlA, 0u, exact));
    CHECK(exact->part_count == 4u);
    for (uint32_t i = 0; i < exact->part_count; ++i) {
        const RecompCostumePart *p = &exact->parts[i];
        if ((p->flags & 16u) == 0u || (p->flags & 1u) != 0u) continue;
        CHECK(memcmp(p->vertices, girlA->parts[2].vertices, (size_t)p->vertex_count * p->stride) == 0);
    }

    /* 3b. The same torso with a thigh bone 4 cm further out: what hangs on that bone keeps its
       place on the body, as the mesh does. */
    {
        recomp_suit_refit_clear_cache();
        RecompCostumeAsset *thighA = make_girl_asset(rxA, rzA, y0A, y1A, b0A, b23A, nA, 0.07f, true);
        RecompCostumeAsset *thighC = make_girl_asset(rxA, rzA, y0A, y1A, b0A, b23A, nA, 0.07f, false);
        RecompCostumeAsset *thighs[2] = {thighA, thighC};
        for (unsigned g = 0; g < 2u; ++g) {
            thighs[g]->hierarchy_bone[3] = 6u; thighs[g]->hierarchy_parent[3] = 2u;
            thighs[g]->hierarchy_offset[3][0] = g ? 0.24f : 0.20f;
            thighs[g]->hierarchy_count = 4u;
        }
        thighA->parts = realloc(thighA->parts, 5u * sizeof *thighA->parts);
        thighA->parts[4] = make_rigid_part(0.05f, 0.05f, -0.1f, 0.0f, 6u, 2, 0x12u, 0.0f, NULL);
        thighA->parts[4].file_index = 4u;
        thighA->part_count = 5u;
        thighA->chains[0].shape.bone = thighA->skirts[0].shape.bone = 6u;
        thighA->chains[0].tied = true;
        thighA->chains[0].rope.bone = 6u;
        OutBuf cloth = serialize_cloth(thighA, 2u);
        thighA->cloth = calloc(1, sizeof *thighA->cloth);
        CHECK(mc_load(thighA->cloth, cloth.p, cloth.n));
        free(cloth.p);
        McLayer *from = &thighA->cloth->layers[0];
        from->target_bone = from->pins[0].bone = 6u;

        RecompCostumeAsset *moved = calloc(1, sizeof *moved);
        CHECK(recomp_suit_refit_compose(thighC, thighA, 0u, moved));
        const McLayer *to = &moved->cloth->layers[0];
        bool saw_thigh = false;
        for (uint32_t i = 0; i < moved->part_count; ++i) {
            if (moved->parts[i].bones[0] != 6u) continue;
            saw_thigh = true;
            CHECK(fabsf(((const Vtx1 *)moved->parts[i].vertices)[0].x -
                ((const Vtx1 *)thighA->parts[4].vertices)[0].x + 0.04f) < 1e-5f);
        }
        CHECK(saw_thigh);
        CHECK(fabsf(moved->chains[0].shape.root[0] - thighA->chains[0].shape.root[0] + 0.04f) < 1e-5f);
        CHECK(moved->chains[0].tied && fabsf(moved->chains[0].rope.end[0] - thighA->chains[0].rope.end[0] + 0.04f) < 1e-5f);
        CHECK(fabsf(moved->skirts[0].shape.root[1][0] - thighA->skirts[0].shape.root[1][0] + 0.04f) < 1e-5f);
        CHECK(fabsf(moved->skirts[0].shape.length[1] - thighA->skirts[0].shape.length[1]) < 1e-5f);
        CHECK(fabsf(moved->chains[0].shape.collider[0].p[1]) < 1e-5f); /* on a bone that did not move */
        for (uint32_t i = 0; i < 2u; ++i) {
            CHECK(fabsf(to->nodes[i].rest[0] - from->nodes[i].rest[0] + 0.04f) < 1e-5f);
            CHECK(fabsf(to->nodes[i].rest[1] - from->nodes[i].rest[1]) < 1e-5f);
        }
        CHECK(fabsf(to->pins[0].local[0] - from->pins[0].local[0] + 0.04f) < 1e-5f);
        CHECK(to->edges[0].rest_len == from->edges[0].rest_len);
        recomp_costume_asset_free(moved);
        recomp_costume_asset_free(thighA);
        recomp_costume_asset_free(thighC);
    }

    /* 3c. A thin box keeps its faces in order on a body that leans. */
    {
        recomp_suit_refit_clear_cache();
        RecompCostumeAsset *leaning = make_girl_asset(rxA, rzA, y0A, y1A, b0A, b23A, nA, 0.07f, false);
        for (unsigned i = 0; i < 2u; ++i) {
            Vtx2 *v = (Vtx2 *)leaning->parts[i].vertices;
            for (uint32_t n = 0; n < leaning->parts[i].vertex_count; ++n) v[n].x -= 0.1f * v[n].y;
        }
        RecompSuitSkirtCollider *box = &girlA->chains[0].shape.collider[0];
        const RecompSuitSkirtCollider was = *box;
        *box = (RecompSuitSkirtCollider){0u, 2u, {-0.005f, 0.005f, -0.1f, 0.1f, -0.02f, 0.02f}};
        RecompCostumeAsset *leant = calloc(1, sizeof *leant);
        CHECK(recomp_suit_refit_compose(leaning, girlA, 0u, leant));
        const float *p = leant->chains[0].shape.collider[0].p, centre[3] = {0.0f, 0.0f, 0.0f};
        float push[3];
        CHECK(p[0] < -0.005f && p[1] > 0.005f && p[2] < p[3] && p[4] < p[5]);
        CHECK(recomp_suit_clear_shape(&leant->chains[0].shape.collider[0], centre, centre, push));
        *box = was;
        recomp_costume_asset_free(leant);
        recomp_costume_asset_free(leaning);
    }

    /* 4. Partially matched shared region must NOT trigger the identity shortcut:
       leave half of back skin matching identically while shifting the other half
       outward with perturbed UVs so zone_matches > 0 yet zone_matches != na. */
    recomp_suit_refit_clear_cache();
    RecompCostumeAsset *girlD = make_girl_asset(rxA, rzA, y0A, y1A, b0A, b23A, nA, 0.07f, false);
    Vtx2 *d_back = (Vtx2 *)girlD->parts[1].vertices;
    for (uint32_t v = girlD->parts[1].vertex_count / 2u; v < girlD->parts[1].vertex_count; ++v) {
        d_back[v].z -= 0.015f;
        d_back[v].u += 0.5f;
    }
    RecompCostumeAsset *partial = calloc(1, sizeof *partial);
    CHECK(recomp_suit_refit_compose(girlD, girlA, 0u, partial));
    bool back_suit_pushed = false;
    for (uint32_t i = 0; i < partial->part_count; ++i) {
        const RecompCostumePart *p = &partial->parts[i];
        if ((p->flags & 16u) == 0u || (p->flags & 1u) == 0u) continue;
        const Vtx2 *sv = (const Vtx2 *)p->vertices;
        const Vtx2 *av = (const Vtx2 *)girlA->parts[3].vertices;
        for (uint32_t v = 0; v < p->vertex_count; ++v)
            if (sv[v].z < av[v].z - 0.005f) back_suit_pushed = true;
    }
    CHECK(back_suit_pushed);

    /* 5. Upper-arm helper bones (30 aliased from 8, 31 aliased from 14) warp onto
       the target girl's arms using 1-bone rigid FVF, while single-bone head pieces
       (bone 1, including non-identity offsets) preserve rigid head-local coords. */
    {
        recomp_suit_refit_clear_cache();
        RecompCostumeAsset *armA = make_girl_asset(rxA, rzA, y0A, y1A, b0A, b23A, nA, 0.07f, false);
        RecompCostumeAsset *armB = make_girl_asset(rxB, rzB, y0B, y1B, b0B, b23B, nB, 0.05f, false);
        const float shA[3] = {0.15f, 0.42f, -0.02f}, shB[3] = {0.12f, 0.36f, -0.01f};
        armA->hierarchy_bone[3] = 8u;  armA->hierarchy_parent[3] = 0u;
        armA->hierarchy_offset[3][0] =  shA[0]; armA->hierarchy_offset[3][1] = shA[1] - b0A; armA->hierarchy_offset[3][2] = shA[2];
        armA->hierarchy_bone[4] = 14u; armA->hierarchy_parent[4] = 0u;
        armA->hierarchy_offset[4][0] = -shA[0]; armA->hierarchy_offset[4][1] = shA[1] - b0A; armA->hierarchy_offset[4][2] = shA[2];
        armA->hierarchy_bone[5] = 1u;  armA->hierarchy_parent[5] = 19u; armA->hierarchy_offset[5][1] = 0.06f;
        armA->hierarchy_count = 6u;
        armB->hierarchy_bone[3] = 8u;  armB->hierarchy_parent[3] = 0u;
        armB->hierarchy_offset[3][0] =  shB[0]; armB->hierarchy_offset[3][1] = shB[1] - b0B; armB->hierarchy_offset[3][2] = shB[2];
        armB->hierarchy_bone[4] = 14u; armB->hierarchy_parent[4] = 0u;
        armB->hierarchy_offset[4][0] = -shB[0]; armB->hierarchy_offset[4][1] = shB[1] - b0B; armB->hierarchy_offset[4][2] = shB[2];
        armB->hierarchy_bone[5] = 1u;  armB->hierarchy_parent[5] = 19u; armB->hierarchy_offset[5][1] = 0.05f;
        armB->hierarchy_count = 6u;

        /* Append right/left upper-arm skin on bones 30/31 to both girls, plus sleeves and non-identity head ears to armA. */
        armA->parts = realloc(armA->parts, 7u * sizeof *armA->parts);
        armB->parts = realloc(armB->parts, 4u * sizeof *armB->parts);
        const float rArmA = 0.045f, rArmB = 0.036f;
        const float ears_shift[3] = {0.0f, 0.02f, -0.01f};
        armA->parts[2] = make_rigid_part(rArmA, rArmA, -0.02f, 0.02f, 30u, 0, 0x02u, 0.0f, NULL);
        armA->parts[3] = make_rigid_part(rArmA, rArmA, -0.02f, 0.02f, 31u, 0, 0x02u, 0.0f, NULL);
        armA->parts[4] = make_rigid_part(rArmA, rArmA, -0.02f, 0.02f, 30u, 0, 0x12u, 0.002f, NULL);
        armA->parts[5] = make_rigid_part(rArmA, rArmA, -0.02f, 0.02f, 31u, 0, 0x12u, 0.002f, NULL);
        armA->parts[6] = make_rigid_part(0.03f, 0.03f, 0.08f, 0.14f, 1u, 0, 0x12u, 0.0f, ears_shift);
        for (uint32_t i = 2u; i < 7u; ++i) armA->parts[i].file_index = i;
        armA->part_count = 7u;
        armB->parts[2] = make_rigid_part(rArmB, rArmB, -0.02f, 0.02f, 30u, 0, 0x02u, 0.0f, NULL);
        armB->parts[3] = make_rigid_part(rArmB, rArmB, -0.02f, 0.02f, 31u, 0, 0x02u, 0.0f, NULL);
        armB->parts[2].file_index = 2u; armB->parts[3].file_index = 3u;
        armB->part_count = 4u;

        RecompCostumeAsset *armOut = calloc(1, sizeof *armOut);
        CHECK(recomp_suit_refit_compose(armB, armA, 0u, armOut));
        bool saw_r = false, saw_l = false, saw_ears = false;
        for (uint32_t i = 0; i < armOut->part_count; ++i) {
            const RecompCostumePart *p = &armOut->parts[i];
            if ((p->flags & 16u) == 0u) continue;
            if (p->bones[0] == 30u || p->bones[0] == 31u) {
                if (p->bones[0] == 30u) saw_r = true; else saw_l = true;
                const Vtx1 *vs = (const Vtx1 *)p->vertices;
                for (uint32_t v = 0; v < p->vertex_count; ++v) {
                    const float r = sqrtf(vs[v].x * vs[v].x + vs[v].z * vs[v].z);
                    CHECK(r >= rArmB * 0.99f && r <= rArmB + 0.010f);
                }
            } else if (p->bones[0] == 1u) {
                saw_ears = true;
                /* Non-identity offset baked cleanly into rigid bone-1 local coords; offset becomes identity. */
                CHECK(fabsf(p->offsets[0][13]) < 1e-6f && fabsf(p->offsets[0][14]) < 1e-6f);
                const Vtx1 *src_v = (const Vtx1 *)armA->parts[6].vertices;
                const Vtx1 *dst_v = (const Vtx1 *)p->vertices;
                for (uint32_t v = 0; v < p->vertex_count; ++v) {
                    CHECK(fabsf(dst_v[v].x - (src_v[v].x + ears_shift[0])) < 1e-5f);
                    CHECK(fabsf(dst_v[v].y - (src_v[v].y + ears_shift[1])) < 1e-5f);
                    CHECK(fabsf(dst_v[v].z - (src_v[v].z + ears_shift[2])) < 1e-5f);
                }
            }
        }
        CHECK(saw_r && saw_l && saw_ears);
        recomp_costume_asset_free(armOut);
        recomp_costume_asset_free(armA);
        recomp_costume_asset_free(armB);
    }

    /* 6. End-to-end DOAX2 pack: exclusive suit refits onto another girl through
       recomp_suit_pack_open() + recomp_costume_asset_load(..., disc=NULL), covering
       both a legacy DXC1 v11 cloth+rope suit and a DXC1 v12 breast-morph suit. */
    {
        recomp_suit_refit_clear_cache();
        RecompCostumeAsset *girlB_suit = make_girl_asset(rxB, rzB, y0B, y1B, b0B, b23B, nB, 0.05f, true);
        OutBuf cloth = serialize_cloth(girlA, 2u);
        OutBuf imgA_v11 = serialize_dxc1(girlA, &cloth);
        girlA->parts[2].breast_morph_count = 1u;
        girlA->parts[2].breast_morph = calloc(1u, sizeof *girlA->parts[2].breast_morph);
        girlA->parts[2].breast_morph[0].vertex = 0u;
        girlA->parts[2].breast_morph[0].delta[0][0] = 0.03f;  /* +X */
        girlA->parts[2].breast_morph[0].delta[2][1] = 0.05f;  /* +Y */
        girlB_suit->parts[0].breast_morph_count = 1u;
        girlB_suit->parts[0].breast_morph = calloc(1u, sizeof *girlB_suit->parts[0].breast_morph);
        girlB_suit->parts[0].breast_morph[0].vertex = 0u;
        girlB_suit->parts[0].breast_morph[0].delta[2][1] = 0.04f;
        OutBuf imgA = serialize_dxc1(girlA, &cloth);
        OutBuf imgB = serialize_dxc1(girlB_suit, NULL);
        OutBuf pk = {0};
        /* 2 girls (kasumi, tina), 3 raw suits: 1000 (v12 excl), 1001 (v12 excl), 1002 (v11 excl). */
        buf_put(&pk, "DXP1", 4u);
        buf_u32(&pk, 5u); buf_u32(&pk, 2u); buf_u32(&pk, 3u); buf_u32(&pk, 3u); buf_u32(&pk, 3u);
        char g0[16] = "kasumi", g1[16] = "tina";
        buf_put(&pk, g0, 16u); buf_f32(&pk, 6.75f); buf_f32(&pk, 1.75f);
        buf_put(&pk, g1, 16u); buf_f32(&pk, 7.5f);  buf_f32(&pk, 1.5f);
        char s0[48] = "CS-A 1 Kasumi (DOAX2)", s1[48] = "CS-E 1 Tina (DOAX2)", s2[48] = "CS-B 1 Kasumi (v11)";
        buf_u32(&pk, 0u); buf_u32(&pk, 1000u); buf_put(&pk, s0, 48u); buf_u32(&pk, 0u); buf_u32(&pk, 1u);
        buf_u32(&pk, 0u); buf_u32(&pk, 1002u); buf_put(&pk, s2, 48u); buf_u32(&pk, 2u); buf_u32(&pk, 1u);
        buf_u32(&pk, 1u); buf_u32(&pk, 1001u); buf_put(&pk, s1, 48u); buf_u32(&pk, 1u); buf_u32(&pk, 1u);
        buf_u32(&pk, 0u); buf_u32(&pk, 1u); buf_u32(&pk, 2u);
        buf_u32(&pk, 0u); buf_u32(&pk, (uint32_t)imgA.n);
        buf_u32(&pk, (uint32_t)imgA.n); buf_u32(&pk, (uint32_t)imgB.n);
        buf_u32(&pk, (uint32_t)(imgA.n + imgB.n)); buf_u32(&pk, (uint32_t)imgA_v11.n);
        buf_put(&pk, imgA.p, imgA.n);
        buf_put(&pk, imgB.p, imgB.n);
        buf_put(&pk, imgA_v11.p, imgA_v11.n);
        const char *pack_path = "suit_refit_test_v2.pack";
        FILE *f = fopen(pack_path, "wb");
        CHECK(f != NULL);
        if (f) { fwrite(pk.p, 1u, pk.n, f); fclose(f); }
        RecompSuitPack *pack = recomp_suit_pack_open(pack_path);
        CHECK(pack != NULL && recomp_suit_pack_suit_count(pack) == 6u);
        if (pack) {
            /* Legacy DXC1 v11 cloth+rope suit still loads natively (index 2 = Kasumi 1002). */
            RecompCostumeAsset *v11_loaded = calloc(1, sizeof *v11_loaded);
            CHECK(recomp_costume_asset_load(pack, 2u, 2u, NULL, v11_loaded));
            CHECK(v11_loaded->cloth && v11_loaded->chain_count == 1u && v11_loaded->chains[0].tied);
            recomp_costume_asset_free(v11_loaded);

            /* Index 3 is Tina wearing Kasumi's exclusive v12 1000 via refit, with disc == NULL. */
            uint32_t bsrc = 0u, ssrc = 0u;
            CHECK(recomp_suit_pack_suit(pack, 3u)->girl == 1u && recomp_suit_pack_suit(pack, 3u)->suit == 1000u);
            CHECK(recomp_suit_pack_refit_sources(pack, 3u, &bsrc, &ssrc));
            RecompCostumeAsset *loaded = calloc(1, sizeof *loaded);
            CHECK(recomp_costume_asset_load(pack, 3u, 1u, NULL, loaded));
            CHECK(loaded->part_count == 4u && loaded->texture_count == 3u);
            /* Refitted suit part retains breast morph and scales its X delta down from girlA to narrower girlB. */
            {
                const RecompCostumePart *mp = NULL;
                for (uint32_t pi = 0; pi < loaded->part_count; ++pi)
                    if ((loaded->parts[pi].flags & 16u) && loaded->parts[pi].breast_morph_count) mp = &loaded->parts[pi];
                CHECK(mp != NULL && mp->breast_morph_count == 1u);
                if (mp) {
                    CHECK(mp->breast_morph[0].delta[0][0] > 0.01f && mp->breast_morph[0].delta[0][0] < 0.03f);
                    CHECK(mp->breast_morph[0].delta[2][1] > 0.02f);
                }
            }

            /* Her cloth follows its refitted part: at rest on it, then hanging from the pinned vertex. */
            CHECK(loaded->cloth && loaded->cloth->layer_count == 1u && loaded->cloth->layers[0].write_count == 2u);
            CHECK(loaded->chain_count == 1u && loaded->chains[0].tied && loaded->chains[0].rope.end[0] < rxA);
            if (loaded->cloth) {
                const McLayer *l = &loaded->cloth->layers[0];
                const RecompCostumePart *worn = &loaded->parts[l->writes[1].obj];
                const Vtx2 *v = (const Vtx2 *)worn->vertices + CLOTH_AT;
                CHECK(l->writes[0].obj == l->writes[1].obj && (worn->flags & 0x13u) == 0x12u);
                for (uint32_t i = 0; i < 2u; ++i)
                    for (unsigned c = 0; c < 3u; ++c) CHECK(fabsf(l->nodes[i].rest[c] - (&v[i].x)[c]) < 0.003f);
                const float *r0 = l->nodes[0].rest, *r1 = l->nodes[1].rest;
                const Vtx2 *was = (const Vtx2 *)girlA->parts[2].vertices;
                CHECK(fabsf(l->edges[0].rest_len - hypotf(hypotf(r1[0] - r0[0], r1[1] - r0[1]), r1[2] - r0[2])) < 1e-5f);
                CHECK(l->edges[0].rest_len <
                    0.95f * hypotf(hypotf(was[1].x - was[0].x, was[1].y - was[0].y), was[1].z - was[0].z));
                RecompCostumeFighterPose worn_pose;
                memset(&worn_pose, 0, sizeof worn_pose);
                recomp_costume_pose_fighter(&worn_pose, loaded, bones, 1u, false, false, relaxed, relaxed, NULL);
                for (uint32_t n = 2u; n < 60u; ++n)
                    recomp_costume_pose_fighter(&worn_pose, loaded, bones, n, false, false, relaxed, relaxed, NULL);
                const float *q = worn->skinned + CLOTH_AT * 8u;
                const float apart = sqrtf((q[8] - q[0]) * (q[8] - q[0]) + (q[9] - q[1]) * (q[9] - q[1]) +
                    (q[10] - q[2]) * (q[10] - q[2]));
                for (unsigned c = 0; c < 3u; ++c) CHECK(fabsf(q[c] - r0[c] - worn_pose.bank[0][12u + c]) < 1e-3f);
                CHECK(q[1] - q[9] > 0.95f * apart); /* beside it at rest */
                CHECK(fabsf(apart - l->edges[0].rest_len) < 0.2f * l->edges[0].rest_len);
                recomp_costume_pose_free(&worn_pose);
            }
            recomp_costume_asset_free(loaded);
            recomp_suit_pack_close(pack);
        }
        remove(pack_path);
        free(pk.p); free(imgA.p); free(imgA_v11.p); free(imgB.p); free(cloth.p);
        recomp_costume_asset_free(girlB_suit);
    }

    recomp_costume_asset_free(out);
    recomp_costume_asset_free(out2);
    recomp_costume_asset_free(mod_warm);
    recomp_costume_asset_free(mod_cold);
    recomp_costume_asset_free(exact);
    recomp_costume_asset_free(partial);
    recomp_costume_asset_free(girlA);
    recomp_costume_asset_free(girlB);
    recomp_costume_asset_free(girlB_mod);
    recomp_costume_asset_free(girlC);
    recomp_costume_asset_free(girlD);

    if (failures) return 1;
    printf("suit refit: ok\n");
    return 0;
}
