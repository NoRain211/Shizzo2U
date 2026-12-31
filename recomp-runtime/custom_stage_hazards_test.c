/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "custom_stage_hazards.h"
#include "kernel_abi.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)
#define NEAR(a, b) (fabsf((float)(a) - (float)(b)) < 1e-4f)

RecompRuntime recomp_runtime;
uint8_t *recomp_fast_ram;

typedef struct Region { uint32_t base, size; uint8_t *data; } Region;
static Region regions[] = {
    {0x00000f00u, 0x200u, NULL},   /* stack */
    {0x00400000u, 0x14000u, NULL}, /* slot 0 work buffer */
    {0x0087d08cu, 40u, NULL},      /* slot buffers */
    {0x0087ae74u, 0x95u, NULL},    /* the fighters' wall states */
    {0x008793f0u, 0x400u, NULL},   /* the fighters' bones */
    {0x0087ad6cu, 4u, NULL},       /* eye x */
    {0x0087ae20u, 4u, NULL},       /* eye y */
    {0x008783e8u, 4u, NULL},       /* eye z */
    {0x00877ea4u, 4u, NULL},       /* camera yaw */
    {0x0087cfacu, 4u, NULL},       /* camera pitch */
    {0x00ea6080u, 0x40u, NULL},    /* current matrix */
    {0x00300000u, 0x100u, NULL},   /* model pointers */
};
enum { REGION_COUNT = sizeof regions / sizeof regions[0] };

uint8_t *recomp_memory(uint32_t address, size_t width)
{
    for (unsigned i = 0u; i < REGION_COUNT; ++i)
        if (address >= regions[i].base && address - regions[i].base + width <= regions[i].size)
            return regions[i].data + (address - regions[i].base);
    fprintf(stderr, "unmapped guest access 0x%08x (%u bytes)\n", (unsigned)address, (unsigned)width);
    abort();
}

uint32_t *recomp_memory_u32_checked(uint32_t address) { return (uint32_t *)(void *)recomp_memory(address, 4u); }

static const char *last_sound = "";
static unsigned sound_count;
void custom_stage_sounds_play_named(const char *name, const float pos[3])
{
    (void)pos;
    last_sound = name;
    ++sound_count;
}

static uint32_t called[4096], call_count;
void recomp_dispatch_indirect_site(uint32_t guest_address, uint32_t saved_esp, const char *member, int line)
{
    (void)saved_esp;
    (void)member;
    (void)line;
    if (call_count < 4096u) called[call_count++] = guest_address;
}

static unsigned count_calls(uint32_t address)
{
    unsigned n = 0u;
    for (unsigned i = 0u; i < call_count; ++i) n += called[i] == address;
    return n;
}

/* Two gaps: one at x -6..-4, one at x 4..6, pins 2.05..2.65 m up. */
static void make_arcs(CustomArcs *arcs)
{
    custom_ribbons_config_defaults(arcs);
    arcs->enabled = true;
    arcs->orb_model = 8;
    for (unsigned i = 0u; i < 4u; ++i) {
        arcs->thin_models[i] = 9u + i;
        arcs->thick_models[i] = 13u + i;
    }
    arcs->gap_count = 2u;
    for (unsigned g = 0u; g < 2u; ++g)
        for (unsigned r = 0u; r < 3u; ++r) {
            const float x = g == 0u ? -6.0f : 4.0f;
            arcs->gaps[g].pins[r][0] = x;
            arcs->gaps[g].pins[r + 3u][0] = x + 2.0f;
            arcs->gaps[g].pins[r][1] = arcs->gaps[g].pins[r + 3u][1] = 2.05f + 0.3f * (float)r;
        }
}

