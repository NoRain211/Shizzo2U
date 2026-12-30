/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "multi_cloth_internal.h"
#include "kernel_abi.h"
#include "live_session.h"

#include <math.h>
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
    CAT_HISTORY = 16u,
    PBD_ITERATIONS = 6u,
    RESET_SETTLE_PASSES = 30u,
};

extern void sub_000587F0(void);
extern void sub_0005A740(void);

typedef struct CatRecord {
    uint32_t start;
    uint32_t end;
    char mcl_path[1024];
} CatRecord;

McSlot mc_slots[RECOMP_MULTI_CLOTH_SLOTS];
bool mc_any_loaded;

static CatRecord g_cats[CAT_HISTORY];
static unsigned g_cat_next;
static uint32_t g_cat_gen;

/* A physics reset seen on a hidden rollback frame, for the next shown one. */
static bool g_pending_reset[RECOMP_MULTI_CLOTH_SLOTS];

void recomp_multi_cloth_reset(void)
{
    for (unsigned s = 0u; s < RECOMP_MULTI_CLOTH_SLOTS; ++s) {
        mc_clear_slot(s);
    }
    memset(g_cats, 0, sizeof g_cats);
    memset(g_pending_reset, 0, sizeof g_pending_reset);
    g_cat_next = 0u;
    ++g_cat_gen;
    mc_any_loaded = false;
}

static void clear_overlapping_cats(uint32_t guest_address, uint32_t size)
{
    const bool has_span = size > 0u && size <= UINT32_MAX - guest_address;
    const uint32_t end = has_span ? guest_address + size : guest_address;
    for (unsigned i = 0u; i < CAT_HISTORY; ++i) {
        if (g_cats[i].start == 0u) continue;
        const bool overlaps = has_span
            ? (g_cats[i].start < end && guest_address < g_cats[i].end)
            : (g_cats[i].start == guest_address || (guest_address >= g_cats[i].start && guest_address < g_cats[i].end));
        if (overlaps) {
            ++g_cat_gen;
            g_cats[i].start = 0u;
            g_cats[i].end = 0u;
            g_cats[i].mcl_path[0] = '\0';
        }
    }
}

