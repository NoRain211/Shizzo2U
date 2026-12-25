/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "custom_stage_ribbons.h"
#include "kernel_abi.h"

#include <math.h>
#include <string.h>

enum {
    RIBBON_SLOT_WORK = 0x0087d094u,
    RIBBON_SLOT_STRIDE = 20u,
    RIBBON_CAMERA_EYE_X = 0x0087ad6cu,
    RIBBON_CAMERA_EYE_Y = 0x0087ae20u,
    RIBBON_CAMERA_EYE_Z = 0x008783e8u,
    RIBBON_CAMERA_YAW = 0x00877ea4u,   /* u16/u32 camera yaw (used by 0x26f350) */
    RIBBON_CAMERA_PITCH = 0x0087cfacu, /* u16/u32 camera pitch (used by 0x26f350) */
    RIBBON_CAMERA_MATRIX = 0x00877eb0u,
    RIBBON_MATRIX_CURRENT = 0x00ea6080u,
    RIBBON_MATRIX_PUSH = 0x002840d0u,        /* fastcall: ECX matrix or 0 */
    RIBBON_MATRIX_POP = 0x00284140u,         /* fastcall: ECX levels */
    RIBBON_MATRIX_LOAD = 0x00283ea0u,        /* fastcall: ECX matrix */
    RIBBON_MATRIX_TRANSLATE = 0x00283fc0u,   /* cdecl (x, y, z) */
    RIBBON_MATRIX_ROTATE_Y = 0x002853e0u,    /* cdecl (angle_u16) */
    RIBBON_MATRIX_ROTATE_X = 0x002852c0u,    /* cdecl (angle_u16) */
    RIBBON_MATRIX_SCALE = 0x00283d30u,       /* cdecl (sx, sy, sz) */
    RIBBON_MODEL_DRAW_NOCULL = 0x002890f0u,  /* fastcall: ECX model, EDX flags, stack alpha */
    RIBBON_MODEL_SET_DEPTH = 0x002864d0u,    /* cdecl (model, depth_mode=1 no zwrite, list=0) */
    RIBBON_MODEL_SCALE_SPHERE = 0x002863e0u, /* cdecl (model, float scale) */
    RIBBON_SET_BLEND_MODE = 0x00289980u,     /* cdecl (src_blend, dst_blend) */
    RIBBON_FADED_SORTED = 0x400u,
    RIBBON_BLEND_SRCALPHA = 0x302u,
    RIBBON_BLEND_INVSRCALPHA = 0x303u,
    RIBBON_BLEND_ONE = 1u,
    RIBBON_STATE_MAGIC = 0x42495243u, /* "CRIB" */
};

static const float RIBBON_T1 = 0.33f; /* DOA3 0x3ea8f5c3 */
static const float RIBBON_T2 = 0.67f; /* DOA3 0x3f2b851f */

_Static_assert(sizeof(CustomRibbonState) <= 0x6000u, "ribbon state exceeds its work buffer slice");

void custom_ribbons_config_defaults(CustomArcs *arcs)
{
    memset(arcs, 0, sizeof *arcs);
    arcs->orb_model = -1;
    arcs->sphere_scale = 2.0f;
    arcs->ambient_chance = 4u;
    arcs->ambient_width = 0.5f;
    arcs->ambient_jitter = 0.125f;
    arcs->ambient_orb_scale = 1.0f;
    arcs->ambient_sag = 0.2f;
    arcs->ambient_segments = 5u;
    arcs->ambient_lifetime = 30u;
    arcs->fence_width = 0.75f;
    arcs->fence_jitter = 0.125f;
    arcs->fence_orb_scale = 1.75f;
    arcs->fence_segments = 2u;
    arcs->fence_lifetime = 60u;
    arcs->branch_width = 1.5f;
    arcs->branch_jitter = 0.25f;
    arcs->branch_orb_scale = 4.0f;
    arcs->branch_segments = 5u;
    arcs->branch_lifetime = 45u;
    arcs->bolt_width = 5.0f;
    arcs->bolt_jitter = 2.0f;
    arcs->bolt_orb_scale = 5.0f;
    arcs->bolt_top_y = 56.0f;
    arcs->bolt_segments = 6u;
    arcs->bolt_lifetime = 45u;
    arcs->far_bolt_segments = 4u;
    arcs->far_fork_segments = 3u;
    arcs->far_fork_min = 2u;
    arcs->far_fork_max = 4u;
}

static uint32_t next_rng(CustomRibbonState *st)
{
    uint32_t x = st->rng;
    if (x == 0u) x = 0x6d2b79f5u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    st->rng = x;
    return x;
}

/* Uniform float in [0, 1). */
static float rng_unit(CustomRibbonState *st) { return (float)(next_rng(st) >> 8) * (1.0f / 16777216.0f); }

