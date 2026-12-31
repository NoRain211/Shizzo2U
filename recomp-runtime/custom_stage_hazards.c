/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "custom_stage_hazards.h"
#include "custom_stage_sounds.h"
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

static void draw_with_basis(uint32_t model, const float pos[3], const float basis[9], float alpha)
{
    float m[12], rows[12];
    uint32_t tr[3];
    memcpy(tr, pos, sizeof tr);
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

static void draw_segment(uint32_t model, const float p0[3], const float p1[3], const float eye[3], float width, float alpha)
{
    if (model == 0u || width <= 0.0f || alpha <= 0.0f) return;
    float mid[3], basis[9];
    custom_ribbons_segment_basis(p0, p1, eye, width, mid, basis);
    draw_with_basis(model, mid, basis, alpha);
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
static void trace_wall_states(uint8_t last[CUSTOM_SHOCK_FIGHTERS], const uint8_t wall_state[CUSTOM_SHOCK_FIGHTERS])
{
    static int on = -1;
    if (on < 0) on = getenv("RECOMP_STAGE_EFFECTS_TRACE") != NULL;
    for (unsigned f = 0u; f < CUSTOM_SHOCK_FIGHTERS; ++f) {
        if (on && wall_state[f] != last[f]) {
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
                f, last[f], wall_state[f], *recomp_memory(TRACE_MOTION_CLASS + f * SHOCK_FIGHTER_STRIDE, 1u),
                move, *recomp_memory(TRACE_HIT_KIND + f, 1u), *recomp_memory(TRACE_WALL_AIMED + f, 1u),
                *recomp_memory(TRACE_WALL_ANGLE + f, 1u), reach, type, *recomp_memory(TRACE_DANGER + f, 1u), damage);
        }
        last[f] = wall_state[f];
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
    trace_wall_states(st.last_wall_state, wall_state);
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

/* ---- The wall burst ------------------------------------------------------------ */

enum {
    BURST_STATE_MAGIC = 0x54535242u, /* "BRST" */
    /* DOA4 0x82ecc788: how many updates each disc lasts, and how it grows. */
    BURST_FLASH_LIFE = 20,
    BURST_ARC_LIFE = 40,
    BURST_SHARD_LIFE_MIN = 40,
    BURST_SHARD_LIFE_SPAN = 50,
    BURST_PROJECTORS_OFF = 10,  /* 0x8217285c */
    BURST_PROJECTORS_BACK = 25, /* 0x8216d8a4 */
};
_Static_assert(CUSTOM_BURST_WORK_OFFSET + sizeof(CustomBurstState) <= 0x14000u, "the burst overlaps the lighting");
static const float BURST_FLOOR = 1.02f; /* placements are drawn 1.0 higher */
static const float BURST_FLOOR_DISC = 1.03f; /* DOA4 0x82179214 */

/* shortcut: DOA4's glass (pool of 2048) was not read; the speeds are chosen to look like its frames. */
bool custom_burst_shard(uint32_t seed, unsigned i, int32_t age, const float pos[3], const float out[2], float at[3],
    float basis[9], float *alpha)
{
    const uint32_t n = seed + i * 16u;
    const int32_t life = BURST_SHARD_LIFE_MIN + (int32_t)((noise_at(n) + 1.0f) * 0.5f * BURST_SHARD_LIFE_SPAN);
    if (age < 0 || age >= life) return false;
    const float t = (float)age;
    const float around = (noise_at(n + 10u) + 1.0f) * 3.14159265f; /* from the floor each flies its own way */
    const float way[2] = {out[0] == 0.0f && out[1] == 0.0f ? cosf(around) : out[0],
        out[0] == 0.0f && out[1] == 0.0f ? sinf(around) : out[1]};
    const float slowed = (1.0f - powf(0.94f, t)) / 0.06f;
    const float side = noise_at(n + 1u) * 0.5f + noise_at(n + 2u) * 0.075f * slowed;
    const float in = (0.01f + 0.07f * (noise_at(n + 3u) + 1.0f)) * slowed;
    at[0] = pos[0] - way[0] * in - way[1] * side;
    at[1] = pos[1] + noise_at(n + 4u) * 0.8f + (noise_at(n + 5u) + 0.3f) * 0.04f * slowed - 0.0006f * t * t;
    at[2] = pos[2] - way[1] * in + way[0] * side;
    float turn = t;
    if (at[1] < BURST_FLOOR) {
        at[1] = BURST_FLOOR;
        turn = 0.0f; /* it lies still */
    }
    const float a = noise_at(n + 6u) * 3.14159265f + noise_at(n + 7u) * 0.3f * turn;
    const float c = noise_at(n + 8u) * 3.14159265f + noise_at(n + 9u) * 0.3f * turn;
    const float sa = sinf(a), ca = cosf(a), sc = sinf(c), cc = cosf(c);
    const float turned[9] = {ca, sa * sc, -sa * cc, 0.0f, cc, sc, sa, -ca * sc, ca * cc};
    for (unsigned k = 0u; k < 9u; ++k) basis[k] = turned[k] * 0.5f;
    const float left = (float)(life - age) / 12.0f;
    *alpha = left < 1.0f ? left : 1.0f;
    return true;
}

static void burst_state_init(CustomBurstState *st, uint8_t stage_id)
{
    memset(st, 0, sizeof *st);
    st->magic = BURST_STATE_MAGIC;
    st->stage_id = stage_id;
    for (unsigned k = 0u; k < 2u * CUSTOM_SHOCK_FIGHTERS; ++k) st->bursts[k].age = -1;
    st->quiet = BURST_PROJECTORS_BACK;
}

void custom_stage_burst_reset(const CustomWallBurst *b, uint8_t stage_id, uint32_t slot)
{
    if (!b->enabled) return;
    CustomBurstState st;
    burst_state_init(&st, stage_id);
    memcpy(recomp_memory(work_buffer(slot) + CUSTOM_BURST_WORK_OFFSET, sizeof st), &st, sizeof st);
}

static bool burst_state_load(const CustomWallBurst *b, uint8_t stage_id, uint32_t slot, CustomBurstState *st)
{
    if (!b->enabled || work_buffer(slot) == 0u) return false;
    memcpy(st, recomp_memory(work_buffer(slot) + CUSTOM_BURST_WORK_OFFSET, sizeof *st), sizeof *st);
    if (st->magic != BURST_STATE_MAGIC || st->stage_id != stage_id) burst_state_init(st, stage_id);
    return true;
}

static void burst_state_store(uint32_t slot, const CustomBurstState *st)
{
    memcpy(recomp_memory(work_buffer(slot) + CUSTOM_BURST_WORK_OFFSET, sizeof *st), st, sizeof *st);
}

void custom_stage_burst_hit(const CustomWallBurst *b, uint8_t stage_id, uint32_t slot, unsigned fighter, uint8_t hit)
{
    CustomBurstState st;
    if (fighter >= CUSTOM_SHOCK_FIGHTERS || !burst_state_load(b, stage_id, slot, &st)) return;
    st.hits[fighter] |= hit;
    burst_state_store(slot, &st);
}

int32_t custom_stage_burst_floor_age(const CustomWallBurst *b, uint8_t stage_id, uint32_t slot)
{
    CustomBurstState st;
    int32_t latest = -1;
    if (!burst_state_load(b, stage_id, slot, &st)) return latest;
    for (unsigned f = 0u; f < CUSTOM_SHOCK_FIGHTERS; ++f) {
        const int32_t age = st.bursts[CUSTOM_SHOCK_FIGHTERS + f].age;
        if (age >= 0 && (latest < 0 || age < latest)) latest = age;
    }
    return latest;
}

float custom_stage_burst_projector_alpha(const CustomWallBurst *b, uint8_t stage_id, uint32_t slot)
{
    CustomBurstState st;
    if (!burst_state_load(b, stage_id, slot, &st) || st.quiet >= BURST_PROJECTORS_BACK) return 1.0f;
    if (st.quiet < BURST_PROJECTORS_OFF) return 0.0f;
    return (float)(st.quiet - BURST_PROJECTORS_OFF) / (float)(BURST_PROJECTORS_BACK - BURST_PROJECTORS_OFF);
}

/* A disc on the wall, its face to the stage's middle, or flat on the floor. */
static void draw_disc(uint32_t model, const float pos[3], const float out[2], float scale, float alpha)
{
    if (model == 0u) return;
    const float wall[9] = {out[1] * scale, 0.0f, -out[0] * scale, 0.0f, scale, 0.0f, out[0] * scale, 0.0f, out[1] * scale};
    const float floor[9] = {scale, 0.0f, 0.0f, 0.0f, 0.0f, -scale, 0.0f, scale, 0.0f};
    draw_with_basis(model, pos, out[0] == 0.0f && out[1] == 0.0f ? floor : wall, alpha);
}

void custom_stage_burst_update_and_draw(const CustomWallBurst *b, uint8_t stage_id, uint32_t slot, uint32_t model_table,
    uint32_t model_count, bool suspended)
{
    CustomBurstState st;
    if (!burst_state_load(b, stage_id, slot, &st)) return;

    uint8_t wall_state[CUSTOM_SHOCK_FIGHTERS];
    for (unsigned f = 0u; f < CUSTOM_SHOCK_FIGHTERS; ++f)
        wall_state[f] = *recomp_memory(SHOCK_WALL_STATE + f * SHOCK_FIGHTER_STRIDE, 1u);
    if (!suspended && st.quiet < BURST_PROJECTORS_BACK) ++st.quiet;
    for (unsigned k = 0u; k < 2u * CUSTOM_SHOCK_FIGHTERS && !suspended; ++k) {
        const unsigned f = k % CUSTOM_SHOCK_FIGHTERS;
        const bool floor = k >= CUSTOM_SHOCK_FIGHTERS;
        CustomBurst *const burst = &st.bursts[k];
        if (burst->age >= 0 && ++burst->age >= BURST_SHARD_LIFE_MIN + BURST_SHARD_LIFE_SPAN) burst->age = -1;
        const bool walled = wall_state[f] == CUSTOM_SHOCK_DANGER_STATE && st.last_wall_state[f] != CUSTOM_SHOCK_DANGER_STATE;
        if ((st.hits[f] & (floor ? CUSTOM_BURST_FLOOR : CUSTOM_BURST_WALL)) == 0u && (floor || !walled)) continue;
        float *const pos = burst->pos, *const out = burst->out;
        memcpy(pos, recomp_memory(SHOCK_BONES + f * SHOCK_BONES_STRIDE, 12u), 12u);
        out[0] = out[1] = 0.0f;
        if (floor) {
            pos[1] = BURST_FLOOR_DISC;
        } else {
            const float length = sqrtf(pos[0] * pos[0] + pos[2] * pos[2]);
            out[0] = length > 0.01f ? pos[0] / length : 0.0f;
            out[1] = length > 0.01f ? pos[2] / length : 1.0f;
            pos[0] += out[0] * 0.4f;
            pos[2] += out[1] * 0.4f;
        }
        uint32_t bits[2];
        memcpy(bits, pos, sizeof bits);
        burst->seed = (bits[0] ^ bits[1] * 31u) + burst->seed + 0x9e3779b9u;
        burst->age = 0;
        st.quiet = 0;
        custom_stage_sounds_play_named(floor ? "floor_burst" : "wall_burst", pos);
    }
    if (!suspended) {
        memset(st.hits, 0, sizeof st.hits);
        trace_wall_states(st.last_wall_state, wall_state);
    }

    const uint32_t add[2] = {SHOCK_BLEND_SRCALPHA, SHOCK_BLEND_ONE};
    const uint32_t blend[2] = {SHOCK_BLEND_SRCALPHA, SHOCK_BLEND_INVSRCALPHA};
    for (unsigned k = 0u; k < 2u * CUSTOM_SHOCK_FIGHTERS; ++k) {
        const int32_t age = st.bursts[k].age;
        const uint32_t seed = st.bursts[k].seed;
        const float *const pos = st.bursts[k].pos, *const out = st.bursts[k].out;
        if (age < 0) continue;
        kernel_call_guest(SHOCK_SET_BLEND_MODE, add, 2u);
        if (age < BURST_ARC_LIFE && b->arc_count != 0u) {
            const unsigned pick = (unsigned)((noise_at(seed + 0x10000u + (uint32_t)age / 2u) + 1.0f) * 0.5f * (float)b->arc_count);
            draw_disc(model_at(model_table, model_count, (int32_t)b->arc_models[pick % b->arc_count]), pos, out,
                1.8f + 0.02f * (float)age, 0.5f);
        }
        if (age < BURST_FLASH_LIFE)
            draw_disc(model_at(model_table, model_count, (int32_t)b->flash_model), pos, out, 0.6f + 0.12f * (float)age, 1.0f);
        for (unsigned i = 0u; i < b->shards && b->shard_model_count != 0u; ++i) {
            float at[3], basis[9], alpha;
            const uint32_t model = model_at(model_table, model_count, (int32_t)b->shard_models[i % b->shard_model_count]);
            if (model != 0u && custom_burst_shard(seed, i, age, pos, out, at, basis, &alpha))
                draw_with_basis(model, at, basis, alpha);
        }
        kernel_call_guest(SHOCK_SET_BLEND_MODE, blend, 2u);
    }
    burst_state_store(slot, &st);
}
