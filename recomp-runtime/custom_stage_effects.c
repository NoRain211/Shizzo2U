/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "custom_stage_effects.h"
#include "custom_stage_sounds.h"
#include "custom_stage_splash.h"
#include "d3d_texture_model.h"
#include "kernel_abi.h"
#include "live_session.h"
#include "stage_material.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* What the effects read and call in the game (docs/stages.md, sections 1.4
   and 2.6). */
enum {
    SLOT_WORK = 0x0087d094u,        /* per slot (20-byte stride): its 256 KB work buffer */
    SLOT_STRIDE = 20u,
    STAGE_SUSPENDED = 0x00e0d7b8u,  /* stage_task's copy of g_game_tasks_suspended */
    CAMERA_EYE_X = 0x0087ad6cu,     /* camera_setup_view_cone's copy of the eye */
    CAMERA_EYE_Y = 0x0087ae20u,
    CAMERA_EYE_Z = 0x008783e8u,
    CAMERA_TARGET_X = 0x0087d214u,  /* and of the target */
    CAMERA_TARGET_Y = 0x00877c24u,
    CAMERA_TARGET_Z = 0x00877ef4u,
    CAMERA_NEAR = 0x00879c00u,      /* g_camera_near_plane */
    VIEW_HALF_COS_X = 0x0087d228u,  /* g_view_half_cos_x */
    /* The point the camera follows on each fighter: camera_mode8_update (0x46b90)
       copies it where DOA3's 0x35480 copies 0x480290, the one DOA3's fade reads. */
    FIGHTER_POSITION = 0x008793f0u,
    FIGHTER_STRIDE = 0x200u,
    FIGHTER_COUNT = 2u,
    STAGE_LIGHT_DESCS = 0x00df44a0u, /* g_stage_light_descs: four 22-dword descriptors */
    LIGHT_DESC_SIZE = 0x58u,
    CAMERA_MATRIX = 0x00877eb0u,
    MATRIX_CURRENT = 0x00ea6080u,
    MATRIX_PUSH = 0x002840d0u,      /* fastcall: ECX a matrix to load, or 0 */
    MATRIX_POP = 0x00284140u,       /* fastcall: ECX the levels to pop */
    MATRIX_LOAD = 0x00283ea0u,      /* fastcall: ECX the matrix */
    MATRIX_TRANSLATE = 0x00283fc0u, /* cdecl (x, y, z) */
    MODEL_DRAW = 0x00288aa0u,       /* fastcall: ECX the model */
    MODEL_DRAW_FADED = 0x00288e40u, /* fastcall: ECX the model, EDX flags, then the alpha */
    FADED_SORTED = 0x400u,          /* every block to the sorted alpha list, as retail fades do */
    AMBIENT_SET = 0x00285d00u,      /* cdecl (r, g, b) */
    LIGHT_SET = 0x00285be0u,        /* cdecl (index, descriptor) */
    LIGHTS_COMMIT = 0x00285ec0u,
    STAGE_LIGHTS_COMMIT = 0x00116bc0u,
    WIND_GUST_CONFIGURE = 0x0026b130u, /* cdecl (record) */
    /* What a vehicle's hit reads and writes; per side, stride 0x94, unless noted. */
    SIDE_STATE = 0x0087ae30u,       /* g_match_side_setup */
    SIDE_STRIDE = 0x94u,
    SIDE_POSITION = 0x04u,
    SIDE_YAW = 0x14u,               /* s32, then the two copies motion_script_start keeps */
    SIDE_LIFE = 0x24u,              /* u16 */
    SIDE_DAMAGE = 0x26u,            /* u16: taken off the life by fighter_life_apply_pending (0x119420) */
    SIDE_COMBO_DAMAGE = 0x2au,      /* u16 */
    SIDE_MOVE = 0x32u,              /* u16: g_fighter_move_id */
    SIDE_NEXT_MOVE = 0x34u,         /* u16: what the player asked for; 0xffff: nothing */
    SIDE_CLASS = 0x37u,             /* u8: g_fighter_motion_class (frame_data.c names them) */
    SIDE_AIRBORNE = 0x3au,          /* u8: g_fighter_airborne */
    SIDE_EVENT = 0x3du,             /* u8: 1 in the live frames of a strike or a hold */
    SIDE_REACTION_KIND = 0x49u,     /* u8: 0 hit from the front, 1 from the back */
    SIDE_JUMP = 0x46u,              /* u8: 1 rising, 2 falling, 3 landed; then u8 kind and u8 way (0x69e560) */
    SIDE_FLIGHT = 0x4au,            /* u8: 1 to launch, 2 rising, 3 falling, 4 landed */
    SIDE_FALL_FLAG = 0x54u,         /* u8: 1 while falling to another stage area (0x87ae84) */
    /* A launched fighter's flight, a float a side (0xf5f10 / 0xf6a20 move by it). */
    FLIGHT_DRAG = 0x008a9740u,
    FLIGHT_Z = 0x008a9774u,
    FLIGHT_X = 0x008a97e8u,
    FLIGHT_BRAKE_X = 0x008a97f0u,
    FLIGHT_MOVED = 0x008a9814u,     /* a vector a side */
    FLIGHT_GRAVITY = 0x008a9834u,
    FLIGHT_BRAKE_Z = 0x008a9840u,
    FLIGHT_GRAVITY_FALLING = 0x008a9864u,
    FLIGHT_Y = 0x008a98d0u,
    FLIGHT_LANDING = 0x008a98dcu,   /* vec4 a side: predicted landing target read by 0x1027b0 and 0xf39e0 */
    HIT_KIND = 0x00df3a90u,         /* u8 a side, g_fighter_hit_kind: 5 takes the damage at HIT_KIND_DAMAGE */
    HIT_KIND_DAMAGE = 0x00df3de0u,  /* u8 a side */
    INFO_DAMAGE = 0x008a61ccu,      /* u16, g_fighter_info_damage: what a side has dealt */
    INFO_DAMAGE_STRIDE = 20u,
    GAME_MODE_STATE = 0x0087ab48u,  /* u8, g_game_mode_state_current: 4 frontend/Stage Select, 5 match */
    BATTLE_STATE = 0x008a3968u,     /* u32, g_battle_state: 0 load, 1 intro, 2 fight, 3 KO, 4 replay, 5 result, 6 spectator */
    BATTLE_PHASE = 0x00878394u,     /* u8, g_battle_phase: lags BATTLE_STATE by a frame and tracks tag/team swaps (1/3) */
    SPECTATOR_PHASE = 0x00875c10u,  /* u8, g_spectator_view_mode: host's battle phase while BATTLE_STATE == 6 */
    BATTLE_GAME_MODE = 0x0087cfa0u, /* u8, g_battle_game_mode: 0xd..0x10 are watch/saved replay modes */
    FIGHT_RANDOM = 0x008a5768u,     /* the fight's Mersenne Twister, the same for both online players */
    FIGHT_AREA = 0x0087d570u,       /* u8 */
    FIGHT_AREA_PREV = 0x0087d571u,  /* u8 */
    FALL_STATE = 0x0087d225u,       /* u8: 1 during a fall to another area */
    FALLING_SIDE = 0x00df3bc4u,     /* u8 */
    FALL_SCRIPT_END = 0x006473dcu,  /* u8: end condition of the fall camera's default script */
    FALL_SCRIPT_END_Y = 0x006473e0u,
    KO_KIND = 0x00877cb4u,          /* u8, and 0x87ae07: how a hazard ends a round (0x107170) */
    KO_CAUSE = 0x0087ae07u,
    GROUND_BIND = 0x00144f70u,      /* void (void): rebinds collision for the active stage area */
    STANCE = 0x0087d248u,           /* s8 a side: 1, or -1 when its motions are mirrored */
    REACTION_START = 0x0010ce00u,   /* cdecl (move, side) */
    MOVE_START = 0x0010cce0u,       /* cdecl (move, side, 0), fighter_move_start: one of the fighter's own moves */
    SOUND_PLAY = 0x000fe450u,       /* cdecl (sound, 0), game_sfx_play_ex */
    ATAN2_U16 = 0x002836c0u,        /* cdecl (y, x) */
    /* Moves of the shared reactions, whose records begin at 0x6afbe0 with move 0x1e. */
    VEHICLE_MOVE_LAUNCH = 0x194u,   /* hit from the front; the next one from the back */
    VEHICLE_MOVE_GLANCE = 0x4au,    /* a stagger 0.8 m back and aside, to +x and then -x; from the back the next two */
    VEHICLE_MOVE_RECOIL = 0x30u,    /* every fighter's own jump on the spot: 1.5 m up, 45 updates */
    VEHICLE_SOUND_CRASH = 0x5014u,  /* the shared stage bank's heavy crash (0x268cce) */
    VEHICLE_SOUND_BLOW = 0x0096u,   /* a heavy blow (0x268ce3) */
    /* The effects' own part of the work buffer. */
    STATE_OFFSET = 0x0u,
    RIG_DESCS_OFFSET = 0x400u,
    WIND_OFFSET = 0x600u,
    TRAFFIC_OFFSET = 0x700u,
    RAIN_OFFSET = 0x0b00u,
    TRAFFIC_MAGIC = 0x46465254u,    /* "TRFF" */
    RAIN_MAGIC = 0x4e494152u,       /* "RAIN" */
    STATE_MAGIC = 0x58465343u,      /* "CSFX" */
};

/* Everything that changes, in guest RAM. */
typedef struct EffectState {
    uint32_t magic, stage_id;
    uint32_t frames;       /* unsuspended stage updates since the load */
    uint32_t rng;
    int32_t strike_left;   /* updates left of a strike, -1 when none */
    int32_t flash_left;
    uint32_t since_strike;
    uint8_t strike_far, strike_target, bounced, pad;
    float flicker;
    float last_eye[3], last_target[3];
    float alpha[CUSTOM_FADE_MAX];
} EffectState;

typedef struct TrafficCar {
    uint8_t active, lane, segment;
    uint8_t turn;        /* updates into a change to this lane from the other one; 0: none */
    uint32_t frame, age; /* updates in the segment, and since it came */
    uint32_t heard;      /* CAR_*: what it plays once */
} TrafficCar;
enum { CAR_PASSES = 1u, CAR_HONKS = 2u };

typedef struct TrafficState {
    uint32_t magic, stage_id, rng;
    uint32_t since; /* updates since the last vehicle came */
    uint8_t fighting, struck[2]; /* how a vehicle hit a side that still reacts to it */
    uint8_t pad;
    TrafficCar cars[CUSTOM_VEHICLE_MAX];
    int32_t life[2];             /* a struck side's, less the damage still to come off it */
    float leap[2][2];            /* x and z in metres an update of a side's leap out of a vehicle's way */
} TrafficState;

typedef struct RainState {
    uint32_t magic, stage_id;
    float alphas[CUSTOM_RAIN_LANE_MAX][CUSTOM_RAIN_STATION_MAX];
} RainState;

_Static_assert(TRAFFIC_OFFSET + sizeof(TrafficState) <= RAIN_OFFSET, "the traffic overlaps the rain");
_Static_assert(RAIN_OFFSET + sizeof(RainState) <= CUSTOM_ARC_WORK_OFFSET, "the rain overlaps the arcs");
_Static_assert(sizeof(EffectState) <= RIG_DESCS_OFFSET, "the effect state overlaps the rig descriptors");

static bool has_movers(const CustomEffects *e)
{
    return e->props.count != 0u || custom_stage_has_actors(&e->actors) || e->loose.group_count != 0u || e->loose.tree_count != 0u;
}

static bool has_effects(const CustomEffects *e)
{
    return e->fade_count != 0u || e->flipbook_count != 0u || e->rig_count != 0u || e->storm.enabled ||
        has_movers(e) || e->rain.enabled;
}

