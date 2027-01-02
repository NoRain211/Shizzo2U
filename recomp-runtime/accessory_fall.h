/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A hat or glasses knocked off a fighter: it tumbles, bounces off the stage and
   comes to rest. Host drawing only; lengths in metres, times in frames. */
#ifndef DOA2U_RECOMP_ACCESSORY_FALL_H
#define DOA2U_RECOMP_ACCESSORY_FALL_H

#include "costume_asset.h"

typedef struct RecompAccessoryFall {
    bool off;          /* knocked off; else it is worn and the rest is stale */
    float bone[16];    /* what the head bone would be for the mesh to lie where it does */
    float centre[3], speed[3], spin[3]; /* spin: radians a frame about each axis */
    float floor;       /* the last ground under it */
    float gyration;    /* its vertices' mean square distance from the centre */
    unsigned age, still; /* frames since it came off, and that it has lain still */
} RecompAccessoryFall;

/* The ground's height at (x, z), INFINITY where a wall or the stage's end is. */
typedef float RecompAccessoryGround(float x, float z);

/* Knocks `a` off `head`, which moved by `speed` this frame, over ground at `floor`. */
void recomp_accessory_fall_start(RecompAccessoryFall *f, RecompCostumeAsset *a,
    const float head[16], const float speed[3], float floor);
/* Moves it a frame. */
void recomp_accessory_fall_step(RecompAccessoryFall *f, RecompCostumeAsset *a, RecompAccessoryGround *ground);
/* Poses `a` where it is, for drawing. */
void recomp_accessory_fall_pose(const RecompAccessoryFall *f, RecompCostumeAsset *a);

#endif
