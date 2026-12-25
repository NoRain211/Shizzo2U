/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_CUSTOM_STAGE_RIBBONS_H
#define DOA2U_RECOMP_CUSTOM_STAGE_RIBBONS_H

#include <stdbool.h>
#include <stdint.h>

/* Data-driven procedural electric-arc / lightning-ribbon effects for custom
   stages (docs/stages.md, sections 2.6 and 4.4; ported from DOA3's Pancratium
   ribbon renderer: 0x0265f0..0x026750, 0x12d090, 0x12f5a0, 0x12faf0,
   0x12ffb0, 0x1301a0, 0x130830, 0x1318d0, 0x131a00).

   All mutable runtime state (arc slots, strike bolt slots, noise table, RNG)
   lives in the stage slot's 256 KB work buffer in guest RAM so rollback
   snapshots rewind it deterministically. */

enum {
    CUSTOM_ARC_GAP_MAX = 16,
    CUSTOM_ARC_GAP_FADE_MAX = 6,
    CUSTOM_ARC_PYLON_MAX = 16,
    CUSTOM_ARC_STRIKE_MAX = 16,
    CUSTOM_ARC_MODELS_PER_STYLE = 4,
    CUSTOM_ARC_FENCE_SLOTS = 48,
    CUSTOM_ARC_BOLT_SLOTS = 12,
    CUSTOM_ARC_NOISE_LEN = 1024,
    CUSTOM_ARC_WORK_OFFSET = 0x2000u,
};

typedef struct CustomArcGap {
    /* Three left-pillar pins [0..2] and three right-pillar pins [3..5] in
       world coordinates. */
    float pins[6][3];
    /* Model indices whose fade alpha < 1.0 hides this gap's arcs. */
    uint32_t fade_models[CUSTOM_ARC_GAP_FADE_MAX];
    unsigned fade_model_count;
} CustomArcGap;

typedef struct CustomArcPylon {
    float pos[3];
    int32_t gap_index; /* adjacent gap index into gaps[] */
} CustomArcPylon;

typedef struct CustomArcs {
    bool enabled;
    int32_t orb_model;                                /* endpoint flare quad model, or -1 */
    uint32_t thin_models[CUSTOM_ARC_MODELS_PER_STYLE];  /* 4 animated frames for ambient/bolt arcs */
    uint32_t thick_models[CUSTOM_ARC_MODELS_PER_STYLE]; /* 4 animated frames for charged fence arcs */
    float sphere_scale;
    CustomArcGap gaps[CUSTOM_ARC_GAP_MAX];
    unsigned gap_count;
    CustomArcPylon pylons[CUSTOM_ARC_PYLON_MAX];
    unsigned pylon_count;
    /* Ambient pylon sparks (DOA3 0x12faf0). */
    uint32_t ambient_chance; /* 1 in N unsuspended frames when no strike is active */
    float ambient_width;
    float ambient_jitter;
    float ambient_orb_scale;
    float ambient_sag;
    uint16_t ambient_segments;
    uint16_t ambient_lifetime;
    /* Near-strike charged fence surge (DOA3 0x1301a0). */
    float fence_width;
    float fence_jitter;
    float fence_orb_scale;
    uint16_t fence_segments;
    uint16_t fence_lifetime;
    /* Near-strike pylon branch bolts (DOA3 0x1301a0). */
    float branch_width;
    float branch_jitter;
    float branch_orb_scale;
    uint16_t branch_segments;
    uint16_t branch_lifetime;
    /* Near/far sky lightning bolts (DOA3 0x1301a0, 0x130830). */
    float bolt_width;
    float bolt_jitter;
    float bolt_orb_scale;
    float bolt_top_y;
    uint16_t bolt_segments;
    uint16_t bolt_lifetime;
    uint16_t far_bolt_segments;
    uint16_t far_fork_segments;
    uint16_t far_fork_min;
    uint16_t far_fork_max;
} CustomArcs;

