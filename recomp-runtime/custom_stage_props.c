/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "custom_stage_props.h"
#include "custom_stage_particles.h"
#include "custom_stage_sounds.h"
#include "kernel_abi.h"

#include <math.h>
#include <string.h>

enum {
    PROP_SLOT_WORK = 0x0087d094u,
    PROP_SLOT_STRIDE = 20u,
    PROP_CAMERA_MATRIX = 0x00877eb0u,
    PROP_MATRIX_CURRENT = 0x00ea6080u,
    PROP_MATRIX_PUSH = 0x002840d0u,
    PROP_MATRIX_POP = 0x00284140u,
    PROP_MATRIX_LOAD = 0x00283ea0u,
    PROP_MATRIX_TRANSLATE = 0x00283fc0u,
    PROP_MODEL_DRAW = 0x00288aa0u,
    PROP_MODEL_DRAW_FADED = 0x00288e40u,
    PROP_FADED_SORTED = 0x400u,
    PROP_SIDE_STATE = 0x0087ae30u,
    PROP_SIDE_STRIDE = 0x94u,
    PROP_SIDE_POSITION = 0x04u,
    PROP_SIDE_ACTIVE = 0x20u,
    PROP_SIDE_CLASS = 0x37u,
    PROP_SIDE_HIT = 0x4fu,
    PROP_BATTLE_PHASE = 0x00878394u,
    PROP_STAGE_AREA = 0x0087d570u,
    PROP_FALLING_SIDE = 0x00df3bc4u,  /* u8: who went into the next area */
    PROP_VIEW_HALF_COS_X = 0x0087d228u, /* g_view_half_cos_x */
    PROP_ROCK_UPDATES = 210, /* DOA4: 180 to 239 */
    PROP_WALL_COUNT = 0x00e0d65cu,    /* the bound area's walls (custom_stage_bind_ground) */
    PROP_WALL_VERTICES = 0x00e0d660u, /* x, y, z */
    PROP_WALL_SEGMENTS = 0x00e0d664u, /* 8 bytes each, two vertices at 0 and the type at 6 */
    PROP_ROUND_INDEX = 0x0087ad68u,   /* g_match_round_index */
    PROP_SWING_COOLDOWN = 20u,
    PROP_STATE_MAGIC = 0x504f5250u, /* "PROP" */
};

_Static_assert(sizeof(CustomPropState) <= 0x2000u, "prop state exceeds its work buffer slice");

static uint32_t work_buffer(uint32_t slot) { return *recomp_memory_u32(PROP_SLOT_WORK + slot * PROP_SLOT_STRIDE); }

static const uint32_t PROP_EYE[3] = {0x0087ad6cu, 0x0087ae20u, 0x008783e8u};
static const uint32_t PROP_TARGET[3] = {0x0087d214u, 0x00877c24u, 0x00877ef4u};

static uint32_t float_bits(float value)
{
    uint32_t bits;
    memcpy(&bits, &value, 4u);
    return bits;
}

static void call_ecx(uint32_t address, uint32_t ecx)
{
    recomp_runtime.registers.ecx = ecx;
    kernel_call_guest(address, NULL, 0u);
}

static void mul3(const float a[9], const float b[9], float out[9])
{
    for (unsigned r = 0u; r < 3u; ++r)
        for (unsigned c = 0u; c < 3u; ++c)
            out[r * 3u + c] = a[r * 3u] * b[c] + a[r * 3u + 1u] * b[3u + c] + a[r * 3u + 2u] * b[6u + c];
}

static void rotation(char axis, float degrees, float out[9])
{
    const float r = degrees * (3.14159265358979f / 180.0f), c = cosf(r), s = sinf(r);
    const float x[9] = {1.0f, 0.0f, 0.0f, 0.0f, c, s, 0.0f, -s, c};
    const float y[9] = {c, 0.0f, -s, 0.0f, 1.0f, 0.0f, s, 0.0f, c};
    const float z[9] = {c, s, 0.0f, -s, c, 0.0f, 0.0f, 0.0f, 1.0f};
    memcpy(out, axis == 'x' ? x : axis == 'y' ? y : z, sizeof x);
}

static void apply_basis(const float basis[9])
{
    float m[12], rows[12];
    memcpy(m, recomp_memory(PROP_MATRIX_CURRENT, sizeof m), sizeof m);
    for (unsigned r = 0u; r < 3u; ++r)
        for (unsigned lane = 0u; lane < 4u; ++lane)
            rows[r * 4u + lane] = basis[r * 3u] * m[lane] + basis[r * 3u + 1u] * m[4u + lane] +
                basis[r * 3u + 2u] * m[8u + lane];
    memcpy(recomp_memory(PROP_MATRIX_CURRENT, sizeof rows), rows, sizeof rows);
}

