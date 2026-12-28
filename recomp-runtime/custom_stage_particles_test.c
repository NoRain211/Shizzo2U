/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "custom_stage_particles.h"
#include "kernel_abi.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)
#define NEAR(a, b) (fabsf((float)(a) - (float)(b)) < 1e-3f)

static const char *last_sound = "";
void custom_stage_sounds_play_named(const char *name, const float pos[3]) { (void)pos; last_sound = name; }

RecompRuntime recomp_runtime;
uint8_t *recomp_fast_ram;

typedef struct Region { uint32_t base, size; uint8_t *data; } Region;
static Region regions[] = {
    {0x00000f00u, 0x200u, NULL},    /* stack */
    {0x00400000u, 0x10000u, NULL},  /* slot 0 work buffer */
    {0x00500000u, 0x100u, NULL},    /* heightmap cells */
    {0x0087d08cu, 40u, NULL},       /* slot buffers */
    {0x0087ad6cu, 4u, NULL},        /* eye x */
    {0x0087ae20u, 4u, NULL},        /* eye y */
    {0x008783e8u, 4u, NULL},        /* eye z */
    {0x0087d214u, 4u, NULL},        /* target x */
    {0x00877c24u, 4u, NULL},        /* target y */
    {0x00877ef4u, 4u, NULL},        /* target z */
    {0x00877ea4u, 4u, NULL},        /* camera yaw */
    {0x0087cfacu, 4u, NULL},        /* camera pitch */
    {0x00e0d690u, 0x28u, NULL},     /* g_stage_ground */
    {0x008783f0u, 2u * 32u * 32u, NULL}, /* fighter bones */
    {0x0087ae34u, 0x94u * 2u, NULL},     /* fighter records */
    {0x008a75e4u, 0x30u, NULL},          /* fighters who must not sound */
    {0x00300000u, 0x200u, NULL},         /* model pointers */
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

typedef struct Call { uint32_t address, ecx, edx, arg0; } Call;
static Call calls[4096];
static unsigned call_count;

void recomp_dispatch_indirect_site(uint32_t guest_address, uint32_t saved_esp, const char *member, int line)
{
    (void)saved_esp;
    (void)member;
    (void)line;
    if (call_count < 4096u) {
        Call *c = &calls[call_count++];
        c->address = guest_address;
        c->ecx = recomp_runtime.registers.ecx;
        c->edx = recomp_runtime.registers.edx;
        c->arg0 = *recomp_memory_u32(recomp_runtime.registers.esp + 4u);
    }
}

static unsigned count_calls(uint32_t address)
{
    unsigned n = 0u;
    for (unsigned i = 0u; i < call_count; ++i) n += calls[i].address == address;
    return n;
}

static CustomDustPreset sample_preset(void)
{
    CustomDustPreset p = {0};
    p.enabled = true;
    p.t[0] = 3;
    p.t[1] = 8;
    p.t[2] = 20;
    p.v[0][0] = 0.01f; p.v[0][1] = 0.01f; p.v[0][2] = 0.0f;
    p.v[1][0] = 0.02f; p.v[1][1] = 0.02f; p.v[1][2] = 0.0f;
    p.v[2][0] = 0.04f; p.v[2][1] = 0.01f; p.v[2][2] = 0.0f;
    p.s[0][0] = 0.2f; p.s[0][1] = 0.1f;
    p.s[1][0] = 0.5f; p.s[1][1] = 0.3f;
    p.s[2][0] = 1.0f; p.s[2][1] = 0.6f;
    p.s[3][0] = 2.0f; p.s[3][1] = 1.2f;
    p.s[4][0] = 3.0f; p.s[4][1] = 1.5f;
    p.alpha = 0.5f;
    p.alpha_mul = 0.96f;
    p.t_grow = 2;
    p.t_fade = 22;
    p.life = 30;
    return p;
}

static void test_particle_easing_and_lifetime(void)
{
    CustomParticleState st;
    custom_particles_state_init(&st, 66u);
    const CustomDustPreset p = sample_preset();
    const float pos[3] = {1.0f, 1.03f, 2.0f};
    const float vel[3] = {0.0f, 0.002f, 0.0f};
    const int idx = custom_particles_spawn_preset(&st, &p, pos, vel, false);
    CHECK(idx == 0);

    CustomDustParticle *pt = &st.particles[idx];
    const float start_sx = pt->scale[0];
    const float start_x = pt->pos[0];

    /* Step through phases 0, 1, 2 and confirm scale grows, position moves,
       and particle dies cleanly by life + 1. */
    unsigned steps = 0u;
    while (custom_particles_step_one(pt, 1.0f) && steps < 60u) ++steps;
    CHECK(steps <= (unsigned)p.life);
    CHECK(steps > 10u);
    CHECK(!pt->alive);
    CHECK(pt->scale[0] > start_sx);
    CHECK(pt->pos[0] > start_x);
}

static void test_camera_fade_and_back_to_front_sort(void)
{
    CustomParticleState st;
    custom_particles_state_init(&st, 66u);
    const CustomDustPreset p = sample_preset();
    const float vel[3] = {0.0f, 0.0f, 0.0f};
    const float p_near[3] = {0.0f, 2.0f, 1.2f}; /* dist = 0.7 -> hidden */
    const float p_mid[3] = {0.0f, 2.0f, 2.75f}; /* dist = 2.25 -> cam_fade = 0.5 */
    const float p_far[3] = {0.0f, 2.0f, 8.0f};  /* dist = 7.5 -> cam_fade = 1.0 */
    const int i0 = custom_particles_spawn_preset(&st, &p, p_near, vel, false);
    const int i1 = custom_particles_spawn_preset(&st, &p, p_mid, vel, false);
    const int i2 = custom_particles_spawn_preset(&st, &p, p_far, vel, false);
    CHECK(i0 == 0 && i1 == 1 && i2 == 2);

    const float eye[3] = {0.0f, 2.0f, 0.0f}; /* 1.0m above floor <= 2.0m */
    uint8_t order[CUSTOM_DUST_MAX];
    const unsigned n = custom_particles_sort_and_fade(&st, eye, 1.0f, order);
    CHECK(n == 2u);
    CHECK(order[0] == 2u && order[1] == 1u); /* far drawn before mid */
    CHECK(!st.particles[0].visible);
    CHECK(NEAR(st.particles[1].cam_fade, 0.5f));
    CHECK(NEAR(st.particles[2].cam_fade, 1.0f));
}

static void test_ambient_determinism_and_guest_footstep_draw(void)
{
    for (unsigned i = 0u; i < REGION_COUNT; ++i) memset(regions[i].data, 0, regions[i].size);
    recomp_runtime.registers.esp = 0x00001000u;
    *recomp_memory_u32(0x0087d094u) = 0x00400000u;

    /* Flat floor heightmap at base_y = 0 -> world floor Y = 1.0. */
    const float ground[7] = {1.0f, 1024.0f, 0.0f, -10.0f, -10.0f, 10.0f, 10.0f};
    memcpy(recomp_memory(0x00e0d690u, sizeof ground), ground, sizeof ground);
    *recomp_memory_u32(0x00e0d690u + 0x1cu) = 4u;
    *recomp_memory_u32(0x00e0d690u + 0x20u) = 4u;
    *recomp_memory_u32(0x00e0d690u + 0x24u) = 0x00500000u;

    const float eye[3] = {0.0f, 3.0f, 12.0f};
    memcpy(recomp_memory(0x0087ad6cu, 4u), &eye[0], 4u);
    memcpy(recomp_memory(0x0087ae20u, 4u), &eye[1], 4u);
    memcpy(recomp_memory(0x008783e8u, 4u), &eye[2], 4u);

    /* Model table: 19 dust models at indices 94..112. */
    for (uint32_t m = 94u; m < 113u; ++m) *recomp_memory_u32(0x00300000u + m * 4u) = 0x00a00000u + m * 0x100u;

    CustomParticles cfg;
    custom_particles_config_defaults(&cfg);
    cfg.enabled = true;
    for (unsigned i = 0u; i < CUSTOM_DUST_FRAMES; ++i) cfg.frame_models[i] = 94 + (int32_t)i;
    cfg.cloud_model = 110;
    cfg.speck_models[0] = 111;
    cfg.speck_models[1] = 112;
    cfg.presets[2] = sample_preset(); /* step/run */
    cfg.presets[3] = sample_preset(); /* dash */

    /* Fighter 0 active, dashing with left foot (bone 3) moving fast on the floor. */
    *recomp_memory(0x0087ae50u, 1u) = 1u;
    const uint16_t move_dash = 3u;
    memcpy(recomp_memory(0x0087ae62u, 2u), &move_dash, 2u);
    const float curr_foot[3] = {1.0f, 1.05f, 0.0f};
    const float prev_foot[3] = {0.7f, 1.05f, 0.0f};
    memcpy(recomp_memory(0x008783f0u + 3u * 32u, 12u), curr_foot, 12u);
    memcpy(recomp_memory(0x008783f0u + 3u * 32u + 16u, 12u), prev_foot, 12u);

    custom_stage_particles_reset(&cfg, 66u, 0u);
    call_count = 0u;
    /* Frame 1 primes prev_valid and prepares the 19 dust models. */
    custom_stage_particles_update_and_draw(&cfg, 66u, 0u, 0x00300000u, 120u, false);
    CHECK(count_calls(0x002864d0u) == 19u);
    CHECK(count_calls(0x002863e0u) == 1u);

    /* Frame 2 detects the dashing foot and spawns + draws a dust puff. */
    call_count = 0u;
    custom_stage_particles_update_and_draw(&cfg, 66u, 0u, 0x00300000u, 120u, false);
    CHECK(count_calls(0x002890f0u) >= 1u);

    /* Over a floor under water the foot raises a ring and drops on the surface instead. */
    cfg.ring_count = CUSTOM_DUST_RINGS;
    for (unsigned i = 0u; i < CUSTOM_DUST_RINGS; ++i) cfg.ring_models[i] = 94 + (int32_t)i;
    cfg.splash_count = 1u;
    cfg.splash_models[0] = 110;
    cfg.water_y = custom_stage_floor_y(1.0f, 0.0f) - 1.0f + 0.04f;
    custom_stage_particles_reset(&cfg, 66u, 0u);
    custom_stage_particles_update_and_draw(&cfg, 66u, 0u, 0x00300000u, 120u, false);
    custom_stage_particles_update_and_draw(&cfg, 66u, 0u, 0x00300000u, 120u, false);
    CustomParticleState wet;
    memcpy(&wet, recomp_memory(*recomp_memory_u32(0x0087d094u) + CUSTOM_DUST_WORK_OFFSET, sizeof wet), sizeof wet);
    CHECK(wet.particles[0].alive && wet.particles[0].wet && wet.particles[0].pos[0] == 1.0f &&
        fabsf(wet.particles[0].pos[1] - (cfg.water_y + 1.03f)) < 0.001f);
    CHECK(last_sound[0] == '\0');

    /* The sand is dry, then wet, then the waves run over it, then it is sea. */
    cfg.shore_count = 3u;
    const float shore[3][3] = {{-10.0f, -4.0f, -10.0f}, {0.0f, -4.0f, -10.0f}, {10.0f, -4.0f, -20.0f}};
    memcpy(cfg.shore, shore, sizeof shore);
    CHECK(custom_particles_ground(&cfg, -50.0f, -3.9f, 0u) == CUSTOM_GROUND_DRY);
    CHECK(custom_particles_ground(&cfg, -5.0f, -4.1f, 0u) == CUSTOM_GROUND_SAND);
    CHECK(custom_particles_ground(&cfg, 5.0f, -14.0f, 0u) == CUSTOM_GROUND_SAND); /* the shoreline is at -15 */
    CHECK(custom_particles_ground(&cfg, 5.0f, -17.5f, 0u) == CUSTOM_GROUND_WATER);
    CHECK(custom_particles_ground(&cfg, 50.0f, -22.5f, 0u) == CUSTOM_GROUND_WATER);
    /* Update 180: frame 90 of one wave (.4) and 24 of the other (.32), so the water is 1.45 m out. */
    CHECK(custom_particles_ground(&cfg, -5.0f, -11.4f, 180u) == CUSTOM_GROUND_SAND);
    CHECK(custom_particles_ground(&cfg, -5.0f, -11.5f, 180u) == CUSTOM_GROUND_WATER);
    CHECK(custom_particles_ground(&cfg, -5.0f, -12.2f, 140u) == CUSTOM_GROUND_SAND); /* frame 70: far out */

    /* A move's steps and landings, and a body's fall, sound as the ground does. */
    float at[3] = {-5.0f, 1.0f, -3.0f};
    memcpy(recomp_memory(0x0087ae34u, 12u), at, 12u);
    CHECK(!custom_stage_particles_step(&cfg, 0u, 1, 0u) && last_sound[0] == '\0');
    at[2] = -5.0f;
    memcpy(recomp_memory(0x0087ae34u, 12u), at, 12u);
    CHECK(custom_stage_particles_step(&cfg, 0u, 1, 0u) && strcmp(last_sound, "sand_step") == 0);
    CHECK(custom_stage_particles_step(&cfg, 0u, 2, 0u) && strcmp(last_sound, "sand_land_soft") == 0);
    CHECK(custom_stage_particles_step(&cfg, 0u, 5, 0u) && strcmp(last_sound, "sand_land_hard") == 0);
    custom_stage_particles_fall(&cfg, 0u, 0u);
    CHECK(strcmp(last_sound, "sand_land_hard") == 0 && !custom_stage_particles_step(&cfg, 0u, 9, 0u));
    at[2] = -15.0f;
    memcpy(recomp_memory(0x0087ae34u, 12u), at, 12u);
    CHECK(custom_stage_particles_step(&cfg, 0u, 6, 0u) && strcmp(last_sound, "water_step") == 0);
    *recomp_memory(0x008a7610u, 1u) = 1u; /* a silent fighter */
    custom_stage_particles_fall(&cfg, 0u, 0u);
    CHECK(strcmp(last_sound, "water_step") == 0);
    *recomp_memory(0x008a7610u, 1u) = 0u;
    custom_stage_particles_fall(&cfg, 0u, 0u);
    CHECK(strcmp(last_sound, "water_fall") == 0);

    /* Determinism check: ambient spawn from two identical states matches byte-for-byte. */
    CustomDustAmbient amb = {0};
    amb.enabled = true;
    amb.t_min[0] = 1; amb.t_max[0] = 2;
    amb.t_min[1] = 5; amb.t_max[1] = 6;
    amb.t_min[2] = 35; amb.t_max[2] = 50;
    amb.alpha_min = 0.05f; amb.alpha_max = 0.1f;
    amb.alpha_mul_min = 1.005f; amb.alpha_mul_max = 1.015f;
    amb.t_grow_min = 1; amb.t_grow_max = 3;
    amb.t_fade_min = 120; amb.t_fade_max = 125;
    amb.life_min = 140; amb.life_max = 145;
    amb.spawn_radius = 15;
    amb.spawn_rate = 25;
    for (unsigned k = 0u; k < 5u; ++k) {
        amb.s_min[k][0] = 0.2f * (float)(k + 1u);
        amb.s_max[k][0] = 0.3f * (float)(k + 1u);
        amb.s_min[k][1] = 0.1f * (float)(k + 1u);
        amb.s_max[k][1] = 0.2f * (float)(k + 1u);
    }
    CustomParticleState sa, sb;
    custom_particles_state_init(&sa, 66u);
    custom_particles_state_init(&sb, 66u);
    const float center[3] = {0.0f, 0.0f, 0.0f};
    CHECK(custom_particles_spawn_ambient(&sa, &amb, center, 1.0f) == 0);
    CHECK(custom_particles_spawn_ambient(&sb, &amb, center, 1.0f) == 0);
    CHECK(memcmp(&sa, &sb, sizeof sa) == 0);
}

int main(void)
{
    for (unsigned i = 0u; i < REGION_COUNT; ++i) regions[i].data = calloc(1u, regions[i].size);
    test_particle_easing_and_lifetime();
    test_camera_fade_and_back_to_front_sort();
    test_ambient_determinism_and_guest_footstep_draw();
    for (unsigned i = 0u; i < REGION_COUNT; ++i) free(regions[i].data);
    if (failures != 0) fprintf(stderr, "%d failure(s)\n", failures);
    return failures != 0;
}
