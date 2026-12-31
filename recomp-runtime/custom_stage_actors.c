/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "custom_stage_actors.h"
#include "custom_stage_particles.h"
#include "custom_stage_props.h"
#include "kernel_abi.h"
#include "live_session.h"

#include <math.h>
#include <string.h>

enum {
    ACTOR_SLOT_WORK = 0x0087d094u,
    ACTOR_SLOT_STRIDE = 20u,
    ACTOR_STATE_MAGIC = 0x52544341u, /* "ACTR" */
    ACTOR_SIDE_STATE = 0x0087ae30u,
    ACTOR_SIDE_STRIDE = 0x94u,
    ACTOR_SIDE_POSITION = 0x04u,
    ACTOR_WALL_COUNT = 0x00e0d65cu,
    ACTOR_WALL_VERTICES = 0x00e0d660u,
    ACTOR_WALL_SEGMENTS = 0x00e0d664u,
    BLEND = 30, /* updates, as in DOA4 */
    START_IDLE = 30, START_REACTION = 60, /* frames; the reactions stand still before */
};

static const float HOP_NEAR = 1.0f, HOP_FAR = 1.5f; /* meters, DOA4 0x82f3d2b0 */
static const float HOPPER_CLEAR = 3.5f; /* as the vendors: right before the camera one would fill the picture */

_Static_assert(CUSTOM_ACTOR_WORK_OFFSET + sizeof(CustomActorsState) <= 0x16000u, "the actors overlap what is loose");

static bool plays(const CustomActors *a, unsigned rig, unsigned clip)
{
    return clip < a->clip_count && a->clips[clip].bone_count == a->rigs[rig].bone_count;
}

bool custom_actors_valid(const CustomActors *a, unsigned prop_count)
{
    for (unsigned i = 0u; i < a->rig_count; ++i)
        for (unsigned b = 0u; b < a->rigs[i].bone_count; ++b)
            if (a->rigs[i].parents[b] >= (int)b || (b != 0u) != (a->rigs[i].parents[b] >= 0)) return false;
    for (unsigned i = 0u; i < a->clip_count; ++i) {
        const CustomActorClip *c = &a->clips[i];
        if (c->frames < 2u || c->frames > 0x7fffu || c->step == 0u || c->bone_count == 0u ||
            c->bone_count > CUSTOM_ACTOR_BONE_MAX) return false;
        const uint32_t keys = (c->frames - 2u) / c->step + 2u;
        if (c->first > a->key_values || keys * (3u + 4u * c->bone_count) > a->key_values - c->first) return false;
    }
    for (unsigned i = 0u; i < a->reaction_count; ++i)
        if (a->reactions[i].clip >= a->clip_count) return false;
    for (unsigned i = 0u; i < a->vendor_count; ++i) {
        const CustomVendor *v = &a->vendors[i];
        if (v->rig >= a->rig_count || v->prop >= prop_count || a->reaction_count == 0u) return false;
        const unsigned clips[2] = {v->idle.clip, v->still.clip};
        for (unsigned k = 0u; k < 2u + a->reaction_count; ++k) {
            const unsigned clip = k < 2u ? clips[k] : a->reactions[k - 2u].clip;
            if (clip >= a->clip_count || a->clips[clip].bone_count != a->rigs[v->rig].bone_count) return false;
        }
    }
    if (a->chickens.count != 0u) {
        if (a->chickens.rig >= a->rig_count || a->chickens.prop >= prop_count) return false;
        for (unsigned i = 0u; i < CUSTOM_CHICKEN_ACTS; ++i)
            if (a->chickens.clips[i] >= a->clip_count ||
                a->clips[a->chickens.clips[i]].bone_count != a->rigs[a->chickens.rig].bone_count) return false;
    }
    for (unsigned i = 0u; i < a->crowd_count; ++i) {
        const CustomCrowd *c = &a->crowds[i];
        if (c->rig >= a->rig_count || c->clip_count == 0u) return false;
        for (unsigned k = 0u; k < c->clip_count; ++k) if (!plays(a, c->rig, c->clips[k])) return false;
    }
    for (unsigned i = 0u; i < a->hopper_count; ++i) {
        const CustomHopper *h = &a->hoppers[i];
        if (h->rig >= a->rig_count || !plays(a, h->rig, h->clip)) return false;
        for (unsigned p = 0u; p < 2u; ++p)
            for (unsigned k = 0u; k < h->perches[p].step_count; ++k)
                if (h->perches[p].steps[k].clip >= 0 && !plays(a, h->rig, (unsigned)h->perches[p].steps[k].clip)) return false;
    }
    return true;
}

static uint32_t next_random(uint32_t *seed)
{
    if (*seed == 0u) *seed = 0x2545f491u;
    *seed ^= *seed << 13;
    *seed ^= *seed >> 17;
    *seed ^= *seed << 5;
    return *seed;
}

