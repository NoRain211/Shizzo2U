/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_CUSTOM_STAGE_BUNDLE_H
#define DOA2U_RECOMP_CUSTOM_STAGE_BUNDLE_H

#include "custom_stage_hazards.h"
#include "custom_stage_lighting.h"
#include "custom_stage_particles.h"
#include "custom_stage_actors.h"
#include "custom_stage_loose.h"
#include "custom_stage_props.h"
#include "custom_stage_ribbons.h"
#include "custom_stage_sounds.h"
#include "custom_stage_vault.h"
#include "xbox_memory_layout.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Internal host-side bundle discovery, stage.json parsing, and collision.bin
   validation for custom_stages.c. No guest memory or register dependencies. */

enum {
    CUSTOM_STAGE_MAX = 8,
    CUSTOM_MODEL_MAX = 640,
    CUSTOM_AREA_MAX = 16,
    CUSTOM_TRANSITION_MAX = 16,
    CUSTOM_NEXT_AREA_MAX = 4,
    CUSTOM_START_MAX = 8,
    CUSTOM_MODEL_TABLE_MAX = 640,
    CUSTOM_PATH_SIZE = 1024,
    CUSTOM_NAME_SIZE = 64,
    CUSTOM_XPR_HEADER_LIMIT = 0x600000u, /* the game's .xpr slot */
    CUSTOM_XPR_DATA_LIMIT = XBOX_STAGE_DATA_SLOT_SIZE,
    CUSTOM_BIN_LIMIT = 0x80000u,
    CUSTOM_XPR_MAGIC = 0x30525058u,
    CUSTOM_RETAIL_STAGE_LIMIT = 0x47u,
    CUSTOM_LIGHT_COUNT = 4,
    CUSTOM_LIGHT_WORDS = 20,
    CUSTOM_FOG_WORDS = 8,
    /* "effects" (docs/stages.md, section 2.6) */
    CUSTOM_FADE_MAX = 192,
    CUSTOM_OCCLUDER_VERTEX_MAX = 1024,
    CUSTOM_OCCLUDER_TRIANGLE_MAX = 1024,
    CUSTOM_FLIPBOOK_MAX = 64,
    CUSTOM_FLIPBOOK_FRAME_MAX = 64,
    CUSTOM_FLIPBOOK_INSTANCE_MAX = 64,
    CUSTOM_LIGHT_POOL_MAX = 16,
    CUSTOM_LIGHT_RIG_MAX = 8,
    CUSTOM_RIG_MODEL_MAX = 16,
    CUSTOM_STRIKE_MAX = 16,
    CUSTOM_WIND_BYTES = 52,
    CUSTOM_VEHICLE_MAX = 32,
    CUSTOM_VEHICLE_TYPE_MAX = 8,
    CUSTOM_VEHICLE_MODEL_MAX = 24,
    CUSTOM_WHEEL_MAX = 8,
    CUSTOM_LANE_MAX = 8,
    CUSTOM_LANE_SEGMENT_MAX = 8,
    CUSTOM_CHANCE_MAX = 8,
    CUSTOM_RAIN_LANE_MAX = 4,
    CUSTOM_RAIN_STATION_MAX = 16,
    CUSTOM_RAIN_FIXED_MAX = 32,
};

/* A piece that fades out while it hides a fighter from the camera, or sits
   in front of the camera: its occluder is a triangle mesh in stage space. */
typedef struct CustomFadePiece {
    uint32_t model_index;
    float min_alpha;
    float sphere[4];
    uint16_t first_vertex, vertex_count, first_triangle, triangle_count;
} CustomFadePiece;

typedef struct CustomFlipbookInstance {
    float pos[3], rot[3], scale[3];
    uint32_t phase;
    int32_t fade; /* the CustomFadePiece whose alpha it takes, or -1 */
} CustomFlipbookInstance;

/* Models drawn in turn as one looping animation, with a per-update spin and a
   sine wobble on each axis. rot_order names the rotations in the order their
   matrices multiply after the scale, as "xyz" does for a placement's rot. */