void recomp_multi_cloth_note_cat(uint32_t guest_address, uint32_t size, const char *cat_path)
{
    if (cat_path == NULL || size == 0u || size > UINT32_MAX - guest_address) {
        clear_overlapping_cats(guest_address, size <= UINT32_MAX - guest_address ? size : 0u);
        return;
    }
    const size_t len = strlen(cat_path);
    if (len < 4u || len + 1u > sizeof g_cats[0].mcl_path) {
        clear_overlapping_cats(guest_address, size);
        return;
    }
    const char *ext = cat_path + len - 4u;
    if (ext[0] != '.' ||
        (ext[1] != 'c' && ext[1] != 'C') ||
        (ext[2] != 'a' && ext[2] != 'A') ||
        (ext[3] != 't' && ext[3] != 'T')) {
        clear_overlapping_cats(guest_address, size);
        return;
    }
    clear_overlapping_cats(guest_address, size);
    unsigned idx = g_cat_next % CAT_HISTORY;
    for (unsigned i = 0u; i < CAT_HISTORY; ++i) {
        if (g_cats[i].start == 0u) {
            idx = i;
            break;
        }
    }
    if (idx == (g_cat_next % CAT_HISTORY)) ++g_cat_next;
    ++g_cat_gen;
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

/* Row-major 4x4 transforms: out = in * M (translation in row 3). */
static void xform_point(const float m[16], const float in[3], float out[3])
{
    const float x = in[0], y = in[1], z = in[2];
    out[0] = x * m[0] + y * m[4] + z * m[8] + m[12];
    out[1] = x * m[1] + y * m[5] + z * m[9] + m[13];
    out[2] = x * m[2] + y * m[6] + z * m[10] + m[14];
}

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

static bool is_lower_body_bone(uint8_t bone)
{
    return bone == 2u || bone == 3u || bone == 6u || bone == 7u ||
        bone == 9u || bone == 12u || bone == 13u;
}

static void bias_unit_outward(float u[3], const float *pref)
{
    if (pref == NULL) return;
    const float dot = u[0] * pref[0] + u[2] * pref[2];
    if (dot < 0.0f) {
        const float push = -dot + 0.35f;
        u[0] += push * pref[0];
        u[2] += push * pref[2];
    }
}

static bool project_out_of_sphere(float p[3], const float center[3], float r, unsigned fallback_axis, float fallback_sign)
{
    const float dx = p[0] - center[0];
    const float dy = p[1] - center[1];
    const float dz = p[2] - center[2];
    const float d2 = dx * dx + dy * dy + dz * dz;
    if (d2 >= r * r) return false;
    if (d2 > 1e-12f) {
        const float inv = r / sqrtf(d2);
        p[0] = center[0] + dx * inv;
        p[1] = center[1] + dy * inv;
        p[2] = center[2] + dz * inv;
    } else {
        p[fallback_axis] = center[fallback_axis] + fallback_sign * r;
    }
    return true;
}

static bool project_out_of_sphere_biased(float p[3], const float center[3], float r, const float *pref,
    unsigned fallback_axis, float fallback_sign)
{
    if (pref == NULL) {
        return project_out_of_sphere(p, center, r, fallback_axis, fallback_sign);
    }
    if (r <= 1e-6f) return false;
    const float dx = p[0] - center[0];
    const float dy = p[1] - center[1];
    const float dz = p[2] - center[2];
    if (dx * dx + dy * dy + dz * dz >= r * r) return false;
    const float inv_r = 1.0f / r;
    float u[3] = { dx * inv_r, dy * inv_r, dz * inv_r };
    bias_unit_outward(u, pref);
    if (!vec3_normalize(u)) {
        u[0] = pref[0]; u[1] = 0.0f; u[2] = pref[2];
    }
    p[0] = center[0] + u[0] * r;
    p[1] = center[1] + u[1] * r;
    p[2] = center[2] + u[2] * r;
    return true;
}

typedef struct McColPrep {
    const McCollider *col;
    float r;
    float rx, ry, rz;
    float inv_rx, inv_ry, inv_rz;
    float a2, inv_a2, a_len;
    bool use_pref;
} McColPrep;

/* Consecutive colliders on one bone, tested in its space, and the world box
   around them all. */
typedef struct McColRun {
    unsigned bone;
    uint32_t first, end;
    float lo[3], hi[3];
} McColRun;

/* A layer's usable colliders for one step, in file order. */
typedef struct McColPlan {
    uint32_t run_count;
    McColRun runs[MC_MAX_LAYER_COLLIDERS];
    McColPrep prep[MC_MAX_LAYER_COLLIDERS];
} McColPlan;

static bool collide_point_local(const McColPrep *prep, float p[3], const float *pref)
{
    const McCollider *c = prep->col;
    if (c->type == MC_COLLIDER_SPHERE) {
        return project_out_of_sphere_biased(p, c->p0, prep->r, pref, 1u, 1.0f);
    }
    if (c->type == MC_COLLIDER_CAPSULE) {
        const float r = prep->r;
        const float ax = c->p1[0], ay = c->p1[1], az = c->p1[2];
        float t = prep->a2 > 1e-12f
            ? ((p[0] - c->p0[0]) * ax + (p[1] - c->p0[1]) * ay + (p[2] - c->p0[2]) * az) * prep->inv_a2
            : 0.0f;
        if (t < 0.0f) t = 0.0f;
        else if (t > 1.0f) t = 1.0f;
        const float q[3] = { c->p0[0] + ax * t, c->p0[1] + ay * t, c->p0[2] + az * t };
        const float dx = p[0] - q[0], dy = p[1] - q[1], dz = p[2] - q[2];
        const float d2 = dx * dx + dy * dy + dz * dz;
        if (d2 >= r * r) return false;
        if (pref != NULL) {
            return project_out_of_sphere_biased(p, q, r, pref, 2u, -1.0f);
        }
        if (d2 > 1e-12f || prep->a2 <= 1e-12f) {
            return project_out_of_sphere(p, q, r, 2u, -1.0f);
        }
        /* Node lies on the capsule centerline: push perpendicular to the capsule axis. */
        const float ref[3] = { fabsf(az) < 0.9f * prep->a_len ? 0.0f : 1.0f, 0.0f, fabsf(az) < 0.9f * prep->a_len ? 1.0f : 0.0f };
        float perp[3];
        vec3_cross(c->p1, ref, perp);
        if (!vec3_normalize(perp)) { perp[0] = 1.0f; perp[1] = 0.0f; perp[2] = 0.0f; }
        p[0] = q[0] + perp[0] * r;
        p[1] = q[1] + perp[1] * r;
        p[2] = q[2] + perp[2] * r;
        return true;
    }
    if (c->type == MC_COLLIDER_ELLIPSOID) {
        const float rx = prep->rx, ry = prep->ry, rz = prep->rz;
        float u[3] = {
            (p[0] - c->p0[0]) * prep->inv_rx,
            (p[1] - c->p0[1]) * prep->inv_ry,
            (p[2] - c->p0[2]) * prep->inv_rz,
        };
        float d2 = u[0] * u[0] + u[1] * u[1] + u[2] * u[2];
        if (d2 >= 1.0f) return false;
        bias_unit_outward(u, pref);
        d2 = u[0] * u[0] + u[1] * u[1] + u[2] * u[2];
        if (d2 > 1e-12f) {
            const float inv = 1.0f / sqrtf(d2);
            p[0] = c->p0[0] + u[0] * inv * rx;
            p[1] = c->p0[1] + u[1] * inv * ry;
            p[2] = c->p0[2] + u[2] * inv * rz;
        } else if (pref != NULL) {
            p[0] = c->p0[0] + pref[0] * rx;
            p[1] = c->p0[1];
            p[2] = c->p0[2] + pref[2] * rz;
        } else {
            p[2] = c->p0[2] - rz;
        }
        return true;
    }
    if (c->type == MC_COLLIDER_OBB) {
        const float hx = prep->rx, hy = prep->ry, hz = prep->rz;
        const float *bx = c->obb_x, *by = c->obb_y, *bz = c->obb_z;

        const float rel[3] = { p[0] - c->p0[0], p[1] - c->p0[1], p[2] - c->p0[2] };
        float lx = rel[0] * bx[0] + rel[1] * bx[1] + rel[2] * bx[2];
        float ly = rel[0] * by[0] + rel[1] * by[1] + rel[2] * by[2];
        float lz = rel[0] * bz[0] + rel[1] * bz[1] + rel[2] * bz[2];
        if (fabsf(lx) >= hx || fabsf(ly) >= hy || fabsf(lz) >= hz) return false;

        bool pushed = false;
        if (pref != NULL) {
            const float px_dir = pref[0] * bx[0] + pref[2] * bx[2];
            const float pz_dir = pref[0] * bz[0] + pref[2] * bz[2];
            if ((lx * prep->inv_rx) * px_dir + (lz * prep->inv_rz) * pz_dir < 0.0f) {
                if (fabsf(pz_dir) >= fabsf(px_dir)) lz = pz_dir >= 0.0f ? hz : -hz;
                else lx = px_dir >= 0.0f ? hx : -hx;
                pushed = true;
            }
        }
        if (!pushed) {
            const float px = hx - fabsf(lx), py = hy - fabsf(ly), pz = hz - fabsf(lz);
            if (px <= py && px <= pz) lx = lx >= 0.0f ? hx : -hx;
            else if (py <= pz) ly = ly >= 0.0f ? hy : -hy;
            else lz = lz >= 0.0f ? hz : -hz;
        }

        p[0] = c->p0[0] + lx * bx[0] + ly * by[0] + lz * bz[0];
        p[1] = c->p0[1] + lx * bx[1] + ly * by[1] + lz * bz[1];
        p[2] = c->p0[2] + lx * bx[2] + ly * by[2] + lz * bz[2];
        return true;
    }
    return false;
}

static void apply_pair_correction(float *pa, uint32_t fa, float *pb, uint32_t fb,
    float dx, float dy, float dz, float diff, bool one_way)
{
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
        pa[0] += dx * h; pa[1] += dy * h; pa[2] += dz * h;
        pb[0] -= dx * h; pb[1] -= dy * h; pb[2] -= dz * h;
    }
}

