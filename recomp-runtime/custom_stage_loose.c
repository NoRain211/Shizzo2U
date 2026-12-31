/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "custom_stage_loose.h"
#include "custom_stage_effects.h"
#include "custom_stage_particles.h"
#include "custom_stage_props.h"
#include "custom_stage_sounds.h"
#include "kernel_abi.h"

#include <math.h>
#include <string.h>

enum {
    LOOSE_SLOT_WORK = 0x0087d094u,
    LOOSE_SLOT_STRIDE = 20u,
    LOOSE_STATE_MAGIC = 0x45534f4cu, /* "LOSE" */
    LOOSE_SIDE_STATE = 0x0087ae30u,
    LOOSE_SIDE_STRIDE = 0x94u,
    LOOSE_SIDE_POSITION = 0x04u,
    LOOSE_SIDE_ACTIVE = 0x20u,
    LOOSE_SIDE_LIFE = 0x24u,
    LOOSE_SIDE_CLASS = 0x37u,    /* 0: stands, walks */
    LOOSE_SIDE_AIRBORNE = 0x3au,
    LOOSE_JOINTS = 0x008793f0u,  /* 0x200 a side, 16 a joint, one higher than the stage */
    LOOSE_JOINT_STRIDE = 0x200u,
    HEAD = 1u,
    COCONUT_REACTION = 0x27cu,   /* shortcut: the guard's stagger, as for a car, in place of DOA4's 0x3e4 */
    LOOSE_BATTLE_PHASE = 0x00878394u,
    LOOSE_ROUND_INDEX = 0x0087ad68u,
    LOOSE_FALL_STATE = 0x0087d225u,
    LOOSE_AREA = 0x0087d570u,
    LOOSE_EYE_X = 0x0087ad6cu, LOOSE_EYE_Y = 0x0087ae20u, LOOSE_EYE_Z = 0x008783e8u,
    ROCK_UPDATES = 120,
    COCONUT_SHAKE = 100, /* updates from the blow to the fall */
    COCONUT_DAMAGE = 10,
};

static const float STRING_NEAR = 9.0f, STRING_FAR = 10.0f; /* strings fade out here, as in DOA4 */
static const float BALLOON_GONE_AT = 300.0f;               /* metres up: long out of sight */
static const float COCONUT_REACH = 2.5f, COCONUT_TOUCH = 0.25f, COCONUT_GRAVITY = 0.006f;

static uint32_t next_random(uint32_t *seed)
{
    if (*seed == 0u) *seed = 0x2545f491u;
    *seed ^= *seed << 13;
    *seed ^= *seed >> 17;
    *seed ^= *seed << 5;
    return *seed;
}

/* -1 to 1, the same for the same n. */
static float noise_at(uint32_t n)
{
    n = (n ^ n >> 16) * 0x45d9f3bu;
    n = (n ^ n >> 16) * 0x45d9f3bu;
    return (float)((n ^ n >> 16) & 0xffffu) * (2.0f / 65535.0f) - 1.0f;
}

void custom_balloon_flight(const CustomBalloonGroup *g, unsigned i, unsigned updates, float out[3])
{
    const float t = (float)updates, ramp = (float)g->drift_time, spread = 1.0f + 0.35f * noise_at(i + 1u);
    const float along = t <= ramp ? t * t : ramp * (2.0f * t - ramp);
    out[0] = g->drift[0] * along * spread;
    out[1] = g->lift * t * t * (1.0f + 0.12f * noise_at(i + 101u));
    out[2] = g->drift[1] * along * spread;
}

/* DOA4's tied balloons, run in an interpreter (0x826361e8), hang along the force that carries a free one off and wander
   around there by 0.05 of the string, over a second or so.
   shortcut: two waves in place of its random pushes, and still ropes at the beach stand; upgrade if they look alike. */
void custom_balloon_lean(const CustomBalloonGroup *g, unsigned i, float length, uint32_t frames, float out[3])
{
    const float force = sqrtf(g->drift[0] * g->drift[0] + g->lift * g->lift + g->drift[1] * g->drift[1]);
    const float t = (float)(frames % 0x100000u) * (0.0196f + 0.006f * noise_at(i + 201u)), phase = 3.1416f * noise_at(i + 301u);
    out[0] = (force > 0.0f ? g->drift[0] / force : 0.0f) + 0.05f * (sinf(t + phase) + sinf(1.7f * t + 2.0f * phase));
    out[2] = (force > 0.0f ? g->drift[1] / force : 0.0f) + 0.05f * (cosf(0.9f * t + phase) + sinf(1.5f * t - phase));
    out[1] = sqrtf(fmaxf(1.0f - out[0] * out[0] - out[2] * out[2], 0.0f));
    for (unsigned k = 0u; k < 3u; ++k) out[k] *= length;
}

