/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "custom_stage_bundle.h"
#include "custom_stage_lighting.h"
#include "kernel_abi.h"
#include "live_session.h"
#include "stage_material.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t ram[0x1000000];
RecompRuntime recomp_runtime;
uint8_t *recomp_fast_ram;

uint8_t *recomp_memory(uint32_t address, size_t size)
{
    if (address > sizeof ram || size > sizeof ram - address) {
        fprintf(stderr, "out of range guest access 0x%08x (%zu)\n", address, size);
        abort();
    }
    return ram + address;
}

uint32_t *recomp_memory_u32_checked(uint32_t address) { return (uint32_t *)(void *)recomp_memory(address, 4u); }

static uint32_t calls[16], call_ecx[16];
static unsigned call_count;
static bool skip_hidden;

bool recomp_live_skip_hidden_draw(void) { return skip_hidden; }

static int32_t floor_age = -1;
int32_t custom_stage_burst_floor_age(const CustomWallBurst *b, uint8_t stage_id, uint32_t slot)
{
    (void)b;
    (void)stage_id;
    (void)slot;
    return floor_age;
}

static float projector_alpha = 1.0f;
float custom_stage_burst_projector_alpha(const CustomWallBurst *b, uint8_t stage_id, uint32_t slot)
{
    (void)b;
    (void)stage_id;
    (void)slot;
    return projector_alpha;
}

void recomp_dispatch_indirect_site(uint32_t guest_address, uint32_t saved_esp, const char *member, int line)
{
    (void)saved_esp;
    (void)member;
    (void)line;
    if (call_count < 16u) {
        calls[call_count] = guest_address;
        call_ecx[call_count] = recomp_runtime.registers.ecx;
        ++call_count;
    }
    recomp_runtime.registers.esp += 4u; /* pop simulated return address */
}

static int failures;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #cond); ++failures; } } while (0)
#define NEAR(a, b) (fabsf((a) - (b)) < 1e-4f)

static void put_f32(uint32_t addr, float v) { memcpy(recomp_memory(addr, 4u), &v, 4u); }
static float get_f32(uint32_t addr) { float v; memcpy(&v, recomp_memory(addr, 4u), 4u); return v; }

static void set_row_dir(uint32_t row[CUSTOM_LIGHT_WORDS], uint32_t pitch, uint32_t yaw, float r, float g, float b)
{
    memset(row, 0, CUSTOM_LIGHT_WORDS * sizeof(uint32_t));
    row[0] = 1u;
    const float col[3] = {r, g, b};
    memcpy(row + 4, col, sizeof col);
    row[7] = pitch;
    row[8] = yaw;
}

static void set_row_point(uint32_t row[CUSTOM_LIGHT_WORDS], float x, float y, float z, float r, float g, float b, float range)
{
    memset(row, 0, CUSTOM_LIGHT_WORDS * sizeof(uint32_t));
    row[0] = 2u;
    const float col[3] = {r, g, b}, pos[3] = {x, y, z}, att[3] = {1.0f, 0.05f, 0.001f};
    memcpy(row + 4, col, sizeof col);
    memcpy(row + 9, pos, sizeof pos);
    memcpy(row + 12, att, sizeof att);
    memcpy(row + 15, &range, sizeof range);
}