void custom_ribbons_state_init(CustomRibbonState *st, uint8_t stage_id)
{
    memset(st, 0, sizeof *st);
    st->magic = RIBBON_STATE_MAGIC;
    st->stage_id = stage_id;
    st->rng = 0x9e3779b9u ^ ((uint32_t)stage_id * 0x85ebca6bu);
    st->last_strike_left = -1;
    for (unsigned i = 0u; i < CUSTOM_ARC_FENCE_SLOTS; ++i) st->fence[i].life = -1;
    for (unsigned i = 0u; i < CUSTOM_ARC_BOLT_SLOTS; ++i) st->bolts[i].life = -1;
    /* DOA3 stage_pancratium_init (0x1318a0): 1024 jitter floats in [-1, 1]. */
    for (unsigned i = 0u; i < CUSTOM_ARC_NOISE_LEN; ++i) st->noise[i] = rng_unit(st) * 2.0f - 1.0f;
}

/* ---- Pure geometry --------------------------------------------------------- */

static void sub3(const float a[3], const float b[3], float out[3])
{
    out[0] = a[0] - b[0];
    out[1] = a[1] - b[1];
    out[2] = a[2] - b[2];
}

static void cross3(const float a[3], const float b[3], float out[3])
{
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

static float len3(const float v[3]) { return sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); }

static bool scale_to_len(float v[3], float target_len)
{
    const float l = len3(v);
    if (!(l > 1e-6f)) return false;
    const float s = target_len / l;
    v[0] *= s;
    v[1] *= s;
    v[2] *= s;
    return true;
}

/* DOA3 lagrange_eval_1d (0x265f0) / lagrange_eval_vec3 (0x266e0). */
void custom_ribbons_lagrange_point(const float p[4][3], float t1, float t2, float t, float out[3])
{
    const float x[4] = {0.0f, t1, t2, 1.0f};
    out[0] = out[1] = out[2] = 0.0f;
    for (unsigned i = 0u; i < 4u; ++i) {
        float num = 1.0f, den = 1.0f;
        for (unsigned j = 0u; j < 4u; ++j) {
            if (j == i) continue;
            num *= (t - x[j]);
            den *= (x[i] - x[j]);
        }
        if (den != 0.0f) {
            const float w = num / den;
            out[0] += p[i][0] * w;
            out[1] += p[i][1] * w;
            out[2] += p[i][2] * w;
        }
    }
}

/* DOA3 pancratium_arc_draw_segment (0x12d090): builds a camera-facing ribbon
   basis for segment p0 -> p1. */
void custom_ribbons_segment_basis(const float p0[3], const float p1[3], const float eye[3], float width,
    float midpoint[3], float basis[9])
{
    float dir[3], to_eye[3], side[3], normal[3];
    sub3(p1, p0, dir);
    sub3(eye, p0, to_eye);
    cross3(dir, to_eye, side);
    if (!scale_to_len(side, width)) {
        /* Fallback when segment points straight at the eye. */
        const float up[3] = {0.0f, 1.0f, 0.0f};
        cross3(dir, up, side);
        if (!scale_to_len(side, width)) {
            side[0] = 0.0f;
            side[1] = width;
            side[2] = 0.0f;
        }
    }
    cross3(side, dir, normal);
    if (!scale_to_len(normal, 1.0f)) {
        normal[0] = 0.0f;
        normal[1] = 0.0f;
        normal[2] = 1.0f;
    }
    midpoint[0] = (p0[0] + p1[0]) * 0.5f;
    midpoint[1] = (p0[1] + p1[1]) * 0.5f;
    midpoint[2] = (p0[2] + p1[2]) * 0.5f;
    basis[0] = dir[0] * 0.5f;
    basis[1] = dir[1] * 0.5f;
    basis[2] = dir[2] * 0.5f;
    basis[3] = side[0];
    basis[4] = side[1];
    basis[5] = side[2];
    basis[6] = normal[0];
    basis[7] = normal[1];
    basis[8] = normal[2];
}

/* DOA3 pancratium_arc_segment_callback (0x12f5a0): endpoint orb pulled 0.2m
   toward the camera with flickering scale (noise * 0.125 + 0.25) * orb_scale. */
void custom_ribbons_orb_transform(const float pos[3], const float eye[3], float noise_sample, float orb_scale,
    float out_pos[3], float *out_scale)
{
    float to_eye[3];
    sub3(eye, pos, to_eye);
    if (scale_to_len(to_eye, 0.2f)) {
        out_pos[0] = pos[0] + to_eye[0];
        out_pos[1] = pos[1] + to_eye[1];
        out_pos[2] = pos[2] + to_eye[2];
    } else {
        memcpy(out_pos, pos, 12u);
    }
    *out_scale = (noise_sample * 0.125f + 0.25f) * orb_scale;
}