static void draw_with_alpha(uint32_t model, float alpha)
{
    if (alpha >= 1.0f) {
        call_ecx(PROP_MODEL_DRAW, model);
    } else if (alpha > 0.0f) {
        const uint32_t args[1] = {float_bits(alpha)};
        recomp_runtime.registers.ecx = model;
        recomp_runtime.registers.edx = PROP_FADED_SORTED;
        kernel_call_guest(PROP_MODEL_DRAW_FADED, args, 1u);
    }
}

void custom_props_state_init(CustomPropState *st, uint8_t stage_id)
{
    memset(st, 0, sizeof *st);
    st->magic = PROP_STATE_MAGIC;
    st->stage_id = stage_id;
}

void custom_props_step_one(const CustomProp *cfg, CustomPropItemState *st, int impact_dir)
{
    if (st->rest != 0u) --st->rest;
    if (cfg->kind == CUSTOM_PROP_SHATTER) {
        if (st->broken && st->age < PROP_ROCK_UPDATES) ++st->age;
        for (unsigned h = 0u; h < st->hit_count; ++h)
            if (impact_dir == 0 || h + 1u < st->hit_count) ++st->hits[h].age; /* but for the one of this update */
        if (impact_dir != 0) st->broken = 1u;
        return;
    }
    if (cfg->kind == CUSTOM_PROP_BREAK) {
        if (!st->broken && impact_dir != 0) {
            st->broken = 1u;
            st->dir = cfg->wall_count != 0u && impact_dir < 0 ? -1 : 1;
            st->vel = cfg->fall_angle * (float)st->dir >= 0.0f ? cfg->fall_accel : -cfg->fall_accel;
        }
        if (st->broken) {
            const float target = cfg->fall_angle * (float)st->dir;
            const float accel = target >= 0.0f ? cfg->fall_accel : -cfg->fall_accel;
            if ((target >= 0.0f && (st->angle < target || st->vel > 0.05f)) ||
                (target < 0.0f && (st->angle > target || st->vel < -0.05f))) {
                st->vel += accel;
                st->angle += st->vel;
                if ((target >= 0.0f && st->angle >= target) || (target < 0.0f && st->angle <= target)) {
                    st->angle = target;
                    st->vel = -st->vel * 0.25f;
                    if (fabsf(st->vel) < 0.3f) st->vel = 0.0f;
                }
            }
        }
        return;
    }

    /* CUSTOM_PROP_SWING: damped harmonic pendulum. */
    if (impact_dir != 0 && st->rest == 0u) {
        st->vel += (float)impact_dir * cfg->impulse;
        st->rest = PROP_SWING_COOLDOWN;
    }
    const float stiffness = cfg->stiffness > 0.0f ? cfg->stiffness : 0.02f;
    const float damping = (cfg->damping > 0.0f && cfg->damping <= 1.0f) ? cfg->damping : 0.98f;
    st->vel = (st->vel - stiffness * st->angle) * damping;
    st->angle += st->vel;
    const float limit = cfg->max_angle > 0.0f ? cfg->max_angle : 45.0f;
    if (st->angle > limit) {
        st->angle = limit;
        if (st->vel > 0.0f) st->vel = 0.0f;
    } else if (st->angle < -limit) {
        st->angle = -limit;
        if (st->vel < 0.0f) st->vel = 0.0f;
    }
    if (fabsf(st->angle) < 1e-4f && fabsf(st->vel) < 1e-4f) {
        st->angle = 0.0f;
        st->vel = 0.0f;
    }
}

void custom_props_step_door(const CustomProp *cfg, CustomPropItemState *st, uint8_t area, bool fighting, const float pos[3])
{
    if (area != st->broken) {
        st->broken = area;
        st->age = fighting ? 1u : 0u;
        st->dir = (pos[0] < cfg->pos[0]) == (pos[2] < cfg->pos[2]) ? -1 : 1;
    } else if (st->age != 0u && ++st->age > cfg->turn_count) {
        st->age = 0u;
    }
    const bool other_side = (area != 0u) != (st->age != 0u); /* where it rests, or came from */
    st->angle = (other_side ? 180.0f : 0.0f) + (st->age != 0u ? cfg->turn[st->age - 1u] * (float)st->dir : 0.0f);
}

int custom_props_wall_hit(const CustomProp *cfg, const float pos[3], const float step[3])
{
    /* Axis x: it stands along x and falls toward +z; axis z: along z, toward -x. */
    const bool along_x = cfg->axis == 0u;
    const float dx = pos[0] - cfg->trigger_pos[0], dz = pos[2] - cfg->trigger_pos[2];
    const float along = fabsf(along_x ? dx : dz), away = along_x ? dz : -dx, moved = along_x ? step[2] : -step[0];
    if (along > cfg->trigger_half + 0.25f || fabsf(away) > cfg->trigger_radius) return 0;
    if (away <= 0.0f) return moved > 0.01f ? 1 : 0;
    return moved < -0.01f ? -1 : 0;
}

