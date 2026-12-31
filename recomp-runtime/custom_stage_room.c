/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "custom_stage_room.h"

#include <math.h>
#include <stdbool.h>
#include <string.h>

#define PI 3.14159265f

/* Chosen by eye and on recorded fights in the two rooms there are. */
static const float WALL_GAP = 0.15f;      /* metres kept from a wall */
static const float NEAR_ENOUGH = 3.3f;    /* a view this far shows both fighters */
static const float TOO_NEAR = 3.0f, ALONG = 0.25f, BEHIND = 0.05f; /* what is wrong with a view (cost) */
static const float CUT_JUMP = 0.6f;       /* metres in an update: the game cut */
static const float TURN_SPEED = 0.03f, TURN_EASE = 0.005f; /* radians, an update, */
static const float TURN_HASTE = 0.16f;    /* and more where the view is too near */
static const float REACH_SPEED = 0.05f;   /* metres an update, away from the target */
static const float CUT_GAIN = 0.7f;       /* how much better another view has to be, */
static const uint32_t CUT_WAIT = 300u;    /* and for how long the last one has to have stood */
static const float WIDEST = 0.9f;         /* radians */
static const float CORNER_SLOPE = 3.0f;   /* metres nearer for each radian that a corner of the walls is nearer */

enum { WAYS = 144 };

/* How far the eye can be from the target, each way around it. */
typedef struct Reaches {
    float way[WAYS];
} Reaches;

/* Metres from a point to the first wall that way, less the gap. */
static float room_that_way(const CustomRoomWall *walls, unsigned count, const float from[3], float yaw)
{
    const float dx = sinf(yaw), dz = cosf(yaw);
    float best = 1000.0f;
    for (unsigned i = 0u; i < count; ++i) {
        const CustomRoomWall *w = &walls[i];
        const float ex = w->bx - w->ax, ez = w->bz - w->az, px = w->ax - from[0], pz = w->az - from[2];
        const float cross = dx * ez - dz * ex;
        if (fabsf(cross) < 1e-6f) continue;
        const float along = (px * ez - pz * ex) / cross, on = (px * dz - pz * dx) / cross;
        if (along > 0.0f && along < best && on >= 0.0f && on <= 1.0f) best = along;
    }
    return best > 2.0f * WALL_GAP ? best - WALL_GAP : best * 0.5f;
}

/* Eased beside a corner that sticks into the room, or the eye would leap as its line of sight crosses one. */
static void find_reaches(Reaches *r, const CustomRoomWall *walls, unsigned count, const float from[3])
{
    const float step = CORNER_SLOPE * 2.0f * PI / WAYS;
    for (unsigned i = 0u; i < WAYS; ++i) r->way[i] = room_that_way(walls, count, from, (float)i * 2.0f * PI / WAYS);
    for (unsigned i = 1u; i < 2u * WAYS; ++i) r->way[i % WAYS] = fminf(r->way[i % WAYS], r->way[(i - 1u) % WAYS] + step);
    for (unsigned i = 2u * WAYS; i-- > 0u;) r->way[i % WAYS] = fminf(r->way[i % WAYS], r->way[(i + 1u) % WAYS] + step);
}

static float reach_that_way(const Reaches *r, float yaw)
{
    const float at = (yaw / (2.0f * PI) - floorf(yaw / (2.0f * PI))) * WAYS;
    const unsigned i = (unsigned)at % WAYS;
    const float part = at - floorf(at);
    return r->way[i] * (1.0f - part) + r->way[(i + 1u) % WAYS] * part;
}

/* Being too near is worse the nearer. A view from the other side of the fight is nearly as good as the one the game
   asked for, one along the line of the fighters is not. */
static float cost(const Reaches *r, float yaw, float turn, float asked)
{
    const float need = asked < NEAR_ENOUGH ? asked : NEAR_ENOUGH, reach = reach_that_way(r, yaw + turn);
    const float lacks = reach < need ? 1.0f - reach / need : 0.0f, across = sinf(turn);
    return TOO_NEAR * lacks * lacks + ALONG * across * across + BEHIND * (1.0f - cosf(turn));
}

void custom_room_camera_fit(CustomRoomCamera *c, const CustomRoomWall *walls, unsigned wall_count, float ceiling,
    const float inside[3], float eye[3], const float target[3], float *fov)
{
    const float dx = eye[0] - target[0], dy = eye[1] - target[1], dz = eye[2] - target[2];
    const float asked = sqrtf(dx * dx + dz * dz), yaw = atan2f(dx, dz);
    if (asked < 0.01f) return;
    float moved = 0.0f;
    for (unsigned k = 0u; k < 3u; ++k) {
        moved = fmaxf(moved, fabsf(eye[k] - c->asked_eye[k]));
        moved = fmaxf(moved, fabsf(target[k] - c->asked_target[k]));
    }
    memcpy(c->asked_eye, eye, sizeof c->asked_eye);
    memcpy(c->asked_target, target, sizeof c->asked_target);

    /* The game looks at points in and behind a wall too, for one who lies against it. */
    const float off_x = target[0] - inside[0], off_z = target[2] - inside[2], off = sqrtf(off_x * off_x + off_z * off_z);
    const float held = off > 0.01f ? fminf(1.0f, room_that_way(walls, wall_count, inside, atan2f(off_x, off_z)) / off) : 1.0f;
    const float from[3] = {inside[0] + off_x * held, target[1], inside[2] + off_z * held};
    Reaches reaches;
    find_reaches(&reaches, walls, wall_count, from);
    float best = 0.0f, best_cost = cost(&reaches, yaw, 0.0f, asked);
    for (int i = -36; i <= 36; ++i) {
        const float turn = (float)i * PI / 36.0f, is = cost(&reaches, yaw, turn, asked);
        if (is < best_cost - 1e-4f) best_cost = is, best = turn;
    }
    const float now = cost(&reaches, yaw, c->turn, asked);
    bool cut = c->since_cut == 0u || moved > CUT_JUMP;
    if (c->since_cut > CUT_WAIT && now > best_cost + CUT_GAIN) cut = true;
    if (cut) {
        c->turn = best;
        c->speed = 0.0f;
        c->since_cut = 0u;
    } else {
        /* Downhill from where it is, so it keeps to its side of the fight. */
        const float left = cost(&reaches, yaw, c->turn - TURN_SPEED, asked);
        const float right = cost(&reaches, yaw, c->turn + TURN_SPEED, asked);
        const float fast = TURN_SPEED + TURN_HASTE * fminf(1.0f, now / TOO_NEAR);
        const float want = left < now && left <= right ? -fast : right < now ? fast : 0.0f;
        c->speed += fmaxf(-TURN_EASE, fminf(TURN_EASE, want - c->speed));
        c->turn += c->speed;
    }
    ++c->since_cut;

    const float reach = fminf(fminf(asked, reach_that_way(&reaches, yaw + c->turn)),
        room_that_way(walls, wall_count, from, yaw + c->turn));
    c->reach = cut ? reach : fminf(reach, c->reach + REACH_SPEED);
    /* The height goes with the distance, or a near wall would leave the eye right above the fighters. */
    const float share = c->reach / asked;
    eye[0] = from[0] + sinf(yaw + c->turn) * c->reach;
    eye[1] = fminf(target[1] + dy * share, ceiling);
    eye[2] = from[2] + cosf(yaw + c->turn) * c->reach;
    const float wide = 2.0f * atanf(tanf(*fov * 0.5f) / share);
    *fov = fmaxf(*fov, fminf(wide, WIDEST));
}
