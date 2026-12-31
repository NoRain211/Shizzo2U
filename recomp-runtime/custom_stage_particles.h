/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_CUSTOM_STAGE_PARTICLES_H
#define DOA2U_RECOMP_CUSTOM_STAGE_PARTICLES_H

#include <stdbool.h>
#include <stdint.h>

/* Data-driven floor dust particle system for custom stages (docs/stages.md,
   sections 2.6 and 4.4; ported from DOA3's shared floor-dust system:
   0x0d70e0, 0x0d7430, 0x0d7710, 0x0d7970, 0x0d8500, 0x0d9130, 0x0d9260,
   0x0d9550..0x0d9650, 0x0d96e0, 0x0d9800, 0x0d9cb0, 0x10e7c0).

   All mutable runtime state (50 dust particle slots, fighter bone cooldowns,
   previous fighter states, RNG) lives in the stage slot's 256 KB work buffer
   in guest RAM so rollback snapshots rewind it deterministically. */

enum {
    CUSTOM_DUST_FRAMES = 16,
    CUSTOM_DUST_SPECKS = 2,
    CUSTOM_DUST_RINGS = 15,
    CUSTOM_DUST_SPLASHES = 4,
    CUSTOM_SHORE_POINTS = 16,
    CUSTOM_DUST_PRESETS = 7, /* 0:slide, 1:knockdown, 2:step, 3:dash, 4:jump, 5:land, 6:slam */
    CUSTOM_DUST_MAX = 50,
    CUSTOM_DUST_WORK_OFFSET = 0x8000u,
};

typedef struct CustomDustPreset {
    bool enabled;
    int16_t t[3];       /* phase end frames: ease-out, linear, ease-in */
    float v[3][3];      /* 3 phase velocity targets (vx, vy, vz) */
    float s[5][2];      /* 5 (sx, sy) keyframes: start, phase 0..3 targets */
    float alpha;        /* starting alpha */
    float alpha_mul;    /* per-frame multiplier between t_grow and t_fade */
    int16_t t_grow;     /* age after which alpha_mul applies */
    int16_t t_fade;     /* age after which quadratic fade to 0 applies */
    int16_t life;       /* maximum lifetime in updates */
} CustomDustPreset;

typedef struct CustomDustAmbient {
    bool enabled;
    int16_t t_max[3], t_min[3];
    float v_max[3][3], v_min[3][3];
    float s_max[5][2], s_min[5][2];
    float alpha_max, alpha_min;
    float alpha_mul_max, alpha_mul_min;
    int16_t t_grow_max, t_grow_min;
    int16_t t_fade_max, t_fade_min;
    int16_t life_max, life_min;
    int16_t spawn_radius;
    int16_t spawn_rate;
    float spawn_offset[3];
} CustomDustAmbient;

typedef struct CustomParticles {
    bool enabled;
    int32_t frame_models[CUSTOM_DUST_FRAMES]; /* animated early dust frames (0..15), or -1 */
    int32_t cloud_model;                      /* main billowing dust cloud, or -1 */
    int32_t speck_models[CUSTOM_DUST_SPECKS]; /* drifting floor dust specks, or -1 */
    float scale_factor;                       /* DOA3 0x1ed710 = 0.8 */
    float cloud_sphere_scale;                 /* DOA3 0x41200000 = 10.0 */
    CustomDustPreset presets[CUSTOM_DUST_PRESETS];
    CustomDustAmbient ambient;
    /* Where the floor lies under water a fighter raises a ring that spreads over the surface instead of dust (DOA4's
       beach). splash_models are what custom_stage_splash.h throws up there: foam, mist, streaks and droplets. */
    int32_t ring_models[CUSTOM_DUST_RINGS];
    int32_t splash_models[CUSTOM_DUST_SPLASHES];
    unsigned ring_count, splash_count;
    float water_y; /* in the stage's space, for ring_count != 0 */
    /* Where steps sound wet, along x: x, the z where the wet sand ends, the z of the shoreline. The sea is at -z. */
    float shore[CUSTOM_SHORE_POINTS][3];
    unsigned shore_count;
} CustomParticles;