bool custom_props_segment_hit(const float a[2], const float b[2], float reach, const float pos[3], const float step[3])
{
    const float ux = b[0] - a[0], uz = b[1] - a[1], length2 = ux * ux + uz * uz;
    float along = length2 > 0.0f ? ((pos[0] - a[0]) * ux + (pos[2] - a[1]) * uz) / length2 : 0.0f;
    along = along < 0.0f ? 0.0f : along > 1.0f ? 1.0f : along;
    const float dx = a[0] + ux * along - pos[0], dz = a[1] + uz * along - pos[2], away = sqrtf(dx * dx + dz * dz);
    return away <= reach && dx * step[0] + dz * step[2] > 0.01f * away;
}

/* -1 to 1, the same for the same n. */
static float noise_at(uint32_t n)
{
    n = (n ^ n >> 16) * 0x45d9f3bu;
    n = (n ^ n >> 16) * 0x45d9f3bu;
    return (float)((n ^ n >> 16) & 0xffffu) * (2.0f / 65535.0f) - 1.0f;
}

static void turn_rows(const float q[4], float out[9])
{
    const float x = q[0], y = q[1], z = q[2], w = q[3];
    const float rows[9] = {
        1.0f - 2.0f * (y * y + z * z), 2.0f * (x * y + z * w), 2.0f * (x * z - y * w),
        2.0f * (x * y - z * w), 1.0f - 2.0f * (x * x + z * z), 2.0f * (y * z + x * w),
        2.0f * (x * z + y * w), 2.0f * (y * z - x * w), 1.0f - 2.0f * (x * x + y * y),
    };
    memcpy(out, rows, sizeof rows);
}

void custom_props_hit(CustomPropItemState *st, uint32_t seed, const float at[2])
{
    st->age = 0u;
    if (st->hit_count < CUSTOM_PROP_HIT_MAX) st->hits[st->hit_count++] = (CustomPropHit){seed, 0u, {at[0], at[1]}};
}

/* The hit that threw a shard off, or NULL. */
static const CustomPropHit *shard_hit(const CustomPropItemState *st, const CustomPropShard *shards, unsigned i)
{
    const CustomPropShard *s = &shards[i];
    if (s->parent != 0u) return shard_hit(st, shards, s->parent - 1u);
    for (unsigned h = 0u; h < st->hit_count; ++h) {
        const CustomPropHit *hit = &st->hits[h];
        const float dx = s->pos[0] - hit->at[0], dz = s->pos[2] - hit->at[1];
        /* 3 in 4 of those within a metre of the hit fly, of the others 1 in 4. */
        if (!s->stays || noise_at(hit->seed + i * 16u + 8u) <= (dx * dx + dz * dz <= 1.0f ? 0.5f : -0.5f)) return hit;
    }
    return NULL;
}

bool custom_props_shard_stays(const CustomPropItemState *st, const CustomPropShard *shards, unsigned i)
{
    return shard_hit(st, shards, i) == NULL;
}

static const float SHARD_GRAVITY = 0.00272f; /* DOA4's, per update */

/* From a place to the ground: the speed, the update in which it lands and where. */
static float shard_fall(const CustomPropShard *s, uint32_t n, const float from[3], float (*floor_at)(float x, float z),
    float v[3], float land[3])
{
    const float some = 1.0f + s->vary * noise_at(n + 1u);
    for (unsigned k = 0u; k < 3u; ++k) v[k] = s->launch[k] * some + 0.5f * s->spread[k] * noise_at(n + 2u + k);
    float floor = floor_at(from[0], from[2]), fall = 0.0f;
    for (unsigned k = 0u; k < 2u; ++k) { /* twice, as the ground may slope */
        const float drop = from[1] > floor ? from[1] - floor : 0.0f;
        fall = (v[1] + sqrtf(v[1] * v[1] + 2.0f * SHARD_GRAVITY * drop)) / SHARD_GRAVITY;
        floor = floor_at(from[0] + v[0] * fall, from[2] + v[2] * fall);
    }
    land[0] = from[0] + v[0] * fall;
    land[1] = floor;
    land[2] = from[2] + v[2] * fall;
    return fall;
}

float custom_props_shard_lands(const CustomPropItemState *st, const CustomPropShard *shards, unsigned i,
    float (*floor_at)(float x, float z), float at[3])
{
    const float from[3] = {shards[i].pos[0], shards[i].pos[1] + 1.0f, shards[i].pos[2]};
    const CustomPropHit *hit = shard_hit(st, shards, i);
    float v[3];
    return shard_fall(&shards[i], (hit != NULL ? hit->seed : 0u) + i * 16u, from, floor_at, v, at);
}