static void nlerp(float *q, const float *to, float part)
{
    const float side = q[0] * to[0] + q[1] * to[1] + q[2] * to[2] + q[3] * to[3] < 0.0f ? -part : part;
    float length = 0.0f;
    for (unsigned k = 0u; k < 4u; ++k) {
        q[k] = q[k] * (1.0f - part) + to[k] * side;
        length += q[k] * q[k];
    }
    length = sqrtf(length);
    for (unsigned k = 0u; k < 4u && length > 0.0f; ++k) q[k] /= length;
}

static void blend(CustomActorPose *pose, const CustomActorPose *to, unsigned bones, float part)
{
    for (unsigned k = 0u; k < 3u; ++k) pose->root[k] += (to->root[k] - pose->root[k]) * part;
    for (unsigned b = 0u; b < bones; ++b) nlerp(pose->turns[b], to->turns[b], part);
}

static void read_key(const CustomActors *a, const CustomActorClip *c, uint32_t key, CustomActorPose *out)
{
    const int16_t *at = a->keys + c->first + key * (3u + 4u * c->bone_count);
    for (unsigned k = 0u; k < 3u; ++k) out->root[k] = (float)at[k] / 2048.0f;
    for (unsigned b = 0u; b < c->bone_count; ++b)
        for (unsigned k = 0u; k < 4u; ++k) out->turns[b][k] = (float)at[3u + 4u * b + k] / 32767.0f;
}

void custom_actor_pose(const CustomActors *a, unsigned clip, float frame, CustomActorPose *out)
{
    const CustomActorClip *c = &a->clips[clip];
    const float last = (float)(c->frames - 1u);
    frame = frame < 0.0f ? 0.0f : frame > last ? last : frame;
    const uint32_t final_key = (c->frames - 2u) / c->step + 1u;
    uint32_t key = (uint32_t)(frame / (float)c->step);
    if (key >= final_key) key = final_key - 1u;
    const float from = (float)(key * c->step), to = key + 1u == final_key ? last : from + (float)c->step;
    CustomActorPose next;
    read_key(a, c, key, out);
    read_key(a, c, key + 1u, &next);
    blend(out, &next, c->bone_count, (frame - from) / (to - from));
}

unsigned custom_actor_frame(const CustomActorClip *clip, const CustomActorPlay *play)
{
    const unsigned at = (unsigned)play->start + play->age;
    return at < clip->frames ? at : 1u + (at - clip->frames) % (clip->frames - 1u);
}

void custom_actor_start(const CustomActors *a, CustomActorPlay *play, unsigned clip, unsigned frame)
{
    const CustomActorPlay next = {(uint8_t)clip, play->clip, (uint16_t)frame,
        (uint16_t)custom_actor_frame(&a->clips[play->clip], play), 0u, BLEND};
    *play = next;
}

void custom_vendor_step(const CustomActors *a, const CustomVendor *v, CustomVendorState *st, uint32_t *seed, bool broken)
{
    const bool startled = broken && !st->startled;
    st->startled = broken;
    ++st->play.age;
    const CustomActorAct act = startled ? a->reactions[next_random(seed) % a->reaction_count] : (CustomActorAct){0};
    if (act.time != 0u) { /* one of DOA4's six is over before it shows */
        custom_actor_start(a, &st->play, act.clip, START_REACTION);
        st->time = act.time;
        st->idle = 0u;
    } else if (st->play.age >= st->time) {
        const bool still = st->idle && next_random(seed) % 16u == 0u;
        const CustomActorAct next = still ? v->still : v->idle;
        custom_actor_start(a, &st->play, next.clip, START_IDLE);
        st->time = next.time;
        st->idle = !still;
    }
}

static void mul3(const float a[9], const float b[9], float out[9])
{
    for (unsigned r = 0u; r < 3u; ++r)
        for (unsigned c = 0u; c < 3u; ++c)
            out[r * 3u + c] = a[r * 3u] * b[c] + a[r * 3u + 1u] * b[3u + c] + a[r * 3u + 2u] * b[6u + c];
}

static void turn_about_y(float degrees, float out[9])
{
    const float r = degrees * (3.14159265358979f / 180.0f), c = cosf(r), s = sinf(r);
    const float rows[9] = {c, 0.0f, -s, 0.0f, 1.0f, 0.0f, s, 0.0f, c};
    memcpy(out, rows, sizeof rows);
}

/* A place in the space of rows and at, taken out of it (row vectors). */
static void to_parent(const float place[3], const float rows[9], const float at[3], float out[3])
{
    for (unsigned c = 0u; c < 3u; ++c)
        out[c] = place[0] * rows[c] + place[1] * rows[3u + c] + place[2] * rows[6u + c] + at[c];
}

