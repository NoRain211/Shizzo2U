/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_CUSTOM_STAGE_ACTORS_H
#define DOA2U_RECOMP_CUSTOM_STAGE_ACTORS_H

#include <stdbool.h>
#include <stdint.h>

/* People and animals of a custom stage that play DOA4's own clips bone by bone. Their mutable state lives in the
   slot's work buffer in guest RAM, so rollback rewinds it. */

enum {
    CUSTOM_ACTOR_RIG_MAX = 4,
    CUSTOM_ACTOR_BONE_MAX = 17,
    CUSTOM_ACTOR_CLIP_MAX = 32,
    CUSTOM_ACTOR_KEY_VALUES = 0x28000, /* of all clips */
    CUSTOM_VENDOR_MAX = 8,
    CUSTOM_VENDOR_REACTION_MAX = 8,
    CUSTOM_CHICKEN_MAX = 8,
    CUSTOM_GULL_FRAMES = 39,
    CUSTOM_GULL_FLOCK_MAX = 4,
    CUSTOM_ACTOR_WORK_OFFSET = 0x15000u,
};

typedef struct CustomActorRig {
    uint32_t models[CUSTOM_ACTOR_BONE_MAX];
    int8_t parents[CUSTOM_ACTOR_BONE_MAX]; /* an earlier bone; -1 for the root */
    float binds[CUSTOM_ACTOR_BONE_MAX][3];
    unsigned bone_count;
} CustomActorRig;

/* Key i is the pose at frame i * step, the last one at the last frame. A key is the root's place in 1/8192 m and each
   bone's turn as a quaternion (x, y, z, w) in 1/32767. */
typedef struct CustomActorClip {
    uint32_t frames, step, first;
    unsigned bone_count;
} CustomActorClip;

/* A clip and the updates until the next one is chosen. */
typedef struct CustomActorAct { uint8_t clip; uint16_t time; } CustomActorAct;

typedef struct CustomVendor {
    uint8_t rig, prop; /* the prop that startles them when it breaks */
    float pos[3], yaw;
    CustomActorAct idle, still;
} CustomVendor;

/* What a chicken does; each has its clip. The first four are idles. */
enum {
    CUSTOM_CHICKEN_IDLE = 0, CUSTOM_CHICKEN_SITS = 3, CUSTOM_CHICKEN_IDLES = 4,
    CUSTOM_CHICKEN_WALK_START = 4, CUSTOM_CHICKEN_WALK, CUSTOM_CHICKEN_WALK_LONG, CUSTOM_CHICKEN_WALK_STOP,
    CUSTOM_CHICKEN_RUN_START, CUSTOM_CHICKEN_RUN, CUSTOM_CHICKEN_RUN_LONG, CUSTOM_CHICKEN_RUN_STOP,
    CUSTOM_CHICKEN_SPEED_UP, CUSTOM_CHICKEN_SLOW_DOWN, CUSTOM_CHICKEN_FLEE, CUSTOM_CHICKEN_ACTS,
};

/* They sit at home until a prop breaks, then run to a place in scatter, and from then on roam. */
typedef struct CustomChickens {
    uint8_t rig, prop, clips[CUSTOM_CHICKEN_ACTS];
    unsigned count;
    float homes[CUSTOM_CHICKEN_MAX][3];
    float scatter[3], roam[3]; /* x, z, radius */
    uint16_t wall_total;       /* the walls of the area they live in; elsewhere they wait */
} CustomChickens;

/* Seagulls, each on an ellipse of its own, stretched along z and turned; speed is in 1/65536 turn an update. */
typedef struct CustomGullFlock {
    unsigned count;
    float center[2], stretch, turn, radius[2], height[2], speed;
} CustomGullFlock;

typedef struct CustomActors {
    CustomActorRig rigs[CUSTOM_ACTOR_RIG_MAX];
    CustomActorClip clips[CUSTOM_ACTOR_CLIP_MAX];
    CustomVendor vendors[CUSTOM_VENDOR_MAX];
    CustomActorAct reactions[CUSTOM_VENDOR_REACTION_MAX];
    CustomChickens chickens;
    uint32_t gull_frames[CUSTOM_GULL_FRAMES]; /* one an update */
    CustomGullFlock flocks[CUSTOM_GULL_FLOCK_MAX];
    unsigned rig_count, clip_count, vendor_count, reaction_count, flock_count;
    uint32_t key_values;
    int16_t keys[CUSTOM_ACTOR_KEY_VALUES];
} CustomActors;

/* What an actor plays: age updates of a clip from a frame, blending in from a pose of the one before. */
typedef struct CustomActorPlay {
    uint8_t clip, from_clip;
    uint16_t start, from_frame, age;
} CustomActorPlay;

typedef struct CustomVendorState {
    CustomActorPlay play;
    uint16_t time;
    uint8_t startled, idle;
} CustomVendorState;

typedef struct CustomChickenState {
    CustomActorPlay play;
    uint8_t act, out; /* out: updates since it left home, 101 at most */
    uint16_t since; /* updates since it chose its goal */
    float at[3], way[2], goal[2];
} CustomChickenState;

typedef struct CustomActorsState {
    uint32_t magic, stage_id, seed;
    CustomVendorState vendors[CUSTOM_VENDOR_MAX];
    CustomChickenState chickens[CUSTOM_CHICKEN_MAX];
} CustomActorsState;

typedef struct CustomActorPose {
    float root[3];
    float turns[CUSTOM_ACTOR_BONE_MAX][4];
} CustomActorPose;

/* Whether every clip's keys, and every index of rigs, clips and props, are within bounds. */
bool custom_actors_valid(const CustomActors *a, unsigned prop_count);
void custom_stage_actors_reset(const CustomActors *a, uint8_t stage_id, uint32_t slot);
void custom_stage_actors_update_and_draw(const CustomActors *a, uint8_t stage_id, uint32_t slot, uint32_t model_table,
    uint32_t model_count, uint32_t frames, bool suspended);

/* ---- Pure helpers ---------------------------------------------------------- */

void custom_actor_pose(const CustomActors *a, unsigned clip, float frame, CustomActorPose *out);
/* The frame a play is at: past its end a clip goes on at frame 1. */
unsigned custom_actor_frame(const CustomActorClip *clip, const CustomActorPlay *play);
void custom_actor_start(const CustomActors *a, CustomActorPlay *play, unsigned clip, unsigned frame);
/* One update of a vendor; broken: whether their stall is. */
void custom_vendor_step(const CustomActors *a, const CustomVendor *v, CustomVendorState *st, uint32_t *seed, bool broken);
/* One update of a chicken that is out; push turns it away from walls and others. */
void custom_chicken_step(const CustomActors *a, CustomChickenState *st, uint32_t *seed, const float push[2],
    const float fighters[2][3]);
/* Where gull i of a flock is after some updates. */
void custom_gull_place(const CustomGullFlock *f, unsigned i, float updates, float out[3]);
/* Each bone's rows and place in the actor's own space. */
void custom_actor_bones(const CustomActorRig *rig, const CustomActorPose *pose, float rows[][9], float places[][3]);

#endif