/* shortcut: like DOA4's parts these know no walls or fighters, but they lie still after one bounce, not after ten. */
bool custom_props_shard(const CustomPropItemState *st, const CustomPropShard *shards, unsigned i, unsigned longest,
    float (*floor_at)(float x, float z), float at[3], float basis[9], float *alpha)
{
    const CustomPropShard *s = &shards[i];
    const CustomPropHit *hit = shard_hit(st, shards, i);
    const uint32_t n = (hit != NULL ? hit->seed : 0u) + i * 16u;
    float t = hit != NULL ? (float)hit->age : 0.0f, from[3] = {s->pos[0], s->pos[1] + 1.0f, s->pos[2]};
    const float life = (float)longest * (0.75f + 0.25f * noise_at(n));
    *alpha = 1.0f;
    if (hit == NULL) {
        if (s->parent != 0u) return false;
        memcpy(at, from, sizeof from);
        turn_rows(s->turn, basis);
        return true;
    }
    if (t >= life) return false;
    if (life - t < 60.0f) *alpha = (life - t) / 60.0f;
    if (s->parent != 0u) {
        t -= custom_props_shard_lands(st, shards, s->parent - 1u, floor_at, from);
        if (t < 0.0f) return false;
        for (unsigned k = 0u; k < 3u; ++k) from[k] += k == 1u ? fabsf(s->pos[k]) : s->pos[k];
    }
    float v[3], land[3];
    const float fall = shard_fall(s, n, from, floor_at, v, land);
    if (s->breaks && t >= fall) return false;

    const float impact = SHARD_GRAVITY * fall - v[1], up = s->bounce * impact, hop = 2.0f * up / SHARD_GRAVITY;
    const float speed = sqrtf(v[0] * v[0] + v[2] * v[2]), rubbed = 0.35f * (1.0f + s->bounce) * impact;
    const float kept = speed > rubbed ? 1.0f - rubbed / speed : 0.0f;
    const float flown = t < fall ? t : fall, hopped = t < fall ? 0.0f : t - fall < hop ? t - fall : hop;
    at[0] = from[0] + v[0] * (flown + kept * hopped);
    at[1] = t < fall ? from[1] + (v[1] - 0.5f * SHARD_GRAVITY * t) * t : land[1] + (up - 0.5f * SHARD_GRAVITY * hopped) * hopped;
    at[2] = from[2] + v[2] * (flown + kept * hopped);

    /* It tumbles, and comes down flat, turned about y as it was. */
    float q[4], flat[4] = {0.0f, s->turn[1], 0.0f, s->turn[3]}, start[9], x[9], z[9], tumbled[9];
    const float done = fall > 0.0f ? flown / fall : 1.0f, part = done * done;
    float length = sqrtf(flat[1] * flat[1] + flat[3] * flat[3]);
    if (length < 0.01f) flat[3] = length = 1.0f;
    float size = 0.0f;
    for (unsigned k = 0u; k < 4u; ++k) {
        q[k] = s->turn[k] * (1.0f - part) + flat[k] / length * part;
        size += q[k] * q[k];
    }
    size = sqrtf(size);
    for (unsigned k = 0u; k < 4u; ++k) q[k] /= size;
    turn_rows(q, start);
    const float spin = 1.43f * flown * (1.0f - part); /* degrees: 0.025 a radian an update */
    rotation('x', spin * noise_at(n + 5u), x);
    rotation('z', spin * noise_at(n + 6u), z);
    mul3(start, x, tumbled);
    mul3(tumbled, z, basis);
    return true;
}

void custom_props_rock(float part, float rx, float rz, const float foot[2], float basis[9], float *lift)
{
    /* DOA4 0x82636210 and 0x82629a38: a swing that quickens and dies away. */
    const float turn = 3.14159265358979f, left = part < 1.0f ? 1.0f - sinf(0.5f * turn * part) : 0.0f;
    const float now = left * left * left * left;
    float x[9], z[9];
    rx *= now * sinf(30.0f * turn * part * part);
    rz *= now * sinf(20.0f * turn * part * part);
    rotation('x', rx, x);
    rotation('z', rz, z);
    mul3(x, z, basis);
    *lift = foot[1] * fabsf(sinf(rx * turn / 180.0f)) + foot[0] * fabsf(sinf(rz * turn / 180.0f));
}

void custom_props_transform(const CustomProp *cfg, const CustomPropItemState *st, uint32_t frames, float basis[9],
    float offset[3])
{
    float dynamic = st->angle;
    if (cfg->kind == CUSTOM_PROP_SWING && cfg->ambient_period != 0u && cfg->ambient_amp != 0.0f) {
        const uint64_t step = (cfg->phase + (uint64_t)frames) % cfg->ambient_period;
        dynamic += cfg->ambient_amp * sinf(6.28318530717959f * (float)step / (float)cfg->ambient_period);
    }

    float m[9] = {cfg->scale[0], 0.0f, 0.0f, 0.0f, cfg->scale[1], 0.0f, 0.0f, 0.0f, cfg->scale[2]};
    const char dyn_axis = cfg->axis == 1u ? 'y' : cfg->axis == 2u ? 'z' : 'x';
    float dyn_rot[9], next[9];
    rotation(dyn_axis, dynamic, dyn_rot);
    mul3(m, dyn_rot, next);
    memcpy(m, next, sizeof m);

    for (unsigned i = 0u; i < 3u; ++i) {
        const char axis = cfg->rot_order[i];
        const unsigned k = (unsigned)(axis - 'x');
        float r[9];
        rotation(axis, cfg->rot[k], r);
        mul3(m, r, next);
        memcpy(m, next, sizeof m);
    }
    memcpy(basis, m, sizeof m);

    offset[0] = offset[1] = offset[2] = 0.0f;
    if (cfg->kind == CUSTOM_PROP_BREAK && st->broken && fabsf(cfg->fall_angle) > 1e-4f) {
        float t = fabsf(st->angle / cfg->fall_angle);
        if (t > 1.0f) t = 1.0f;
        for (unsigned k = 0u; k < 3u; ++k) offset[k] = cfg->fall_slide[k] * t * (k == 1u ? 1.0f : (float)st->dir);
        if (st->dir > 0) offset[1] -= cfg->fall_drop * t;
    }
}