static void test_oscillator_and_motion(void)
{
    const float base[4] = {0.5f, 1.0f, 4.0f, 0.6f}, amp[4] = {0.5f, 1.2f, 0.5f, 0.1f};
    float out[4];
    custom_lighting_oscillate_rgba(base, amp, 0.0f, 240.0f, out);
    CHECK(NEAR(out[0], 1.5f) && NEAR(out[1], 2.2f) && NEAR(out[2], 4.5f) && NEAR(out[3], 0.8f));
    custom_lighting_oscillate_rgba(base, amp, 60.0f, 240.0f, out);
    CHECK(NEAR(out[0], 1.0f) && NEAR(out[1], 3.4f) && NEAR(out[2], 4.5f) && NEAR(out[3], 0.6f));
    custom_lighting_oscillate_rgba(base, amp, 120.0f, 240.0f, out);
    CHECK(NEAR(out[0], 0.5f) && NEAR(out[1], 2.2f) && NEAR(out[2], 4.5f) && NEAR(out[3], 0.8f));

    uint32_t dir[CUSTOM_LIGHT_WORDS], moved[CUSTOM_LIGHT_WORDS];
    set_row_dir(dir, 0xf400u, 0x9000u, 1.0f, 0.0f, 0.0f);
    CustomLightMotion spin = {.spin_pitch = -256, .spin_yaw = 256};
    custom_lighting_apply_motion(dir, &spin, 10u, moved);
    CHECK(moved[7] == 0xea00u && moved[8] == 0x9a00u);
    custom_lighting_apply_motion(dir, &spin, 256u, moved);
    CHECK(moved[7] == 0xf400u && moved[8] == 0x9000u);

    uint32_t pt[CUSTOM_LIGHT_WORDS];
    set_row_point(pt, 0.0f, 3.0f, 5.0f, 0.25f, 0.15f, 0.4f, 10.0f);
    CustomLightMotion orbit = {.has_orbit = true, .orbit_center = {0.0f, 3.0f, 0.0f}, .orbit_radius = 5.0f, .orbit_period = 240u};
    float pos[3];
    custom_lighting_apply_motion(pt, &orbit, 0u, moved);
    memcpy(pos, moved + 9, sizeof pos);
    CHECK(NEAR(pos[0], 0.0f) && NEAR(pos[1], 3.0f) && NEAR(pos[2], 5.0f));
    custom_lighting_apply_motion(pt, &orbit, 60u, moved);
    memcpy(pos, moved + 9, sizeof pos);
    CHECK(NEAR(pos[0], 5.0f) && NEAR(pos[1], 3.0f) && NEAR(pos[2], 0.0f));
    custom_lighting_apply_motion(pt, &orbit, 120u, moved);
    memcpy(pos, moved + 9, sizeof pos);
    CHECK(NEAR(pos[0], 0.0f) && NEAR(pos[1], 3.0f) && NEAR(pos[2], -5.0f));
}