void custom_actor_bones(const CustomActorRig *rig, const CustomActorPose *pose, float rows[][9], float places[][3])
{
    for (unsigned b = 0u; b < rig->bone_count; ++b) {
        const float x = pose->turns[b][0], y = pose->turns[b][1], z = pose->turns[b][2], w = pose->turns[b][3];
        const float own[9] = {
            1.0f - 2.0f * (y * y + z * z), 2.0f * (x * y + z * w), 2.0f * (x * z - y * w),
            2.0f * (x * y - z * w), 1.0f - 2.0f * (x * x + z * z), 2.0f * (y * z + x * w),
            2.0f * (x * z + y * w), 2.0f * (y * z - x * w), 1.0f - 2.0f * (x * x + y * y),
        };
        const int parent = rig->parents[b];
        if (parent < 0) {
            memcpy(rows[b], own, sizeof own);
            memcpy(places[b], pose->root, sizeof pose->root);
        } else {
            mul3(own, rows[parent], rows[b]);
            to_parent(rig->binds[b], rows[parent], places[parent], places[b]);
        }
    }
}

/* 0 to 1 */
static float random_part(uint32_t *seed) { return (float)(next_random(seed) >> 8) / 16777216.0f; }

/* How far a chicken goes in an update of an act (DOA4 0x82547898): from one speed to another over a part of its clip. */
static float chicken_speed(unsigned act, float part)
{
    static const struct { float from, to, begin, end; } GAITS[CUSTOM_CHICKEN_ACTS] = {
        [CUSTOM_CHICKEN_WALK_START] = {0.0019f, 0.0019f, 0.0f, 1.0f}, [CUSTOM_CHICKEN_WALK] = {0.0021f, 0.0021f, 0.0f, 1.0f},
        [CUSTOM_CHICKEN_WALK_LONG] = {0.0021f, 0.0021f, 0.0f, 1.0f}, [CUSTOM_CHICKEN_WALK_STOP] = {0.0032f, 0.0f, 0.0f, 1.0f},
        [CUSTOM_CHICKEN_RUN_START] = {0.003f, 0.036f, 0.7f, 1.0f}, [CUSTOM_CHICKEN_RUN] = {0.05f, 0.05f, 0.0f, 1.0f},
        [CUSTOM_CHICKEN_RUN_LONG] = {0.05f, 0.05f, 0.0f, 1.0f}, [CUSTOM_CHICKEN_RUN_STOP] = {0.044f, 0.0f, 0.0f, 0.5f},
        [CUSTOM_CHICKEN_SPEED_UP] = {0.005f, 0.034f, 0.0f, 1.0f}, [CUSTOM_CHICKEN_SLOW_DOWN] = {0.043f, 0.002f, 0.0f, 0.8f},
        [CUSTOM_CHICKEN_FLEE] = {0.0619f, 0.0619f, 0.0f, 1.0f},
    };
    const float t = part <= GAITS[act].begin ? 0.0f : part >= GAITS[act].end ? 1.0f :
        (part - GAITS[act].begin) / (GAITS[act].end - GAITS[act].begin);
    return GAITS[act].from + (GAITS[act].to - GAITS[act].from) * t;
}

static void chicken_act(const CustomActors *a, CustomChickenState *st, unsigned act)
{
    custom_actor_start(a, &st->play, a->chickens.clips[act], 0u);
    st->act = (uint8_t)act;
}

static void chicken_goal(CustomChickenState *st, float x, float z)
{
    st->goal[0] = x;
    st->goal[1] = z;
    st->since = 0u;
}

static void chicken_roam(const CustomActors *a, CustomChickenState *st, uint32_t *seed)
{
    const float *roam = a->chickens.roam, turn = 6.28318530717959f;
    const float x = roam[0] + roam[2] * random_part(seed) * sinf(turn * random_part(seed));
    chicken_goal(st, x, roam[1] + roam[2] * random_part(seed) * sinf(turn * random_part(seed)));
}

/* The way out of the baskets, in their first update. */
static void chicken_leaves(const CustomActors *a, CustomChickenState *st, uint32_t *seed)
{
    const float *scatter = a->chickens.scatter, turn = 6.28318530717959f * random_part(seed), r = scatter[2] * random_part(seed);
    chicken_goal(st, scatter[0] + r * cosf(turn), scatter[1] + r * sinf(turn));
    const float x = st->goal[0] - st->at[0], z = st->goal[1] - st->at[2], length = sqrtf(x * x + z * z);
    st->way[0] = length > 0.0f ? x / length : 1.0f;
    st->way[1] = length > 0.0f ? z / length : 0.0f;
    st->out = 1u;
    chicken_act(a, st, CUSTOM_CHICKEN_FLEE);
}