static void solve_distance(McLayer *l, uint16_t ia, uint16_t ib, float rest_len, float stiffness, bool one_way)
{
    const uint32_t fa = l->nodes[ia].is_free;
    const uint32_t fb = l->nodes[ib].is_free;
    if (!fa && !fb) return;
    float *pa = &l->pos[(size_t)ia * 3u];
    float *pb = &l->pos[(size_t)ib * 3u];
    const float dx = pb[0] - pa[0], dy = pb[1] - pa[1], dz = pb[2] - pa[2];
    const float d2 = dx * dx + dy * dy + dz * dz;
    if (d2 <= 1e-12f) return;
    const float dist = sqrtf(d2);
    if (one_way && dist <= rest_len) return;
    apply_pair_correction(pa, fa, pb, fb, dx, dy, dz, (dist - rest_len) / dist * stiffness, one_way);
}

static void solve_cohesion_pair(float *pa, uint32_t fa, float *pb, uint32_t fb,
    float rest_len, float stiff_pull, float stiff_push)
{
    if (!fa && !fb) return;
    const float dx = pb[0] - pa[0], dy = pb[1] - pa[1], dz = pb[2] - pa[2];
    const float d2 = dx * dx + dy * dy + dz * dz;
    if (d2 <= 1e-12f) return;
    const float dist = sqrtf(d2);
    const float min_len = rest_len * 0.92f;
    float diff = 0.0f;
    if (dist > rest_len && stiff_pull > 0.0f) diff = (dist - rest_len) / dist * stiff_pull;
    else if (dist < min_len && stiff_push > 0.0f) diff = (dist - min_len) / dist * stiff_push;
    else return;
    apply_pair_correction(pa, fa, pb, fb, dx, dy, dz, diff, false);
}

static void apply_pins(McLayer *l, const float bone_fwd[MC_BONE_COUNT][16])
{
    for (uint32_t i = 0u; i < l->pin_count; ++i) {
        float w[3];
        xform_point(bone_fwd[l->pins[i].bone], l->pins[i].local, w);
        const uint32_t ni = l->pins[i].node;
        l->pos[ni * 3u + 0u] = l->prev[ni * 3u + 0u] = w[0];
        l->pos[ni * 3u + 1u] = l->prev[ni * 3u + 1u] = w[1];
        l->pos[ni * 3u + 2u] = l->prev[ni * 3u + 2u] = w[2];
    }
}

static void apply_root_guidance(const McLayer *l, const float m_target[16], uint32_t idx, float *p)
{
    const float rs = l->root_stiff[idx];
    if (rs <= 0.0f) return;
    float rw[3];
    xform_point(m_target, l->nodes[idx].rest, rw);
    p[0] += (rw[0] - p[0]) * rs;
    p[1] += (rw[1] - p[1]) * rs;
    p[2] += (rw[2] - p[2]) * rs;
}

static bool prepare_layer(McLayer *l, const float bone_fwd[MC_BONE_COUNT][16], bool force_reset, bool paused,
    bool *out_reset)
{
    const float *m_target = bone_fwd[l->target_bone];
    float anchor[3];
    if (l->pin_count > 0u) xform_point(bone_fwd[l->pins[0].bone], l->pins[0].local, anchor);
    else xform_point(m_target, l->nodes[0].rest, anchor);

    bool reset = force_reset || !l->initialized;
    float head_dx = 0.0f, head_dy = 0.0f, head_dz = 0.0f;
    if (!reset) {
        head_dx = anchor[0] - l->last_anchor[0];
        head_dy = anchor[1] - l->last_anchor[1];
        head_dz = anchor[2] - l->last_anchor[2];
        if (head_dx * head_dx + head_dy * head_dy + head_dz * head_dz > 0.65f * 0.65f) reset = true;
    }
    memcpy(l->last_anchor, anchor, sizeof anchor);
    *out_reset = reset;

    if (reset) {
        for (uint32_t i = 0u; i < l->node_count; ++i) {
            float w[3];
            xform_point(m_target, l->nodes[i].rest, w);
            l->pos[i * 3u + 0u] = l->prev[i * 3u + 0u] = w[0];
            l->pos[i * 3u + 1u] = l->prev[i * 3u + 1u] = w[1];
            l->pos[i * 3u + 2u] = l->prev[i * 3u + 2u] = w[2];
        }
        apply_pins(l, bone_fwd);
        return true;
    }

    if (paused) return false;

    /* Carry part of root translation directly into free nodes so dashes and throws stay cohesive.
       Pelvis-mounted skirts follow root motion tightly so forward dashes do not drive legs through the hem. */
    const bool is_skirt = (l->target_bone == 2u);
    const float carry_frac = is_skirt ? 0.78f : 0.45f;
    float carry_dx = head_dx * carry_frac, carry_dy = head_dy * carry_frac, carry_dz = head_dz * carry_frac;
    const float rem_dx = head_dx - carry_dx, rem_dy = head_dy - carry_dy, rem_dz = head_dz - carry_dz;
    const float rem_len = sqrtf(rem_dx * rem_dx + rem_dy * rem_dy + rem_dz * rem_dz);
    const float max_lag = is_skirt ? 0.015f : 0.035f;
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
        apply_root_guidance(l, m_target, i, p);
    }

    apply_pins(l, bone_fwd);
    return true;
}

