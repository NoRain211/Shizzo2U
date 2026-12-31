/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "custom_stage_actors.h"
#include "custom_stage_effects.h"
#include "custom_stage_loose.h"
#include "custom_stage_particles.h"
#include "custom_stage_props.h"
#include "custom_stage_sounds.h"
#include "kernel_abi.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

enum { WORK = 0x00400000u, SIDES = 0x0087ae30u, JOINTS = 0x008793f0u, STAGE = 66u };

RecompRuntime recomp_runtime;
uint8_t *recomp_fast_ram;
static uint8_t guest_ram[0x01000000u];
static unsigned drawn, hurt, hurt_side;
static float drawn_at[3], drawn_alpha;
static bool skip_hidden_draw;
static bool knocked, hits_wall, stall_broken;
static char last_sound[24];

uint8_t *recomp_memory(uint32_t address, size_t size)
{
    (void)size;
    return guest_ram + address;
}
uint32_t *recomp_memory_u32_checked(uint32_t address) { return (uint32_t *)(void *)(guest_ram + address); }

void custom_stage_sounds_play_named(const char *name, const float pos[3])
{
    (void)pos;
    snprintf(last_sound, sizeof last_sound, "%s", name);
}
void custom_stage_hurt(uint32_t side, uint32_t reaction, uint32_t damage)
{
    (void)reaction;
    hurt_side = side;
    hurt += damage;
}
bool recomp_live_skip_hidden_draw(void) { return skip_hidden_draw; }
float custom_stage_floor_y(float x, float z) { (void)x; (void)z; return 1.0f; }
bool custom_stage_prop_broken(uint32_t slot, unsigned prop) { (void)slot; (void)prop; return stall_broken; }
bool custom_stage_fighter_knocked(uint32_t side) { return side == 0u && knocked; }
bool custom_stage_walls_hit(unsigned first, unsigned count, unsigned total, float reach, const float pos[3],
    const float step[3])
{
    (void)first; (void)count; (void)total; (void)reach; (void)pos; (void)step;
    return hits_wall;
}
bool custom_stage_in_view(const float at[3], float radius) { (void)at; (void)radius; return true; }
bool custom_stage_camera_near(const float at[3], float distance) { (void)at; (void)distance; return false; }
void custom_props_rock(float part, float rx, float rz, const float foot[2], float basis[9], float *lift)
{
    (void)part; (void)rx; (void)rz; (void)foot; (void)basis;
    *lift = 0.0f;
}
void custom_stage_draw_model_at(uint32_t model_table, uint32_t model_count, uint32_t index, const float pos[3],
    const float basis[9], float alpha)
{
    (void)model_table; (void)model_count; (void)index; (void)basis;
    memcpy(drawn_at, pos, sizeof drawn_at);
    drawn_alpha = alpha;
    ++drawn;
}

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        if (!(cond)) {                                                                   \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);              \
            return 1;                                                                    \
        }                                                                                \
    } while (0)

static void fresh_guest(void)
{
    memset(guest_ram, 0, sizeof guest_ram);
    *recomp_memory_u32(0x0087d094u) = WORK;
    *recomp_memory(0x00878394u, 1u) = 2u; /* fighting */
    for (unsigned s = 0u; s < 2u; ++s) {
        *recomp_memory(SIDES + s * 0x94u + 0x20u, 1u) = 1u;
        *recomp_memory(SIDES + s * 0x94u + 0x24u, 1u) = 240u;
    }
    knocked = hits_wall = stall_broken = false;
    hurt = 0u;
    last_sound[0] = '\0';
}

static void put_joint(unsigned side, unsigned joint, float x, float y, float z)
{
    const float at[3] = {x, y + 1.0f, z};
    memcpy(guest_ram + JOINTS + side * 0x200u + joint * 16u, at, sizeof at);
}

static CustomLoose loose;
static CustomLooseState state(void)
{
    CustomLooseState st;
    memcpy(&st, guest_ram + WORK + CUSTOM_LOOSE_WORK_OFFSET, sizeof st);
    return st;
}
static void run(unsigned updates)
{
    for (unsigned i = 0u; i < updates; ++i)
        custom_stage_loose_update_and_draw(&loose, STAGE, 0u, 0u, 0u, i, NULL, 0u, false);
}

