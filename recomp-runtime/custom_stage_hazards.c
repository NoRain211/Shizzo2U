/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "custom_stage_hazards.h"
#include "kernel_abi.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* What the electrocution reads and calls in the game. */
enum {
    SHOCK_SLOT_WORK = 0x0087d094u,     /* per slot (20-byte stride): its 256 KB work buffer */
    SHOCK_SLOT_STRIDE = 20u,
    SHOCK_WALL_STATE = 0x0087ae74u,    /* u8, stride 0x94: 4 after a punished danger-wall hit */
    SHOCK_FIGHTER_STRIDE = 0x94u,
    /* g_fighter_camera_focus: fighter_frame_update (0xe3460) copies each of
       the 32 bone matrices' translation here, 16 bytes apart. */
    SHOCK_BONES = 0x008793f0u,
    SHOCK_BONES_STRIDE = 0x200u,
    SHOCK_CAMERA_EYE_X = 0x0087ad6cu,
    SHOCK_CAMERA_EYE_Y = 0x0087ae20u,
    SHOCK_CAMERA_EYE_Z = 0x008783e8u,
    SHOCK_CAMERA_YAW = 0x00877ea4u,
    SHOCK_CAMERA_PITCH = 0x0087cfacu,
    SHOCK_CAMERA_MATRIX = 0x00877eb0u,
    SHOCK_MATRIX_CURRENT = 0x00ea6080u,
    SHOCK_MATRIX_PUSH = 0x002840d0u,       /* fastcall: ECX a matrix to load, or 0 */
    SHOCK_MATRIX_POP = 0x00284140u,        /* fastcall: ECX the levels */
    SHOCK_MATRIX_LOAD = 0x00283ea0u,       /* fastcall: ECX the matrix */
    SHOCK_MATRIX_TRANSLATE = 0x00283fc0u,  /* cdecl (x, y, z) */
    SHOCK_MATRIX_ROTATE_Y = 0x002853e0u,   /* cdecl (angle) */
    SHOCK_MATRIX_ROTATE_X = 0x002852c0u,   /* cdecl (angle) */
    SHOCK_MATRIX_SCALE = 0x00283d30u,      /* cdecl (sx, sy, sz) */
    SHOCK_MODEL_DRAW_NOCULL = 0x002890f0u, /* fastcall: ECX model, EDX flags, then the alpha */
    SHOCK_SET_BLEND_MODE = 0x00289980u,    /* cdecl (src, dst) */
    SHOCK_FADED_SORTED = 0x400u,
    SHOCK_BLEND_SRCALPHA = 0x302u,
    SHOCK_BLEND_INVSRCALPHA = 0x303u,
    SHOCK_BLEND_ONE = 1u,
    SHOCK_STATE_MAGIC = 0x4b434853u, /* "SHCK" */
    /* What decides a danger hit (fighter_state_airborne 0x114f2b..0x1153a0,
       fighter_wall_hit_events_update 0x107b60, stage_boundary_constraint_update
       0x107550), read only by the trace. */
    TRACE_MOTION_CLASS = 0x0087ae67u,  /* u8, stride 0x94 */
    TRACE_MOVE_ID = 0x0087ae62u,       /* u16, stride 0x94 */
    TRACE_HIT_KIND = 0x00df3a90u,      /* u8: 2 a launch aimed at a wall, 4 a throw into one */
    TRACE_WALL_AIMED = 0x00df3a38u,    /* u8: 1 when the launch found the wall */
    TRACE_WALL_ANGLE = 0x00df3e18u,    /* u8: 0 head-on (within 15 degrees), 1 or 2 glancing */
    TRACE_WALL_REACH = 0x00df3c74u,    /* f32: the wall's distance at the launch; punishes up to 3 */
    TRACE_WALL_TYPE = 0x00df3e1cu,     /* u32: the wall type the launch found */
    TRACE_DANGER = 0x00df3bf0u,        /* u8: the danger bounce started */
    TRACE_DANGER_DAMAGE = 0x00df38c8u, /* u16: extra damage the next hit adds */
};

_Static_assert(sizeof(CustomShockState) <= CUSTOM_SHOCK_WORK_SIZE, "the shock state overruns its work buffer slice");
static const float ARC_T1 = 0.33f, ARC_T2 = 0.67f; /* DOA3 0x3ea8f5c3, 0x3f2b851f */

