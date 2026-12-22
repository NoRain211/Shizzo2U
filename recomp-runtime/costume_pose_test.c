/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Unit tests for pure DOAXBV swimsuit pose helpers (costume_pose.c). */
#include "costume_pose.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define CHECK(cond) do { if (!(cond)) { \
    fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); return 1; } } while (0)

static bool approx_eq(float a, float b) { return fabsf(a - b) < 1e-4f; }

static int test_hand_shift_primary_and_mirror(void)
{
    /* Rotated + translated game bone and a DOAXBV bone with the same rotation
       but a shifted wrist origin. */
    const float ang = 0.7f;
    const float c = cosf(ang), s = sinf(ang);
    const float game_bone[16] = {
         c, 0.0f, s, 0.0f,
         0.0f, 1.0f, 0.0f, 0.0f,
        -s, 0.0f, c, 0.0f,
         1.25f, 0.85f, -0.40f, 1.0f,
    };
    float doax_bone[16];
    memcpy(doax_bone, game_bone, sizeof doax_bone);
    doax_bone[12] += 0.018f;
    doax_bone[13] -= 0.011f;
    doax_bone[14] += 0.023f;

    float shift_xyz[3];
    recomp_costume_hand_shift(game_bone, doax_bone, shift_xyz);
    const float shift[16] = {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        shift_xyz[0], shift_xyz[1], shift_xyz[2], 1.0f,
    };

    /* Primary pass: T * game_bone == doax_bone. */
    float seated[16];
    recomp_costume_mat_mul(shift, game_bone, seated);
    for (unsigned i = 0; i < 16u; ++i) CHECK(approx_eq(seated[i], doax_bone[i]));

    /* Mirror pass (reflect across plane y = -0.5): T * (game_bone * M) == doax_bone * M. */
    const float mirror[16] = {
        1.0f,  0.0f, 0.0f, 0.0f,
        0.0f, -1.0f, 0.0f, 0.0f,
        0.0f,  0.0f, 1.0f, 0.0f,
        0.0f, -1.0f, 0.0f, 1.0f,
    };
    float reflected_game[16], reflected_doax[16], seated_mirror[16];
    recomp_costume_mat_mul(game_bone, mirror, reflected_game);
    recomp_costume_mat_mul(doax_bone, mirror, reflected_doax);
    recomp_costume_mat_mul(shift, reflected_game, seated_mirror);
    for (unsigned i = 0; i < 16u; ++i) CHECK(approx_eq(seated_mirror[i], reflected_doax[i]));
    return 0;
}

static int test_part_classification(void)
{
    RecompCostumePart p;
    memset(&p, 0, sizeof p);
    p.world_count = 1u;
    p.bones[0] = 1u;
    CHECK(recomp_costume_part_is_head(&p));
    p.bones[0] = 17u;
    CHECK(recomp_costume_part_is_head(&p));
    p.bones[0] = 21u;
    CHECK(recomp_costume_part_is_head(&p));
    p.bones[0] = 0u;
    CHECK(!recomp_costume_part_is_head(&p));
    p.soft = true;
    p.soft_params[0] = 40.0f;
    CHECK(recomp_costume_part_is_head(&p));
    p.soft_params[0] = 120.0f;
    CHECK(!recomp_costume_part_is_head(&p));

    memset(&p, 0, sizeof p);
    p.has_material = true;
    p.material[0] = p.material[1] = p.material[2] = 1.0f;
    p.material[4] = p.material[5] = p.material[6] = 1.0f;
    p.material[8] = p.material[9] = p.material[10] = 0.1f;
    CHECK(recomp_costume_part_is_skin(&p));
    p.flags = 16u; /* cloth */
    CHECK(!recomp_costume_part_is_skin(&p));
    return 0;
}

int main(void)
{
    if (test_hand_shift_primary_and_mirror() != 0) return 1;
    if (test_part_classification() != 0) return 1;
    return 0;
}
