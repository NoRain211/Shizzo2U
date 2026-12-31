/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "custom_stage_splash.h"
#include "custom_stage_props.h"
#include "kernel_abi.h"

#include <math.h>
#include <string.h>

bool recomp_live_skip_hidden_draw(void);

enum {
    SPLASH_SLOT_WORK = 0x0087d094u,
    SPLASH_SLOT_STRIDE = 20u,
    SPLASH_MAGIC = 0x48534c50u, /* "PLSH" */
    SPLASH_BONES = 0x008783f0u, /* 32 a side: where it is and where it was, a vec4 each, one higher than the stage */
    SPLASH_BONE_STRIDE = 32u,
    SPLASH_SIDE_STATE = 0x0087ae30u,
    SPLASH_SIDE_STRIDE = 0x94u,
    SPLASH_SIDE_ACTIVE = 0x20u,
    SPLASH_SIDE_FLIGHT = 0x4au, /* 2 rising, 3 falling */
    SPLASH_EYE_X = 0x0087ad6cu, SPLASH_EYE_Y = 0x0087ae20u, SPLASH_EYE_Z = 0x008783e8u,
    SPLASH_TARGET_X = 0x0087d214u, SPLASH_TARGET_Y = 0x00877c24u, SPLASH_TARGET_Z = 0x00877ef4u,
    DRIPS = 5,
};

_Static_assert(CUSTOM_DUST_WORK_OFFSET + sizeof(CustomParticleState) <= CUSTOM_SPLASH_WORK_OFFSET, "the dust overlaps the splashes");
_Static_assert(CUSTOM_SPLASH_WORK_OFFSET + sizeof(CustomSplashState) <= 0xe000u, "the splashes overlap the shock");

/* DOA4's emitters (0x8354f640 and on, built by its static constructors). A pair is a middle and how far it goes either
   way; a drop draws one number for each pair. y and z are across and along the bone's movement. */
typedef struct Emitter {
    float rise[2], along[2], drag, fall, push;        /* metres an update; the last two are added to the first in each */
    float width, height, size_range, grow_x[2], grow_y[2];
    float spin[2], alpha[2], fade;                    /* degrees an update; alpha times fade after hold updates */
    uint8_t hold, life, model;
    float radius;
} Emitter;

enum { FOAM, MIST, STREAKS, MIST_OUT, DROPLETS };
static const Emitter EMITTERS[] = {
    [FOAM] = {{0.0007f, -0.0006f}, {0.0031f, 0.001f}, 1.0f, -0.0005f, 0.0f, 0.07f, 0.07f, 0.02f, {0.0085f, 0.001f},
        {0.0088f, 0.001f}, {0.0f, 0.3f}, {0.5f, 0.0f}, 0.9562f, 9u, 80u, 0u, 0.05f},
    [MIST] = {{0.006f, 0.0f}, {0.0093f, 0.0025f}, 0.95f, 0.0f, 0.0f, 0.135f, 0.135f, 0.0f, {0.013f, 0.0f},
        {0.01f, 0.0f}, {0.58f, 0.2f}, {1.0f, 0.0f}, 0.9985f, 9u, 60u, 1u, 0.15f},
    [STREAKS] = {{0.0027f, 0.0f}, {0.0f, 0.0f}, 0.99f, -0.0002f, 0.0f, 0.024f, 0.05f, 0.0f, {0.0f, 0.0f},
        {0.025f, 0.0033f}, {0.0f, 0.0f}, {0.74f, 0.0f}, 0.9f, 18u, 40u, 2u, 0.01f},
    [MIST_OUT] = {{0.006f, 0.0f}, {0.0105f, 0.0061f}, 0.98f, 0.0f, 0.0f, 0.135f, 0.135f, 0.0f, {0.013f, 0.0f},
        {0.01f, 0.0f}, {0.58f, 0.2f}, {1.0f, 0.0f}, 0.975f, 9u, 60u, 1u, 0.15f},
    [DROPLETS] = {{0.0075f, 0.0035f}, {0.0105f, -0.0015f}, 1.0f, -0.0004f, 0.0002f, 0.02f, 0.02f, 0.0f, {0.0f, 0.0f},
        {0.0f, 0.0f}, {0.0f, -0.68f}, {0.48f, 0.3f}, 0.962f, 40u, 80u, 3u, 0.09f},
};
static const float GRAVITY = 0.00127f; /* 0x82ba64bc */

/* How many of each a splash has. DOA4's lists (0x82ba64c0) end in zeros that it reads as the first emitter, so there is
   far more foam than of the others. */