CustomCoconutEvent custom_coconut_step(const CustomCoconutTree *tree, CustomCoconutState *c,
    const CustomCoconutFighter fighters[2], float floor, unsigned *side)
{
    if (c->phase == CUSTOM_COCONUT_SHAKEN) {
        if (--c->timer != 0u) return CUSTOM_COCONUT_NOTHING;
        c->phase = CUSTOM_COCONUT_FALLS;
        c->target = CUSTOM_COCONUT_NOBODY;
        memcpy(c->at, tree->top, sizeof c->at);
        memset(c->move, 0, sizeof c->move);
        float nearest = COCONUT_REACH;
        for (unsigned s = 0u; s < 2u; ++s) {
            const float dx = fighters[s].head[0] - tree->foot[0], dz = fighters[s].head[2] - tree->foot[2];
            const float away = sqrtf(dx * dx + dz * dz);
            if (!fighters[s].stands || away >= nearest) continue;
            nearest = away;
            c->target = (uint8_t)s;
            c->move[0] = (fighters[s].head[0] - c->at[0]) / 40.0f;
            c->move[2] = (fighters[s].head[2] - c->at[2]) / 40.0f;
        }
        return CUSTOM_COCONUT_NOTHING;
    }
    if (c->phase != CUSTOM_COCONUT_FALLS && c->phase != CUSTOM_COCONUT_BOUNCED) return CUSTOM_COCONUT_NOTHING;
    if (c->phase == CUSTOM_COCONUT_FALLS && c->target < 2u) {
        const CustomCoconutFighter *f = &fighters[c->target];
        const float dx = f->head[0] - c->at[0], dz = f->head[2] - c->at[2], away = sqrtf(dx * dx + dz * dz);
        const float fx = f->head[0] - tree->foot[0], fz = f->head[2] - tree->foot[2];
        if (!f->stands || fx * fx + fz * fz >= COCONUT_REACH * COCONUT_REACH) {
            c->target = CUSTOM_COCONUT_NOBODY;
            c->move[0] /= 3.0f;
            c->move[2] /= 3.0f;
        } else {
            const float speed = sqrtf(c->move[0] * c->move[0] + c->move[2] * c->move[2]);
            const float now = away > speed ? speed / away : 1.0f;
            c->move[0] = dx * now;
            c->move[2] = dz * now;
        }
    }
    for (unsigned k = 0u; k < 3u; ++k) c->at[k] += c->move[k];
    c->move[1] -= COCONUT_GRAVITY;
    if (c->phase == CUSTOM_COCONUT_FALLS) {
        for (unsigned s = 0u; s < 2u; ++s) {
            const float dx = fighters[s].head[0] - c->at[0], dy = fighters[s].head[1] - c->at[1],
                dz = fighters[s].head[2] - c->at[2];
            if (dx * dx + dz * dz > COCONUT_TOUCH * COCONUT_TOUCH || dy < -0.05f || dy > 0.4f) continue;
            c->phase = CUSTOM_COCONUT_BOUNCED;
            c->move[0] = (tree->foot[0] - c->at[0]) / 72.0f;
            c->move[1] = 0.0f;
            c->move[2] = (tree->foot[2] - c->at[2]) / 72.0f;
            *side = s;
            return s == c->target ? CUSTOM_COCONUT_HITS : CUSTOM_COCONUT_GLANCES;
        }
    }
    if (c->at[1] > floor) return CUSTOM_COCONUT_NOTHING;
    c->at[1] = floor;
    c->phase = CUSTOM_COCONUT_LIES;
    return CUSTOM_COCONUT_LANDS;
}

static uint32_t state_address(uint32_t slot)
{
    return *recomp_memory_u32(LOOSE_SLOT_WORK + slot * LOOSE_SLOT_STRIDE) + CUSTOM_LOOSE_WORK_OFFSET;
}

static void state_init(uint8_t stage_id, CustomLooseState *st)
{
    memset(st, 0, sizeof *st);
    st->magic = LOOSE_STATE_MAGIC;
    st->stage_id = stage_id;
}