/* What it does next (DOA4 0x82639148). */
static void chicken_decides(const CustomActors *a, CustomChickenState *st, uint32_t *seed, const float fighters[2][3], bool ended)
{
    const bool idles = st->act < CUSTOM_CHICKEN_IDLES, stops = st->act == CUSTOM_CHICKEN_WALK_STOP || st->act == CUSTOM_CHICKEN_RUN_STOP;
    const bool walks = st->act == CUSTOM_CHICKEN_WALK || st->act == CUSTOM_CHICKEN_WALK_LONG || st->act == CUSTOM_CHICKEN_WALK_START ||
        st->act == CUSTOM_CHICKEN_SLOW_DOWN || st->act == CUSTOM_CHICKEN_WALK_STOP;
    if (!ended && !idles) return;
    /* The nearest place on the line between the fighters. */
    const float ux = fighters[1][0] - fighters[0][0], uz = fighters[1][2] - fighters[0][2], length2 = ux * ux + uz * uz;
    float along = length2 > 0.0f ? ((st->at[0] - fighters[0][0]) * ux + (st->at[2] - fighters[0][2]) * uz) / length2 : 0.0f;
    along = along < 0.0f ? 0.0f : along > 1.0f ? 1.0f : along;
    const float x = st->at[0] - fighters[0][0] - ux * along, z = st->at[2] - fighters[0][2] - uz * along, line = sqrtf(x * x + z * z);
    float near = 1e9f;
    for (unsigned s = 0u; s < 2u; ++s) {
        const float dx = st->at[0] - fighters[s][0], dz = st->at[2] - fighters[s][2], away = sqrtf(dx * dx + dz * dz);
        if (away < near) near = away;
    }
    if (near < 1.5f || (near < 3.0f && (idles || walks))) {
        if (line > 0.0f) chicken_goal(st, st->at[0] + 7.5f * x / line, st->at[2] + 7.5f * z / line);
        chicken_act(a, st, near < 1.5f ? CUSTOM_CHICKEN_FLEE : stops ? CUSTOM_CHICKEN_RUN_START : CUSTOM_CHICKEN_SPEED_UP);
        return;
    }
    if (!ended) return;
    const float gx = st->goal[0] - st->at[0], gz = st->goal[1] - st->at[2], left = sqrtf(gx * gx + gz * gz);
    if (stops || (idles && next_random(seed) % 5u < 3u)) {
        chicken_act(a, st, next_random(seed) % CUSTOM_CHICKEN_IDLES);
    } else if (idles) {
        chicken_roam(a, st, seed);
        const float dx = st->goal[0] - st->at[0], dz = st->goal[1] - st->at[2];
        chicken_act(a, st, dx * dx + dz * dz < 400.0f ? CUSTOM_CHICKEN_WALK_START : CUSTOM_CHICKEN_RUN_START);
    } else if (st->since > 600u && next_random(seed) % 2u == 0u) {
        chicken_act(a, st, walks ? CUSTOM_CHICKEN_WALK_STOP : CUSTOM_CHICKEN_RUN_STOP);
    } else {
        if (st->since > 600u) chicken_roam(a, st, seed);
        const bool other = next_random(seed) % 4u == 0u, longer = next_random(seed) % 2u == 0u;
        if (st->act == CUSTOM_CHICKEN_FLEE || st->act == CUSTOM_CHICKEN_SPEED_UP) chicken_act(a, st, CUSTOM_CHICKEN_RUN);
        else if (st->act == CUSTOM_CHICKEN_SLOW_DOWN) chicken_act(a, st, CUSTOM_CHICKEN_WALK);
        else if (walks) chicken_act(a, st, left < 1.0f ? CUSTOM_CHICKEN_WALK_STOP : other ? CUSTOM_CHICKEN_SPEED_UP :
            longer ? CUSTOM_CHICKEN_WALK_LONG : CUSTOM_CHICKEN_WALK);
        else chicken_act(a, st, left < 1.5f ? CUSTOM_CHICKEN_RUN_STOP : other ? CUSTOM_CHICKEN_SLOW_DOWN :
            longer ? CUSTOM_CHICKEN_RUN_LONG : CUSTOM_CHICKEN_RUN);
    }
}

void custom_chicken_step(const CustomActors *a, CustomChickenState *st, uint32_t *seed, const float push[2],
    const float fighters[2][3])
{
    const uint32_t frames = a->clips[a->chickens.clips[st->act]].frames;
    if (st->since < 0xffffu) ++st->since;
    chicken_decides(a, st, seed, fighters, ++st->play.age >= frames);
    if (st->act < CUSTOM_CHICKEN_IDLES) return;
    float way[2] = {st->way[0] + push[0], st->way[1] + push[1]};
    if (st->act == CUSTOM_CHICKEN_WALK || st->act == CUSTOM_CHICKEN_WALK_LONG || st->act == CUSTOM_CHICKEN_RUN ||
        st->act == CUSTOM_CHICKEN_RUN_LONG) {
        const float x = st->goal[0] - st->at[0], z = st->goal[1] - st->at[2], left = sqrtf(x * x + z * z);
        if (left > 0.0f) {
            way[0] += 0.005f * x / left;
            way[1] += 0.005f * z / left;
        }
    }
    const float length = sqrtf(way[0] * way[0] + way[1] * way[1]);
    if (!(length > 0.0f)) return;
    for (unsigned k = 0u; k < 2u; ++k) st->way[k] = way[k] / length;
    const float step = chicken_speed(st->act, (float)st->play.age / (float)a->clips[a->chickens.clips[st->act]].frames);
    /* shortcut: DOA4 lets a hard push move it faster, and throws some of them out of the stage. */
    st->at[0] += st->way[0] * step;
    st->at[2] += st->way[1] * step;
}

