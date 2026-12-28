/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "custom_stage_props.h"
#include "custom_stage_particles.h"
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
    PROP_WALL_COUNT = 0x00e0d65cu,    /* the bound area's walls (custom_stage_bind_ground) */
    PROP_WALL_VERTICES = 0x00e0d660u, /* x, y, z */
    PROP_WALL_SEGMENTS = 0x00e0d664u, /* 8 bytes each, two vertices at 0 and the type at 6 */
    PROP_ROUND_INDEX = 0x0087ad68u,   /* g_match_round_index */
    PROP_SWING_COOLDOWN = 20u,
    PROP_STATE_MAGIC = 0x504f5250u, /* "PROP" */
};

_Static_assert(sizeof(CustomPropState) <= 0x2000u, "prop state exceeds its work buffer slice");

static uint32_t work_buffer(uint32_t slot) { return *recomp_memory_u32(PROP_SLOT_WORK + slot * PROP_SLOT_STRIDE); }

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
        if (st->broken) ++st->age;
        else st->broken = impact_dir != 0;
        const float t = (float)st->age;
        st->angle = st->broken ? cfg->max_angle * expf(-t / 40.0f) * sinf(t * 0.25f) : 0.0f;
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

/* shortcut: DOA4's parts collide with the scenery. These bounce off the ground once and go through the rest. */
bool custom_props_shard(const CustomPropItemState *st, unsigned i, unsigned longest, const float start[3],
    float (*floor_at)(float x, float z), float at[3], float basis[9], float *alpha)
{
    const uint32_t n = st->seed + i * 16u;
    const float gravity = 0.00272f; /* DOA4's, per update */
    const float life = (float)longest * (0.75f + 0.25f * noise_at(n)), t = (float)st->age;
    if (t >= life) return false;
    const float push = 0.012f + 0.02f * noise_at(n + 1u);
    const float vx = st->push[0] * push + 0.022f * noise_at(n + 2u), vz = st->push[1] * push + 0.022f * noise_at(n + 3u);
    const float vy = 0.035f + 0.035f * noise_at(n + 4u);

    /* When it lands, twice, as the ground may slope. */
    float floor = floor_at(start[0], start[2]), fall = 0.0f;
    for (unsigned k = 0u; k < 2u; ++k) {
        const float drop = start[1] > floor ? start[1] - floor : 0.0f;
        fall = (vy + sqrtf(vy * vy + 2.0f * gravity * drop)) / gravity;
        floor = floor_at(start[0] + vx * fall, start[2] + vz * fall);
    }
    const float bounce = 0.3f * (gravity * fall - vy), hop = 2.0f * bounce / gravity;
    const float flown = t < fall ? t : fall, hopped = t < fall ? 0.0f : t - fall < hop ? t - fall : hop;
    at[0] = start[0] + vx * (flown + 0.4f * hopped);
    at[1] = t < fall ? start[1] + (vy - 0.5f * gravity * t) * t : floor + (bounce - 0.5f * gravity * hopped) * hopped;
    at[2] = start[2] + vz * (flown + 0.4f * hopped);

    /* It tumbles, and lies flat after the hop. */
    const float left = hop > 0.0f ? 1.0f - hopped / hop : 0.0f;
    const float turn = noise_at(n + 5u) * 180.0f, tilt = left * (noise_at(n + 6u) * 180.0f + noise_at(n + 7u) * 6.0f * flown);
    float yaw[9], pitch[9];
    rotation('y', turn, yaw);
    rotation(noise_at(n + 8u) < 0.0f ? 'x' : 'z', tilt, pitch);
    mul3(pitch, yaw, basis);
    *alpha = life - t < 60.0f ? (life - t) / 60.0f : 1.0f;
    return true;
}

