/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "custom_stage_props.h"
#include "custom_stage_sounds.h"
#include "kernel_abi.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static unsigned sounds_played;
void custom_stage_sounds_play_named(const char *name, const float pos[3])
{
    (void)pos;
    if (name[0] != '\0') ++sounds_played;
}

RecompRuntime recomp_runtime;
uint8_t *recomp_fast_ram;
static uint8_t guest_ram[0x01000000u];
static unsigned draw_count;

uint8_t *recomp_memory(uint32_t address, size_t size)
{
    (void)size;
    return guest_ram + address;
}

uint32_t *recomp_memory_u32_checked(uint32_t address) { return (uint32_t *)(void *)(guest_ram + address); }

void recomp_dispatch_indirect_site(uint32_t address, uint32_t saved_esp, const char *member, int line)
{
    (void)saved_esp;
    (void)member;
    (void)line;
    if (address == 0x00288aa0u || address == 0x00288e40u) ++draw_count;
}

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        if (!(cond)) {                                                                   \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);              \
            return 1;                                                                    \
        }                                                                                \
    } while (0)

static int test_swing_impulse_and_damping(void)
{
    CustomProp cfg = {0};
    cfg.kind = CUSTOM_PROP_SWING;
    cfg.axis = 0u;
    cfg.scale[0] = cfg.scale[1] = cfg.scale[2] = 1.0f;
    strcpy(cfg.rot_order, "xyz");
    cfg.impulse = 6.0f;
    cfg.stiffness = 0.04f;
    cfg.damping = 0.96f;
    cfg.max_angle = 30.0f;

    CustomPropItemState st = {0};
    custom_props_step_one(&cfg, &st, 1);
    CHECK(st.angle > 5.0f && st.angle < 6.5f);
    CHECK(st.rest > 0u);

    float peak = st.angle;
    bool crossed_zero = false;
    for (int i = 0; i < 300; ++i) {
        custom_props_step_one(&cfg, &st, 0);
        if (st.angle > peak) peak = st.angle;
        if (st.angle < 0.0f) crossed_zero = true;
    }
    CHECK(peak <= 30.0f && crossed_zero);
    CHECK(fabsf(st.angle) < 1.0f);
    return 0;
}

static int test_break_topple_and_slide(void)
{
    CustomProp cfg = {0};
    cfg.kind = CUSTOM_PROP_BREAK;
    cfg.axis = 0u;
    cfg.scale[0] = cfg.scale[1] = cfg.scale[2] = 1.0f;
    strcpy(cfg.rot_order, "xyz");
    cfg.fall_angle = 88.0f;
    cfg.fall_accel = 0.6f;
    cfg.fall_slide[2] = 0.5f;

    CustomPropItemState st = {0};
    custom_props_step_one(&cfg, &st, 0);
    CHECK(!st.broken && st.angle == 0.0f);

    custom_props_step_one(&cfg, &st, 1);
    CHECK(st.broken && st.angle > 0.0f);
    for (int i = 0; i < 60; ++i) custom_props_step_one(&cfg, &st, 0);
    CHECK(fabsf(st.angle - 88.0f) < 1.0f);

    float basis[9], offset[3];
    custom_props_transform(&cfg, &st, 0u, basis, offset);
    CHECK(fabsf(offset[2] - 0.5f) < 0.02f);
    return 0;
}