void custom_stage_loose_reset(const CustomLoose *l, uint8_t stage_id, uint32_t slot)
{
    if (l->group_count == 0u && l->tree_count == 0u) return;
    CustomLooseState st;
    state_init(stage_id, &st);
    memcpy(recomp_memory(state_address(slot), sizeof st), &st, sizeof st);
}

static float guest_float(uint32_t address)
{
    float value;
    memcpy(&value, recomp_memory(address, 4u), 4u);
    return value;
}

/* In stage space. */
static void fighter_joint(uint32_t side, uint32_t joint, float out[3])
{
    memcpy(out, recomp_memory(LOOSE_JOINTS + side * LOOSE_JOINT_STRIDE + joint * 16u, 12u), 12u);
    out[1] -= 1.0f;
}

static void turn_y(const float v[3], float degrees, float out[3])
{
    const float r = degrees * (3.14159265358979f / 180.0f), c = cosf(r), s = sinf(r);
    const float x = v[0] * c + v[2] * s, z = v[2] * c - v[0] * s;
    out[0] = x;
    out[1] = v[1];
    out[2] = z;
}

/* Where a balloon's knot is while it is tied to a cart that does not rock. */
static void tied_place(const CustomLoose *l, const CustomBalloonGroup *g, unsigned i, uint32_t frames, float out[3])
{
    float lean[3];
    custom_balloon_lean(g, i, l->balloons[g->first + i].length, frames, lean);
    turn_y(l->balloons[g->first + i].foot, g->yaw, out);
    for (unsigned k = 0u; k < 3u; ++k) out[k] += g->pos[k] + lean[k];
}

static void update_balloons(const CustomLoose *l, CustomLooseState *st, const float pos[2][3], const float step[2][3],
    uint32_t frames, bool fighting)
{
    for (unsigned n = 0u; n < l->group_count; ++n) {
        const CustomBalloonGroup *g = &l->groups[n];
        uint16_t *flown = st->flown + g->first;
        if (st->rock[n] != 0u) --st->rock[n];
        for (unsigned i = 0u; i < g->count; ++i)
            if (flown[i] != 0u && flown[i] != CUSTOM_BALLOON_GONE) {
                float way[3];
                custom_balloon_flight(g, i, ++flown[i], way);
                if (way[1] > BALLOON_GONE_AT) flown[i] = CUSTOM_BALLOON_GONE;
            }
        if (!fighting) continue;
        bool hit = false;
        for (unsigned s = 0u; s < 2u && !hit; ++s)
            hit = st->rock[n] == 0u && custom_stage_fighter_knocked(s) &&
                custom_stage_walls_hit(g->wall_first, g->wall_count, g->wall_total, 0.9f, pos[s], step[s]);
        if (hit) {
            st->rock[n] = ROCK_UPDATES;
            custom_stage_sounds_play_named(g->sound, g->pos);
            /* DOA4 draws balloons with repeats, those that are gone too. */
            for (unsigned cut = g->touch ? 0u : next_random(&st->seed) % 24u; cut != 0u; --cut) {
                const unsigned i = next_random(&st->seed) % g->count;
                if (flown[i] == 0u) flown[i] = 1u;
            }
        }
        const bool falls = *recomp_memory(LOOSE_FALL_STATE, 1u) != 0u && (g->fall_areas >> (*recomp_memory(LOOSE_AREA, 1u) & 31u) & 1u);
        for (unsigned i = 0u; i < g->count && (falls || g->touch); ++i) {
            if (flown[i] != 0u) continue;
            if (falls) {
                flown[i] = 1u;
                continue;
            }
            float at[3];
            tied_place(l, g, i, frames, at);
            for (unsigned joint = 0u; joint < 4u && flown[i] == 0u; ++joint) {
                float body[3]; /* of either fighter, the head and the chest */
                fighter_joint(joint / 2u, HEAD + joint % 2u, body);
                const float dx = body[0] - at[0], dy = body[1] - at[1], dz = body[2] - at[2];
                if (dx * dx + dy * dy + dz * dz > 0.75f * 0.75f) continue;
                if (next_random(&st->seed) % 128u == 0u) {
                    flown[i] = CUSTOM_BALLOON_GONE;
                    custom_stage_sounds_play_named(g->pop_sound, at);
                } else if (next_random(&st->seed) % 64u == 0u) flown[i] = 1u;
            }
        }
    }
}