static void solve_layer_constraints(McLayer *l)
{
    const bool is_hair = (l->target_bone == 1u);
    const float st_struct = is_hair ? fmaxf(l->stiff_struct * 0.88f, 0.84f) : l->stiff_struct * 0.85f;
    const float st_shear = is_hair ? fmaxf(l->stiff_shear, 0.52f) : l->stiff_shear * 0.70f;
    const float st_bend = is_hair ? fmaxf(l->stiff_bend, 0.26f) : l->stiff_bend * 0.70f;

    for (uint32_t e = 0u; e < l->edge_count; ++e) {
        const McEdge *ed = &l->edges[e];
        const float st = ed->kind == 1u ? st_struct : ed->kind == 2u ? st_shear : st_bend;
        if (st > 0.0f) solve_distance(l, ed->a, ed->b, ed->rest_len, st, false);
    }
    for (uint32_t t = 0u; t < l->thread_link_count; ++t) {
        const McThreadLink *tl = &l->thread_links[t];
        solve_distance(l, tl->parent, tl->child, tl->rest_len * 1.02f, 0.82f, true);
    }
    for (uint32_t c = 0u; c < l->cohesion_count; ++c) {
        const McCohesion *ch = &l->cohesions[c];
        solve_cohesion_pair(&l->pos[(size_t)ch->a * 3u], l->nodes[ch->a].is_free,
            &l->pos[(size_t)ch->b * 3u], l->nodes[ch->b].is_free,
            ch->rest_len, ch->stiff_pull, ch->stiff_push);
    }
}

static void solve_layer_links(McSlot *slot, const bool layer_mask[RECOMP_MULTI_CLOTH_MAX_LAYERS])
{
    for (uint32_t k = 0u; k < slot->layer_link_count; ++k) {
        const McLayerLink *ll = &slot->layer_links[k];
        if (!layer_mask[ll->layer_a] || !layer_mask[ll->layer_b]) continue;
        McLayer *la = &slot->layers[ll->layer_a];
        McLayer *lb = &slot->layers[ll->layer_b];
        solve_cohesion_pair(&la->pos[(size_t)ll->node_a * 3u], la->nodes[ll->node_a].is_free,
            &lb->pos[(size_t)ll->node_b * 3u], lb->nodes[ll->node_b].is_free,
            ll->rest_len, ll->stiff_pull, 0.0f);
    }
}

static bool g_no_culling;

void mc_disable_culling_for_test(bool disable) { g_no_culling = disable; }

/* Whether the matrix only turns and moves points, so distances in bone space
   are world distances. NaN fails. */
static bool is_rigid(const float m[16])
{
    for (unsigned a = 0u; a < 3u; ++a) {
        for (unsigned b = a; b < 3u; ++b) {
            const float *u = &m[a * 4u], *v = &m[b * 4u];
            const float dot = u[0] * v[0] + u[1] * v[1] + u[2] * v[2];
            if (!(fabsf(dot - (a == b ? 1.0f : 0.0f)) < 1e-3f)) return false;
        }
    }
    return true;
}

/* Grows the run's world box by a ball of radius r around a bone-space point.
   The colliders are tested through bone_inv, so the point must survive the
   round trip; if it does not, the box is everything. The padding (1% + 2 mm)
   covers what is_rigid and this check let through, plus rounding. */
static void grow_run(McColRun *run, const float fwd[16], const float inv[16], const float p[3], float r)
{
    float w[3], back[3];
    xform_point(fwd, p, w);
    xform_point(inv, w, back);
    const float reach = r * 1.01f + 0.002f;
    const bool ok = fabsf(back[0] - p[0]) < 5e-4f && fabsf(back[1] - p[1]) < 5e-4f && fabsf(back[2] - p[2]) < 5e-4f;
    for (unsigned k = 0u; k < 3u; ++k) {
        run->lo[k] = fminf(run->lo[k], ok ? w[k] - reach : -INFINITY);
        run->hi[k] = fmaxf(run->hi[k], ok ? w[k] + reach : INFINITY);
    }
}