static const struct { uint8_t emitter, count, times; } DROPS[][4] = {
    [CUSTOM_SPLASH_STEP] = {{FOAM, 2u, 8u}, {MIST, 1u, 1u}, {STREAKS, 3u, 1u}, {DROPLETS, 5u, 1u}},
    [CUSTOM_SPLASH_DRIP] = {{FOAM, 2u, 9u}, {MIST_OUT, 2u, 1u}, {DROPLETS, 5u, 1u}, {0u, 0u, 0u}},
    [CUSTOM_SPLASH_BODY] = {{FOAM, 4u, 8u}, {MIST, 2u, 1u}, {STREAKS, 6u, 1u}, {DROPLETS, 10u, 1u}},
};

static uint32_t next_random(uint32_t *seed)
{
    if (*seed == 0u) *seed = 0x2545f491u;
    *seed ^= *seed << 13;
    *seed ^= *seed >> 17;
    *seed ^= *seed << 5;
    return *seed;
}

static float unit(uint32_t *seed) { return (float)(next_random(seed) >> 8) * (1.0f / 16777216.0f); }
static float either(uint32_t *seed) { return 2.0f * unit(seed) - 1.0f; }

static unsigned group_count(const CustomSplash *s, unsigned g)
{
    return (unsigned)((float)DROPS[s->kind][g].count * s->strength) * DROPS[s->kind][g].times;
}

unsigned custom_splash_drop_count(const CustomSplash *s)
{
    unsigned n = 0u;
    for (unsigned g = 0u; g < 4u; ++g) n += group_count(s, g);
    return n;
}

bool custom_splash_drop(const CustomSplash *s, unsigned i, CustomSplashDrop *out)
{
    unsigned g = 0u;
    for (unsigned n; g < 4u && i >= (n = group_count(s, g)); ++g) i -= n;
    if (g == 4u) return false;
    const Emitter *e = &EMITTERS[DROPS[s->kind][g].emitter];
    if (s->age >= e->life) return false;
    uint32_t seed = s->seed ^ (g << 8 | i) * 0x9e3779b9u;
    (void)next_random(&seed);
    const bool body = s->kind == CUSTOM_SPLASH_BODY;

    /* Somewhere around the bone, on a circle for a body and on a sphere for the others, and off from there. */
    const float turn = unit(&seed) * 6.2831853f;
    float off[3] = {sinf(turn), body ? 0.0f : sinf(unit(&seed) * 6.2831853f), cosf(turn)};
    const float length = sqrtf(off[0] * off[0] + off[1] * off[1] + off[2] * off[2]);
    const float speed = sqrtf(s->way[0] * s->way[0] + s->way[1] * s->way[1] + s->way[2] * s->way[2]);
    const float out_by = unit(&seed), on_by = body ? 0.0f : unit(&seed) * 5.0f;
    const float radius = e->radius * (body ? 2.0f : 1.0f) * (s->kind == CUSTOM_SPLASH_DRIP ? s->strength : 1.0f);
    float way[3], at[3];
    for (unsigned k = 0u; k < 3u; ++k) {
        off[k] /= length;
        way[k] = s->way[k] + off[k] * speed * out_by;
        at[k] = s->at[k] + off[k] * radius + s->way[k] * on_by;
    }

    /* "Along" is where it goes, "up" across that (0x826ff060). A drop that only rises keeps the stage's axes. */
    const float level = sqrtf(way[0] * way[0] + way[2] * way[2]);
    float ahead[3] = {0.0f, 0.0f, -1.0f}, up[3] = {0.0f, 1.0f, 0.0f};
    if (level > 0.0f && way[2] != 0.0f) {
        const float whole = sqrtf(level * level + way[1] * way[1]);
        for (unsigned k = 0u; k < 3u; ++k) ahead[k] = way[k] / whole;
        up[0] = -ahead[0] * way[1] / level;
        up[1] = level / whole;
        up[2] = -ahead[2] * way[1] / level;
    }
    const float pull = either(&seed), fall = e->fall * s->strength, push = e->push * s->strength;
    const float rise = (e->rise[0] + pull * e->rise[1]) * s->strength, along = (e->along[0] + pull * e->along[1]) * s->strength;
    for (unsigned k = 0u; k < 3u; ++k) way[k] += up[k] * rise + ahead[k] * along;
    const float larger = either(&seed) * e->size_range, faster = either(&seed);
    const float t = (float)s->age;
    out->size[0] = (e->width + larger + (e->grow_x[0] + faster * e->grow_x[1]) * t) * s->strength;
    out->size[1] = (e->height + larger + (e->grow_y[0] + faster * e->grow_y[1]) * t) * s->strength;
    out->roll = 0.0f; /* shortcut: DOA4 leans the streaks along the bone's movement, if they ever look too stiff */
    if (e->spin[0] != 0.0f || e->spin[1] != 0.0f)
        out->roll = unit(&seed) * 6.2831853f + (e->spin[0] + either(&seed) * e->spin[1]) * s->strength * 0.017453293f * t;
    out->alpha = (e->alpha[0] + either(&seed) * e->alpha[1]) * s->strength;
    if (s->age > e->hold) out->alpha *= powf(e->fade, (float)(s->age - e->hold));
    out->model = e->model;
    if (out->alpha < 0.025f) return false;
    for (unsigned n = 0u; n < s->age; ++n)
        for (unsigned k = 0u; k < 3u; ++k) {
            at[k] += way[k];
            way[k] = way[k] * e->drag + up[k] * fall + ahead[k] * push - (k == 1u ? GRAVITY : 0.0f);
        }
    memcpy(out->at, at, sizeof out->at);
    return true;
}