/* One active ribbon slot (stored in guest RAM). */
typedef struct CustomRibbonSlot {
    float p[4][3];      /* endpoints p[0], p[3] and interior Lagrange controls p[1], p[2] */
    float width;        /* billboarded segment half-width */
    float alpha;        /* peak alpha */
    float jitter;       /* interior vertex jitter amplitude */
    float orb_scale;    /* endpoint orb flare scale */
    int16_t life;       /* remaining updates; < 0 means inactive */
    int16_t max_life;   /* initial lifetime (last quarter fades out) */
    uint16_t noise_idx; /* advances +8 per unsuspended update while not fading */
    uint8_t anim_frame; /* advances +1 per unsuspended update while not fading */
    uint8_t segments;   /* subdivision count (>= 1) */
    uint8_t curved;     /* 1 = 4-point Lagrange curve, 0 = linear segment */
    uint8_t thick;      /* 0 = thin_models, 1 = thick_models */
    int8_t gap_index;   /* 0..gap_count-1 for fade gating, or -1 */
    uint8_t pad;
} CustomRibbonSlot;

/* Complete guest-RAM state for a stage slot's ribbons. */
typedef struct CustomRibbonState {
    uint32_t magic;
    uint32_t stage_id;
    uint32_t rng;
    int32_t last_strike_left;
    uint8_t models_prepared;
    uint8_t pad[3];
    CustomRibbonSlot fence[CUSTOM_ARC_FENCE_SLOTS];
    CustomRibbonSlot bolts[CUSTOM_ARC_BOLT_SLOTS];
    float noise[CUSTOM_ARC_NOISE_LEN];
} CustomRibbonState;

/* Storm and fade inputs passed from custom_stage_effects. */
typedef struct CustomRibbonStepContext {
    bool suspended;
    int32_t strike_left;
    bool strike_far;
    uint8_t strike_target;
    const float (*near_strikes)[3];
    unsigned near_strike_count;
    const float (*far_strikes)[3];
    unsigned far_strike_count;
    /* Per-gap visibility bitmask (bit g = 1 means gap g is visible). */
    uint32_t visible_gaps_mask;
    /* Gaps a fighter was shocked at this update (bit g: gap g): each sparks
       twice, as DOA3 pancratium_electrocution_update (0x12fc30) does. */
    uint32_t shock_gaps;
} CustomRibbonStepContext;

/* Default Pancratium-compatible field values before JSON overrides. */
void custom_ribbons_config_defaults(CustomArcs *arcs);

/* Reset guest-RAM ribbon state on stage slot load. */
void custom_stage_ribbons_reset(const CustomArcs *arcs, uint8_t stage_id, uint32_t slot);

/* Step simulation and draw all active arcs, orbs, and lightning bolts using
   DOA2U's model draw path with additive blending. */
void custom_stage_ribbons_update_and_draw(const CustomArcs *arcs, uint8_t stage_id, uint32_t slot,
    uint32_t model_table, uint32_t model_count, const CustomRibbonStepContext *ctx);

/* ---- Pure functions (unit-tested without guest RAM) ------------------------ */

/* Initialize a CustomRibbonState deterministically for stage_id. */
void custom_ribbons_state_init(CustomRibbonState *st, uint8_t stage_id);

/* Advance the ribbon simulation one frame (ambient sparks + strike bursts). */
void custom_ribbons_step(const CustomArcs *arcs, CustomRibbonState *st, const CustomRibbonStepContext *ctx);

/* 4-point Lagrange interpolation at t in [0, 1] with interior nodes t1, t2
   (DOA3 0x0265f0 / 0x0266e0). */
void custom_ribbons_lagrange_point(const float p[4][3], float t1, float t2, float t, float out[3]);

/* Compute camera-facing ribbon segment midpoint and 3x3 row-vector basis
   (DOA3 0x12d090): row 0 = dir * 0.5, row 1 = side * width, row 2 = normal. */
void custom_ribbons_segment_basis(const float p0[3], const float p1[3], const float eye[3], float width,
    float midpoint[3], float basis[9]);

/* Compute endpoint orb position (pulled 0.2m toward camera) and flickering
   scale (DOA3 0x12f5a0). */
void custom_ribbons_orb_transform(const float pos[3], const float eye[3], float noise_sample, float orb_scale,
    float out_pos[3], float *out_scale);

/* Compute the effective draw alpha for a slot at its current remaining life,
   and whether the slot is still in its un-faded animated phase. */
float custom_ribbons_slot_alpha(const CustomRibbonSlot *slot, bool *animating_out);

#endif