float custom_ribbons_slot_alpha(const CustomRibbonSlot *slot, bool *animating_out)
{
    int fade = (int)slot->max_life / 4;
    if (fade < 1) fade = 1;
    const bool animating = (int)slot->life > fade;
    if (animating_out != NULL) *animating_out = animating;
    if (animating) return slot->alpha;
    if (slot->life <= 0) return 0.0f;
    return ((float)slot->life / (float)fade) * slot->alpha;
}

/* ---- Pool allocation & spawning -------------------------------------------- */

static CustomRibbonSlot *alloc_slot(CustomRibbonSlot *pool, unsigned count, bool steal_oldest)
{
    for (unsigned i = 0u; i < count; ++i)
        if (pool[i].life < 0) return &pool[i];
    if (!steal_oldest) return NULL;
    CustomRibbonSlot *best = &pool[0];
    for (unsigned i = 1u; i < count; ++i)
        if (pool[i].life < best->life) best = &pool[i];
    return best;
}

/* DOA3 pancratium_pylon_spark_spawn (0x12faf0): at a given gap, or a random
   one when gap < 0; steal takes the oldest slot when none is free
   (pancratium_fence_arc_alloc 0x12cf10 with 1). */
static void spawn_spark(const CustomArcs *arcs, CustomRibbonState *st, int gap, bool steal)
{
    if (arcs->gap_count == 0u) return;
    CustomRibbonSlot *s = alloc_slot(st->fence, CUSTOM_ARC_FENCE_SLOTS, steal);
    if (s == NULL) return;
    const unsigned gap_idx = gap >= 0 ? (unsigned)gap % arcs->gap_count : next_rng(st) % arcs->gap_count;
    const unsigned pin_a = next_rng(st) % 3u;
    const unsigned pin_b = 3u + (next_rng(st) % 3u);
    const float *a = arcs->gaps[gap_idx].pins[pin_a];
    const float *b = arcs->gaps[gap_idx].pins[pin_b];
    const float sag_a = (a[1] - b[1]) * arcs->ambient_sag;
    const float sag_b = (b[1] - a[1]) * arcs->ambient_sag;

    memcpy(s->p[0], a, 12u);
    memcpy(s->p[3], b, 12u);
    for (unsigned k = 0u; k < 3u; ++k) {
        s->p[1][k] = a[k] + (b[k] - a[k]) * RIBBON_T1;
        s->p[2][k] = b[k] + (a[k] - b[k]) * RIBBON_T1;
    }
    s->p[1][1] += sag_a;
    s->p[2][1] += sag_b;
    s->width = arcs->ambient_width;
    s->alpha = 1.0f;
    s->jitter = arcs->ambient_jitter;
    s->orb_scale = arcs->ambient_orb_scale;
    s->life = (int16_t)(arcs->ambient_lifetime > 0u ? arcs->ambient_lifetime : 30u);
    s->max_life = s->life;
    s->noise_idx = (uint16_t)(next_rng(st) % 0x300u);
    s->anim_frame = (uint8_t)(next_rng(st) & 0xffu);
    s->segments = (uint8_t)(arcs->ambient_segments > 0u ? arcs->ambient_segments : 5u);
    s->curved = 1u;
    s->thick = 0u;
    s->gap_index = (int8_t)gap_idx;
}

/* DOA3 pancratium_near_strike_update (0x1301a0): fence surge + 4 pylon branch
   bolts + 1 main vertical lightning bolt. */
