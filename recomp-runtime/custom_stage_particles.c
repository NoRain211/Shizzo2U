/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "custom_stage_particles.h"
#include "custom_stage_sounds.h"
#include "kernel_abi.h"

#include <math.h>
#include <string.h>

enum {
    DUST_SLOT_WORK = 0x0087d094u,
    DUST_SLOT_STRIDE = 20u,
    DUST_CAMERA_EYE_X = 0x0087ad6cu,
    DUST_CAMERA_EYE_Y = 0x0087ae20u,
    DUST_CAMERA_EYE_Z = 0x008783e8u,
    DUST_CAMERA_TARGET_X = 0x0087d214u,
    DUST_CAMERA_TARGET_Y = 0x00877c24u,
    DUST_CAMERA_TARGET_Z = 0x00877ef4u,
    DUST_CAMERA_YAW = 0x00877ea4u,
    DUST_CAMERA_PITCH = 0x0087cfacu,
    DUST_CAMERA_MATRIX = 0x00877eb0u,
    DUST_GROUND = 0x00e0d690u,          /* g_stage_ground: 7 floats, grid_w, grid_h, ptr */
    DUST_FIGHTER_BONES = 0x008783f0u,   /* 2 fighters x 32 bones x 32 B (curr vec4 + prev vec4) */
    DUST_FIGHTER_BONE_STRIDE = 0x20u,
    DUST_FIGHTER_POSITION = 0x0087ae34u, /* 3 floats, stride 0x94 */
    DUST_FIGHTER_MUTED_A = 0x008a7610u, /* u8, stride 2: no sounds from a fighter's moves */
    DUST_FIGHTER_MUTED_B = 0x008a75e4u, /* u8, stride 2 */
    DUST_FIGHTER_ACTIVE = 0x0087ae50u,  /* stride 0x94 */
    DUST_FIGHTER_MOVE_ID = 0x0087ae62u, /* u16, stride 0x94 */
    DUST_FIGHTER_MOTION = 0x0087ae67u,  /* u8, stride 0x94 */
    DUST_FIGHTER_HIT = 0x0087ae7fu,     /* u8, stride 0x94 */
    DUST_FIGHTER_STRIDE = 0x94u,
    DUST_MATRIX_PUSH = 0x002840d0u,
    DUST_MATRIX_POP = 0x00284140u,
    DUST_MATRIX_LOAD = 0x00283ea0u,
    DUST_MATRIX_TRANSLATE = 0x00283fc0u,
    DUST_MATRIX_ROTATE_Y = 0x002853e0u,
    DUST_MATRIX_ROTATE_X = 0x002852c0u,
    DUST_MATRIX_SCALE = 0x00283d30u,
    DUST_MODEL_DRAW_NOCULL = 0x002890f0u,
    DUST_MODEL_SET_DEPTH = 0x002864d0u,
    DUST_MODEL_SCALE_SPHERE = 0x002863e0u,
    DUST_SET_BLEND_MODE = 0x00289980u,
    DUST_FADED_SORTED = 0x400u,
    DUST_BLEND_SRCALPHA = 0x302u,
    DUST_BLEND_INVSRCALPHA = 0x303u,
    DUST_STATE_MAGIC = 0x54535544u, /* "DUST" */
};

/* DOA3 g_floor_dust_bones (0x36ab24): pelvis, L hand, R hand, L foot, R foot. */
static const uint8_t DUST_BONE_IDS[5] = {0u, 5u, 11u, 3u, 9u};

_Static_assert(sizeof(CustomParticleState) <= 0x6000u, "particle state exceeds its work buffer slice");

void custom_particles_config_defaults(CustomParticles *p)
{
    memset(p, 0, sizeof *p);
    for (unsigned i = 0u; i < CUSTOM_DUST_FRAMES; ++i) p->frame_models[i] = -1;
    p->cloud_model = -1;
    for (unsigned i = 0u; i < CUSTOM_DUST_SPECKS; ++i) p->speck_models[i] = -1;
    p->scale_factor = 0.8f;
    p->cloud_sphere_scale = 10.0f;
}

static uint32_t next_rng(CustomParticleState *st)
{
    uint32_t x = st->rng;
    if (x == 0u) x = 0xa5a5a5a5u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    st->rng = x;
    return x;
}

static float rng_unit(CustomParticleState *st) { return (float)(next_rng(st) >> 8) * (1.0f / 16777216.0f); }

static float sample_range_f(CustomParticleState *st, float lo, float hi)
{
    if (hi <= lo) return hi;
    float v = lo + (hi - lo) * rng_unit(st);
    if (v > hi) v = hi;
    if (v < lo) v = lo;
    return v;
}

static int16_t sample_range_i16(CustomParticleState *st, int16_t lo, int16_t hi)
{
    if (hi <= lo) return hi;
    const uint32_t span = (uint32_t)((int32_t)hi - (int32_t)lo + 1);
    return (int16_t)((int32_t)lo + (int32_t)(next_rng(st) % span));
}

void custom_particles_state_init(CustomParticleState *st, uint8_t stage_id)
{
    memset(st, 0, sizeof *st);
    st->magic = DUST_STATE_MAGIC;
    st->stage_id = stage_id;
    st->rng = 0x517cc1b7u ^ ((uint32_t)stage_id * 0x27d4eb2du);
}