/* The surface runs down to the shore (0x826fd9e0). shortcut: without the waves, which lift it by 5 cm at most there. */
static float surface(const CustomParticles *p, float z)
{
    return p->water_y - 0.25f * fminf(fmaxf((z + 38.5f) * 0.5f, 0.0f), 1.0f);
}

static void add_splash(CustomSplashState *st, CustomSplashKind kind, const float at[3], const float way[3], float strength)
{
    CustomSplash *s = &st->splashes[st->next++ % CUSTOM_SPLASH_MAX];
    *s = (CustomSplash){.strength = strength, .seed = next_random(&st->seed), .kind = (uint8_t)kind};
    memcpy(s->at, at, sizeof s->at);
    memcpy(s->way, way, sizeof s->way);
}

/* A bone's movement, no faster than DOA4 lets its drops start. */
static void slowed(const float moved[3], float most, float out[3])
{
    const float speed = sqrtf(moved[0] * moved[0] + moved[1] * moved[1] + moved[2] * moved[2]);
    for (unsigned k = 0u; k < 3u; ++k) out[k] = speed > most ? moved[k] * most / speed : moved[k];
}

static void update_side(const CustomParticles *p, CustomSplashState *st, unsigned side, uint32_t frames)
{
    static const uint8_t FEET[2] = {3u, 9u}, LEGS[4] = {3u, 9u, 5u, 11u}, BODY[4] = {2u, 0u, 8u, 14u}; /* 0x82ba6494 */
    const uint32_t state = SPLASH_SIDE_STATE + side * SPLASH_SIDE_STRIDE;
    const uint16_t was = st->under[side];
    uint16_t under = 0u;
    float at[CUSTOM_SPLASH_BONES][3], moved[CUSTOM_SPLASH_BONES][3];
    for (unsigned b = 0u; b < CUSTOM_SPLASH_BONES; ++b) {
        float now[8];
        memcpy(now, recomp_memory(SPLASH_BONES + (side * 32u + b) * SPLASH_BONE_STRIDE, sizeof now), sizeof now);
        for (unsigned k = 0u; k < 3u; ++k) {
            at[b][k] = now[k] - (k == 1u ? 1.0f : 0.0f);
            moved[b][k] = now[k] - now[4u + k];
        }
        if (at[b][1] < surface(p, at[b][2]) && custom_particles_ground(p, at[b][0], at[b][2], frames) == CUSTOM_GROUND_WATER)
            under |= (uint16_t)(1u << b);
    }
    st->under[side] = under;
    if (!st->valid || *recomp_memory(state + SPLASH_SIDE_ACTIVE, 1u) == 0u) return;
    const uint16_t in = under & (uint16_t)~was, out = was & (uint16_t)~under;
    float way[3];
    for (unsigned i = 0u; i < 2u; ++i) {
        const unsigned b = FEET[i];
        slowed(moved[b], 0.005f, way);
        if (st->drip[side][i] != 0u) {
            if (--st->drip[side][i] != 0u) add_splash(st, CUSTOM_SPLASH_DRIP, at[b], way, 0.2f * (float)st->drip[side][i]);
        } else if (out >> b & 1u) {
            add_splash(st, CUSTOM_SPLASH_STEP, (const float[3]){at[b][0], surface(p, at[b][2]), at[b][2]}, way, 1.0f);
            st->drip[side][i] = DRIPS;
        }
    }
    for (unsigned i = 0u; i < 4u; ++i) {
        const unsigned b = LEGS[i];
        if (!(in >> b & 1u)) continue;
        slowed(moved[b], 0.0025f, way);
        way[1] = -way[1];
        add_splash(st, CUSTOM_SPLASH_STEP, (const float[3]){at[b][0], surface(p, at[b][2]), at[b][2]}, way, 1.0f);
    }
    const uint8_t flight = *recomp_memory(state + SPLASH_SIDE_FLIGHT, 1u);
    for (unsigned i = 0u; i < 4u && (flight == 2u || flight == 3u); ++i) {
        const unsigned b = BODY[i];
        if (in >> b & 1u)
            add_splash(st, CUSTOM_SPLASH_BODY, (const float[3]){at[b][0], surface(p, at[b][2]), at[b][2]},
                (const float[3]){0.0f, 0.0075f, 0.0f}, 1.0f);
    }
}