typedef struct CustomDustParticle {
    float pos[3];
    float vel[3];
    float v_base[3];
    float v_tgt[3][3];
    float scale[2];
    float s_base[2];
    float s_tgt[4][2];
    float alpha;
    float alpha_base;
    float alpha_mul;
    float cam_fade;
    float cam_dist;
    int16_t age;
    int16_t t[3];
    int16_t t_grow;
    int16_t t_fade;
    int16_t life;
    int16_t v_step;
    int16_t s_step;
    int16_t a_step;
    uint8_t alive;
    uint8_t visible;
    uint8_t has_specks;
    uint8_t wet;
} CustomDustParticle;

typedef struct CustomParticleState {
    uint32_t magic;
    uint32_t stage_id;
    uint32_t rng;
    uint8_t models_prepared;
    uint8_t prev_valid;
    uint8_t pad[2];
    int32_t bone_cooldown[2][5];
    uint16_t prev_move_id[2];
    uint8_t prev_motion[2];
    uint8_t prev_hit[2];
    CustomDustParticle particles[CUSTOM_DUST_MAX];
} CustomParticleState;

/* Default values before JSON overrides. */
void custom_particles_config_defaults(CustomParticles *p);

/* Reset guest-RAM particle state on stage slot load. */
void custom_stage_particles_reset(const CustomParticles *p, uint8_t stage_id, uint32_t slot);

/* The bound area's floor at a place, as high as the fighters stand on it. */
float custom_stage_floor_y(float x, float z);

typedef enum CustomGround { CUSTOM_GROUND_DRY, CUSTOM_GROUND_SAND, CUSTOM_GROUND_WATER } CustomGround;
/* What a fighter steps on, frames updates after the stage loaded: the waves run up the sand. */
CustomGround custom_particles_ground(const CustomParticles *p, float x, float z, uint32_t frames);
/* A move's step or landing (0xe5b60) and a body's fall (0xe5ad0). True when it needs no sound of the game's own. */
bool custom_stage_particles_step(const CustomParticles *p, uint32_t side, int strength, uint32_t frames);
void custom_stage_particles_fall(const CustomParticles *p, uint32_t side, uint32_t frames);

/* Step fighter/ambient spawners, integrate particles, sort back-to-front, and
   draw using DOA2U's model draw path. */
void custom_stage_particles_update_and_draw(const CustomParticles *p, uint8_t stage_id, uint32_t slot,
    uint32_t model_table, uint32_t model_count, bool suspended);

/* ---- Pure functions (unit-tested without guest RAM) ------------------------ */

void custom_particles_state_init(CustomParticleState *st, uint8_t stage_id);

/* Spawn one particle from a preset at pos with initial velocity vel. Returns
   slot index, or -1 if the pool is full. */
int custom_particles_spawn_preset(CustomParticleState *st, const CustomDustPreset *preset, const float pos[3],
    const float vel[3], bool has_specks);

/* Spawn one ambient drifting dust particle sampled from ambient's min/max
   ranges around center (floor_y gives the ground height at the chosen XZ). */
int custom_particles_spawn_ambient(CustomParticleState *st, const CustomDustAmbient *amb, const float center[3],
    float floor_y);

/* Advance one particle by one update (dt = 1.0 at 60 Hz). Returns true while
   still alive. */
bool custom_particles_step_one(CustomDustParticle *pt, float dt);

/* Compute camera-distance fade and fill sorted_indices[] back-to-front.
   Returns the number of visible particles written. */
unsigned custom_particles_sort_and_fade(CustomParticleState *st, const float eye[3], float eye_floor_y,
    uint8_t sorted_indices[CUSTOM_DUST_MAX]);

#endif