void custom_electrocution_defaults(CustomElectrocution *e)
{
    /* DOA3 0x12fc30: 10 arcs of 6 segments, width 0.275 (0x3e8ccccd), jitter
       0.075 (0x3d99999a), orb 1.0, life 60 * 0.75 (0x2fd55c, 0x1ed6e4). */
    static const uint8_t bones[] = {5u, 11u, 6u, 12u, 3u, 9u, 4u, 10u, 7u, 13u, 8u, 14u, 0u, 1u};
    memset(e, 0, sizeof *e);
    e->arcs = 10u;
    e->segments = 6u;
    e->life = 45;
    e->width = 0.275f;
    e->jitter = 0.075f;
    e->orb_scale = 1.0f;
    e->glow_scale = 3.0f;
    memcpy(e->bones, bones, sizeof bones);
    e->bone_count = sizeof bones;
}

static uint32_t next_rng(CustomShockState *st)
{
    uint32_t x = st->rng != 0u ? st->rng : 0x6d2b79f5u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    st->rng = x;
    return x;
}

/* A fixed value in [-1, 1) for an index: the jitter DOA3 reads from its noise table. */
static float noise_at(uint32_t i)
{
    i ^= i >> 16;
    i *= 0x7feb352du;
    i ^= i >> 15;
    i *= 0x846ca68bu;
    i ^= i >> 16;
    return (float)(i >> 8) * (2.0f / 16777216.0f) - 1.0f;
}

void custom_hazards_state_init(CustomShockState *st, uint8_t stage_id)
{
    memset(st, 0, sizeof *st);
    st->magic = SHOCK_STATE_MAGIC;
    st->stage_id = stage_id;
    st->rng = 0x2545f491u ^ ((uint32_t)stage_id * 0x9e3779b9u);
    for (unsigned f = 0u; f < CUSTOM_SHOCK_FIGHTERS; ++f) {
        st->fighters[f].glow_life = -1;
        for (unsigned k = 0u; k < CUSTOM_SHOCK_ARC_MAX; ++k) st->fighters[f].arcs[k].life = -1;
    }
}

unsigned custom_hazards_nearest_gap(const CustomArcs *arcs, const float p[3])
{
    unsigned best = 0u;
    float best_d = INFINITY;
    for (unsigned g = 0u; g < arcs->gap_count; ++g) {
        float c[3] = {0.0f, 0.0f, 0.0f};
        for (unsigned i = 0u; i < 6u; ++i)
            for (unsigned k = 0u; k < 3u; ++k) c[k] += arcs->gaps[g].pins[i][k] / 6.0f;
        const float dx = c[0] - p[0], dy = c[1] - p[1], dz = c[2] - p[2];
        const float d = dx * dx + dy * dy + dz * dz;
        if (d < best_d) {
            best_d = d;
            best = g;
        }
    }
    return best;
}

/* The fade over the last quarter of a life, as the fence arcs (0x131a00) and
   the orb (0x12cce0) do. */
static int16_t fade_frames(int16_t max_life) { return max_life / 4 > 0 ? (int16_t)(max_life / 4) : 1; }

static float life_alpha(int16_t life, int16_t max_life)
{
    const int16_t fade = fade_frames(max_life);
    if (life <= 0) return 0.0f;
    return life > fade ? 1.0f : (float)life / (float)fade;
}

/* DOA3 0x12fc30: arc k runs from a random bone to pin row (k / 2) % 3 of the
   gap's one side or the other, its inner points lifted by a noise value. */
static void spawn_arc(const CustomElectrocution *e, CustomShockState *st, CustomShockArc *a, unsigned k, unsigned gap)
{
    const unsigned row = (k / 2u) % 3u;
    const float u = (float)(next_rng(st) >> 8) * (2.0f / 16777216.0f) - 1.0f;
    const float v = (float)(next_rng(st) >> 8) * (2.0f / 16777216.0f) - 1.0f;
    memset(a, 0, sizeof *a);
    a->pin = (uint8_t)((k & 1u) != 0u ? row : row + 3u);
    a->gap = (uint8_t)gap;
    a->bone = e->bones[next_rng(st) % e->bone_count];
    a->rise[0] = k < 4u ? u - 0.2f : u * 0.6f - 0.2f;
    a->rise[1] = k < 4u ? v - 0.2f : v * 0.6f - 0.2f;
    a->noise_idx = (uint16_t)(next_rng(st) % 0x300u);
    a->anim_frame = (uint8_t)next_rng(st);
    a->life = a->max_life = e->life;
}

