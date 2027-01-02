/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "accessory_fall.h"
#include "costume_pose.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); return 1; } } while (0)

/* A hat's box, 30 x 10 x 30 cm, its brim down and 10 cm over the head bone. */
static float skinned[8 * 8];

void recomp_costume_pose_accessory(RecompCostumeAsset *a, const float bank[RECOMP_COSTUME_DOAX_BONES][16])
{
    for (unsigned v = 0u; v < 8u; ++v) {
        const float p[3] = {v & 1u ? 0.15f : -0.15f, v & 2u ? 0.2f : 0.1f, v & 4u ? 0.15f : -0.15f};
        for (unsigned c = 0u; c < 3u; ++c)
            a->parts[0].skinned[8u * v + c] = p[0] * bank[1][c] + p[1] * bank[1][4u + c] + p[2] * bank[1][8u + c] + bank[1][12u + c];
    }
}

static float room(float x, float z) { return fabsf(x) < 1.0f && fabsf(z) < 1.0f ? 0.5f : INFINITY; }

int main(void)
{
    RecompCostumePart part;
    RecompCostumeAsset hat;
    memset(&part, 0, sizeof part);
    memset(&hat, 0, sizeof hat);
    part.vertex_count = 8u;
    part.skinned = skinned;
    hat.parts = &part;
    hat.part_count = 1u;
    const float head[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0.2f, 2.0f, 0, 1};
    const float fast[3] = {1.0f, 0.0f, 0.0f}, still[3] = {0.0f};

    RecompAccessoryFall fall;
    recomp_accessory_fall_start(&fall, &hat, head, fast, 0.5f);
    CHECK(fall.off && fabsf(fall.centre[0] - 0.2f) < 1e-5f && fabsf(fall.centre[1] - 2.15f) < 1e-5f);
    CHECK(memcmp(fall.bone, head, sizeof head) == 0);
    CHECK(fabsf(fall.speed[0] - 0.075f) < 1e-6f); /* not as fast as a cut moves the head */
    float top = 0.0f, far = 0.0f;
    for (unsigned t = 0u; t < 600u; ++t) {
        recomp_accessory_fall_step(&fall, &hat, room);
        top = fmaxf(top, fall.centre[1]);
        far = fmaxf(far, fall.centre[0]);
        CHECK(isfinite(fall.centre[0]) && fall.centre[1] > 0.5f);
    }
    CHECK(top > 2.2f && far > 0.8f && far < 1.0f); /* up, across and off the wall */
    float low = INFINITY, high = -INFINITY;
    for (unsigned v = 0u; v < 8u; ++v) {
        low = fminf(low, skinned[8u * v + 1u]);
        high = fmaxf(high, skinned[8u * v + 1u]);
    }
    CHECK(fabsf(low - 0.5f) < 0.01f && high - low < 0.35f);
    const RecompAccessoryFall rest = fall;
    recomp_accessory_fall_step(&fall, &hat, room);
    CHECK(memcmp(&fall, &rest, sizeof rest) == 0); /* and then it lies still */

    /* Off a head beyond the stage's end it drops to the ground it was given. */
    float out[16];
    memcpy(out, head, sizeof out);
    out[12] = 5.0f;
    recomp_accessory_fall_start(&fall, &hat, out, still, 0.25f);
    for (unsigned t = 0u; t < 600u; ++t) recomp_accessory_fall_step(&fall, &hat, room);
    CHECK(fabsf(fall.centre[0] - 5.0f) < 0.6f && fall.centre[1] > 0.25f && fall.centre[1] < 0.5f);
    return 0;
}