typedef struct CustomFlipbook {
    uint32_t frames[CUSTOM_FLIPBOOK_FRAME_MAX];
    unsigned frame_count, instance_count;
    uint32_t period;
    float rot[3];
    float spin[3]; /* degrees per unsuspended update on each axis */
    float wobble[3];
    uint32_t wobble_period[3];
    char rot_order[4];
    bool hidden, unmirrored; /* only in the mirror image, or never in it */
    float clear; /* an instance is not drawn with the camera nearer than this, level */
    int32_t blend_into; /* the model whose vertices are set between two frames and drawn, or -1 */
    CustomFlipbookInstance instances[CUSTOM_FLIPBOOK_INSTANCE_MAX];
} CustomFlipbook;

/* Models drawn with their own four lights: each a light_pool entry, or -1 for
   the stage's light. A storm flash swaps in flash_lights while it lasts. */
typedef struct CustomLightRig {
    uint32_t models[CUSTOM_RIG_MODEL_MAX];
    unsigned model_count;
    int8_t lights[CUSTOM_LIGHT_COUNT], flash_lights[CUSTOM_LIGHT_COUNT];
    bool has_flash;
} CustomLightRig;

/* Lightning: a strike at random, which lights the stage from above (light 0,
   with the others dimmed) while it lasts and moves the flash pool light to it.
   A near strike lets the fade pieces fade out whole. */
typedef struct CustomStorm {
    bool enabled;
    uint32_t delay, cooldown, duration, flash_frames, flash_fade, flash_peak;
    uint32_t chance, far_chance; /* one in N frames, 0 never */
    float flash_height, ambient_dim, flash_base, flash_flicker, light_dim;
    float strikes[CUSTOM_STRIKE_MAX][3], far_strikes[CUSTOM_STRIKE_MAX][3];
    unsigned strike_count, far_strike_count;
    int32_t flash_light, dim_light; /* light_pool entries, or -1 */
} CustomStorm;

/* A stretch of a lane: a Hermite curve driven in this many updates. */
typedef struct CustomLaneSegment {
    float from[3], from_tangent[3], to[3], to_tangent[3];
    uint32_t frames;
    int32_t swerve[3]; /* the first and last update at which a vehicle may leave it, and the lane it changes to */
} CustomLaneSegment;

/* A vehicle's front is its +z side. A wheel left of the middle is turned around. */
typedef struct CustomVehicleType {
    uint32_t models[CUSTOM_VEHICLE_MODEL_MAX], wheel_models[CUSTOM_VEHICLE_MODEL_MAX];
    unsigned model_count, wheel_model_count, wheel_count;
    float wheels[CUSTOM_WHEEL_MAX][3], wheel_spin; /* degrees an update */
    float hit_low[3], hit_high[3];   /* the box that hits a fighter, around the vehicle's origin */
    float body_low[3], body_high[3]; /* the vehicle itself; without it the same */
    bool siren;
    float hit_direct;    /* nearer its middle than this a hit is one from the front */
    uint32_t hit_damage; /* 0: it hits no one */
} CustomVehicleType;

/* Vehicles that drive through at random. The more of them on the road, the
   smaller the chance of the next. */
typedef struct CustomTraffic {
    CustomVehicleType types[CUSTOM_VEHICLE_TYPE_MAX];
    uint8_t vehicles[CUSTOM_VEHICLE_MAX]; /* each one's type */
    CustomLaneSegment lanes[CUSTOM_LANE_MAX][CUSTOM_LANE_SEGMENT_MAX];
    unsigned type_count, vehicle_count, lane_count, segment_counts[CUSTOM_LANE_MAX];
    uint32_t interval; /* the fewest updates between two */
    int32_t chances[CUSTOM_CHANCE_MAX]; /* one in N each update, by how many drive; the last repeats */
    unsigned chance_count;
    /* A vehicle changes lanes for a fighter in its own, at most swerve_ahead metres before it and swerve_aside
       beside it. In swerve_frames updates it gets as far as it would drive in swerve_advance; 0: it never does. */
    float swerve_ahead, swerve_aside;
    uint32_t swerve_every, swerve_frames, swerve_advance;
} CustomTraffic;

/* Camera-sorted rain curtain lanes and fixed curtains (DOA4 CP 0x825b9508, 0x825b9b00). */
typedef struct CustomRainLane {
    uint32_t cylinder_model, sheet_model;
    float cylinder_graze[2], sheet_graze[2];
    float sheet_yaw;
    float stations[CUSTOM_RAIN_STATION_MAX][3];
    unsigned station_count;
} CustomRainLane;