void custom_stage_props_reset(const CustomProps *p, uint8_t stage_id, uint32_t slot)
{
    if (p->count == 0u) return;
    CustomPropState st;
    custom_props_state_init(&st, stage_id);
    memcpy(recomp_memory(work_buffer(slot) + CUSTOM_PROP_WORK_OFFSET, sizeof st), &st, sizeof st);
}

static bool is_impact_motion(uint8_t motion)
{
    return motion == 8u || motion == 9u || motion == 10u || motion == 15u;
}

/* Whether these walls are in the bound area's table of so many. */
static bool has_walls(unsigned first, unsigned walls, unsigned total, uint32_t count)
{
    return first + walls <= count && (total == 0u || total == count);
}

/* A broken wall prop's segments get type 0, which nothing collides with. The table is in guest RAM, so a
   rollback rewinds it with the props. */
static void open_walls(const CustomProps *p, const CustomPropState *st)
{
    const uint32_t count = *recomp_memory_u32(PROP_WALL_COUNT), segments = *recomp_memory_u32(PROP_WALL_SEGMENTS);
    if (segments == 0u) return;
    for (unsigned i = 0u; i < p->count; ++i) {
        const CustomProp *cfg = &p->items[i];
        if (!has_walls(cfg->wall_first, cfg->wall_count, cfg->wall_total, count)) continue;
        const uint8_t type = st->items[i].broken && !cfg->wall_stays ? 0u : cfg->wall_type;
        for (unsigned w = 0u; w < cfg->wall_count; ++w) {
            uint8_t *at = recomp_memory(segments + (cfg->wall_first + w) * 8u + 6u, 1u);
            if (*at != type) *at = type;
        }
    }
}

bool custom_stage_fighter_knocked(uint32_t side)
{
    const uint32_t base = PROP_SIDE_STATE + side * PROP_SIDE_STRIDE;
    return *recomp_memory(base + PROP_SIDE_ACTIVE, 1u) != 0u &&
        (*recomp_memory(base + PROP_SIDE_HIT, 1u) != 0u || is_impact_motion(*recomp_memory(base + PROP_SIDE_CLASS, 1u)));
}

bool custom_stage_walls_hit(unsigned first, unsigned walls, unsigned total, float reach, const float pos[3],
    const float step[3])
{
    const uint32_t count = *recomp_memory_u32(PROP_WALL_COUNT), segments = *recomp_memory_u32(PROP_WALL_SEGMENTS);
    const uint32_t vertices = *recomp_memory_u32(PROP_WALL_VERTICES);
    if (segments == 0u || vertices == 0u || !has_walls(first, walls, total, count)) return false;
    for (unsigned w = 0u; w < walls; ++w) {
        uint16_t ends[2];
        float a[3], b[3];
        memcpy(ends, recomp_memory(segments + (first + w) * 8u, sizeof ends), sizeof ends);
        memcpy(a, recomp_memory(vertices + ends[0] * 12u, sizeof a), sizeof a);
        memcpy(b, recomp_memory(vertices + ends[1] * 12u, sizeof b), sizeof b);
        a[1] = a[2];
        b[1] = b[2];
        if (custom_props_segment_hit(a, b, reach, pos, step)) return true;
    }
    return false;
}

bool custom_stage_in_view(const float at[3], float radius)
{
    float eye[3], look[3], length = 0.0f, ahead = 0.0f, away = 0.0f, cos_x;
    for (unsigned k = 0u; k < 3u; ++k) {
        memcpy(&eye[k], recomp_memory(PROP_EYE[k], 4u), 4u);
        memcpy(&look[k], recomp_memory(PROP_TARGET[k], 4u), 4u);
        look[k] -= eye[k];
        length += look[k] * look[k];
    }
    memcpy(&cos_x, recomp_memory(PROP_VIEW_HALF_COS_X, 4u), 4u);
    if (!(cos_x > 0.0f && cos_x < 1.0f) || !(length > 0.0f)) return true;
    length = sqrtf(length);
    for (unsigned k = 0u; k < 3u; ++k) {
        ahead += (at[k] - eye[k]) * look[k] / length;
        away += (at[k] - eye[k]) * (at[k] - eye[k]);
    }
    const float aside = away > ahead * ahead ? sqrtf(away - ahead * ahead) : 0.0f, slope = 1.3f * sqrtf(1.0f - cos_x * cos_x) / cos_x;
    return ahead > -radius && aside < (ahead > 0.0f ? ahead : 0.0f) * slope + radius * (1.0f + slope);
}

