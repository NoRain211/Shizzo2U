/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "custom_stage_props.h"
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
    PROP_WALL_SEGMENTS = 0x00e0d664u, /* 8 bytes each, the type at 6 */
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

/* A broken wall prop's segments get type 0, which nothing collides with. The table is in guest RAM, so a
   rollback rewinds it with the props. */
static void open_walls(const CustomProps *p, const CustomPropState *st)
{
    const uint32_t count = *recomp_memory_u32(PROP_WALL_COUNT), segments = *recomp_memory_u32(PROP_WALL_SEGMENTS);
    if (segments == 0u) return;
    for (unsigned i = 0u; i < p->count; ++i) {
        const CustomProp *cfg = &p->items[i];
        if ((uint32_t)cfg->wall_first + cfg->wall_count > count) continue;
        const uint8_t type = st->items[i].broken ? 0u : cfg->wall_type;
        for (unsigned w = 0u; w < cfg->wall_count; ++w) {
            uint8_t *at = recomp_memory(segments + (cfg->wall_first + w) * 8u + 6u, 1u);
            if (*at != type) *at = type;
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
        if (fighting && !st.fighting) {
            memset(st.items, 0, sizeof st.items);
        }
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
            if (cfg->wall_count != 0u) {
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
        const float alpha = (cfg->fade >= 0 && (unsigned)cfg->fade < fade_count && fade_alpha != NULL && !st.items[i].broken)
            ? fade_alpha[cfg->fade]
            : 1.0f;
        call_ecx(PROP_MATRIX_PUSH, 0u);
        call_ecx(PROP_MATRIX_LOAD, PROP_CAMERA_MATRIX);
        kernel_call_guest(PROP_MATRIX_TRANSLATE, tr, 3u);
        apply_basis(basis);
        for (unsigned m = 0u; m < cfg->model_count; ++m) {
            const uint32_t idx = cfg->models[m];
            if (idx >= model_count) continue;
            const uint32_t model = *recomp_memory_u32(model_table + idx * 4u);
            if (model != 0u) draw_with_alpha(model, alpha);
        }
        call_ecx(PROP_MATRIX_POP, 1u);
    }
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
