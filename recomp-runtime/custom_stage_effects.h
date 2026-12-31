/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_CUSTOM_STAGE_EFFECTS_H
#define DOA2U_RECOMP_CUSTOM_STAGE_EFFECTS_H

#include "custom_stage_bundle.h"

#include <stdbool.h>
#include <stdint.h>

/* A custom stage's "effects" (docs/stages.md, section 2.6), run from
   custom_stages.c's stage update. Their state lives in the slot's work buffer
   in guest RAM, so a rollback rewinds it, and time is the count of stage
   updates the game ran unsuspended since the stage loaded. */

/* At a slot load: start the effects over. */
void custom_stage_effects_reset(const CustomStage *s, uint32_t slot);
/* Before the placements are drawn: step the effects one update. */
void custom_stage_effects_begin(const CustomStage *s, uint32_t slot);
/* Draws one placement under the current matrix: faded when it is a fade
   piece, under its own lights when a light rig names it. */
void custom_stage_effects_draw_model(const CustomStage *s, uint32_t slot, uint32_t model_index, uint32_t model);
/* After the placements: the flipbooks. */
/* Starts a reaction (a move) on a fighter whom something of the stage hits, and takes its damage off them. */
void custom_stage_hurt(uint32_t side, uint32_t reaction, uint32_t damage);
void custom_stage_effects_end(const CustomStage *s, uint32_t slot, uint32_t model_table, uint32_t model_count);
/* What a wet road mirrors. Vehicles are where the last update left them. */
void custom_stage_effects_draw_mirrored(const CustomStage *s, uint32_t slot, uint32_t model_table, uint32_t model_count);
/* Where a vehicle is on a lane segment, this many updates in, and the way it faces. */
void custom_effects_lane_point(const CustomLaneSegment *s, uint32_t frame, float at[3], float heading[3]);
/* The way a vehicle takes that left the other lane for this one at that update of its segment. */
CustomLaneSegment custom_effects_swerve(const CustomTraffic *t, unsigned lane, unsigned segment, uint32_t frame);
typedef enum CustomVehicleContact {
    CUSTOM_VEHICLE_APART,
    CUSTOM_VEHICLE_FRONT,
    CUSTOM_VEHICLE_SIDE,
} CustomVehicleContact;

typedef enum CustomVehicleHit {
    CUSTOM_VEHICLE_MISS,
    CUSTOM_VEHICLE_RECOIL, /* leaps aside over it, unhurt */
    CUSTOM_VEHICLE_GLANCE, /* staggers aside */
    CUSTOM_VEHICLE_LAUNCH, /* thrown up, while it drives on below */
} CustomVehicleHit;

typedef struct CustomVehicleVictim {
    CustomVehicleContact contact;
    CustomVehicleHit struck; /* how a vehicle hit it before, while it still reacts */
    uint16_t move, life;
    uint8_t motion, event; /* the game's motion class; 1 in a hold's live frames */
    bool airborne;
} CustomVehicleVictim;

/* How a vehicle at at touches a fighter's points; turn holds its right, up and front axes. */
CustomVehicleContact custom_effects_vehicle_contact(const CustomVehicleType *v, const float at[3], const float turn[9],
    const float points[][3], unsigned point_count);

/* What a vehicle does to the two fighters. */
void custom_effects_vehicle_hits(const CustomVehicleVictim victims[2], CustomVehicleHit hits[2]);

/* After wind_reset_for_stage: the stage's own wind_gust_configure record. */
void custom_stage_effects_wind(const CustomStage *s, uint32_t slot);

/* ---- Pure parts, for tests ------------------------------------------------ */

/* Whether the segment p-q passes through the triangle a, b, c. */
bool custom_effects_segment_hits_triangle(const float p[3], const float q[3], const float a[3], const float b[3],
    const float c[3]);
/* The distance from p to the nearest point of the triangle a, b, c. */
float custom_effects_point_triangle_distance(const float p[3], const float a[3], const float b[3], const float c[3]);
/* Whether a fade piece hides one of the fighters from the eye, or sits within
   near of it (pancratium_occluder_fade_update, DOA3 0x12e130). */
bool custom_effects_piece_hides(const CustomEffects *e, const CustomFadePiece *p, const float eye[3],
    const float fighters[][3], unsigned fighter_count, float near);
/* Set the vertices of model into between those of two poses of it, for a cloth. False if they do not match. */
bool custom_effects_blend_models(uint32_t from, uint32_t to, float share, uint32_t into);

/* The flipbook frame (a model index) an instance shows after frames updates. */
uint32_t custom_effects_flipbook_frame(const CustomFlipbook *f, const CustomFlipbookInstance *in, uint32_t frames);
/* An instance's local basis (scale, then the rotations in rot_order, with the
   wobble) after frames updates, for row vectors as the game's matrices are. */
void custom_effects_flipbook_basis(const CustomFlipbook *f, const CustomFlipbookInstance *in, uint32_t frames,
    float basis[9]);
/* Steps one rain lane's station alphas (DOA4 0x825b9508). */
void custom_effects_rain_step_lane(const CustomRain *r, const CustomRainLane *lane, const float eye[3],
    const float look[3], float alphas[CUSTOM_RAIN_STATION_MAX]);
/* Distance and grazing-angle alpha of one rain curtain (DOA4 0x825ba160). */
float custom_effects_rain_alpha(const CustomRain *r, const float pos[3], float yaw_deg, const float graze[2],
    const float eye[3], float base_alpha);

#endif