static float guest_float(uint32_t address)
{
    float value;
    memcpy(&value, recomp_memory(address, 4u), 4u);
    return value;
}

static void draw_splashes(const CustomParticles *p, const CustomSplashState *st, uint32_t model_table, uint32_t model_count)
{
    const float eye[3] = {guest_float(SPLASH_EYE_X), guest_float(SPLASH_EYE_Y), guest_float(SPLASH_EYE_Z)};
    float back[3] = {eye[0] - guest_float(SPLASH_TARGET_X), eye[1] - guest_float(SPLASH_TARGET_Y), eye[2] - guest_float(SPLASH_TARGET_Z)};
    const float level = sqrtf(back[0] * back[0] + back[2] * back[2]), whole = sqrtf(level * level + back[1] * back[1]);
    if (level <= 0.0f) return;
    const float right[3] = {back[2] / level, 0.0f, -back[0] / level};
    for (unsigned k = 0u; k < 3u; ++k) back[k] /= whole;
    const float up[3] = {-back[1] * back[0] * whole / level, level / whole, -back[1] * back[2] * whole / level};
    for (unsigned n = 0u; n < CUSTOM_SPLASH_MAX; ++n) {
        const CustomSplash *s = &st->splashes[n];
        if (s->kind == CUSTOM_SPLASH_NONE || !custom_stage_in_view((const float[3]){s->at[0], s->at[1] + 1.0f, s->at[2]}, 1.5f)) continue;
        for (unsigned i = custom_splash_drop_count(s); i-- != 0u;) {
            CustomSplashDrop d;
            if (!custom_splash_drop(s, i, &d) || d.model >= p->splash_count || d.at[1] + d.size[1] < surface(p, d.at[2])) continue;
            const float c = cosf(d.roll), r = sinf(d.roll);
            float rows[9];
            for (unsigned k = 0u; k < 3u; ++k) {
                rows[k] = (right[k] * c + up[k] * r) * d.size[0];
                rows[3u + k] = (up[k] * c - right[k] * r) * d.size[1];
                rows[6u + k] = back[k];
            }
            d.at[1] += 1.0f;
            custom_stage_draw_model_at(model_table, model_count, (uint32_t)p->splash_models[d.model], d.at, rows, fminf(d.alpha, 1.0f));
        }
    }
}

static uint32_t state_address(uint32_t slot)
{
    return *recomp_memory_u32(SPLASH_SLOT_WORK + slot * SPLASH_SLOT_STRIDE) + CUSTOM_SPLASH_WORK_OFFSET;
}

void custom_stage_splash_reset(const CustomParticles *p, uint8_t stage_id, uint32_t slot)
{
    if (p->splash_count == 0u) return;
    CustomSplashState st = {.magic = SPLASH_MAGIC, .stage_id = stage_id};
    memcpy(recomp_memory(state_address(slot), sizeof st), &st, sizeof st);
}

void custom_stage_splash_update_and_draw(const CustomParticles *p, uint8_t stage_id, uint32_t slot, uint32_t model_table,
    uint32_t model_count, uint32_t frames, bool suspended)
{
    if (p->splash_count == 0u) return;
    CustomSplashState st;
    memcpy(&st, recomp_memory(state_address(slot), sizeof st), sizeof st);
    if (st.magic != SPLASH_MAGIC || st.stage_id != stage_id) st = (CustomSplashState){.magic = SPLASH_MAGIC, .stage_id = stage_id};
    if (!suspended) {
        for (unsigned i = 0u; i < CUSTOM_SPLASH_MAX; ++i)
            if (st.splashes[i].kind != CUSTOM_SPLASH_NONE && ++st.splashes[i].age >= CUSTOM_SPLASH_LIFE)
                st.splashes[i].kind = CUSTOM_SPLASH_NONE;
        for (unsigned side = 0u; side < 2u; ++side) update_side(p, &st, side, frames);
        st.valid = 1u;
        memcpy(recomp_memory(state_address(slot), sizeof st), &st, sizeof st);
    }
    if (!recomp_live_skip_hidden_draw()) draw_splashes(p, &st, model_table, model_count);
}