static void test_scenery_mood_cycle_and_rig(void)
{
    CustomScenery s = {0};
    s.enabled = true;
    s.light_count = 2u;
    s.light_motion[0] = (CustomLightMotion){.spin_pitch = -256, .spin_yaw = 256};
    s.light_motion[1] = (CustomLightMotion){.spin_pitch = -256, .spin_yaw = 256};
    s.keyframe_count = 4u;
    /* Mood A (420+120) -> B (720+120) -> A (420+120) -> C (720+120) = 2760 updates. */
    const float sky_a[3] = {0.19f, 0.16f, 0.01f}, gnd_a[3] = {0.03f, 0.05f, 0.07f};
    const float sky_b[3] = {0.10f, 0.30f, 0.40f}, gnd_b[3] = {0.10f, 0.30f, 0.40f};
    const float sky_c[3] = {0.41f, 0.33f, 0.25f}, gnd_c[3] = {0.06f, 0.09f, 0.24f};
    const uint32_t holds[4] = {420u, 720u, 420u, 720u};
    const float *skies[4] = {sky_a, sky_b, sky_a, sky_c}, *gnds[4] = {gnd_a, gnd_b, gnd_a, gnd_c};
    const float l0c[4][3] = {{0.27f, 0.48f, 0.53f}, {0.88f, 0.18f, 0.21f}, {0.27f, 0.48f, 0.53f}, {0.21f, 0.88f, 0.18f}};
    for (unsigned k = 0u; k < 4u; ++k) {
        s.keyframes[k].hold = holds[k];
        s.keyframes[k].blend = 120u;
        memcpy(s.keyframes[k].sky, skies[k], 12u);
        memcpy(s.keyframes[k].ground, gnds[k], 12u);
        s.keyframes[k].light_count = 2u;
        set_row_dir(s.keyframes[k].lights[0], 0xf400u, 0x9000u, l0c[k][0], l0c[k][1], l0c[k][2]);
        set_row_dir(s.keyframes[k].lights[1], 0x7400u, 0x9000u, 0.5f, 0.25f, 0.1f);
    }
    s.rig_count = 1u;
    s.rigs[0] = (CustomSceneryRigSpec){.base = {0.5f, 1.0f, 4.0f}, .amp = {0.5f, 1.2f, 0.5f}, .period = 240u, .swap_ground_rb = true};

    static const float identity[16] = {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    RecompStageScenery out;
    custom_lighting_eval_scenery(&s, 0u, identity, &out);
    CHECK(out.valid && out.light_count == 2u && NEAR(out.sky[0], 0.19f) && NEAR(out.lights[0].color[0], 0.27f));
    /* Sirens point in exact opposite directions at every update. */
    CHECK(NEAR(out.lights[0].at[0], -out.lights[1].at[0]) && NEAR(out.lights[0].at[1], -out.lights[1].at[1]) &&
        NEAR(out.lights[0].at[2], -out.lights[1].at[2]));
    /* Secondary rig swaps R and B for ground. */
    CHECK(out.rigs[0].valid && NEAR(out.rigs[0].sky[0], 1.5f) && NEAR(out.rigs[0].sky[2], 4.5f) &&
        NEAR(out.rigs[0].ground[0], 4.5f) && NEAR(out.rigs[0].ground[2], 1.5f));

    /* Midpoint of A -> B blend (420 + 60 = 480). */
    custom_lighting_eval_scenery(&s, 480u, identity, &out);
    CHECK(NEAR(out.sky[0], 0.145f) && NEAR(out.sky[1], 0.23f) && NEAR(out.lights[0].color[0], 0.575f));
    /* During B hold (600) and C hold (2000), and exact loop wrap at 2760. */
    custom_lighting_eval_scenery(&s, 600u, identity, &out);
    CHECK(NEAR(out.sky[2], 0.40f) && NEAR(out.lights[0].color[0], 0.88f));
    custom_lighting_eval_scenery(&s, 2000u, identity, &out);
    CHECK(NEAR(out.sky[0], 0.41f) && NEAR(out.lights[0].color[1], 0.88f));
    RecompStageScenery wrapped;
    custom_lighting_eval_scenery(&s, 2760u, identity, &wrapped);
    CHECK(NEAR(wrapped.sky[0], 0.19f) && NEAR(wrapped.ground[2], 0.07f));
    /* Sirens rotated at update 64 (quarter turn). */
    RecompStageScenery rot;
    custom_lighting_eval_scenery(&s, 64u, identity, &rot);
    CHECK(fabsf(rot.lights[0].at[0] - out.lights[0].at[0]) > 0.1f ||
        fabsf(rot.lights[0].at[1] - out.lights[0].at[1]) > 0.1f);
    CHECK(NEAR(rot.lights[0].at[0], -rot.lights[1].at[0]) && NEAR(rot.lights[0].at[2], -rot.lights[1].at[2]));
}

static void test_projectors_and_rollback(void)
{
    CustomProjectors p = {
        .enabled = true, .model_index = 12u, .origin = {0.0f, 0.0f, 0.0f}, .target_y = 3.5f,
        .dist_min = 12.0f, .dist_max = 16.0f, .half_size = 2.0f,
        .vel_min = 0.003f, .vel_max = 0.0033f, .init_vel_max = 0.006f, .step = 2u,
        .sequences = {{0u, 75u}, {75u, 75u}, {150u, 75u}}, .sequence_count = 3u,
        .lights = {
            {.base = {0.3f, 0.1f, 0.1f, 0.6f}, .amp = {0.25f, 0.1f, 0.4f, 0.0f}, .period = 640.0f},
            {.base = {0.1f, 0.3f, 0.1f, 0.6f}, .amp = {0.4f, 0.25f, 0.1f, 0.0f}, .period = 720.0f},
        },
        .light_count = 2u,
    };
    /* Verify projection matrix maps center target to (0.5, 0.5) and edges to 1.0 / 0.0. */
    CustomProjectorSpotState spot = {.angle = 0.0f, .dist = 14.0f};
    static const float cam[16] = {1,0,0,0, 0,1,0,0, 0,0,1,0, 5,0,-3,1};
    float at[3][4];
    custom_lighting_projector_matrix(&p, &spot, cam, at);
    /* Target in DOA2U world space is (14 + 5, 3.5 + 1, 0 - 3) = (19, 4.5, -3). */
    const float target[4] = {19.0f, 4.5f, -3.0f, 1.0f};
    const float w = target[0] * at[2][0] + target[1] * at[2][1] + target[2] * at[2][2] + at[2][3];
    const float u = (target[0] * at[0][0] + target[1] * at[0][1] + target[2] * at[0][2] + at[0][3]) / w;
    const float v = (target[0] * at[1][0] + target[1] * at[1][1] + target[2] * at[1][2] + at[1][3]) / w;
    CHECK(w > 10.0f && NEAR(u, 0.5f) && NEAR(v, 0.5f));
    /* Point behind the projector has w < 0 (rejected in shader). */
    const float behind[4] = {5.0f - 14.0f, 1.0f, -3.0f, 1.0f};
    const float wb = behind[0] * at[2][0] + behind[1] * at[2][1] + behind[2] * at[2][2] + at[2][3];
    CHECK(wb < -10.0f);

    /* Stepping through 200 updates re-aims near cam_yaw = 1.5708 and stays deterministic. */
    CustomLightingState st1, st2;
    custom_lighting_projectors_init(&p, 66u, &st1);
    custom_lighting_projectors_init(&p, 66u, &st2);
    CHECK(st1.spots[0].frame < 37u && st1.spots[1].frame >= 37u && st1.spots[1].frame < 75u);
    for (unsigned i = 0u; i < 200u; ++i) {
        ++st1.frames;
        custom_lighting_projectors_step(&p, &st1, 1.5708f);
        ++st2.frames;
        custom_lighting_projectors_step(&p, &st2, 1.5708f);
    }
    CHECK(memcmp(&st1, &st2, sizeof st1) == 0);
    CHECK(fabsf(st1.spots[0].angle - 1.5708f) < 1.2f && fabsf(st1.spots[1].angle - 1.5708f) < 1.2f);

    /* Guest RAM rollback, suspension, hidden-draw skip, and orbiting fighter light write. */
    CustomStage stage = {0};
    stage.id = 66u;
    stage.scenery.enabled = true;
    stage.has_lights = true;
    set_row_point(stage.lights[3], 0.0f, 3.0f, 5.0f, 0.25f, 0.15f, 0.4f, 10.0f);
    stage.light_motion[3] = (CustomLightMotion){.has_orbit = true, .orbit_center = {0.0f, 3.0f, 0.0f}, .orbit_radius = 5.0f, .orbit_period = 240u};
    stage.effects.projectors = p;
    stage.scenery.rigs[0] = (CustomSceneryRigSpec){.base = {1.0f, 2.0f, 4.0f}, .swap_ground_rb = true, .pulse = {0.0f, 0.5f}, .pulse_count = 2u};
    stage.scenery.rig_count = 1u;

    *recomp_memory_u32(0x0087d094u) = 0x00400000u; /* slot 0 work buffer */
    memcpy(recomp_memory(0x00877eb0u, sizeof cam), cam, sizeof cam);
    *recomp_memory_u32(0x00300000u + 12u * 4u) = 0x00005000u;
    custom_stage_lighting_reset(&stage, 0u);
    for (unsigned i = 0u; i < 60u; ++i) custom_stage_lighting_begin(&stage, 0u);
    CHECK(recomp_stage_scenery.frames == 60u && recomp_stage_scenery.projectors[0].enabled &&
        recomp_stage_scenery.projectors[1].enabled);
    custom_stage_lighting_write_fighters(&stage, 0u, 0u, 0x6000u);
    /* Descriptor 3 position is at +0x58*3 + 4*11 (words 11..13). */
    CHECK(NEAR(get_f32(0x6000u + 0x58u * 3u + 44u), 5.0f) && NEAR(get_f32(0x6000u + 0x58u * 3u + 52u), 0.0f));

    /* An area's own lights stand in for the stage's. */
    stage.area_count = 2u;
    stage.areas[1].has_lights = true;
    set_row_point(stage.areas[1].lights[3], 7.0f, 3.0f, 0.0f, 0.25f, 0.15f, 0.4f, 10.0f);
    custom_stage_lighting_write_fighters(&stage, 0u, 1u, 0x6000u);
    CHECK(NEAR(get_f32(0x6000u + 0x58u * 3u + 44u), 7.0f));
    custom_stage_lighting_write_fighters(&stage, 0u, 0u, 0x6000u);
    CHECK(NEAR(get_f32(0x6000u + 0x58u * 3u + 44u), 5.0f));

    /* Snapshot guest work buffer, advance 10 frames, rewind, and verify exact match. */
    uint8_t snap[sizeof(CustomLightingState)];
    memcpy(snap, recomp_memory(0x00400000u + CUSTOM_LIGHTING_WORK_OFFSET, sizeof snap), sizeof snap);
    const RecompStageScenery at_60 = recomp_stage_scenery;
    projector_alpha = 0.0f; /* a burst hides them */
    for (unsigned i = 0u; i < 10u; ++i) custom_stage_lighting_begin(&stage, 0u);
    CHECK(recomp_stage_scenery.projectors[0].enabled && recomp_stage_scenery.projectors[0].color[3] == 0.0f);
    projector_alpha = 1.0f;
    CHECK(recomp_stage_scenery.frames == 70u);
    /* A slam on the danger floor puts the neon out, and its table brings it back. */
    static const float shown[4] = {1.0f, 0.0f, 0.5f, 1.0f};
    for (floor_age = -1; floor_age < 3; ++floor_age) {
        custom_stage_lighting_begin(&stage, 0u);
        CHECK(NEAR(recomp_stage_scenery.rigs[0].sky[0], shown[floor_age + 1]) && NEAR(recomp_stage_scenery.rigs[0].ground[0], 4.0f * shown[floor_age + 1]));
    }
    floor_age = -1;
    memcpy(recomp_memory(0x00400000u + CUSTOM_LIGHTING_WORK_OFFSET, sizeof snap), snap, sizeof snap);
    *recomp_memory(0x00e0d7b8u, 1u) = 1u; /* suspended: publishes frame 60 without advancing */
    custom_stage_lighting_begin(&stage, 0u);
    CHECK(recomp_stage_scenery.frames == 60u &&
        recomp_stage_scenery.projectors[0].tex_index == at_60.projectors[0].tex_index &&
        NEAR(recomp_stage_scenery.projectors[0].color[0], at_60.projectors[0].color[0]));
    *recomp_memory(0x00e0d7b8u, 1u) = 0u;

    /* Hidden draw still steps guest state but skips projector publish and draw calls. */
    skip_hidden = true;
    call_count = 0u;
    custom_stage_lighting_begin(&stage, 0u);
    custom_stage_lighting_draw(&stage, 0u, 0x00300000u, 16u);
    CHECK(recomp_stage_scenery.frames == 61u && !recomp_stage_scenery.projectors[0].enabled && call_count == 0u);
    skip_hidden = false;
    call_count = 0u;
    custom_stage_lighting_draw(&stage, 0u, 0x00300000u, 16u);
    CHECK(call_count == 5u && calls[3] == 0x00288aa0u && call_ecx[3] == 0x00005000u);
}

int main(void)
{
    recomp_runtime.registers.esp = 0x1000u;
    test_oscillator_and_motion();
    test_scenery_mood_cycle_and_rig();
    test_projectors_and_rollback();
    if (failures != 0) return 1;
    puts("custom_stage_lighting_test: all checks passed");
    return 0;
}
