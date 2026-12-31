/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "custom_stage_lighting.h"
#include "custom_stage_bundle.h"
#include "kernel_abi.h"
#include "live_session.h"

#include <math.h>
#include <string.h>

_Static_assert(CUSTOM_LIGHTING_LIGHT_MAX == CUSTOM_LIGHT_COUNT, "light count mismatch");
_Static_assert(CUSTOM_LIGHTING_LIGHT_WORDS == CUSTOM_LIGHT_WORDS, "light word count mismatch");

enum {
    SLOT_WORK = 0x0087d094u,       /* per slot (20-byte stride): its 256 KB work buffer */
    SLOT_STRIDE = 20u,
    STAGE_SUSPENDED = 0x00e0d7b8u, /* stage_task's copy of g_game_tasks_suspended */
    CAMERA_MATRIX = 0x00877eb0u,
    CAMERA_EYE_X = 0x0087ad6cu,
    CAMERA_EYE_Z = 0x008783e8u,
    CAMERA_TARGET_X = 0x0087d214u,
    CAMERA_TARGET_Z = 0x00877ef4u,
    MATRIX_PUSH = 0x002840d0u,      /* fastcall: ECX a matrix to load, or 0 */
    MATRIX_POP = 0x00284140u,       /* fastcall: ECX the levels to pop */
    MATRIX_LOAD = 0x00283ea0u,      /* fastcall: ECX the matrix */
    MATRIX_TRANSLATE = 0x00283fc0u, /* cdecl (x, y, z) */
    MODEL_DRAW = 0x00288aa0u,       /* fastcall: ECX the model */
    LIGHT_DESC_STRIDE = 0x58u,
    LIGHTING_MAGIC = 0x54474c43u, /* "CLGT" */
};

static const float kPi = 3.14159265358979323846f;
static const float kTwoPi = 6.28318530717959f;

static uint32_t next_random(uint32_t *rng)
{
    uint32_t x = *rng;
    if (x == 0u) x = 0x2545f491u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *rng = x;
    return x;
}

static float rand_range(uint32_t *rng, float span)
{
    return span > 0.0f ? ((float)(next_random(rng) >> 8) / 16777216.0f) * span : 0.0f;
}

static float guest_float(uint32_t address)
{
    float value;
    memcpy(&value, recomp_memory(address, 4u), 4u);
    return value;
}

static uint32_t work_buffer(uint32_t slot)
{
    return slot < 2u ? *recomp_memory_u32(SLOT_WORK + slot * SLOT_STRIDE) : 0u;
}

static float lerp_f(float a, float b, float t) { return a + (b - a) * t; }

static void to_world(const float m[16], const float v[3], float w, float out[3])
{
    for (unsigned lane = 0u; lane < 3u; ++lane)
        out[lane] = v[0] * m[lane] + v[1] * m[4u + lane] + v[2] * m[8u + lane] + w * m[12u + lane];
}