typedef struct CustomRainFixed {
    uint32_t model;
    float pos[3], yaw;
    float graze[2];
    bool distance_fade;
} CustomRainFixed;

typedef struct CustomRain {
    bool enabled;
    float near_min, near_max, far_min, far_max;
    float fade_step;
    CustomRainLane lanes[CUSTOM_RAIN_LANE_MAX];
    unsigned lane_count;
    CustomRainFixed fixed[CUSTOM_RAIN_FIXED_MAX];
    unsigned fixed_count;
} CustomRain;

typedef struct CustomEffects {
    CustomFadePiece fades[CUSTOM_FADE_MAX];
    unsigned fade_count;
    float fade_reach, fade_rate, fade_cut, fade_near;
    float occluder_vertices[CUSTOM_OCCLUDER_VERTEX_MAX][3];
    uint16_t occluder_triangles[CUSTOM_OCCLUDER_TRIANGLE_MAX][3];
    unsigned occluder_vertex_count, occluder_triangle_count;
    CustomFlipbook flipbooks[CUSTOM_FLIPBOOK_MAX];
    unsigned flipbook_count;
    uint32_t light_pool[CUSTOM_LIGHT_POOL_MAX][CUSTOM_LIGHT_WORDS];
    unsigned light_pool_count;
    CustomLightRig rigs[CUSTOM_LIGHT_RIG_MAX];
    unsigned rig_count;
    CustomStorm storm;
    CustomArcs arcs;
    CustomParticles particles;
    CustomElectrocution electrocution;
    CustomWallBurst wall_burst;
    CustomTraffic traffic;
    CustomProjectors projectors;
    CustomProps props;
    CustomActors actors;
    CustomLoose loose;
    CustomVault vault;
    CustomRain rain;
    bool room;          /* "room": every camera stays inside the walls, */
    float room_ceiling; /* and under this stage-space height */
    bool mirrors; /* a flipbook is only for the mirror image of a wet road, so there is one */
    bool has_mirror_y;
    float mirror_y; /* the stage-space height that mirrors; without it, the ground's under the camera's target */
    bool has_wind;
    uint8_t wind[CUSTOM_WIND_BYTES];
} CustomEffects;

/* "scenery": the light of a converted DOA4 stage's own surfaces (section 4.1);
   the "lights" beside it then light the fighters alone. */
typedef struct CustomScenery {
    bool enabled, has_fog;
    float sky[3], ground[3];
    uint32_t lights[CUSTOM_LIGHT_COUNT][CUSTOM_LIGHT_WORDS];
    CustomLightMotion light_motion[CUSTOM_LIGHT_COUNT];
    unsigned light_count;
    CustomSceneryKeyframe keyframes[CUSTOM_SCENERY_KEYFRAME_MAX];
    unsigned keyframe_count;
    CustomSceneryRigSpec rigs[CUSTOM_SCENERY_RIG_MAX];
    unsigned rig_count;
    float fog_far[4], fog_middle[4]; /* color; distance */
    float fog_near, fog_amount;
} CustomScenery;

/* "glow": light spilling from pixels at or over the threshold. */
typedef struct CustomGlow {
    bool enabled;
    float threshold[3], gain[3];
    float radius; /* the blur's deviation, in 120ths of the screen's width */
} CustomGlow;

typedef struct CustomModel {
    uint32_t model_index;
    float pos[3];
    float basis[9]; /* scale, then X, Y and Z rotations */
} CustomModel;

/* Where a fight can start: the middle between the fighters, as the game's own table has it (0x693230). */
typedef struct CustomStart {
    float x, z;
    uint32_t yaw;
    float distance;
} CustomStart;

typedef struct CustomNextArea {
    uint8_t to;
    float min_x, max_z;
} CustomNextArea;

