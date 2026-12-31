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
    CUSTOM_PROP_SHATTER = 2,
    CUSTOM_PROP_DOOR = 3,
    CUSTOM_PROP_TURN_MAX = 64,
    CUSTOM_PROP_SHARD_MAX = 2048, /* of all props */
    CUSTOM_PROP_HIT_MAX = 6,      /* a cart's later ones only rock it */
    CUSTOM_PROP_SHARD_LIFE = 1800,
    CUSTOM_PROP_SOUND_SIZE = 24,
    CUSTOM_PROP_WORK_OFFSET = 0x10000u,
};

typedef struct CustomProp {
    uint8_t kind; /* CUSTOM_PROP_* */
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
    uint16_t wall_total; /* the walls of the area it stands in, on a stage with several areas; 0: any */
    float trigger_half; /* half its length, from trigger_pos */
    /* A door that a fighter goes through into the next area: its half turn, in degrees at each update. */
    float turn[CUSTOM_PROP_TURN_MAX];
    unsigned turn_count;
    float fall_drop;    /* how much lower the floor is on the side fall_angle turns to */
    int32_t fade; /* CustomFadePiece index, or -1 */
    bool mirror;  /* also draw in the floor mirror pass */
    /* A shatter prop (DOA4's market stalls and carts): a fighter knocked into its walls, which may turn, swaps
       its models for the broken ones and throws the shards about. It rocks by max_angle, and stays broken
       until the next match. Its walls open unless wall_stays. Shards that break again sound land_sound. */
    uint32_t broken_models[CUSTOM_PROP_MODEL_MAX];
    unsigned broken_count;
    uint16_t shard_first, shard_count, shard_life; /* the longest a shard lies there, in updates */
    bool wall_stays;
    char sound[CUSTOM_PROP_SOUND_SIZE]; /* the event of the stage's sounds that plays when it breaks, or "" */
    char land_sound[CUSTOM_PROP_SOUND_SIZE];
    float sound_pos[3];
} CustomProp;

/* A model whose origin is under its middle, and which is thin from top to bottom, as it comes to lie. */
typedef struct CustomPropShard {
    uint32_t model;
    float pos[3], turn[4]; /* where it starts, and a quaternion */
    /* Metres an update: launch, more or less by vary of it, and anything up to half of spread either way. */
    float launch[3], spread[3], vary;
    float bounce;    /* of its speed, when it lands */
    uint16_t parent; /* 0, or 1 + which of the prop's shards it is a part of, once that has landed */
    bool stays;      /* on a cart: only some of those near the hit fly off */
    bool breaks;     /* into its parts, where it lands */
} CustomPropShard;

typedef struct CustomProps {
    CustomProp items[CUSTOM_PROP_MAX];
    unsigned count;
    CustomPropShard shards[CUSTOM_PROP_SHARD_MAX];
    unsigned shard_count;
} CustomProps;

/* A fighter's hit on a shatter prop. All of the shards that it throws about follow from it. */
typedef struct CustomPropHit {
    uint32_t seed, age;
    float at[2]; /* where the fighter ran into it (x, z) */
} CustomPropHit;

typedef struct CustomPropItemState {
    float angle;
    float vel;
    uint8_t broken; /* a door's: the area the fight was in last */
    uint8_t rest;
    int8_t dir; /* a broken wall's: 1 along fall_angle, -1 against it */
    uint8_t hit_count;
    uint8_t held[2]; /* a fighter who hit it is still knocked about by that */
    uint16_t age;    /* since the last hit; a door's, from 1 while it turns */
    CustomPropHit hits[CUSTOM_PROP_HIT_MAX];
} CustomPropItemState;

typedef struct CustomPropState {
    uint32_t magic;
    uint32_t stage_id;
    uint8_t fighting;
    uint8_t prev_valid;
    uint8_t prev_hit[2];
    uint8_t prev_motion[2];
    uint8_t round, pad;
    float prev_pos[2][3];
    CustomPropItemState items[CUSTOM_PROP_MAX];
} CustomPropState;