/* ---- Easing curves (DOA3 0x0d9550, 0x0d95e0, 0x0d9650, 0x10e7c0) ----------- */

/* Quadratic ease-out (0x0d9650): base -> target over dur steps. */
static void ease_out_quad(float *cur, float base, float target, int16_t step, int16_t dur)
{
    if (dur < 1 || step >= dur) {
        *cur = target;
        return;
    }
    const float d = (float)((int)step - (int)dur) / (float)dur;
    *cur = target + (base - target) * d * d;
}

/* Linear step (0x0d95e0): base -> target over dur steps. */
static void ease_linear(float *cur, float base, float target, int16_t step, int16_t dur)
{
    if (dur < 1 || step >= dur) {
        *cur = target;
        return;
    }
    *cur = base + (target - base) * ((float)step / (float)dur);
}

/* Quadratic ease-in (0x0d9550): base -> target over dur steps. */
static void ease_in_quad(float *cur, float base, float target, int16_t step, int16_t dur)
{
    if (dur < 1 || step >= dur) {
        *cur = target;
        return;
    }
    const float d = (float)step / (float)dur;
    *cur = base + (target - base) * d * d;
}

/* Quadratic fade-out to zero (0x10e7c0): base -> 0 over dur steps. */
static void ease_out_decay(float *cur, float base, int16_t step, int16_t dur)
{
    if (base <= 0.0f || dur < 1) {
        *cur = 0.0f;
        return;
    }
    if (*cur >= 0.0f) {
        const float d = (float)((int)step - (int)dur) / (float)dur;
        *cur = base * d * d;
        if (*cur < 0.0f) *cur = 0.0f;
    }
}

/* ---- Pure particle pool operations ----------------------------------------- */

static int alloc_particle(CustomParticleState *st)
{
    for (int i = 0; i < CUSTOM_DUST_MAX; ++i)
        if (!st->particles[i].alive) return i;
    return -1;
}

int custom_particles_spawn_preset(CustomParticleState *st, const CustomDustPreset *preset, const float pos[3],
    const float vel[3], bool has_specks)
{
    if (!preset->enabled) return -1;
    const int idx = alloc_particle(st);
    if (idx < 0) return -1;
    CustomDustParticle *pt = &st->particles[idx];
    memset(pt, 0, sizeof *pt);
    memcpy(pt->pos, pos, 12u);
    memcpy(pt->vel, vel, 12u);
    memcpy(pt->v_base, vel, 12u);
    memcpy(pt->v_tgt, preset->v, sizeof pt->v_tgt);
    pt->scale[0] = pt->s_base[0] = preset->s[0][0];
    pt->scale[1] = pt->s_base[1] = preset->s[0][1];
    memcpy(pt->s_tgt, &preset->s[1], sizeof pt->s_tgt);
    pt->alpha = pt->alpha_base = preset->alpha;
    pt->alpha_mul = preset->alpha_mul;
    pt->cam_fade = 1.0f;
    pt->t[0] = preset->t[0];
    pt->t[1] = preset->t[1];
    pt->t[2] = preset->t[2];
    pt->t_grow = preset->t_grow;
    pt->t_fade = preset->t_fade;
    pt->life = preset->life;
    pt->alive = 1u;
    pt->visible = 1u;
    pt->has_specks = has_specks ? 1u : 0u;
    return idx;
}

/* DOA3 floor_dust_sample_ambient_params (0x0d8500). */
int custom_particles_spawn_ambient(CustomParticleState *st, const CustomDustAmbient *amb, const float center[3],
    float floor_y)
{
    if (!amb->enabled) return -1;
    CustomDustPreset sampled;
    memset(&sampled, 0, sizeof sampled);
    sampled.enabled = true;

    for (unsigned k = 0u; k < 5u; ++k) {
        for (unsigned c = 0u; c < 2u; ++c) {
            sampled.s[k][c] = sample_range_f(st, amb->s_min[k][c], amb->s_max[k][c]);
            if (k > 0u && sampled.s[k][c] < sampled.s[k - 1u][c]) sampled.s[k][c] = sampled.s[k - 1u][c];
        }
    }
    float init_vel[3];
    for (unsigned c = 0u; c < 3u; ++c) init_vel[c] = sample_range_f(st, 0.0f, amb->v_min[0][c]);
    for (unsigned p = 0u; p < 3u; ++p) {
        for (unsigned c = 0u; c < 3u; ++c) {
            sampled.v[p][c] = sample_range_f(st, amb->v_min[p][c], amb->v_max[p][c]);
        }
    }
    sampled.alpha = sample_range_f(st, amb->alpha_min, amb->alpha_max);
    sampled.alpha_mul = sample_range_f(st, amb->alpha_mul_min, amb->alpha_mul_max);
    sampled.t_grow = sample_range_i16(st, amb->t_grow_min, amb->t_grow_max);
    sampled.t_fade = sample_range_i16(st, amb->t_fade_min, amb->t_fade_max);
    sampled.t[0] = sample_range_i16(st, amb->t_min[0], amb->t_max[0]);
    sampled.t[1] = sample_range_i16(st, amb->t_min[1], amb->t_max[1]);
    if (sampled.t[1] < sampled.t[0]) sampled.t[1] = sampled.t[0];
    sampled.t[2] = sample_range_i16(st, amb->t_min[2], amb->t_max[2]);
    if (sampled.t[2] < sampled.t[1]) sampled.t[2] = sampled.t[1];
    sampled.life = sample_range_i16(st, amb->life_min, amb->life_max);

    const float pos[3] = {center[0], floor_y + amb->spawn_offset[1], center[2]};
    return custom_particles_spawn_preset(st, &sampled, pos, init_vel, true);
}