uint32_t custom_hazards_step(const CustomElectrocution *e, const CustomArcs *arcs, CustomShockState *st,
    const uint8_t wall_state[CUSTOM_SHOCK_FIGHTERS], float bones[CUSTOM_SHOCK_FIGHTERS][CUSTOM_SHOCK_BONE_MAX][3])
{
    uint32_t shocked = 0u;
    for (unsigned f = 0u; f < CUSTOM_SHOCK_FIGHTERS; ++f) {
        CustomShockFighter *fighter = &st->fighters[f];
        if (fighter->glow_life >= 0) --fighter->glow_life;
        fighter->glow_noise = next_rng(st);
        for (unsigned k = 0u; k < CUSTOM_SHOCK_ARC_MAX; ++k) {
            CustomShockArc *a = &fighter->arcs[k];
            if (a->life < 0) continue;
            if (a->life > fade_frames(a->max_life)) {
                a->noise_idx = (uint16_t)(a->noise_idx + 8u);
                ++a->anim_frame;
            }
            --a->life;
        }
        if (wall_state[f] != CUSTOM_SHOCK_DANGER_STATE || arcs->gap_count == 0u || e->bone_count == 0u) continue;
        /* While the hit lasts, DOA3 restarts the orb and refills the arcs each update. */
        const unsigned gap = custom_hazards_nearest_gap(arcs, bones[f][e->glow_bone]);
        if (gap < 32u) shocked |= 1u << gap;
        fighter->glow_life = fighter->glow_max = e->life;
        const unsigned count = e->arcs < CUSTOM_SHOCK_ARC_MAX ? e->arcs : CUSTOM_SHOCK_ARC_MAX;
        for (unsigned k = 0u; k < count; ++k)
            if (fighter->arcs[k].life < 0) spawn_arc(e, st, &fighter->arcs[k], k, gap);
    }
    return shocked;
}

void custom_hazards_arc_points(const CustomShockArc *a, const float body[3], const float pin[3], float p[4][3])
{
    for (unsigned k = 0u; k < 3u; ++k) {
        p[0][k] = body[k];
        p[3][k] = pin[k];
        p[1][k] = body[k] + (pin[k] - body[k]) * ARC_T1;
        p[2][k] = pin[k] + (body[k] - pin[k]) * ARC_T1;
    }
    p[1][1] += a->rise[0];
    p[2][1] += a->rise[1];
}

/* ---- Guest side --------------------------------------------------------------- */

static uint32_t work_buffer(uint32_t slot) { return *recomp_memory_u32(SHOCK_SLOT_WORK + slot * SHOCK_SLOT_STRIDE); }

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

static uint32_t model_at(uint32_t model_table, uint32_t model_count, int32_t index)
{
    return index >= 0 && (uint32_t)index < model_count ? *recomp_memory_u32(model_table + (uint32_t)index * 4u) : 0u;
}

static void call_ecx(uint32_t address, uint32_t ecx)
{
    recomp_runtime.registers.ecx = ecx;
    kernel_call_guest(address, NULL, 0u);
}

static void draw_nocull(uint32_t model, float alpha)
{
    const uint32_t arg = f32_bits(alpha);
    recomp_runtime.registers.ecx = model;
    recomp_runtime.registers.edx = SHOCK_FADED_SORTED;
    kernel_call_guest(SHOCK_MODEL_DRAW_NOCULL, &arg, 1u);
}

/* As the stage's arc orbs (custom_stage_ribbons.c, DOA3 0x12f5a0): a camera-facing quad. */
static void draw_orb(uint32_t model, const float pos[3], const float eye[3], float noise, float scale, float alpha)
{
    if (model == 0u || scale <= 0.0f || alpha <= 0.0f) return;
    float at[3], size;
    custom_ribbons_orb_transform(pos, eye, noise, scale, at, &size);
    uint32_t tr[3], sc[3];
    memcpy(tr, at, sizeof tr);
    sc[0] = sc[1] = sc[2] = f32_bits(size);
    const uint32_t yaw = *recomp_memory_u32(SHOCK_CAMERA_YAW);
    const uint32_t pitch = (uint32_t)(-(int32_t)*recomp_memory_u32(SHOCK_CAMERA_PITCH));
    call_ecx(SHOCK_MATRIX_PUSH, 0u);
    call_ecx(SHOCK_MATRIX_LOAD, SHOCK_CAMERA_MATRIX);
    kernel_call_guest(SHOCK_MATRIX_TRANSLATE, tr, 3u);
    kernel_call_guest(SHOCK_MATRIX_ROTATE_Y, &yaw, 1u);
    kernel_call_guest(SHOCK_MATRIX_ROTATE_X, &pitch, 1u);
    kernel_call_guest(SHOCK_MATRIX_SCALE, sc, 3u);
    draw_nocull(model, alpha);
    call_ecx(SHOCK_MATRIX_POP, 1u);
}

