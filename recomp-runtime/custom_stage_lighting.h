/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_CUSTOM_STAGE_LIGHTING_H
#define DOA2U_RECOMP_CUSTOM_STAGE_LIGHTING_H

#include "stage_material.h"

#include <stdbool.h>
#include <stdint.h>

/* Dynamic scenery lighting, light motion (rotating directional lights and
   orbiting point lights), secondary oscillating scenery rigs, and additive
   projected spotlights (docs/stages.md, sections 2.1, 2.6 and 4.1).

   All time-varying state lives in the stage slot's 256 KB work buffer in guest
   RAM at CUSTOM_LIGHTING_WORK_OFFSET so rollback rewinds it deterministically. */

enum {
    CUSTOM_LIGHTING_LIGHT_MAX = 4,
    CUSTOM_LIGHTING_LIGHT_WORDS = 20,
    CUSTOM_SCENERY_KEYFRAME_MAX = 8,
    CUSTOM_SCENERY_RIG_MAX = STAGE_SCENERY_RIG_MAX,
    CUSTOM_PROJECTOR_LIGHT_MAX = STAGE_PROJECTOR_MAX,
    CUSTOM_PROJECTOR_SEQ_MAX = 8,
    CUSTOM_LIGHTING_WORK_OFFSET = 0x14000u,
};

typedef struct CustomLightMotion {
    int32_t spin_pitch, spin_yaw; /* u16 angle delta per unsuspended update (directional) */
    uint32_t sway_period; /* unsuspended updates per swing of pitch and yaw (directional) */
    float sway_pitch, sway_yaw;
    bool has_orbit;
    float orbit_center[3];
    float orbit_radius;
    uint32_t orbit_period; /* unsuspended updates per revolution (point) */
} CustomLightMotion;

typedef struct CustomSceneryKeyframe {
    uint32_t hold;  /* unsuspended updates holding this state */
    uint32_t blend; /* unsuspended updates linearly blending to the next keyframe */
    float sky[3], ground[3];
    uint32_t lights[CUSTOM_LIGHTING_LIGHT_MAX][CUSTOM_LIGHTING_LIGHT_WORDS];
    unsigned light_count;
    bool has_fog;
    float fog_far[4], fog_middle[4];
    float fog_near, fog_amount;
} CustomSceneryKeyframe;

/* Secondary ambient-only scenery rig (DOA4 0x82686e80 / 0x82687680):
   sky = (r, g, b), ground = swap_ground_rb ? (b, g, r) : (r, g, b). */
enum { CUSTOM_RIG_PULSE_MAX = 64 };
typedef struct CustomSceneryRigSpec {
    float base[3], amp[3];
    uint32_t period; /* 0: constant base */
    bool swap_ground_rb;
    float pulse[CUSTOM_RIG_PULSE_MAX]; /* its strength in each update after a slam on the danger floor, then full */
    unsigned pulse_count;
} CustomSceneryRigSpec;

typedef struct CustomProjectorLight {
    float base[4], amp[4];
    float period;
} CustomProjectorLight;

typedef struct CustomProjectorSeq {
    uint32_t start; /* first texture record index in the projector model block */
    uint32_t count; /* number of frames in the sequence */
} CustomProjectorSeq;

typedef struct CustomProjectors {
    bool enabled;
    uint32_t model_index;
    float origin[3];
    float target_y;
    float dist_min, dist_max;
    float half_size;
    float vel_min, vel_max, init_vel_max;
    uint32_t step; /* unsuspended updates per animation frame */
    CustomProjectorSeq sequences[CUSTOM_PROJECTOR_SEQ_MAX];
    unsigned sequence_count;
    CustomProjectorLight lights[CUSTOM_PROJECTOR_LIGHT_MAX];
    unsigned light_count;
} CustomProjectors;

typedef struct CustomProjectorSpotState {
    float angle, vel, dist, osc_t;
    uint32_t seq, frame;
} CustomProjectorSpotState;

typedef struct CustomLightingState {
    uint32_t magic, stage_id;
    uint32_t frames;
    uint32_t rng;
    CustomProjectorSpotState spots[CUSTOM_PROJECTOR_LIGHT_MAX];
} CustomLightingState;

struct CustomStage;
struct CustomScenery;

/* At a slot load: reset the lighting frame counter and projector state. */
void custom_stage_lighting_reset(const struct CustomStage *s, uint32_t slot);
/* At each stage update: advance unsuspended state and publish recomp_stage_scenery. */
void custom_stage_lighting_begin(const struct CustomStage *s, uint32_t slot);
/* Draw the projector shell model (skipped during hidden rollback re-simulation). */
void custom_stage_lighting_draw(const struct CustomStage *s, uint32_t slot, uint32_t model_table, uint32_t model_count);
/* Write the fighters' light descriptors (0x00116c30): the area's own, or the stage's with any active light motion applied. */
void custom_stage_lighting_write_fighters(const struct CustomStage *s, uint32_t slot, uint32_t area, uint32_t descs);

/* ---- Pure parts, for tests ------------------------------------------------ */

/* DOA4 color oscillator (0x82686e80): r = (cos t + 1)*a0 + b0, g = (sin t + 1)*a1 + b1,
   b = (sin 2t + 1)*a2 + b2, a = (cos 2t + 1)*a3 + b3. */
void custom_lighting_oscillate_rgba(const float base[4], const float amp[4], float phase, float period, float out[4]);
/* Apply directional spin or point orbit to one 20-dword light row at frames updates. */
void custom_lighting_apply_motion(const uint32_t base_row[CUSTOM_LIGHTING_LIGHT_WORDS], const CustomLightMotion *m,
    uint32_t frames, uint32_t out_row[CUSTOM_LIGHTING_LIGHT_WORDS]);
/* Evaluate lighting.scenery (including keyframes, spins/orbits, and secondary rigs) into out. */
void custom_lighting_eval_scenery(const struct CustomScenery *s, uint32_t frames, const float camera[16],
    RecompStageScenery *out);
/* Initialize and step projector state (DOA4 0x82689548, 0x82689630, 0x82689970). */
void custom_lighting_projectors_init(const CustomProjectors *p, uint8_t stage_id, CustomLightingState *st);
void custom_lighting_projectors_step(const CustomProjectors *p, CustomLightingState *st, float cam_yaw);
/* Build one spotlight's (u*w, v*w, w) world-space projection rows (DOA4 0x82689838, 0x8268a3c0). */
void custom_lighting_projector_matrix(const CustomProjectors *p, const CustomProjectorSpotState *spot,
    const float camera[16], float at[3][4]);

#endif