static float dot3(const float a[3], const float b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

static void cross3(const float a[3], const float b[3], float out[3])
{
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

static void normalize3(float v[3])
{
    const float len = sqrtf(dot3(v, v));
    if (len > 1e-6f) {
        v[0] /= len;
        v[1] /= len;
        v[2] /= len;
    }
}

void custom_lighting_oscillate_rgba(const float base[4], const float amp[4], float phase, float period, float out[4])
{
    const float t = period > 0.0f ? fmodf(phase, period) / period : 0.0f;
    const float theta = kTwoPi * t;
    out[0] = (cosf(theta) + 1.0f) * amp[0] + base[0];
    out[1] = (sinf(theta) + 1.0f) * amp[1] + base[1];
    out[2] = (sinf(2.0f * theta) + 1.0f) * amp[2] + base[2];
    out[3] = (cosf(2.0f * theta) + 1.0f) * amp[3] + base[3];
}

void custom_lighting_apply_motion(const uint32_t base_row[CUSTOM_LIGHTING_LIGHT_WORDS], const CustomLightMotion *m,
    uint32_t frames, uint32_t out_row[CUSTOM_LIGHTING_LIGHT_WORDS])
{
    memcpy(out_row, base_row, CUSTOM_LIGHTING_LIGHT_WORDS * sizeof(uint32_t));
    if (m == NULL) return;
    if (out_row[0] == 1u && m->sway_period != 0u) {
        const float sway = sinf(kTwoPi * (float)(frames % m->sway_period) / (float)m->sway_period);
        out_row[7] = (uint32_t)((int32_t)out_row[7] + (int32_t)lrintf(m->sway_pitch * sway)) & 0xffffu;
        out_row[8] = (uint32_t)((int32_t)out_row[8] + (int32_t)lrintf(m->sway_yaw * sway)) & 0xffffu;
    }
    if (out_row[0] == 1u && (m->spin_pitch != 0 || m->spin_yaw != 0)) {
        const int64_t f = (int64_t)frames;
        out_row[7] = (uint32_t)((int64_t)out_row[7] + f * (int64_t)m->spin_pitch) & 0xffffu;
        out_row[8] = (uint32_t)((int64_t)out_row[8] + f * (int64_t)m->spin_yaw) & 0xffffu;
    } else if (out_row[0] == 2u && m->has_orbit && m->orbit_period != 0u) {
        const float theta = kTwoPi * (float)(frames % m->orbit_period) / (float)m->orbit_period;
        const float pos[3] = {
            m->orbit_center[0] + m->orbit_radius * sinf(theta),
            m->orbit_center[1],
            m->orbit_center[2] + m->orbit_radius * cosf(theta),
        };
        memcpy(out_row + 9, pos, sizeof pos);
    }
}

static void eval_scenery_row(const uint32_t row[CUSTOM_LIGHTING_LIGHT_WORDS], const float m[16],
    RecompStageScenery *out)
{
    if (row[0] != 1u && row[0] != 2u) return;
    RecompStageLight *light = &out->lights[out->light_count++];
    light->point = row[0] == 2u;
    memcpy(light->color, row + 4, sizeof light->color);
    memcpy(light->attenuation, row + 12, sizeof light->attenuation);
    memcpy(&light->range, row + 15, sizeof light->range);
    float at[3];
    if (light->point) {
        memcpy(at, row + 9, sizeof at);
        at[1] += 1.0f;
    } else {
        const float turn = kPi / 32768.0f, pitch = (float)row[7] * turn, yaw = (float)row[8] * turn;
        at[0] = sinf(yaw) * cosf(pitch);
        at[1] = sinf(pitch);
        at[2] = cosf(yaw) * cosf(pitch);
    }
    to_world(m, at, light->point ? 1.0f : 0.0f, light->at);
}

static void lerp_light_row(const uint32_t a[CUSTOM_LIGHTING_LIGHT_WORDS],
    const uint32_t b[CUSTOM_LIGHTING_LIGHT_WORDS], float t, uint32_t out[CUSTOM_LIGHTING_LIGHT_WORDS])
{
    memcpy(out, a, CUSTOM_LIGHTING_LIGHT_WORDS * sizeof(uint32_t));
    if (t <= 0.0f) return;
    float ca[3], cb[3], cc[3];
    memcpy(ca, a + 4, sizeof ca);
    memcpy(cb, b + 4, sizeof cb);
    for (unsigned c = 0u; c < 3u; ++c) cc[c] = lerp_f(ca[c], cb[c], t);
    memcpy(out + 4, cc, sizeof cc);
    if (a[0] == 2u && b[0] == 2u) {
        float pa[3], pb[3], pc[3];
        memcpy(pa, a + 9, sizeof pa);
        memcpy(pb, b + 9, sizeof pb);
        for (unsigned c = 0u; c < 3u; ++c) pc[c] = lerp_f(pa[c], pb[c], t);
        memcpy(out + 9, pc, sizeof pc);
    }
}

void custom_lighting_eval_scenery(const CustomScenery *s, uint32_t frames, const float camera[16],
    RecompStageScenery *out)
{
    memset(out, 0, sizeof *out);
    out->valid = s->enabled;
    if (!s->enabled) return;
    out->frames = frames;
    const float up[3] = {0.0f, 1.0f, 0.0f};
    to_world(camera, up, 0.0f, out->up);

    out->fog = s->has_fog;
    memcpy(out->fog_far, s->fog_far, sizeof out->fog_far);
    memcpy(out->fog_middle, s->fog_middle, sizeof out->fog_middle);
    out->fog_near = s->fog_near;
    out->fog_amount = s->fog_amount;

    if (s->keyframe_count != 0u) {
        uint64_t total = 0u;
        for (unsigned i = 0u; i < s->keyframe_count; ++i)
            total += (uint64_t)s->keyframes[i].hold + (uint64_t)s->keyframes[i].blend;
        uint64_t pos = total != 0u ? (uint64_t)frames % total : 0u;
        unsigned k = 0u;
        while (k + 1u < s->keyframe_count) {
            const uint64_t span = (uint64_t)s->keyframes[k].hold + (uint64_t)s->keyframes[k].blend;
            if (pos < span) break;
            pos -= span;
            ++k;
        }
        const CustomSceneryKeyframe *a = &s->keyframes[k];
        const CustomSceneryKeyframe *b = &s->keyframes[(k + 1u) % s->keyframe_count];
        const float t = pos < a->hold || a->blend == 0u ? 0.0f : (float)(pos - a->hold) / (float)a->blend;
        for (unsigned c = 0u; c < 3u; ++c) {
            out->sky[c] = lerp_f(a->sky[c], b->sky[c], t);
            out->ground[c] = lerp_f(a->ground[c], b->ground[c], t);
        }
        const unsigned lcount = a->light_count != 0u ? a->light_count : s->light_count;
        for (unsigned l = 0u; l < lcount; ++l) {
            const uint32_t *ra = l < a->light_count ? a->lights[l] : s->lights[l];
            const uint32_t *rb = l < b->light_count ? b->lights[l] : ra;
            uint32_t blended[CUSTOM_LIGHTING_LIGHT_WORDS], moved[CUSTOM_LIGHTING_LIGHT_WORDS];
            lerp_light_row(ra, rb, t, blended);
            custom_lighting_apply_motion(blended, &s->light_motion[l], frames, moved);
            eval_scenery_row(moved, camera, out);
        }
        if (a->has_fog && b->has_fog) {
            out->fog = true;
            for (unsigned c = 0u; c < 4u; ++c) {
                out->fog_far[c] = lerp_f(a->fog_far[c], b->fog_far[c], t);
                out->fog_middle[c] = lerp_f(a->fog_middle[c], b->fog_middle[c], t);
            }
            out->fog_near = lerp_f(a->fog_near, b->fog_near, t);
            out->fog_amount = lerp_f(a->fog_amount, b->fog_amount, t);
        }
    } else {
        memcpy(out->sky, s->sky, sizeof out->sky);
        memcpy(out->ground, s->ground, sizeof out->ground);
        for (unsigned l = 0u; l < s->light_count; ++l) {
            uint32_t moved[CUSTOM_LIGHTING_LIGHT_WORDS];
            custom_lighting_apply_motion(s->lights[l], &s->light_motion[l], frames, moved);
            eval_scenery_row(moved, camera, out);
        }
    }

    for (unsigned r = 0u; r < s->rig_count && r < CUSTOM_SCENERY_RIG_MAX; ++r) {
        const CustomSceneryRigSpec *spec = &s->rigs[r];
        const float base4[4] = {spec->base[0], spec->base[1], spec->base[2], 0.0f};
        const float amp4[4] = {spec->amp[0], spec->amp[1], spec->amp[2], 0.0f};
        float col[4];
        if (spec->period != 0u) {
            custom_lighting_oscillate_rgba(base4, amp4, (float)(frames % spec->period), (float)spec->period, col);
        } else {
            memcpy(col, base4, sizeof col);
        }
        RecompStageSceneryRig *dst = &out->rigs[r];
        dst->valid = true;
        dst->sky[0] = col[0];
        dst->sky[1] = col[1];
        dst->sky[2] = col[2];
        if (spec->swap_ground_rb) {
            dst->ground[0] = col[2];
            dst->ground[1] = col[1];
            dst->ground[2] = col[0];
        } else {
            memcpy(dst->ground, dst->sky, sizeof dst->ground);
        }
    }
}

/* ---- Projected spotlights (DOA4 0x82689548, 0x82689630, 0x82689838, 0x82689970, 0x8268a3c0) ---- */

static void projector_reaim(const CustomProjectors *p, uint32_t *rng, CustomProjectorSpotState *spot, float cam_yaw)
{
    spot->angle = cam_yaw + rand_range(rng, kPi * 0.5f) - kPi * 0.25f;
    spot->dist = p->dist_min + rand_range(rng, p->dist_max - p->dist_min);
    const float speed = p->vel_min + rand_range(rng, p->vel_max - p->vel_min);
    spot->vel = spot->angle >= cam_yaw ? -speed : speed;
    spot->frame = 0u;
    spot->seq = p->sequence_count != 0u ? next_random(rng) % p->sequence_count : 0u;
}

void custom_lighting_projectors_init(const CustomProjectors *p, uint8_t stage_id, CustomLightingState *st)
{
    memset(st, 0, sizeof *st);
    st->magic = LIGHTING_MAGIC;
    st->stage_id = stage_id;
    st->rng = 0x6d2b79f5u ^ ((uint32_t)stage_id * 0x9e3779b9u);
    if (!p->enabled) return;
    const uint32_t first_count = p->sequence_count != 0u ? p->sequences[0].count : 1u;
    const uint32_t half = first_count >> 1u;
    for (unsigned i = 0u; i < p->light_count && i < CUSTOM_PROJECTOR_LIGHT_MAX; ++i) {
        CustomProjectorSpotState *spot = &st->spots[i];
        spot->angle = rand_range(&st->rng, kPi * 0.5f) - kPi * 0.25f;
        spot->dist = p->dist_min + rand_range(&st->rng, p->dist_max - p->dist_min);
        const float speed = p->vel_min + rand_range(&st->rng, p->init_vel_max - p->vel_min);
        spot->vel = spot->angle >= 0.0f ? -speed : speed;
        spot->seq = 0u;
        spot->frame = half != 0u ? (next_random(&st->rng) % half) + half * i : 0u;
        if (spot->frame >= first_count) spot->frame = first_count - 1u;
        spot->osc_t = 0.0f;
    }
}

void custom_lighting_projectors_step(const CustomProjectors *p, CustomLightingState *st, float cam_yaw)
{
    if (!p->enabled || p->sequence_count == 0u) return;
    const uint32_t step = p->step != 0u ? p->step : 1u;
    for (unsigned i = 0u; i < p->light_count && i < CUSTOM_PROJECTOR_LIGHT_MAX; ++i) {
        CustomProjectorSpotState *spot = &st->spots[i];
        spot->angle += spot->vel;
        if (st->frames % step == 0u) {
            ++spot->frame;
            const uint32_t seq_count = p->sequences[spot->seq % p->sequence_count].count;
            if (spot->frame >= seq_count) projector_reaim(p, &st->rng, spot, cam_yaw);
        }
        spot->osc_t += 1.0f;
        const float period = p->lights[i].period;
        if (period > 0.0f && spot->osc_t > period) spot->osc_t = 0.0f;
    }
}

void custom_lighting_projector_matrix(const CustomProjectors *p, const CustomProjectorSpotState *spot,
    const float camera[16], float at[3][4])
{
    const float origin_stage[3] = {p->origin[0], p->origin[1] + 1.0f, p->origin[2]};
    const float target_stage[3] = {spot->dist * cosf(spot->angle), p->target_y + 1.0f, spot->dist * sinf(spot->angle)};
    const float up_stage[3] = {0.0f, 1.0f, 0.0f};
    float origin_w[3], target_w[3], up_w[3];
    to_world(camera, origin_stage, 1.0f, origin_w);
    to_world(camera, target_stage, 1.0f, target_w);
    to_world(camera, up_stage, 0.0f, up_w);
    normalize3(up_w);

    float forward[3] = {target_w[0] - origin_w[0], target_w[1] - origin_w[1], target_w[2] - origin_w[2]};
    const float d = sqrtf(dot3(forward, forward));
    if (d <= 1e-4f || p->half_size <= 1e-4f) {
        memset(at, 0, sizeof(float) * 12u);
        return;
    }
    forward[0] /= d;
    forward[1] /= d;
    forward[2] /= d;

    float right[3], cam_up[3];
    cross3(up_w, forward, right);
    normalize3(right);
    cross3(forward, right, cam_up);
    normalize3(cam_up);

    /* DOA4 0x82689cd0..0x8268a3c0: fov = 2 * atan(half_size / d), aspect = 1.0 -> 1 / tan(fov/2) = d / half_size. */
    const float half_scale = 0.5f * (d / p->half_size);
    float r0[3], r1[3];
    for (unsigned c = 0u; c < 3u; ++c) {
        r0[c] = half_scale * right[c] + 0.5f * forward[c];
        r1[c] = -half_scale * cam_up[c] + 0.5f * forward[c];
        at[0][c] = r0[c];
        at[1][c] = r1[c];
        at[2][c] = forward[c];
    }
    at[0][3] = -dot3(origin_w, r0);
    at[1][3] = -dot3(origin_w, r1);
    at[2][3] = -dot3(origin_w, forward);
}

/* ---- Guest state & runtime hooks ----------------------------------------- */

static bool needs_lighting_state(const CustomStage *s)
{
    if (s->scenery.enabled || s->effects.projectors.enabled) return true;
    for (unsigned l = 0u; l < CUSTOM_LIGHT_COUNT; ++l)
        if (s->light_motion[l].spin_pitch != 0 || s->light_motion[l].spin_yaw != 0 || s->light_motion[l].has_orbit)
            return true;
    return false;
}

static bool load_state(const CustomStage *s, uint32_t slot, CustomLightingState *st)
{
    if (!needs_lighting_state(s)) return false;
    const uint32_t work = work_buffer(slot);
    if (work == 0u) return false;
    memcpy(st, recomp_memory(work + CUSTOM_LIGHTING_WORK_OFFSET, sizeof *st), sizeof *st);
    if (st->magic != LIGHTING_MAGIC || st->stage_id != s->id)
        custom_lighting_projectors_init(&s->effects.projectors, s->id, st);
    return true;
}

static void store_state(uint32_t slot, const CustomLightingState *st)
{
    const uint32_t work = work_buffer(slot);
    if (work != 0u) memcpy(recomp_memory(work + CUSTOM_LIGHTING_WORK_OFFSET, sizeof *st), st, sizeof *st);
}

void custom_stage_lighting_reset(const CustomStage *s, uint32_t slot)
{
    if (!needs_lighting_state(s) || work_buffer(slot) == 0u) return;
    CustomLightingState st;
    custom_lighting_projectors_init(&s->effects.projectors, s->id, &st);
    store_state(slot, &st);
}

void custom_stage_lighting_begin(const CustomStage *s, uint32_t slot)
{
    CustomLightingState st;
    const bool has_state = load_state(s, slot, &st);
    if (has_state && *recomp_memory(STAGE_SUSPENDED, 1u) == 0u) {
        ++st.frames;
        if (s->effects.projectors.enabled) {
            const float dx = guest_float(CAMERA_TARGET_X) - guest_float(CAMERA_EYE_X);
            const float dz = guest_float(CAMERA_TARGET_Z) - guest_float(CAMERA_EYE_Z);
            const float cam_yaw = dx * dx + dz * dz > 1e-6f ? atan2f(dz, dx) : 0.0f;
            custom_lighting_projectors_step(&s->effects.projectors, &st, cam_yaw);
        }
        store_state(slot, &st);
    }

    float camera[16];
    memcpy(camera, recomp_memory(CAMERA_MATRIX, sizeof camera), sizeof camera);
    custom_lighting_eval_scenery(&s->scenery, has_state ? st.frames : 0u, camera, &recomp_stage_scenery);

    /* The neon goes out at a slam on the danger floor and flickers back (DOA4 0x82687680). */
    const int32_t slammed = custom_stage_burst_floor_age(&s->effects.wall_burst, s->id, slot);
    for (unsigned r = 0u; r < s->scenery.rig_count && slammed >= 0; ++r) {
        const CustomSceneryRigSpec *spec = &s->scenery.rigs[r];
        if ((uint32_t)slammed >= spec->pulse_count) continue;
        for (unsigned c = 0u; c < 3u; ++c) {
            recomp_stage_scenery.rigs[r].sky[c] *= spec->pulse[slammed];
            recomp_stage_scenery.rigs[r].ground[c] *= spec->pulse[slammed];
        }
    }

    const CustomProjectors *p = &s->effects.projectors;
    if (has_state && p->enabled && p->sequence_count != 0u && !recomp_live_skip_hidden_draw()) {
        const float shown = custom_stage_burst_projector_alpha(&s->effects.wall_burst, s->id, slot);
        for (unsigned i = 0u; i < p->light_count && i < CUSTOM_PROJECTOR_LIGHT_MAX; ++i) {
            const CustomProjectorSpotState *spot = &st.spots[i];
            const CustomProjectorSeq *seq = &p->sequences[spot->seq % p->sequence_count];
            RecompStageProjector *dst = &recomp_stage_scenery.projectors[i];
            dst->enabled = true;
            dst->tex_index = seq->start + (spot->frame < seq->count ? spot->frame : 0u);
            custom_lighting_projector_matrix(p, spot, camera, dst->at);
            custom_lighting_oscillate_rgba(p->lights[i].base, p->lights[i].amp, spot->osc_t, p->lights[i].period,
                dst->color);
            dst->color[3] *= shown;
        }
    }
}

void custom_stage_lighting_draw(const CustomStage *s, uint32_t slot, uint32_t model_table, uint32_t model_count)
{
    (void)slot;
    const CustomProjectors *p = &s->effects.projectors;
    if (!p->enabled || recomp_live_skip_hidden_draw() || p->model_index >= model_count) return;
    const uint32_t model = *recomp_memory_u32(model_table + p->model_index * 4u);
    if (model == 0u) return;
    const float pos[3] = {0.0f, 1.0f, 0.0f};
    uint32_t offset[3];
    memcpy(offset, pos, sizeof offset);
    recomp_runtime.registers.ecx = 0u;
    kernel_call_guest(MATRIX_PUSH, NULL, 0u);
    recomp_runtime.registers.ecx = CAMERA_MATRIX;
    kernel_call_guest(MATRIX_LOAD, NULL, 0u);
    kernel_call_guest(MATRIX_TRANSLATE, offset, 3u);
    recomp_runtime.registers.ecx = model;
    kernel_call_guest(MODEL_DRAW, NULL, 0u);
    recomp_runtime.registers.ecx = 1u;
    kernel_call_guest(MATRIX_POP, NULL, 0u);
}

void custom_stage_lighting_write_fighters(const CustomStage *s, uint32_t slot, uint32_t area, uint32_t descs)
{
    CustomLightingState st;
    const uint32_t frames = load_state(s, slot, &st) ? st.frames : 0u;
    for (unsigned l = 0u; l < CUSTOM_LIGHT_COUNT; ++l) {
        uint32_t row[CUSTOM_LIGHT_WORDS];
        if (area < s->area_count && s->areas[area].has_lights) memcpy(row, s->areas[area].lights[l], sizeof row);
        else custom_lighting_apply_motion(s->lights[l], &s->light_motion[l], frames, row);
        uint8_t *desc = recomp_memory(descs + l * LIGHT_DESC_STRIDE, LIGHT_DESC_STRIDE);
        for (unsigned w = 0u; w < CUSTOM_LIGHT_WORDS; ++w)
            memcpy(desc + 4u * (w == 0u ? 0u : w < 4u ? w + 1u : w + 2u), &row[w], 4u);
    }
}