bool custom_stage_camera_near(const float at[3], float distance)
{
    float x, z;
    memcpy(&x, recomp_memory(PROP_EYE[0], 4u), 4u);
    memcpy(&z, recomp_memory(PROP_EYE[2], 4u), 4u);
    return hypotf(at[0] - x, at[2] - z) < distance;
}

void custom_stage_draw_model_at(uint32_t model_table, uint32_t model_count, uint32_t index, const float pos[3],
    const float basis[9], float alpha)
{
    const uint32_t model = index < model_count ? *recomp_memory_u32(model_table + index * 4u) : 0u;
    if (model == 0u) return;
    uint32_t tr[3];
    memcpy(tr, pos, sizeof tr);
    call_ecx(PROP_MATRIX_PUSH, 0u);
    call_ecx(PROP_MATRIX_LOAD, PROP_CAMERA_MATRIX);
    kernel_call_guest(PROP_MATRIX_TRANSLATE, tr, 3u);
    apply_basis(basis);
    draw_with_alpha(model, alpha);
    call_ecx(PROP_MATRIX_POP, 1u);
}

/* A shatter prop as it rocks: false for one that stands still. */
static bool rocks(const CustomProp *cfg, const CustomPropItemState *st, float basis[9], float *lift)
{
    static const float FEET[2] = {1.15f, 0.915f}; /* of DOA4's street carts, in metres */
    if (cfg->kind != CUSTOM_PROP_SHATTER || !st->broken || cfg->max_angle == 0.0f || st->age >= PROP_ROCK_UPDATES) return false;
    custom_props_rock((float)st->age / (float)PROP_ROCK_UPDATES, -cfg->max_angle, 0.25f * cfg->max_angle, FEET, basis, lift);
    return true;
}

/* The bottles that hit the ground in this update. */
static void land_shards(const CustomProps *p, const CustomProp *cfg, const CustomPropItemState *st)
{
    const CustomPropShard *shards = &p->shards[cfg->shard_first];
    for (unsigned k = 0u; k < cfg->shard_count; ++k) {
        float at[3];
        if (!shards[k].breaks || custom_props_shard_stays(st, shards, k)) continue;
        if ((uint32_t)custom_props_shard_lands(st, shards, k, custom_stage_floor_y, at) + 1u != shard_hit(st, shards, k)->age) continue;
        at[1] -= 1.0f;
        custom_stage_sounds_play_named(cfg->land_sound, at);
    }
}

static void draw_shards(const CustomProps *p, const CustomPropState *st, uint32_t model_table, uint32_t model_count,
    const float *fade_alpha, unsigned fade_count)
{
    for (unsigned i = 0u; i < p->count; ++i) {
        const CustomProp *cfg = &p->items[i];
        const CustomPropItemState *own = &st->items[i];
        const CustomPropShard *shards = &p->shards[cfg->shard_first];
        float rock[9], lift;
        const bool rocking = rocks(cfg, own, rock, &lift);
        for (unsigned k = 0u; own->broken && k < cfg->shard_count; ++k) {
            float at[3], basis[9], alpha;
            if (!custom_props_shard(own, shards, k, cfg->shard_life, custom_stage_floor_y, at, basis, &alpha)) continue;
            if (!custom_stage_in_view(at, 0.6f)) continue;
            const bool stays = custom_props_shard_stays(own, shards, k);
            /* What still lies on a stall or cart hides with it. */
            if (stays && cfg->fade >= 0 && (unsigned)cfg->fade < fade_count && fade_alpha != NULL) alpha = fade_alpha[cfg->fade];
            if (rocking && stays) {
                float turned[9];
                const float foot[3] = {cfg->pos[0], cfg->pos[1] + 1.0f, cfg->pos[2]};
                const float from[3] = {at[0] - foot[0], at[1] - foot[1], at[2] - foot[2]};
                for (unsigned c = 0u; c < 3u; ++c)
                    at[c] = foot[c] + from[0] * rock[c] + from[1] * rock[3u + c] + from[2] * rock[6u + c];
                at[1] += lift;
                mul3(basis, rock, turned);
                memcpy(basis, turned, sizeof basis);
            }
            custom_stage_draw_model_at(model_table, model_count, shards[k].model, at, basis, alpha);
        }
    }
}