static int test_balloons(void)
{
    fresh_guest();
    memset(&loose, 0, sizeof loose);
    loose.group_count = 1u;
    loose.balloon_count = 24u;
    CustomBalloonGroup *g = &loose.groups[0];
    *g = (CustomBalloonGroup){.count = 24u, .wall_count = 1u, .sound = "balloons", .pop_sound = "balloon_pop",
        .fall_areas = 1u << 2, .lift = 0.0002f, .drift = {0.0001f, 0.0f}, .drift_time = 400u, .fade = -1};
    for (unsigned i = 0u; i < 24u; ++i) loose.balloons[i] = (CustomBalloon){0u, {0.0f, 1.0f, 0.0f}, 1.0f};
    put_joint(0u, 1u, 50.0f, 0.0f, 0.0f);
    put_joint(0u, 2u, 50.0f, 0.0f, 0.0f);
    memcpy(guest_ram + JOINTS + 0x200u, guest_ram + JOINTS, 0x200u);
    custom_stage_loose_reset(&loose, STAGE, 0u);

    /* Whoever is knocked past it leaves it alone. */
    knocked = true;
    run(30u);
    CHECK(state().rock[0] == 0u);
    hits_wall = true;
    unsigned cut = 0u;
    for (unsigned n = 0u; n < 5u && cut == 0u; ++n) {
        run(1u);
        hits_wall = false;
        CHECK(state().rock[0] == 120u && strcmp(last_sound, "balloons") == 0);
        for (unsigned i = 0u; i < 24u; ++i) cut += state().flown[i] != 0u;
        run(130u);
        hits_wall = true;
    }
    CHECK(cut > 0u && cut < 24u && state().rock[0] == 0u);
    hits_wall = false;
    g->touch = true;

    /* Down the stairs they all go, and stay away in the next round but not in the next match. */
    guest_ram[0x0087d225u] = 1u;
    run(1u);
    unsigned left = 0u;
    for (unsigned i = 0u; i < 24u; ++i) left += state().flown[i] == 0u;
    CHECK(left > 0u);
    guest_ram[0x0087d570u] = 2u;
    run(1u);
    for (unsigned i = 0u; i < 24u; ++i) CHECK(state().flown[i] != 0u);
    guest_ram[0x0087d225u] = 0u;
    run(2000u);
    for (unsigned i = 0u; i < 24u; ++i) CHECK(state().flown[i] == CUSTOM_BALLOON_GONE);
    guest_ram[0x0087ad68u] = 1u;
    run(1u);
    CHECK(state().flown[0] == CUSTOM_BALLOON_GONE);
    guest_ram[0x0087ad68u] = 0u;
    run(1u);
    CHECK(state().flown[0] == 0u);

    /* A fighter among them pops one now and then. */
    put_joint(1u, 2u, 0.0f, 2.0f, 0.0f);
    run(400u);
    CHECK(strcmp(last_sound, "balloon_pop") == 0);
    return 0;
}

static int test_coconuts(void)
{
    fresh_guest();
    memset(&loose, 0, sizeof loose);
    loose.tree_count = 1u;
    loose.trees[0] = (CustomCoconutTree){{0.0f, 0.0f, 0.0f}, {0.5f, 7.5f, 0.0f}, 0u, 1u};
    put_joint(0u, 1u, 9.0f, 1.5f, 0.0f);
    put_joint(1u, 1u, 1.5f, 1.5f, 0.0f);
    custom_stage_loose_reset(&loose, STAGE, 0u);
    run(200u);
    CHECK(state().coconuts[0].phase == CUSTOM_COCONUT_HANGS);

    /* The one who stands under the palm is hit, once. */
    knocked = hits_wall = true;
    run(1u);
    knocked = hits_wall = false;
    CHECK(state().coconuts[0].phase == CUSTOM_COCONUT_SHAKEN && state().coconuts[1].phase == CUSTOM_COCONUT_HANGS);
    run(100u);
    CHECK(state().coconuts[0].phase == CUSTOM_COCONUT_FALLS && hurt == 0u);
    run(60u);
    CHECK(hurt == 10u && hurt_side == 1u && strcmp(last_sound, "coconut") == 0);
    run(100u);
    CHECK(state().coconuts[0].phase == CUSTOM_COCONUT_LIES && state().coconuts[0].at[1] == 0.0f);
    CHECK(hurt == 10u && strcmp(last_sound, "coconut_land") == 0);

    /* The second falls past one who fights; then the palm is empty. */
    guest_ram[SIDES + 0x94u + 0x37u] = 3u;
    put_joint(1u, 1u, 1.5f, 1.5f, 0.0f);
    for (unsigned n = 0u; n < 2u; ++n) {
        knocked = hits_wall = true;
        run(1u);
        knocked = hits_wall = false;
        run(300u);
        CHECK(state().coconuts[1].phase == CUSTOM_COCONUT_LIES && hurt == 10u);
        CHECK(fabsf(state().coconuts[1].at[0] - 0.5f) < 0.01f);
    }
    return 0;
}