static void test_pure(void)
{
    CustomElectrocution e;
    custom_electrocution_defaults(&e);
    e.enabled = true;
    CHECK(e.arcs == 10u && e.segments == 6u && e.life == 45 && NEAR(e.width, 0.275f) && NEAR(e.jitter, 0.075f));
    CHECK(e.bone_count == 14u && e.bones[0] == 5u && e.bones[13] == 1u);

    CustomArcs arcs;
    make_arcs(&arcs);
    const float right[3] = {4.5f, 1.0f, 0.5f}, left[3] = {-5.0f, 1.0f, 0.0f};
    CHECK(custom_hazards_nearest_gap(&arcs, right) == 1u && custom_hazards_nearest_gap(&arcs, left) == 0u);

    static float bones[CUSTOM_SHOCK_FIGHTERS][CUSTOM_SHOCK_BONE_MAX][3];
    for (unsigned b = 0u; b < CUSTOM_SHOCK_BONE_MAX; ++b) {
        bones[0][b][0] = 4.8f;
        bones[0][b][1] = 1.0f + 0.05f * (float)b;
        bones[1][b][0] = -4.8f;
    }
    CustomShockState st, twin;
    custom_hazards_state_init(&st, 66u);
    custom_hazards_state_init(&twin, 66u);
    const uint8_t hit[2] = {CUSTOM_SHOCK_DANGER_STATE, 1u}, clear[2] = {1u, 1u};
    CHECK(custom_hazards_step(&e, &arcs, &st, hit, bones) == 1u << 1); /* fighter 0, at gap 1, sparks there */
    custom_hazards_step(&e, &arcs, &twin, hit, bones);
    CHECK(memcmp(&st, &twin, sizeof st) == 0); /* rollback replays the same arcs */

    const CustomShockFighter *shocked = &st.fighters[0];
    CHECK(shocked->glow_life == 45 && st.fighters[1].glow_life == -1);
    for (unsigned k = 0u; k < CUSTOM_SHOCK_ARC_MAX; ++k) {
        const CustomShockArc *a = &shocked->arcs[k];
        if (k >= 10u) {
            CHECK(a->life == -1);
            continue;
        }
        const unsigned row = (k / 2u) % 3u;
        CHECK(a->life == 45 && a->gap == 1u && a->pin == ((k & 1u) ? row : row + 3u));
        bool known = false;
        for (unsigned i = 0u; i < e.bone_count; ++i) known = known || a->bone == e.bones[i];
        CHECK(known);
        CHECK(a->rise[0] >= (k < 4u ? -1.2f : -0.8f) && a->rise[0] <= (k < 4u ? 0.8f : 0.4f));
        CHECK(st.fighters[1].arcs[k].life == -1);
    }

    /* While the hit lasts nothing is refilled early; after it, all fade out. */
    custom_hazards_step(&e, &arcs, &st, hit, bones);
    CHECK(shocked->arcs[0].life == 44 && shocked->glow_life == 45);
    CHECK(custom_hazards_step(&e, &arcs, &st, clear, bones) == 0u);
    for (unsigned i = 0u; i < 43u; ++i) custom_hazards_step(&e, &arcs, &st, clear, bones);
    CHECK(shocked->arcs[0].life == 0 && shocked->glow_life == 1);
    custom_hazards_step(&e, &arcs, &st, clear, bones);
    CHECK(shocked->arcs[0].life == -1 && shocked->arcs[9].life == -1);

    CustomShockArc a = {0};
    a.rise[0] = 0.5f;
    a.rise[1] = -0.25f;
    const float body[3] = {0.0f, 1.0f, 0.0f}, pin[3] = {3.0f, 4.0f, 0.0f};
    float p[4][3];
    custom_hazards_arc_points(&a, body, pin, p);
    CHECK(NEAR(p[0][0], 0.0f) && NEAR(p[3][1], 4.0f));
    CHECK(NEAR(p[1][0], 0.99f) && NEAR(p[1][1], 1.0f + 0.99f + 0.5f));
    CHECK(NEAR(p[2][0], 2.01f) && NEAR(p[2][1], 4.0f - 0.99f - 0.25f));
}