static void spawn_near_strike(const CustomArcs *arcs, CustomRibbonState *st, const CustomRibbonStepContext *ctx)
{
    /* Clear ambient fence arcs before filling the surge (0x12cee0). */
    for (unsigned i = 0u; i < CUSTOM_ARC_FENCE_SLOTS; ++i) st->fence[i].life = -1;

    if (arcs->gap_count > 0u) {
        const unsigned surge_count = CUSTOM_ARC_FENCE_SLOTS;
        for (unsigned i = 0u; i < surge_count; ++i) {
            CustomRibbonSlot *s = alloc_slot(st->fence, CUSTOM_ARC_FENCE_SLOTS, true);
            if (s == NULL) break;
            const unsigned row = i % 3u;
            const unsigned gap_idx = (i / 3u) % arcs->gap_count;
            const float *a = arcs->gaps[gap_idx].pins[row];
            const float *b = arcs->gaps[gap_idx].pins[row + 3u];
            memcpy(s->p[0], a, 12u);
            memcpy(s->p[3], b, 12u);
            for (unsigned k = 0u; k < 3u; ++k) {
                s->p[1][k] = a[k] + (b[k] - a[k]) * RIBBON_T1;
                s->p[2][k] = b[k] + (a[k] - b[k]) * RIBBON_T1;
            }
            s->width = arcs->fence_width;
            s->alpha = 1.0f;
            s->jitter = arcs->fence_jitter;
            s->orb_scale = arcs->fence_orb_scale;
            s->life = (int16_t)(arcs->fence_lifetime > 0u ? arcs->fence_lifetime : 60u);
            s->max_life = s->life;
            s->noise_idx = (uint16_t)(next_rng(st) % 0x300u);
            s->anim_frame = (uint8_t)(next_rng(st) & 0xffu);
            s->segments = (uint8_t)(arcs->fence_segments > 0u ? arcs->fence_segments : 2u);
            s->curved = 0u; /* straight line subdivided (0x1318d0) */
            s->thick = 1u;  /* thick arc models 13..16 */
            s->gap_index = (int8_t)gap_idx;
        }
    }

    /* 4 branching arcs from struck pylon top to adjacent fence pins. */
    if (arcs->pylon_count > 0u && arcs->gap_count > 0u) {
        const CustomArcPylon *py = &arcs->pylons[ctx->strike_target % arcs->pylon_count];
        const unsigned gap_next = (unsigned)py->gap_index % arcs->gap_count;
        const unsigned gap_prev = (gap_next + arcs->gap_count - 1u) % arcs->gap_count;
        for (unsigned k = 0u; k < 4u; ++k) {
            CustomRibbonSlot *s = alloc_slot(st->bolts, CUSTOM_ARC_BOLT_SLOTS, false);
            if (s == NULL) break;
            const bool is_prev = (k & 2u) != 0u;
            const unsigned pin = (k & 1u) + (is_prev ? 3u : 0u);
            const float *end = arcs->gaps[is_prev ? gap_prev : gap_next].pins[pin];
            memcpy(s->p[0], py->pos, 12u);
            memcpy(s->p[3], end, 12u);
            const float dy_rand = rng_unit(st) - 0.5f;
            const float tan_x = -end[2] * rng_unit(st) * 0.0625f;
            const float tan_z = end[0] * rng_unit(st) * 0.0625f;
            const float s_pin = (k & 1u) == 0u ? -1.0f : 3.0f;
            const float s_side = is_prev ? -1.0f : 1.0f;
            const float mid_x = py->pos[0] * 0.875f + s_side * s_pin * tan_x;
            const float mid_z = py->pos[2] * 0.875f + s_side * s_pin * tan_z;
            const float dy = (end[1] - py->pos[1]) * RIBBON_T1;
            s->p[1][0] = mid_x;
            s->p[1][1] = py->pos[1] + dy + dy_rand;
            s->p[1][2] = mid_z;
            s->p[2][0] = mid_x;
            s->p[2][1] = py->pos[1] + dy * 2.0f + dy_rand;
            s->p[2][2] = mid_z;
            s->width = arcs->branch_width;
            s->alpha = 1.0f;
            s->jitter = arcs->branch_jitter;
            s->orb_scale = arcs->branch_orb_scale;
            s->life = (int16_t)(arcs->branch_lifetime > 0u ? arcs->branch_lifetime : 45u);
            s->max_life = s->life;
            s->noise_idx = (uint16_t)(next_rng(st) % 0x300u);
            s->anim_frame = (uint8_t)(next_rng(st) & 0xffu);
            s->segments = (uint8_t)(arcs->branch_segments > 0u ? arcs->branch_segments : 5u);
            s->curved = 1u;
            s->thick = 0u;
            s->gap_index = -1;
        }
    }

    /* Main sky-to-pylon lightning bolt. */
    if (ctx->near_strikes != NULL && ctx->near_strike_count > 0u) {
        CustomRibbonSlot *s = alloc_slot(st->bolts, CUSTOM_ARC_BOLT_SLOTS, false);
        if (s != NULL) {
            const float *base = ctx->near_strikes[ctx->strike_target % ctx->near_strike_count];
            memcpy(s->p[0], base, 12u);
            s->p[3][0] = base[0] + (rng_unit(st) - 0.5f) * 4.0f;
            s->p[3][1] = arcs->bolt_top_y;
            s->p[3][2] = base[2] + (rng_unit(st) - 0.5f) * 4.0f;
            const float dx = (rng_unit(st) - 0.5f) * 4.0f;
            const float dz = (rng_unit(st) - 0.5f) * 4.0f;
            const float dy = (arcs->bolt_top_y - base[1]) * RIBBON_T1;
            s->p[1][0] = base[0] + dx;
            s->p[1][1] = base[1] + dy;
            s->p[1][2] = base[2] + dz;
            s->p[2][0] = base[0] + dx * 2.0f;
            s->p[2][1] = base[1] + dy * 2.0f;
            s->p[2][2] = base[2] + dz * 2.0f;
            s->width = arcs->bolt_width;
            s->alpha = 1.0f;
            s->jitter = arcs->bolt_jitter;
            s->orb_scale = arcs->bolt_orb_scale;
            s->life = (int16_t)(arcs->bolt_lifetime > 0u ? arcs->bolt_lifetime : 45u);
            s->max_life = s->life;
            s->noise_idx = (uint16_t)(next_rng(st) % 0x300u);
            s->anim_frame = (uint8_t)(next_rng(st) & 0xffu);
            s->segments = (uint8_t)(arcs->bolt_segments > 0u ? arcs->bolt_segments : 6u);
            s->curved = 1u;
            s->thick = 0u;
            s->gap_index = -1;
        }
    }
}

