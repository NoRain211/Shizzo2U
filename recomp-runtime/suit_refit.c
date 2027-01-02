/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Cross-character DOAXBV swimsuit refitting via zone-matched skin UV landmarks,
   3D biharmonic RBF warping (phi(r) = r), analytical Jacobian normal transform,
   and closest-triangle skin clearance guard. */
#include "suit_refit.h"

#include "costume_pose.h"

#include "d3d_draw_model.h"
#include "multi_cloth_internal.h"

#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
static SRWLOCK warp_cache_lock = SRWLOCK_INIT;
static void lock_cache(void) { AcquireSRWLockExclusive(&warp_cache_lock); }
static void unlock_cache(void) { ReleaseSRWLockExclusive(&warp_cache_lock); }
#else
#include <pthread.h>
static pthread_mutex_t warp_cache_lock = PTHREAD_MUTEX_INITIALIZER;
static void lock_cache(void) { pthread_mutex_lock(&warp_cache_lock); }
static void unlock_cache(void) { pthread_mutex_unlock(&warp_cache_lock); }
#endif

enum {
    REFIT_MAX_LANDMARKS = 512,
    REFIT_WARP_CACHE_SLOTS = 98, /* 7 x 7 DOAXBV + 7 x 7 DOAX2 female fighters */
    REFIT_ZONE_COUNT = 24,       /* 8 anatomical zones x 3 texture sheet roles */
};

/* ---- Math helpers ------------------------------------------------------- */