static void test_guest(void)
{
    for (unsigned i = 0u; i < REGION_COUNT; ++i) memset(regions[i].data, 0, regions[i].size);
    recomp_runtime.registers.esp = 0x00001000u;
    *recomp_memory_u32(0x0087d094u) = 0x00400000u;
    const float eye_z = 12.0f, bone_x[2] = {4.8f, -4.8f};
    memcpy(recomp_memory(0x008783e8u, 4u), &eye_z, 4u);
    for (unsigned f = 0u; f < 2u; ++f)
        for (unsigned b = 0u; b < CUSTOM_SHOCK_BONE_MAX; ++b)
            memcpy(recomp_memory(0x008793f0u + f * 0x200u + b * 16u, 4u), &bone_x[f], 4u);
    for (uint32_t m = 8u; m <= 16u; ++m) *recomp_memory_u32(0x00300000u + m * 4u) = 0x00900000u + m * 0x100u;

    CustomElectrocution e;
    custom_electrocution_defaults(&e);
    e.enabled = true;
    CustomArcs arcs;
    make_arcs(&arcs);
    custom_stage_hazards_reset(&e, 66u, 0u);

    /* No hit: nothing drawn, no blend change. */
    call_count = 0u;
    custom_stage_hazards_update_and_draw(&e, &arcs, 66u, 0u, 0x00300000u, 20u, false);
    CHECK(call_count == 0u);

    /* Fighter 1's wall state 4: ten arcs of six segments and two orbs, and the glow. */
    *recomp_memory(0x0087ae74u + 0x94u, 1u) = CUSTOM_SHOCK_DANGER_STATE;
    call_count = 0u;
    custom_stage_hazards_update_and_draw(&e, &arcs, 66u, 0u, 0x00300000u, 20u, false);
    CHECK(count_calls(0x00289980u) == 2u);
    CHECK(count_calls(0x002890f0u) == 10u * (6u + 2u) + 1u);
    CustomShockState st;
    memcpy(&st, recomp_memory(0x00400000u + CUSTOM_SHOCK_WORK_OFFSET, sizeof st), sizeof st);
    CHECK(st.fighters[1].arcs[0].life == 45 && st.fighters[0].arcs[0].life == -1);
    CHECK(st.fighters[1].arcs[0].gap == 0u); /* fighter 1's bones, read at its 0x200 stride, sit at x -4.8 */

    /* Suspended: drawn, not stepped. */
    *recomp_memory(0x0087ae74u + 0x94u, 1u) = 1u;
    custom_stage_hazards_update_and_draw(&e, &arcs, 66u, 0u, 0x00300000u, 20u, true);
    memcpy(&st, recomp_memory(0x00400000u + CUSTOM_SHOCK_WORK_OFFSET, sizeof st), sizeof st);
    CHECK(st.fighters[1].arcs[0].life == 45);

    /* Disabled: untouched. */
    e.enabled = false;
    call_count = 0u;
    custom_stage_hazards_update_and_draw(&e, &arcs, 66u, 0u, 0x00300000u, 20u, false);
    CHECK(call_count == 0u);
}