/* DOA3 pancratium_far_strike_update (0x130830): vertical distant bolt + cloud forks. */
static void spawn_far_strike(const CustomArcs *arcs, CustomRibbonState *st, const CustomRibbonStepContext *ctx)
{
    if (ctx->far_strikes == NULL || ctx->far_strike_count == 0u) return;
    const float *base = ctx->far_strikes[ctx->strike_target % ctx->far_strike_count];
    float cur[3] = {
        base[0] + (rng_unit(st) - 0.5f) * 10.0f,
        base[1],
        base[2] + (rng_unit(st) - 0.5f) * 10.0f,
    };

    CustomRibbonSlot *main_bolt = alloc_slot(st->bolts, CUSTOM_ARC_BOLT_SLOTS, false);
    if (main_bolt != NULL) {
        main_bolt->p[0][0] = cur[0];
        main_bolt->p[0][1] = 1.5f;
        main_bolt->p[0][2] = cur[2];
        main_bolt->p[3][0] = cur[0] + (rng_unit(st) - 0.5f) * 4.0f;
        main_bolt->p[3][1] = cur[1];
        main_bolt->p[3][2] = cur[2] + (rng_unit(st) - 0.5f) * 4.0f;
        const float dx = (rng_unit(st) - 0.5f) * 4.0f;
        const float dz = (rng_unit(st) - 0.5f) * 4.0f;
        const float dy = (main_bolt->p[3][1] - main_bolt->p[0][1]) * RIBBON_T1;
        main_bolt->p[1][0] = cur[0] + dx;
        main_bolt->p[1][1] = main_bolt->p[0][1] + dy;
        main_bolt->p[1][2] = cur[2] + dz;
        main_bolt->p[2][0] = cur[0] + dx * 2.0f;
        main_bolt->p[2][1] = main_bolt->p[0][1] + dy * 2.0f;
        main_bolt->p[2][2] = cur[2] + dz * 2.0f;
        main_bolt->width = arcs->bolt_width;
        main_bolt->alpha = 1.0f;
        main_bolt->jitter = arcs->bolt_jitter;
        main_bolt->orb_scale = arcs->bolt_orb_scale;
        main_bolt->life = (int16_t)(arcs->bolt_lifetime > 0u ? arcs->bolt_lifetime : 45u);
        main_bolt->max_life = main_bolt->life;
        main_bolt->noise_idx = (uint16_t)(next_rng(st) % 0x300u);
        main_bolt->anim_frame = (uint8_t)(next_rng(st) & 0xffu);
        main_bolt->segments = (uint8_t)(arcs->far_bolt_segments > 0u ? arcs->far_bolt_segments : 4u);
        main_bolt->curved = 1u;
        main_bolt->thick = 0u;
        main_bolt->gap_index = -1;
    }

    const unsigned fork_min = arcs->far_fork_min > 0u ? arcs->far_fork_min : 2u;
    const unsigned fork_max = arcs->far_fork_max >= fork_min ? arcs->far_fork_max : fork_min;
    const unsigned forks = fork_min + (next_rng(st) % (fork_max - fork_min + 1u));
    for (unsigned f = 0u; f < forks; ++f) {
        CustomRibbonSlot *s = alloc_slot(st->bolts, CUSTOM_ARC_BOLT_SLOTS, false);
        if (s == NULL) break;
        const float angle = rng_unit(st) * 6.28318530717959f;
        const float dist = rng_unit(st) * 20.0f + 10.0f;
        const float nx = cur[0] + cosf(angle) * dist;
        const float nz = cur[2] + sinf(angle) * dist;
        memcpy(s->p[0], cur, 12u);
        s->p[3][0] = nx;
        s->p[3][1] = cur[1];
        s->p[3][2] = nz;
        const float step_x = (nx - cur[0]) * RIBBON_T1;
        const float step_z = (nz - cur[2]) * RIBBON_T1;
        s->p[1][0] = cur[0] + step_x;
        s->p[1][1] = cur[1] - 2.5f - rng_unit(st) * 5.0f;
        s->p[1][2] = cur[2] + step_z;
        s->p[2][0] = cur[0] + step_x * 2.0f;
        s->p[2][1] = cur[1] - 1.5f - rng_unit(st) * 5.0f;
        s->p[2][2] = cur[2] + step_z * 2.0f;
        cur[0] = nx;
        cur[2] = nz;
        s->width = arcs->bolt_width;
        s->alpha = 1.0f;
        s->jitter = arcs->bolt_jitter;
        s->orb_scale = arcs->bolt_orb_scale;
        s->life = (int16_t)(arcs->bolt_lifetime > 0u ? arcs->bolt_lifetime : 45u);
        s->max_life = s->life;
        s->noise_idx = (uint16_t)(next_rng(st) % 0x300u);
        s->anim_frame = (uint8_t)(next_rng(st) & 0xffu);
        s->segments = (uint8_t)(arcs->far_fork_segments > 0u ? arcs->far_fork_segments : 3u);
        s->curved = 1u;
        s->thick = 0u;
        s->gap_index = -1;
    }
}