static void update_coconuts(const CustomLoose *l, CustomLooseState *st, const float pos[2][3], const float step[2][3],
    bool fighting)
{
    CustomCoconutFighter fighters[2];
    for (unsigned s = 0u; s < 2u; ++s) {
        const uint32_t state = LOOSE_SIDE_STATE + s * LOOSE_SIDE_STRIDE;
        fighter_joint(s, HEAD, fighters[s].head);
        fighters[s].stands = fighting && *recomp_memory(state + LOOSE_SIDE_ACTIVE, 1u) != 0u &&
            (*recomp_memory(state + LOOSE_SIDE_LIFE, 1u) | *recomp_memory(state + LOOSE_SIDE_LIFE + 1u, 1u)) != 0u &&
            *recomp_memory(state + LOOSE_SIDE_CLASS, 1u) == 0u && *recomp_memory(state + LOOSE_SIDE_AIRBORNE, 1u) == 0u &&
            step[s][0] * step[s][0] + step[s][2] * step[s][2] < 0.01f * 0.01f;
    }
    for (unsigned t = 0u; t < l->tree_count; ++t) {
        const CustomCoconutTree *tree = &l->trees[t];
        CustomCoconutState *own = &st->coconuts[t * CUSTOM_COCONUTS_PER_TREE];
        bool slam = false;
        for (unsigned s = 0u; s < 2u && !slam; ++s)
            slam = fighting && custom_stage_fighter_knocked(s) &&
                custom_stage_walls_hit(tree->wall_first, tree->wall_count, l->tree_wall_total, 0.6f, pos[s], step[s]);
        for (unsigned i = 0u; i < CUSTOM_COCONUTS_PER_TREE; ++i) {
            CustomCoconutState *c = &own[i];
            if (slam && c->phase <= CUSTOM_COCONUT_SHAKEN) {
                c->phase = CUSTOM_COCONUT_SHAKEN;
                c->timer = COCONUT_SHAKE;
                slam = false;
            }
            unsigned side = 0u;
            const float floor = custom_stage_floor_y(c->at[0], c->at[2]) - 1.0f;
            switch (custom_coconut_step(tree, c, fighters, floor, &side)) {
            case CUSTOM_COCONUT_HITS:
                custom_stage_hurt(side, COCONUT_REACTION, COCONUT_DAMAGE);
                custom_stage_sounds_play_named("coconut", c->at);
                break;
            case CUSTOM_COCONUT_GLANCES: custom_stage_sounds_play_named("coconut", c->at); break;
            case CUSTOM_COCONUT_LANDS: custom_stage_sounds_play_named("coconut_land", c->at); break;
            case CUSTOM_COCONUT_NOTHING: break;
            }
        }
    }
}