static void push_away(float x, float z, float nearness, float push[2])
{
    const float length = sqrtf(x * x + z * z);
    if (!(length > 0.0f)) return;
    const float at = length * nearness > 0.4f ? length * nearness : 0.4f, much = 1.3f / (at * at * sqrtf(at));
    push[0] += x / length * much;
    push[1] += z / length * much;
}

/* Away from the nearest wall, back to the side where the fight is. */
static void push_from_walls(const float at[3], float push[2])
{
    const uint32_t count = *recomp_memory_u32(ACTOR_WALL_COUNT), segments = *recomp_memory_u32(ACTOR_WALL_SEGMENTS);
    const uint32_t vertices = *recomp_memory_u32(ACTOR_WALL_VERTICES);
    float near = 4.0f, best[2] = {0.0f, 0.0f};
    for (uint32_t w = 0u; segments != 0u && vertices != 0u && w < count; ++w) {
        if (*recomp_memory(segments + w * 8u + 6u, 1u) == 0u) continue; /* open */
        uint16_t ends[2];
        float a[3], b[3];
        memcpy(ends, recomp_memory(segments + w * 8u, sizeof ends), sizeof ends);
        memcpy(a, recomp_memory(vertices + ends[0] * 12u, sizeof a), sizeof a);
        memcpy(b, recomp_memory(vertices + ends[1] * 12u, sizeof b), sizeof b);
        const float ux = b[0] - a[0], uz = b[2] - a[2], length2 = ux * ux + uz * uz;
        float along = length2 > 0.0f ? ((at[0] - a[0]) * ux + (at[2] - a[2]) * uz) / length2 : 0.0f;
        along = along < 0.0f ? 0.0f : along > 1.0f ? 1.0f : along;
        const float x = at[0] - a[0] - ux * along, z = at[2] - a[2] - uz * along, away = x * x + z * z;
        if (away >= near) continue;
        near = away;
        const float side = ux * z - uz * x > 0.0f ? -1.0f : 1.0f; /* the arena is where this is negative */
        best[0] = x * side;
        best[1] = z * side;
    }
    push_away(best[0], best[1], 4.0f, push);
}

static void update_chickens(const CustomActors *a, uint32_t slot, CustomActorsState *st)
{
    const CustomChickens *c = &a->chickens;
    const bool out = custom_stage_prop_broken(slot, c->prop);
    float fighters[2][3];
    for (unsigned s = 0u; s < 2u; ++s)
        memcpy(fighters[s], recomp_memory(ACTOR_SIDE_STATE + s * ACTOR_SIDE_STRIDE + ACTOR_SIDE_POSITION, 12u), 12u);
    if (out && c->wall_total != 0u && *recomp_memory_u32(ACTOR_WALL_COUNT) != c->wall_total) return;
    for (unsigned i = 0u; i < c->count; ++i) {
        CustomChickenState *bird = &st->chickens[i];
        if (!out) {
            if (bird->out) *bird = (CustomChickenState){.act = CUSTOM_CHICKEN_SITS};
            bird->play.clip = c->clips[CUSTOM_CHICKEN_SITS];
            ++bird->play.age;
            memcpy(bird->at, c->homes[i], sizeof bird->at);
            continue;
        }
        if (!bird->out) chicken_leaves(a, bird, &st->seed);
        float push[2] = {0.0f, 0.0f};
        push_from_walls(bird->at, push);
        if (bird->out <= 100u) {
            ++bird->out;
            push[0] *= 0.1f;
            push[1] *= 0.1f;
        } else {
            for (unsigned k = 0u; k < c->count; ++k)
                if (k != i) push_away(bird->at[0] - st->chickens[k].at[0], bird->at[2] - st->chickens[k].at[2], 4.0f, push);
            for (unsigned s = 0u; s < 2u; ++s) push_away(bird->at[0] - fighters[s][0], bird->at[2] - fighters[s][2], 2.0f, push);
        }
        custom_chicken_step(a, bird, &st->seed, push, (const float (*)[3])fighters);
        bird->at[1] = custom_stage_floor_y(bird->at[0], bird->at[2]) - 1.0f;
    }
}