void custom_ribbons_step(const CustomArcs *arcs, CustomRibbonState *st, const CustomRibbonStepContext *ctx)
{
    if (!arcs->enabled || ctx->suspended) return;

    /* Detect a newly triggered storm strike (rising edge of strike_left). */
    if (ctx->strike_left >= 0 && ctx->strike_left > st->last_strike_left) {
        if (ctx->strike_far) spawn_far_strike(arcs, st, ctx);
        else spawn_near_strike(arcs, st, ctx);
    }
    st->last_strike_left = ctx->strike_left;

    for (unsigned g = 0u; g < arcs->gap_count && g < 32u; ++g)
        if ((ctx->shock_gaps >> g & 1u) != 0u)
            for (unsigned k = 0u; k < 2u; ++k) spawn_spark(arcs, st, (int)g, true);

    /* Ambient pylon sparks when no storm strike is active (DOA3 0x131f70:
       strike_left < 0 && (rand() & 3) == 0). */
    if (ctx->strike_left < 0 && arcs->ambient_chance != 0u && (next_rng(st) % arcs->ambient_chance) == 0u) {
        spawn_spark(arcs, st, -1, false);
    }
}

/* ---- Guest helpers & drawing ----------------------------------------------- */

static uint32_t work_buffer(uint32_t slot) { return *recomp_memory_u32(RIBBON_SLOT_WORK + slot * RIBBON_SLOT_STRIDE); }

static float guest_f32(uint32_t address)
{
    float v;
    memcpy(&v, recomp_memory(address, 4u), 4u);
    return v;
}

static uint32_t f32_bits(float v)
{
    uint32_t bits;
    memcpy(&bits, &v, 4u);
    return bits;
}

static void call_ecx(uint32_t address, uint32_t ecx)
{
    recomp_runtime.registers.ecx = ecx;
    kernel_call_guest(address, NULL, 0u);
}

static void apply_basis(const float basis[9])
{
    float m[12], rows[12];
    memcpy(m, recomp_memory(RIBBON_MATRIX_CURRENT, sizeof m), sizeof m);
    for (unsigned r = 0u; r < 3u; ++r)
        for (unsigned lane = 0u; lane < 4u; ++lane)
            rows[r * 4u + lane] = basis[r * 3u] * m[lane] + basis[r * 3u + 1u] * m[4u + lane] +
                basis[r * 3u + 2u] * m[8u + lane];
    memcpy(recomp_memory(RIBBON_MATRIX_CURRENT, sizeof rows), rows, sizeof rows);
}

static void prepare_arc_model(uint32_t model_table, uint32_t model_count, uint32_t index, float sphere_scale)
{
    if (index >= model_count) return;
    const uint32_t model = *recomp_memory_u32(model_table + index * 4u);
    if (model == 0u) return;
    /* DOA3 stage_pancratium_init (0x131860): disable z-write and double
       bounding sphere on models 8..16. */
    const uint32_t depth_args[3] = {model, 1u, 0u};
    kernel_call_guest(RIBBON_MODEL_SET_DEPTH, depth_args, 3u);
    if (sphere_scale > 0.0f && sphere_scale != 1.0f) {
        const uint32_t sphere_args[2] = {model, f32_bits(sphere_scale)};
        kernel_call_guest(RIBBON_MODEL_SCALE_SPHERE, sphere_args, 2u);
    }
}