static CustomActors actors;
static int test_vendors(void)
{
    memset(&actors, 0, sizeof actors);
    actors.rig_count = 1u;
    actors.rigs[0] = (CustomActorRig){.parents = {-1, 0}, .binds = {{0}, {1.0f, 0.0f, 0.0f}}, .bone_count = 2u};
    actors.clip_count = 3u;
    /* 10 frames, a key at 0, 4, 8 and 9: the root goes 1 m up and turns a quarter about y. */
    for (unsigned c = 0u; c < 3u; ++c) {
        actors.clips[c] = (CustomActorClip){10u, 4u, actors.key_values, 2u};
        for (unsigned k = 0u; k < 4u; ++k) {
            const float part = k == 3u ? 1.0f : (float)k * 4.0f / 9.0f, half = part * 0.785398163f;
            int16_t *at = actors.keys + actors.key_values;
            at[1] = (int16_t)(part * 2048.0f);
            at[4] = (int16_t)(sinf(half) * 32767.0f);
            at[6] = (int16_t)(cosf(half) * 32767.0f);
            at[10] = 32767;
            actors.key_values += 11u;
        }
    }
    actors.reaction_count = 1u;
    actors.reactions[0] = (CustomActorAct){1u, 50u};
    actors.vendor_count = 1u;
    actors.vendors[0] = (CustomVendor){.idle = {0u, 5u}, .still = {2u, 5u}};
    CHECK(custom_actors_valid(&actors, 1u) && !custom_actors_valid(&actors, 0u));
    --actors.key_values;
    CHECK(!custom_actors_valid(&actors, 1u));
    ++actors.key_values;

    CustomActorPose pose;
    float rows[2][9], places[2][3];
    custom_actor_pose(&actors, 0u, 9.0f, &pose);
    custom_actor_bones(&actors.rigs[0], &pose, rows, places);
    CHECK(fabsf(places[1][0]) < 0.001f && fabsf(places[1][1] - 1.0f) < 0.001f && fabsf(places[1][2] + 1.0f) < 0.001f);
    const CustomActorPlay play = {0u, 0u, 8u, 0u, 2u, 0u};
    CHECK(custom_actor_frame(&actors.clips[0], &play) == 1u);

    fresh_guest();
    drawn = 0u;
    custom_stage_actors_reset(&actors, STAGE, 0u);
    CustomActorsState st;
    for (unsigned i = 0u; i < 100u; ++i) custom_stage_actors_update_and_draw(&actors, STAGE, 0u, 0u, 0u, 0u, NULL, 0u, false);
    memcpy(&st, guest_ram + WORK + CUSTOM_ACTOR_WORK_OFFSET, sizeof st);
    CHECK(drawn == 200u && st.vendors[0].play.clip != 1u);
    stall_broken = true;
    for (unsigned i = 0u; i < 40u; ++i) custom_stage_actors_update_and_draw(&actors, STAGE, 0u, 0u, 0u, 0u, NULL, 0u, false);
    memcpy(&st, guest_ram + WORK + CUSTOM_ACTOR_WORK_OFFSET, sizeof st);
    CHECK(st.vendors[0].play.clip == 1u);
    for (unsigned i = 0u; i < 20u; ++i) custom_stage_actors_update_and_draw(&actors, STAGE, 0u, 0u, 0u, 0u, NULL, 0u, false);
    memcpy(&st, guest_ram + WORK + CUSTOM_ACTOR_WORK_OFFSET, sizeof st);
    CHECK(st.vendors[0].play.clip != 1u);
    return 0;
}