/* DOA3 floor_dust_particles_step (0x0d9800). */
bool custom_particles_step_one(CustomDustParticle *pt, float dt)
{
    if (!pt->alive) return false;
    const int16_t age = pt->age;

    /* 3-phase velocity interpolation. */
    if (age <= pt->t[0]) {
        const int16_t dur = pt->t[0];
        for (unsigned c = 0u; c < 3u; ++c) ease_out_quad(&pt->vel[c], pt->v_base[c], pt->v_tgt[0][c], pt->v_step, dur);
        ++pt->v_step;
        if (age == pt->t[0]) {
            memcpy(pt->v_base, pt->vel, 12u);
            pt->v_step = 0;
        }
    } else if (age <= pt->t[1]) {
        const int16_t dur = (int16_t)(pt->t[1] - pt->t[0]);
        for (unsigned c = 0u; c < 3u; ++c) ease_linear(&pt->vel[c], pt->v_base[c], pt->v_tgt[1][c], pt->v_step, dur);
        ++pt->v_step;
        if (age == pt->t[1]) {
            memcpy(pt->v_base, pt->vel, 12u);
            pt->v_step = 0;
        }
    } else if (age <= pt->t[2]) {
        const int16_t dur = (int16_t)(pt->t[2] - pt->t[1]);
        for (unsigned c = 0u; c < 3u; ++c) ease_in_quad(&pt->vel[c], pt->v_base[c], pt->v_tgt[2][c], pt->v_step, dur);
        ++pt->v_step;
        if (age == pt->t[2]) {
            memcpy(pt->v_base, pt->vel, 12u);
            pt->v_step = 0;
        }
    }

    /* 4-phase scale interpolation. */
    if (age <= pt->t[0]) {
        const int16_t dur = pt->t[0];
        for (unsigned c = 0u; c < 2u; ++c) ease_out_quad(&pt->scale[c], pt->s_base[c], pt->s_tgt[0][c], pt->s_step, dur);
        ++pt->s_step;
        if (age == pt->t[0]) {
            memcpy(pt->s_base, pt->scale, 8u);
            pt->s_step = 0;
        }
    } else if (age <= pt->t[1]) {
        const int16_t dur = (int16_t)(pt->t[1] - pt->t[0]);
        for (unsigned c = 0u; c < 2u; ++c) ease_linear(&pt->scale[c], pt->s_base[c], pt->s_tgt[1][c], pt->s_step, dur);
        ++pt->s_step;
        if (age == pt->t[1]) {
            memcpy(pt->s_base, pt->scale, 8u);
            pt->s_step = 0;
        }
    } else if (age <= pt->t[2]) {
        const int16_t dur = (int16_t)(pt->t[2] - pt->t[1]);
        for (unsigned c = 0u; c < 2u; ++c) ease_in_quad(&pt->scale[c], pt->s_base[c], pt->s_tgt[2][c], pt->s_step, dur);
        ++pt->s_step;
        if (age == pt->t[2]) {
            memcpy(pt->s_base, pt->scale, 8u);
            pt->s_step = 0;
        }
    } else {
        const int16_t dur = (int16_t)(pt->life - pt->t[2]);
        for (unsigned c = 0u; c < 2u; ++c) ease_linear(&pt->scale[c], pt->s_base[c], pt->s_tgt[3][c], pt->s_step, dur);
        ++pt->s_step;
    }

    /* Alpha growth/decay. */
    if (age > pt->t_fade) {
        if (pt->a_step == 0) pt->alpha_base = pt->alpha;
        const int16_t dur = (int16_t)(pt->life - pt->t_fade);
        ease_out_decay(&pt->alpha, pt->alpha_base, pt->a_step, dur > 0 ? dur : 1);
        ++pt->a_step;
    } else if (age > pt->t_grow) {
        pt->alpha *= pt->alpha_mul;
    }

    pt->pos[0] += pt->vel[0] * dt;
    pt->pos[1] += pt->vel[1] * dt;
    pt->pos[2] += pt->vel[2] * dt;
    ++pt->age;

    if (pt->alpha < 0.05f || pt->age > pt->life) {
        pt->alive = 0u;
        return false;
    }
    return true;
}

static float len3(const float v[3]) { return sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); }