/* 0 to 1, the same for the same n. */
static float part_at(uint32_t n)
{
    n = (n ^ n >> 16) * 0x45d9f3bu;
    n = (n ^ n >> 16) * 0x45d9f3bu;
    return (float)((n ^ n >> 16) & 0xffffu) / 65535.0f;
}

void custom_gull_place(const CustomGullFlock *f, unsigned i, float updates, float out[3])
{
    /* DOA4 0x82632050 and 0x82632280. */
    const float turn = 6.28318530717959f, unit = turn / 65536.0f;
    const uint32_t n = i * 8u + (uint32_t)(int32_t)f->center[0] * 4096u;
    const float angle = turn * part_at(n + 1u) + f->speed * (0.5f + part_at(n + 2u)) * unit * updates;
    const float r = f->radius[0] + (f->radius[1] - f->radius[0]) * part_at(n + 3u);
    const float x = r * sinf(angle), z = r * f->stretch * cosf(angle), c = cosf(f->turn), s = sinf(f->turn);
    out[0] = f->center[0] + x * c + z * s;
    out[1] = f->height[0] + (f->height[1] - f->height[0]) * part_at(n + 4u) +
        part_at(n + 5u) * sinf(turn * part_at(n + 6u) + 181.0f * part_at(n + 7u) * unit * updates);
    out[2] = f->center[1] + z * c - x * s;
}

static void draw_gulls(const CustomActors *a, uint32_t model_table, uint32_t model_count, uint32_t frames)
{
    for (unsigned n = 0u; n < a->flock_count; ++n)
        for (unsigned i = 0u; i < a->flocks[n].count; ++i) {
            float at[3], next[3];
            custom_gull_place(&a->flocks[n], i, (float)frames, at);
            at[1] += 1.0f;
            if (!custom_stage_in_view(at, 2.0f)) continue;
            custom_gull_place(&a->flocks[n], i, (float)frames + 1.0f, next);
            const float x = next[0] - at[0], z = next[2] - at[2], length = sqrtf(x * x + z * z);
            const float c = length > 0.0f ? z / length : 1.0f, s = length > 0.0f ? x / length : 0.0f;
            const float rows[9] = {c, 0.0f, -s, 0.0f, 1.0f, 0.0f, s, 0.0f, c};
            custom_stage_draw_model_at(model_table, model_count, a->gull_frames[(frames + i * 10u) % CUSTOM_GULL_FRAMES], at, rows, 1.0f);
        }
}

static void draw_pose(const CustomActorRig *rig, const CustomActorPose *pose, const float at[3], float yaw, float alpha,
    uint32_t model_table, uint32_t model_count)
{
    float rows[CUSTOM_ACTOR_BONE_MAX][9], places[CUSTOM_ACTOR_BONE_MAX][3];
    custom_actor_bones(rig, pose, rows, places);
    float turn[9];
    turn_about_y(yaw, turn);
    for (unsigned b = 0u; b < rig->bone_count; ++b) {
        float basis[9], place[3];
        mul3(rows[b], turn, basis);
        to_parent(places[b], turn, at, place);
        custom_stage_draw_model_at(model_table, model_count, rig->models[b], place, basis, alpha);
    }
}

static void draw_actor(const CustomActors *a, const CustomActorRig *rig, const CustomActorPlay *play, const float pos[3],
    float yaw, float alpha, uint32_t model_table, uint32_t model_count)
{
    const float at[3] = {pos[0], pos[1] + 1.0f, pos[2]};
    if (!custom_stage_in_view(at, 2.0f)) return;
    CustomActorPose pose;
    custom_actor_pose(a, play->clip, (float)custom_actor_frame(&a->clips[play->clip], play), &pose);
    if (play->age < play->blend) {
        CustomActorPose from;
        custom_actor_pose(a, play->from_clip, (float)play->from_frame, &from);
        blend(&from, &pose, rig->bone_count, (float)play->age / (float)play->blend);
        pose = from;
    }
    draw_pose(rig, &pose, at, yaw, alpha, model_table, model_count);
}

unsigned custom_crowd_frame(const CustomActors *a, const CustomCrowd *c, const CustomCrowdMember *m, uint32_t updates, unsigned *frame)
{
    uint32_t total = 0u;
    for (unsigned i = 0u; i < c->clip_count; ++i) total += a->clips[c->clips[i]].frames;
    uint32_t at = (uint32_t)((m->phase + (uint64_t)updates) % total);
    unsigned i = 0u;
    while (at >= a->clips[c->clips[i]].frames) at -= a->clips[c->clips[i++]].frames;
    *frame = at;
    return c->clips[i];
}

static float alpha_of(int32_t fade, const float *alphas, unsigned count)
{
    return alphas != NULL && fade >= 0 && (unsigned)fade < count ? alphas[fade] : 1.0f;
}