static int test_crowds_and_hoppers(void)
{
    /* Clip 0: 4 frames at rest; clip 1: 6 frames in which the body goes 2 m along z. */
    fresh_guest();
    memset(&actors, 0, sizeof actors);
    actors.rig_count = 1u;
    actors.rigs[0] = (CustomActorRig){.parents = {-1}, .bone_count = 1u};
    actors.clip_count = 2u;
    actors.clips[0] = (CustomActorClip){4u, 3u, 0u, 1u};
    actors.clips[1] = (CustomActorClip){6u, 5u, 14u, 1u};
    actors.key_values = 28u;
    for (unsigned k = 0u; k < 4u; ++k) actors.keys[k * 7u + 6u] = 32767;
    actors.keys[23] = 2 * 2048;
    actors.crowd_count = 1u;
    CustomCrowd *c = &actors.crowds[0];
    *c = (CustomCrowd){.clips = {0u, 1u}, .clip_count = 2u, .count = 1u, .members = {{{1.0f, 0.0f, 0.0f}, 90.0f, 3u, 0}}};
    CHECK(custom_actors_valid(&actors, 0u));
    c->clips[1] = 2u;
    CHECK(!custom_actors_valid(&actors, 0u));
    c->clips[1] = 1u;
    unsigned frame;
    CHECK(custom_crowd_frame(&actors, c, &c->members[0], 0u, &frame) == 0u && frame == 3u);
    CHECK(custom_crowd_frame(&actors, c, &c->members[0], 6u, &frame) == 1u && frame == 5u);
    CHECK(custom_crowd_frame(&actors, c, &c->members[0], 7u, &frame) == 0u && frame == 0u);
    /* A quarter turned, the body goes along x. */
    const float half = 0.5f;
    custom_stage_actors_update_and_draw(&actors, STAGE, 0u, 0u, 0u, 6u, &half, 1u, false);
    CHECK(fabsf(drawn_at[0] - 3.0f) < 0.001f && fabsf(drawn_at[1] - 1.0f) < 0.001f && drawn_alpha == 0.5f);
    /* On an orbit of 2 m, 10 updates of 9 degrees on. */
    c->orbit[0] = 2.0f;
    c->spin = 9.0f;
    c->members[0] = (CustomCrowdMember){.phase = 0u, .fade = -1};
    custom_stage_actors_update_and_draw(&actors, STAGE, 0u, 0u, 0u, 10u, NULL, 0u, false);
    CHECK(fabsf(drawn_at[0]) < 0.001f && fabsf(drawn_at[2] + 2.0f) < 0.001f);
    drawn = 0u;
    skip_hidden_draw = true;
    custom_stage_actors_update_and_draw(&actors, STAGE, 0u, 0u, 0u, 10u, NULL, 0u, false);
    skip_hidden_draw = false;
    CHECK(drawn == 0u);

    /* The clip of the hop carries the body 2 m off; a turn about it, and a move at the end, bring it to the other perch. */
    actors.crowd_count = 0u;
    actors.hopper_count = 1u;
    CustomHopper *h = &actors.hoppers[0];
    *h = (CustomHopper){.fade = -1, .perches = {{.time = 3u}, {.pos = {2.0f, 0.0f, 2.0f}, .time = 9u, .step_count = 3u, .steps = {
        {.from = 0u, .to = 0u, .clip = 1}, {.from = 5u, .to = 5u, .clip = -1, .own = true, .turn = 90.0f},
        {.from = 6u, .to = 7u, .clip = -1, .move = {0.0f, 0.25f, 0.0f}}}}}};
    CHECK(custom_actors_valid(&actors, 0u));
    h->perches[1].steps[0].clip = 2;
    CHECK(!custom_actors_valid(&actors, 0u));
    h->perches[1].steps[0].clip = 1;
    CustomHopperState st = {0};
    const float gone[2][3] = {{9.0f, 0.0f, 9.0f}, {9.0f, 0.0f, 9.0f}}, by[2][3] = {{0.5f, 0.0f, 0.0f}, {9.0f, 0.0f, 9.0f}};
    for (unsigned i = 0u; i < 20u; ++i) custom_hopper_step(&actors, h, &st, gone);
    CHECK(!st.hops && st.perch == 0u);
    for (unsigned i = 0u; i < 6u; ++i) custom_hopper_step(&actors, h, &st, by);
    CHECK(st.hops && st.play.clip == 1u && fabsf(st.at[0] + 2.0f) < 0.001f && fabsf(st.at[2] - 2.0f) < 0.001f);
    for (unsigned i = 0u; i < 2u; ++i) custom_hopper_step(&actors, h, &st, by);
    CHECK(fabsf(st.at[1] - 0.5f) < 0.001f);
    custom_hopper_step(&actors, h, &st, by);
    CHECK(!st.hops && st.perch == 1u && st.at[0] == 2.0f && st.yaw == 0.0f);
    for (unsigned i = 0u; i < 20u; ++i) custom_hopper_step(&actors, h, &st, by); /* they still stand by its home */
    CHECK(st.perch == 1u);
    for (unsigned i = 0u; i < 20u; ++i) custom_hopper_step(&actors, h, &st, gone);
    CHECK(st.perch == 0u);
    return 0;
}