/* DOA3 floor_dust_sort_and_fade (0x0d7710). */
unsigned custom_particles_sort_and_fade(CustomParticleState *st, const float eye[3], float eye_floor_y,
    uint8_t sorted_indices[CUSTOM_DUST_MAX])
{
    unsigned count = 0u;
    for (unsigned i = 0u; i < CUSTOM_DUST_MAX; ++i) {
        CustomDustParticle *pt = &st->particles[i];
        if (!pt->alive) continue;
        float to_eye[3] = {eye[0] - pt->pos[0], eye[1] - pt->pos[1], eye[2] - pt->pos[2]};
        const float l = len3(to_eye);
        const float dist = l > 0.5f ? l - 0.5f : 0.0f;
        pt->cam_dist = dist;
        if (dist > 3.0f || (eye[1] - eye_floor_y) > 2.0f) {
            pt->visible = 1u;
            pt->cam_fade = 1.0f;
        } else if (dist <= 1.5f) {
            pt->visible = 0u;
            pt->cam_fade = 0.0f;
        } else {
            pt->visible = 1u;
            pt->cam_fade = (dist - 1.5f) * (2.0f / 3.0f);
        }
        if (pt->visible) sorted_indices[count++] = (uint8_t)i;
    }
    /* Insertion sort descending by camera distance (back-to-front). */
    for (unsigned i = 1u; i < count; ++i) {
        const uint8_t key = sorted_indices[i];
        const float kd = st->particles[key].cam_dist;
        unsigned j = i;
        while (j > 0u && st->particles[sorted_indices[j - 1u]].cam_dist < kd) {
            sorted_indices[j] = sorted_indices[j - 1u];
            --j;
        }
        sorted_indices[j] = key;
    }
    return count;
}

/* ---- Guest RAM helpers & floor height -------------------------------------- */

static uint32_t work_buffer(uint32_t slot) { return *recomp_memory_u32(DUST_SLOT_WORK + slot * DUST_SLOT_STRIDE); }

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

/* Evaluate DOA2U's g_stage_ground (0xe0d690) heightmap in pure C (matches
   stage_floor_height_at 0x146e90, docs/stages.md 1.3B). */
float custom_stage_floor_y(float x, float z)
{
    float g[7];
    memcpy(g, recomp_memory(DUST_GROUND, sizeof g), sizeof g);
    const uint32_t gw = *recomp_memory_u32(DUST_GROUND + 0x1cu);
    const uint32_t gh = *recomp_memory_u32(DUST_GROUND + 0x20u);
    const uint32_t data = *recomp_memory_u32(DUST_GROUND + 0x24u);
    const float cell = g[0], scale = g[1], base_y = g[2], min_x = g[3], min_z = g[4];
    if (data == 0u || gw < 2u || gh < 2u || !(cell > 0.0f) || !(scale > 0.0f)) return base_y + 1.0f;

    float fx = (x - min_x) / cell;
    float fz = (z - min_z) / cell;
    if (fx < 0.0f) fx = 0.0f;
    if (fz < 0.0f) fz = 0.0f;
    if (fx > (float)(gw - 2u)) fx = (float)(gw - 2u);
    if (fz > (float)(gh - 2u)) fz = (float)(gh - 2u);
    const uint32_t ix = (uint32_t)fx;
    const uint32_t iz = (uint32_t)fz;
    const float tx = fx - (float)ix;
    const float tz = fz - (float)iz;

    uint16_t h00, h01, h10, h11;
    memcpy(&h00, recomp_memory(data + (ix * gh + iz) * 2u, 2u), 2u);
    memcpy(&h01, recomp_memory(data + (ix * gh + iz + 1u) * 2u, 2u), 2u);
    memcpy(&h10, recomp_memory(data + ((ix + 1u) * gh + iz) * 2u, 2u), 2u);
    memcpy(&h11, recomp_memory(data + ((ix + 1u) * gh + iz + 1u) * 2u, 2u), 2u);
    const float f00 = (float)(h00 & 0x0fffu);
    const float f01 = (float)(h01 & 0x0fffu);
    const float f10 = (float)(h10 & 0x0fffu);
    const float f11 = (float)(h11 & 0x0fffu);
    const float hx0 = f00 + (f10 - f00) * tx;
    const float hx1 = f01 + (f11 - f01) * tx;
    const float h = hx0 + (hx1 - hx0) * tz;
    return h / scale + base_y + 1.0f;
}

static void prepare_dust_model(uint32_t model_table, uint32_t model_count, int32_t index, float sphere_scale)
{
    if (index < 0 || (uint32_t)index >= model_count) return;
    const uint32_t model = *recomp_memory_u32(model_table + (uint32_t)index * 4u);
    if (model == 0u) return;
    const uint32_t depth_args[3] = {model, 1u, 0u};
    kernel_call_guest(DUST_MODEL_SET_DEPTH, depth_args, 3u);
    if (sphere_scale > 0.0f && sphere_scale != 1.0f) {
        const uint32_t sphere_args[2] = {model, f32_bits(sphere_scale)};
        kernel_call_guest(DUST_MODEL_SCALE_SPHERE, sphere_args, 2u);
    }
}

static void prepare_all_models(const CustomParticles *p, uint32_t model_table, uint32_t model_count)
{
    for (unsigned i = 0u; i < CUSTOM_DUST_FRAMES; ++i)
        prepare_dust_model(model_table, model_count, p->frame_models[i], 1.0f);
    prepare_dust_model(model_table, model_count, p->cloud_model, p->cloud_sphere_scale);
    for (unsigned i = 0u; i < p->ring_count; ++i)
        prepare_dust_model(model_table, model_count, p->ring_models[i], 1.0f);
    for (unsigned i = 0u; i < p->splash_count; ++i)
        prepare_dust_model(model_table, model_count, p->splash_models[i], 1.0f);
    for (unsigned i = 0u; i < CUSTOM_DUST_SPECKS; ++i)
        prepare_dust_model(model_table, model_count, p->speck_models[i], 1.0f);
}