static void plan_layer_colliders(McColPlan *plan, const McLayer *l, const float bone_fwd[MC_BONE_COUNT][16],
    const float bone_inv[MC_BONE_COUNT][16])
{
    const bool is_skirt = (l->target_bone == 2u);
    const uint32_t col_count = l->free_node_count > 0u ? l->collider_count : 0u;
    uint32_t count = 0u;
    McColRun *run = NULL;
    bool rigid = false;
    plan->run_count = 0u;
    for (uint32_t c = 0u; c < col_count; ++c) {
        const McCollider *col = &l->colliders[c];
        McColPrep prep = { .col = col, .use_pref = is_skirt && is_lower_body_bone(col->bone) };
        const float margin = !is_skirt ? 0.0f : (col->bone == 2u ? 0.018f : 0.012f);
        float reach;
        if (col->type == MC_COLLIDER_SPHERE) {
            reach = prep.r = col->radius + margin;
        } else if (col->type == MC_COLLIDER_CAPSULE) {
            reach = prep.r = col->radius + margin;
            prep.a2 = col->p1[0] * col->p1[0] + col->p1[1] * col->p1[1] + col->p1[2] * col->p1[2];
            if (prep.a2 > 1e-12f) {
                prep.inv_a2 = 1.0f / prep.a2;
                prep.a_len = sqrtf(prep.a2);
            }
        } else if (col->type == MC_COLLIDER_ELLIPSOID || col->type == MC_COLLIDER_OBB) {
            const float *half = col->type == MC_COLLIDER_ELLIPSOID ? col->p1 : col->p2;
            if (!(half[0] > 1e-6f && half[1] > 1e-6f && half[2] > 1e-6f)) continue;
            prep.rx = half[0] + margin;
            prep.ry = half[1] + margin;
            prep.rz = half[2] + margin;
            prep.inv_rx = 1.0f / prep.rx;
            prep.inv_ry = 1.0f / prep.ry;
            prep.inv_rz = 1.0f / prep.rz;
            reach = col->type == MC_COLLIDER_ELLIPSOID ? fmaxf(prep.rx, fmaxf(prep.ry, prep.rz))
                : sqrtf(prep.rx * prep.rx + prep.ry * prep.ry + prep.rz * prep.rz);
        } else {
            continue;
        }
        const float *fwd = bone_fwd[col->bone], *inv = bone_inv[col->bone];
        if (run == NULL || run->bone != col->bone) {
            run = &plan->runs[plan->run_count++];
            *run = (McColRun){ .bone = col->bone, .first = count,
                .lo = { INFINITY, INFINITY, INFINITY }, .hi = { -INFINITY, -INFINITY, -INFINITY } };
            rigid = !g_no_culling && is_rigid(inv);
        }
        if (!rigid) reach = INFINITY;
        grow_run(run, fwd, inv, col->p0, reach);
        if (col->type == MC_COLLIDER_CAPSULE) {
            const float tip[3] = { col->p0[0] + col->p1[0], col->p0[1] + col->p1[1], col->p0[2] + col->p1[2] };
            grow_run(run, fwd, inv, tip, reach);
        }
        plan->prep[count++] = prep;
        run->end = count;
    }
}

static void solve_layer_colliders(McLayer *l, const McColPlan *plan, const float bone_fwd[MC_BONE_COUNT][16],
    const float bone_inv[MC_BONE_COUNT][16], float floor_y, bool is_reset, bool last_iter)
{
    const bool is_skirt = (l->target_bone == 2u);
    if (plan->run_count > 0u) {
        const float *pref_base = l->root_stiff + (size_t)l->node_count;
        for (uint32_t fi = 0u; fi < l->free_node_count; ++fi) {
            const uint32_t i = l->free_nodes[fi];
            float *dst_wp = &l->pos[i * 3u];
            float wp[3] = { dst_wp[0], dst_wp[1], dst_wp[2] };
            const float ox = wp[0], oy = wp[1], oz = wp[2];
            const float *pref_ptr = NULL;
            if (is_skirt) {
                const float *node_pref = &pref_base[i * 3u];
                if (node_pref[0] != 0.0f || node_pref[2] != 0.0f) pref_ptr = node_pref;
            }
            unsigned hit_count = 0u;
            for (uint32_t r = 0u; r < plan->run_count; ++r) {
                const McColRun *run = &plan->runs[r];
                /* Outside the box no test could hit; NaN goes on to them. */
                if (wp[0] < run->lo[0] || wp[0] > run->hi[0] || wp[1] < run->lo[1] ||
                    wp[1] > run->hi[1] || wp[2] < run->lo[2] || wp[2] > run->hi[2]) continue;
                float lp[3];
                const unsigned hits_before = hit_count;
                xform_point(bone_inv[run->bone], wp, lp);
                for (uint32_t c = run->first; c < run->end; ++c) {
                    const McColPrep *cp = &plan->prep[c];
                    if (collide_point_local(cp, lp, cp->use_pref ? pref_ptr : NULL)) ++hit_count;
                }
                if (hit_count != hits_before) xform_point(bone_fwd[run->bone], lp, wp);
            }
            if (hit_count == 0u) continue;
            dst_wp[0] = wp[0];
            dst_wp[1] = wp[1];
            dst_wp[2] = wp[2];
            if (!is_reset) {
                float *pr = &l->prev[i * 3u];
                pr[0] += wp[0] - ox;
                pr[1] += wp[1] - oy;
                pr[2] += wp[2] - oz;
                if (last_iter) {
                    for (unsigned h = 0u; h < hit_count; ++h) {
                        pr[0] += (wp[0] - pr[0]) * 0.18f;
                        pr[1] += (wp[1] - pr[1]) * 0.18f;
                        pr[2] += (wp[2] - pr[2]) * 0.18f;
                    }
                }
            }
        }
    }
    if (!is_reset) {
        /* Both feet can be airborne during a knockdown. Keep the hair collision
           plane below the lowest head, chest or pelvis joint in that pose. */
        if (l->target_bone == 1u) {
            const float body_y = fminf(bone_fwd[0][13], fminf(bone_fwd[1][13], bone_fwd[2][13]));
            floor_y = fminf(floor_y, body_y - 0.10f);
        }
        for (uint32_t fi = 0u; fi < l->free_node_count; ++fi) {
            const uint32_t i = l->free_nodes[fi];
            if (l->pos[i * 3u + 1u] < floor_y) {
                const float dy = floor_y - l->pos[i * 3u + 1u];
                l->pos[i * 3u + 1u] = floor_y;
                l->prev[i * 3u + 1u] += dy;
            }
        }
    }
}

static bool guest_span_valid(uint32_t address, size_t width, uint32_t alignment)
{
    if (address == 0u || address % alignment != 0u) return false;
    const uint32_t window = address & ~(RECOMP_XBOX_RAM_SIZE - 1u);
    const uint32_t offset = address & (RECOMP_XBOX_RAM_SIZE - 1u);
    return (window == 0u || window == RECOMP_XBOX_CACHED_ALIAS ||
        window == RECOMP_XBOX_PHYSICAL_ALIAS) && width <= RECOMP_XBOX_RAM_SIZE - offset;
}