static void draw_group(const CustomLoose *l, const CustomLooseState *st, unsigned n, uint32_t model_table,
    uint32_t model_count, uint32_t frames, float alpha)
{
    static const float UPRIGHT[9] = {1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f};
    const CustomBalloonGroup *g = &l->groups[n];
    static const float FEET[2] = {0.835f, 0.3f};
    float lift = 0.0f, rows[9] = {1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f};
    if (st->rock[n] != 0u && g->cart_model_count != 0u)
        custom_props_rock(1.0f - (float)st->rock[n] / (float)ROCK_UPDATES, -40.0f, 5.0f, FEET, rows, &lift);
    for (unsigned r = 0u; r < 3u; ++r) turn_y(rows + r * 3u, g->yaw, rows + r * 3u);
    const float base[3] = {g->pos[0], g->pos[1] + lift + 1.0f, g->pos[2]};
    for (unsigned m = 0u; m < g->cart_model_count; ++m)
        custom_stage_draw_model_at(model_table, model_count, g->cart_models[m], base, rows, alpha);
    const float eye[3] = {guest_float(LOOSE_EYE_X), guest_float(LOOSE_EYE_Y), guest_float(LOOSE_EYE_Z)};
    for (unsigned i = 0u; i < g->count; ++i) {
        const CustomBalloon *b = &l->balloons[g->first + i];
        const unsigned flown = st->flown[g->first + i];
        if (flown == CUSTOM_BALLOON_GONE) continue;
        float at[3], lean[3];
        custom_balloon_lean(g, i, b->length, frames, lean);
        if (flown != 0u) {
            float way[3];
            tied_place(l, g, i, frames, at);
            custom_balloon_flight(g, i, flown, way);
            for (unsigned k = 0u; k < 3u; ++k) at[k] += way[k];
            at[1] += 1.0f;
        } else {
            for (unsigned k = 0u; k < 3u; ++k)
                at[k] = base[k] + b->foot[0] * rows[k] + b->foot[1] * rows[3u + k] + b->foot[2] * rows[6u + k] + lean[k];
        }
        if (!custom_stage_in_view(at, 1.5f)) continue;
        const float dx = at[0] - eye[0], dy = at[1] - eye[1], dz = at[2] - eye[2], away = sqrtf(dx * dx + dy * dy + dz * dz);
        const float string = alpha * (away <= STRING_NEAR ? 1.0f : (STRING_FAR - away) / (STRING_FAR - STRING_NEAR));
        if (string > 0.0f) {
            /* It is modelled along x; stand it up from the foot to the knot. */
            const float foot[3] = {at[0] - lean[0], at[1] - lean[1], at[2] - lean[2]};
            const float along[9] = {lean[0] / 1.25f, lean[1] / 1.25f, lean[2] / 1.25f, -1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
            custom_stage_draw_model_at(model_table, model_count, g->string_model, foot, along, string);
        }
        custom_stage_draw_model_at(model_table, model_count, b->model, at, UPRIGHT, alpha);
    }
}

void custom_stage_loose_update_and_draw(const CustomLoose *l, uint8_t stage_id, uint32_t slot, uint32_t model_table,
    uint32_t model_count, uint32_t frames, const float *fade_alpha, unsigned fade_count, bool suspended)
{
    if (l->group_count == 0u && l->tree_count == 0u) return;
    CustomLooseState st;
    memcpy(&st, recomp_memory(state_address(slot), sizeof st), sizeof st);
    if (st.magic != LOOSE_STATE_MAGIC || st.stage_id != stage_id) state_init(stage_id, &st);
    if (!suspended) {
        const bool fighting = *recomp_memory(LOOSE_BATTLE_PHASE, 1u) == 2u;
        const uint8_t round = *recomp_memory(LOOSE_ROUND_INDEX, 1u);
        if (round == 0u && ((fighting && !st.fighting) || st.round != 0u)) state_init(stage_id, &st);
        st.fighting = fighting;
        st.round = round;
        ++st.seed;
        float pos[2][3], step[2][3] = {{0}};
        for (unsigned s = 0u; s < 2u; ++s) {
            memcpy(pos[s], recomp_memory(LOOSE_SIDE_STATE + s * LOOSE_SIDE_STRIDE + LOOSE_SIDE_POSITION, 12u), 12u);
            for (unsigned k = 0u; k < 3u && st.prev_valid; k += 2u) step[s][k] = pos[s][k] - st.prev_pos[s][k];
        }
        memcpy(st.prev_pos, pos, sizeof st.prev_pos);
        st.prev_valid = 1u;
        update_balloons(l, &st, (const float (*)[3])pos, (const float (*)[3])step, frames, fighting);
        update_coconuts(l, &st, (const float (*)[3])pos, (const float (*)[3])step, fighting);
        memcpy(recomp_memory(state_address(slot), sizeof st), &st, sizeof st);
    }
    for (unsigned n = 0u; n < l->group_count; ++n) {
        const int32_t fade = l->groups[n].fade;
        draw_group(l, &st, n, model_table, model_count, frames,
            fade >= 0 && (unsigned)fade < fade_count ? fade_alpha[fade] : 1.0f);
    }
    for (unsigned i = 0u; i < l->tree_count * CUSTOM_COCONUTS_PER_TREE; ++i) {
        const CustomCoconutState *c = &st.coconuts[i];
        const CustomCoconutTree *tree = &l->trees[i / CUSTOM_COCONUTS_PER_TREE];
        const float *place = c->phase <= CUSTOM_COCONUT_SHAKEN ? tree->top : c->at;
        const float side = c->phase <= CUSTOM_COCONUT_SHAKEN ? (i % 2u ? 0.17f : -0.17f) : 0.0f; /* two beside the trunk */
        const float at[3] = {place[0] + side, place[1] + 1.0f, place[2] + 0.12f * (side != 0.0f)};
        static const float UPRIGHT[9] = {1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f};
        custom_stage_draw_model_at(model_table, model_count, l->coconut_model, at, UPRIGHT, 1.0f);
    }
}