/* ---- Fighter & ambient spawners (DOA3 0x0d7970 & 0x0d9130) ----------------- */

static unsigned count_alive(const CustomParticleState *st)
{
    unsigned n = 0u;
    for (unsigned i = 0u; i < CUSTOM_DUST_MAX; ++i) n += st->particles[i].alive;
    return n;
}

static void scale_vec3(float v[3], float target_len)
{
    const float l = len3(v);
    if (l > 1e-6f) {
        const float s = target_len / l;
        v[0] *= s;
        v[1] *= s;
        v[2] *= s;
    }
}

/* DOA4 0x82645898 and 0x82647030. A wave is 131 frames of two updates, and a second one follows 65 frames behind.
   shortcut: the distance to the shoreline is along z, which it never leaves by more than 30 degrees. */
CustomGround custom_particles_ground(const CustomParticles *p, float x, float z, uint32_t frames)
{
    enum { WAVE = 131, SECOND = 65, RISES = 75, GONE = 100 };
    if (p->shore_count == 0u) return CUSTOM_GROUND_DRY;
    unsigned i = 0u;
    while (i + 2u < p->shore_count && x > p->shore[i + 1u][0]) ++i;
    const float *a = p->shore[i], *b = p->shore[i + 1u];
    const float t = fminf(fmaxf((x - a[0]) / (b[0] - a[0]), 0.0f), 1.0f);
    if (z > a[1] + (b[1] - a[1]) * t) return CUSTOM_GROUND_DRY;
    const float seaward = a[2] + (b[2] - a[2]) * t - z;
    if (seaward > 2.25f) return CUSTOM_GROUND_WATER;
    if (seaward < 0.25f) return CUSTOM_GROUND_SAND;
    float wave = 0.0f; /* 0: it has run up; 1: it is out */
    for (unsigned k = 0u; k < 2u; ++k) {
        const uint32_t at = (frames / 2u + k * SECOND) % WAVE;
        wave = fmaxf(wave, at < RISES ? (float)at / (float)RISES : at < GONE ? 1.0f - (float)(at - RISES) * 0.04f : 0.0f);
    }
    return wave < 0.5f && seaward > 2.25f - 2.0f * wave ? CUSTOM_GROUND_WATER : CUSTOM_GROUND_SAND;
}

/* Where a fighter who may sound (0xdd290's own conditions) stands. */
static CustomGround fighter_ground(const CustomParticles *p, uint32_t side, uint32_t frames, float at[3])
{
    if (p->shore_count == 0u || side > 1u) return CUSTOM_GROUND_DRY;
    memcpy(at, recomp_memory(DUST_FIGHTER_POSITION + side * DUST_FIGHTER_STRIDE, 12u), 12u);
    return custom_particles_ground(p, at[0], at[2], frames);
}

static bool fighter_sounds(uint32_t side)
{
    return *recomp_memory(DUST_FIGHTER_ACTIVE + side * DUST_FIGHTER_STRIDE, 1u) != 0u &&
        *recomp_memory(DUST_FIGHTER_MUTED_A + side * 2u, 1u) == 0u && *recomp_memory(DUST_FIGHTER_MUTED_B + side * 2u, 1u) == 0u;
}

bool custom_stage_particles_step(const CustomParticles *p, uint32_t side, int strength, uint32_t frames)
{
    float at[3];
    const CustomGround ground = fighter_ground(p, side, frames, at);
    if (ground == CUSTOM_GROUND_DRY || strength < 1 || strength > 8) return false;
    static const char *const names[2][3] = {{"sand_step", "sand_land_soft", "sand_land_hard"},
        {"water_step", "water_land_soft", "water_land_hard"}};
    /* DOA4 0x82c47a68: 2 a soft landing, 3 to 5 a hard one, the others a step. */
    if (fighter_sounds(side))
        custom_stage_sounds_play_named(names[ground == CUSTOM_GROUND_WATER][strength == 2 ? 1u : strength >= 3 && strength <= 5 ? 2u : 0u], at);
    return true;
}

void custom_stage_particles_fall(const CustomParticles *p, uint32_t side, uint32_t frames)
{
    float at[3];
    if (fighter_ground(p, side, frames, at) == CUSTOM_GROUND_WATER && fighter_sounds(side))
        custom_stage_sounds_play_named("water_fall", at);
}