static void test_burst(void)
{
    for (unsigned i = 0u; i < REGION_COUNT; ++i) memset(regions[i].data, 0, regions[i].size);
    recomp_runtime.registers.esp = 0x00001000u;
    *recomp_memory_u32(0x0087d094u) = 0x00400000u;
    for (uint32_t m = 1u; m <= 3u; ++m) *recomp_memory_u32(0x00300000u + m * 4u) = 0x00900000u + m * 0x100u;
    const float bone[3] = {0.0f, 2.0f, -5.0f};
    memcpy(recomp_memory(0x008793f0u, 12u), bone, 12u);
    const CustomWallBurst b = {.enabled = true, .flash_model = 1u, .arc_models = {2u}, .arc_count = 1u,
        .shard_models = {3u}, .shard_model_count = 1u, .shards = 10u};
    custom_stage_burst_reset(&b, 66u, 0u);

    call_count = 0u;
    custom_stage_burst_update_and_draw(&b, 66u, 0u, 0x00300000u, 4u, false);
    CHECK(call_count == 0u && custom_stage_burst_projector_alpha(&b, 66u, 0u) == 1.0f);

    /* The hit starts it once, however long the wall state lasts. */
    *recomp_memory(0x0087ae74u, 1u) = CUSTOM_SHOCK_DANGER_STATE;
    custom_stage_burst_update_and_draw(&b, 66u, 0u, 0x00300000u, 4u, false);
    CHECK(count_calls(0x002890f0u) == 2u + 10u && count_calls(0x00289980u) == 2u);
    CustomBurstState st;
    memcpy(&st, recomp_memory(0x00400000u + CUSTOM_BURST_WORK_OFFSET, sizeof st), sizeof st);
    CHECK(st.bursts[0].age == 0 && st.bursts[1].age == -1 && NEAR(st.bursts[0].out[1], -1.0f));
    CHECK(sound_count == 1u && strcmp(last_sound, "wall_burst") == 0 && custom_stage_burst_projector_alpha(&b, 66u, 0u) == 0.0f);
    for (unsigned i = 0u; i < 20u; ++i) custom_stage_burst_update_and_draw(&b, 66u, 0u, 0x00300000u, 4u, false);
    call_count = 0u;
    custom_stage_burst_update_and_draw(&b, 66u, 0u, 0x00300000u, 4u, true);
    CHECK(count_calls(0x002890f0u) == 1u + 10u); /* the flash is over */
    CHECK(NEAR(custom_stage_burst_projector_alpha(&b, 66u, 0u), 10.0f / 15.0f));
    for (unsigned i = 0u; i < 80u; ++i) custom_stage_burst_update_and_draw(&b, 66u, 0u, 0x00300000u, 4u, false);
    call_count = 0u;
    custom_stage_burst_update_and_draw(&b, 66u, 0u, 0x00300000u, 4u, false);
    CHECK(call_count == 0u);

    /* The glass flies to the stage's middle and stays above the floor. */
    for (unsigned i = 0u; i < 96u; ++i)
        for (int32_t age = 0; age < 90; ++age) {
            float at[3], basis[9], alpha;
            if (!custom_burst_shard(5u, i, age, st.bursts[0].pos, st.bursts[0].out, at, basis, &alpha)) break;
            CHECK(at[1] >= 1.0f && at[2] >= st.bursts[0].pos[2] && at[2] < 0.0f && alpha > 0.0f && alpha <= 1.0f);
        }

    /* A slam on the danger floor: the discs lie flat under the fighter and the glass flies every way. */
    custom_stage_burst_hit(&b, 66u, 0u, 1u, CUSTOM_BURST_FLOOR);
    custom_stage_burst_update_and_draw(&b, 66u, 0u, 0x00300000u, 4u, true); /* a pause keeps it for later */
    CHECK(sound_count == 1u);
    call_count = 0u;
    custom_stage_burst_update_and_draw(&b, 66u, 0u, 0x00300000u, 4u, false);
    memcpy(&st, recomp_memory(0x00400000u + CUSTOM_BURST_WORK_OFFSET, sizeof st), sizeof st);
    CHECK(count_calls(0x002890f0u) == 2u + 10u && sound_count == 2u && strcmp(last_sound, "floor_burst") == 0);
    CHECK(st.bursts[3].age == 0 && st.bursts[3].pos[1] < 1.1f && st.bursts[3].out[0] == 0.0f && st.bursts[3].out[1] == 0.0f);
    CHECK(st.hits[1] == 0u && st.bursts[1].age == -1);
    CHECK(custom_stage_burst_floor_age(&b, 66u, 0u) == 0 && custom_stage_burst_floor_age(&b, 67u, 0u) == -1);
    unsigned left = 0u, right = 0u;
    for (unsigned i = 0u; i < 96u; ++i) {
        float at[3], basis[9], alpha;
        CHECK(custom_burst_shard(5u, i, 20, st.bursts[3].pos, st.bursts[3].out, at, basis, &alpha) && at[1] >= 1.0f);
        ++*(at[0] < st.bursts[3].pos[0] ? &left : &right);
    }
    CHECK(left > 24u && right > 24u);
}

int main(void)
{
    for (unsigned i = 0u; i < REGION_COUNT; ++i) regions[i].data = calloc(1u, regions[i].size);
    test_pure();
    test_guest();
    test_burst();
    for (unsigned i = 0u; i < REGION_COUNT; ++i) free(regions[i].data);
    if (failures != 0) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    puts("custom stage hazards: ok");
    return 0;
}