static void prepare_all_models(const CustomArcs *arcs, uint32_t model_table, uint32_t model_count)
{
    if (arcs->orb_model >= 0) prepare_arc_model(model_table, model_count, (uint32_t)arcs->orb_model, arcs->sphere_scale);
    for (unsigned i = 0u; i < CUSTOM_ARC_MODELS_PER_STYLE; ++i) {
        prepare_arc_model(model_table, model_count, arcs->thin_models[i], arcs->sphere_scale);
        prepare_arc_model(model_table, model_count, arcs->thick_models[i], arcs->sphere_scale);
    }
}

static void draw_orb(uint32_t orb_model, const float pos[3], const float eye[3], uint32_t cam_yaw, uint32_t cam_pitch,
    float noise_sample, float orb_scale, float alpha)
{
    if (orb_model == 0u || orb_scale <= 0.0f || alpha <= 0.0f) return;
    float orb_pos[3], scale = 0.0f;
    custom_ribbons_orb_transform(pos, eye, noise_sample, orb_scale, orb_pos, &scale);
    if (scale <= 0.0f) return;

    uint32_t tr[3], sc[3];
    memcpy(tr, orb_pos, sizeof tr);
    sc[0] = sc[1] = sc[2] = f32_bits(scale);
    const uint32_t neg_pitch = (uint32_t)(-(int32_t)cam_pitch);
    const uint32_t draw_arg[1] = {f32_bits(alpha)};

    call_ecx(RIBBON_MATRIX_PUSH, 0u);
    call_ecx(RIBBON_MATRIX_LOAD, RIBBON_CAMERA_MATRIX);
    kernel_call_guest(RIBBON_MATRIX_TRANSLATE, tr, 3u);
    kernel_call_guest(RIBBON_MATRIX_ROTATE_Y, &cam_yaw, 1u);
    kernel_call_guest(RIBBON_MATRIX_ROTATE_X, &neg_pitch, 1u);
    kernel_call_guest(RIBBON_MATRIX_SCALE, sc, 3u);
    recomp_runtime.registers.ecx = orb_model;
    recomp_runtime.registers.edx = RIBBON_FADED_SORTED;
    kernel_call_guest(RIBBON_MODEL_DRAW_NOCULL, draw_arg, 1u);
    call_ecx(RIBBON_MATRIX_POP, 1u);
}

static void draw_segment(uint32_t seg_model, const float p0[3], const float p1[3], const float eye[3], float width,
    float alpha)
{
    if (seg_model == 0u || width <= 0.0f || alpha <= 0.0f) return;
    float midpoint[3], basis[9];
    custom_ribbons_segment_basis(p0, p1, eye, width, midpoint, basis);

    uint32_t tr[3];
    memcpy(tr, midpoint, sizeof tr);
    const uint32_t draw_arg[1] = {f32_bits(alpha)};

    call_ecx(RIBBON_MATRIX_PUSH, 0u);
    call_ecx(RIBBON_MATRIX_LOAD, RIBBON_CAMERA_MATRIX);
    kernel_call_guest(RIBBON_MATRIX_TRANSLATE, tr, 3u);
    apply_basis(basis);
    recomp_runtime.registers.ecx = seg_model;
    recomp_runtime.registers.edx = RIBBON_FADED_SORTED;
    kernel_call_guest(RIBBON_MODEL_DRAW_NOCULL, draw_arg, 1u);
    call_ecx(RIBBON_MATRIX_POP, 1u);
}