static void finalize_layer(McLayer *l, const float bone_inv[MC_BONE_COUNT][16], uint32_t obj_table,
    bool is_reset, bool active)
{
    const float *m_target_inv = bone_inv[l->target_bone];

    if (is_reset) {
        memcpy(l->prev, l->pos, (size_t)l->node_count * 3u * sizeof(float));
        l->initialized = true;
    } else if (active) {
        const float max_post_vel = 0.032f;
        for (uint32_t i = 0u; i < l->node_count; ++i) {
            if (!l->nodes[i].is_free) continue;
            const float *p = &l->pos[i * 3u];
            float *pr = &l->prev[i * 3u];
            const float vx = p[0] - pr[0], vy = p[1] - pr[1], vz = p[2] - pr[2];
            const float v2 = vx * vx + vy * vy + vz * vz;
            if (v2 > max_post_vel * max_post_vel) {
                const float s = max_post_vel / sqrtf(v2);
                pr[0] = p[0] - vx * s;
                pr[1] = p[1] - vy * s;
                pr[2] = p[2] - vz * s;
            }
        }
    }

    memset(l->norm, 0, (size_t)l->node_count * 3u * sizeof(float));
    for (uint32_t t = 0u; t < l->tri_count; ++t) {
        const float *pa = &l->pos[(size_t)l->tris[t].a * 3u];
        const float *pb = &l->pos[(size_t)l->tris[t].b * 3u];
        const float *pc = &l->pos[(size_t)l->tris[t].c * 3u];
        const float e1[3] = { pb[0] - pa[0], pb[1] - pa[1], pb[2] - pa[2] };
        const float e2[3] = { pc[0] - pa[0], pc[1] - pa[1], pc[2] - pa[2] };
        float n[3];
        vec3_cross(e1, e2, n);
        const uint16_t idx[3] = { l->tris[t].a, l->tris[t].b, l->tris[t].c };
        for (unsigned k = 0u; k < 3u; ++k) {
            float *dst = &l->norm[(size_t)idx[k] * 3u];
            dst[0] += n[0]; dst[1] += n[1]; dst[2] += n[2];
        }
    }
    for (uint32_t i = 0u; i < l->node_count; ++i) {
        if (!vec3_normalize(&l->norm[i * 3u])) {
            l->norm[i * 3u + 0u] = 0.0f;
            l->norm[i * 3u + 1u] = 1.0f;
            l->norm[i * 3u + 2u] = 0.0f;
        }
    }

    uint16_t cached_obj = 0xffffu;
    uint32_t cached_vb = 0u;
    uint32_t cached_vb_bytes = 0u;
    for (uint32_t w = 0u; w < l->write_count; ++w) {
        const McWrite *wr = &l->writes[w];
        if (wr->obj != cached_obj) {
            cached_obj = wr->obj;
            cached_vb = 0u;
            cached_vb_bytes = 0u;
            const uint32_t obj_ptr = *recomp_memory_u32(obj_table + (uint32_t)wr->obj * 4u);
            /* XPR objects follow packed 16-bit index lists, so their fields
               may straddle a word boundary. The resource handles stay aligned. */
            if (guest_span_valid(obj_ptr, 0x28u, 2u)) {
                uint32_t vn, vb_handle;
                memcpy(&vn, recomp_memory(obj_ptr + 0x20u, 4u), sizeof vn);
                memcpy(&vb_handle, recomp_memory(obj_ptr + 0x24u, 4u), sizeof vb_handle);
                if (guest_span_valid(vb_handle, 8u, 4u) &&
                    vn > 0u && vn <= RECOMP_XBOX_RAM_SIZE / 32u) {
                    cached_vb = *recomp_memory_u32(vb_handle + 4u) & (RECOMP_XBOX_RAM_SIZE - 1u);
                    cached_vb_bytes = vn * 32u;
                }
            }
        }
        if (cached_vb == 0u || cached_vb_bytes < 24u) continue;
        const uint32_t off = wr->vb_offset & 0x7fffffffu;
        if ((off & 31u) != 0u || off > cached_vb_bytes - 24u ||
            cached_vb > RECOMP_XBOX_RAM_SIZE - 24u - off) {
            continue;
        }
        float lp[3], ln[3];
        xform_point(m_target_inv, &l->pos[(size_t)wr->node * 3u], lp);
        xform_dir(m_target_inv, &l->norm[(size_t)wr->node * 3u], ln);
        vec3_normalize(ln);
        if ((wr->vb_offset & 0x80000000u) != 0u) {
            ln[0] = -ln[0]; ln[1] = -ln[1]; ln[2] = -ln[2];
        }
        if (!isfinite(lp[0]) || !isfinite(lp[1]) || !isfinite(lp[2]) ||
            !isfinite(ln[0]) || !isfinite(ln[1]) || !isfinite(ln[2])) {
            continue;
        }
        float *dst = (float *)recomp_memory(cached_vb + off, 24u);
        dst[0] = lp[0]; dst[1] = lp[1]; dst[2] = lp[2];
        dst[3] = ln[0]; dst[4] = ln[1]; dst[5] = ln[2];
    }
}