void custom_stage_props_update_and_draw(const CustomProps *p, uint8_t stage_id, uint32_t slot, uint32_t model_table,
    uint32_t model_count, uint32_t frames, const float *fade_alpha, unsigned fade_count, bool suspended)
{
    if (p->count == 0u) return;
    const uint32_t addr = work_buffer(slot) + CUSTOM_PROP_WORK_OFFSET;
    CustomPropState st;
    memcpy(&st, recomp_memory(addr, sizeof st), sizeof st);
    if (st.magic != PROP_STATE_MAGIC || st.stage_id != stage_id) custom_props_state_init(&st, stage_id);

    if (!suspended) {
        const uint8_t fighting = *recomp_memory(PROP_BATTLE_PHASE, 1u) == 2u;
        /* A shattered one stays so for the match. */
        const uint8_t round = *recomp_memory(PROP_ROUND_INDEX, 1u);
        const bool round_starts = fighting && !st.fighting, match_starts = round == 0u && (round_starts || st.round != 0u);
        for (unsigned i = 0u; i < p->count; ++i)
            if (match_starts || (round_starts && (p->items[i].kind == CUSTOM_PROP_SWING || p->items[i].kind == CUSTOM_PROP_BREAK)))
                memset(&st.items[i], 0, sizeof st.items[i]);
        st.round = round;
        st.fighting = fighting;

        float fpos[2][3] = {{0}};
        uint8_t active[2] = {0}, hit[2] = {0}, motion[2] = {0};
        for (unsigned s = 0u; s < 2u; ++s) {
            const uint32_t base = PROP_SIDE_STATE + s * PROP_SIDE_STRIDE;
            active[s] = *recomp_memory(base + PROP_SIDE_ACTIVE, 1u);
            motion[s] = *recomp_memory(base + PROP_SIDE_CLASS, 1u);
            hit[s] = *recomp_memory(base + PROP_SIDE_HIT, 1u);
            memcpy(fpos[s], recomp_memory(base + PROP_SIDE_POSITION, 12u), 12u);
        }

        for (unsigned i = 0u; i < p->count; ++i) {
            const CustomProp *cfg = &p->items[i];
            int impact = 0;
            if (cfg->kind == CUSTOM_PROP_DOOR) {
                const uint8_t was = st.items[i].broken;
                custom_props_step_door(cfg, &st.items[i], *recomp_memory(PROP_STAGE_AREA, 1u), fighting,
                    fpos[*recomp_memory(PROP_FALLING_SIDE, 1u) & 1u]);
                if (st.items[i].broken != was && fighting) custom_stage_sounds_play_named(cfg->sound, cfg->sound_pos);
                continue;
            }
            if (cfg->kind == CUSTOM_PROP_SHATTER) {
                /* A cart may be hit again (DOA4 0x8263d440), once each time that a fighter is knocked about. */
                const bool again = cfg->max_angle != 0.0f;
                for (unsigned s = 0u; s < 2u; ++s) {
                    const bool knocked = custom_stage_fighter_knocked(s);
                    if (!knocked) st.items[i].held[s] = 0u;
                    if (!knocked || !fighting || !st.prev_valid || impact != 0 || st.items[i].held[s] != 0u ||
                        (st.items[i].broken && !again)) continue;
                    const float step[3] = {fpos[s][0] - st.prev_pos[s][0], 0.0f, fpos[s][2] - st.prev_pos[s][2]};
                    impact = custom_stage_walls_hit(cfg->wall_first, cfg->wall_count, cfg->wall_total, cfg->trigger_radius,
                        fpos[s], step);
                    if (impact == 0) continue;
                    st.items[i].held[s] = 1u;
                    custom_props_hit(&st.items[i], float_bits(fpos[s][0]) + i * 0x9e3779b9u + frames, (const float[2]){fpos[s][0], fpos[s][2]});
                }
            } else if (cfg->wall_count != 0u) {
                for (unsigned s = 0u; fighting && st.prev_valid && s < 2u && impact == 0; ++s) {
                    if (!active[s] || (hit[s] == 0u && !is_impact_motion(motion[s]))) continue;
                    const float step[3] = {fpos[s][0] - st.prev_pos[s][0], 0.0f, fpos[s][2] - st.prev_pos[s][2]};
                    impact = custom_props_wall_hit(cfg, fpos[s], step);
                }
                /* The screens of one wall go together. */
                for (unsigned k = 0u; k < i && impact == 0; ++k)
                    if (p->items[k].wall_count != 0u && p->items[k].wall_first == cfg->wall_first && st.items[k].broken)
                        impact = st.items[k].dir;
            } else if (fighting && st.prev_valid && cfg->trigger_radius > 0.0f) {
                const float r2 = cfg->trigger_radius * cfg->trigger_radius;
                for (unsigned s = 0u; s < 2u; ++s) {
                    if (!active[s]) continue;
                    const float dx = fpos[s][0] - cfg->trigger_pos[0];
                    const float dz = fpos[s][2] - cfg->trigger_pos[2];
                    const float d2 = dx * dx + dz * dz;
                    if (d2 > r2) continue;
                    const bool new_hit = hit[s] != 0u && st.prev_hit[s] == 0u;
                    const bool new_kd = is_impact_motion(motion[s]) && !is_impact_motion(st.prev_motion[s]);
                    const float mx = fpos[s][0] - st.prev_pos[s][0];
                    const float mz = fpos[s][2] - st.prev_pos[s][2];
                    const bool moving = (mx * mx + mz * mz) > 0.0016f;
                    const bool brush = cfg->kind == CUSTOM_PROP_SWING && moving && d2 <= r2 * 0.45f;
                    if (new_hit || new_kd || brush) {
                        impact = (dx >= 0.0f) ? 1 : -1;
                        break;
                    }
                }
            }
            const bool stood = !st.items[i].broken;
            custom_props_step_one(cfg, &st.items[i], impact);
            if (st.items[i].broken && (stood || (cfg->kind == CUSTOM_PROP_SHATTER && impact != 0))) custom_stage_sounds_play_named(cfg->sound, cfg->sound_pos);
            if (!stood && cfg->land_sound[0] != '\0') land_shards(p, cfg, &st.items[i]);
        }

        for (unsigned s = 0u; s < 2u; ++s) {
            st.prev_hit[s] = hit[s];
            st.prev_motion[s] = motion[s];
            memcpy(st.prev_pos[s], fpos[s], sizeof st.prev_pos[s]);
        }
        st.prev_valid = 1u;
        open_walls(p, &st);
        memcpy(recomp_memory(addr, sizeof st), &st, sizeof st);
    }

    for (unsigned i = 0u; i < p->count; ++i) {
        const CustomProp *cfg = &p->items[i];
        float basis[9], offset[3];
        custom_props_transform(cfg, &st.items[i], frames, basis, offset);
        rocks(cfg, &st.items[i], basis, &offset[1]);
        const float pos[3] = {
            cfg->pos[0] + offset[0],
            cfg->pos[1] + offset[1] + 1.0f,
            cfg->pos[2] + offset[2],
        };
        uint32_t tr[3];
        memcpy(tr, pos, sizeof tr);
        /* A broken one lies on the floor, out of the way. */
        const bool lies = st.items[i].broken && cfg->kind == CUSTOM_PROP_BREAK;
        const bool shattered = st.items[i].broken && cfg->kind == CUSTOM_PROP_SHATTER;
        const float alpha = (cfg->fade >= 0 && (unsigned)cfg->fade < fade_count && fade_alpha != NULL && !lies)
            ? fade_alpha[cfg->fade]
            : 1.0f;
        call_ecx(PROP_MATRIX_PUSH, 0u);
        call_ecx(PROP_MATRIX_LOAD, PROP_CAMERA_MATRIX);
        kernel_call_guest(PROP_MATRIX_TRANSLATE, tr, 3u);
        apply_basis(basis);
        for (unsigned m = 0u; m < (shattered ? cfg->broken_count : cfg->model_count); ++m) {
            const uint32_t idx = shattered ? cfg->broken_models[m] : cfg->models[m];
            if (idx >= model_count) continue;
            const uint32_t model = *recomp_memory_u32(model_table + idx * 4u);
            if (model != 0u) draw_with_alpha(model, alpha);
        }
        call_ecx(PROP_MATRIX_POP, 1u);
    }
    draw_shards(p, &st, model_table, model_count, fade_alpha, fade_count);
}