static void update_fighter_spawners(const CustomParticles *p, CustomParticleState *st)
{
    for (unsigned f = 0u; f < 2u; ++f) {
        const uint32_t off = f * DUST_FIGHTER_STRIDE;
        const uint8_t active = *recomp_memory(DUST_FIGHTER_ACTIVE + off, 1u);
        uint16_t move_id = 0u;
        memcpy(&move_id, recomp_memory(DUST_FIGHTER_MOVE_ID + off, 2u), 2u);
        const uint8_t motion = *recomp_memory(DUST_FIGHTER_MOTION + off, 1u);
        const uint8_t hit = *recomp_memory(DUST_FIGHTER_HIT + off, 1u);

        if (active == 0u || !st->prev_valid) {
            st->prev_move_id[f] = move_id;
            st->prev_motion[f] = motion;
            st->prev_hit[f] = hit;
            continue;
        }

        const uint16_t prev_move = st->prev_move_id[f];
        const uint8_t prev_motion = st->prev_motion[f];
        const uint8_t prev_hit = st->prev_hit[f];

        for (unsigned b = 0u; b < 5u; ++b) {
            if (count_alive(st) >= CUSTOM_DUST_MAX - 1u) break;
            if (st->bone_cooldown[f][b] > 0) {
                --st->bone_cooldown[f][b];
                continue;
            }
            const uint32_t bone_addr = DUST_FIGHTER_BONES + (f * DUST_FIGHTER_BONE_STRIDE + DUST_BONE_IDS[b]) * 32u;
            float curr[3], prev[3];
            memcpy(curr, recomp_memory(bone_addr, 12u), 12u);
            memcpy(prev, recomp_memory(bone_addr + 16u, 12u), 12u);
            const float ground_y = custom_stage_floor_y(curr[0], curr[2]);
            const bool wet = p->ring_count != 0u && ground_y < p->water_y + 1.0f;
            const float floor_y = wet ? p->water_y + 1.0f : ground_y;
            const float h = curr[1] - floor_y;
            const float prev_h = prev[1] - floor_y;
            const float d[3] = {curr[0] - prev[0], curr[1] - prev[1], curr[2] - prev[2]};
            const float speed = len3(d);
            const float hspeed = sqrtf(d[0] * d[0] + d[2] * d[2]);

            const float spawn_pos[3] = {curr[0], floor_y + 0.03f, curr[2]};
            float kick_vel[3] = {d[0], d[1], d[2]};
            scale_vec3(kick_vel, 0.045f); /* DOA3 0x3d3851ec */
            kick_vel[1] = 0.002f;
            const float rise_vel[3] = {0.0f, 0.002f, 0.0f};

            int preset_idx = -1;
            int cooldown = 0;
            const float *use_vel = kick_vel;

            if (b == 0u) {
                /* Pelvis: slide/roll, knockdown impact, or hard slam. */
                if (motion == 9u && prev_motion == 9u && hit != 3u && (prev_hit == 0u || prev_hit == 2u) && h < 0.5f &&
                    speed > 0.05f) {
                    preset_idx = 0;
                    cooldown = 5;
                } else if (motion == 15u && prev_motion != 15u) {
                    preset_idx = 1;
                    cooldown = 10;
                } else if ((motion == 9u || motion == 10u) && hit == 1u && prev_hit != 1u) {
                    preset_idx = 1;
                    cooldown = 30;
                } else if ((motion == 8u || motion == 9u || motion == 10u) && prev_h > 0.45f && h <= 0.45f) {
                    preset_idx = 6;
                    cooldown = 10;
                }
            } else if (b == 1u || b == 2u) {
                /* Hands bracing/scraping floor. */
                if (h < 0.10f && hspeed >= 0.03f && prev_hit != 3u && prev_hit != 2u) {
                    preset_idx = 5;
                    cooldown = 10;
                }
            } else {
                /* Feet (bones 3, 9): dash, walk/run, attack steps, landing, jump. */
                use_vel = rise_vel;
                if ((move_id == 3u || move_id == 0x10u) && hspeed >= 0.10f) {
                    preset_idx = 3;
                    cooldown = 3;
                } else if ((move_id == 1u || move_id == 4u) && hspeed >= 0.01f) {
                    preset_idx = 2;
                    cooldown = move_id == 1u ? 3 : 2;
                } else if (move_id == 2u || move_id == 0xcu || move_id == 0xfu) {
                    preset_idx = -1;
                } else if (move_id > 0x14u && move_id < 0x2du && h < 0.15f && speed >= 0.02f) {
                    preset_idx = 2;
                    cooldown = 4;
                } else if ((motion == 1u && prev_motion != 1u) || (motion == 8u && prev_motion != 8u)) {
                    preset_idx = 2;
                    cooldown = 10;
                } else if (move_id > 0x3eu && move_id < 0x46u && prev_move < 0x3fu) {
                    preset_idx = 4;
                    cooldown = 10;
                } else if (move_id >= 0x46u && move_id <= 0x6du && hspeed >= 0.08f) {
                    preset_idx = 2;
                    cooldown = 4;
                } else if (h < 0.20f && speed >= 0.015f && hspeed >= 0.015f && curr[1] >= prev[1] &&
                           !(motion == 9u && hit == 3u && prev_hit == 3u)) {
                    preset_idx = 2;
                    cooldown = 7;
                }
            }

            if (preset_idx >= 0 && preset_idx < CUSTOM_DUST_PRESETS && p->presets[preset_idx].enabled) {
                const int spawned = custom_particles_spawn_preset(st, &p->presets[preset_idx], spawn_pos,
                    wet ? (const float[3]){0.0f, 0.0f, 0.0f} : use_vel, false);
                if (spawned >= 0) {
                    st->bone_cooldown[f][b] = cooldown;
                    if (wet) {
                        CustomDustParticle *const pt = &st->particles[spawned];
                        pt->wet = 1u;
                        memset(pt->v_tgt, 0, sizeof pt->v_tgt);
                    }
                }
            }
        }

        st->prev_move_id[f] = move_id;
        st->prev_motion[f] = motion;
        st->prev_hit[f] = hit;
    }
    st->prev_valid = 1u;
}