static void draw_crowd(const CustomActors *a, const CustomCrowd *c, uint32_t model_table, uint32_t model_count,
    uint32_t updates, const float *alphas, unsigned alpha_count)
{
    for (unsigned i = 0u; i < c->count; ++i) {
        const CustomCrowdMember *m = &c->members[i];
        const float alpha = alpha_of(m->fade, alphas, alpha_count);
        if (alpha <= 0.0f || custom_stage_camera_near(m->pos, c->clear)) continue;
        const float around = m->yaw + fmodf(c->spin * (float)updates, 360.0f), yaw = around + c->orbit[1];
        const float out[3] = {c->orbit[0], 0.0f, 0.0f}, center[3] = {m->pos[0], m->pos[1] + 1.0f, m->pos[2]};
        float turn[9], at[3], body[3];
        turn_about_y(around, turn);
        to_parent(out, turn, center, at);
        CustomActorPose pose;
        unsigned frame;
        const unsigned clip = custom_crowd_frame(a, c, m, updates, &frame);
        custom_actor_pose(a, clip, (float)frame, &pose);
        turn_about_y(yaw, turn);
        to_parent(pose.root, turn, at, body); /* some walk far from their place */
        if (custom_stage_in_view(body, 2.0f)) draw_pose(&a->rigs[c->rig], &pose, at, yaw, alpha, model_table, model_count);
    }
}

/* How far the nearest fighter is on the level. */
static float nearest(const float at[3], const float fighters[2][3])
{
    const float one = hypotf(at[0] - fighters[0][0], at[2] - fighters[0][2]);
    const float two = hypotf(at[0] - fighters[1][0], at[2] - fighters[1][2]);
    return one < two ? one : two;
}

/* DOA4 0x8270ee98. */
static void hop(const CustomActors *a, CustomHopperState *st, const CustomHopStep *s)
{
    const float origin[3] = {0.0f, 0.0f, 0.0f};
    float turn[9], move[3];
    if (s->turn != 0.0f && s->own) {
        CustomActorPose pose;
        custom_actor_pose(a, st->play.clip, (float)custom_actor_frame(&a->clips[st->play.clip], &st->play), &pose);
        float body[3], back[3];
        const float root[3] = {-pose.root[0], -pose.root[1], -pose.root[2]};
        turn_about_y(st->yaw, turn);
        to_parent(pose.root, turn, st->at, body);
        turn_about_y(st->yaw + s->turn, turn);
        to_parent(root, turn, body, back);
        memcpy(st->at, back, sizeof back);
    }
    st->yaw += s->turn;
    memcpy(move, s->move, sizeof move);
    if (s->own) {
        turn_about_y(st->yaw, turn);
        to_parent(s->move, turn, origin, move);
    }
    for (unsigned k = 0u; k < 3u; ++k) st->at[k] += move[k];
    if (s->clip < 0) return;
    custom_actor_start(a, &st->play, (unsigned)s->clip, s->start);
    st->play.blend = s->blend;
}

void custom_hopper_step(const CustomActors *a, const CustomHopper *h, CustomHopperState *st, const float fighters[2][3])
{
    if (!st->hops) { /* DOA4 0x8270ec20: away at once, but back only at the end of the clip */
        const float near = nearest(st->at, fighters), there = nearest(h->perches[!st->perch].pos, fighters);
        const bool ends = custom_actor_frame(&a->clips[st->play.clip], &st->play) + 1u == a->clips[st->play.clip].frames;
        if (st->perch == 0u ? near < HOP_NEAR && there >= HOP_NEAR : ends && near >= HOP_FAR && there >= HOP_FAR) {
            st->hops = 1u;
            st->since = 0u;
        } else if (ends) {
            st->play = (CustomActorPlay){.clip = st->play.clip}; /* or age runs over */
        }
    }
    if (st->hops) {
        const CustomPerch *to = &h->perches[!st->perch];
        for (unsigned i = 0u; i < to->step_count; ++i)
            if (st->since >= to->steps[i].from && st->since <= to->steps[i].to) hop(a, st, &to->steps[i]);
        if (++st->since >= to->time) {
            st->hops = 0u;
            st->perch = !st->perch;
            memcpy(st->at, to->pos, sizeof st->at);
            st->yaw = to->yaw;
        }
    }
    ++st->play.age;
}

static uint32_t state_address(uint32_t slot)
{
    return *recomp_memory_u32(ACTOR_SLOT_WORK + slot * ACTOR_SLOT_STRIDE) + CUSTOM_ACTOR_WORK_OFFSET;
}