static uint32_t work_buffer(uint32_t slot) { return *recomp_memory_u32(SLOT_WORK + slot * SLOT_STRIDE); }

static float guest_float(uint32_t address)
{
    float value;
    memcpy(&value, recomp_memory(address, 4u), 4u);
    return value;
}

static uint32_t float_bits(float value)
{
    uint32_t bits;
    memcpy(&bits, &value, 4u);
    return bits;
}

/* xorshift32, kept in guest RAM so both peers and a rollback draw the same. */
static uint32_t next_random(uint32_t *rng)
{
    uint32_t x = *rng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *rng = x;
    return x;
}

/* ---- Geometry ---------------------------------------------------------------- */

static void sub3(const float a[3], const float b[3], float out[3])
{
    for (unsigned k = 0u; k < 3u; ++k) out[k] = a[k] - b[k];
}

static float dot3(const float a[3], const float b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

static void cross3(const float a[3], const float b[3], float out[3])
{
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

static float distance3(const float a[3], const float b[3])
{
    float d[3];
    sub3(a, b, d);
    return sqrtf(dot3(d, d));
}

/* As DOA3's segment test (0x271e0): the ends on opposite sides of the plane,
   and the crossing on the inner side of each edge (where its opposite corner
   is). */
bool custom_effects_segment_hits_triangle(const float p[3], const float q[3], const float a[3], const float b[3],
    const float c[3])
{
    float ab[3], ac[3], n[3], pa[3], qa[3];
    sub3(b, a, ab);
    sub3(c, a, ac);
    cross3(ab, ac, n);
    sub3(p, a, pa);
    sub3(q, a, qa);
    const float dp = dot3(pa, n), dq = dot3(qa, n);
    if (dp * dq > 0.0f || dp == dq) return false;
    const float t = dp / (dp - dq);
    float x[3];
    for (unsigned k = 0u; k < 3u; ++k) x[k] = p[k] + (q[k] - p[k]) * t;
    const float *corner[3] = {a, b, c};
    for (unsigned e = 0u; e < 3u; ++e) {
        const float *v0 = corner[e], *v1 = corner[(e + 1u) % 3u], *opposite = corner[(e + 2u) % 3u];
        float edge[3], to_x[3], to_o[3], side_x[3], side_o[3];
        sub3(v1, v0, edge);
        sub3(x, v0, to_x);
        sub3(opposite, v0, to_o);
        cross3(edge, to_x, side_x);
        cross3(edge, to_o, side_o);
        if (dot3(side_x, side_o) < 0.0f) return false;
    }
    return true;
}

/* The nearest point of a triangle (Ericson, Real-Time Collision Detection 5.1.5). */
float custom_effects_point_triangle_distance(const float p[3], const float a[3], const float b[3], const float c[3])
{
    float ab[3], ac[3], ap[3], bp[3], cp[3], nearest[3];
    sub3(b, a, ab);
    sub3(c, a, ac);
    sub3(p, a, ap);
    const float d1 = dot3(ab, ap), d2 = dot3(ac, ap);
    if (d1 <= 0.0f && d2 <= 0.0f) return distance3(p, a);
    sub3(p, b, bp);
    const float d3 = dot3(ab, bp), d4 = dot3(ac, bp);
    if (d3 >= 0.0f && d4 <= d3) return distance3(p, b);
    const float vc = d1 * d4 - d3 * d2;
    if (vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f) {
        const float v = d1 / (d1 - d3);
        for (unsigned k = 0u; k < 3u; ++k) nearest[k] = a[k] + v * ab[k];
        return distance3(p, nearest);
    }
    sub3(p, c, cp);
    const float d5 = dot3(ab, cp), d6 = dot3(ac, cp);
    if (d6 >= 0.0f && d5 <= d6) return distance3(p, c);
    const float vb = d5 * d2 - d1 * d6;
    if (vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f) {
        const float w = d2 / (d2 - d6);
        for (unsigned k = 0u; k < 3u; ++k) nearest[k] = a[k] + w * ac[k];
        return distance3(p, nearest);
    }
    const float va = d3 * d6 - d5 * d4;
    if (va <= 0.0f && d4 - d3 >= 0.0f && d5 - d6 >= 0.0f) {
        const float w = (d4 - d3) / ((d4 - d3) + (d5 - d6));
        for (unsigned k = 0u; k < 3u; ++k) nearest[k] = b[k] + w * (c[k] - b[k]);
        return distance3(p, nearest);
    }
    const float denom = 1.0f / (va + vb + vc), v = vb * denom, w = vc * denom;
    for (unsigned k = 0u; k < 3u; ++k) nearest[k] = a[k] + ab[k] * v + ac[k] * w;
    return distance3(p, nearest);
}

/* The occluders sit in stage space, drawn 1.0 higher like every placement. */
static void occluder_vertex(const CustomEffects *e, const CustomFadePiece *p, unsigned index, float out[3])
{
    const float *v = e->occluder_vertices[p->first_vertex + index];
    out[0] = v[0];
    out[1] = v[1] + 1.0f;
    out[2] = v[2];
}

/* occluder_segment_clear (DOA3 0xdfd40): the sphere off the line, or farther
   than the fighter, is clear; else any triangle the segment crosses hides. */
static bool piece_blocks(const CustomEffects *e, const CustomFadePiece *p, const float eye[3], const float fighter[3])
{
    const float centre[3] = {p->sphere[0], p->sphere[1] + 1.0f, p->sphere[2]};
    float d[3], to_centre[3];
    sub3(fighter, eye, d);
    sub3(centre, eye, to_centre);
    const float length2 = dot3(d, d);
    if (length2 > 0.0f) {
        const float t = dot3(to_centre, d) / length2;
        float foot[3];
        for (unsigned k = 0u; k < 3u; ++k) foot[k] = eye[k] + d[k] * t;
        if (distance3(foot, centre) > p->sphere[3]) return false;
    }
    if (distance3(eye, centre) > sqrtf(length2) + p->sphere[3]) return false;
    for (unsigned t = 0u; t < p->triangle_count; ++t) {
        const uint16_t *tri = e->occluder_triangles[p->first_triangle + t];
        float a[3], b[3], c[3];
        occluder_vertex(e, p, tri[0], a);
        occluder_vertex(e, p, tri[1], b);
        occluder_vertex(e, p, tri[2], c);
        if (custom_effects_segment_hits_triangle(eye, fighter, a, b, c)) return true;
    }
    return false;
}

/* 0xdfe70: a triangle within near of the eye. */
static bool piece_near(const CustomEffects *e, const CustomFadePiece *p, const float eye[3], float near)
{
    const float centre[3] = {p->sphere[0], p->sphere[1] + 1.0f, p->sphere[2]};
    if (distance3(eye, centre) > near + p->sphere[3]) return false;
    for (unsigned t = 0u; t < p->triangle_count; ++t) {
        const uint16_t *tri = e->occluder_triangles[p->first_triangle + t];
        float a[3], b[3], c[3];
        occluder_vertex(e, p, tri[0], a);
        occluder_vertex(e, p, tri[1], b);
        occluder_vertex(e, p, tri[2], c);
        if (custom_effects_point_triangle_distance(eye, a, b, c) <= near) return true;
    }
    return false;
}

bool custom_effects_piece_hides(const CustomEffects *e, const CustomFadePiece *p, const float eye[3],
    const float fighters[][3], unsigned fighter_count, float near)
{
    for (unsigned i = 0u; i < fighter_count; ++i)
        if (piece_blocks(e, p, eye, fighters[i])) return true;
    return piece_near(e, p, eye, near);
}

/* ---- Flipbooks ------------------------------------------------------------------ */

uint32_t custom_effects_flipbook_frame(const CustomFlipbook *f, const CustomFlipbookInstance *in, uint32_t frames)
{
    const uint64_t step = (in->phase + (uint64_t)frames) % f->period;
    return f->frames[step * f->frame_count / f->period];
}

/* A model's vertices of its first layout (position, normal and UV, 32 bytes), which the presenter reads at each draw. */
static uint32_t model_vertices(uint32_t model, uint32_t *count)
{
    uint32_t address = 0u;
    *count = *recomp_memory_u32(model + 0x20u);
    const uint32_t buffer = *recomp_memory_u32(model + 0x24u);
    if (*count == 0u || buffer == 0u ||
        !recomp_d3d_texture_resolve_cpu_address(*recomp_memory_u32(buffer + 4u), &address)) return 0u;
    return address;
}

bool custom_effects_blend_models(uint32_t from, uint32_t to, float share, uint32_t into)
{
    uint32_t count, to_count, into_count;
    const uint32_t a = model_vertices(from, &count), b = model_vertices(to, &to_count);
    const uint32_t out = model_vertices(into, &into_count);
    if (a == 0u || b == 0u || out == 0u || to_count != count || into_count != count || count > 0xffffu) return false;
    const uint8_t *pa = recomp_memory(a, count * 32u), *pb = recomp_memory(b, count * 32u);
    uint8_t *po = recomp_memory(out, count * 32u);
    for (uint32_t i = 0u; i < count * 32u; i += 32u) {
        float va[6], vb[6];
        memcpy(va, pa + i, sizeof va);
        memcpy(vb, pb + i, sizeof vb);
        for (unsigned k = 0u; k < 6u; ++k) va[k] += (vb[k] - va[k]) * share;
        memcpy(po + i, va, sizeof va);
    }
    return true;
}

static void mul3(const float a[9], const float b[9], float out[9])
{
    for (unsigned r = 0u; r < 3u; ++r)
        for (unsigned c = 0u; c < 3u; ++c)
            out[r * 3u + c] = a[r * 3u] * b[c] + a[r * 3u + 1u] * b[3u + c] + a[r * 3u + 2u] * b[6u + c];
}

/* The same rotations as a placement's (custom_stage_bundle.c, model_basis). */
static void rotation(char axis, float degrees, float out[9])
{
    const float r = degrees * (3.14159265358979f / 180.0f), c = cosf(r), s = sinf(r);
    const float x[9] = {1.0f, 0.0f, 0.0f, 0.0f, c, s, 0.0f, -s, c};
    const float y[9] = {c, 0.0f, -s, 0.0f, 1.0f, 0.0f, s, 0.0f, c};
    const float z[9] = {c, s, 0.0f, -s, c, 0.0f, 0.0f, 0.0f, 1.0f};
    memcpy(out, axis == 'x' ? x : axis == 'y' ? y : z, sizeof x);
}

void custom_effects_flipbook_basis(const CustomFlipbook *f, const CustomFlipbookInstance *in, uint32_t frames,
    float basis[9])
{
    float m[9] = {in->scale[0], 0.0f, 0.0f, 0.0f, in->scale[1], 0.0f, 0.0f, 0.0f, in->scale[2]};
    for (unsigned i = 0u; i < 3u; ++i) {
        const char axis = f->rot_order[i];
        const unsigned k = (unsigned)(axis - 'x');
        float degrees = f->rot[k] + in->rot[k];
        if (f->spin[k] != 0.0f) degrees += fmodf(f->spin[k] * (float)frames, 360.0f);
        if (f->wobble_period[k] != 0u) {
            const uint64_t step = (in->phase + (uint64_t)frames) % f->wobble_period[k];
            degrees += f->wobble[k] * sinf(6.28318530717959f * (float)step / (float)f->wobble_period[k]);
        }
        float r[9], next[9];
        rotation(axis, degrees, r);
        mul3(m, r, next);
        memcpy(m, next, sizeof m);
    }
    memcpy(basis, m, sizeof m);
}

/* ---- Guest calls ------------------------------------------------------------------ */

static void call_ecx(uint32_t address, uint32_t ecx)
{
    recomp_runtime.registers.ecx = ecx;
    kernel_call_guest(address, NULL, 0u);
}

static void apply_basis(const float basis[9])
{
    float m[12], rows[12];
    memcpy(m, recomp_memory(MATRIX_CURRENT, sizeof m), sizeof m);
    for (unsigned r = 0u; r < 3u; ++r)
        for (unsigned lane = 0u; lane < 4u; ++lane)
            rows[r * 4u + lane] = basis[r * 3u] * m[lane] + basis[r * 3u + 1u] * m[4u + lane] +
                basis[r * 3u + 2u] * m[8u + lane];
    memcpy(recomp_memory(MATRIX_CURRENT, sizeof rows), rows, sizeof rows);
}

/* Opaque at 1, left out at 0, else faded into the sorted list. */
static void draw_with_alpha(uint32_t model, float alpha)
{
    if (alpha >= 1.0f) {
        call_ecx(MODEL_DRAW, model);
    } else if (alpha > 0.0f) {
        const uint32_t args[1] = {float_bits(alpha)};
        recomp_runtime.registers.ecx = model;
        recomp_runtime.registers.edx = FADED_SORTED;
        kernel_call_guest(MODEL_DRAW_FADED, args, 1u);
    }
}

/* A light row (the stage.json layout of g_stage_light_table) as a descriptor:
   its dwords land as 0, 2..4, 6..8 and 9..21. */
static void row_to_desc(const uint32_t row[CUSTOM_LIGHT_WORDS], uint32_t desc[LIGHT_DESC_SIZE / 4u])
{
    memset(desc, 0, LIGHT_DESC_SIZE);
    for (unsigned w = 0u; w < CUSTOM_LIGHT_WORDS; ++w) desc[w == 0u ? 0u : w < 4u ? w + 1u : w + 2u] = row[w];
}

static float desc_float(const uint32_t *desc, unsigned word)
{
    float value;
    memcpy(&value, &desc[word], 4u);
    return value;
}

static void set_desc_float(uint32_t *desc, unsigned word, float value) { memcpy(&desc[word], &value, 4u); }

/* Commits four descriptors as stage_lights_commit (0x116bc0) does: under the
   camera matrix, light 0's ambient as the scene's. */
static void commit_lights(const uint32_t descs[CUSTOM_LIGHT_COUNT])
{
    call_ecx(MATRIX_PUSH, 0u);
    call_ecx(MATRIX_LOAD, CAMERA_MATRIX);
    const uint32_t ambient[3] = {*recomp_memory_u32(descs[0] + 8u), *recomp_memory_u32(descs[0] + 12u),
        *recomp_memory_u32(descs[0] + 16u)};
    kernel_call_guest(AMBIENT_SET, ambient, 3u);
    for (uint32_t k = 0u; k < CUSTOM_LIGHT_COUNT; ++k) {
        const uint32_t args[2] = {k, descs[k]};
        kernel_call_guest(LIGHT_SET, args, 2u);
    }
    kernel_call_guest(LIGHTS_COMMIT, NULL, 0u);
    call_ecx(MATRIX_POP, 1u);
}

/* ---- State ------------------------------------------------------------------------- */

static void load_state(uint32_t slot, EffectState *st)
{
    memcpy(st, recomp_memory(work_buffer(slot) + STATE_OFFSET, sizeof *st), sizeof *st);
}

static void store_state(uint32_t slot, const EffectState *st)
{
    memcpy(recomp_memory(work_buffer(slot) + STATE_OFFSET, sizeof *st), st, sizeof *st);
}

static void fresh_state(const CustomStage *s, EffectState *st)
{
    memset(st, 0, sizeof *st);
    st->magic = STATE_MAGIC;
    st->stage_id = s->id;
    st->rng = 0x2545f491u ^ s->id;
    st->strike_left = -1;
    st->since_strike = 0xffffu;
    for (unsigned i = 0u; i < CUSTOM_FADE_MAX; ++i) st->alpha[i] = 1.0f;
}

void custom_stage_effects_reset(const CustomStage *s, uint32_t slot)
{
    custom_stage_ribbons_reset(&s->effects.arcs, s->id, slot);
    custom_stage_particles_reset(&s->effects.particles, s->id, slot);
    custom_stage_splash_reset(&s->effects.particles, s->id, slot);
    custom_stage_hazards_reset(&s->effects.electrocution, s->id, slot);
    custom_stage_burst_reset(&s->effects.wall_burst, s->id, slot);
    custom_stage_props_reset(&s->effects.props, s->id, slot);
    custom_stage_actors_reset(&s->effects.actors, s->id, slot);
    custom_stage_loose_reset(&s->effects.loose, s->id, slot);
    if (s->effects.traffic.vehicle_count != 0u) *recomp_memory_u32(work_buffer(slot) + TRAFFIC_OFFSET) = 0u;
    if (s->effects.rain.enabled) *recomp_memory_u32(work_buffer(slot) + RAIN_OFFSET) = 0u;
    if (!has_effects(&s->effects)) return;
    EffectState st;
    fresh_state(s, &st);
    store_state(slot, &st);
}

/* ---- Storm --------------------------------------------------------------------------- */

static bool strike_due(EffectState *st, uint32_t chance)
{
    return chance != 0u && next_random(&st->rng) % chance == 0u;
}

/* The strike point most in front of the camera.
   shortcut: DOA3 (0x12d320) takes the largest dot product of two vectors its
   decompile does not name; check which in DOA3 running if strikes land wrong. */
static uint8_t strike_target(const float points[][3], unsigned count)
{
    const float eye[3] = {guest_float(CAMERA_EYE_X), 0.0f, guest_float(CAMERA_EYE_Z)};
    const float target[3] = {guest_float(CAMERA_TARGET_X), 0.0f, guest_float(CAMERA_TARGET_Z)};
    float view[3];
    sub3(target, eye, view);
    uint8_t best = 0u;
    float best_cos = -2.0f;
    for (unsigned i = 0u; i < count; ++i) {
        const float flat[3] = {points[i][0], 0.0f, points[i][2]};
        float to[3];
        sub3(flat, eye, to);
        const float length = sqrtf(dot3(to, to) * dot3(view, view));
        const float cosine = length > 0.0f ? dot3(to, view) / length : -1.0f;
        if (cosine > best_cos) {
            best_cos = cosine;
            best = (uint8_t)i;
        }
    }
    return best;
}

/* stage_pancratium_update's storm steps (DOA3 0x131e10: 0x12d320, 0x12d610,
   0x1301a0), once per unsuspended update. */
static void storm_step(const CustomStorm *storm, EffectState *st)
{
    if (st->flash_left > 0) --st->flash_left;
    if (st->frames >= storm->delay && st->strike_left < 0 && st->since_strike >= storm->cooldown) {
        const bool near = strike_due(st, storm->chance);
        const bool far = !near && strike_due(st, storm->far_chance);
        if (near || far) {
            st->strike_left = (int32_t)storm->duration;
            st->flash_left = (int32_t)storm->flash_frames;
            st->since_strike = 0u;
            st->strike_far = far;
            st->strike_target = far ? strike_target(storm->far_strikes, storm->far_strike_count)
                                    : strike_target(storm->strikes, storm->strike_count);
        }
    }
    if (st->since_strike < 0xffffffffu) ++st->since_strike;
    st->flicker = (float)(next_random(&st->rng) >> 8) / 16777216.0f;
    if (st->strike_left >= 0) --st->strike_left;
}

/* stage_pancratium_flash_update (DOA3 0x130e30): while a strike lasts, light 0
   shines straight down with a flicker and the ambient and other lights dim. */
static void storm_flash_stage(const CustomStage *s, const EffectState *st)
{
    const CustomStorm *storm = &s->effects.storm;
    if (st->strike_left < 1 || !s->has_lights) return;
    const float t = (float)((uint32_t)st->strike_left < storm->flash_peak ? (uint32_t)st->strike_left
                                                                        : storm->flash_peak) /
        (float)storm->flash_peak;
    float others = 1.0f - t;
    others = others > 1.0f ? 1.0f : others < storm->light_dim ? storm->light_dim : others;
    for (unsigned k = 0u; k < CUSTOM_LIGHT_COUNT; ++k) {
        uint32_t desc[LIGHT_DESC_SIZE / 4u];
        const uint32_t address = STAGE_LIGHT_DESCS + k * LIGHT_DESC_SIZE;
        const uint32_t kept[2] = {*recomp_memory_u32(address + 4u), *recomp_memory_u32(address + 20u)};
        row_to_desc(s->lights[k], desc);
        desc[1] = kept[0];
        desc[5] = kept[1];
        if (k == 0u) {
            for (unsigned c = 2u; c <= 4u; ++c) set_desc_float(desc, c, desc_float(desc, c) * (1.0f - storm->ambient_dim * t));
            const float light = (st->flicker * storm->flash_flicker + storm->flash_base) * t;
            for (unsigned c = 6u; c <= 8u; ++c) set_desc_float(desc, c, light);
            desc[9] = 0x4000u; /* pitch: straight down */
        } else {
            for (unsigned c = 6u; c <= 8u; ++c) set_desc_float(desc, c, desc_float(desc, c) * others);
        }
        memcpy(recomp_memory(address, LIGHT_DESC_SIZE), desc, LIGHT_DESC_SIZE);
    }
    kernel_call_guest(STAGE_LIGHTS_COMMIT, NULL, 0u);
}

/* A pool light as a descriptor, with the storm's changes to it
   (pancratium_light_rigs_update, DOA3 0x12ee20). */
static void pool_desc(const CustomStage *s, const EffectState *st, int index, uint32_t desc[LIGHT_DESC_SIZE / 4u])
{
    const CustomStorm *storm = &s->effects.storm;
    row_to_desc(s->effects.light_pool[index], desc);
    if (!storm->enabled || st->strike_left < 0) return;
    const float fade = (float)storm->flash_fade, left = (float)st->flash_left;
    if (index == storm->flash_light) {
        const float *at = st->strike_far ? storm->far_strikes[st->strike_target] : storm->strikes[st->strike_target];
        set_desc_float(desc, 11u, at[0]);
        set_desc_float(desc, 12u, storm->flash_height);
        set_desc_float(desc, 13u, at[2]);
        if (left > fade) {
            const float f = (st->flash_left & 3) < 2 ? 1.0f : 0.5f;
            for (unsigned c = 2u; c <= 4u; ++c) set_desc_float(desc, c, desc_float(desc, c) * f);
            for (unsigned c = 6u; c <= 8u; ++c) set_desc_float(desc, c, desc_float(desc, c) * f);
        } else {
            for (unsigned c = 6u; c <= 8u; ++c) set_desc_float(desc, c, desc_float(desc, c) * left / fade);
        }
    } else if (index == storm->dim_light && left <= fade) {
        const float f = (fade - left) / fade;
        for (unsigned c = 6u; c <= 8u; ++c) set_desc_float(desc, c, desc_float(desc, c) * (f > 0.0f ? f : 0.0f));
    }
}

/* ---- Fade -------------------------------------------------------------------------------- */

static void fade_step(const CustomStage *s, EffectState *st)
{
    const CustomEffects *e = &s->effects;
    const float eye[3] = {guest_float(CAMERA_EYE_X), guest_float(CAMERA_EYE_Y), guest_float(CAMERA_EYE_Z)};
    const float target[3] = {guest_float(CAMERA_TARGET_X), guest_float(CAMERA_TARGET_Y), guest_float(CAMERA_TARGET_Z)};
    /* A camera cut snaps the pieces instead of fading them. */
    const float rate = distance3(eye, st->last_eye) > e->fade_cut || distance3(target, st->last_target) > e->fade_cut
        ? 1.0f
        : e->fade_rate;
    memcpy(st->last_eye, eye, sizeof eye);
    memcpy(st->last_target, target, sizeof target);
    float fighters[FIGHTER_COUNT][3];
    for (unsigned i = 0u; i < FIGHTER_COUNT; ++i)
        memcpy(fighters[i], recomp_memory(FIGHTER_POSITION + i * FIGHTER_STRIDE, 12u), 12u);
    const float cos_x = guest_float(VIEW_HALF_COS_X);
    const float near = (cos_x > 0.0f ? guest_float(CAMERA_NEAR) / cos_x : 0.0f) + e->fade_near;
    const bool strike_near = e->storm.enabled && st->strike_left >= 0 && !st->strike_far;
    const bool far_out = sqrtf(dot3(eye, eye)) >= e->fade_reach;
    for (unsigned i = 0u; i < e->fade_count; ++i) {
        const CustomFadePiece *p = &e->fades[i];
        float alpha = st->alpha[i];
        if (!far_out && alpha == 1.0f) continue;
        alpha += custom_effects_piece_hides(e, p, eye, (const float (*)[3])fighters, FIGHTER_COUNT, near) ? -rate : rate;
        const float floor = strike_near ? 0.0f : p->min_alpha;
        st->alpha[i] = alpha > 1.0f ? 1.0f : alpha < floor ? floor : alpha;
    }
}

/* shortcut: a stderr line every 60 updates for diagnostic runs
   (RECOMP_STAGE_EFFECTS_TRACE=1); drop it once the fade inputs are confirmed in play. */
static void trace_state(const CustomEffects *e, const EffectState *st)
{
    static int on = -1;
    if (on < 0) on = getenv("RECOMP_STAGE_EFFECTS_TRACE") != NULL;
    if (!on || st->frames % 60u != 0u) return;
    float f[FIGHTER_COUNT][3];
    for (unsigned i = 0u; i < FIGHTER_COUNT; ++i) memcpy(f[i], recomp_memory(FIGHTER_POSITION + i * FIGHTER_STRIDE, 12u), 12u);
    fprintf(stderr,
        "recomp stage fx: frame %u rng %08x strike %d far %u target %u flash %d since %u eye %.2f %.2f %.2f"
        " target %.2f %.2f %.2f fighters %.2f %.2f %.2f / %.2f %.2f %.2f alpha",
        (unsigned)st->frames, (unsigned)st->rng, (int)st->strike_left, (unsigned)st->strike_far,
        (unsigned)st->strike_target, (int)st->flash_left, (unsigned)st->since_strike, guest_float(CAMERA_EYE_X),
        guest_float(CAMERA_EYE_Y), guest_float(CAMERA_EYE_Z), guest_float(CAMERA_TARGET_X),
        guest_float(CAMERA_TARGET_Y), guest_float(CAMERA_TARGET_Z), f[0][0], f[0][1], f[0][2], f[1][0], f[1][1],
        f[1][2]);
    for (unsigned i = 0u; i < e->fade_count; ++i) fprintf(stderr, " %u:%.2f", (unsigned)e->fades[i].model_index, st->alpha[i]);
    fputc('\n', stderr);
}

/* ---- Traffic --------------------------------------------------------------------------------- */

void custom_effects_lane_point(const CustomLaneSegment *s, uint32_t frame, float at[3], float heading[3])
{
    const float t = (float)frame / (float)s->frames, t2 = t * t, t3 = t2 * t;
    for (unsigned k = 0u; k < 3u; ++k) {
        at[k] = (2.0f * t3 - 3.0f * t2 + 1.0f) * s->from[k] + (t3 - 2.0f * t2 + t) * s->from_tangent[k] +
            (3.0f * t2 - 2.0f * t3) * s->to[k] + (t3 - t2) * s->to_tangent[k];
        heading[k] = (6.0f * t2 - 6.0f * t) * (s->from[k] - s->to[k]) + (3.0f * t2 - 4.0f * t + 1.0f) * s->from_tangent[k] +
            (3.0f * t2 - 2.0f * t) * s->to_tangent[k];
    }
}

static void load_traffic(const CustomStage *s, uint32_t slot, TrafficState *st)
{
    memcpy(st, recomp_memory(work_buffer(slot) + TRAFFIC_OFFSET, sizeof *st), sizeof *st);
    if (st->magic == TRAFFIC_MAGIC && st->stage_id == s->id) return;
    memset(st, 0, sizeof *st);
    st->magic = TRAFFIC_MAGIC;
    st->stage_id = s->id;
    st->rng = 0x2545f491u ^ s->id;
}

static void store_traffic(uint32_t slot, const TrafficState *st)
{
    memcpy(recomp_memory(work_buffer(slot) + TRAFFIC_OFFSET, sizeof *st), st, sizeof *st);
}

typedef enum TrafficMode {
    TRAFFIC_CLEAR, /* load, intro, Story cutscene, winpose, results: keep the road clear */
    TRAFFIC_COAST, /* KO slow-motion, tag partner swap, KO replay: let active cars drive off without spawning */
    TRAFFIC_DRIVE, /* live fight, saved replay, Stage Select preview: advance and spawn */
} TrafficMode;

/* Frontend (Stage Select) sets g_battle_phase to 2 with no fighters, and Story cutscenes set it to 2
   while g_battle_state is 1 or 5; battle_round_transition_wait yields in winpose after g_battle_state
   turns 5 while g_battle_phase is still 3 or 4. Checking both keeps the road alive in Stage Select and
   live rounds, coasts through KO/tag swaps, and clears intros, cutscenes, winposes and results. */
static TrafficMode traffic_mode(bool *can_hit)
{
    const uint8_t scene = *recomp_memory(GAME_MODE_STATE, 1u);
    if (can_hit != NULL) *can_hit = false;
    if (scene == 4u) return TRAFFIC_DRIVE;
    if (scene != 5u) return TRAFFIC_CLEAR;
    const uint32_t state = *recomp_memory_u32(BATTLE_STATE);
    const uint8_t phase = *recomp_memory(BATTLE_PHASE, 1u);
    if (state == 2u) {
        if (phase == 2u) {
            if (can_hit != NULL) *can_hit = true;
            return TRAFFIC_DRIVE;
        }
        return phase == 3u ? TRAFFIC_COAST : TRAFFIC_CLEAR;
    }
    if (state == 3u) return TRAFFIC_COAST;
    if (state == 4u) {
        const uint8_t mode = *recomp_memory(BATTLE_GAME_MODE, 1u);
        return mode >= 0xdu && mode <= 0x10u ? TRAFFIC_DRIVE : TRAFFIC_COAST;
    }
    if (state == 6u) {
        const uint8_t view = *recomp_memory(SPECTATOR_PHASE, 1u);
        if (view == 2u) return TRAFFIC_DRIVE;
        return view == 3u || view == 4u ? TRAFFIC_COAST : TRAFFIC_CLEAR;
    }
    return TRAFFIC_CLEAR;
}

static void traffic_clear(TrafficState *st)
{
    memset(st->cars, 0, sizeof st->cars);
    memset(st->struck, 0, sizeof st->struck);
    st->since = 0u;
}

/* The stage's update count differs between two online players, who load at their own pace. Where the
   fight begins does not, so the vehicles start over there: from then on they can hit. */
static void traffic_begin_fight(TrafficState *st)
{
    if (!st->fighting) {
        traffic_clear(st);
        st->rng = *recomp_memory_u32(FIGHT_RANDOM) | 1u;
        st->fighting = 1u;
    }
}

/* DOA4 0x825a81f0: the first of a fighter's bones in the box decides. */
CustomVehicleContact custom_effects_vehicle_contact(const CustomVehicleType *v, const float at[3], const float turn[9],
    const float points[][3], unsigned point_count)
{
    if (v->hit_damage == 0u) return CUSTOM_VEHICLE_APART;
    for (unsigned i = 0u; i < point_count; ++i) {
        const float d[3] = {points[i][0] - at[0], points[i][1] - at[1], points[i][2] - at[2]};
        float along[3];
        for (unsigned r = 0u; r < 3u; ++r)
            along[r] = d[0] * turn[r * 3u] + d[1] * turn[r * 3u + 1u] + d[2] * turn[r * 3u + 2u];
        bool inside = true;
        for (unsigned r = 0u; r < 3u; ++r) inside = inside && along[r] >= v->hit_low[r] && along[r] <= v->hit_high[r];
        if (inside) return fabsf(along[0]) < v->hit_direct ? CUSTOM_VEHICLE_FRONT : CUSTOM_VEHICLE_SIDE;
    }
    return CUSTOM_VEHICLE_APART;
}

static bool is_thrown(uint8_t motion) { return motion == 10u || motion == 11u; }
static bool is_thrower(uint8_t motion) { return motion == 4u || motion == 6u; }
static bool is_reaction(uint8_t motion) { return (motion >= 7u && motion <= 9u) || motion == 15u; }

/* DOA4 0x824eb6b0, 0x82500190 and 0x824eb778: of two joined in a throw or a hold, both are hit when one is.
   The one who holds only leaps aside, as does a fighter in the live frames of a hold. */
void custom_effects_vehicle_hits(const CustomVehicleVictim victims[2], CustomVehicleHit hits[2])
{
    const bool joined = (is_thrown(victims[0].motion) && is_thrower(victims[1].motion)) ||
        (is_thrown(victims[1].motion) && is_thrower(victims[0].motion));
    const bool touched = victims[0].contact != CUSTOM_VEHICLE_APART || victims[1].contact != CUSTOM_VEHICLE_APART;
    for (unsigned i = 0u; i < 2u; ++i) {
        const CustomVehicleVictim *f = &victims[i];
        hits[i] = CUSTOM_VEHICLE_MISS;
        if (f->life == 0u || f->struck == CUSTOM_VEHICLE_RECOIL ||
            (f->struck != CUSTOM_VEHICLE_MISS && is_reaction(f->motion))) continue;
        if (joined) {
            if (touched) hits[i] = is_thrower(f->motion) ? CUSTOM_VEHICLE_RECOIL : CUSTOM_VEHICLE_LAUNCH;
        } else if (f->contact == CUSTOM_VEHICLE_APART ||
            /* Getting up, as the game's own fighter_hittable_check (0x1116e0) lets it be. */
            (f->motion == 13u && f->move >= 0x41u && f->move <= 0x68u)) {
            continue;
        } else if (f->motion == 5u && f->event == 1u) {
            hits[i] = CUSTOM_VEHICLE_RECOIL;
        } else {
            hits[i] = f->contact == CUSTOM_VEHICLE_SIDE && !f->airborne && f->motion != 12u && f->motion != 15u
                ? CUSTOM_VEHICLE_GLANCE
                : CUSTOM_VEHICLE_LAUNCH;
        }
    }
}

static void add_u16(uint32_t address, uint32_t amount)
{
    uint16_t value;
    memcpy(&value, recomp_memory(address, 2u), 2u);
    value = (uint16_t)(value + amount);
    memcpy(recomp_memory(address, 2u), &value, 2u);
}

static uint16_t guest_u16(uint32_t address)
{
    uint16_t value;
    memcpy(&value, recomp_memory(address, 2u), 2u);
    return value;
}

static void set_guest_float(uint32_t address, float value) { memcpy(recomp_memory(address, 4u), &value, 4u); }

/* Which side of the vehicle a fighter is on: how far to its right. */
static float vehicle_side(uint32_t side, const float at[3], const float turn[9])
{
    const uint32_t position = SIDE_STATE + side * SIDE_STRIDE + SIDE_POSITION;
    return (guest_float(position) - at[0]) * turn[0] + (guest_float(position + 8u) - at[2]) * turn[2];
}

/* The reaction's motion deals damage of its own a frame or two in (0x107170), by default that of the opponent's
   last blow. The vehicle's is counted already. The motion's start resets the kind (0x10d850). */
static void vehicle_hit_no_more(uint32_t side)
{
    *recomp_memory(HIT_KIND + side, 1u) = 5u;
    *recomp_memory(HIT_KIND_DAMAGE + side, 1u) = 0u;
}

static int32_t life_left(uint32_t side)
{
    const uint32_t state = SIDE_STATE + side * SIDE_STRIDE;
    return (int32_t)guest_u16(state + SIDE_LIFE) - (int32_t)guest_u16(state + SIDE_DAMAGE);
}

static void take_damage(uint32_t side, uint32_t damage)
{
    const uint32_t state = SIDE_STATE + side * SIDE_STRIDE;
    add_u16(state + SIDE_DAMAGE, damage);
    add_u16(state + SIDE_COMBO_DAMAGE, damage);
    add_u16(INFO_DAMAGE + (side ^ 1u) * INFO_DAMAGE_STRIDE, damage);
    if (guest_u16(state + SIDE_LIFE) <= guest_u16(state + SIDE_DAMAGE)) {
        *recomp_memory(KO_KIND, 1u) = 3u;
        *recomp_memory(KO_CAUSE, 1u) = 5u;
    }
}

/* Starts the reaction as the game's own hit from the stage does (0x10eab0), damages as
   fighter_hit_frame_process (0x107170) does, and gives the fighter the way of DOA4's motions. */
static void vehicle_hit(TrafficState *st, uint32_t side, CustomVehicleHit hit, uint32_t damage, unsigned carrier,
    const float at[3], const float turn[9])
{
    const uint32_t state = SIDE_STATE + side * SIDE_STRIDE;
    /* A fighter's yaw is atan2(-z, x) of where it faces. One who faces along the vehicle's way is hit in the back. */
    const float way[2] = {-turn[8], turn[6]};
    uint32_t facing[2];
    memcpy(facing, way, sizeof facing);
    kernel_call_guest(ATAN2_U16, facing, 2u);
    uint32_t yaw = recomp_runtime.registers.eax & 0xffffu;
    const uint32_t back = ((*recomp_memory_u32(state + SIDE_YAW) - yaw + 0x4000u) & 0xffffu) < 0x8000u;
    if (!back) yaw ^= 0x8000u;
    const bool left = vehicle_side(side, at, turn) < 0.0f;

    if (hit == CUSTOM_VEHICLE_RECOIL) {
        const uint32_t start[3] = {VEHICLE_MOVE_RECOIL, side, 0u};
        const float aside = (left ? -1.6f : 1.6f) / 45.0f;
        kernel_call_guest(MOVE_START, start, 3u);
        memcpy(recomp_memory(state + SIDE_JUMP, 3u), "\0\0\1", 3u); /* as 0x113550 does before every jump */
        st->leap[side][0] = turn[0] * aside;
        st->leap[side][1] = turn[2] * aside;
        return;
    }
    *recomp_memory(state + SIDE_REACTION_KIND, 1u) = (uint8_t)back;
    /* Its own +x is the vehicle's when both face the same way, unless it stands mirrored. */
    const uint32_t minus = (left == (back != 0u)) != (*recomp_memory(STANCE + side, 1u) == 0xffu);
    const uint32_t start[2] = {hit == CUSTOM_VEHICLE_LAUNCH ? VEHICLE_MOVE_LAUNCH + back
        : VEHICLE_MOVE_GLANCE + 2u * back + minus, side};
    kernel_call_guest(REACTION_START, start, 2u);
    for (unsigned copy = 0u; copy < 3u; ++copy) *recomp_memory_u32(state + SIDE_YAW + copy * 4u) = yaw;
    if (!custom_stage_sounds_carry(hit == CUSTOM_VEHICLE_LAUNCH ? "car_hit" : "car_graze", carrier, at, false)) {
        const uint32_t sound[2] = {hit == CUSTOM_VEHICLE_LAUNCH ? VEHICLE_SOUND_CRASH : VEHICLE_SOUND_BLOW, 0u};
        kernel_call_guest(SOUND_PLAY, sound, 2u);
    }
    vehicle_hit_no_more(side);
    take_damage(side, damage);
    if (hit != CUSTOM_VEHICLE_LAUNCH) return;

    /* In flight already, with the launch 0xf5ad0 would have set from the move's own table. DOA4's motion of 0x43e5
       (0x2af in its comon.mot) goes up 5.3 m and lands after 75 updates where it began. */
    *recomp_memory(state + SIDE_FLIGHT, 1u) = 2u;
    set_guest_float(FLIGHT_X + side * 4u, 0.0f);
    set_guest_float(FLIGHT_Y + side * 4u, 0.283f);
    set_guest_float(FLIGHT_Z + side * 4u, 0.0f);
    set_guest_float(FLIGHT_GRAVITY + side * 4u, 0.00754f);
    set_guest_float(FLIGHT_GRAVITY_FALLING + side * 4u, 0.00754f);
    set_guest_float(FLIGHT_DRAG + side * 4u, 1.0f);
    set_guest_float(FLIGHT_BRAKE_X + side * 4u, 0.0f);
    set_guest_float(FLIGHT_BRAKE_Z + side * 4u, 0.0f);
    memset(recomp_memory(FLIGHT_MOVED + side * 16u, 12u), 0, 12u);
}

/* DOA4's move 0xd3, which each fighter has a motion of their own for: over the vehicle, 0.9 to 2.3 m up and about
   1.6 m aside in 44 to 54 updates. DOA2U's jump is as long and high; it only has to go aside. Whether it is over. */
static bool leap_update(const TrafficState *st, uint32_t side)
{
    const uint32_t state = SIDE_STATE + side * SIDE_STRIDE;
    const uint8_t jump = *recomp_memory(state + SIDE_JUMP, 1u);
    if (*recomp_memory(state + SIDE_CLASS, 1u) != 1u || jump == 3u) return true;
    memset(recomp_memory(state + SIDE_NEXT_MOVE, 2u), 0xff, 2u);
    if (jump != 0u) {
        set_guest_float(FLIGHT_X + side * 4u, st->leap[side][0]);
        set_guest_float(FLIGHT_Z + side * 4u, st->leap[side][1]);
    }
    return false;
}

void custom_stage_hurt(uint32_t side, uint32_t reaction, uint32_t damage)
{
    *recomp_memory(SIDE_STATE + side * SIDE_STRIDE + SIDE_REACTION_KIND, 1u) = 0u;
    const uint32_t start[2] = {reaction, side};
    kernel_call_guest(REACTION_START, start, 2u);
    vehicle_hit_no_more(side);
    take_damage(side, damage);
}

/* Sends a falling fighter in one drag-free arc (0xf6a20) from its upward speed to a place on the floor there, and
   gives the follower (0x1027b0 / 0xf39e0) the same landing spot. False if that floor is not below. */
static bool fall_aim(uint32_t side, float vy, float tx, float tz)
{
    const float g = 0.006f; /* DOA2U's fall gravity (0x43e7f8) */
    const uint32_t position = SIDE_STATE + side * SIDE_STRIDE + SIDE_POSITION;
    const float land[3] = {tx, custom_stage_floor_y(tx, tz), tz}, drop = guest_float(position + 4u) - land[1];
    if (drop <= 0.5f) return false;
    const float up = vy + 0.5f * g, frames = (up + sqrtf(up * up + 2.0f * g * drop)) / g;
    set_guest_float(FLIGHT_X + side * 4u, (tx - guest_float(position)) / frames);
    set_guest_float(FLIGHT_Y + side * 4u, vy);
    set_guest_float(FLIGHT_Z + side * 4u, (tz - guest_float(position + 8u)) / frames);
    set_guest_float(FLIGHT_GRAVITY + side * 4u, g);
    set_guest_float(FLIGHT_GRAVITY_FALLING + side * 4u, g);
    memcpy(recomp_memory(FLIGHT_LANDING + side * 16u, sizeof land), land, sizeof land);
    return true;
}

/* DOA4's bounce (moves 0x439 to 0x43c) goes 1.3 m up and is back at the awning after 43 updates.
   shortcut: DOA4's body goes on from there with the speed it had, ours to the strip land[]. That strip is chosen: DOA4
   gives no place on the beach, only the x to keep off (posts). */
static bool bounce_aim(uint32_t side, float tz, const CustomTransition *t)
{
    const float x = guest_float(SIDE_STATE + side * SIDE_STRIDE + SIDE_POSITION);
    const float drift = fminf(fmaxf(guest_float(FLIGHT_X + side * 4u), -0.03f), 0.03f) * 80.0f; /* of a fall this deep */
    float tx = fminf(fmaxf(x + drift, t->land[0]), t->land[1]);
    for (unsigned i = 0u; i < t->post_count; ++i)
        if (fabsf(tx - t->posts[i]) < 1.0f) {
            tx = t->posts[i] + (tx < t->posts[i] ? -1.0f : 1.0f);
            break;
        }
    return fall_aim(side, 0.125f, tx, tz);
}
/* DOA2U's tumbling moves (0x234 to 0x23a) roll off to the side and through what is there. This keeps the body over
   Seaside Market's stairs, as DOA4 has no floor beside them. */
static void lane_update(const CustomStage *s)
{
    const uint8_t area = *recomp_memory(FIGHT_AREA, 1u);
    if (*recomp_memory(FALL_STATE, 1u) == 0u || area >= s->area_count) return;
    const float *lane = s->areas[area].lane;
    if (lane[2] >= lane[3]) return;
    const uint32_t position = SIDE_STATE + (*recomp_memory(FALLING_SIDE, 1u) & 1u) * SIDE_STRIDE + SIDE_POSITION;
    const float x = guest_float(position), z = guest_float(position + 8u), at = x * lane[0] + z * lane[1];
    /* shortcut: no faster than a chosen 0.1 m per update, for a body that comes in from the side */
    const float move = fminf(fmaxf(fminf(fmaxf(at, lane[2]), lane[3]) - at, -0.1f), 0.1f);
    if (move == 0.0f) return;
    set_guest_float(position, x + move * lane[0]);
    set_guest_float(position + 8u, z + move * lane[1]);
}

enum { FALL_STARTS, FALL_AIMED, FALL_BOUNCED }; /* EffectState.bounced */
static void bounce_update(const CustomStage *s, EffectState *st)
{
    const uint8_t area = *recomp_memory(FIGHT_AREA, 1u);
    if (*recomp_memory(FALL_STATE, 1u) == 0u) st->bounced = FALL_STARTS;
    else if (area < s->area_count && s->areas[area].bounce_damage != 0u && st->bounced != FALL_BOUNCED) {
        const uint32_t side = *recomp_memory(FALLING_SIDE, 1u) & 1u, state = SIDE_STATE + side * SIDE_STRIDE;
        const float x = guest_float(state + SIDE_POSITION), y = guest_float(state + SIDE_POSITION + 4u);
        const float z = guest_float(state + SIDE_POSITION + 8u), vy = guest_float(FLIGHT_Y + side * 4u);
        const float vx = guest_float(FLIGHT_X + side * 4u), vz = guest_float(FLIGHT_Z + side * 4u), speed = sqrtf(vx * vx + vz * vz);
        const float g_cur = guest_float(FLIGHT_GRAVITY + side * 4u);
        /* DOA2U's bodies fall so close to Seaside Market's wall that they sink into it.
           shortcut: from a stop, which makes the fall long enough to get there. The camera cuts here, so it is not seen. */
        if (st->bounced == FALL_STARTS && s->areas[area].bounce_z != 0.0f) {
            st->bounced = FALL_AIMED;
            if (fall_aim(side, fmaxf(vy, 0.0f), x, s->areas[area].bounce_z)) return;
        }
        /* An update before the game would let it land (including one gravity step for slow falls). */
        if (vy >= 0.0f || y + 1.1f * vy - (g_cur > 0.0f ? g_cur : 0.0f) > custom_stage_floor_y(x, z)) return;
        st->bounced = FALL_BOUNCED;
        const CustomTransition *land = NULL;
        if (s->areas[area].next_count > 0u) {
            const uint8_t next_area = s->areas[area].next[0].to;
            *recomp_memory(FIGHT_AREA_PREV, 1u) = area;
            *recomp_memory(FIGHT_AREA, 1u) = next_area;
            kernel_call_guest(GROUND_BIND, NULL, 0u);
            const bool passes = next_area < s->area_count && s->areas[next_area].allow_fall;
            const float end_y = passes ? -1000.0f : 0.0f;
            *recomp_memory(FALL_SCRIPT_END, 1u) = passes ? 2u : 0u;
            memcpy(recomp_memory(FALL_SCRIPT_END_Y, 4u), &end_y, 4u);
            for (unsigned i = 0u; i < s->transition_count; ++i)
                if (s->transitions[i].from_area == next_area &&
                    s->transitions[i].land[0] < s->transitions[i].land[1] &&
                    s->transitions[i].land[2] < s->transitions[i].land[3]) {
                    land = &s->transitions[i];
                    break;
                }
        }
        const float tz = land != NULL ? fminf(fmaxf(z, land->land[2]), land->land[3]) : z;
        if (land != NULL && bounce_aim(side, tz, land)) {
            const uint32_t other = side ^ 1u;
            if (*recomp_memory(SIDE_STATE + other * SIDE_STRIDE + SIDE_FALL_FLAG, 1u) == 1u)
                bounce_aim(other, tz + 1.5f, land); /* shortcut: chosen, a body's length behind */
        } else {
            set_guest_float(FLIGHT_X + side * 4u, speed > 0.0f ? vx / speed * 0.064f : 0.0f);
            set_guest_float(FLIGHT_Y + side * 4u, 0.0917f);
            set_guest_float(FLIGHT_Z + side * 4u, speed > 0.0f ? vz / speed * 0.064f : -0.064f);
            set_guest_float(FLIGHT_GRAVITY + side * 4u, 0.00382f);
            set_guest_float(FLIGHT_GRAVITY_FALLING + side * 4u, 0.00382f);
        }
        const uint32_t left = guest_u16(state + SIDE_LIFE), gone = guest_u16(state + SIDE_DAMAGE) + 1u;
        const uint32_t most = left > gone ? left - gone : 0u, damage = s->areas[area].bounce_damage;
        take_damage(side, damage < most ? damage : most);
        const uint32_t sound[2] = {VEHICLE_SOUND_BLOW, 0u};
        kernel_call_guest(SOUND_PLAY, sound, 2u);
    }
}

/* Whoever a vehicle grazed is moved out of its way, no faster than it drives. */
static void vehicle_push(uint32_t side, const CustomVehicleType *v, const float at[3], const float turn[9], float speed)
{
    const uint32_t position = SIDE_STATE + side * SIDE_STRIDE + SIDE_POSITION;
    const float x = guest_float(position), z = guest_float(position + 8u);
    const float across = vehicle_side(side, at, turn), along = (x - at[0]) * turn[6] + (z - at[2]) * turn[8];
    const float clear = v->hit_high[0] + 0.25f - fabsf(across); /* shortcut: a body's half width, chosen */
    if (clear <= 0.0f || along < v->hit_low[2] || along > v->hit_high[2]) return;
    const float move = (clear < speed ? clear : speed) * (across < 0.0f ? -1.0f : 1.0f);
    set_guest_float(position, x + turn[0] * move);
    set_guest_float(position + 8u, z + turn[2] * move);
}

static void traffic_hit_fighters(TrafficState *st, const CustomVehicleType *v, unsigned carrier, const float at[3],
    const float turn[9], float speed)
{
    /* DOA4's bones (0x82bceb08): the skeletons number them alike. */
    static const uint8_t BONES[] = {0u, 11u, 7u, 13u, 5u, 2u};
    enum { BONE_COUNT = sizeof BONES / sizeof BONES[0] };
    CustomVehicleVictim victims[FIGHTER_COUNT];
    CustomVehicleHit hits[FIGHTER_COUNT];
    for (uint32_t side = 0u; side < FIGHTER_COUNT; ++side) {
        const uint32_t state = SIDE_STATE + side * SIDE_STRIDE;
        float points[BONE_COUNT][3];
        for (unsigned i = 0u; i < BONE_COUNT; ++i)
            memcpy(points[i], recomp_memory(FIGHTER_POSITION + side * FIGHTER_STRIDE + BONES[i] * 16u, 12u), 12u);
        victims[side] = (CustomVehicleVictim){
            .contact = custom_effects_vehicle_contact(v, at, turn, (const float (*)[3])points, BONE_COUNT),
            .struck = (CustomVehicleHit)st->struck[side],
            .move = guest_u16(state + SIDE_MOVE),
            .life = guest_u16(state + SIDE_LIFE),
            .motion = *recomp_memory(state + SIDE_CLASS, 1u),
            .event = *recomp_memory(state + SIDE_EVENT, 1u),
            .airborne = *recomp_memory(state + SIDE_AIRBORNE, 1u) != 0u,
        };
    }
    custom_effects_vehicle_hits(victims, hits);
    for (uint32_t side = 0u; side < FIGHTER_COUNT; ++side) {
        if (hits[side] != CUSTOM_VEHICLE_MISS) {
            vehicle_hit(st, side, hits[side], v->hit_damage, carrier, at, turn);
            st->struck[side] = (uint8_t)hits[side];
            st->life[side] = life_left(side);
            if (getenv("RECOMP_STAGE_EFFECTS_TRACE") != NULL) {
                const uint32_t position = SIDE_STATE + side * SIDE_STRIDE + SIDE_POSITION;
                fprintf(stderr, "recomp stage vehicle: hit %u side %u contact %u class %u move %x life %u at %.2f %.2f %.2f,"
                    " vehicle %.2f %.2f %.2f way %.2f %.2f\n", (unsigned)hits[side], (unsigned)side,
                    (unsigned)victims[side].contact, victims[side].motion, victims[side].move, victims[side].life,
                    guest_float(position), guest_float(position + 4u), guest_float(position + 8u), at[0], at[1], at[2],
                    turn[6], turn[8]);
            }
        }
        if (st->struck[side] == CUSTOM_VEHICLE_GLANCE)
            vehicle_push(side, v, at, turn, speed);
    }
}

/* DOA4's way to the next lane (0x82bcebb0): from where it left its own to so much farther on the other. */
CustomLaneSegment custom_effects_swerve(const CustomTraffic *t, unsigned lane, unsigned segment, uint32_t frame)
{
    const CustomLaneSegment *to = &t->lanes[lane][segment], *from = &t->lanes[to->swerve[2]][segment];
    CustomLaneSegment way = {.frames = t->swerve_frames};
    custom_effects_lane_point(from, frame, way.from, way.from_tangent);
    custom_effects_lane_point(to, frame + t->swerve_advance, way.to, way.to_tangent);
    for (unsigned k = 0u; k < 3u; ++k) {
        way.from_tangent[k] *= 1.5f * (float)t->swerve_advance / (float)from->frames;
        way.to_tangent[k] *= 1.5f * (float)t->swerve_advance / (float)to->frames;
    }
    return way;
}

/* Where a vehicle is, and its right, up and front axes. Returns how far it drives in an update. */
static float vehicle_place(const CustomTraffic *t, const TrafficCar *car, float at[3], float turn[9])
{
    const CustomLaneSegment *lane = &t->lanes[car->lane][car->segment];
    CustomLaneSegment swerve;
    if (car->turn != 0u) {
        swerve = custom_effects_swerve(t, car->lane, car->segment, car->frame);
        lane = &swerve;
    }
    float heading[3];
    custom_effects_lane_point(lane, car->turn != 0u ? car->turn : car->frame, at, heading);
    at[1] += 1.0f; /* as every placement */
    /* No sine or cosine: hosts differ in their last bit, and this decides hits in an online fight. */
    const float length = sqrtf(heading[0] * heading[0] + heading[2] * heading[2]);
    const float sine = length > 0.0f ? heading[0] / length : 0.0f, cosine = length > 0.0f ? heading[2] / length : 1.0f;
    const float axes[9] = {cosine, 0.0f, -sine, 0.0f, 1.0f, 0.0f, sine, 0.0f, cosine};
    memcpy(turn, axes, sizeof axes);
    return length / (float)lane->frames;
}

/* Whether a fighter is before a vehicle, no farther than ahead, and beside its middle no farther than aside. */
static bool fighter_before(const float at[3], const float turn[9], float ahead, float aside)
{
    for (uint32_t side = 0u; side < FIGHTER_COUNT; ++side) {
        const uint32_t position = SIDE_STATE + side * SIDE_STRIDE + SIDE_POSITION;
        const float x = guest_float(position) - at[0], z = guest_float(position + 8u) - at[2];
        const float along = x * turn[6] + z * turn[8];
        if (along > 0.0f && along < ahead && fabsf(x * turn[0] + z * turn[2]) < aside) return true;
    }
    return false;
}

/* DOA4 0x825a7950: a vehicle that comes upon a fighter in its lane takes the other one. */
static void traffic_swerve(const CustomTraffic *t, TrafficCar *car)
{
    const int32_t *swerve = t->lanes[car->lane][car->segment].swerve;
    if (t->swerve_frames == 0u || car->turn != 0u || swerve[1] == 0 || car->frame < (uint32_t)swerve[0] ||
        car->frame > (uint32_t)swerve[1] || car->frame % t->swerve_every != 0u) return;
    float at[3], turn[9];
    vehicle_place(t, car, at, turn);
    if (!fighter_before(at, turn, t->swerve_ahead, t->swerve_aside)) return;
    car->lane = (uint8_t)swerve[2];
    car->turn = 1u;
}

/* DOA4 0x825a6f48 and 0x825a60f0. */
static void traffic_sounds(const CustomTraffic *t, const CustomVehicleType *v, TrafficCar *car, unsigned carrier,
    const float at[3], const float turn[9])
{
    static const float NEAR_BY = 15.0f;
    custom_stage_sounds_carry("car_engine", carrier, at, true);
    if (v->siren) custom_stage_sounds_carry("car_siren", carrier, at, true);
    if (car->turn == 1u) custom_stage_sounds_carry("car_tires", carrier, at, false);
    if ((car->heard & CAR_HONKS) == 0u && car->turn != 0u && fighter_before(at, turn, NEAR_BY, t->swerve_aside)) {
        car->heard |= CAR_HONKS;
        custom_stage_sounds_carry("car_horn", carrier, at, false);
    }
    if ((car->heard & CAR_PASSES) == 0u && fighter_before(at, turn, NEAR_BY, INFINITY)) {
        car->heard |= CAR_PASSES;
        custom_stage_sounds_carry("car_passing", carrier, at, false);
    }
}

/* As the DOA4 Casino's 0x825a9c18: at once on an empty road, else at random. */
static void traffic_step(const CustomTraffic *t, TrafficState *st, bool allow_spawn)
{
    unsigned driving = 0u;
    for (unsigned i = 0u; i < t->vehicle_count; ++i) {
        TrafficCar *car = &st->cars[i];
        if (!car->active) continue;
        ++car->age;
        if (car->turn != 0u) {
            if (++car->turn >= t->swerve_frames) {
                car->turn = 0u;
                car->frame += t->swerve_advance;
            }
        } else if (++car->frame >= t->lanes[car->lane][car->segment].frames) {
            car->frame = 0u;
            if (++car->segment >= t->segment_counts[car->lane]) car->active = 0u;
        }
        driving += car->active;
    }
    if (!allow_spawn) return;
    ++st->since;
    if (driving == t->vehicle_count) return;
    if (driving != 0u) {
        const unsigned last = t->chance_count - 1u;
        const uint32_t chance = (uint32_t)t->chances[driving - 1u < last ? driving - 1u : last];
        if (next_random(&st->rng) % chance != 0u || st->since < t->interval) return;
    }
    unsigned pick = next_random(&st->rng) % t->vehicle_count;
    while (st->cars[pick].active) pick = (pick + 1u) % t->vehicle_count;
    st->cars[pick] = (TrafficCar){.active = 1u, .lane = (uint8_t)(next_random(&st->rng) % t->lane_count)};
    st->since = 0u;
}

static void draw_models_at(const uint32_t *models, unsigned count, uint32_t table, uint32_t table_count,
    const float at[3], const float basis[9])
{
    uint32_t offset[3];
    memcpy(offset, at, sizeof offset);
    call_ecx(MATRIX_PUSH, 0u);
    call_ecx(MATRIX_LOAD, CAMERA_MATRIX);
    kernel_call_guest(MATRIX_TRANSLATE, offset, 3u);
    apply_basis(basis);
    for (unsigned i = 0u; i < count; ++i) {
        const uint32_t model = models[i] < table_count ? *recomp_memory_u32(table + models[i] * 4u) : 0u;
        if (model != 0u) call_ecx(MODEL_DRAW, model);
    }
    call_ecx(MATRIX_POP, 1u);
}

/* Before anything is drawn, so that the mirror image and the scene show the same update. */
static void traffic_update(const CustomStage *s, uint32_t slot)
{
    const CustomTraffic *t = &s->effects.traffic;
    if (t->vehicle_count == 0u || *recomp_memory(STAGE_SUSPENDED, 1u) != 0u) return;
    TrafficState st;
    load_traffic(s, slot, &st);
    bool can_hit = false;
    const TrafficMode mode = traffic_mode(&can_hit);
    if (mode == TRAFFIC_CLEAR) {
        traffic_clear(&st);
        st.fighting = 0u;
        store_traffic(slot, &st);
        return;
    }
    if (can_hit) {
        traffic_begin_fight(&st);
    } else if (mode == TRAFFIC_DRIVE) {
        st.fighting = 0u;
        memset(st.struck, 0, sizeof st.struck);
    }
    for (uint32_t side = 0u; st.fighting && side < FIGHTER_COUNT; ++side) {
        const uint32_t state = SIDE_STATE + side * SIDE_STRIDE;
        const uint16_t move = guest_u16(state + SIDE_MOVE);
        if (st.struck[side] == CUSTOM_VEHICLE_RECOIL) {
            if (leap_update(&st, side)) st.struck[side] = 0u;
        } else if (st.struck[side] != 0u) {
            const bool own = (move & 0xfffeu) == VEHICLE_MOVE_LAUNCH || (move >= VEHICLE_MOVE_GLANCE && move < VEHICLE_MOVE_GLANCE + 4u);
            if (own) vehicle_hit_no_more(side);
            /* DOA4's next vehicle hits again after a blow of the opponent's, which gives the reaction another kind. */
            if (!is_reaction(*recomp_memory(state + SIDE_CLASS, 1u)) || life_left(side) < st.life[side]) st.struck[side] = 0u;
        }
    }
    traffic_step(t, &st, mode == TRAFFIC_DRIVE);
    for (unsigned i = 0u; *recomp_memory(GAME_MODE_STATE, 1u) == 5u && i < t->vehicle_count; ++i) {
        const CustomVehicleType *v = &t->types[t->vehicles[i]];
        if (!st.cars[i].active) continue;
        if (can_hit) traffic_swerve(t, &st.cars[i]);
        float at[3], turn[9];
        const float speed = vehicle_place(t, &st.cars[i], at, turn);
        traffic_sounds(t, v, &st.cars[i], i + 1u, at, turn);
        if (can_hit) traffic_hit_fighters(&st, v, i + 1u, at, turn, speed);
    }
    store_traffic(slot, &st);
}

static const float VEHICLE_EYE_GAP = 0.4f;

static void traffic_draw(const CustomStage *s, uint32_t slot, uint32_t table, uint32_t table_count)
{
    const CustomTraffic *t = &s->effects.traffic;
    if (t->vehicle_count == 0u || recomp_live_skip_hidden_draw() || traffic_mode(NULL) == TRAFFIC_CLEAR) return;
    TrafficState st;
    load_traffic(s, slot, &st);
    const float eye[1][3] = {{guest_float(CAMERA_EYE_X), guest_float(CAMERA_EYE_Y), guest_float(CAMERA_EYE_Z)}};
    for (unsigned i = 0u; i < t->vehicle_count; ++i) {
        const TrafficCar *car = &st.cars[i];
        if (!car->active) continue;
        const CustomVehicleType *v = &t->types[t->vehicles[i]];
        float at[3], turn[9];
        vehicle_place(t, car, at, turn);
        /* The camera can stand on a lane. From inside a vehicle there is only black to see, and right beside one the
           near plane cuts its side open. */
        CustomVehicleType around = *v;
        for (unsigned k = 0u; k < 3u; ++k) {
            around.hit_low[k] = v->body_low[k] - VEHICLE_EYE_GAP;
            around.hit_high[k] = v->body_high[k] + VEHICLE_EYE_GAP;
        }
        if (custom_effects_vehicle_contact(&around, at, turn, eye, 1u) != CUSTOM_VEHICLE_APART) continue;
        draw_models_at(v->models, v->model_count, table, table_count, at, turn);
        for (unsigned w = 0u; w < v->wheel_count; ++w) {
            const float *wheel = v->wheels[w];
            float spin[9], side[9], own[9], basis[9], place[3];
            rotation('x', fmodf(v->wheel_spin * (float)car->age, 360.0f) * (wheel[0] < 0.0f ? -1.0f : 1.0f), spin);
            rotation('y', wheel[0] < 0.0f ? 180.0f : 0.0f, side);
            mul3(spin, side, own);
            mul3(own, turn, basis);
            for (unsigned k = 0u; k < 3u; ++k)
                place[k] = at[k] + wheel[0] * turn[k] + wheel[1] * turn[3u + k] + wheel[2] * turn[6u + k];
            draw_models_at(v->wheel_models, v->wheel_model_count, table, table_count, place, basis);
        }
    }
}

/* ---- Rain curtains (DOA4 CP 0x825b9508, 0x825b9b00, 0x825ba160) --------------------- */

static float clamp01(float v) { return v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v; }

/* Sorts one lane's stations by XZ distance in front of the camera and updates
   their fade alphas: rank 0 fades near the camera, rank 1 ramps to 1, rank 2
   crossfades with rank 0, and ranks 3+ ramp down to 0. */
void custom_effects_rain_step_lane(const CustomRain *r, const CustomRainLane *lane, const float eye[3],
    const float look[3], float alphas[CUSTOM_RAIN_STATION_MAX])
{
    const unsigned n = lane->station_count;
    if (n == 0u) return;
    float keys[CUSTOM_RAIN_STATION_MAX], dists[CUSTOM_RAIN_STATION_MAX];
    unsigned order[CUSTOM_RAIN_STATION_MAX];
    for (unsigned i = 0u; i < n; ++i) {
        const float dx = lane->stations[i][0] - eye[0];
        const float dz = lane->stations[i][2] - eye[2];
        const float d2 = dx * dx + dz * dz;
        dists[i] = sqrtf(d2);
        const bool in_front = dx * look[0] + dz * look[2] > 0.0f;
        keys[i] = in_front ? d2 : 10000.0f + (float)i;
        order[i] = i;
    }
    for (unsigned i = 1u; i < n; ++i) {
        const unsigned idx = order[i];
        unsigned j = i;
        while (j > 0u && keys[order[j - 1u]] > keys[idx]) {
            order[j] = order[j - 1u];
            --j;
        }
        order[j] = idx;
    }
    const float span = r->near_max > r->near_min ? r->near_max - r->near_min : 1.0f;
    const float rank0 = clamp01((dists[order[0]] - r->near_min) / span);
    alphas[order[0]] = rank0;
    if (n > 1u) {
        alphas[order[1]] = clamp01(alphas[order[1]] + r->fade_step);
    }
    if (n > 2u) {
        alphas[order[2]] = 1.0f - rank0;
    }
    for (unsigned rank = 3u; rank < n; ++rank) {
        alphas[order[rank]] = clamp01(alphas[order[rank]] - r->fade_step);
    }
}

/* Distance and grazing-angle alpha of one rain curtain (DOA4 0x825ba160). */
float custom_effects_rain_alpha(const CustomRain *r, const float pos[3], float yaw_deg, const float graze[2],
    const float eye[3], float base_alpha)
{
    if (base_alpha <= 0.0f) return 0.0f;
    const float dx = pos[0] - eye[0], dz = pos[2] - eye[2];
    const float dist = sqrtf(dx * dx + dz * dz);
    if (dist > r->far_max || dist <= r->near_min) return 0.0f;
    float alpha = 1.0f;
    if (dist > r->far_min) {
        alpha = r->far_max > r->far_min ? (r->far_max - dist) / (r->far_max - r->far_min) : 0.0f;
    } else if (dist < r->near_max) {
        alpha = r->near_max > r->near_min ? (dist - r->near_min) / (r->near_max - r->near_min) : 0.0f;
    }
    if (graze != NULL && (graze[0] > 0.0f || graze[1] > 0.0f)) {
        const float rad = yaw_deg * (3.14159265358979f / 180.0f);
        /* Row 2 of rotation('y', yaw_deg) is (sin(yaw), 0, cos(yaw)). */
        const float fx = sinf(rad), fz = cosf(rad);
        const float c = dist > 1e-5f ? fabsf((dx * fx + dz * fz) / dist) : 0.0f;
        if (c < graze[0]) return 0.0f;
        if (c < graze[1] && graze[1] > graze[0]) alpha *= (c - graze[0]) / (graze[1] - graze[0]);
    }
    return clamp01(alpha * base_alpha);
}

static void load_rain(const CustomStage *s, uint32_t slot, RainState *st)
{
    memcpy(st, recomp_memory(work_buffer(slot) + RAIN_OFFSET, sizeof *st), sizeof *st);
    if (st->magic == RAIN_MAGIC && st->stage_id == s->id) return;
    memset(st, 0, sizeof *st);
    st->magic = RAIN_MAGIC;
    st->stage_id = s->id;
}

static void store_rain(uint32_t slot, const RainState *st)
{
    memcpy(recomp_memory(work_buffer(slot) + RAIN_OFFSET, sizeof *st), st, sizeof *st);
}

static void draw_rain_curtain(uint32_t model_index, uint32_t table, uint32_t table_count, const float pos[3],
    float yaw_deg, float alpha)
{
    if (alpha <= 0.0f || model_index >= table_count) return;
    const uint32_t model = *recomp_memory_u32(table + model_index * 4u);
    if (model == 0u) return;
    float basis[9];
    rotation('y', yaw_deg, basis);
    const float at[3] = {pos[0], pos[1] + 1.0f, pos[2]};
    uint32_t offset[3];
    memcpy(offset, at, sizeof offset);
    call_ecx(MATRIX_PUSH, 0u);
    call_ecx(MATRIX_LOAD, CAMERA_MATRIX);
    kernel_call_guest(MATRIX_TRANSLATE, offset, 3u);
    apply_basis(basis);
    draw_with_alpha(model, alpha);
    call_ecx(MATRIX_POP, 1u);
}

static void rain_update_and_draw(const CustomStage *s, uint32_t slot, uint32_t table, uint32_t table_count,
    bool suspended)
{
    const CustomRain *r = &s->effects.rain;
    RainState st;
    load_rain(s, slot, &st);
    const float eye[3] = {guest_float(CAMERA_EYE_X), guest_float(CAMERA_EYE_Y), guest_float(CAMERA_EYE_Z)};
    const float target[3] = {guest_float(CAMERA_TARGET_X), guest_float(CAMERA_TARGET_Y), guest_float(CAMERA_TARGET_Z)};
    const float look[3] = {target[0] - eye[0], 0.0f, target[2] - eye[2]};
    if (!suspended) {
        for (unsigned l = 0u; l < r->lane_count; ++l)
            custom_effects_rain_step_lane(r, &r->lanes[l], eye, look, st.alphas[l]);
        store_rain(slot, &st);
    }
    if (recomp_live_skip_hidden_draw()) return;
    for (unsigned l = 0u; l < r->lane_count; ++l) {
        const CustomRainLane *lane = &r->lanes[l];
        for (unsigned i = 0u; i < lane->station_count; ++i) {
            const float base = st.alphas[l][i];
            if (base <= 0.0f) continue;
            if (lane->cylinder_model < table_count) {
                const float a = custom_effects_rain_alpha(r, lane->stations[i], 0.0f, lane->cylinder_graze, eye, base);
                draw_rain_curtain(lane->cylinder_model, table, table_count, lane->stations[i], 0.0f, a);
            }
            if (lane->sheet_model < table_count) {
                const float a = custom_effects_rain_alpha(r, lane->stations[i], lane->sheet_yaw, lane->sheet_graze,
                    eye, base);
                draw_rain_curtain(lane->sheet_model, table, table_count, lane->stations[i], lane->sheet_yaw, a);
            }
        }
    }
    for (unsigned i = 0u; i < r->fixed_count; ++i) {
        const CustomRainFixed *f = &r->fixed[i];
        const float a = f->distance_fade
            ? custom_effects_rain_alpha(r, f->pos, f->yaw, f->graze, eye, 1.0f)
            : 1.0f;
        draw_rain_curtain(f->model, table, table_count, f->pos, f->yaw, a);
    }
}

/* ---- Hooks ---------------------------------------------------------------------------------- */

void custom_stage_effects_begin(const CustomStage *s, uint32_t slot)
{
    traffic_update(s, slot);
    if (!has_effects(&s->effects)) return;
    EffectState st;
    load_state(slot, &st);
    if (st.magic != STATE_MAGIC || st.stage_id != s->id) fresh_state(s, &st);
    const bool stepped = *recomp_memory(STAGE_SUSPENDED, 1u) == 0u;
    if (stepped) {
        ++st.frames;
        if (s->effects.storm.enabled) storm_step(&s->effects.storm, &st);
    }
    if (s->effects.fade_count != 0u) fade_step(s, &st);
    if (s->effects.storm.enabled) storm_flash_stage(s, &st);
    if (stepped) trace_state(&s->effects, &st);
    recomp_stage_scenery.frames = st.frames;
    store_state(slot, &st);
}

static float model_alpha(const CustomEffects *e, const EffectState *st, uint32_t model_index)
{
    for (unsigned i = 0u; i < e->fade_count; ++i)
        if (e->fades[i].model_index == model_index) return st->alpha[i];
    return 1.0f;
}

static const CustomLightRig *model_rig(const CustomEffects *e, uint32_t model_index)
{
    for (unsigned r = 0u; r < e->rig_count; ++r)
        for (unsigned m = 0u; m < e->rigs[r].model_count; ++m)
            if (e->rigs[r].models[m] == model_index) return &e->rigs[r];
    return NULL;
}

void custom_stage_effects_draw_model(const CustomStage *s, uint32_t slot, uint32_t model_index, uint32_t model)
{
    const CustomEffects *e = &s->effects;
    if (!has_effects(&s->effects)) {
        call_ecx(MODEL_DRAW, model);
        return;
    }
    EffectState st;
    load_state(slot, &st);
    const CustomLightRig *rig = model_rig(e, model_index);
    if (rig == NULL) {
        draw_with_alpha(model, model_alpha(e, &st, model_index));
        return;
    }
    /* pancratium_draw_torches_and_sky (DOA3 0x12f160) through light_rig_apply (0x12f100). */
    const bool flash = rig->has_flash && st.strike_left >= 0 && st.flash_left != 0;
    const int8_t *slots = flash ? rig->flash_lights : rig->lights;
    const uint32_t scratch = work_buffer(slot) + RIG_DESCS_OFFSET;
    uint32_t descs[CUSTOM_LIGHT_COUNT], stage[CUSTOM_LIGHT_COUNT];
    for (unsigned k = 0u; k < CUSTOM_LIGHT_COUNT; ++k) {
        stage[k] = STAGE_LIGHT_DESCS + k * LIGHT_DESC_SIZE;
        descs[k] = stage[k];
        if (slots[k] < 0) continue;
        uint32_t desc[LIGHT_DESC_SIZE / 4u];
        pool_desc(s, &st, slots[k], desc);
        descs[k] = scratch + k * LIGHT_DESC_SIZE;
        memcpy(recomp_memory(descs[k], LIGHT_DESC_SIZE), desc, LIGHT_DESC_SIZE);
    }
    commit_lights(descs);
    draw_with_alpha(model, model_alpha(e, &st, model_index));
    commit_lights(stage);
}

/* pancratium_banners_update / pancratium_draw_banners (DOA3 0x12f340, 0x12f250): cloth banners. */
static void draw_flipbooks(const CustomEffects *e, const EffectState *st, uint32_t model_table, uint32_t model_count,
    bool mirrored)
{
    for (unsigned f = 0u; f < e->flipbook_count; ++f) {
        const CustomFlipbook *book = &e->flipbooks[f];
        if (mirrored ? book->unmirrored : book->hidden) continue;
        for (unsigned i = 0u; i < book->instance_count; ++i) {
            const CustomFlipbookInstance *in = &book->instances[i];
            if (!mirrored && book->clear > 0.0f && custom_stage_camera_near(in->pos, book->clear)) continue;
            const uint32_t index = custom_effects_flipbook_frame(book, in, st->frames);
            if (index >= model_count) continue;
            uint32_t model = *recomp_memory_u32(model_table + index * 4u);
            if (model == 0u) continue;
            if (book->blend_into >= 0 && (uint32_t)book->blend_into < model_count) {
                const uint64_t at = (in->phase + (uint64_t)st->frames) % book->period * book->frame_count;
                const uint32_t next = book->frames[(at / book->period + 1u) % book->frame_count];
                const uint32_t to = next < model_count ? *recomp_memory_u32(model_table + next * 4u) : 0u;
                const uint32_t into = *recomp_memory_u32(model_table + (uint32_t)book->blend_into * 4u);
                const float share = (float)(at % book->period) / (float)book->period;
                if (to != 0u && into != 0u && custom_effects_blend_models(model, to, share, into)) model = into;
            }
            float basis[9];
            custom_effects_flipbook_basis(book, in, st->frames, basis);
            const float pos[3] = {in->pos[0], in->pos[1] + 1.0f, in->pos[2]};
            uint32_t offset[3];
            memcpy(offset, pos, sizeof offset);
            call_ecx(MATRIX_PUSH, 0u);
            call_ecx(MATRIX_LOAD, CAMERA_MATRIX);
            kernel_call_guest(MATRIX_TRANSLATE, offset, 3u);
            apply_basis(basis);
            draw_with_alpha(model, in->fade >= 0 && !mirrored ? st->alpha[in->fade] : 1.0f);
            call_ecx(MATRIX_POP, 1u);
        }
    }
}

void custom_stage_effects_draw_mirrored(const CustomStage *s, uint32_t slot, uint32_t model_table, uint32_t model_count)
{
    const CustomEffects *e = &s->effects;
    traffic_draw(s, slot, model_table, model_count);
    EffectState st;
    load_state(slot, &st);
    draw_flipbooks(e, &st, model_table, model_count, true);
    if (e->props.count != 0u)
        custom_stage_props_draw_mirrored(&e->props, s->id, slot, model_table, model_count, st.frames);
}

void custom_stage_effects_end(const CustomStage *s, uint32_t slot, uint32_t model_table, uint32_t model_count)
{
    const CustomEffects *e = &s->effects;
    traffic_draw(s, slot, model_table, model_count);
    if (e->flipbook_count == 0u && !has_movers(e) && !e->arcs.enabled && !e->particles.enabled && !e->rain.enabled &&
        !e->wall_burst.enabled) return;
    const bool suspended = (e->arcs.enabled || e->particles.enabled || e->rain.enabled || has_movers(e) ||
        e->wall_burst.enabled)
        ? (*recomp_memory(STAGE_SUSPENDED, 1u) != 0u)
        : false;
    EffectState st;
    const bool effects_on = has_effects(&s->effects);
    if (effects_on) load_state(slot, &st);
    else memset(&st, 0, sizeof st);

    draw_flipbooks(e, &st, model_table, model_count, false);

    if (e->props.count != 0u) {
        custom_stage_props_update_and_draw(&e->props, s->id, slot, model_table, model_count, st.frames,
            effects_on ? st.alpha : NULL, e->fade_count, suspended);
    }
    if (effects_on && !suspended) {
        bounce_update(s, &st);
        lane_update(s);
        store_state(slot, &st);
    }
    custom_stage_actors_update_and_draw(&e->actors, s->id, slot, model_table, model_count, st.frames, st.alpha,
        e->fade_count, suspended);
    custom_stage_loose_update_and_draw(&e->loose, s->id, slot, model_table, model_count, st.frames, st.alpha,
        e->fade_count, suspended);

    /* Before the stage's arcs, so a shocked gap sparks this update (DOA3
       0x12fc30). The arc models it shares were prepared by their first draw. */
    const uint32_t shocked = custom_stage_hazards_update_and_draw(&e->electrocution, &e->arcs, s->id, slot,
        model_table, model_count, suspended);

    custom_stage_burst_update_and_draw(&e->wall_burst, s->id, slot, model_table, model_count, suspended);

    if (e->arcs.enabled) {
        CustomRibbonStepContext rctx = {0};
        rctx.suspended = suspended;
        rctx.strike_left = effects_on && e->storm.enabled ? st.strike_left : -1;
        rctx.strike_far = effects_on && e->storm.enabled && st.strike_far != 0u;
        rctx.strike_target = effects_on ? st.strike_target : 0u;
        rctx.near_strikes = e->storm.strikes;
        rctx.near_strike_count = e->storm.strike_count;
        rctx.far_strikes = e->storm.far_strikes;
        rctx.far_strike_count = e->storm.far_strike_count;
        uint32_t visible = 0xffffffffu;
        for (unsigned g = 0u; g < e->arcs.gap_count && g < 32u; ++g) {
            const CustomArcGap *gap = &e->arcs.gaps[g];
            for (unsigned k = 0u; k < gap->fade_model_count; ++k) {
                if (effects_on && model_alpha(e, &st, gap->fade_models[k]) < 1.0f) {
                    visible &= ~(1u << g);
                    break;
                }
            }
        }
        rctx.visible_gaps_mask = visible;
        rctx.shock_gaps = shocked;
        custom_stage_ribbons_update_and_draw(&e->arcs, s->id, slot, model_table, model_count, &rctx);
    }

    if (e->particles.enabled) {
        custom_stage_particles_update_and_draw(&e->particles, s->id, slot, model_table, model_count, suspended);
        custom_stage_splash_update_and_draw(&e->particles, s->id, slot, model_table, model_count, st.frames, suspended);
    }
    if (e->rain.enabled) {
        rain_update_and_draw(s, slot, model_table, model_count, suspended);
    }
}

void custom_stage_effects_wind(const CustomStage *s, uint32_t slot)
{
    if (!s->effects.has_wind) return;
    const uint32_t record = work_buffer(slot) + WIND_OFFSET;
    memcpy(recomp_memory(record, CUSTOM_WIND_BYTES), s->effects.wind, CUSTOM_WIND_BYTES);
    kernel_call_guest(WIND_GUST_CONFIGURE, &record, 1u);
}