typedef struct CustomArea {
    uint32_t grid_w, grid_h;
    float cell_size, height_scale, base_y, min_x, min_z, max_x, max_z;
    uint32_t subarea_index, wall_count;
    bool allow_fall;
    /* Where a fall from here leads: the first that holds the fighter's place. None: nowhere. */
    CustomNextArea next[CUSTOM_NEXT_AREA_MAX];
    unsigned next_count;
    bool danger_walls; /* a hit on a danger wall (types 0x14, 0x15, 0x26) punishes */
    bool danger_slam;  /* and slams the fighter as any wall does, instead of sending them over it */
    bool danger_throws; /* with danger_slam: a throw into such a wall still becomes the throw made for it */
    float danger_floor; /* metres around the stage's middle where a slam on the floor hurts; 0: nowhere */
    bool danger_through; /* or sends them through it, into the next area */
    bool has_ceiling;
    float ceiling; /* in place of the room's */
    bool has_mirror_y;
    float mirror_y; /* in place of the effects' */
    bool has_lights; /* the fighters' there, in place of the stage's */
    uint32_t lights[CUSTOM_LIGHT_COUNT][CUSTOM_LIGHT_WORDS];
    uint32_t bounce_damage; /* of an area that a fall passes through: its floor throws the body up again once */
    float bounce_z;         /* where on that floor the body comes down; 0: where it falls */
    float lane[4];          /* a direction x, z and the least and most that a falling body lies along it; none if empty */
} CustomArea;

typedef struct CustomTransition {
    uint32_t from_area;
    float dx, dy, dz;
    uint32_t yaw;
    int32_t swap_slot, mode_override, skip_xform;
    float land[4]; /* min x, max x, min z, max z: the shift puts the falling fighter inside; none if empty */
    float posts[4]; /* x of what stands in that strip: a body off a bouncing floor lands a meter beside it */
    unsigned post_count;
    float follow[4]; /* the same for the other fighter, who comes after */
} CustomTransition;

typedef struct CustomStage {
    uint8_t id;
    char name[CUSTOM_NAME_SIZE];
    char slug[CUSTOM_NAME_SIZE];
    char partner[CUSTOM_NAME_SIZE]; /* the folder of the stage below it, or "" */
    uint8_t partner_id;             /* 0 without one; a lower stage has its upper stage's */
    bool lower;                     /* reached by a fall only, so not on Stage Select */
    char xpr_path[CUSTOM_PATH_SIZE];
    char thumb_4x3_path[CUSTOM_PATH_SIZE];
    char thumb_16x9_path[CUSTOM_PATH_SIZE];
    bool tag_allowed;
    uint8_t sfx_bank;
    uint8_t thumbnail; /* the retail stage whose Stage Select picture it shows */
    float shadow;
    /* "lighting": rows in the layout of the game's per-stage tables
       (docs/stages.md, section 1.4): four 20-dword light rows and one fog row. */
    bool has_lights, has_fog;
    uint32_t lights[CUSTOM_LIGHT_COUNT][CUSTOM_LIGHT_WORDS];
    CustomLightMotion light_motion[CUSTOM_LIGHT_COUNT];
    uint32_t fog[CUSTOM_FOG_WORDS];
    CustomScenery scenery;
    CustomStageSounds sounds;
    CustomGlow glow;
    CustomModel models[CUSTOM_MODEL_MAX];
    CustomArea areas[CUSTOM_AREA_MAX];
    CustomTransition transitions[CUSTOM_TRANSITION_MAX];
    unsigned model_count, area_count, transition_count;
    uint8_t model_areas[CUSTOM_MODEL_TABLE_MAX]; /* the one area that shows a model, from 1; 0: all do */
    bool has_model_areas;
    CustomEffects effects;
    uint8_t *collision; /* validated at install, copied at each load */
    size_t collision_size;
    CustomStart starts[CUSTOM_START_MAX];
    unsigned start_count;
} CustomStage;

uint8_t *custom_stage_read_file(const char *path, size_t limit, size_t *size);
uint32_t custom_stage_le32(const uint8_t *p);
/* The bytes of a stage.xpr whose header and data section fit a stage slot, or NULL. */
uint8_t *custom_stage_read_xpr(const char *path, size_t *size);
unsigned custom_stage_scan_mods(const char *mods_root, CustomStage out[CUSTOM_STAGE_MAX],
    const uint8_t ids[CUSTOM_STAGE_MAX], uint64_t *digest_out);

#endif