static void draw_segment(uint32_t model, const float p0[3], const float p1[3], const float eye[3], float width, float alpha)
{
    if (model == 0u || width <= 0.0f || alpha <= 0.0f) return;
    float mid[3], basis[9], m[12], rows[12];
    custom_ribbons_segment_basis(p0, p1, eye, width, mid, basis);
    uint32_t tr[3];
    memcpy(tr, mid, sizeof tr);
    call_ecx(SHOCK_MATRIX_PUSH, 0u);
    call_ecx(SHOCK_MATRIX_LOAD, SHOCK_CAMERA_MATRIX);
    kernel_call_guest(SHOCK_MATRIX_TRANSLATE, tr, 3u);
    memcpy(m, recomp_memory(SHOCK_MATRIX_CURRENT, sizeof m), sizeof m);
    for (unsigned r = 0u; r < 3u; ++r)
        for (unsigned lane = 0u; lane < 4u; ++lane)
            rows[r * 4u + lane] = basis[r * 3u] * m[lane] + basis[r * 3u + 1u] * m[4u + lane] +
                basis[r * 3u + 2u] * m[8u + lane];
    memcpy(recomp_memory(SHOCK_MATRIX_CURRENT, sizeof rows), rows, sizeof rows);
    draw_nocull(model, alpha);
    call_ecx(SHOCK_MATRIX_POP, 1u);
}

static void draw_arc(const CustomElectrocution *e, const CustomArcs *arcs, const CustomShockArc *a, const float body[3],
    const float eye[3], uint32_t orb, uint32_t model_table, uint32_t model_count)
{
    const float alpha = life_alpha(a->life, a->max_life);
    const float *pin = arcs->gaps[a->gap < arcs->gap_count ? a->gap : 0u].pins[a->pin % 6u];
    float p[4][3], prev[3];
    custom_hazards_arc_points(a, body, pin, p);
    /* pancratium_fence_arcs_draw (DOA3 0x131a00): thick frames, then the Lagrange curve. */
    const uint32_t model = model_at(model_table, model_count, (int32_t)arcs->thick_models[a->anim_frame & 3u]);
    const unsigned segs = e->segments > 0u ? e->segments : 1u;
    uint32_t n = a->noise_idx;
    memcpy(prev, p[0], sizeof prev);
    draw_orb(orb, p[0], eye, noise_at(n), e->orb_scale, alpha);
    for (unsigned s = 1u; s <= segs; ++s) {
        float next[3];
        if (s == segs) {
            memcpy(next, p[3], sizeof next);
        } else {
            custom_ribbons_lagrange_point(p, ARC_T1, ARC_T2, (float)s / (float)segs, next);
            for (unsigned k = 0u; k < 3u; ++k) next[k] += noise_at(n + k) * e->jitter;
            n += 3u;
        }
        draw_segment(model, prev, next, eye, e->width, alpha);
        memcpy(prev, next, sizeof prev);
    }
    draw_orb(orb, p[3], eye, noise_at(n), e->orb_scale, alpha);
}

/* shortcut: a stderr line per wall-state change for diagnostic runs
   (RECOMP_STAGE_EFFECTS_TRACE=1); drop it once danger hits are confirmed in play. */
static void trace_wall_states(CustomShockState *st, const uint8_t wall_state[CUSTOM_SHOCK_FIGHTERS])
{
    static int on = -1;
    if (on < 0) on = getenv("RECOMP_STAGE_EFFECTS_TRACE") != NULL;
    for (unsigned f = 0u; f < CUSTOM_SHOCK_FIGHTERS; ++f) {
        if (on && wall_state[f] != st->last_wall_state[f]) {
            uint16_t move, damage;
            uint32_t type;
            float reach;
            memcpy(&move, recomp_memory(TRACE_MOVE_ID + f * SHOCK_FIGHTER_STRIDE, 2u), 2u);
            memcpy(&damage, recomp_memory(TRACE_DANGER_DAMAGE + f * 2u, 2u), 2u);
            memcpy(&type, recomp_memory(TRACE_WALL_TYPE + f * 4u, 4u), 4u);
            memcpy(&reach, recomp_memory(TRACE_WALL_REACH + f * 4u, 4u), 4u);
            fprintf(stderr,
                "recomp stage shock: fighter %u wall state %u -> %u motion %u move %#x hit kind %u aimed %u"
                " angle %u reach %.2f wall type %#x danger %u danger damage %u\n",
                f, st->last_wall_state[f], wall_state[f], *recomp_memory(TRACE_MOTION_CLASS + f * SHOCK_FIGHTER_STRIDE, 1u),
                move, *recomp_memory(TRACE_HIT_KIND + f, 1u), *recomp_memory(TRACE_WALL_AIMED + f, 1u),
                *recomp_memory(TRACE_WALL_ANGLE + f, 1u), reach, type, *recomp_memory(TRACE_DANGER + f, 1u), damage);
        }
        st->last_wall_state[f] = wall_state[f];
    }
}

