/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_CUSTOM_STAGE_LOOSE_H
#define DOA2U_RECOMP_CUSTOM_STAGE_LOOSE_H

#include <stdbool.h>
#include <stdint.h>

/* What comes loose on a custom stage and does not go back until the next match: DOA4's balloons, which fly away, and
   its coconuts. The state lives in the slot's work buffer in guest RAM, so rollback rewinds it. */

enum {
    CUSTOM_BALLOON_GROUP_MAX = 4,
    CUSTOM_BALLOON_MAX = 160, /* of all groups */
    CUSTOM_BALLOON_CART_MODEL_MAX = 4,
    CUSTOM_COCONUT_TREE_MAX = 4,
    CUSTOM_COCONUTS_PER_TREE = 2,
    CUSTOM_LOOSE_SOUND_SIZE = 24,
    CUSTOM_LOOSE_WORK_OFFSET = 0x16000u,
};

typedef struct CustomBalloon {
    uint32_t model;
    float foot[3], length; /* where its string is tied, in the group's space */
} CustomBalloon;

typedef struct CustomBalloonGroup {
    uint32_t cart_models[CUSTOM_BALLOON_CART_MODEL_MAX]; /* what they are tied to: a hit rocks it */
    unsigned cart_model_count;
    float pos[3], yaw;
    uint32_t string_model; /* 1.25 m along x */
    unsigned first, count;
    /* A fighter knocked into these walls cuts some of them, at random, but none of a touch group. */
    uint16_t wall_first, wall_count, wall_total;
    char sound[CUSTOM_LOOSE_SOUND_SIZE];
    /* A fighter who touches one may pop it or cut it, and a fall into these areas (a bit each) cuts all. */
    bool touch;
    char pop_sound[CUSTOM_LOOSE_SOUND_SIZE];
    uint32_t fall_areas;
    /* How they fly: metres per update squared up, and along x and z until drift_time, then steadily. */
    float lift, drift[2];
    uint32_t drift_time;
    int32_t fade; /* CustomFadePiece index, or -1 */
} CustomBalloonGroup;

typedef struct CustomCoconutTree {
    float foot[3], top[3];
    uint16_t wall_first, wall_count;
} CustomCoconutTree;

typedef struct CustomLoose {
    CustomBalloonGroup groups[CUSTOM_BALLOON_GROUP_MAX];
    CustomBalloon balloons[CUSTOM_BALLOON_MAX];
    unsigned group_count, balloon_count;
    uint32_t coconut_model;
    CustomCoconutTree trees[CUSTOM_COCONUT_TREE_MAX];
    unsigned tree_count;
    uint16_t tree_wall_total;
} CustomLoose;

typedef struct CustomCoconutState {
    uint8_t phase; /* CUSTOM_COCONUT_* */
    uint8_t target; /* 0, 1 or CUSTOM_COCONUT_NOBODY */
    uint16_t timer;
    float at[3], move[3];
} CustomCoconutState;

enum {
    CUSTOM_COCONUT_HANGS = 0, CUSTOM_COCONUT_SHAKEN, CUSTOM_COCONUT_FALLS, CUSTOM_COCONUT_BOUNCED, CUSTOM_COCONUT_LIES,
    CUSTOM_COCONUT_NOBODY = 2,
    CUSTOM_BALLOON_GONE = 0xffff,
};

typedef struct CustomLooseState {
    uint32_t magic, stage_id, seed;
    uint8_t fighting, round, prev_valid, pad;
    float prev_pos[2][3];
    uint16_t rock[CUSTOM_BALLOON_GROUP_MAX]; /* updates left */
    uint16_t flown[CUSTOM_BALLOON_MAX]; /* updates since it was cut; 0: tied */
    CustomCoconutState coconuts[CUSTOM_COCONUT_TREE_MAX * CUSTOM_COCONUTS_PER_TREE];
} CustomLooseState;

/* The fighters as a coconut sees them. */
typedef struct CustomCoconutFighter {
    float head[3];
    bool stands; /* alive and in the plain standing idle: it aims at them, and hurts them */
} CustomCoconutFighter;

typedef enum CustomCoconutEvent {
    CUSTOM_COCONUT_NOTHING = 0, CUSTOM_COCONUT_HITS, CUSTOM_COCONUT_GLANCES, CUSTOM_COCONUT_LANDS,
} CustomCoconutEvent;

void custom_stage_loose_reset(const CustomLoose *l, uint8_t stage_id, uint32_t slot);
void custom_stage_loose_update_and_draw(const CustomLoose *l, uint8_t stage_id, uint32_t slot, uint32_t model_table,
    uint32_t model_count, uint32_t frames, const float *fade_alpha, unsigned fade_count, bool suspended);

/* ---- Pure helpers ---------------------------------------------------------- */

/* How far balloon i of a group has flown so many updates after it was cut. */
void custom_balloon_flight(const CustomBalloonGroup *g, unsigned i, unsigned updates, float out[3]);
/* Where the wind holds balloon i's knot, from the foot of its string. */
void custom_balloon_lean(const CustomBalloonGroup *g, unsigned i, float length, uint32_t frames, float out[3]);
/* One update of a coconut over a floor. *side is whom it hits. */
CustomCoconutEvent custom_coconut_step(const CustomCoconutTree *tree, CustomCoconutState *c,
    const CustomCoconutFighter fighters[2], float floor, unsigned *side);

#endif