static int test_guest_ram_trigger_and_round_reset(void)
{
    memset(guest_ram, 0, sizeof guest_ram);
    recomp_runtime.registers.esp = 0x1000u;
    draw_count = 0u;
    *recomp_memory_u32(0x0087d094u) = 0x00400000u; /* slot 0 work buffer */
    *recomp_memory_u32(0x00300000u) = 0x00500000u; /* model 0 */
    *recomp_memory(0x00878394u, 1u) = 2u;          /* BATTLE_PHASE = fighting */
    *recomp_memory(0x0087ae30u + 0x20u, 1u) = 1u;  /* side 0 active */
    const float pos[3] = {3.6f, 0.0f, 2.0f};
    memcpy(recomp_memory(0x0087ae30u + 0x04u, 12u), pos, 12u);

    CustomProps props = {0};
    props.count = 1u;
    CustomProp *p = &props.items[0];
    p->kind = CUSTOM_PROP_BREAK;
    p->models[0] = 0u;
    p->model_count = 1u;
    p->scale[0] = p->scale[1] = p->scale[2] = 1.0f;
    strcpy(p->rot_order, "xyz");
    p->trigger_pos[0] = 3.74f;
    p->trigger_pos[2] = 2.10f;
    p->trigger_radius = 1.0f;
    p->fall_angle = 88.0f;
    p->fall_accel = 0.8f;
    p->fade = -1;

    custom_stage_props_reset(&props, 66u, 0u);
    /* First update initializes prev_valid without breaking. */
    custom_stage_props_update_and_draw(&props, 66u, 0u, 0x00300000u, 1u, 1u, NULL, 0u, false);
    CustomPropState st;
    memcpy(&st, recomp_memory(0x00400000u + CUSTOM_PROP_WORK_OFFSET, sizeof st), sizeof st);
    CHECK(st.items[0].broken == 0u && draw_count == 1u);

    /* Fighter takes a hit near the panel -> panel breaks. */
    *recomp_memory(0x0087ae30u + 0x4fu, 1u) = 1u;
    custom_stage_props_update_and_draw(&props, 66u, 0u, 0x00300000u, 1u, 2u, NULL, 0u, false);
    memcpy(&st, recomp_memory(0x00400000u + CUSTOM_PROP_WORK_OFFSET, sizeof st), sizeof st);
    CHECK(st.items[0].broken == 1u && draw_count == 2u);

    /* Next round starts (phase leaves 2, returns to 2) -> panel resets upright. */
    *recomp_memory(0x00878394u, 1u) = 1u;
    custom_stage_props_update_and_draw(&props, 66u, 0u, 0x00300000u, 1u, 3u, NULL, 0u, false);
    *recomp_memory(0x00878394u, 1u) = 2u;
    *recomp_memory(0x0087ae30u + 0x4fu, 1u) = 0u;
    custom_stage_props_update_and_draw(&props, 66u, 0u, 0x00300000u, 1u, 4u, NULL, 0u, false);
    memcpy(&st, recomp_memory(0x00400000u + CUSTOM_PROP_WORK_OFFSET, sizeof st), sizeof st);
    CHECK(st.items[0].broken == 0u);
    return 0;
}