void custom_props_state_init(CustomPropState *st, uint8_t stage_id);

void custom_stage_props_reset(const CustomProps *p, uint8_t stage_id, uint32_t slot);

void custom_stage_props_update_and_draw(const CustomProps *p, uint8_t stage_id, uint32_t slot, uint32_t model_table,
    uint32_t model_count, uint32_t frames, const float *fade_alpha, unsigned fade_count, bool suspended);

/* Whether a prop is broken, for what depends on it. */
bool custom_stage_prop_broken(uint32_t slot, unsigned prop);

/* Draws a stage's model at a place in world space (stage space with y one higher), turned by rows. */
void custom_stage_draw_model_at(uint32_t model_table, uint32_t model_count, uint32_t index, const float pos[3],
    const float basis[9], float alpha);

/* Whether a fighter is being knocked about, and whether they then run into one of count walls from first on, moved by
   step since the last update. total is the walls of the area that these are in; 0: any. */
bool custom_stage_fighter_knocked(uint32_t side);
bool custom_stage_walls_hit(unsigned first, unsigned count, unsigned total, float reach, const float pos[3],
    const float step[3]);
/* Whether the camera may see something of a radius there; it takes the middle of the view for its corners. */
bool custom_stage_in_view(const float at[3], float radius);

/* Whether the camera is that near to a place, on the level. */
bool custom_stage_camera_near(const float at[3], float distance);

void custom_stage_props_draw_mirrored(const CustomProps *p, uint8_t stage_id, uint32_t slot, uint32_t model_table,
    uint32_t model_count, uint32_t frames);

/* ---- Pure helpers (unit-tested without guest RAM) -------------------------- */

/* Step one prop for one unsuspended update, applying impact_dir (-1/0/+1). */
void custom_props_step_one(const CustomProp *cfg, CustomPropItemState *st, int impact_dir);

/* Step a door while the fight is in this area. When that changes in a fight it turns, with the half that the fighter at
   pos went through moving as they did. */
void custom_props_step_door(const CustomProp *cfg, CustomPropItemState *st, uint8_t area, bool fighting, const float pos[3]);

/* Which way a wall prop falls (1 or -1) when a fighter knocked about at pos, moved by step since the last
   update, runs into it; 0 when they do not. */
int custom_props_wall_hit(const CustomProp *cfg, const float pos[3], const float step[3]);

/* Whether that fighter runs into the wall from a to b (x, z) within reach. */
bool custom_props_segment_hit(const float a[2], const float b[2], float reach, const float pos[3], const float step[3]);

/* Counts a hit. A cart, which rocks, can be hit again: that throws off more of what is left on it. */
void custom_props_hit(CustomPropItemState *st, uint32_t seed, const float at[2]);
/* Whether shard i stays on its cart. */
bool custom_props_shard_stays(const CustomPropItemState *st, const CustomPropShard *shards, unsigned i);
/* The update in which a shard that flies lands, and the place. floor_at gives the ground's height. */
float custom_props_shard_lands(const CustomPropItemState *st, const CustomPropShard *shards, unsigned i,
    float (*floor_at)(float x, float z), float at[3]);
/* Shard i of a prop at its age: false while or once it is not there. */
bool custom_props_shard(const CustomPropItemState *st, const CustomPropShard *shards, unsigned i, unsigned longest,
    float (*floor_at)(float x, float z), float at[3], float basis[9], float *alpha);

/* How something on feet x and z from its middle rocks, part (0 to 1) of the time since a hit: turns of up to rx and rz
   degrees about x and z, and the lift that keeps its lowest foot on the ground. */
void custom_props_rock(float part, float rx, float rz, const float foot[2], float basis[9], float *lift);

/* Compute the prop's local 3x3 basis and world offset (relative to pos) at frames. */
void custom_props_transform(const CustomProp *cfg, const CustomPropItemState *st, uint32_t frames, float basis[9],
    float offset[3]);

#endif