void custom_props_runner(const CustomPropRunners *r, unsigned i, float updates, float at[2])
{
    const float a = (float)i * 2.4f, t = updates * 0.004f;
    at[0] = r->center[0] + r->radius * 0.5f * (sinf(t * (1.7f + 0.13f * (float)i) + a) + sinf(t * 3.1f + a * 1.7f));
    at[1] = r->center[1] + r->radius * 0.5f * (cosf(t * (1.3f + 0.17f * (float)i) + a) + cosf(t * 2.7f + a * 2.3f));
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

/* Whether a prop's walls are in the bound area's table of so many. */
static bool has_walls(const CustomProp *cfg, uint32_t count)
{
    return (uint32_t)cfg->wall_first + cfg->wall_count <= count && (cfg->wall_total == 0u || cfg->wall_total == count);
}

/* A broken wall prop's segments get type 0, which nothing collides with. The table is in guest RAM, so a
   rollback rewinds it with the props. */
static void open_walls(const CustomProps *p, const CustomPropState *st)
{
    const uint32_t count = *recomp_memory_u32(PROP_WALL_COUNT), segments = *recomp_memory_u32(PROP_WALL_SEGMENTS);
    if (segments == 0u) return;
    for (unsigned i = 0u; i < p->count; ++i) {
        const CustomProp *cfg = &p->items[i];
        if (!has_walls(cfg, count)) continue;
        const uint8_t type = st->items[i].broken && !cfg->wall_stays ? 0u : cfg->wall_type;
        for (unsigned w = 0u; w < cfg->wall_count; ++w) {
            uint8_t *at = recomp_memory(segments + (cfg->wall_first + w) * 8u + 6u, 1u);
            if (*at != type) *at = type;
        }
    }
}

/* The way a knocked-back fighter flies who runs into one of a shatter prop's walls. */
static bool shatter_hit(const CustomProp *cfg, const float pos[3], const float step[3], float push[2])
{
    const uint32_t count = *recomp_memory_u32(PROP_WALL_COUNT), segments = *recomp_memory_u32(PROP_WALL_SEGMENTS);
    const uint32_t vertices = *recomp_memory_u32(PROP_WALL_VERTICES);
    if (segments == 0u || vertices == 0u || !has_walls(cfg, count)) return false;
    for (unsigned w = 0u; w < cfg->wall_count; ++w) {
        uint16_t ends[2];
        float a[3], b[3];
        memcpy(ends, recomp_memory(segments + (cfg->wall_first + w) * 8u, sizeof ends), sizeof ends);
        memcpy(a, recomp_memory(vertices + ends[0] * 12u, sizeof a), sizeof a);
        memcpy(b, recomp_memory(vertices + ends[1] * 12u, sizeof b), sizeof b);
        a[1] = a[2];
        b[1] = b[2];
        if (!custom_props_segment_hit(a, b, cfg->trigger_radius, pos, step)) continue;
        const float speed = sqrtf(step[0] * step[0] + step[2] * step[2]);
        push[0] = step[0] / speed;
        push[1] = step[2] / speed;
        return true;
    }
    return false;
}

static void draw_at(uint32_t model_table, uint32_t model_count, uint32_t index, const float pos[3], const float basis[9],
    float alpha)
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

static void draw_shards(const CustomProps *p, const CustomPropState *st, uint32_t model_table, uint32_t model_count)
{
    for (unsigned i = 0u; i < p->count; ++i) {
        const CustomProp *cfg = &p->items[i];
        for (unsigned k = 0u; st->items[i].broken && k < cfg->shard_count; ++k) {
            const CustomPropShard *shard = &p->shards[cfg->shard_first + k];
            const float start[3] = {shard->pos[0], shard->pos[1] + 1.0f, shard->pos[2]};
            float at[3], basis[9], alpha;
            if (custom_props_shard(&st->items[i], k, cfg->shard_life, start, custom_stage_floor_y, at, basis, &alpha))
                draw_at(model_table, model_count, shard->model, at, basis, alpha);
        }
    }
}

static void draw_runners(const CustomPropRunners *r, const CustomPropState *st, uint32_t model_table, uint32_t model_count)
{
    if (r->count == 0u || !st->items[r->prop].broken) return;
    const uint32_t age = st->items[r->prop].age;
    for (unsigned i = 0u; i < r->count; ++i) {
        float now[2], next[2];
        custom_props_runner(r, i, (float)age, now);
        custom_props_runner(r, i, (float)age + 1.0f, next);
        const float yaw = atan2f(next[0] - now[0], next[1] - now[1]) * (180.0f / 3.14159265358979f);
        for (unsigned s = 0u; s < 2u; ++s) {
            const float dx = now[0] - st->prev_pos[s][0], dz = now[1] - st->prev_pos[s][2];
            const float away = sqrtf(dx * dx + dz * dz), room = 1.2f;
            if (away >= room || away < 0.001f) continue;
            now[0] += dx / away * (room - away);
            now[1] += dz / away * (room - away);
        }
        const float at[3] = {now[0], custom_stage_floor_y(now[0], now[1]), now[1]};
        const uint32_t frame = (age + i * 7u) % r->period * r->frame_count / r->period;
        float basis[9];
        rotation('y', yaw, basis);
        draw_at(model_table, model_count, r->frames[frame], at, basis, 1.0f);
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
            if (match_starts || (round_starts && p->items[i].kind != CUSTOM_PROP_SHATTER))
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
            if (cfg->kind == CUSTOM_PROP_SHATTER) {
                for (unsigned s = 0u; fighting && st.prev_valid && !st.items[i].broken && s < 2u && impact == 0; ++s) {
                    if (!active[s] || (hit[s] == 0u && !is_impact_motion(motion[s]))) continue;
                    const float step[3] = {fpos[s][0] - st.prev_pos[s][0], 0.0f, fpos[s][2] - st.prev_pos[s][2]};
                    impact = shatter_hit(cfg, fpos[s], step, st.items[i].push);
                }
                if (impact != 0) st.items[i].seed = float_bits(st.items[i].push[0]) + i * 0x9e3779b9u + frames;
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
            custom_props_step_one(cfg, &st.items[i], impact);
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
        const float pos[3] = {
            cfg->pos[0] + offset[0],
            cfg->pos[1] + offset[1] + 1.0f,
            cfg->pos[2] + offset[2],
        };
        uint32_t tr[3];
        memcpy(tr, pos, sizeof tr);
        /* A broken one lies on the floor, out of the way. */
        const bool lies = st.items[i].broken && cfg->kind != CUSTOM_PROP_SHATTER;
        const bool shattered = st.items[i].broken && !lies;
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
    draw_shards(p, &st, model_table, model_count);
    draw_runners(&p->runners, &st, model_table, model_count);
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