static int test_wall_prop_opens_and_closes(void)
{
    memset(guest_ram, 0, sizeof guest_ram);
    recomp_runtime.registers.esp = 0x1000u;
    *recomp_memory_u32(0x0087d094u) = 0x00400000u; /* slot 0 work buffer */
    *recomp_memory_u32(0x00300000u) = 0x00500000u; /* model 0 */
    *recomp_memory(0x00878394u, 1u) = 2u;          /* BATTLE_PHASE = fighting */
    *recomp_memory(0x0087ae30u + 0x20u, 1u) = 1u;  /* side 0 active */
    *recomp_memory_u32(0x00e0d65cu) = 3u;          /* walls */
    *recomp_memory_u32(0x00e0d664u) = 0x00600000u;
    uint8_t *const first = recomp_memory(0x00600000u + 6u, 1u);
    first[0] = 0x12u;
    first[8] = first[16] = 0x11u;

    CustomProps props = {0};
    props.count = 2u;
    for (unsigned i = 0u; i < 2u; ++i) {
        CustomProp *p = &props.items[i];
        p->kind = CUSTOM_PROP_BREAK;
        p->model_count = 1u;
        p->scale[0] = p->scale[1] = p->scale[2] = 1.0f;
        strcpy(p->rot_order, "xyz");
        p->trigger_pos[0] = i == 0u ? 0.0f : 9.0f; /* the second goes with the first */
        p->trigger_pos[2] = 5.0f;
        p->trigger_radius = 0.9f;
        p->trigger_half = 0.75f;
        p->fall_angle = 88.0f;
        p->fall_accel = 0.8f;
        p->fall_slide[2] = 0.5f;
        p->fall_drop = 0.1f;
        p->wall_first = 1u;
        p->wall_count = 2u;
        p->wall_type = 0x11u;
        p->fade = -1;
    }
    float *const pos = (float *)(void *)recomp_memory(0x0087ae30u + 4u, 12u);
    CustomPropState st;
    custom_stage_props_reset(&props, 66u, 0u);

    /* Walking into it does nothing. */
    for (unsigned i = 0u; i < 3u; ++i) {
        pos[2] = 5.8f - 0.1f * (float)i;
        custom_stage_props_update_and_draw(&props, 66u, 0u, 0x00300000u, 1u, i, NULL, 0u, false);
    }
    CHECK(first[8] == 0x11u);

    /* Knocked along it: nothing. Knocked into it from +z: both fall toward -z and the wall opens. */
    *recomp_memory(0x0087ae30u + 0x37u, 1u) = 9u;
    pos[0] = 0.2f;
    custom_stage_props_update_and_draw(&props, 66u, 0u, 0x00300000u, 1u, 3u, NULL, 0u, false);
    CHECK(first[8] == 0x11u);
    pos[2] = 5.5f;
    for (unsigned i = 0u; i < 60u; ++i)
        custom_stage_props_update_and_draw(&props, 66u, 0u, 0x00300000u, 1u, 4u + i, NULL, 0u, false);
    memcpy(&st, recomp_memory(0x00400000u + CUSTOM_PROP_WORK_OFFSET, sizeof st), sizeof st);
    CHECK(st.items[0].broken && st.items[1].broken && fabsf(st.items[0].angle + 88.0f) < 1.0f);
    CHECK(first[0] == 0x12u && first[8] == 0u && first[16] == 0u);
    float basis[9], offset[3];
    custom_props_transform(&props.items[0], &st.items[0], 0u, basis, offset);
    CHECK(fabsf(offset[2] + 0.5f) < 0.02f && offset[1] == 0.0f);
    st.items[0].dir = 1;
    custom_props_transform(&props.items[0], &st.items[0], 0u, basis, offset);
    CHECK(fabsf(offset[1] + 0.1f) < 0.01f);

    /* The next round stands them up again. */
    *recomp_memory(0x0087ae30u + 0x37u, 1u) = 0u;
    *recomp_memory(0x00878394u, 1u) = 1u;
    custom_stage_props_update_and_draw(&props, 66u, 0u, 0x00300000u, 1u, 64u, NULL, 0u, false);
    *recomp_memory(0x00878394u, 1u) = 2u;
    custom_stage_props_update_and_draw(&props, 66u, 0u, 0x00300000u, 1u, 65u, NULL, 0u, false);
    CHECK(first[0] == 0x12u && first[8] == 0x11u && first[16] == 0x11u);
    return 0;
}

static float flat_floor(float x, float z)
{
    (void)x;
    (void)z;
    return -2.0f;
}

