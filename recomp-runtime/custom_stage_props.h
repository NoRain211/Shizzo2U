/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_CUSTOM_STAGE_PROPS_H
#define DOA2U_RECOMP_CUSTOM_STAGE_PROPS_H

#include <stdbool.h>
#include <stdint.h>

/* Interactive stage props for custom stages (swinging props like DOA4 TS2
   gongs at 0x82f34f20 and breakable/toppling panels like DOA4 NY shoji at
   0x834be7e0). Mutable state lives in the stage slot's 256 KB work buffer
   in guest RAM so rollback snapshots rewind it deterministically. */

enum {
    CUSTOM_PROP_MAX = 32,
    CUSTOM_PROP_MODEL_MAX = 4,
    CUSTOM_PROP_SWING = 0,
    CUSTOM_PROP_BREAK = 1,
    CUSTOM_PROP_WORK_OFFSET = 0x10000u,
};

typedef struct CustomProp {
    uint8_t kind; /* CUSTOM_PROP_SWING or CUSTOM_PROP_BREAK */
    uint8_t axis; /* local rotation axis: 0=X, 1=Y, 2=Z */
    uint8_t pad[2];
    uint32_t models[CUSTOM_PROP_MODEL_MAX];
    unsigned model_count;
    float pos[3];
    float rot[3];
    float scale[3];
    char rot_order[4];
    float trigger_pos[3];
    float trigger_radius;
    /* Swing parameters (degrees and per-update steps). */
    float ambient_amp;
    uint32_t ambient_period;
    uint32_t phase;
    float impulse;
    float stiffness;
    float damping;
    float max_angle;
    /* Break/topple parameters (degrees and world slide offset). */
    float fall_angle;
    float fall_accel;
    float fall_slide[3];
    /* A break prop that stands as a wall: its segments in the area's wall table, which open while it
       is broken. A fighter knocked into it breaks it, and it falls away from them. */
    uint16_t wall_first, wall_count;
    uint8_t wall_type;
    float trigger_half; /* half its length, from trigger_pos */
    float fall_drop;    /* how much lower the floor is on the side fall_angle turns to */
    int32_t fade; /* CustomFadePiece index, or -1 */
    bool mirror;  /* also draw in the floor mirror pass */
} CustomProp;

typedef struct CustomProps {
    CustomProp items[CUSTOM_PROP_MAX];
    unsigned count;
} CustomProps;

typedef struct CustomPropItemState {
    float angle;
    float vel;
    uint8_t broken;
    uint8_t rest;
    int8_t dir; /* a broken wall's: 1 along fall_angle, -1 against it */
    uint8_t pad;
} CustomPropItemState;

typedef struct CustomPropState {
    uint32_t magic;
    uint32_t stage_id;
    uint8_t fighting;
    uint8_t prev_valid;
    uint8_t prev_hit[2];
    uint8_t prev_motion[2];
    uint8_t pad[2];
    float prev_pos[2][3];
    CustomPropItemState items[CUSTOM_PROP_MAX];
} CustomPropState;

void custom_props_state_init(CustomPropState *st, uint8_t stage_id);

void custom_stage_props_reset(const CustomProps *p, uint8_t stage_id, uint32_t slot);

void custom_stage_props_update_and_draw(const CustomProps *p, uint8_t stage_id, uint32_t slot, uint32_t model_table,
    uint32_t model_count, uint32_t frames, const float *fade_alpha, unsigned fade_count, bool suspended);

void custom_stage_props_draw_mirrored(const CustomProps *p, uint8_t stage_id, uint32_t slot, uint32_t model_table,
    uint32_t model_count, uint32_t frames);

/* ---- Pure helpers (unit-tested without guest RAM) -------------------------- */

/* Step one prop for one unsuspended update, applying impact_dir (-1/0/+1). */
void custom_props_step_one(const CustomProp *cfg, CustomPropItemState *st, int impact_dir);

/* Which way a wall prop falls (1 or -1) when a fighter knocked about at pos, moved by step since the last
   update, runs into it; 0 when they do not. */
int custom_props_wall_hit(const CustomProp *cfg, const float pos[3], const float step[3]);

/* Compute the prop's local 3x3 basis and world offset (relative to pos) at frames. */
void custom_props_transform(const CustomProp *cfg, const CustomPropItemState *st, uint32_t frames, float basis[9],
    float offset[3]);

#endif
