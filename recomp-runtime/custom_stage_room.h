/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_CUSTOM_STAGE_ROOM_H
#define DOA2U_RECOMP_CUSTOM_STAGE_ROOM_H

#include <stdint.h>

/* The camera of a closed stage ("room", docs/stages.md, section 2.6): nothing is drawn outside, so what the
   game's camera asks for is fitted between the walls. */

typedef struct CustomRoomWall {
    float ax, az, bx, bz;
} CustomRoomWall;

/* What a camera keeps between updates, in guest RAM. All zero starts it over. */
typedef struct CustomRoomCamera {
    float asked_eye[3], asked_target[3]; /* what the game last asked for: a jump is a cut */
    float turn, speed;                   /* radians it is turned from that, and how fast */
    float reach;                         /* metres from the target, level */
    uint32_t since_cut;                  /* updates, counted from 1 */
} CustomRoomCamera;

/* Fits an eye, and the full vertical field of view, for what it looks at. */
void custom_room_camera_fit(CustomRoomCamera *c, const CustomRoomWall *walls, unsigned wall_count, float ceiling,
    const float inside[3], float eye[3], const float target[3], float *fov);

#endif