static int test_shards_land_and_lie_flat(void)
{
    CustomPropItemState st = {.hit_count = 1u, .hits = {{.seed = 77u}}};
    static CustomPropShard shards[34];
    for (unsigned i = 0u; i < 34u; ++i)
        shards[i] = (CustomPropShard){.pos = {0.0f, 0.5f, 0.0f}, .turn = {0.7071f, 0.0f, 0.0f, 0.7071f},
            .launch = {0.02f, 0.03f, 0.0f}, .spread = {0.02f, 0.02f, 0.02f}, .bounce = 0.3f};
    for (unsigned i = 0u; i < 32u; ++i) {
        float at[3], basis[9], alpha, last[3] = {0.0f, 1.5f, 0.0f};
        for (st.hits[0].age = 0u; st.hits[0].age < 600u; ++st.hits[0].age) {
            CHECK(custom_props_shard(&st, shards, i, CUSTOM_PROP_SHARD_LIFE, flat_floor, at, basis, &alpha));
            CHECK(at[1] >= -2.001f && fabsf(at[0] - last[0]) < 0.1f && fabsf(at[1] - last[1]) < 0.25f);
            CHECK(st.hits[0].age != 0u || basis[5] > 0.99f);
            memcpy(last, at, sizeof last);
        }
        CHECK(at[0] > 0.5f && fabsf(at[1] + 2.0f) < 0.001f && fabsf(basis[4] - 1.0f) < 0.001f && alpha == 1.0f);
        st.hits[0].age = CUSTOM_PROP_SHARD_LIFE;
        CHECK(!custom_props_shard(&st, shards, i, CUSTOM_PROP_SHARD_LIFE, flat_floor, at, basis, &alpha));
    }

    /* A bottle is one thing until it lands, and its parts from there on. */
    shards[32].breaks = true;
    shards[33].parent = 33u;
    float at[3], basis[9], alpha;
    const float lands = custom_props_shard_lands(&st, shards, 32u, flat_floor, at);
    CHECK(lands > 20.0f && lands < 120.0f && at[1] == -2.0f);
    st.hits[0].age = (uint32_t)lands;
    CHECK(custom_props_shard(&st, shards, 32u, 1800u, flat_floor, at, basis, &alpha));
    CHECK(!custom_props_shard(&st, shards, 33u, 1800u, flat_floor, at, basis, &alpha));
    st.hits[0].age += 2u;
    CHECK(!custom_props_shard(&st, shards, 32u, 1800u, flat_floor, at, basis, &alpha));
    CHECK(custom_props_shard(&st, shards, 33u, 1800u, flat_floor, at, basis, &alpha));

    /* Of a cart's goods most of those near the hit fly off, and most of the others stay. */
    unsigned stay = 0u;
    for (unsigned i = 0u; i < 32u; ++i) shards[i].stays = true;
    for (unsigned i = 0u; i < 32u; ++i) stay += custom_props_shard_stays(&st, shards, i);
    CHECK(stay > 0u && stay < 16u);
    st.hits[0].at[0] = 5.0f;
    stay = 0u;
    for (unsigned i = 0u; i < 32u; ++i) stay += custom_props_shard_stays(&st, shards, i);
    CHECK(stay > 16u && stay < 32u);
    /* Another hit near them throws off most of the rest, and the first ones fly on. */
    CustomPropItemState again = st;
    custom_props_hit(&again, 99u, (const float[2]){0.0f, 0.0f});
    unsigned left = 0u;
    for (unsigned i = 0u; i < 32u; ++i) {
        left += custom_props_shard_stays(&again, shards, i);
        if (custom_props_shard_stays(&st, shards, i)) continue;
        float then[3], now[3];
        CHECK(custom_props_shard_lands(&st, shards, i, flat_floor, then) == custom_props_shard_lands(&again, shards, i, flat_floor, now) &&
            then[0] == now[0]);
    }
    CHECK(left * 2u < stay);

    const float feet[2] = {1.0f, 1.0f};
    float lift;
    custom_props_rock(1.0f, -20.0f, 5.0f, feet, basis, &lift);
    CHECK(lift == 0.0f && basis[0] == 1.0f && basis[4] == 1.0f);
    return 0;
}

static int test_view(void)
{
    memset(guest_ram, 0, sizeof guest_ram);
    const float ahead[3] = {0.0f, 0.0f, 9.0f}, behind[3] = {0.0f, 0.0f, -9.0f}, aside[3] = {30.0f, 0.0f, 9.0f}, edge[3] = {9.0f, 0.0f, 9.0f};
    CHECK(custom_stage_in_view(behind, 1.0f)); /* no camera yet */
    const float one = 1.0f, half = 0.7071f;
    memcpy(recomp_memory(0x00877ef4u, 4u), &one, 4u); /* it looks along z */
    memcpy(recomp_memory(0x0087d228u, 4u), &half, 4u);
    CHECK(custom_stage_in_view(ahead, 1.0f) && custom_stage_in_view(edge, 1.0f));
    CHECK(!custom_stage_in_view(behind, 1.0f) && !custom_stage_in_view(aside, 1.0f));
    CHECK(custom_stage_camera_near(behind, 1000.0f) && !custom_stage_camera_near(behind, 0.0f));
    return 0;
}