static int test_chickens_and_gulls(void)
{
    fresh_guest();
    memset(&actors, 0, sizeof actors);
    actors.rig_count = actors.clip_count = 1u;
    actors.rigs[0] = (CustomActorRig){.parents = {-1}, .bone_count = 1u};
    actors.clips[0] = (CustomActorClip){40u, 40u, 0u, 1u};
    actors.key_values = 14u;
    actors.keys[6] = actors.keys[13] = 32767;
    CustomChickens *c = &actors.chickens;
    c->count = 8u;
    for (unsigned i = 0u; i < 8u; ++i) c->homes[i][0] = 0.1f * (float)i;
    c->scatter[0] = 10.0f;
    c->scatter[2] = 5.0f;
    c->roam[2] = 10.0f;
    CHECK(custom_actors_valid(&actors, 1u) && !custom_actors_valid(&actors, 0u));
    const float far[3] = {500.0f, 0.0f, 500.0f};
    for (unsigned s = 0u; s < 2u; ++s) memcpy(guest_ram + SIDES + s * 0x94u + 4u, far, sizeof far);
    custom_stage_actors_reset(&actors, STAGE, 0u);
    CustomActorsState st;
    for (unsigned n = 0u; n < 6000u; ++n) {
        stall_broken = n >= 100u;
        custom_stage_actors_update_and_draw(&actors, STAGE, 0u, 0u, 0u, 0u, NULL, 0u, false);
        memcpy(&st, guest_ram + WORK + CUSTOM_ACTOR_WORK_OFFSET, sizeof st);
        for (unsigned i = 0u; i < 8u; ++i) {
            if (n == 99u) CHECK(st.chickens[i].at[0] == c->homes[i][0] && st.chickens[i].act == CUSTOM_CHICKEN_SITS);
            CHECK(fabsf(st.chickens[i].at[0]) < 40.0f && fabsf(st.chickens[i].at[2]) < 40.0f);
        }
        if (n == 180u) CHECK(st.chickens[0].at[0] > 1.0f);
    }

    /* They give way to a fighter. */
    CustomChickenState bird = {.act = CUSTOM_CHICKEN_IDLE, .out = 101u, .way = {1.0f, 0.0f}};
    const float near[2][3] = {{1.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 9.0f}}, none[2] = {0.0f, 0.0f};
    uint32_t seed = 5u;
    custom_chicken_step(&actors, &bird, &seed, none, near);
    CHECK(bird.act == CUSTOM_CHICKEN_FLEE && bird.goal[0] < -7.0f);

    const CustomGullFlock flock = {50u, {100.0f, -110.0f}, -1.455f, -2.8f, {50.0f, 95.0f}, {15.0f, 65.0f}, 34.0f};
    for (unsigned i = 0u; i < 50u; ++i) {
        float at[3], next[3];
        custom_gull_place(&flock, i, 1000.0f, at);
        custom_gull_place(&flock, i, 1001.0f, next);
        const float x = next[0] - at[0], z = next[2] - at[2], pace = sqrtf(x * x + z * z);
        CHECK(at[1] >= 14.0f && at[1] <= 66.0f && pace > 0.05f && pace < 0.8f);
    }
    return 0;
}

/* DOA4's street balloons hang 0.47 of their string down the wind, on average, and wander by about 0.05 of it. */
static int test_lean(void)
{
    const CustomBalloonGroup g = {.lift = 0.000195f, .drift = {0.000075f, 0.00006f}};
    for (unsigned i = 0u; i < 24u; ++i) {
        float sum[2] = {0.0f, 0.0f}, least = 9.0f, most = -9.0f, before[3], at[3];
        custom_balloon_lean(&g, i, 1.25f, 0u, before);
        for (unsigned t = 1u; t <= 3000u; ++t) {
            custom_balloon_lean(&g, i, 1.25f, t, at);
            CHECK(fabsf(sqrtf(at[0] * at[0] + at[1] * at[1] + at[2] * at[2]) - 1.25f) < 0.001f);
            CHECK(fabsf(at[0] - before[0]) < 0.01f && fabsf(at[2] - before[2]) < 0.01f);
            memcpy(before, at, sizeof before);
            sum[0] += at[0] / 1.25f;
            sum[1] += at[2] / 1.25f;
            least = fminf(least, at[0]);
            most = fmaxf(most, at[0]);
        }
        CHECK(hypotf(sum[0], sum[1]) > 0.4f * 3000.0f && hypotf(sum[0], sum[1]) < 0.5f * 3000.0f);
        CHECK(most - least > 0.15f && most - least < 0.3f);
    }
    return 0;
}

int main(void)
{
    if (test_balloons() || test_lean() || test_coconuts() || test_vendors() || test_crowds_and_hoppers() || test_chickens_and_gulls()) return 1;
    puts("custom stage loose and actors: ok");
    return 0;
}