/* DOA3 floor_dust_ambient_spawn (0x0d9130). */
static void update_ambient_spawner(const CustomParticles *p, CustomParticleState *st)
{
    if (!p->ambient.enabled) return;
    const unsigned alive = count_alive(st);
    if (alive >= CUSTOM_DUST_MAX - 1u) return;

    const uint32_t r = next_rng(st);
    /* DOA3 0x0d9130: 1-in-5 throttle when camera is roughly aligned + density cap. */
    if ((r % 5u) != 0u) return;
    const unsigned room = (CUSTOM_DUST_MAX - 1u) - alive;
    if ((int32_t)p->ambient.spawn_rate >= (int32_t)(r % room)) return;

    const float target[3] = {
        guest_f32(DUST_CAMERA_TARGET_X),
        guest_f32(DUST_CAMERA_TARGET_Y),
        guest_f32(DUST_CAMERA_TARGET_Z),
    };
    const float angle = rng_unit(st) * 6.28318530717959f;
    const float radius = p->ambient.spawn_radius > 0 ? (float)(next_rng(st) % (uint32_t)p->ambient.spawn_radius) : 0.0f;
    const float center[3] = {
        target[0] + sinf(angle) * radius + p->ambient.spawn_offset[0],
        0.0f,
        target[2] + cosf(angle) * radius + p->ambient.spawn_offset[2],
    };
    const float floor_y = custom_stage_floor_y(center[0], center[2]);
    (void)custom_particles_spawn_ambient(st, &p->ambient, center, floor_y);
}

/* ---- Drawing (DOA3 0x0d9cb0 & 0x0d9260) ------------------------------------ */

static uint32_t resolve_model(uint32_t model_table, uint32_t model_count, int32_t index)
{
    if (index < 0 || (uint32_t)index >= model_count) return 0u;
    return *recomp_memory_u32(model_table + (uint32_t)index * 4u);
}

static void draw_billboard(uint32_t model, const float pos[3], uint32_t cam_yaw, uint32_t cam_pitch, bool pitch_face,
    float sx, float sy, float sz, float alpha)
{
    if (model == 0u || alpha <= 0.0f || sx <= 0.0f || sy <= 0.0f) return;
    uint32_t tr[3], sc[3] = {f32_bits(sx), f32_bits(sy), f32_bits(sz)};
    memcpy(tr, pos, sizeof tr);
    const uint32_t neg_pitch = (uint32_t)(-(int32_t)cam_pitch);
    const uint32_t draw_arg[1] = {f32_bits(alpha)};

    call_ecx(DUST_MATRIX_PUSH, 0u);
    call_ecx(DUST_MATRIX_LOAD, DUST_CAMERA_MATRIX);
    kernel_call_guest(DUST_MATRIX_TRANSLATE, tr, 3u);
    kernel_call_guest(DUST_MATRIX_ROTATE_Y, &cam_yaw, 1u);
    if (pitch_face) kernel_call_guest(DUST_MATRIX_ROTATE_X, &neg_pitch, 1u);
    kernel_call_guest(DUST_MATRIX_SCALE, sc, 3u);
    recomp_runtime.registers.ecx = model;
    recomp_runtime.registers.edx = DUST_FADED_SORTED;
    kernel_call_guest(DUST_MODEL_DRAW_NOCULL, draw_arg, 1u);
    call_ecx(DUST_MATRIX_POP, 1u);
}

/* DOA3 floor_dust_draw_specks (0x0d9260): 3 tiny drifting specks per ambient
   dust cloud. */
static void draw_specks(const CustomParticles *p, const CustomDustParticle *pt, uint32_t model_table,
    uint32_t model_count, uint32_t cam_yaw)
{
    const uint32_t m0 = resolve_model(model_table, model_count, p->speck_models[0]);
    const uint32_t m1 = resolve_model(model_table, model_count, p->speck_models[1]);
    if (m0 == 0u && m1 == 0u) return;
    const float drift = (float)pt->age * 0.075f;
    const float a = (float)pt->age * 0.1f;
    const float base[3] = {pt->pos[0] + drift, pt->pos[1] - 0.25f, pt->pos[2] + drift};
    const float offsets[3][3] = {
        {cosf(a) * 2.0f, cosf(a * 1.3f) * 0.2f, cosf(a * 0.7f) * 1.5f},
        {cosf(a * 0.9f) * 2.0f, 0.05f, cosf(a * 1.1f) * 4.0f},
        {cosf(a * 1.2f) * 4.0f, cosf(a * 0.8f) * 0.25f, cosf(a * 1.5f) * 1.5f},
    };
    const float speck_alpha = pt->alpha * pt->cam_fade;
    for (unsigned k = 0u; k < 3u; ++k) {
        const float pos[3] = {base[0] + offsets[k][0], base[1] + offsets[k][1], base[2] + offsets[k][2]};
        const uint32_t m = (k == 1u && m1 != 0u) ? m1 : (m0 != 0u ? m0 : m1);
        draw_billboard(m, pos, cam_yaw, 0u, false, 0.5f, 0.5f, 0.5f, speck_alpha);
    }
}