void custom_stage_hazards_reset(const CustomElectrocution *e, uint8_t stage_id, uint32_t slot)
{
    if (!e->enabled) return;
    CustomShockState st;
    custom_hazards_state_init(&st, stage_id);
    memcpy(recomp_memory(work_buffer(slot) + CUSTOM_SHOCK_WORK_OFFSET, sizeof st), &st, sizeof st);
}

uint32_t custom_stage_hazards_update_and_draw(const CustomElectrocution *e, const CustomArcs *arcs, uint8_t stage_id,
    uint32_t slot, uint32_t model_table, uint32_t model_count, bool suspended)
{
    if (!e->enabled || !arcs->enabled || arcs->gap_count == 0u) return 0u;
    const uint32_t address = work_buffer(slot) + CUSTOM_SHOCK_WORK_OFFSET;
    CustomShockState st;
    memcpy(&st, recomp_memory(address, sizeof st), sizeof st);
    if (st.magic != SHOCK_STATE_MAGIC || st.stage_id != stage_id) custom_hazards_state_init(&st, stage_id);

    float bones[CUSTOM_SHOCK_FIGHTERS][CUSTOM_SHOCK_BONE_MAX][3];
    uint8_t wall_state[CUSTOM_SHOCK_FIGHTERS];
    for (unsigned f = 0u; f < CUSTOM_SHOCK_FIGHTERS; ++f) {
        wall_state[f] = *recomp_memory(SHOCK_WALL_STATE + f * SHOCK_FIGHTER_STRIDE, 1u);
        for (unsigned b = 0u; b < CUSTOM_SHOCK_BONE_MAX; ++b)
            memcpy(bones[f][b], recomp_memory(SHOCK_BONES + f * SHOCK_BONES_STRIDE + b * 16u, 12u), 12u);
    }
    trace_wall_states(&st, wall_state);
    const uint32_t shocked = suspended ? 0u : custom_hazards_step(e, arcs, &st, wall_state, bones);

    const float eye[3] = {guest_f32(SHOCK_CAMERA_EYE_X), guest_f32(SHOCK_CAMERA_EYE_Y), guest_f32(SHOCK_CAMERA_EYE_Z)};
    const uint32_t orb = model_at(model_table, model_count, arcs->orb_model);
    const uint32_t add[2] = {SHOCK_BLEND_SRCALPHA, SHOCK_BLEND_ONE};
    const uint32_t blend[2] = {SHOCK_BLEND_SRCALPHA, SHOCK_BLEND_INVSRCALPHA};
    bool drawing = false;
    for (unsigned f = 0u; f < CUSTOM_SHOCK_FIGHTERS; ++f) {
        const CustomShockFighter *fighter = &st.fighters[f];
        for (unsigned k = 0u; k < CUSTOM_SHOCK_ARC_MAX; ++k) {
            const CustomShockArc *a = &fighter->arcs[k];
            if (a->life <= 0) continue;
            if (!drawing) kernel_call_guest(SHOCK_SET_BLEND_MODE, add, 2u);
            drawing = true;
            draw_arc(e, arcs, a, bones[f][a->bone % CUSTOM_SHOCK_BONE_MAX], eye, orb, model_table, model_count);
        }
        if (fighter->glow_life > 0 && e->glow_scale > 0.0f) {
            if (!drawing) kernel_call_guest(SHOCK_SET_BLEND_MODE, add, 2u);
            drawing = true;
            /* pancratium_electrocution_orb_update (DOA3 0x12cce0): a flicker each update. */
            draw_orb(orb, bones[f][e->glow_bone % CUSTOM_SHOCK_BONE_MAX], eye, noise_at(fighter->glow_noise),
                e->glow_scale, life_alpha(fighter->glow_life, fighter->glow_max));
        }
    }
    if (drawing) kernel_call_guest(SHOCK_SET_BLEND_MODE, blend, 2u);
    memcpy(recomp_memory(address, sizeof st), &st, sizeof st);
    return shocked;
}