void recomp_multi_cloth_step_slot(unsigned bone_slot, unsigned phys_slot, bool force_reset)
{
    if (phys_slot >= RECOMP_MULTI_CLOTH_SLOTS || bone_slot >= RECOMP_MULTI_CLOTH_SLOTS) return;
    McSlot *slot = &mc_slots[phys_slot];
    if (slot->layer_count == 0u) return;

    const bool paused = *recomp_memory(GUEST_TASKS_SUSPENDED, 1u) != 0u;
    const uint32_t obj_table = GUEST_OBJECTS_BASE + (phys_slot << 9);
    float bone_fwd[MC_BONE_COUNT][16];
    float bone_inv[MC_BONE_COUNT][16];
    memcpy(bone_fwd, recomp_memory(GUEST_BONE_FWD_BASE + (bone_slot << 11), sizeof bone_fwd), sizeof bone_fwd);
    memcpy(bone_inv, recomp_memory(GUEST_BONE_INV_BASE + (bone_slot << 11), sizeof bone_inv), sizeof bone_inv);

    float floor_y = bone_fwd[3][13];
    if (bone_fwd[9][13] < floor_y) floor_y = bone_fwd[9][13];
    floor_y -= 0.04f;

    bool layer_reset[RECOMP_MULTI_CLOTH_MAX_LAYERS] = { false };
    bool layer_active[RECOMP_MULTI_CLOTH_MAX_LAYERS] = { false };
    bool layer_step[RECOMP_MULTI_CLOTH_MAX_LAYERS] = { false };
    bool any_reset = false, any_step = false;
    static McColPlan plans[RECOMP_MULTI_CLOTH_MAX_LAYERS]; /* the bones hold still through a step */
    for (uint32_t i = 0u; i < slot->layer_count; ++i) {
        layer_active[i] = prepare_layer(&slot->layers[i], bone_fwd, force_reset, paused, &layer_reset[i]);
        layer_step[i] = layer_active[i] && !layer_reset[i];
        if (layer_reset[i]) any_reset = true;
        if (layer_step[i]) any_step = true;
        if (layer_active[i]) plan_layer_colliders(&plans[i], &slot->layers[i], bone_fwd, bone_inv);
    }

    if (any_reset) {
        for (unsigned pass = 0u; pass < RESET_SETTLE_PASSES; ++pass) {
            for (uint32_t i = 0u; i < slot->layer_count; ++i) {
                if (!layer_reset[i]) continue;
                McLayer *l = &slot->layers[i];
                const float *m_target = bone_fwd[l->target_bone];
                const float grav_y = l->gravity * 0.78f;
                for (uint32_t n = 0u; n < l->node_count; ++n) {
                    if (!l->nodes[n].is_free) continue;
                    float *p = &l->pos[n * 3u];
                    p[1] += grav_y;
                    apply_root_guidance(l, m_target, n, p);
                }
                for (unsigned iter = 0u; iter < 3u; ++iter) solve_layer_constraints(l);
            }
            solve_layer_links(slot, layer_reset);
            for (uint32_t i = 0u; i < slot->layer_count; ++i) {
                if (layer_reset[i]) solve_layer_colliders(&slot->layers[i], &plans[i], bone_fwd, bone_inv, floor_y, true, false);
            }
        }
    }

    if (any_step) {
        for (unsigned iter = 0u; iter < PBD_ITERATIONS; ++iter) {
            const bool last_iter = (iter + 1u == PBD_ITERATIONS);
            for (uint32_t i = 0u; i < slot->layer_count; ++i) {
                if (layer_step[i]) solve_layer_constraints(&slot->layers[i]);
            }
            solve_layer_links(slot, layer_step);
            for (uint32_t i = 0u; i < slot->layer_count; ++i) {
                if (layer_step[i]) solve_layer_colliders(&slot->layers[i], &plans[i], bone_fwd, bone_inv, floor_y, false, last_iter);
            }
        }
    }

    for (uint32_t i = 0u; i < slot->layer_count; ++i) {
        finalize_layer(&slot->layers[i], bone_inv, obj_table, layer_reset[i], layer_active[i]);
    }
}

void recomp_multi_cloth_physics_init_with_base(RecompFunction base)
{
    const uint32_t slot = kernel_arg(1u);
    const uint32_t phys_table = kernel_arg(2u);
    (base != NULL ? base : sub_000587F0)();
    if (slot >= RECOMP_MULTI_CLOTH_SLOTS) return;
    const char *mcl = find_mcl_for_phys(phys_table);
    if (mcl == NULL || !mc_load_mcl_file(slot, mcl)) {
        mc_clear_slot(slot);
    }
}

static void physics_init_hook(void)
{
    recomp_multi_cloth_physics_init_with_base(sub_000587F0);
}

void recomp_multi_cloth_render_task_with_base(RecompFunction base)
{
    const unsigned bone_slot = (uint8_t)kernel_arg(1u);
    const unsigned phys_slot = (uint8_t)kernel_arg(2u);
    bool force_reset = false;
    if (phys_slot < RECOMP_MULTI_CLOTH_SLOTS && mc_slots[phys_slot].layer_count > 0u) {
        force_reset = *recomp_memory(GUEST_PHYSICS_BASE + phys_slot * GUEST_PHYSICS_STRIDE, 1u) == 0xffu;
    }
    (base != NULL ? base : sub_0005A740)();
    if (!mc_any_loaded || phys_slot >= RECOMP_MULTI_CLOTH_SLOTS) return;
    /* The base task clears the reset flag, so a hidden frame's reset waits here. */
    if (force_reset) g_pending_reset[phys_slot] = true;
    /* Only draws read the cloth: it moves once per shown frame and does not rewind. */
    if (recomp_live_skip_hidden_draw()) return;
    force_reset = g_pending_reset[phys_slot];
    g_pending_reset[phys_slot] = false;
    recomp_multi_cloth_step_slot(bone_slot, phys_slot, force_reset);
}

static void render_task_hook(void)
{
    recomp_multi_cloth_render_task_with_base(sub_0005A740);
}

RecompFunction recomp_multi_cloth_lookup_manual(uint32_t guest_address)
{
    switch (guest_address) {
    case FN_PHYSICS_INIT: return physics_init_hook;
    case FN_RENDER_TASK: return render_task_hook;
    default: return NULL;
    }
}