void custom_stage_particles_reset(const CustomParticles *p, uint8_t stage_id, uint32_t slot)
{
    if (!p->enabled) return;
    CustomParticleState st;
    custom_particles_state_init(&st, stage_id);
    memcpy(recomp_memory(work_buffer(slot) + CUSTOM_DUST_WORK_OFFSET, sizeof st), &st, sizeof st);
}

void custom_stage_particles_update_and_draw(const CustomParticles *p, uint8_t stage_id, uint32_t slot,
    uint32_t model_table, uint32_t model_count, bool suspended)
{
    if (!p->enabled) return;
    const uint32_t addr = work_buffer(slot) + CUSTOM_DUST_WORK_OFFSET;
    CustomParticleState st;
    memcpy(&st, recomp_memory(addr, sizeof st), sizeof st);
    if (st.magic != DUST_STATE_MAGIC || st.stage_id != stage_id) custom_particles_state_init(&st, stage_id);

    if (!st.models_prepared && model_table != 0u && model_count > 0u) {
        prepare_all_models(p, model_table, model_count);
        st.models_prepared = 1u;
    }

    if (!suspended) {
        update_fighter_spawners(p, &st);
        update_ambient_spawner(p, &st);
        for (unsigned i = 0u; i < CUSTOM_DUST_MAX; ++i) {
            if (st.particles[i].alive) (void)custom_particles_step_one(&st.particles[i], 1.0f);
        }
    }

    const float eye[3] = {
        guest_f32(DUST_CAMERA_EYE_X),
        guest_f32(DUST_CAMERA_EYE_Y),
        guest_f32(DUST_CAMERA_EYE_Z),
    };
    const float eye_floor_y = custom_stage_floor_y(eye[0], eye[2]);
    uint8_t order[CUSTOM_DUST_MAX];
    const unsigned visible_count = custom_particles_sort_and_fade(&st, eye, eye_floor_y, order);

    if (visible_count > 0u && model_table != 0u && model_count > 0u) {
        const uint32_t cam_yaw = *recomp_memory_u32(DUST_CAMERA_YAW);
        const uint32_t cam_pitch = *recomp_memory_u32(DUST_CAMERA_PITCH);
        const uint32_t blend_alpha[2] = {DUST_BLEND_SRCALPHA, DUST_BLEND_INVSRCALPHA};
        kernel_call_guest(DUST_SET_BLEND_MODE, blend_alpha, 2u);

        const uint32_t cloud = resolve_model(model_table, model_count, p->cloud_model);
        const float sf = p->scale_factor > 0.0f ? p->scale_factor : 0.8f;

        for (unsigned k = 0u; k < visible_count; ++k) {
            const CustomDustParticle *pt = &st.particles[order[k]];
            float nudge[3] = {eye[0] - pt->pos[0], eye[1] - pt->pos[1], eye[2] - pt->pos[2]};
            scale_vec3(nudge, 0.5f);
            const float draw_pos[3] = {pt->pos[0] + nudge[0], pt->pos[1] + nudge[1], pt->pos[2] + nudge[2]};
            const float sx = pt->scale[0] * sf;
            const float sy = pt->scale[1] * sf;
            const float sz = sf;
            const float a = pt->alpha * pt->cam_fade;

            if (pt->wet) {
                const float grown = (float)pt->age / (float)(pt->life > 0 ? pt->life + 1 : 1), size = pt->scale[0] * 0.7f;
                draw_billboard(resolve_model(model_table, model_count, p->ring_models[(unsigned)(grown * (float)p->ring_count)]),
                    pt->pos, 0u, 0u, false, size, size, size, pt->cam_fade * fminf(1.0f, 2.0f * (1.0f - grown)));
                if (p->splash_count != 0u)
                    draw_billboard(resolve_model(model_table, model_count, p->splash_models[order[k] % p->splash_count]),
                        pt->pos, cam_yaw, 0u, false, size, size * (0.4f + 0.5f * grown), size, pt->cam_fade * (1.0f - grown) * (1.0f - grown));
                continue;
            }

            if (pt->has_specks) draw_specks(p, pt, model_table, model_count, cam_yaw);

            /* DOA3 floor_dust_draw (0x0d9cb0): frames 0..8 draw animated puff
               at 0.6*a; frames 9..13 crossfade cloud (0.5*a) + frame (0.35*a);
               frames 14+ draw cloud at full a. */
            if (pt->age < 9) {
                const uint32_t fm = resolve_model(model_table, model_count, p->frame_models[pt->age]);
                draw_billboard(fm != 0u ? fm : cloud, draw_pos, cam_yaw, cam_pitch, true, sx, sy, sz, a * 0.6f);
            } else if (pt->age < 14) {
                draw_billboard(cloud, draw_pos, cam_yaw, cam_pitch, true, sx, sy, sz, a * 0.5f);
                const uint32_t fm = resolve_model(model_table, model_count, p->frame_models[pt->age]);
                draw_billboard(fm, draw_pos, cam_yaw, cam_pitch, true, sx, sy, sz, a * 0.35f);
            } else {
                draw_billboard(cloud, draw_pos, cam_yaw, cam_pitch, true, sx, sy, sz, a);
            }
        }
    }

    memcpy(recomp_memory(addr, sizeof st), &st, sizeof st);
}