bool custom_stage_prop_broken(uint32_t slot, unsigned prop)
{
    CustomPropState st;
    memcpy(&st, recomp_memory(work_buffer(slot) + CUSTOM_PROP_WORK_OFFSET, sizeof st), sizeof st);
    return st.magic == PROP_STATE_MAGIC && prop < CUSTOM_PROP_MAX && st.items[prop].broken != 0u;
}

void custom_stage_props_draw_mirrored(const CustomProps *p, uint8_t stage_id, uint32_t slot, uint32_t model_table,
    uint32_t model_count, uint32_t frames)
{
    if (p->count == 0u) return;
    const uint32_t addr = work_buffer(slot) + CUSTOM_PROP_WORK_OFFSET;
    CustomPropState st;
    memcpy(&st, recomp_memory(addr, sizeof st), sizeof st);
    if (st.magic != PROP_STATE_MAGIC || st.stage_id != stage_id) custom_props_state_init(&st, stage_id);
    for (unsigned i = 0u; i < p->count; ++i) {
        const CustomProp *cfg = &p->items[i];
        if (!cfg->mirror) continue;
        float basis[9], offset[3];
        custom_props_transform(cfg, &st.items[i], frames, basis, offset);
        const float pos[3] = {
            cfg->pos[0] + offset[0],
            cfg->pos[1] + offset[1] + 1.0f,
            cfg->pos[2] + offset[2],
        };
        uint32_t tr[3];
        memcpy(tr, pos, sizeof tr);
        call_ecx(PROP_MATRIX_PUSH, 0u);
        call_ecx(PROP_MATRIX_LOAD, PROP_CAMERA_MATRIX);
        kernel_call_guest(PROP_MATRIX_TRANSLATE, tr, 3u);
        apply_basis(basis);
        for (unsigned m = 0u; m < cfg->model_count; ++m) {
            const uint32_t idx = cfg->models[m];
            if (idx >= model_count) continue;
            const uint32_t model = *recomp_memory_u32(model_table + idx * 4u);
            if (model != 0u) draw_with_alpha(model, 1.0f);
        }
        call_ecx(PROP_MATRIX_POP, 1u);
    }
}