typedef struct McSavedState {
    uint32_t slot_gen[RECOMP_MULTI_CLOTH_SLOTS];
    uint32_t cat_gen;
    size_t blob_bytes;
    size_t blob_cap;
    uint8_t *blob;
    bool failed;
    bool no_rewind; /* a session whose hidden frames leave the cloth alone */
    bool pending_reset[RECOMP_MULTI_CLOTH_SLOTS];
} McSavedState;

static size_t layer_state_bytes(const McLayer *l)
{
    return 16u + (size_t)l->node_count * 9u * sizeof(float);
}

static size_t current_blob_bytes(void)
{
    if (!mc_any_loaded) return 0u;
    size_t total = 0u;
    for (unsigned s = 0u; s < RECOMP_MULTI_CLOTH_SLOTS; ++s) {
        for (uint32_t i = 0u; i < mc_slots[s].layer_count; ++i) {
            total += layer_state_bytes(&mc_slots[s].layers[i]);
        }
    }
    return total;
}

size_t recomp_multi_cloth_state_size(void)
{
    return sizeof(McSavedState);
}

void recomp_multi_cloth_state_save(void *state)
{
    McSavedState *out = (McSavedState *)state;
    uint8_t *buf = out->blob;
    size_t cap = out->blob_cap;
    memset(out, 0, sizeof *out);
    out->blob = buf;
    out->blob_cap = cap;
    for (unsigned s = 0u; s < RECOMP_MULTI_CLOTH_SLOTS; ++s) {
        out->slot_gen[s] = mc_slots[s].generation;
    }
    out->cat_gen = g_cat_gen;
    memcpy(out->pending_reset, g_pending_reset, sizeof g_pending_reset);
    out->no_rewind = recomp_live_skips_hidden_draws();
    if (out->no_rewind) return;
    const size_t total = current_blob_bytes();
    if (total == 0u) return;
    if (total > cap) {
        uint8_t *grown = (uint8_t *)malloc(total);
        if (grown == NULL) {
            out->failed = true;
            return;
        }
        free(buf);
        buf = grown;
        cap = total;
        out->blob = buf;
        out->blob_cap = cap;
    }
    uint8_t *p = buf;
    for (unsigned s = 0u; s < RECOMP_MULTI_CLOTH_SLOTS; ++s) {
        for (uint32_t i = 0u; i < mc_slots[s].layer_count; ++i) {
            const McLayer *l = &mc_slots[s].layers[i];
            const uint32_t init_flag = l->initialized ? 1u : 0u;
            const size_t vec_bytes = (size_t)l->node_count * 3u * sizeof(float);
            memcpy(p, &init_flag, 4u); p += 4u;
            memcpy(p, l->last_anchor, 12u); p += 12u;
            memcpy(p, l->pos, vec_bytes); p += vec_bytes;
            memcpy(p, l->prev, vec_bytes); p += vec_bytes;
            memcpy(p, l->norm, vec_bytes); p += vec_bytes;
        }
    }
    out->blob_bytes = total;
}

void recomp_multi_cloth_state_release(void *state)
{
    McSavedState *saved = (McSavedState *)state;
    free(saved->blob);
    saved->blob = NULL;
    saved->blob_bytes = 0u;
    saved->blob_cap = 0u;
    saved->failed = false;
}

bool recomp_multi_cloth_state_restorable(const void *state, size_t size)
{
    if (size != sizeof(McSavedState)) return false;
    const McSavedState *saved = (const McSavedState *)state;
    if (saved->failed || saved->cat_gen != g_cat_gen) return false;
    for (unsigned s = 0u; s < RECOMP_MULTI_CLOTH_SLOTS; ++s) {
        if (saved->slot_gen[s] != mc_slots[s].generation) return false;
    }
    if (saved->no_rewind) return true;
    if (saved->blob_bytes != current_blob_bytes()) return false;
    return saved->blob_bytes == 0u || saved->blob != NULL;
}

void recomp_multi_cloth_state_restore(const void *state)
{
    if (!recomp_multi_cloth_state_restorable(state, sizeof(McSavedState))) return;
    const McSavedState *saved = (const McSavedState *)state;
    memcpy(g_pending_reset, saved->pending_reset, sizeof g_pending_reset);
    if (saved->blob_bytes == 0u) return;
    const uint8_t *p = saved->blob;
    for (unsigned s = 0u; s < RECOMP_MULTI_CLOTH_SLOTS; ++s) {
        for (uint32_t i = 0u; i < mc_slots[s].layer_count; ++i) {
            McLayer *l = &mc_slots[s].layers[i];
            uint32_t init_flag = 0u;
            const size_t vec_bytes = (size_t)l->node_count * 3u * sizeof(float);
            memcpy(&init_flag, p, 4u); p += 4u;
            l->initialized = init_flag != 0u;
            memcpy(l->last_anchor, p, 12u); p += 12u;
            memcpy(l->pos, p, vec_bytes); p += vec_bytes;
            memcpy(l->prev, p, vec_bytes); p += vec_bytes;
            memcpy(l->norm, p, vec_bytes); p += vec_bytes;
        }
    }
}

bool recomp_multi_cloth_state_equal(const void *left, const void *right, size_t size)
{
    if (size != sizeof(McSavedState)) return false;
    const McSavedState *a = (const McSavedState *)left;
    const McSavedState *b = (const McSavedState *)right;
    if (a->failed || b->failed || a->cat_gen != b->cat_gen || a->blob_bytes != b->blob_bytes) return false;
    if (memcmp(a->slot_gen, b->slot_gen, sizeof a->slot_gen) != 0) return false;
    if (a->blob_bytes == 0u) return true;
    return a->blob != NULL && b->blob != NULL && memcmp(a->blob, b->blob, a->blob_bytes) == 0;
}