static void draw_pool(const CustomArcs *arcs, CustomRibbonState *st, CustomRibbonSlot *pool, unsigned pool_count,
    uint32_t model_table, uint32_t model_count, const float eye[3], uint32_t cam_yaw, uint32_t cam_pitch,
    const CustomRibbonStepContext *ctx)
{
    const uint32_t orb_model = (arcs->orb_model >= 0 && (uint32_t)arcs->orb_model < model_count)
        ? *recomp_memory_u32(model_table + (uint32_t)arcs->orb_model * 4u)
        : 0u;

    for (unsigned i = 0u; i < pool_count; ++i) {
        CustomRibbonSlot *s = &pool[i];
        if (s->life < 0) continue;

        /* Fade gating: hide fence gaps occluded by a faded ring piece. */
        if (s->gap_index >= 0 && (unsigned)s->gap_index < 32u &&
            ((ctx->visible_gaps_mask >> (unsigned)s->gap_index) & 1u) == 0u) {
            if (!ctx->suspended) --s->life;
            continue;
        }

        bool animating = false;
        const float alpha = custom_ribbons_slot_alpha(s, &animating);
        if (animating && !ctx->suspended) {
            s->noise_idx = (uint16_t)(s->noise_idx + 8u);
            s->anim_frame = (uint8_t)(s->anim_frame + 1u);
        }

        const uint32_t *style = s->thick ? arcs->thick_models : arcs->thin_models;
        const uint32_t seg_idx = style[s->anim_frame & 3u];
        const uint32_t seg_model = seg_idx < model_count ? *recomp_memory_u32(model_table + seg_idx * 4u) : 0u;

        const unsigned segs = s->segments > 0u ? (unsigned)s->segments : 1u;
        uint16_t n_cursor = s->noise_idx;
        float prev[3];
        memcpy(prev, s->p[0], sizeof prev);

        for (unsigned seg = 0u; seg < segs; ++seg) {
            float next[3];
            const bool is_last = (seg + 1u == segs);
            if (is_last) {
                memcpy(next, s->p[3], sizeof next);
            } else {
                const float t = (float)(seg + 1u) / (float)segs;
                if (s->curved) {
                    custom_ribbons_lagrange_point(s->p, RIBBON_T1, RIBBON_T2, t, next);
                } else {
                    for (unsigned k = 0u; k < 3u; ++k) next[k] = s->p[0][k] + (s->p[3][k] - s->p[0][k]) * t;
                }
                next[0] += st->noise[n_cursor & (CUSTOM_ARC_NOISE_LEN - 1u)] * s->jitter;
                next[1] += st->noise[(n_cursor + 1u) & (CUSTOM_ARC_NOISE_LEN - 1u)] * s->jitter;
                next[2] += st->noise[(n_cursor + 2u) & (CUSTOM_ARC_NOISE_LEN - 1u)] * s->jitter;
                n_cursor = (uint16_t)(n_cursor + 3u);
            }

            if (seg == 0u) {
                draw_orb(orb_model, prev, eye, cam_yaw, cam_pitch, st->noise[n_cursor & (CUSTOM_ARC_NOISE_LEN - 1u)],
                    s->orb_scale, alpha);
            } else if (is_last) {
                draw_orb(orb_model, next, eye, cam_yaw, cam_pitch, st->noise[n_cursor & (CUSTOM_ARC_NOISE_LEN - 1u)],
                    s->orb_scale, alpha);
            }
            draw_segment(seg_model, prev, next, eye, s->width, alpha);
            memcpy(prev, next, sizeof prev);
        }

        if (!ctx->suspended) --s->life;
    }
}

void custom_stage_ribbons_reset(const CustomArcs *arcs, uint8_t stage_id, uint32_t slot)
{
    if (!arcs->enabled) return;
    CustomRibbonState st;
    custom_ribbons_state_init(&st, stage_id);
    memcpy(recomp_memory(work_buffer(slot) + CUSTOM_ARC_WORK_OFFSET, sizeof st), &st, sizeof st);
}

void custom_stage_ribbons_update_and_draw(const CustomArcs *arcs, uint8_t stage_id, uint32_t slot,
    uint32_t model_table, uint32_t model_count, const CustomRibbonStepContext *ctx)
{
    if (!arcs->enabled) return;
    const uint32_t addr = work_buffer(slot) + CUSTOM_ARC_WORK_OFFSET;
    CustomRibbonState st;
    memcpy(&st, recomp_memory(addr, sizeof st), sizeof st);
    if (st.magic != RIBBON_STATE_MAGIC || st.stage_id != stage_id) custom_ribbons_state_init(&st, stage_id);

    if (!st.models_prepared && model_table != 0u && model_count > 0u) {
        prepare_all_models(arcs, model_table, model_count);
        st.models_prepared = 1u;
    }

    custom_ribbons_step(arcs, &st, ctx);

    const float eye[3] = {
        guest_f32(RIBBON_CAMERA_EYE_X),
        guest_f32(RIBBON_CAMERA_EYE_Y),
        guest_f32(RIBBON_CAMERA_EYE_Z),
    };
    const uint32_t cam_yaw = *recomp_memory_u32(RIBBON_CAMERA_YAW);
    const uint32_t cam_pitch = *recomp_memory_u32(RIBBON_CAMERA_PITCH);

    /* Additive blend (DOA3 0x131a38 / 0x12ffbd: SRCALPHA, ONE). */
    const uint32_t blend_add[2] = {RIBBON_BLEND_SRCALPHA, RIBBON_BLEND_ONE};
    const uint32_t blend_alpha[2] = {RIBBON_BLEND_SRCALPHA, RIBBON_BLEND_INVSRCALPHA};
    kernel_call_guest(RIBBON_SET_BLEND_MODE, blend_add, 2u);

    draw_pool(arcs, &st, st.fence, CUSTOM_ARC_FENCE_SLOTS, model_table, model_count, eye, cam_yaw, cam_pitch, ctx);
    draw_pool(arcs, &st, st.bolts, CUSTOM_ARC_BOLT_SLOTS, model_table, model_count, eye, cam_yaw, cam_pitch, ctx);

    kernel_call_guest(RIBBON_SET_BLEND_MODE, blend_alpha, 2u);
    memcpy(recomp_memory(addr, sizeof st), &st, sizeof st);
}