static int test_shatter_prop_stays_broken_for_the_match(void)
{
    memset(guest_ram, 0, sizeof guest_ram);
    recomp_runtime.registers.esp = 0x1000u;
    *recomp_memory_u32(0x0087d094u) = 0x00400000u; /* slot 0 work buffer */
    for (unsigned i = 0u; i < 4u; ++i) *recomp_memory_u32(0x00300000u + 4u * i) = 0x00500000u;
    uint8_t *const phase = recomp_memory(0x00878394u, 1u), *const round = recomp_memory(0x0087ad68u, 1u);
    *phase = 2u;
    *recomp_memory(0x0087ae30u + 0x20u, 1u) = 1u; /* side 0 active */
    *recomp_memory(0x0087ae30u + 0x37u, 1u) = 9u; /* knocked back */
    *recomp_memory_u32(0x00e0d65cu) = 1u;
    *recomp_memory_u32(0x00e0d660u) = 0x00610000u;
    *recomp_memory_u32(0x00e0d664u) = 0x00600000u;
    const float ends[2][3] = {{0.0f, 9.0f, 0.0f}, {2.0f, 9.0f, 2.0f}}; /* a slanted front */
    memcpy(recomp_memory(0x00610000u, sizeof ends), ends, sizeof ends);
    const uint16_t wall[4] = {0u, 1u, 0u, 0x12u};
    memcpy(recomp_memory(0x00600000u, sizeof wall), wall, sizeof wall);
    const uint8_t *const type = recomp_memory(0x00600000u + 6u, 1u);

    static CustomProps props;
    memset(&props, 0, sizeof props);
    props.count = 1u;
    CustomProp *p = &props.items[0];
    p->kind = CUSTOM_PROP_SHATTER;
    p->model_count = 1u;
    p->broken_count = 2u;
    p->broken_models[0] = 1u;
    p->broken_models[1] = 2u;
    p->scale[0] = p->scale[1] = p->scale[2] = 1.0f;
    strcpy(p->rot_order, "xyz");
    p->trigger_radius = 0.8f;
    p->wall_count = 1u;
    p->wall_type = 0x12u;
    p->fade = -1;
    p->shard_count = 3u;
    p->shard_life = 60u;
    strcpy(p->sound, "cart");
    for (unsigned i = 0u; i < 3u; ++i) props.shards[i] = (CustomPropShard){.model = 3u, .turn = {0.0f, 0.0f, 0.0f, 1.0f}};
    props.shard_count = 3u;

    float *const pos = (float *)(void *)recomp_memory(0x0087ae30u + 4u, 12u);
    pos[0] = 2.0f;
    custom_stage_props_reset(&props, 66u, 0u);
    /* Along the front: nothing. */
    for (unsigned i = 0u; i < 3u; ++i) {
        pos[0] += 0.05f;
        pos[2] += 0.05f;
        draw_count = 0u;
        custom_stage_props_update_and_draw(&props, 66u, 0u, 0x00300000u, 4u, i, NULL, 0u, false);
        CHECK(*type == 0x12u && draw_count == 1u);
    }
    pos[0] = 1.4f;
    pos[2] = 0.9f;
    custom_stage_props_update_and_draw(&props, 66u, 0u, 0x00300000u, 4u, 3u, NULL, 0u, false);
    pos[0] -= 0.1f;
    pos[2] += 0.1f;
    draw_count = 0u;
    custom_stage_props_update_and_draw(&props, 66u, 0u, 0x00300000u, 4u, 4u, NULL, 0u, false);
    CHECK(*type == 0u && draw_count == 2u + 3u);
    /* While it hides a fighter, what it lost still shows, but not what still lies on it. */
    const CustomPropState *const state = (const CustomPropState *)(const void *)recomp_memory(
        *recomp_memory_u32(0x0087d094u) + CUSTOM_PROP_WORK_OFFSET, sizeof *state);
    const float hidden[1] = {0.0f};
    unsigned flying = 0u;
    for (unsigned i = 0u; i < 3u; ++i) {
        props.shards[i].stays = true;
        props.shards[i].pos[0] = i == 0u ? 0.0f : 50.0f;
        flying += !custom_props_shard_stays(&state->items[0], props.shards, i);
    }
    CHECK(flying < 3u);
    p->fade = 0;
    draw_count = 0u;
    custom_stage_props_update_and_draw(&props, 66u, 0u, 0x00300000u, 4u, 4u, hidden, 1u, true);
    CHECK(draw_count == flying);
    p->fade = -1;
    memset(props.shards, 0, sizeof props.shards);
    for (unsigned i = 0u; i < 3u; ++i) props.shards[i] = (CustomPropShard){.model = 3u, .turn = {0.0f, 0.0f, 0.0f, 1.0f}};

    /* It stays through the next round, and stands again in the next match. */
    *recomp_memory(0x0087ae30u + 0x37u, 1u) = 0u;
    *phase = 1u;
    custom_stage_props_update_and_draw(&props, 66u, 0u, 0x00300000u, 4u, 5u, NULL, 0u, false);
    *round = 1u;
    *phase = 2u;
    custom_stage_props_update_and_draw(&props, 66u, 0u, 0x00300000u, 4u, 6u, NULL, 0u, false);
    CHECK(*type == 0u && sounds_played == 1u);
    /* A cart can be hit again, once each time that a fighter is knocked about. */
    *recomp_memory(0x0087ae30u + 0x37u, 1u) = 9u;
    for (unsigned cart = 0u; cart < 2u; ++cart)
        for (unsigned i = 0u; i < 2u; ++i) {
            p->max_angle = cart != 0u ? 20.0f : 0.0f;
            pos[0] -= 0.03f;
            pos[2] += 0.03f;
            custom_stage_props_update_and_draw(&props, 66u, 0u, 0x00300000u, 4u, 7u, NULL, 0u, false);
            CHECK(sounds_played == 1u + cart);
        }
    *phase = 1u;
    *round = 0u;
    custom_stage_props_update_and_draw(&props, 66u, 0u, 0x00300000u, 4u, 7u, NULL, 0u, false);
    CHECK(*type == 0x12u);
    return 0;
}