static float dot3(const float a[3], const float b[3])
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static void cross3(const float a[3], const float b[3], float out[3])
{
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

static float len3(const float v[3])
{
    return sqrtf(dot3(v, v));
}

static float dist2_3(const float a[3], const float b[3])
{
    const float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    return dx * dx + dy * dy + dz * dz;
}

static void normalize3(float v[3])
{
    const float l = len3(v);
    if (l > 1e-8f) {
        v[0] /= l;
        v[1] /= l;
        v[2] /= l;
    }
}

/* Transforms a single part vertex into rest-pose world space using bind 0. */
static void vertex_rest_world(const RecompCostumePart *p, const RecompD3dVertexLayout *layout,
    const float rest[RECOMP_COSTUME_DOAX_BONES][3], uint32_t v, float pos_out[3], float nrm_out[3])
{
    const uint8_t *src = p->vertices + (size_t)v * p->stride;
    float lp[3], ln[3] = {0.0f, 1.0f, 0.0f};
    memcpy(lp, src, 12);
    if (layout->normal_offset != RECOMP_D3D_FVF_ABSENT) memcpy(ln, src + layout->normal_offset, 12);
    const float *m = p->offsets[0];
    const float *rb = rest[p->bones[0]];
    for (unsigned c = 0; c < 3u; ++c) {
        pos_out[c] = lp[0] * m[c] + lp[1] * m[4u + c] + lp[2] * m[8u + c] + m[12u + c] + rb[c];
        nrm_out[c] = ln[0] * m[c] + ln[1] * m[4u + c] + ln[2] * m[8u + c];
    }
    normalize3(nrm_out);
}

/* ---- Body signature (for thread-safe warp cache keying) ----------------- */

static uint64_t fnv1a_update(uint64_t h, const void *data, size_t n)
{
    const uint8_t *p = (const uint8_t *)data;
    for (size_t i = 0; i < n; ++i) {
        h ^= (uint64_t)p[i];
        h *= 1099511628211ull;
    }
    return h;
}

static uint64_t fnv1a_float(uint64_t h, float v)
{
    if (v == 0.0f) v = 0.0f; /* canonicalize -0.0f */
    return fnv1a_update(h, &v, sizeof v);
}

/* ---- Anatomical zone extraction & skin triangle mesh -------------------- */

typedef struct ZoneVert {
    float pos[3];
    float nrm[3];
    float uv[2];
} ZoneVert;

typedef struct SkinTri {
    float a[3], b[3], c[3];
    float na[3], nb[3], nc[3];
} SkinTri;

typedef struct BodySurface {
    ZoneVert *zone_verts[REFIT_ZONE_COUNT];
    uint32_t zone_count[REFIT_ZONE_COUNT];
    SkinTri *tris;
    uint32_t tri_count;
    /* Uniform 3D spatial grid over tris for O(1) closest-triangle queries. */
    float grid_min[3];
    float cell_size;
    int nx, ny, nz;
    uint32_t *cell_start; /* nx * ny * nz + 1 */
    uint32_t *cell_tris;
} BodySurface;

static void body_surface_free(BodySurface *s)
{
    if (!s) return;
    for (unsigned z = 0; z < REFIT_ZONE_COUNT; ++z) free(s->zone_verts[z]);
    free(s->tris);
    free(s->cell_start);
    free(s->cell_tris);
    memset(s, 0, sizeof *s);
}

/* Hashes every warp-fitting input (all rest bone positions and every extracted
   zone vertex position and UV) so cached warps are reused only on matching inputs. */
static uint64_t body_surface_signature(const BodySurface *surf,
    const float rest[RECOMP_COSTUME_DOAX_BONES][3])
{
    uint64_t h = 14695981039346656037ull;
    for (unsigned b = 0; b < RECOMP_COSTUME_DOAX_BONES; ++b)
        for (unsigned d = 0; d < 3u; ++d)
            h = fnv1a_float(h, rest[b][d]);
    for (unsigned z = 0; z < REFIT_ZONE_COUNT; ++z) {
        const uint32_t n = surf->zone_count[z];
        h = fnv1a_update(h, &n, sizeof n);
        const ZoneVert *v = surf->zone_verts[z];
        for (uint32_t i = 0; i < n; ++i) {
            h = fnv1a_float(h, v[i].pos[0]);
            h = fnv1a_float(h, v[i].pos[1]);
            h = fnv1a_float(h, v[i].pos[2]);
            h = fnv1a_float(h, v[i].uv[0]);
            h = fnv1a_float(h, v[i].uv[1]);
        }
    }
    return h ? h : 1ull;
}

static bool bones_subset_mask(const RecompCostumePart *p, uint32_t mask)
{
    for (uint32_t k = 0; k < p->world_count; ++k)
        if (p->bones[k] >= 32u || (mask & (1u << p->bones[k])) == 0u) return false;
    return p->world_count > 0u;
}

static bool part_has_bone(const RecompCostumePart *p, uint32_t bone)
{
    for (uint32_t k = 0; k < p->world_count; ++k)
        if (p->bones[k] == bone) return true;
    return false;
}

/* Classifies bare-body parts into 8 anatomical zones x 3 texture sheet roles
   (0 = front torso skin, 1 = back torso skin, 2 = lower/other skin) so UV
   correspondences match strictly within the same body region and UV atlas. */
static int classify_body_part(const RecompCostumePart *p, int32_t front_tex, int32_t back_tex)
{
    if ((p->flags & 16u) != 0u || p->vertex_count == 0u) return -1;
    const uint32_t m_chest = (1u << 0) | (1u << 16) | (1u << 20) | (1u << 23);
    const uint32_t m_waist = (1u << 0) | (1u << 2) | (1u << 23);
    const uint32_t m_pelvis = (1u << 2) | (1u << 23);
    const uint32_t m_rthigh = (1u << 2) | (1u << 6) | (1u << 7) | (1u << 23);
    const uint32_t m_lthigh = (1u << 2) | (1u << 12) | (1u << 13) | (1u << 23);
    const uint32_t m_rarm = (1u << 4) | (1u << 8) | (1u << 16) | (1u << 30);
    const uint32_t m_larm = (1u << 10) | (1u << 14) | (1u << 20) | (1u << 31);
    const int sheet = (p->texture == front_tex && front_tex >= 0) ? 0
        : (p->texture == back_tex && back_tex >= 0) ? 1 : 2;
    if (part_has_bone(p, 0u) && bones_subset_mask(p, m_chest))
        return 0 * 3 + (sheet == 0 ? 0 : 1);
    if (part_has_bone(p, 23u) && part_has_bone(p, 2u) && bones_subset_mask(p, m_waist))
        return 1 * 3 + (sheet == 0 ? 0 : 1);
    if (bones_subset_mask(p, m_pelvis))
        return 2 * 3 + sheet;
    if (part_has_bone(p, 6u) && bones_subset_mask(p, m_rthigh))
        return 3 * 3 + sheet;
    if (part_has_bone(p, 12u) && bones_subset_mask(p, m_lthigh))
        return 4 * 3 + sheet;
    /* Lower neck & shoulder skin parts on the torso UV sheets (excludes head/face). */
    if (part_has_bone(p, 19u) && (sheet == 0 || sheet == 1))
        return 5 * 3 + sheet;
    if ((part_has_bone(p, 30u) || part_has_bone(p, 8u)) && bones_subset_mask(p, m_rarm))
        return 6 * 3 + sheet;
    if ((part_has_bone(p, 31u) || part_has_bone(p, 14u)) && bones_subset_mask(p, m_larm))
        return 7 * 3 + sheet;
    return -1;
}

static bool build_skin_grid(BodySurface *s)
{
    if (s->tri_count == 0u) return true;
    float lo[3] = {FLT_MAX, FLT_MAX, FLT_MAX}, hi[3] = {-FLT_MAX, -FLT_MAX, -FLT_MAX};
    for (uint32_t i = 0; i < s->tri_count; ++i) {
        const float *pts[3] = {s->tris[i].a, s->tris[i].b, s->tris[i].c};
        for (int k = 0; k < 3; ++k)
            for (int c = 0; c < 3; ++c) {
                if (pts[k][c] < lo[c]) lo[c] = pts[k][c];
                if (pts[k][c] > hi[c]) hi[c] = pts[k][c];
            }
    }
    const float pad = 0.035f;
    s->cell_size = 0.032f; /* >= 3.0 cm clearance search radius -> exact in 3x3x3 neighborhood */
    const float span_x = hi[0] - lo[0] + 2.0f * pad;
    const float span_y = hi[1] - lo[1] + 2.0f * pad;
    const float span_z = hi[2] - lo[2] + 2.0f * pad;
    const float max_span = span_x > span_y ? (span_x > span_z ? span_x : span_z) : (span_y > span_z ? span_y : span_z);
    if (max_span / s->cell_size > 64.0f) s->cell_size = max_span / 64.0f;
    for (int c = 0; c < 3; ++c) s->grid_min[c] = lo[c] - pad;
    s->nx = (int)ceilf(span_x / s->cell_size);
    s->ny = (int)ceilf(span_y / s->cell_size);
    s->nz = (int)ceilf(span_z / s->cell_size);
    if (s->nx < 1) s->nx = 1;
    if (s->ny < 1) s->ny = 1;
    if (s->nz < 1) s->nz = 1;
    if (s->nx > 64) s->nx = 64;
    if (s->ny > 64) s->ny = 64;
    if (s->nz > 64) s->nz = 64;
    const size_t ncells = (size_t)s->nx * (size_t)s->ny * (size_t)s->nz;
    uint32_t *counts = calloc(ncells, sizeof *counts);
    s->cell_start = calloc(ncells + 1u, sizeof *s->cell_start);
    if (!counts || !s->cell_start) { free(counts); return false; }

    for (uint32_t i = 0; i < s->tri_count; ++i) {
        float tlo[3] = {FLT_MAX, FLT_MAX, FLT_MAX}, thi[3] = {-FLT_MAX, -FLT_MAX, -FLT_MAX};
        const float *pts[3] = {s->tris[i].a, s->tris[i].b, s->tris[i].c};
        for (int k = 0; k < 3; ++k)
            for (int c = 0; c < 3; ++c) {
                if (pts[k][c] < tlo[c]) tlo[c] = pts[k][c];
                if (pts[k][c] > thi[c]) thi[c] = pts[k][c];
            }
        int ix0 = (int)floorf((tlo[0] - s->grid_min[0]) / s->cell_size);
        int iy0 = (int)floorf((tlo[1] - s->grid_min[1]) / s->cell_size);
        int iz0 = (int)floorf((tlo[2] - s->grid_min[2]) / s->cell_size);
        int ix1 = (int)floorf((thi[0] - s->grid_min[0]) / s->cell_size);
        int iy1 = (int)floorf((thi[1] - s->grid_min[1]) / s->cell_size);
        int iz1 = (int)floorf((thi[2] - s->grid_min[2]) / s->cell_size);
        if (ix0 < 0) ix0 = 0;
        if (iy0 < 0) iy0 = 0;
        if (iz0 < 0) iz0 = 0;
        if (ix1 >= s->nx) ix1 = s->nx - 1;
        if (iy1 >= s->ny) iy1 = s->ny - 1;
        if (iz1 >= s->nz) iz1 = s->nz - 1;
        for (int iz = iz0; iz <= iz1; ++iz)
            for (int iy = iy0; iy <= iy1; ++iy)
                for (int ix = ix0; ix <= ix1; ++ix)
                    ++counts[((size_t)iz * (size_t)s->ny + (size_t)iy) * (size_t)s->nx + (size_t)ix];
    }
    uint32_t total = 0u;
    for (size_t c = 0; c < ncells; ++c) {
        s->cell_start[c] = total;
        total += counts[c];
        counts[c] = s->cell_start[c];
    }
    s->cell_start[ncells] = total;
    s->cell_tris = malloc((size_t)(total ? total : 1u) * sizeof *s->cell_tris);
    if (!s->cell_tris) { free(counts); return false; }

    for (uint32_t i = 0; i < s->tri_count; ++i) {
        float tlo[3] = {FLT_MAX, FLT_MAX, FLT_MAX}, thi[3] = {-FLT_MAX, -FLT_MAX, -FLT_MAX};
        const float *pts[3] = {s->tris[i].a, s->tris[i].b, s->tris[i].c};
        for (int k = 0; k < 3; ++k)
            for (int c = 0; c < 3; ++c) {
                if (pts[k][c] < tlo[c]) tlo[c] = pts[k][c];
                if (pts[k][c] > thi[c]) thi[c] = pts[k][c];
            }
        int ix0 = (int)floorf((tlo[0] - s->grid_min[0]) / s->cell_size);
        int iy0 = (int)floorf((tlo[1] - s->grid_min[1]) / s->cell_size);
        int iz0 = (int)floorf((tlo[2] - s->grid_min[2]) / s->cell_size);
        int ix1 = (int)floorf((thi[0] - s->grid_min[0]) / s->cell_size);
        int iy1 = (int)floorf((thi[1] - s->grid_min[1]) / s->cell_size);
        int iz1 = (int)floorf((thi[2] - s->grid_min[2]) / s->cell_size);
        if (ix0 < 0) ix0 = 0;
        if (iy0 < 0) iy0 = 0;
        if (iz0 < 0) iz0 = 0;
        if (ix1 >= s->nx) ix1 = s->nx - 1;
        if (iy1 >= s->ny) iy1 = s->ny - 1;
        if (iz1 >= s->nz) iz1 = s->nz - 1;
        for (int iz = iz0; iz <= iz1; ++iz)
            for (int iy = iy0; iy <= iy1; ++iy)
                for (int ix = ix0; ix <= ix1; ++ix) {
                    const size_t ci = ((size_t)iz * (size_t)s->ny + (size_t)iy) * (size_t)s->nx + (size_t)ix;
                    s->cell_tris[counts[ci]++] = i;
                }
    }
    free(counts);
    return true;
}

static bool extract_body_surface(const RecompCostumeAsset *a,
    const float rest[RECOMP_COSTUME_DOAX_BONES][3], BodySurface *out)
{
    memset(out, 0, sizeof *out);
    /* Identify front and back torso skin texture IDs from chest body parts. */
    int32_t front_tex = -1, back_tex = -1;
    uint32_t front_best = 0u, back_best = 0u;
    const uint32_t m_chest = (1u << 0) | (1u << 16) | (1u << 20) | (1u << 23);
    for (uint32_t i = 0; i < a->part_count; ++i) {
        const RecompCostumePart *p = &a->parts[i];
        RecompD3dVertexLayout lay;
        if ((p->flags & 16u) != 0u || p->texture < 0 || !part_has_bone(p, 0u) ||
            !bones_subset_mask(p, m_chest) || p->vertex_count == 0u ||
            !recomp_d3d_fvf_layout(p->fvf, &lay))
            continue;
        double sum_z = 0.0;
        for (uint32_t v = 0; v < p->vertex_count; ++v) {
            float pos[3], nrm[3];
            vertex_rest_world(p, &lay, rest, v, pos, nrm);
            sum_z += pos[2];
        }
        if (sum_z >= 0.0) {
            if (p->vertex_count > front_best) { front_best = p->vertex_count; front_tex = p->texture; }
        } else {
            if (p->vertex_count > back_best) { back_best = p->vertex_count; back_tex = p->texture; }
        }
    }

    uint32_t z_cap[REFIT_ZONE_COUNT] = {0};
    uint32_t tri_cap = 0u;
    for (uint32_t i = 0; i < a->part_count; ++i) {
        const RecompCostumePart *p = &a->parts[i];
        const int z = classify_body_part(p, front_tex, back_tex);
        if (z < 0) continue;
        RecompD3dVertexLayout lay;
        if (!recomp_d3d_fvf_layout(p->fvf, &lay)) continue;
        z_cap[z] += p->vertex_count;
        if (p->index_count >= 3u) {
            if (p->primitive == RECOMP_D3D_PT_TRIANGLESTRIP) tri_cap += p->index_count - 2u;
            else if (p->primitive == RECOMP_D3D_PT_TRIANGLELIST) tri_cap += p->index_count / 3u;
        }
    }
    for (unsigned z = 0; z < REFIT_ZONE_COUNT; ++z) {
        if (z_cap[z] == 0u) continue;
        out->zone_verts[z] = malloc((size_t)z_cap[z] * sizeof *out->zone_verts[z]);
        if (!out->zone_verts[z]) { body_surface_free(out); return false; }
    }
    if (tri_cap > 0u) {
        out->tris = malloc((size_t)tri_cap * sizeof *out->tris);
        if (!out->tris) { body_surface_free(out); return false; }
    }

    for (uint32_t i = 0; i < a->part_count; ++i) {
        const RecompCostumePart *p = &a->parts[i];
        const int z = classify_body_part(p, front_tex, back_tex);
        if (z < 0) continue;
        RecompD3dVertexLayout lay;
        if (!recomp_d3d_fvf_layout(p->fvf, &lay)) continue;
        const uint32_t base = out->zone_count[z];
        ZoneVert *dst = out->zone_verts[z] + base;
        for (uint32_t v = 0; v < p->vertex_count; ++v) {
            vertex_rest_world(p, &lay, rest, v, dst[v].pos, dst[v].nrm);
            if (lay.texcoord_offset != RECOMP_D3D_FVF_ABSENT)
                memcpy(dst[v].uv, p->vertices + (size_t)v * p->stride + lay.texcoord_offset, 8);
            else
                dst[v].uv[0] = dst[v].uv[1] = 0.0f;
        }
        out->zone_count[z] += p->vertex_count;

        if (p->index_count >= 3u && (p->primitive == RECOMP_D3D_PT_TRIANGLESTRIP ||
                                     p->primitive == RECOMP_D3D_PT_TRIANGLELIST)) {
            const uint32_t step = p->primitive == RECOMP_D3D_PT_TRIANGLESTRIP ? 1u : 3u;
            const uint32_t ntri = (p->index_count - 3u) / step + 1u;
            for (uint32_t t = 0; t < ntri && out->tri_count < tri_cap; ++t) {
                const uint16_t i0 = p->indices[t * step];
                const uint16_t i1 = p->indices[t * step + 1u];
                const uint16_t i2 = p->indices[t * step + 2u];
                if (i0 == i1 || i1 == i2 || i0 == i2 ||
                    i0 >= p->vertex_count || i1 >= p->vertex_count || i2 >= p->vertex_count)
                    continue;
                SkinTri *st = &out->tris[out->tri_count++];
                memcpy(st->a, dst[i0].pos, 12);
                memcpy(st->b, dst[i1].pos, 12);
                memcpy(st->c, dst[i2].pos, 12);
                memcpy(st->na, dst[i0].nrm, 12);
                memcpy(st->nb, dst[i1].nrm, 12);
                memcpy(st->nc, dst[i2].nrm, 12);
            }
        }
    }
    if (!build_skin_grid(out)) { body_surface_free(out); return false; }
    return true;
}

/* Closest point on triangle (a, b, c) with barycentric weights (Real-Time
   Collision Detection, Ericson 5.1.5). Returns squared distance. */
static float closest_point_tri(const float p[3], const SkinTri *t, float q_out[3], float n_out[3])
{
    float ab[3], ac[3], ap[3], bp[3], cp[3];
    for (int k = 0; k < 3; ++k) {
        ab[k] = t->b[k] - t->a[k];
        ac[k] = t->c[k] - t->a[k];
        ap[k] = p[k] - t->a[k];
    }
    float wa = 0.0f, wb = 0.0f, wc = 0.0f;
    const float d1 = dot3(ab, ap), d2 = dot3(ac, ap);
    if (d1 <= 0.0f && d2 <= 0.0f) {
        wa = 1.0f;
    } else {
        for (int k = 0; k < 3; ++k) bp[k] = p[k] - t->b[k];
        const float d3 = dot3(ab, bp), d4 = dot3(ac, bp);
        if (d3 >= 0.0f && d4 <= d3) {
            wb = 1.0f;
        } else {
            const float vc = d1 * d4 - d3 * d2;
            if (vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f) {
                wb = d1 / (d1 - d3);
                wa = 1.0f - wb;
            } else {
                for (int k = 0; k < 3; ++k) cp[k] = p[k] - t->c[k];
                const float d5 = dot3(ab, cp), d6 = dot3(ac, cp);
                if (d6 >= 0.0f && d5 <= d6) {
                    wc = 1.0f;
                } else {
                    const float vb = d5 * d2 - d1 * d6;
                    if (vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f) {
                        wc = d2 / (d2 - d6);
                        wa = 1.0f - wc;
                    } else {
                        const float va = d3 * d6 - d5 * d4;
                        if (va <= 0.0f && (d4 - d3) >= 0.0f && (d5 - d6) >= 0.0f) {
                            wc = (d4 - d3) / ((d4 - d3) + (d5 - d6));
                            wb = 1.0f - wc;
                        } else {
                            const float denom = 1.0f / (va + vb + vc + 1e-18f);
                            wb = vb * denom;
                            wc = vc * denom;
                            wa = 1.0f - wb - wc;
                        }
                    }
                }
            }
        }
    }
    for (int k = 0; k < 3; ++k) {
        q_out[k] = wa * t->a[k] + wb * t->b[k] + wc * t->c[k];
        n_out[k] = wa * t->na[k] + wb * t->nb[k] + wc * t->nc[k];
    }
    normalize3(n_out);
    return dist2_3(p, q_out);
}

/* Queries closest skin triangle within ~3 cm via the 3x3x3 spatial grid cells.
   Returns false if no triangle exists within the neighborhood. */
static bool query_closest_skin(const BodySurface *s, const float p[3],
    float q_out[3], float n_out[3], float *dist_out, float *signed_out)
{
    if (s->tri_count == 0u || !s->cell_start) return false;
    const int cx = (int)floorf((p[0] - s->grid_min[0]) / s->cell_size);
    const int cy = (int)floorf((p[1] - s->grid_min[1]) / s->cell_size);
    const int cz = (int)floorf((p[2] - s->grid_min[2]) / s->cell_size);
    if (cx < -1 || cy < -1 || cz < -1 || cx > s->nx || cy > s->ny || cz > s->nz) return false;
    const int ix0 = cx > 0 ? cx - 1 : 0, ix1 = cx + 1 < s->nx ? cx + 1 : s->nx - 1;
    const int iy0 = cy > 0 ? cy - 1 : 0, iy1 = cy + 1 < s->ny ? cy + 1 : s->ny - 1;
    const int iz0 = cz > 0 ? cz - 1 : 0, iz1 = cz + 1 < s->nz ? cz + 1 : s->nz - 1;

    float best_d2 = FLT_MAX;
    float best_q[3] = {0}, best_n[3] = {0, 1, 0};
    for (int iz = iz0; iz <= iz1; ++iz)
        for (int iy = iy0; iy <= iy1; ++iy)
            for (int ix = ix0; ix <= ix1; ++ix) {
                const size_t ci = ((size_t)iz * (size_t)s->ny + (size_t)iy) * (size_t)s->nx + (size_t)ix;
                const uint32_t begin = s->cell_start[ci], end = s->cell_start[ci + 1u];
                for (uint32_t k = begin; k < end; ++k) {
                    float q[3], n[3];
                    const float d2 = closest_point_tri(p, &s->tris[s->cell_tris[k]], q, n);
                    if (d2 < best_d2) {
                        best_d2 = d2;
                        memcpy(best_q, q, 12);
                        memcpy(best_n, n, 12);
                    }
                }
            }
    if (best_d2 == FLT_MAX) return false;
    memcpy(q_out, best_q, 12);
    memcpy(n_out, best_n, 12);
    *dist_out = sqrtf(best_d2);
    const float diff[3] = {p[0] - best_q[0], p[1] - best_q[1], p[2] - best_q[2]};
    *signed_out = dot3(diff, best_n);
    return true;
}

/* ---- 3D Biharmonic RBF warp (phi(r) = r + affine linear tail) ----------- */

typedef struct RbfWarp {
    bool valid;
    bool identity; /* exact-fit body pair (e.g. Kasumi <-> Ayane, Lei Fang <-> Hitomi) */
    uint64_t sig_src, sig_dst;
    uint32_t n;
    float centers[REFIT_MAX_LANDMARKS][3];
    float weights[REFIT_MAX_LANDMARKS][3];
    float poly[4][3]; /* [0]=const, [1]=dx, [2]=dy, [3]=dz */
} RbfWarp;

static RbfWarp warp_cache[REFIT_WARP_CACHE_SLOTS];
static uint32_t warp_cache_next;

void recomp_suit_refit_clear_cache(void)
{
    lock_cache();
    memset(warp_cache, 0, sizeof warp_cache);
    warp_cache_next = 0u;
    unlock_cache();
}

/* Dense Gaussian elimination with partial pivoting for 3 RHS columns. */
static bool solve_linear_3(double *A, double *B, uint32_t m)
{
    for (uint32_t col = 0; col < m; ++col) {
        uint32_t piv = col;
        double best = fabs(A[(size_t)col * m + col]);
        for (uint32_t r = col + 1u; r < m; ++r) {
            const double v = fabs(A[(size_t)r * m + col]);
            if (v > best) { best = v; piv = r; }
        }
        if (best < 1e-12) return false;
        if (piv != col) {
            for (uint32_t c = col; c < m; ++c) {
                const double t = A[(size_t)col * m + c];
                A[(size_t)col * m + c] = A[(size_t)piv * m + c];
                A[(size_t)piv * m + c] = t;
            }
            for (unsigned d = 0; d < 3u; ++d) {
                const double t = B[(size_t)col * 3u + d];
                B[(size_t)col * 3u + d] = B[(size_t)piv * 3u + d];
                B[(size_t)piv * 3u + d] = t;
            }
        }
        const double inv = 1.0 / A[(size_t)col * m + col];
        for (uint32_t r = col + 1u; r < m; ++r) {
            const double f = A[(size_t)r * m + col] * inv;
            if (f == 0.0) continue;
            A[(size_t)r * m + col] = 0.0;
            double *row_r = A + (size_t)r * m;
            const double *row_c = A + (size_t)col * m;
            for (uint32_t c = col + 1u; c < m; ++c) row_r[c] -= f * row_c[c];
            for (unsigned d = 0; d < 3u; ++d)
                B[(size_t)r * 3u + d] -= f * B[(size_t)col * 3u + d];
        }
    }
    for (uint32_t i = m; i-- > 0u;) {
        const double *row = A + (size_t)i * m;
        for (unsigned d = 0; d < 3u; ++d) {
            double s = B[(size_t)i * 3u + d];
            for (uint32_t c = i + 1u; c < m; ++c) s -= row[c] * B[(size_t)c * 3u + d];
            B[(size_t)i * 3u + d] = s / row[i];
        }
    }
    return true;
}

typedef struct VoxelAccum {
    int ix, iy, iz;
    double sa[3], sb[3];
    uint32_t count;
} VoxelAccum;

/* Fits a 3D biharmonic RBF mapping src body surface -> dst body surface. */
static bool fit_rbf_warp(const BodySurface *src, const float rest_src[RECOMP_COSTUME_DOAX_BONES][3],
    const BodySurface *dst, const float rest_dst[RECOMP_COSTUME_DOAX_BONES][3], RbfWarp *out)
{
    memset(out, 0, sizeof *out);
    /* Match anatomical landmarks by (zone, UV) with 3D proximity tiebreak. */
    uint32_t raw_cap = 0u;
    for (unsigned z = 0; z < REFIT_ZONE_COUNT; ++z)
        if (src->zone_count[z] > 0u && dst->zone_count[z] > 0u) raw_cap += src->zone_count[z];
    raw_cap += 8u; /* explicit skeleton anchors */

    float (*pa)[3] = malloc((size_t)raw_cap * sizeof *pa);
    float (*pb)[3] = malloc((size_t)raw_cap * sizeof *pb);
    if (!pa || !pb) { free(pa); free(pb); return false; }

    uint32_t raw_n = 0u;
    float max_disp2 = 0.0f;
    bool all_shared_zones_matched = true;
    for (unsigned z = 0; z < REFIT_ZONE_COUNT; ++z) {
        const uint32_t na = src->zone_count[z], nb = dst->zone_count[z];
        if (na == 0u || nb == 0u) continue;
        const ZoneVert *va = src->zone_verts[z], *vb = dst->zone_verts[z];
        uint32_t zone_matches = 0u;
        for (uint32_t i = 0; i < na; ++i) {
            uint32_t best_j = UINT32_MAX;
            float best_3d = FLT_MAX;
            for (uint32_t j = 0; j < nb; ++j) {
                const float du = vb[j].uv[0] - va[i].uv[0];
                const float dv = vb[j].uv[1] - va[i].uv[1];
                if (du * du + dv * dv >= 0.005f * 0.005f) continue;
                const float d3 = dist2_3(va[i].pos, vb[j].pos);
                if (d3 < best_3d) { best_3d = d3; best_j = j; }
            }
            if (best_j != UINT32_MAX && best_3d < 0.12f * 0.12f) {
                memcpy(pa[raw_n], va[i].pos, 12);
                memcpy(pb[raw_n], vb[best_j].pos, 12);
                if (best_3d > max_disp2) max_disp2 = best_3d;
                ++raw_n;
                ++zone_matches;
            }
        }
        if (zone_matches != na) all_shared_zones_matched = false;
    }

    /* Check skeleton displacement on torso/neck bones too for exact-fit detection. */
    static const uint32_t anchor_bones[] = {0u, 2u, 19u, 23u};
    for (size_t k = 0; k < sizeof anchor_bones / sizeof anchor_bones[0]; ++k) {
        const uint32_t b = anchor_bones[k];
        const float d2 = dist2_3(rest_src[b], rest_dst[b]);
        if (d2 > max_disp2) max_disp2 = d2;
    }

    /* Exact-fit body pair (e.g. Kasumi <-> Ayane, Lei Fang <-> Hitomi): no warp needed. */
    if (all_shared_zones_matched && raw_n >= 4u && max_disp2 < 0.0005f * 0.0005f) {
        free(pa);
        free(pb);
        out->valid = true;
        out->identity = true;
        return true;
    }

    /* Fall back to skeleton anchors when a synthetic asset has no matching UV landmarks. */
    if (raw_n < 4u) {
        for (size_t k = 0; k < sizeof anchor_bones / sizeof anchor_bones[0]; ++k) {
            const uint32_t b = anchor_bones[k];
            memcpy(pa[raw_n], rest_src[b], 12);
            memcpy(pb[raw_n], rest_dst[b], 12);
            ++raw_n;
        }
    }

    /* Spatial voxel downsampling so N stays under REFIT_MAX_LANDMARKS - 1
       while covering the entire body evenly. */
    float cell = 0.032f;
    VoxelAccum *vox = malloc((size_t)raw_n * sizeof *vox);
    if (!vox) { free(pa); free(pb); return false; }
    uint32_t nvox = 0u;
    for (int attempt = 0; attempt < 6; ++attempt) {
        nvox = 0u;
        for (uint32_t i = 0; i < raw_n; ++i) {
            const int ix = (int)floorf(pa[i][0] / cell);
            const int iy = (int)floorf(pa[i][1] / cell);
            const int iz = (int)floorf(pa[i][2] / cell);
            uint32_t found = UINT32_MAX;
            for (uint32_t v = 0; v < nvox; ++v) {
                if (vox[v].ix == ix && vox[v].iy == iy && vox[v].iz == iz) { found = v; break; }
            }
            if (found == UINT32_MAX) {
                found = nvox++;
                vox[found].ix = ix;
                vox[found].iy = iy;
                vox[found].iz = iz;
                vox[found].sa[0] = vox[found].sa[1] = vox[found].sa[2] = 0.0;
                vox[found].sb[0] = vox[found].sb[1] = vox[found].sb[2] = 0.0;
                vox[found].count = 0u;
            }
            for (int c = 0; c < 3; ++c) {
                vox[found].sa[c] += pa[i][c];
                vox[found].sb[c] += pb[i][c];
            }
            ++vox[found].count;
        }
        if (nvox <= REFIT_MAX_LANDMARKS - 1u) break;
        cell *= 1.25f;
    }
    free(pa);
    free(pb);

    /* Append exact neck bone 19 anchor when distinct from existing voxels so
       high halter ties and collars lock cleanly to the target neck. */
    const uint32_t n_base = nvox < REFIT_MAX_LANDMARKS - 1u ? nvox : REFIT_MAX_LANDMARKS - 1u;
    float target[REFIT_MAX_LANDMARKS][3];
    uint32_t n = 0u;
    for (uint32_t i = 0; i < n_base; ++i) {
        const double inv = 1.0 / (double)vox[i].count;
        for (int c = 0; c < 3; ++c) {
            out->centers[n][c] = (float)(vox[i].sa[c] * inv);
            target[n][c] = (float)(vox[i].sb[c] * inv);
        }
        ++n;
    }
    free(vox);

    bool has_neck = false;
    for (uint32_t i = 0; i < n; ++i)
        if (dist2_3(out->centers[i], rest_src[19]) < 0.005f * 0.005f) { has_neck = true; break; }
    if (!has_neck && n < REFIT_MAX_LANDMARKS && len3(rest_src[19]) > 0.01f && len3(rest_dst[19]) > 0.01f) {
        memcpy(out->centers[n], rest_src[19], 12);
        memcpy(target[n], rest_dst[19], 12);
        ++n;
    }

    if (n < 4u) {
        /* Degenerate fallback: pure translation from pelvis/chest average. */
        out->valid = true;
        out->identity = false;
        out->n = 0u;
        out->poly[1][0] = out->poly[2][1] = out->poly[3][2] = 1.0f;
        for (int c = 0; c < 3; ++c) out->poly[0][c] = rest_dst[0][c] - rest_src[0][c];
        return true;
    }

    const uint32_t m = n + 4u;
    double *A = calloc((size_t)m * (size_t)m, sizeof *A);
    double *B = calloc((size_t)m * 3u, sizeof *B);
    if (!A || !B) { free(A); free(B); return false; }

    const double reg = 1e-4;
    for (uint32_t i = 0; i < n; ++i) {
        A[(size_t)i * m + i] = reg;
        for (uint32_t j = i + 1u; j < n; ++j) {
            const double dx = (double)out->centers[i][0] - (double)out->centers[j][0];
            const double dy = (double)out->centers[i][1] - (double)out->centers[j][1];
            const double dz = (double)out->centers[i][2] - (double)out->centers[j][2];
            const double r = sqrt(dx * dx + dy * dy + dz * dz);
            A[(size_t)i * m + j] = r;
            A[(size_t)j * m + i] = r;
        }
        A[(size_t)i * m + n + 0u] = 1.0;
        A[(size_t)i * m + n + 1u] = out->centers[i][0];
        A[(size_t)i * m + n + 2u] = out->centers[i][1];
        A[(size_t)i * m + n + 3u] = out->centers[i][2];
        A[(size_t)(n + 0u) * m + i] = 1.0;
        A[(size_t)(n + 1u) * m + i] = out->centers[i][0];
        A[(size_t)(n + 2u) * m + i] = out->centers[i][1];
        A[(size_t)(n + 3u) * m + i] = out->centers[i][2];
        for (unsigned d = 0; d < 3u; ++d) B[(size_t)i * 3u + d] = target[i][d];
    }

    const bool solved = solve_linear_3(A, B, m);
    if (solved) {
        out->n = n;
        for (uint32_t i = 0; i < n; ++i)
            for (unsigned d = 0; d < 3u; ++d) out->weights[i][d] = (float)B[(size_t)i * 3u + d];
        for (unsigned p = 0; p < 4u; ++p)
            for (unsigned d = 0; d < 3u; ++d) out->poly[p][d] = (float)B[(size_t)(n + p) * 3u + d];
        out->valid = true;
    }
    free(A);
    free(B);
    return solved;
}

/* Evaluates the RBF warp at p; when jac_out is non-NULL, writes the 3x3
   Jacobian J[row=output_axis][col=input_axis] = d(f_row)/d(x_col). */
static void eval_rbf(const RbfWarp *w, const float p[3], float out[3], float jac_out[3][3])
{
    if (w->identity) {
        memcpy(out, p, 12);
        if (jac_out) {
            memset(jac_out, 0, sizeof(float) * 9u);
            jac_out[0][0] = jac_out[1][1] = jac_out[2][2] = 1.0f;
        }
        return;
    }
    double y[3] = {
        (double)w->poly[0][0] + (double)w->poly[1][0] * p[0] + (double)w->poly[2][0] * p[1] + (double)w->poly[3][0] * p[2],
        (double)w->poly[0][1] + (double)w->poly[1][1] * p[0] + (double)w->poly[2][1] * p[1] + (double)w->poly[3][1] * p[2],
        (double)w->poly[0][2] + (double)w->poly[1][2] * p[0] + (double)w->poly[2][2] * p[1] + (double)w->poly[3][2] * p[2],
    };
    double J[3][3];
    if (jac_out) {
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
                J[r][c] = w->poly[1 + c][r];
    }
    for (uint32_t i = 0; i < w->n; ++i) {
        const double dx = (double)p[0] - (double)w->centers[i][0];
        const double dy = (double)p[1] - (double)w->centers[i][1];
        const double dz = (double)p[2] - (double)w->centers[i][2];
        const double r = sqrt(dx * dx + dy * dy + dz * dz);
        for (int d = 0; d < 3; ++d) y[d] += (double)w->weights[i][d] * r;
        if (jac_out && r > 1e-8) {
            const double inv_r = 1.0 / r;
            const double gx = dx * inv_r, gy = dy * inv_r, gz = dz * inv_r;
            for (int d = 0; d < 3; ++d) {
                const double wd = w->weights[i][d];
                J[d][0] += wd * gx;
                J[d][1] += wd * gy;
                J[d][2] += wd * gz;
            }
        }
    }
    for (int d = 0; d < 3; ++d) out[d] = (float)y[d];
    if (jac_out) {
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
                jac_out[r][c] = (float)J[r][c];
    }
}

/* Transforms a surface normal by the cofactor matrix of J (= det(J) * (J^-1)^T),
   which stays well-conditioned without inverting J and preserves orientation. */
static void warp_normal(const float J[3][3], const float n[3], float out[3])
{
    float cof[3][3];
    cross3(J[1], J[2], cof[0]);
    cross3(J[2], J[0], cof[1]);
    cross3(J[0], J[1], cof[2]);
    const float det = dot3(J[0], cof[0]);
    if (det <= 1e-6f) {
        memcpy(out, n, 12);
        return;
    }
    for (int r = 0; r < 3; ++r)
        out[r] = cof[r][0] * n[0] + cof[r][1] * n[1] + cof[r][2] * n[2];
    const float l = len3(out);
    if (l > 1e-8f) {
        out[0] /= l;
        out[1] /= l;
        out[2] /= l;
    } else {
        memcpy(out, n, 12);
    }
}

static bool get_or_fit_warp(uint64_t sig_src, uint64_t sig_dst,
    const BodySurface *src, const float rest_src[RECOMP_COSTUME_DOAX_BONES][3],
    const BodySurface *dst, const float rest_dst[RECOMP_COSTUME_DOAX_BONES][3],
    RbfWarp *out)
{
    lock_cache();
    for (unsigned i = 0; i < REFIT_WARP_CACHE_SLOTS; ++i) {
        if (warp_cache[i].valid && warp_cache[i].sig_src == sig_src && warp_cache[i].sig_dst == sig_dst) {
            *out = warp_cache[i];
            unlock_cache();
            return true;
        }
    }
    unlock_cache();

    if (!fit_rbf_warp(src, rest_src, dst, rest_dst, out)) return false;
    out->sig_src = sig_src;
    out->sig_dst = sig_dst;

    lock_cache();
    for (unsigned i = 0; i < REFIT_WARP_CACHE_SLOTS; ++i) {
        if (warp_cache[i].valid && warp_cache[i].sig_src == sig_src && warp_cache[i].sig_dst == sig_dst) {
            unlock_cache();
            return true;
        }
    }
    warp_cache[warp_cache_next % REFIT_WARP_CACHE_SLOTS] = *out;
    ++warp_cache_next;
    unlock_cache();
    return true;
}

/* ---- Deep cloning and warping helpers ----------------------------------- */

static bool clone_texture(const RecompCostumeTexture *src, unsigned slot, uint32_t tex_index,
    RecompCostumeTexture *dst)
{
    *dst = *src;
    dst->desc.data = 0xd0000000u + slot * 0x00800000u + tex_index * 0x00008000u;
    dst->bytes = malloc(src->byte_count ? src->byte_count : 1u);
    dst->palette = src->palette_count ? malloc(src->palette_count) : NULL;
    if (!dst->bytes || (src->palette_count && !dst->palette)) {
        free(dst->bytes);
        free(dst->palette);
        dst->bytes = dst->palette = NULL;
        return false;
    }
    if (src->byte_count) memcpy(dst->bytes, src->bytes, src->byte_count);
    if (src->palette_count) memcpy(dst->palette, src->palette, src->palette_count);
    return true;
}

static bool clone_part_base(const RecompCostumePart *src, int32_t new_texture,
    uint32_t file_index, RecompCostumePart *dst)
{
    memset(dst, 0, sizeof *dst);
    dst->stride = src->stride;
    dst->fvf = src->fvf;
    dst->primitive = src->primitive;
    dst->vertex_count = src->vertex_count;
    dst->index_count = src->index_count;
    dst->flags = src->flags;
    dst->world_count = src->world_count;
    dst->texture = new_texture;
    dst->file_index = file_index;
    memcpy(dst->bones, src->bones, sizeof dst->bones);
    memcpy(dst->offsets, src->offsets, sizeof dst->offsets);
    dst->has_material = src->has_material;
    memcpy(dst->material, src->material, sizeof dst->material);
    dst->has_alpha_test = src->has_alpha_test;
    dst->alpha_test = src->alpha_test;
    dst->alpha_func = src->alpha_func;
    dst->alpha_ref = src->alpha_ref;
    dst->soft = src->soft;
    memcpy(dst->soft_params, src->soft_params, sizeof dst->soft_params);
    memcpy(dst->source_rotation, src->source_rotation, sizeof dst->source_rotation);
    memcpy(dst->anchor, src->anchor, sizeof dst->anchor);
    dst->hang = src->hang;

    dst->vertices = malloc((size_t)src->vertex_count * src->stride + 1u);
    dst->indices = malloc((size_t)src->index_count * 2u + 2u);
    dst->skinned = malloc((size_t)src->vertex_count * 32u + 32u);
    if (!dst->vertices || !dst->indices || !dst->skinned) return false;
    if (src->vertex_count && src->stride)
        memcpy(dst->vertices, src->vertices, (size_t)src->vertex_count * src->stride);
    if (src->index_count)
        memcpy(dst->indices, src->indices, (size_t)src->index_count * 2u);

    if (src->mask) {
        dst->mask = malloc((size_t)src->vertex_count * sizeof(float) + 4u);
        if (!dst->mask) return false;
        memcpy(dst->mask, src->mask, (size_t)src->vertex_count * sizeof(float));
    }
    if (src->breast_morph && src->breast_morph_count) {
        dst->breast_morph_count = src->breast_morph_count;
        dst->breast_morph = malloc((size_t)src->breast_morph_count * sizeof *dst->breast_morph);
        if (!dst->breast_morph) return false;
        memcpy(dst->breast_morph, src->breast_morph,
            (size_t)src->breast_morph_count * sizeof *dst->breast_morph);
    }
    if (src->joint) {
        dst->joint = calloc(1, sizeof *dst->joint);
        if (!dst->joint) return false;
        *dst->joint = *src->joint;
        dst->joint->stream = NULL;
        dst->joint->words = NULL;
        if (src->joint->stream_count) {
            dst->joint->stream = malloc((size_t)src->joint->stream_count * 32u + 4u);
            if (!dst->joint->stream) return false;
            memcpy(dst->joint->stream, src->joint->stream, (size_t)src->joint->stream_count * 32u);
        }
        if (src->joint->word_count) {
            dst->joint->words = malloc((size_t)src->joint->word_count * 4u + 4u);
            if (!dst->joint->words) return false;
            memcpy(dst->joint->words, src->joint->words, (size_t)src->joint->word_count * 4u);
        }
    }
    if (src->fist && src->flat) {
        dst->hand_bone = src->hand_bone;
        dst->fist = malloc((size_t)src->vertex_count * 12u + 4u);
        dst->flat = malloc((size_t)src->vertex_count * 12u + 4u);
        if (!dst->fist || !dst->flat) return false;
        memcpy(dst->fist, src->fist, (size_t)src->vertex_count * 12u);
        memcpy(dst->flat, src->flat, (size_t)src->vertex_count * 12u);
    }
    if (src->leg && src->leg_count) {
        dst->leg_count = src->leg_count;
        dst->leg_foot = src->leg_foot;
        dst->leg_on_shin = src->leg_on_shin;
        memcpy(dst->leg_inverse, src->leg_inverse, sizeof dst->leg_inverse);
        dst->leg = malloc((size_t)src->leg_count * sizeof *dst->leg + 4u);
        if (!dst->leg) return false;
        memcpy(dst->leg, src->leg, (size_t)src->leg_count * sizeof *dst->leg);
    }
    return true;
}

static void set_translation_mat(float m[16], const float t[3])
{
    memset(m, 0, sizeof(float) * 16u);
    m[0] = m[5] = m[10] = m[15] = 1.0f;
    m[12] = t[0];
    m[13] = t[1];
    m[14] = t[2];
}

static bool is_identity_mat(const float m[16])
{
    for (unsigned r = 0; r < 4u; ++r)
        for (unsigned c = 0; c < 4u; ++c)
            if (fabsf(m[r * 4u + c] - (r == c ? 1.0f : 0.0f)) > 1e-6f) return false;
    return true;
}

/* Reverse clearance pass: after warping suit vertices out of the target skin,
   a coarse suit triangle can still chord slightly below a higher-resolution
   convex skin vertex (e.g. front pelvis on Arthemis). Push any such suit
   triangle's corners slightly outward along the skin normal so the entire
   triangle face clears the skin beneath it. */
static void push_suit_tris_clear_of_skin(RecompCostumePart *p, const RecompD3dVertexLayout *lay,
    const BodySurface *dst_body, const float rest_dst[RECOMP_COSTUME_DOAX_BONES][3])
{
    if (p->vertex_count == 0u || p->index_count < 3u ||
        (p->primitive != RECOMP_D3D_PT_TRIANGLESTRIP && p->primitive != RECOMP_D3D_PT_TRIANGLELIST))
        return;
    const uint32_t ref_bone = p->bones[0];
    if (ref_bone >= RECOMP_COSTUME_DOAX_BONES) return;

    float (*wpos)[3] = malloc((size_t)p->vertex_count * sizeof *wpos);
    float (*wnrm)[3] = malloc((size_t)p->vertex_count * sizeof *wnrm);
    float (*push)[3] = calloc(p->vertex_count, sizeof *push);
    float *push_mag = calloc(p->vertex_count, sizeof *push_mag);
    if (!wpos || !wnrm || !push || !push_mag) {
        free(wpos); free(wnrm); free(push); free(push_mag);
        return;
    }

    float blo[3] = {FLT_MAX, FLT_MAX, FLT_MAX}, bhi[3] = {-FLT_MAX, -FLT_MAX, -FLT_MAX};
    for (uint32_t v = 0; v < p->vertex_count; ++v) {
        const uint8_t *src = p->vertices + (size_t)v * p->stride;
        float lp[3], ln[3] = {0.0f, 1.0f, 0.0f};
        memcpy(lp, src, 12);
        if (lay->normal_offset != RECOMP_D3D_FVF_ABSENT) memcpy(ln, src + lay->normal_offset, 12);
        for (int c = 0; c < 3; ++c) {
            wpos[v][c] = lp[c] + rest_dst[ref_bone][c];
            wnrm[v][c] = ln[c];
            if (wpos[v][c] < blo[c]) blo[c] = wpos[v][c];
            if (wpos[v][c] > bhi[c]) bhi[c] = wpos[v][c];
        }
        normalize3(wnrm[v]);
    }
    const float margin = 0.015f;
    for (int c = 0; c < 3; ++c) { blo[c] -= margin; bhi[c] += margin; }

    const uint32_t step = p->primitive == RECOMP_D3D_PT_TRIANGLESTRIP ? 1u : 3u;
    const uint32_t ntri = (p->index_count - 3u) / step + 1u;
    const float want_h = 0.0018f;

    for (unsigned z = 0; z < REFIT_ZONE_COUNT; ++z) {
        const ZoneVert *svs = dst_body->zone_verts[z];
        const uint32_t nv = dst_body->zone_count[z];
        for (uint32_t si = 0; si < nv; ++si) {
            const float *sp = svs[si].pos;
            const float *sn = svs[si].nrm;
            if (sp[0] < blo[0] || sp[0] > bhi[0] ||
                sp[1] < blo[1] || sp[1] > bhi[1] ||
                sp[2] < blo[2] || sp[2] > bhi[2])
                continue;
            /* Check every suit triangle whose padded AABB contains this skin vertex. */
            for (uint32_t t = 0; t < ntri; ++t) {
                const uint16_t i0 = p->indices[t * step];
                const uint16_t i1 = p->indices[t * step + 1u];
                const uint16_t i2 = p->indices[t * step + 2u];
                if (i0 == i1 || i1 == i2 || i0 == i2 ||
                    i0 >= p->vertex_count || i1 >= p->vertex_count || i2 >= p->vertex_count)
                    continue;
                const float *a = wpos[i0], *b = wpos[i1], *c = wpos[i2];
                const float tminx = a[0] < b[0] ? (a[0] < c[0] ? a[0] : c[0]) : (b[0] < c[0] ? b[0] : c[0]);
                const float tmaxx = a[0] > b[0] ? (a[0] > c[0] ? a[0] : c[0]) : (b[0] > c[0] ? b[0] : c[0]);
                if (sp[0] < tminx - 0.010f || sp[0] > tmaxx + 0.010f) continue;
                const float tminy = a[1] < b[1] ? (a[1] < c[1] ? a[1] : c[1]) : (b[1] < c[1] ? b[1] : c[1]);
                const float tmaxy = a[1] > b[1] ? (a[1] > c[1] ? a[1] : c[1]) : (b[1] > c[1] ? b[1] : c[1]);
                if (sp[1] < tminy - 0.010f || sp[1] > tmaxy + 0.010f) continue;
                const float tminz = a[2] < b[2] ? (a[2] < c[2] ? a[2] : c[2]) : (b[2] < c[2] ? b[2] : c[2]);
                const float tmaxz = a[2] > b[2] ? (a[2] > c[2] ? a[2] : c[2]) : (b[2] > c[2] ? b[2] : c[2]);
                if (sp[2] < tminz - 0.010f || sp[2] > tmaxz + 0.010f) continue;

                SkinTri tri;
                memcpy(tri.a, a, 12); memcpy(tri.b, b, 12); memcpy(tri.c, c, 12);
                memcpy(tri.na, wnrm[i0], 12); memcpy(tri.nb, wnrm[i1], 12); memcpy(tri.nc, wnrm[i2], 12);
                float q[3], qn[3];
                const float d2 = closest_point_tri(sp, &tri, q, qn);
                if (d2 > 0.008f * 0.008f) continue;
                /* Same-facing check: ignore opposite side of body or inside-facing lining. */
                if (dot3(qn, sn) < 0.25f) continue;
                const float diff[3] = {q[0] - sp[0], q[1] - sp[1], q[2] - sp[2]};
                const float signed_h = dot3(diff, sn);
                if (signed_h < -0.006f || signed_h >= want_h) continue;
                /* Require q to project near the skin normal ray (not sideways off a strap edge). */
                const float lat2 = d2 - signed_h * signed_h;
                if (lat2 > 0.004f * 0.004f) continue;
                const float need = want_h - signed_h;
                const uint16_t vi[3] = {i0, i1, i2};
                for (int k = 0; k < 3; ++k) {
                    if (need > push_mag[vi[k]]) {
                        push_mag[vi[k]] = need;
                        for (int ax = 0; ax < 3; ++ax) push[vi[k]][ax] = need * sn[ax];
                    }
                }
            }
        }
    }

    for (uint32_t v = 0; v < p->vertex_count; ++v) {
        if (push_mag[v] <= 0.0f) continue;
        uint8_t *dst_v = p->vertices + (size_t)v * p->stride;
        float lp[3];
        memcpy(lp, dst_v, 12);
        for (int c = 0; c < 3; ++c) lp[c] += push[v][c];
        memcpy(dst_v, lp, 12);
    }

    free(wpos); free(wnrm); free(push); free(push_mag);
}

static bool is_head_bone(uint32_t bone) { return bone == 1u || bone == 17u || bone == 21u; }

/* Warps one suit part from suit_src rest pose into body_src rest pose and
   re-binds its bone offsets to body_src's exact skeleton translations. */
static void warp_suit_part(RecompCostumePart *p, const RbfWarp *warp,
    const BodySurface *src_body, const float rest_src[RECOMP_COSTUME_DOAX_BONES][3],
    const BodySurface *dst_body, const float rest_dst[RECOMP_COSTUME_DOAX_BONES][3])
{
    RecompD3dVertexLayout lay;
    if (!recomp_d3d_fvf_layout(p->fvf, &lay) || p->world_count == 0u) return;
    const uint32_t ref_bone = p->bones[0];
    if (ref_bone >= RECOMP_COSTUME_DOAX_BONES) return;

    /* Head-attached accessories (e.g. cosplay ears/headbands on bone 1) sit
       above the torso landmark region; keep their rigid head-local shape on
       the target head bone rather than extrapolating the torso RBF. */
    if (p->world_count == 1u && is_head_bone(ref_bone)) {
        if (!is_identity_mat(p->offsets[0])) {
            for (uint32_t v = 0; v < p->vertex_count; ++v) {
                float posA[3], nrmA[3], localB[3];
                vertex_rest_world(p, &lay, rest_src, v, posA, nrmA);
                for (int c = 0; c < 3; ++c) localB[c] = posA[c] - rest_src[ref_bone][c];
                uint8_t *dst_v = p->vertices + (size_t)v * p->stride;
                memcpy(dst_v, localB, 12);
                if (lay.normal_offset != RECOMP_D3D_FVF_ABSENT) memcpy(dst_v + lay.normal_offset, nrmA, 12);
            }
            const float zero[3] = {0.0f, 0.0f, 0.0f};
            set_translation_mat(p->offsets[0], zero);
        }
        return;
    }

    if (warp->identity && is_identity_mat(p->offsets[0]) &&
        dist2_3(rest_src[ref_bone], rest_dst[ref_bone]) < 1e-10f) {
        for (uint32_t w = 0; w < p->world_count; ++w) {
            const uint32_t b = p->bones[w];
            float dt[3] = {0.0f, 0.0f, 0.0f};
            if (b < RECOMP_COSTUME_DOAX_BONES)
                for (int c = 0; c < 3; ++c) dt[c] = rest_dst[ref_bone][c] - rest_dst[b][c];
            set_translation_mat(p->offsets[w], dt);
        }
        return;
    }

    uint32_t bi = 0u;
    for (uint32_t v = 0; v < p->vertex_count; ++v) {
        float posA[3], nrmA[3], posB[3], nrmB[3], J[3][3];
        vertex_rest_world(p, &lay, rest_src, v, posA, nrmA);
        eval_rbf(warp, posA, posB, J);
        warp_normal(J, nrmA, nrmB);
        if (bi < p->breast_morph_count && p->breast_morph[bi].vertex == v) {
            if (!warp->identity) {
                for (unsigned t = 0u; t < 6u; ++t) {
                    const float *d = p->breast_morph[bi].delta[t];
                    float out[3];
                    for (int r = 0; r < 3; ++r)
                        out[r] = J[r][0] * d[0] + J[r][1] * d[1] + J[r][2] * d[2];
                    if (isfinite(out[0]) && isfinite(out[1]) && isfinite(out[2])) {
                        const float src_len = len3(d), dst_len = len3(out);
                        if (src_len > 1e-6f && dst_len > 4.0f * src_len) {
                            const float s = (4.0f * src_len) / dst_len;
                            for (int r = 0; r < 3; ++r) out[r] *= s;
                        }
                        memcpy(p->breast_morph[bi].delta[t], out, sizeof out);
                    }
                }
            }
            ++bi;
        }

        /* Closest-triangle clearance guard: preserve original skin clearance for
           vertices that sat within 2.5 cm of same-facing source skin without
           pulling loose accessories inward or pushing torso cloth off an opposite
           arm surface across the armpit. */
        if (!warp->identity) {
            float qA[3], nA[3], distA, signedA;
            float qB[3], nB[3], distB, signedB;
            if (query_closest_skin(src_body, posA, qA, nA, &distA, &signedA) &&
                distA < 0.025f && signedA > -0.0015f && dot3(nrmA, nA) >= 0.25f &&
                query_closest_skin(dst_body, posB, qB, nB, &distB, &signedB) &&
                distB < 0.030f && dot3(nrmB, nB) >= 0.25f) {
                const float target_h = signedA > 0.0012f ? signedA : 0.0012f;
                if (signedB < target_h) {
                    const float push = target_h - signedB;
                    for (int c = 0; c < 3; ++c) posB[c] += push * nB[c];
                }
            }
        }

        uint8_t *dst_v = p->vertices + (size_t)v * p->stride;
        float localB[3];
        for (int c = 0; c < 3; ++c) localB[c] = posB[c] - rest_dst[ref_bone][c];
        memcpy(dst_v, localB, 12);
        if (lay.normal_offset != RECOMP_D3D_FVF_ABSENT) memcpy(dst_v + lay.normal_offset, nrmB, 12);
    }

    if (!warp->identity) push_suit_tris_clear_of_skin(p, &lay, dst_body, rest_dst);

    /* Update bind offsets: vertex coords are now in ref_bone's rest frame, so
       bind w needs pure translation (rest_dst[ref_bone] - rest_dst[bones[w]]). */
    for (uint32_t w = 0; w < p->world_count; ++w) {
        const uint32_t b = p->bones[w];
        float dt[3] = {0.0f, 0.0f, 0.0f};
        if (b < RECOMP_COSTUME_DOAX_BONES)
            for (int c = 0; c < 3; ++c) dt[c] = rest_dst[ref_bone][c] - rest_dst[b][c];
        set_translation_mat(p->offsets[w], dt);
    }

    /* Warp soft-cloth hang anchor if present. */
    if (p->soft && p->hang) {
        float aw[3], bw[3];
        for (int c = 0; c < 3; ++c) aw[c] = p->anchor[c] + rest_src[ref_bone][c];
        eval_rbf(warp, aw, bw, NULL);
        for (int c = 0; c < 3; ++c) p->anchor[c] = bw[c] - rest_dst[ref_bone][c];
    }
}

static void warp_bone_point(const RbfWarp *warp, uint32_t bone,
    const float rest_src[RECOMP_COSTUME_DOAX_BONES][3],
    const float rest_dst[RECOMP_COSTUME_DOAX_BONES][3],
    const float in[3], float out[3], float jac_out[3][3])
{
    if (bone >= RECOMP_COSTUME_DOAX_BONES) {
        memcpy(out, in, 12);
        if (jac_out) {
            memset(jac_out, 0, sizeof(float) * 9u);
            jac_out[0][0] = jac_out[1][1] = jac_out[2][2] = 1.0f;
        }
        return;
    }
    float w_in[3], w_out[3];
    for (int c = 0; c < 3; ++c) w_in[c] = in[c] + rest_src[bone][c];
    eval_rbf(warp, w_in, w_out, jac_out);
    for (int c = 0; c < 3; ++c) out[c] = w_out[c] - rest_dst[bone][c];
}

static float jacobian_axis_scale(const float J[3][3], unsigned axis)
{
    const float col[3] = {J[0][axis], J[1][axis], J[2][axis]};
    const float s = len3(col);
    return (s > 0.25f && s < 4.0f) ? s : 1.0f;
}

static void warp_collider(RecompSuitSkirtCollider *k, const RbfWarp *warp,
    const float rest_src[RECOMP_COSTUME_DOAX_BONES][3],
    const float rest_dst[RECOMP_COSTUME_DOAX_BONES][3])
{
    float J[3][3];
    if (k->type == 3u || k->type == 8u) {
        const bool tapered = k->type == 8u;
        const unsigned ax = tapered || (unsigned)k->p[0] > 2u ? 1u : (unsigned)k->p[0];
        float *centre = k->p + (tapered ? 0 : 1);
        const unsigned o1 = ax == 0u ? 2u : 0u;
        const unsigned o2 = ax == 1u ? 2u : 1u;
        float c0[3] = {0}, c1[3] = {0}, mid[3] = {0}, w0[3], w1[3], wmid[3];
        c0[o1] = c1[o1] = mid[o1] = centre[0];
        c0[o2] = c1[o2] = mid[o2] = centre[1];
        c0[ax] = k->p[4];
        c1[ax] = k->p[5];
        mid[ax] = 0.5f * (k->p[4] + k->p[5]);
        warp_bone_point(warp, k->bone, rest_src, rest_dst, c0, w0, NULL);
        warp_bone_point(warp, k->bone, rest_src, rest_dst, c1, w1, NULL);
        warp_bone_point(warp, k->bone, rest_src, rest_dst, mid, wmid, J);
        centre[0] = 0.5f * (w0[o1] + w1[o1]);
        centre[1] = 0.5f * (w0[o2] + w1[o2]);
        const float scale = 0.5f * (jacobian_axis_scale(J, o1) + jacobian_axis_scale(J, o2));
        k->p[3] *= scale;
        if (tapered) k->p[2] *= scale;
        k->p[4] = w0[ax] < w1[ax] ? w0[ax] : w1[ax];
        k->p[5] = w0[ax] > w1[ax] ? w0[ax] : w1[ax];
    } else if (k->type == 2u) {
        float low[3] = {INFINITY, INFINITY, INFINITY}, high[3] = {-INFINITY, -INFINITY, -INFINITY};
        for (unsigned i = 0; i < 8u; ++i) {
            float corner[3] = {k->p[i & 1u], k->p[2u + (i >> 1 & 1u)], k->p[4u + (i >> 2)]};
            warp_bone_point(warp, k->bone, rest_src, rest_dst, corner, corner, NULL);
            for (unsigned c = 0; c < 3u; ++c) { low[c] = fminf(low[c], corner[c]); high[c] = fmaxf(high[c], corner[c]); }
        }
        for (unsigned c = 0; c < 3u; ++c) { k->p[2u * c] = low[c]; k->p[2u * c + 1u] = high[c]; }
    } else if (k->type == 4u) {
        float c0[3] = {k->p[0], k->p[1], k->p[2]}, wc[3];
        warp_bone_point(warp, k->bone, rest_src, rest_dst, c0, wc, J);
        memcpy(k->p, wc, 12);
        k->p[3] *= (jacobian_axis_scale(J, 0u) + jacobian_axis_scale(J, 1u) + jacobian_axis_scale(J, 2u)) / 3.0f;
    } else if (k->type == 5u) {
        float c0[3] = {k->p[0], k->p[1], k->p[2]}, wc[3];
        warp_bone_point(warp, k->bone, rest_src, rest_dst, c0, wc, J);
        memcpy(k->p, wc, 12);
        for (unsigned c = 0; c < 3u; ++c) k->p[3u + c] *= jacobian_axis_scale(J, c);
    }
}

static void warp_chain_shape(RecompSuitChainShape *sh, const RbfWarp *warp,
    const float rest_src[RECOMP_COSTUME_DOAX_BONES][3],
    const float rest_dst[RECOMP_COSTUME_DOAX_BONES][3])
{
    if (is_head_bone(sh->bone)) return;
    warp_bone_point(warp, sh->bone, rest_src, rest_dst, sh->root, sh->root, NULL);
    for (uint32_t i = 0; i < sh->collider_count; ++i) warp_collider(&sh->collider[i], warp, rest_src, rest_dst);
}

static void warp_skirt_shape(RecompSuitSkirtShape *sh, const RbfWarp *warp,
    const float rest_src[RECOMP_COSTUME_DOAX_BONES][3],
    const float rest_dst[RECOMP_COSTUME_DOAX_BONES][3])
{
    if (is_head_bone(sh->bone)) return;
    float orig_perim = 0.0f, new_perim = 0.0f;
    float old_roots[RECOMP_SUIT_SKIRT_MAX][3];
    for (uint32_t c = 0; c < sh->cols && c < RECOMP_SUIT_SKIRT_MAX; ++c) {
        memcpy(old_roots[c], sh->root[c], 12);
        warp_bone_point(warp, sh->bone, rest_src, rest_dst, old_roots[c], sh->root[c], NULL);
        const float rl = len3(sh->rest[c]);
        if (rl > 1e-6f && sh->length[c] > 1e-6f) {
            const float span = sh->length[c] * (float)(sh->rows > 0u ? sh->rows : 1u);
            float old_tip[3], new_tip[3];
            for (unsigned q = 0; q < 3u; ++q)
                old_tip[q] = old_roots[c][q] + (sh->rest[c][q] / rl) * span;
            warp_bone_point(warp, sh->bone, rest_src, rest_dst, old_tip, new_tip, NULL);
            float dvec[3];
            for (unsigned q = 0; q < 3u; ++q) dvec[q] = new_tip[q] - sh->root[c][q];
            const float new_span = len3(dvec);
            const float ratio = new_span / span;
            if (ratio > 0.5f && ratio < 2.0f) {
                sh->length[c] *= ratio;
                for (unsigned q = 0; q < 3u; ++q) sh->rest[c][q] = (dvec[q] / new_span) * rl;
            }
        }
    }
    for (uint32_t c = 0; c + 1u < sh->cols && c + 1u < RECOMP_SUIT_SKIRT_MAX; ++c) {
        orig_perim += sqrtf(dist2_3(old_roots[c], old_roots[c + 1u]));
        new_perim += sqrtf(dist2_3(sh->root[c], sh->root[c + 1u]));
    }
    if (sh->ring_mode == 0u && sh->cols >= 2u && sh->cols <= RECOMP_SUIT_SKIRT_MAX) {
        orig_perim += sqrtf(dist2_3(old_roots[sh->cols - 1u], old_roots[0]));
        new_perim += sqrtf(dist2_3(sh->root[sh->cols - 1u], sh->root[0]));
    }
    if (orig_perim > 1e-4f && new_perim > 1e-4f) {
        const float ratio = new_perim / orig_perim;
        if (ratio > 0.5f && ratio < 2.0f)
            for (uint32_t r = 0; r < sh->rows && r < RECOMP_SUIT_SKIRT_MAX; ++r)
                sh->spacing[r] *= ratio;
    }
    for (uint32_t i = 0; i < sh->collider_count; ++i) warp_collider(&sh->collider[i], warp, rest_src, rest_dst);
}

static void warp_cloth(McLayer *l, const RbfWarp *warp,
    const float rest_src[RECOMP_COSTUME_DOAX_BONES][3],
    const float rest_dst[RECOMP_COSTUME_DOAX_BONES][3])
{
    if (is_head_bone(l->target_bone)) return;
    for (uint32_t i = 0; i < l->node_count; ++i)
        warp_bone_point(warp, l->target_bone, rest_src, rest_dst, l->nodes[i].rest, l->nodes[i].rest, NULL);
    for (uint32_t i = 0; i < l->pin_count; ++i)
        warp_bone_point(warp, l->pins[i].bone, rest_src, rest_dst, l->pins[i].local, l->pins[i].local, NULL);
    if (!warp->identity) {
        for (uint32_t i = 0; i < l->edge_count; ++i)
            l->edges[i].rest_len = sqrtf(dist2_3(l->nodes[l->edges[i].a].rest, l->nodes[l->edges[i].b].rest));
        for (uint32_t i = 0; i < l->thread_link_count; ++i)
            l->thread_links[i].rest_len = sqrtf(dist2_3(l->nodes[l->thread_links[i].parent].rest,
                l->nodes[l->thread_links[i].child].rest));
    }
    for (uint32_t i = 0; i < l->collider_count; ++i) {
        McCollider *k = &l->colliders[i];
        float p0[3], J[3][3], scale[3], tip[3];
        warp_bone_point(warp, k->bone, rest_src, rest_dst, k->p0, p0, J);
        for (unsigned c = 0; c < 3u; ++c) scale[c] = jacobian_axis_scale(J, c);
        k->radius *= (scale[0] + scale[1] + scale[2]) / 3.0f;
        if (k->type == MC_COLLIDER_CAPSULE) {
            for (unsigned c = 0; c < 3u; ++c) tip[c] = k->p0[c] + k->p1[c];
            warp_bone_point(warp, k->bone, rest_src, rest_dst, tip, tip, NULL);
            for (unsigned c = 0; c < 3u; ++c) k->p1[c] = tip[c] - p0[c];
        } else if (k->type == MC_COLLIDER_ELLIPSOID) {
            for (unsigned c = 0; c < 3u; ++c) k->p1[c] *= scale[c];
        } else if (k->type == MC_COLLIDER_OBB) { /* p1 is its axis */
            for (unsigned c = 0; c < 3u; ++c) k->p2[c] *= scale[c];
        }
        memcpy(k->p0, p0, sizeof p0);
    }
}

/* Draws opaque parts before alpha-blended parts and remaps skirt/chain refs
   (mirroring costume_asset.c:sort_parts_and_remap). */
static bool sort_parts_and_remap(RecompCostumeAsset *a)
{
    uint32_t *remap = calloc(a->part_count ? a->part_count : 1u, sizeof *remap);
    if (!remap) return false;
    for (uint32_t i = 0; i < a->part_count; ++i)
        for (uint32_t j = i + 1u; j < a->part_count; ++j)
            if ((a->parts[i].flags & 1u) > (a->parts[j].flags & 1u)) {
                RecompCostumePart t = a->parts[i];
                a->parts[i] = a->parts[j];
                a->parts[j] = t;
            }
    for (uint32_t k = 0; k < a->part_count; ++k) remap[a->parts[k].file_index] = k;
    for (uint32_t i = 0; i < a->skirt_count; ++i)
        for (uint32_t r = 0; r < a->skirts[i].ref_count; ++r)
            a->skirts[i].ref[r].part = remap[a->skirts[i].ref[r].part];
    for (uint32_t i = 0; i < a->chain_count; ++i)
        for (uint32_t r = 0; r < a->chains[i].ref_count; ++r)
            a->chains[i].ref[r].part = remap[a->chains[i].ref[r].part];
    for (uint32_t i = 0; a->cloth && i < a->cloth->layer_count; ++i)
        for (uint32_t w = 0; w < a->cloth->layers[i].write_count; ++w)
            a->cloth->layers[i].writes[w].obj = (uint16_t)remap[a->cloth->layers[i].writes[w].obj];
    free(remap);
    return true;
}

static void cleanup_partial_asset(RecompCostumeAsset *a)
{
    if (!a) return;
    if (a->textures) {
        for (uint32_t i = 0; i < a->texture_count; ++i) {
            free(a->textures[i].bytes);
            free(a->textures[i].palette);
        }
        free(a->textures);
    }
    if (a->parts) {
        for (uint32_t i = 0; i < a->part_count; ++i) {
            RecompCostumePart *p = &a->parts[i];
            free(p->vertices);
            free(p->indices);
            free(p->skinned);
            free(p->mask);
            free(p->breast_morph);
            free(p->fist);
            free(p->flat);
            free(p->leg);
            if (p->joint) { recomp_suit_joint_free(p->joint); free(p->joint); }
        }
        free(a->parts);
    }
    if (a->skirts) {
        for (uint32_t i = 0; i < a->skirt_count; ++i) free(a->skirts[i].ref);
        free(a->skirts);
    }
    if (a->chains) {
        for (uint32_t i = 0; i < a->chain_count; ++i) free(a->chains[i].ref);
        free(a->chains);
    }
    if (a->cloth) mc_free(a->cloth);
    free(a->cloth);
    memset(a, 0, sizeof *a);
}

bool recomp_suit_refit_compose(const RecompCostumeAsset *body_src,
    const RecompCostumeAsset *suit_src, unsigned slot, RecompCostumeAsset *out)
{
    if (!body_src || !suit_src || !out) return false;

    float rest_dst[RECOMP_COSTUME_DOAX_BONES][3], rest_src[RECOMP_COSTUME_DOAX_BONES][3];
    recomp_costume_rest_bones(body_src, rest_dst);
    recomp_costume_rest_bones(suit_src, rest_src);

    BodySurface dst_surf = {0}, src_surf = {0};
    RbfWarp *warp = calloc(1, sizeof *warp);
    if (!warp || !extract_body_surface(body_src, rest_dst, &dst_surf) ||
        !extract_body_surface(suit_src, rest_src, &src_surf) ||
        !get_or_fit_warp(body_surface_signature(&src_surf, rest_src),
            body_surface_signature(&dst_surf, rest_dst),
            &src_surf, rest_src, &dst_surf, rest_dst, warp)) {
        free(warp);
        body_surface_free(&dst_surf);
        body_surface_free(&src_surf);
        return false;
    }

    /* Copy target girl's skeleton and leg rest metadata. */
    out->relative_count = body_src->relative_count;
    memcpy(out->relative_bone, body_src->relative_bone, sizeof out->relative_bone);
    memcpy(out->relative_parent, body_src->relative_parent, sizeof out->relative_parent);
    memcpy(out->relative, body_src->relative, sizeof out->relative);
    out->hierarchy_count = body_src->hierarchy_count;
    memcpy(out->hierarchy_bone, body_src->hierarchy_bone, sizeof out->hierarchy_bone);
    memcpy(out->hierarchy_parent, body_src->hierarchy_parent, sizeof out->hierarchy_parent);
    memcpy(out->hierarchy_offset, body_src->hierarchy_offset, sizeof out->hierarchy_offset);
    memcpy(out->leg_fitted, body_src->leg_fitted, sizeof out->leg_fitted);
    memcpy(out->leg_rest, body_src->leg_rest, sizeof out->leg_rest);
    out->head_up = body_src->head_up;
    out->head_forward = body_src->head_forward;

    /* Collect referenced textures from body_src's body parts and suit_src's suit parts. */
    int32_t *body_tex_map = malloc((size_t)(body_src->texture_count + 1u) * sizeof *body_tex_map);
    int32_t *suit_tex_map = malloc((size_t)(suit_src->texture_count + 1u) * sizeof *suit_tex_map);
    uint32_t *suit_part_map = malloc((size_t)(suit_src->part_count + 1u) * sizeof *suit_part_map);
    if (!body_tex_map || !suit_tex_map || !suit_part_map) {
        free(body_tex_map);
        free(suit_tex_map);
        free(suit_part_map);
        free(warp);
        body_surface_free(&dst_surf);
        body_surface_free(&src_surf);
        return false;
    }
    for (uint32_t i = 0; i < body_src->texture_count; ++i) body_tex_map[i] = -1;
    for (uint32_t i = 0; i < suit_src->texture_count; ++i) suit_tex_map[i] = -1;
    for (uint32_t i = 0; i < suit_src->part_count; ++i) suit_part_map[i] = UINT32_MAX;

    uint32_t out_tex_count = 0u, out_part_count = 0u;
    for (uint32_t i = 0; i < suit_src->part_count; ++i) {
        const RecompCostumePart *p = &suit_src->parts[i];
        if ((p->flags & 16u) == 0u) continue;
        ++out_part_count;
        if (p->texture >= 0 && (uint32_t)p->texture < suit_src->texture_count && suit_tex_map[p->texture] < 0)
            suit_tex_map[p->texture] = (int32_t)(out_tex_count++);
    }
    for (uint32_t i = 0; i < body_src->part_count; ++i) {
        const RecompCostumePart *p = &body_src->parts[i];
        if ((p->flags & 16u) != 0u) continue;
        ++out_part_count;
        if (p->texture >= 0 && (uint32_t)p->texture < body_src->texture_count && body_tex_map[p->texture] < 0)
            body_tex_map[p->texture] = (int32_t)(out_tex_count++);
    }

    bool ok = out_part_count > 0u;
    out->texture_count = out_tex_count;
    out->textures = ok ? calloc(out_tex_count ? out_tex_count : 1u, sizeof *out->textures) : NULL;
    out->part_count = out_part_count;
    out->parts = ok ? calloc(out_part_count ? out_part_count : 1u, sizeof *out->parts) : NULL;
    ok = ok && out->textures && out->parts;

    for (uint32_t i = 0; ok && i < suit_src->texture_count; ++i)
        if (suit_tex_map[i] >= 0)
            ok = clone_texture(&suit_src->textures[i], slot, (uint32_t)suit_tex_map[i],
                &out->textures[suit_tex_map[i]]);
    for (uint32_t i = 0; ok && i < body_src->texture_count; ++i)
        if (body_tex_map[i] >= 0)
            ok = clone_texture(&body_src->textures[i], slot, (uint32_t)body_tex_map[i],
                &out->textures[body_tex_map[i]]);

    /* Clone and warp suit parts, then clone bare body parts. */
    uint32_t wp = 0u;
    for (uint32_t i = 0; ok && i < suit_src->part_count; ++i) {
        const RecompCostumePart *p = &suit_src->parts[i];
        if ((p->flags & 16u) == 0u) continue;
        const int32_t nt = p->texture >= 0 && (uint32_t)p->texture < suit_src->texture_count
            ? suit_tex_map[p->texture] : -1;
        suit_part_map[i] = wp;
        ok = clone_part_base(p, nt, wp, &out->parts[wp]);
        if (ok) warp_suit_part(&out->parts[wp], warp, &src_surf, rest_src, &dst_surf, rest_dst);
        ++wp;
    }
    for (uint32_t i = 0; ok && i < body_src->part_count; ++i) {
        const RecompCostumePart *p = &body_src->parts[i];
        if ((p->flags & 16u) != 0u) continue;
        const int32_t nt = p->texture >= 0 && (uint32_t)p->texture < body_src->texture_count
            ? body_tex_map[p->texture] : -1;
        ok = clone_part_base(p, nt, wp, &out->parts[wp]);
        ++wp;
    }

    /* Clone and warp suit skirts and chains, remapping part indices. */
    if (ok && suit_src->skirt_count > 0u) {
        out->skirts = calloc(suit_src->skirt_count + 1u, sizeof *out->skirts);
        ok = out->skirts != NULL;
        for (uint32_t i = 0; ok && i < suit_src->skirt_count; ++i) {
            const RecompCostumeAssetSkirt *ks = &suit_src->skirts[i];
            RecompCostumeAssetSkirt *kd = &out->skirts[out->skirt_count];
            kd->shape = ks->shape;
            warp_skirt_shape(&kd->shape, warp, rest_src, rest_dst);
            kd->ref = malloc(((size_t)ks->ref_count + 1u) * sizeof *kd->ref);
            if (!kd->ref) { ok = false; break; }
            uint32_t rn = 0u;
            for (uint32_t r = 0; r < ks->ref_count; ++r) {
                const uint32_t sp = ks->ref[r].part;
                if (sp < suit_src->part_count && suit_part_map[sp] != UINT32_MAX) {
                    kd->ref[rn] = ks->ref[r];
                    kd->ref[rn].part = suit_part_map[sp];
                    if (!warp->identity) {
                        const RecompCostumePart *ps = &suit_src->parts[sp];
                        const RecompCostumePart *pd = &out->parts[suit_part_map[sp]];
                        RecompD3dVertexLayout ls, ld;
                        if (ks->ref[r].vertex < ps->vertex_count && ks->ref[r].vertex < pd->vertex_count &&
                            recomp_d3d_fvf_layout(ps->fvf, &ls) && recomp_d3d_fvf_layout(pd->fvf, &ld)) {
                            float vs_w[3], vd_w[3], ns_w[3], nd_w[3], p_src[3], p_dst[3];
                            vertex_rest_world(ps, &ls, rest_src, ks->ref[r].vertex, vs_w, ns_w);
                            vertex_rest_world(pd, &ld, rest_dst, ks->ref[r].vertex, vd_w, nd_w);
                            for (unsigned q = 0; q < 3u; ++q) p_src[q] = vs_w[q] - ks->ref[r].offset[q];
                            eval_rbf(warp, p_src, p_dst, NULL);
                            for (unsigned q = 0; q < 3u; ++q) kd->ref[rn].offset[q] = vd_w[q] - p_dst[q];
                        }
                    }
                    ++rn;
                }
            }
            if (rn > 0u) {
                kd->ref_count = rn;
                ++out->skirt_count;
            } else {
                free(kd->ref);
                kd->ref = NULL;
            }
        }
    }
    if (ok && suit_src->chain_count > 0u) {
        out->chains = calloc(suit_src->chain_count + 1u, sizeof *out->chains);
        ok = out->chains != NULL;
        for (uint32_t i = 0; ok && i < suit_src->chain_count; ++i) {
            const RecompCostumeAssetChain *ks = &suit_src->chains[i];
            RecompCostumeAssetChain *kd = &out->chains[out->chain_count];
            kd->shape = ks->shape;
            warp_chain_shape(&kd->shape, warp, rest_src, rest_dst);
            kd->tied = ks->tied;
            kd->rope = ks->rope;
            if (kd->tied && !is_head_bone(kd->rope.bone))
                warp_bone_point(warp, kd->rope.bone, rest_src, rest_dst, kd->rope.end, kd->rope.end, NULL);
            kd->ref = malloc(((size_t)ks->ref_count + 1u) * sizeof *kd->ref);
            if (!kd->ref) { ok = false; break; }
            uint32_t rn = 0u;
            for (uint32_t r = 0; r < ks->ref_count; ++r) {
                const uint32_t sp = ks->ref[r].part;
                if (sp < suit_src->part_count && suit_part_map[sp] != UINT32_MAX) {
                    kd->ref[rn] = ks->ref[r];
                    kd->ref[rn].part = suit_part_map[sp];
                    ++rn;
                }
            }
            if (rn > 0u) {
                kd->ref_count = rn;
                ++out->chain_count;
            } else {
                free(kd->ref);
                kd->ref = NULL;
            }
        }
    }

    if (ok && suit_src->cloth) {
        out->cloth = mc_clone(suit_src->cloth);
        ok = out->cloth != NULL;
        for (uint32_t i = 0; ok && i < out->cloth->layer_count; ++i) {
            McLayer *l = &out->cloth->layers[i];
            uint32_t kept = 0u;
            for (uint32_t w = 0; w < l->write_count; ++w) {
                const uint32_t part = suit_part_map[l->writes[w].obj];
                if (part == UINT32_MAX || part > UINT16_MAX) continue;
                l->writes[kept] = l->writes[w];
                l->writes[kept++].obj = (uint16_t)part;
            }
            l->write_count = kept;
            warp_cloth(l, warp, rest_src, rest_dst);
        }
    }

    free(body_tex_map);
    free(suit_tex_map);
    free(suit_part_map);
    free(warp);
    body_surface_free(&dst_surf);
    body_surface_free(&src_surf);

    if (!ok || !sort_parts_and_remap(out)) {
        cleanup_partial_asset(out);
        return false;
    }
    return true;
}