static void state_init(const CustomActors *a, uint8_t stage_id, CustomActorsState *st)
{
    memset(st, 0, sizeof *st);
    st->magic = ACTOR_STATE_MAGIC;
    st->stage_id = stage_id;
    for (unsigned i = 0u; i < a->vendor_count; ++i) {
        const CustomActorAct idle = a->vendors[i].idle;
        /* Out of step with each other. */
        st->vendors[i] = (CustomVendorState){{idle.clip, idle.clip, (uint16_t)(i * 37u % a->clips[idle.clip].frames), 0u, BLEND, 0u},
            (uint16_t)(BLEND + idle.time), 0u, 1u};
    }
    for (unsigned i = 0u; i < a->chickens.count; ++i) {
        const uint8_t sits = a->chickens.clips[CUSTOM_CHICKEN_SITS];
        st->chickens[i] = (CustomChickenState){.play = {sits, sits, (uint16_t)(i * 23u % a->clips[sits].frames), 0u, BLEND, 0u},
            .act = CUSTOM_CHICKEN_SITS, .at = {a->chickens.homes[i][0], a->chickens.homes[i][1], a->chickens.homes[i][2]}};
    }
    for (unsigned i = 0u; i < a->hopper_count; ++i) {
        const CustomHopper *h = &a->hoppers[i];
        const float *home = h->perches[0].pos;
        st->hoppers[i] = (CustomHopperState){.play = {.clip = h->clip, .start = (uint16_t)(i * 37u % a->clips[h->clip].frames)},
            .at = {home[0], home[1], home[2]}, .yaw = h->perches[0].yaw};
    }
}

bool custom_stage_has_actors(const CustomActors *a)
{
    return a->vendor_count != 0u || a->chickens.count != 0u || a->flock_count != 0u || a->crowd_count != 0u || a->hopper_count != 0u;
}

void custom_stage_actors_reset(const CustomActors *a, uint8_t stage_id, uint32_t slot)
{
    if (!custom_stage_has_actors(a)) return;
    CustomActorsState st;
    state_init(a, stage_id, &st);
    memcpy(recomp_memory(state_address(slot), sizeof st), &st, sizeof st);
}

void custom_stage_actors_update_and_draw(const CustomActors *a, uint8_t stage_id, uint32_t slot, uint32_t model_table,
    uint32_t model_count, uint32_t frames, const float *alphas, unsigned alpha_count, bool suspended)
{
    if (!custom_stage_has_actors(a)) return;
    CustomActorsState st;
    memcpy(&st, recomp_memory(state_address(slot), sizeof st), sizeof st);
    if (st.magic != ACTOR_STATE_MAGIC || st.stage_id != stage_id) state_init(a, stage_id, &st);
    if (!suspended) {
        ++st.seed;
        for (unsigned i = 0u; i < a->vendor_count; ++i)
            custom_vendor_step(a, &a->vendors[i], &st.vendors[i], &st.seed, custom_stage_prop_broken(slot, a->vendors[i].prop));
        if (a->chickens.count != 0u) update_chickens(a, slot, &st);
        float fighters[2][3];
        for (unsigned s = 0u; s < 2u; ++s)
            memcpy(fighters[s], recomp_memory(ACTOR_SIDE_STATE + s * ACTOR_SIDE_STRIDE + ACTOR_SIDE_POSITION, 12u), 12u);
        for (unsigned i = 0u; i < a->hopper_count; ++i)
            custom_hopper_step(a, &a->hoppers[i], &st.hoppers[i], (const float (*)[3])fighters);
        memcpy(recomp_memory(state_address(slot), sizeof st), &st, sizeof st);
    }
    if (recomp_live_skip_hidden_draw()) return;
    for (unsigned i = 0u; i < a->vendor_count; ++i)
        /* Right before the camera one would fill the picture. */
        if (!custom_stage_camera_near(a->vendors[i].pos, 3.5f)) draw_actor(a, &a->rigs[a->vendors[i].rig], &st.vendors[i].play, a->vendors[i].pos, a->vendors[i].yaw, 1.0f, model_table, model_count);
    for (unsigned i = 0u; i < a->chickens.count; ++i) {
        const CustomChickenState *bird = &st.chickens[i];
        const float yaw = atan2f(bird->way[0], bird->way[1]) * (180.0f / 3.14159265358979f);
        draw_actor(a, &a->rigs[a->chickens.rig], &bird->play, bird->at, yaw, 1.0f, model_table, model_count);
    }
    for (unsigned i = 0u; i < a->crowd_count; ++i)
        draw_crowd(a, &a->crowds[i], model_table, model_count, frames, alphas, alpha_count);
    for (unsigned i = 0u; i < a->hopper_count; ++i) {
        const float alpha = alpha_of(a->hoppers[i].fade, alphas, alpha_count);
        if (alpha > 0.0f && !custom_stage_camera_near(st.hoppers[i].at, HOPPER_CLEAR))
            draw_actor(a, &a->rigs[a->hoppers[i].rig], &st.hoppers[i].play, st.hoppers[i].at, st.hoppers[i].yaw, alpha, model_table, model_count);
    }
    draw_gulls(a, model_table, model_count, frames);
}