static int test_door_turns_with_the_area(void)
{
    CustomProp door = {.kind = CUSTOM_PROP_DOOR, .pos = {2.0f, 0.0f, -8.0f}, .turn_count = 3u, .turn = {60.0f, 120.0f, 180.0f}};
    CustomPropItemState st = {0};
    const float left[3] = {1.0f, 0.0f, -7.0f}, right[3] = {3.0f, 0.0f, -7.0f};
    custom_props_step_door(&door, &st, 0u, true, left);
    CHECK(st.angle == 0.0f);
    /* Half a turn away from the fighter who went through, and it rests there. */
    float seen[4];
    for (unsigned i = 0u; i < 4u; ++i) {
        custom_props_step_door(&door, &st, 1u, true, left);
        seen[i] = st.angle;
    }
    CHECK(fabsf(seen[0]) == 60.0f && seen[1] == 2.0f * seen[0] && fabsf(seen[2]) == 180.0f && seen[3] == 180.0f);
    /* Back from there, the other way for one on the other side. */
    custom_props_step_door(&door, &st, 0u, true, right);
    CHECK(st.angle == 180.0f - seen[0]);
    /* A round that begins elsewhere finds it turned. */
    custom_props_step_door(&door, &st, 1u, false, left);
    CHECK(st.angle == 180.0f && st.age == 0u);
    return 0;
}

int main(void)
{
    if (test_swing_impulse_and_damping() != 0) return 1;
    if (test_break_topple_and_slide() != 0) return 1;
    if (test_guest_ram_trigger_and_round_reset() != 0) return 1;
    if (test_wall_prop_opens_and_closes() != 0) return 1;
    if (test_shards_land_and_lie_flat() != 0) return 1;
    if (test_view() != 0) return 1;
    if (test_door_turns_with_the_area() != 0) return 1;
    if (test_shatter_prop_stays_broken_for_the_match() != 0) return 1;
    printf("custom_stage_props_test: OK\n");
    return 0;
}
