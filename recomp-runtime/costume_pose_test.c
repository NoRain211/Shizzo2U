/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Unit tests for pure DOAXBV swimsuit pose helpers (costume_pose.c). */
#include "costume_pose.h"
#include "multi_cloth_internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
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

static void set_identity(float m[16])
{
    memset(m, 0, 16u * sizeof(float));
    m[0] = m[5] = m[10] = m[15] = 1.0f;
}

static void make_euler_matrix(float rx, float ry, float rz, const float t[3], float out[16])
{
    const float cx = cosf(rx), sx = sinf(rx);
    const float cy = cosf(ry), sy = sinf(ry);
    const float cz = cosf(rz), sz = sinf(rz);
    const float mx[16] = {1,0,0,0, 0,cx,-sx,0, 0,sx,cx,0, 0,0,0,1};
    const float my[16] = {cy,0,sy,0, 0,1,0,0, -sy,0,cy,0, 0,0,0,1};
    const float mz[16] = {cz,sz,0,0, -sz,cz,0,0, 0,0,1,0, 0,0,0,1};
    float tmp[16];
    recomp_costume_mat_mul(mz, my, tmp);
    recomp_costume_mat_mul(tmp, mx, out);
    out[12] = t[0];
    out[13] = t[1];
    out[14] = t[2];
    out[15] = 1.0f;
}

static void transform_point(const float p[3], const float m[16], float out[3])
{
    for (unsigned c = 0; c < 3u; ++c)
        out[c] = p[0] * m[c] + p[1] * m[4u + c] + p[2] * m[8u + c] + m[12u + c];
}

/* Regression test: DOA2U's 15-bone palette omits clavicles (16, 20), and
   DOAXBV recipe relative[16<-0]/relative[20<-0] store arbitrary idle-frame
   tilts (e.g. Tina's two capture batches tilt bone 16/20 by -15/+18 deg,
   dropping shoulders 3.2-3.7 cm and shearing chest/clavicle seams). Verify
   doax_bank keeps clavicles aligned to the live chest, propagates un-dropped
   shoulders and wrists, stays invariant across capture batches, and still
   applies non-clavicle relative rotations (e.g. bone 23<-2). */
static int test_clavicle_alignment_ignores_captured_tilt(void)
{
    enum { HIER_COUNT = 10, REL_COUNT = 3 };
    static const uint32_t hier_bones[HIER_COUNT] = {23u, 0u, 16u, 20u, 8u, 14u, 4u, 10u, 5u, 11u};
    static const uint32_t hier_parents[HIER_COUNT] = {2u, 23u, 0u, 0u, 16u, 20u, 8u, 14u, 4u, 10u};
    static const float hier_offsets[HIER_COUNT][3] = {
        { 0.00f,  0.12f,  0.00f}, /* 23 <- 2  */
        { 0.00f,  0.11f,  0.00f}, /*  0 <- 23 */
        { 0.00f,  0.19f, -0.04f}, /* 16 <- 0  */
        { 0.00f,  0.19f, -0.04f}, /* 20 <- 0  */
        { 0.12f,  0.00f,  0.00f}, /*  8 <- 16 */
        {-0.12f,  0.00f,  0.00f}, /* 14 <- 20 */
        { 0.22f,  0.00f,  0.00f}, /*  4 <- 8  */
        {-0.22f,  0.00f,  0.00f}, /* 10 <- 14 */
        { 0.20f,  0.00f,  0.00f}, /*  5 <- 4  */
        {-0.20f,  0.00f,  0.00f}, /* 11 <- 10 */
    };
    const float clav_t[3] = {0.0f, 0.19f, -0.04f};
    const float ab_t[3] = {0.0f, 0.12f, 0.0f};
    const float deg = 3.14159265f / 180.0f;

    /* Three synthetic parts:
       0: chest-only cloth vertex at each shoulder socket (bones={0})
       1: right shoulder seam 50/50 weighted chest (0) + right clavicle (16)
       2: left shoulder seam 50/50 weighted chest (0) + left clavicle (20) */
    const float cloth_verts[2][8] = {
        { 0.12f, 0.19f, -0.04f,  0.0f, 1.0f, 0.0f,  0.0f, 0.0f},
        {-0.12f, 0.19f, -0.04f,  0.0f, 1.0f, 0.0f,  0.0f, 0.0f},
    };
    const float seam_r_verts[1][9] = {
        { 0.12f, 0.19f, -0.04f,  0.5f,  0.0f, 1.0f, 0.0f,  0.0f, 0.0f},
    };
    const float seam_l_verts[1][9] = {
        {-0.12f, 0.19f, -0.04f,  0.5f,  0.0f, 1.0f, 0.0f,  0.0f, 0.0f},
    };
    /* Abdomen vertex to verify non-clavicle relative[23<-2] rotation still applies. */
    const float ab_verts[1][8] = {
        { 0.0f, 0.10f, 0.0f,  0.0f, 1.0f, 0.0f,  0.0f, 0.0f},
    };
    uint16_t idx2[3] = {0u, 1u, 0u};
    uint16_t idx1[3] = {0u, 0u, 0u};
    float skinned_cloth[16] = {0}, skinned_r[8] = {0}, skinned_l[8] = {0}, skinned_ab[8] = {0};

    RecompCostumePart parts[4];
    memset(parts, 0, sizeof parts);

    parts[0].stride = 32u; parts[0].fvf = 0x112u; parts[0].primitive = 5u;
    parts[0].vertex_count = 2u; parts[0].index_count = 3u; parts[0].flags = 16u;
    parts[0].world_count = 1u; parts[0].bones[0] = 0u;
    set_identity(parts[0].offsets[0]);
    parts[0].vertices = (uint8_t *)cloth_verts; parts[0].indices = idx2;
    parts[0].skinned = skinned_cloth;

    parts[1].stride = 36u; parts[1].fvf = 0x116u; parts[1].primitive = 5u;
    parts[1].vertex_count = 1u; parts[1].index_count = 3u;
    parts[1].world_count = 2u; parts[1].bones[0] = 0u; parts[1].bones[1] = 16u;
    set_identity(parts[1].offsets[0]);
    set_identity(parts[1].offsets[1]);
    parts[1].offsets[1][13] = -0.19f; parts[1].offsets[1][14] = 0.04f;
    parts[1].vertices = (uint8_t *)seam_r_verts; parts[1].indices = idx1;
    parts[1].skinned = skinned_r;

    parts[2].stride = 36u; parts[2].fvf = 0x116u; parts[2].primitive = 5u;
    parts[2].vertex_count = 1u; parts[2].index_count = 3u;
    parts[2].world_count = 2u; parts[2].bones[0] = 0u; parts[2].bones[1] = 20u;
    set_identity(parts[2].offsets[0]);
    set_identity(parts[2].offsets[1]);
    parts[2].offsets[1][13] = -0.19f; parts[2].offsets[1][14] = 0.04f;
    parts[2].vertices = (uint8_t *)seam_l_verts; parts[2].indices = idx1;
    parts[2].skinned = skinned_l;

    parts[3].stride = 32u; parts[3].fvf = 0x112u; parts[3].primitive = 5u;
    parts[3].vertex_count = 1u; parts[3].index_count = 3u;
    parts[3].world_count = 1u; parts[3].bones[0] = 23u;
    set_identity(parts[3].offsets[0]);
    parts[3].vertices = (uint8_t *)ab_verts; parts[3].indices = idx1;
    parts[3].skinned = skinned_ab;

    RecompCostumeAsset asset;
    memset(&asset, 0, sizeof asset);
    asset.hierarchy_count = HIER_COUNT;
    for (unsigned h = 0; h < HIER_COUNT; ++h) {
        asset.hierarchy_bone[h] = hier_bones[h];
        asset.hierarchy_parent[h] = hier_parents[h];
        memcpy(asset.hierarchy_offset[h], hier_offsets[h], sizeof hier_offsets[h]);
    }
    asset.relative_count = REL_COUNT;
    asset.relative_bone[0] = 23u; asset.relative_parent[0] = 2u;
    make_euler_matrix(20.0f * deg, 0.0f, 0.0f, ab_t, asset.relative[0]);
    asset.relative_bone[1] = 16u; asset.relative_parent[1] = 0u;
    make_euler_matrix(0.0f, -5.0f * deg, -15.0f * deg, clav_t, asset.relative[1]);
    asset.relative_bone[2] = 20u; asset.relative_parent[2] = 0u;
    make_euler_matrix(0.0f, 11.0f * deg, 18.0f * deg, clav_t, asset.relative[2]);
    asset.part_count = 4u;
    asset.parts = parts;

    /* Build live game_bones with a rotated chest so we confirm clavicles follow
       the live chest rather than world identity. */
    float game[RECOMP_COSTUME_DOAX_BONES][16];
    for (unsigned b = 0; b < RECOMP_COSTUME_DOAX_BONES; ++b) set_identity(game[b]);
    const float chest_t[3] = {0.0f, 0.23f, 0.0f};
    make_euler_matrix(8.0f * deg, 15.0f * deg, 0.0f, chest_t, game[0]);
    /* Build rest arm positions in the live chest frame so expected hand_shift == 0. */
    const float arm_r_local[3] = { 0.12f, 0.19f, -0.04f};
    const float arm_l_local[3] = {-0.12f, 0.19f, -0.04f};
    const float elb_r_local[3] = { 0.34f, 0.19f, -0.04f};
    const float elb_l_local[3] = {-0.34f, 0.19f, -0.04f};
    const float wri_r_local[3] = { 0.54f, 0.19f, -0.04f};
    const float wri_l_local[3] = {-0.54f, 0.19f, -0.04f};
    for (unsigned b = 0; b < 3u; ++b) {
        game[8][b * 4] = game[4][b * 4] = game[5][b * 4] = game[0][b * 4];
        game[8][b * 4 + 1] = game[4][b * 4 + 1] = game[5][b * 4 + 1] = game[0][b * 4 + 1];
        game[8][b * 4 + 2] = game[4][b * 4 + 2] = game[5][b * 4 + 2] = game[0][b * 4 + 2];
        game[14][b * 4] = game[10][b * 4] = game[11][b * 4] = game[0][b * 4];
        game[14][b * 4 + 1] = game[10][b * 4 + 1] = game[11][b * 4 + 1] = game[0][b * 4 + 1];
        game[14][b * 4 + 2] = game[10][b * 4 + 2] = game[11][b * 4 + 2] = game[0][b * 4 + 2];
    }
    transform_point(arm_r_local, game[0], game[8] + 12);
    transform_point(arm_l_local, game[0], game[14] + 12);
    transform_point(elb_r_local, game[0], game[4] + 12);
    transform_point(elb_l_local, game[0], game[10] + 12);
    transform_point(wri_r_local, game[0], game[5] + 12);
    transform_point(wri_l_local, game[0], game[11] + 12);

    RecompCostumeFighterPose pose;
    memset(&pose, 0, sizeof pose);
    recomp_costume_pose_fighter(&pose, &asset, game, 1u, false, true, NULL, NULL, NULL);

    /* Check non-clavicle relative[23<-2] rotation (20 deg around X) still applies. */
    CHECK(fabsf(skinned_ab[2] - (-0.10f * sinf(20.0f * deg))) < 1e-4f);
    /* Chest-only cloth and 50/50 chest+clavicle seam vertices must match exactly. */
    for (unsigned c = 0; c < 3u; ++c) {
        CHECK(approx_eq(skinned_r[c], skinned_cloth[c]));
        CHECK(approx_eq(skinned_l[c], skinned_cloth[8 + c]));
    }
    /* Recompute expected wrist shift against the actual live-chest FK offset from 23<-2. */
    const float expected_chest_delta[3] = {
        0.0f,
        0.11f * (cosf(20.0f * deg) - 1.0f),
        -0.11f * sinf(20.0f * deg),
    };
    float expected_wri_r[16], expected_wri_l[16], want_shift[2][3];
    memcpy(expected_wri_r, game[5], sizeof expected_wri_r);
    memcpy(expected_wri_l, game[11], sizeof expected_wri_l);
    for (unsigned c = 0; c < 3u; ++c) {
        expected_wri_r[12 + c] += expected_chest_delta[c];
        expected_wri_l[12 + c] += expected_chest_delta[c];
    }
    recomp_costume_hand_shift(game[5], expected_wri_r, want_shift[0]);
    recomp_costume_hand_shift(game[11], expected_wri_l, want_shift[1]);
    for (unsigned c = 0; c < 3u; ++c) {
        CHECK(approx_eq(pose.hand_shift[0][c], want_shift[0][c]));
        CHECK(approx_eq(pose.hand_shift[1][c], want_shift[1][c]));
    }

    /* Changing to a second capture batch with different clavicle tilts must yield
       identical shoulder seam positions and wrist shifts. */
    float prev_r[3], prev_l[3];
    memcpy(prev_r, skinned_r, sizeof prev_r);
    memcpy(prev_l, skinned_l, sizeof prev_l);
    make_euler_matrix(0.0f, 24.0f * deg, -2.0f * deg, clav_t, asset.relative[1]);
    make_euler_matrix(0.0f, -19.0f * deg, 14.0f * deg, clav_t, asset.relative[2]);
    recomp_costume_pose_fighter(&pose, &asset, game, 2u, false, true, NULL, NULL, NULL);
    for (unsigned c = 0; c < 3u; ++c) {
        CHECK(approx_eq(skinned_r[c], prev_r[c]));
        CHECK(approx_eq(skinned_l[c], prev_l[c]));
        CHECK(approx_eq(pose.hand_shift[0][c], want_shift[0][c]));
        CHECK(approx_eq(pose.hand_shift[1][c], want_shift[1][c]));
    }
    recomp_costume_pose_free(&pose);
    return 0;
}

/* Chest fabric takes the softness of the skin right under it and keeps its own
   away from the skin, so both swing together. */
static int test_chest_fabric_swings_with_the_skin_under_it(void)
{
    /* The fabric is bound to another bone first: the chest bind places it. */
    const float skin_verts[2][8] = {
        { 0.00f, 0.0f, 0.100f,  0.0f, 0.0f, 1.0f,  0.0f, 0.0f},
        { 0.10f, 0.0f, 0.100f,  0.0f, 0.0f, 1.0f,  0.0f, 0.0f},
    };
    const float cloth_verts[3][9] = {
        { 1.00f, 0.0f, 0.103f,  0.0f,  0.0f, 0.0f, 1.0f,  0.0f, 0.0f}, /* on the skin */
        { 1.00f, 0.0f, 0.115f,  0.0f,  0.0f, 0.0f, 1.0f,  0.0f, 0.0f}, /* halfway through the fade */
        { 1.00f, 0.0f, 0.200f,  0.0f,  0.0f, 0.0f, 1.0f,  0.0f, 0.0f}, /* away from it */
    };
    uint16_t idx[3] = {0u, 1u, 0u};
    float skin_mask[2] = {0.8f, 0.8f}, cloth_mask[3] = {0.2f, 0.2f, 0.2f};
    float skinned_skin[16] = {0}, skinned_cloth[24] = {0};
    RecompCostumePart parts[2];
    memset(parts, 0, sizeof parts);
    for (unsigned i = 0; i < 2u; ++i) {
        parts[i].primitive = 5u; parts[i].index_count = 3u; parts[i].indices = idx;
        parts[i].soft = true; parts[i].soft_params[0] = 110.0f;
        set_identity(parts[i].offsets[0]);
        set_identity(parts[i].offsets[1]);
    }
    parts[0].stride = 36u; parts[0].fvf = 0x116u; parts[0].flags = 16u; parts[0].vertex_count = 3u;
    parts[0].world_count = 2u; parts[0].bones[0] = 23u; parts[0].bones[1] = 0u;
    parts[0].offsets[1][12] = -1.0f;
    parts[0].vertices = (uint8_t *)cloth_verts; parts[0].mask = cloth_mask; parts[0].skinned = skinned_cloth;
    parts[1].stride = 32u; parts[1].fvf = 0x112u; parts[1].vertex_count = 2u; parts[1].world_count = 1u;
    parts[1].vertices = (uint8_t *)skin_verts; parts[1].mask = skin_mask; parts[1].skinned = skinned_skin;

    RecompCostumeAsset asset;
    memset(&asset, 0, sizeof asset);
    asset.part_count = 2u;
    asset.parts = parts;
    float game[RECOMP_COSTUME_DOAX_BONES][16];
    for (unsigned b = 0; b < RECOMP_COSTUME_DOAX_BONES; ++b) set_identity(game[b]);
    RecompCostumeFighterPose pose;
    memset(&pose, 0, sizeof pose);
    for (uint32_t present = 1u; present <= 2u; ++present) {
        recomp_costume_pose_fighter(&pose, &asset, game, present, false, true, NULL, NULL, NULL);
        CHECK(approx_eq(cloth_mask[0], 0.8f));
        CHECK(approx_eq(cloth_mask[1], 0.5f)); /* matched once, not again each frame */
        CHECK(approx_eq(cloth_mask[2], 0.2f));
        CHECK(approx_eq(skin_mask[0], 0.8f));
    }
    recomp_costume_pose_free(&pose);
    return 0;
}

/* Live DOA2U hand morph transfer reproduces multi-finger gestures (e.g.
   Ayane's two-finger ninjutsu sign), keeps unmorphed wrist-seam vertices
   locked, gates distant glove pads on padded costumes like Hitomi COS. 1,
   and falls back cleanly to fist/flat when no correspondence exists. */
static int test_live_hand_morph_transfer(void)
{
    /* Six left-hand (bone 11, -X) vertices: v0 wrist seam, v1..v5 five fingertips. */
    const float hand_verts[6][8] = {
        {-0.015f,  0.000f,  0.000f,  0.0f, 1.0f, 0.0f,  0.0f, 0.0f}, /* wrist seam */
        {-0.102f, -0.016f,  0.047f,  0.0f, 1.0f, 0.0f,  0.0f, 0.0f}, /* thumb */
        {-0.158f, -0.002f,  0.023f,  0.0f, 1.0f, 0.0f,  0.0f, 0.0f}, /* index */
        {-0.166f, -0.015f,  0.002f,  0.0f, 1.0f, 0.0f,  0.0f, 0.0f}, /* middle */
        {-0.149f, -0.028f, -0.013f,  0.0f, 1.0f, 0.0f,  0.0f, 0.0f}, /* ring */
        {-0.122f, -0.022f, -0.038f,  0.0f, 1.0f, 0.0f,  0.0f, 0.0f}, /* pinky */
    };
    /* DOAXBV fist/flat deltas: zero on wrist seam v0, non-zero on v1..v5. */
    const float fist_d[6 * 3] = {
        0.0f, 0.0f, 0.0f,
        0.020f, -0.020f, -0.010f,
        0.067f, -0.021f, -0.005f,
        0.079f, -0.014f,  0.000f,
        0.067f,  0.000f,  0.005f,
        0.049f,  0.020f,  0.010f,
    };
    const float flat_d[6 * 3] = {
        0.0f, 0.0f, 0.0f,
        -0.003f, 0.023f,  0.000f,
        -0.004f, 0.018f,  0.000f,
        -0.008f, 0.031f,  0.000f,
        -0.017f, 0.043f,  0.000f,
        -0.014f, 0.032f,  0.000f,
    };
    uint16_t idx[3] = {0u, 1u, 2u};
    float skinned0[6 * 8] = {0}, skinned1[4 * 8] = {0};

    /* Two parts sharing the same vertex prefix (as DOAXBV hand material slices do). */
    RecompCostumePart parts[2];
    memset(parts, 0, sizeof parts);
    for (unsigned i = 0u; i < 2u; ++i) {
        parts[i].stride = 32u;
        parts[i].fvf = 0x112u;
        parts[i].primitive = 5u;
        parts[i].index_count = 3u;
        parts[i].indices = idx;
        parts[i].world_count = 1u;
        parts[i].bones[0] = 11u;
        parts[i].hand_bone = 11u;
        set_identity(parts[i].offsets[0]);
        parts[i].vertices = (uint8_t *)hand_verts;
        parts[i].fist = (float *)fist_d;
        parts[i].flat = (float *)flat_d;
    }
    parts[0].vertex_count = 6u;
    parts[0].skinned = skinned0;
    parts[1].vertex_count = 4u;
    parts[1].skinned = skinned1;

    RecompCostumeAsset asset;
    memset(&asset, 0, sizeof asset);
    asset.serial = 7u;
    asset.part_count = 2u;
    asset.parts = parts;

    float game[RECOMP_COSTUME_DOAX_BONES][16];
    for (unsigned b = 0u; b < RECOMP_COSTUME_DOAX_BONES; ++b) set_identity(game[b]);

    RecompCostumeFighterPose pose;
    memset(&pose, 0, sizeof pose);

    /* 1. Exact 1-to-1 Ayane two-finger ninjutsu pose: index & middle extend
          straight together, ring & pinky curl, thumb tucks, wrist stays locked
          even when the fallback flat weight is 1.0. */
    const float exact_rest[6 * 3] = {
        -0.015f,  0.000f,  0.000f,
        -0.102f, -0.016f,  0.047f,
        -0.158f, -0.002f,  0.023f,
        -0.166f, -0.015f,  0.002f,
        -0.149f, -0.028f, -0.013f,
        -0.122f, -0.022f, -0.038f,
    };
    const float ninjutsu_delta[6 * 3] = {
         0.010f,  0.010f,  0.010f, /* wrist seam delta must be ignored */
         0.021f,  0.007f, -0.018f, /* thumb tucked */
        -0.004f,  0.017f, -0.004f, /* index extended */
        -0.009f,  0.029f,  0.003f, /* middle extended */
         0.047f,  0.011f, -0.001f, /* ring curled */
         0.037f,  0.003f,  0.017f, /* pinky curled */
    };
    RecompCostumeHandMorph morph[2];
    memset(morph, 0, sizeof morph);
    morph[1].count = 6u;
    morph[1].source_key = 101ull;
    morph[1].rest = exact_rest;
    morph[1].delta = ninjutsu_delta;
    const float zero_w[2] = {0.0f, 0.0f};
    const float flat_w[2] = {0.0f, 1.0f};
    recomp_costume_pose_fighter(&pose, &asset, game, 1u, true, false, zero_w, flat_w, morph);

    /* Wrist seam stays at exact base position. */
    CHECK(approx_eq(skinned0[0 * 8 + 0], -0.015f));
    CHECK(approx_eq(skinned0[0 * 8 + 1],  0.000f));
    /* Index & middle extended, ring & pinky curled (NOT flat!). */
    CHECK(approx_eq(skinned0[2 * 8 + 0], -0.162f));
    CHECK(approx_eq(skinned0[3 * 8 + 0], -0.175f));
    CHECK(approx_eq(skinned0[4 * 8 + 0], -0.102f));
    CHECK(approx_eq(skinned0[5 * 8 + 0], -0.085f));
    /* Sibling prefix part reused the exact same binds. */
    for (unsigned v = 0u; v < 4u; ++v)
        for (unsigned c = 0u; c < 3u; ++c)
            CHECK(approx_eq(skinned1[v * 8 + c], skinned0[v * 8 + c]));

    /* 2. Gloved costume (~2 mm finger offset with two-neighbor K-NN blend on
          index; >= 12 mm bulky pad offset on thumb gated cleanly to 0; 80%
          strong coverage still passes the 75% usability gate). */
    const float gloved_rest[6 * 3] = {
        -0.102f,  0.002f,  0.047f, /* thumb: 18 mm away -> gated to 0 */
        -0.158f,  0.000f,  0.023f, /* index neighbor A: 2 mm away */
        -0.158f, -0.004f,  0.023f, /* index neighbor B: 2 mm away (equal weight) */
        -0.166f, -0.013f,  0.002f, /* middle: 2 mm away -> full transfer */
        -0.149f, -0.026f, -0.013f, /* ring: 2 mm away -> full transfer */
        -0.122f, -0.020f, -0.038f, /* pinky: 2 mm away -> full transfer */
    };
    const float gloved_delta[6 * 3] = {
         0.025f, -0.015f,  0.000f,
         0.040f,  0.000f,  0.000f, /* blends with neighbor B -> 0.050 */
         0.060f,  0.000f,  0.000f,
         0.060f,  0.000f,  0.000f,
         0.055f,  0.000f,  0.000f,
         0.040f,  0.000f,  0.000f,
    };
    morph[1].count = 6u;
    morph[1].source_key = 202ull;
    morph[1].rest = gloved_rest;
    morph[1].delta = gloved_delta;
    recomp_costume_pose_fighter(&pose, &asset, game, 2u, true, false, zero_w, zero_w, morph);
    CHECK(approx_eq(skinned0[1 * 8 + 0], -0.102f)); /* gated to 0 */
    CHECK(approx_eq(skinned0[2 * 8 + 0], -0.108f)); /* -0.158 + avg(0.040, 0.060) */
    CHECK(approx_eq(skinned0[4 * 8 + 0], -0.094f)); /* -0.149 + 0.055 */

    /* 3. Partial-coverage imported hand (3/5 = 60% strong match on thumb/index/
          middle, weak < 0.5 gated ring, unmatched pinky): duplicating the 3
          matched vertices in sibling parts[1] must NOT double-count them to
          6/8 (75%) and must fall back cleanly to fist/flat. */
    const float partial_rest[5 * 3] = {
        -0.102f, -0.016f,  0.047f, /* thumb: exact (duplicated in parts[1]) */
        -0.158f, -0.002f,  0.023f, /* index: exact (duplicated in parts[1]) */
        -0.166f, -0.015f,  0.002f, /* middle: exact (duplicated in parts[1]) */
        -0.149f, -0.018f, -0.013f, /* ring: 10 mm away -> gate 0.25 (< 0.5) */
        -0.300f,  0.000f,  0.000f, /* pinky: unmatched */
    };
    const float partial_delta[5 * 3] = {
         0.010f, 0.0f, 0.0f,
         0.010f, 0.0f, 0.0f,
         0.010f, 0.0f, 0.0f,
         0.010f, 0.0f, 0.0f,
         0.010f, 0.0f, 0.0f,
    };
    const float fist_w[2] = {0.0f, 1.0f};
    morph[1].count = 5u;
    morph[1].source_key = 303ull;
    morph[1].rest = partial_rest;
    morph[1].delta = partial_delta;
    recomp_costume_pose_fighter(&pose, &asset, game, 3u, true, false, fist_w, zero_w, morph);
    CHECK(approx_eq(skinned0[2 * 8 + 0], -0.158f + 0.067f));
    CHECK(approx_eq(skinned0[0 * 8 + 0], -0.015f));

    /* 4. Collapsed DOA1U swap-mesh hand channel at exact 1/3 frequency (six
          interleaved triples of (wrist, distinct A, distinct B) where the
          first six distinct vertices match exact_rest 100%) is rejected and
          falls back to fist/flat instead of collapsing fingers to the wrist. */
    float doa1_rest[18 * 3];
    float doa1_delta[18 * 3];
    for (unsigned t = 0u; t < 6u; ++t) {
        const unsigned w = t * 3u;
        doa1_rest[w * 3u + 0u] = -0.02f;
        doa1_rest[w * 3u + 1u] =  0.00f;
        doa1_rest[w * 3u + 2u] =  0.00f;
        doa1_delta[w * 3u + 0u] = 0.0f;
        doa1_delta[w * 3u + 1u] = 0.0f;
        doa1_delta[w * 3u + 2u] = 0.0f;
        const unsigned a = w + 1u;
        for (unsigned c = 0u; c < 3u; ++c) {
            doa1_rest[a * 3u + c] = exact_rest[t * 3u + c];
            doa1_delta[a * 3u + c] = (c == 0u ? -0.02f : 0.0f) - exact_rest[t * 3u + c];
        }
        const unsigned b = w + 2u;
        doa1_rest[b * 3u + 0u] = -0.05f - 0.01f * (float)t;
        doa1_rest[b * 3u + 1u] =  0.02f;
        doa1_rest[b * 3u + 2u] = -0.01f;
        doa1_delta[b * 3u + 0u] = 0.0f;
        doa1_delta[b * 3u + 1u] = 0.0f;
        doa1_delta[b * 3u + 2u] = 0.0f;
    }
    morph[1].count = 18u;
    morph[1].source_key = 404ull;
    morph[1].rest = doa1_rest;
    morph[1].delta = doa1_delta;
    recomp_costume_pose_fighter(&pose, &asset, game, 4u, true, false, fist_w, zero_w, morph);
    CHECK(approx_eq(skinned0[2 * 8 + 0], -0.158f + 0.067f));
    CHECK(approx_eq(skinned0[0 * 8 + 0], -0.015f));

    recomp_costume_pose_free(&pose);
    return 0;
}

static int test_accessory_follows_its_bone(void)
{
    const float vertex[8] = {0.1f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.25f, 0.5f};
    float skinned[8];
    RecompCostumePart part;
    memset(&part, 0, sizeof part);
    part.vertex_count = 1u;
    part.vertices = (uint8_t *)vertex;
    part.stride = 32u;
    part.fvf = 0x112u;
    part.world_count = 1u;
    part.bones[0] = 10u;
    /* Placed 0.2 up the bone; the bone is turned a quarter about z and moved. */
    for (unsigned i = 0u; i < 4u; ++i) part.offsets[0][i * 5u] = 1.0f;
    part.offsets[0][13] = 0.2f;
    part.skinned = skinned;
    RecompCostumeAsset asset;
    memset(&asset, 0, sizeof asset);
    asset.part_count = 1u;
    asset.parts = &part;
    float bank[RECOMP_COSTUME_DOAX_BONES][16] = {{0}};
    const float turned[16] = {0, 1, 0, 0, -1, 0, 0, 0, 0, 0, 1, 0, 1.0f, 2.0f, 3.0f, 1};
    memcpy(bank[10], turned, sizeof turned);
    recomp_costume_pose_accessory(&asset, bank);
    const float want[8] = {0.8f, 2.1f, 3.0f, 0.0f, 1.0f, 0.0f, 0.25f, 0.5f};
    for (unsigned i = 0u; i < 8u; ++i) CHECK(approx_eq(skinned[i], want[i]));

    /* A heeled foot's ankle: this vertex is the parent bone's, 0.3 up it. */
    float stream[8] = {0.0f, 0.3f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f}, bent[8] = {0};
    uint32_t words[] = {16u, 0u, RECOMP_SUIT_JOINT_END, RECOMP_SUIT_JOINT_END, 0u};
    RecompSuitJoint joint = {.bone_a = 10u, .bone_b = 13u, .stream_count = 1u, .stream = stream,
        .word_count = 5u, .words = words};
    part.vertices = (uint8_t *)bent;
    part.offsets[0][13] = 0.0f;
    part.joint = &joint;
    for (unsigned i = 0u; i < 4u; ++i) bank[13][i * 5u] = 1.0f;
    bank[13][13] = 5.0f;
    recomp_costume_pose_accessory(&asset, bank);
    CHECK(approx_eq(skinned[0], 0.0f) && approx_eq(skinned[1], 5.3f) && approx_eq(skinned[2], 0.0f));
    CHECK(approx_eq(skinned[4], 1.0f));
    return 0;
}

static int test_heels_shorten_the_legs_and_hide_the_bare_feet(void)
{
    /* One vertex each on the hips, a bent leg's knee end, its ankle end and its foot. */
    static const uint32_t bone[4] = {2u, 6u, 7u, 3u};
    static const float r = 0.70710678f; /* the thigh's vertex is stored turned by 45 degrees */
    static const float vertex[4][8] = {{0.0f, 0.1f, 0.0f}, {-0.4f * 0.70710678f, -0.4f * 0.70710678f, 0.0f,
            0.6f * 0.70710678f, 0.6f * 0.70710678f, 0.8f},
        {0.0f, -0.4f, 0.0f}, {0.0f, 0.0f, 0.0f}};
    float skinned[4][8];
    RecompCostumePart parts[4];
    memset(parts, 0, sizeof parts);
    for (unsigned i = 0u; i < 4u; ++i) {
        parts[i].stride = 32u;
        parts[i].fvf = 0x112u;
        parts[i].vertex_count = parts[i].index_count = 1u;
        parts[i].vertices = (uint8_t *)vertex[i];
        parts[i].skinned = skinned[i];
        parts[i].world_count = 1u;
        parts[i].bones[0] = bone[i];
        for (unsigned k = 0u; k < 4u; ++k) parts[i].offsets[0][k * 5u] = 1.0f;
    }
    parts[1].offsets[0][0] = parts[1].offsets[0][1] = parts[1].offsets[0][5] = r;
    parts[1].offsets[0][4] = -r;
    CHECK(recomp_costume_part_is_foot(&parts[3]) && !recomp_costume_part_is_foot(&parts[2]));
    parts[3].flags = 16u;
    CHECK(!recomp_costume_part_is_foot(&parts[3])); /* a shoe */
    parts[3].flags = 0u;
    RecompCostumeAsset asset;
    memset(&asset, 0, sizeof asset);
    asset.part_count = 4u;
    asset.parts = parts;
    float game[RECOMP_COSTUME_DOAX_BONES][16];
    memset(game, 0, sizeof game);
    for (unsigned b = 0u; b < RECOMP_COSTUME_DOAX_BONES; ++b)
        for (unsigned k = 0u; k < 4u; ++k) game[b][k * 5u] = 1.0f;
    const float bend = 0.4f, c = cosf(bend), s = sinf(bend);
    for (unsigned side = 0u; side < 2u; ++side) {
        float *thigh = game[side ? 12u : 6u], *shin = game[side ? 13u : 7u], *foot = game[side ? 9u : 3u];
        const float forward[9] = {1, 0, 0, 0, c, -s, 0, s, c}, back[9] = {1, 0, 0, 0, c, s, 0, -s, c};
        for (unsigned r = 0u; r < 3u; ++r) {
            memcpy(thigh + r * 4u, forward + r * 3u, 12u);
            memcpy(shin + r * 4u, back + r * 3u, 12u);
        }
        thigh[13] = 0.9f;
        shin[13] = 0.9f - 0.4f * c;
        shin[14] = 0.4f * s;
        foot[13] = 0.9f - 0.8f * c;
    }
    RecompCostumeFighterPose pose;
    memset(&pose, 0, sizeof pose);
    const float zero[2] = {0.0f, 0.0f};
    recomp_costume_pose_fighter(&pose, &asset, game, 1u, true, false, zero, zero, NULL);
    CHECK(approx_eq(pose.bank[3][13], game[3][13]) && approx_eq(skinned[2][1], game[3][13]));
    skinned[3][0] = 99.0f;
    pose.heels = true;
    recomp_costume_pose_fighter(&pose, &asset, game, 2u, true, false, zero, zero, NULL);
    CHECK(skinned[3][0] == 99.0f); /* the shoes bring the feet */
    CHECK(approx_eq(pose.bank[3][13], game[3][13] + 0.042f) && approx_eq(pose.bank[9][13], game[9][13] + 0.042f));
    CHECK(approx_eq(pose.bank[6][13], 0.9f) && approx_eq(skinned[0][1], 0.1f)); /* hips stay */
    for (unsigned k = 0u; k < 3u; ++k) { /* thigh, shin and foot still meet */
        CHECK(approx_eq(skinned[1][k], pose.bank[7][12 + k]));
        CHECK(approx_eq(skinned[2][k], pose.bank[3][12 + k]));
    }
    CHECK(approx_eq(skinned[1][2] / (0.9f - skinned[1][1]), tanf(bend))); /* as bent as before */
    CHECK(approx_eq(pose.bank[3][5], 1.0f));
    float across = 0.0f; /* the thigh's normal is still square to its surface */
    for (unsigned k = 0u; k < 3u; ++k)
        across += skinned[1][3 + k] * (0.8f * pose.bank[6][4 + k] - 0.6f * pose.bank[6][8 + k]);
    CHECK(approx_eq(across, 0.0f));
    recomp_costume_pose_free(&pose);
    return 0;
}

/* A skirt put on over a raised thigh lies on top of it, not under it, and stops at the body's lowest point. */
static int test_skirt_starts_over_raised_leg(void)
{
    enum { COLS = 12, ROWS = 4 };
    float verts[COLS * ROWS][8] = {{0}}, skinned[COLS * ROWS * 8] = {0};
    const float foot_vert[1][8] = {{0.0f, -0.12f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f}};
    float skinned_foot[8] = {0};
    uint16_t idx[3] = {0u, 1u, 2u}, idx1[3] = {0u, 0u, 0u};
    RecompCostumePart parts[2];
    memset(parts, 0, sizeof parts);
    for (unsigned i = 0; i < 2u; ++i) {
        parts[i].stride = 32u; parts[i].fvf = 0x112u; parts[i].primitive = 4u;
        parts[i].index_count = 3u; parts[i].world_count = 1u; parts[i].bones[0] = 2u;
        set_identity(parts[i].offsets[0]);
    }
    parts[0].vertex_count = COLS * ROWS; parts[0].flags = 16u;
    parts[0].vertices = (uint8_t *)verts; parts[0].indices = idx; parts[0].skinned = skinned;
    parts[1].vertex_count = 1u; parts[1].has_material = true; /* skin */
    for (unsigned c = 0; c < 8u; ++c) parts[1].material[c] = 1.0f;
    parts[1].vertices = (uint8_t *)foot_vert; parts[1].indices = idx1; parts[1].skinned = skinned_foot;

    RecompSuitSkirtVertex ref[COLS * ROWS];
    memset(ref, 0, sizeof ref);
    RecompCostumeAssetSkirt skirt;
    memset(&skirt, 0, sizeof skirt);
    skirt.ref = ref;
    skirt.ref_count = COLS * ROWS;
    RecompSuitSkirtShape *k = &skirt.shape;
    k->bone = 2u; k->cols = COLS; k->rows = ROWS;
    k->gravity = 0.01f; k->inertia = 0.4f; k->damping = 0.6f; k->decay = 0.5f; k->bend = 0.1f; k->max_step = 0.05f;
    for (unsigned r = 0; r < ROWS; ++r) k->spacing[r] = 0.08f;
    for (unsigned c = 0; c < COLS; ++c) {
        const float a = 6.2831853f * (float)c / (float)COLS;
        k->root[c][0] = 0.13f * sinf(a); k->root[c][1] = 0.05f; k->root[c][2] = 0.13f * cosf(a);
        k->rest[c][1] = -1.0f;
        k->length[c] = 0.05f;
        for (unsigned r = 0; r < ROWS; ++r) {
            ref[c * ROWS + r] = (RecompSuitSkirtVertex){.point = c * ROWS + r, .part = 0u, .vertex = c * ROWS + r};
            memcpy(verts[c * ROWS + r], k->root[c], 12u);
            verts[c * ROWS + r][1] -= 0.05f * (float)(r + 1u);
        }
    }
    k->collider_count = 1u;
    k->collider[0] = (RecompSuitSkirtCollider){6u, 8u, {0.0f, 0.0f, 0.07f, 0.07f, -0.4f, 0.0f}};

    RecompCostumeAsset asset;
    memset(&asset, 0, sizeof asset);
    asset.parts = parts; asset.part_count = 2u;
    asset.skirts = &skirt; asset.skirt_count = 1u;
    asset.serial = 1u;

    float game[RECOMP_COSTUME_DOAX_BONES][16];
    for (unsigned b = 0; b < RECOMP_COSTUME_DOAX_BONES; ++b) set_identity(game[b]);
    static const float raised[16] = {1, 0, 0, 0, 0, 0, -1, 0, 0, 1, 0, 0, 0, 0, 0, 1}; /* straight ahead */
    memcpy(game[6], raised, sizeof raised);
    const float relaxed[2] = {0.0f, 0.0f};
    RecompCostumeFighterPose pose;
    memset(&pose, 0, sizeof pose);
    recomp_costume_pose_fighter(&pose, &asset, (const float (*)[16])game, 1u, false, false, relaxed, relaxed, NULL);
    const float *front = skinned + (ROWS - 2u) * 8u, *back = skinned + (COLS / 2u * ROWS + ROWS - 1u) * 8u;
    CHECK(front[1] > 0.04f && front[2] > 0.13f);
    CHECK(back[1] < -0.09f && back[1] > -0.125f);
    recomp_costume_pose_free(&pose);
    free(asset.draped);
    free(asset.body);
    return 0;
}

/* What her body pushes through a skirt without colliders is covered again; a seam stays closed. */
static int test_skirt_stays_outside_the_body(void)
{
    enum { COLS = 4, LINED = COLS + 1 }; /* the last vertex is the front's outer layer, 5 mm over its lining */
    float verts[LINED][8] = {{0}}, skinned[LINED * 8] = {0}, skinned_hips[COLS * 8], skinned_seam[8];
    /* At rest the hips are 5 mm inside the skirt, but one of its vertices is sewn to the top. */
    const float hips[COLS][8] = {{0.0f, 0.0f, 0.125f, 0.0f, 0.0f, 1.0f}, {0.125f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f},
        {0.0f, 0.0f, -0.125f, 0.0f, 0.0f, -1.0f}, {-0.125f, 0.0f, 0.0f, -1.0f, 0.0f, 0.0f}};
    const float seam[8] = {-0.13f, 0.0f, 0.0f, -1.0f, 0.0f, 0.0f};
    uint16_t idx[3] = {0u, 1u, 2u};
    RecompCostumePart parts[3];
    memset(parts, 0, sizeof parts);
    for (unsigned i = 0; i < 3u; ++i) {
        parts[i].stride = 32u; parts[i].fvf = 0x112u; parts[i].primitive = 4u; parts[i].flags = 16u;
        parts[i].index_count = 3u; parts[i].indices = idx; parts[i].vertex_count = COLS;
        parts[i].world_count = 1u; parts[i].bones[0] = i == 1u ? 6u : 2u;
        set_identity(parts[i].offsets[0]);
    }
    parts[0].vertices = (uint8_t *)verts; parts[0].skinned = skinned; parts[0].vertex_count = LINED;
    parts[1].vertices = (uint8_t *)hips; parts[1].skinned = skinned_hips;
    parts[2].vertices = (uint8_t *)seam; parts[2].skinned = skinned_seam; parts[2].vertex_count = 1u;
    uint16_t point[3] = {0u, 0u, 0u};
    parts[2].indices = point;

    RecompSuitSkirtVertex ref[LINED];
    memset(ref, 0, sizeof ref);
    RecompCostumeAssetSkirt skirt;
    memset(&skirt, 0, sizeof skirt);
    skirt.ref = ref; skirt.ref_count = LINED;
    RecompSuitSkirtShape *k = &skirt.shape;
    k->bone = 2u; k->cols = COLS; k->rows = 1u;
    k->gravity = 0.01f; k->damping = 0.6f; k->max_step = 0.05f; k->spacing[0] = 1.0f;
    for (unsigned c = 0; c < COLS; ++c) {
        k->root[c][0] = 0.13f * hips[c][3]; k->root[c][1] = 0.05f; k->root[c][2] = 0.13f * hips[c][5];
        k->rest[c][1] = -1.0f; k->length[c] = 0.05f;
        ref[c].point = ref[c].vertex = c;
        memcpy(verts[c], k->root[c], 12u);
        verts[c][1] = 0.0f;
    }
    ref[COLS] = (RecompSuitSkirtVertex){.point = 0u, .vertex = COLS, .offset = {0.0f, 0.0f, 0.005f}};
    verts[COLS][2] = 0.135f;
    RecompCostumeAsset asset;
    memset(&asset, 0, sizeof asset);
    asset.parts = parts; asset.part_count = 3u;
    asset.skirts = &skirt; asset.skirt_count = 1u;
    asset.serial = 1u;

    float game[RECOMP_COSTUME_DOAX_BONES][16];
    for (unsigned b = 0; b < RECOMP_COSTUME_DOAX_BONES; ++b) set_identity(game[b]);
    game[6][14] = 0.03f; /* the hips come 2.5 cm out of its front */
    const float relaxed[2] = {0.0f, 0.0f};
    RecompCostumeFighterPose pose;
    memset(&pose, 0, sizeof pose);
    recomp_costume_pose_fighter(&pose, &asset, (const float (*)[16])game, 1u, false, false, relaxed, relaxed, NULL);
    CHECK(fabsf(skinned[2] - 0.160f) < 1e-3f); /* as far outside them as it was modelled */
    CHECK(fabsf(skinned[COLS * 8u + 2u] - 0.165f) < 1e-3f);
    CHECK(!parts[0].one_sided);
    CHECK(fabsf(skinned[2u * 8u + 2u] + 0.13f) < 1e-3f);
    CHECK(fabsf(skinned[3u * 8u] + 0.13f) < 1e-4f && fabsf(skinned[3u * 8u + 2u]) < 1e-4f);
    recomp_costume_pose_free(&pose);
    free(asset.draped);
    free(asset.body);
    return 0;
}

/* Two layers of a skirt that lie on each other face opposite ways and hide each other's backs. */
static int test_lined_skirt_is_one_sided(void)
{
    const float outside[3][8] = {{0.0f, 0.0f, 0.1f, 0.0f, 0.0f, 1.0f}, {0.1f, 0.0f, 0.1f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.1f, 0.1f, 0.0f, 0.0f, 1.0f}};
    const float lining[3][8] = {{0.0f, 0.0f, 0.1f, 0.0f, 0.0f, -1.0f}, {0.1f, 0.0f, 0.1f, 0.0f, 0.0f, -1.0f}, {0.0f, 0.1f, 0.1f, 0.0f, 0.0f, -1.0f}};
    float skinned[3][24];
    uint16_t idx[3] = {0u, 1u, 2u}, back[3] = {0u, 2u, 1u};
    RecompCostumePart parts[3];
    memset(parts, 0, sizeof parts);
    for (unsigned i = 0; i < 3u; ++i) {
        parts[i].stride = 32u; parts[i].fvf = 0x112u; parts[i].primitive = 5u; parts[i].flags = 16u;
        parts[i].index_count = 3u; parts[i].indices = i == 1u ? back : idx; parts[i].vertex_count = 3u;
        parts[i].world_count = 1u; parts[i].bones[0] = 2u;
        parts[i].vertices = (uint8_t *)(i == 1u ? lining : outside);
        parts[i].skinned = skinned[i];
        set_identity(parts[i].offsets[0]);
    }
    /* The third layer hangs from a point of its own, with nothing behind it. */
    RecompSuitSkirtVertex ref[9];
    memset(ref, 0, sizeof ref);
    for (uint32_t i = 0; i < 9u; ++i) {
        ref[i].point = i < 6u ? i % 3u : i - 3u;
        ref[i].part = i / 3u;
        ref[i].vertex = i % 3u;
    }
    RecompCostumeAssetSkirt skirt;
    memset(&skirt, 0, sizeof skirt);
    skirt.ref = ref; skirt.ref_count = 9u;
    skirt.shape.bone = 2u; skirt.shape.cols = 6u; skirt.shape.rows = 1u;
    RecompCostumeAsset asset;
    memset(&asset, 0, sizeof asset);
    asset.parts = parts; asset.part_count = 3u;
    asset.skirts = &skirt; asset.skirt_count = 1u;
    asset.serial = 1u;
    float game[RECOMP_COSTUME_DOAX_BONES][16];
    for (unsigned b = 0; b < RECOMP_COSTUME_DOAX_BONES; ++b) set_identity(game[b]);
    const float relaxed[2] = {0.0f, 0.0f};
    RecompCostumeFighterPose pose;
    memset(&pose, 0, sizeof pose);
    recomp_costume_pose_fighter(&pose, &asset, (const float (*)[16])game, 1u, false, false, relaxed, relaxed, NULL);
    CHECK(parts[0].one_sided && parts[1].one_sided && !parts[2].one_sided);
    recomp_costume_pose_free(&pose);
    free(asset.draped);
    free(asset.body);
    return 0;
}

static int test_doax2_breast_morphs_bounce_independently_and_match_cloth(void)
{
    /* Skin part (3 chest verts: right -X, sternum 0, left +X), an unmorphed chest cloth trim
       part within 1 cm of skin (must inherit skin morphs), a tied chest cord with both ends
       on bone 0 over the breasts, a back chain, and a bone-0 MULTI_CLOTH pin on the breast. */
    float skin_v[3 * 8] = {
        -0.06f, 0.08f, 0.14f,  0, 0, 1,  0, 0,
         0.00f, 0.09f, 0.11f,  0, 0, 1,  0, 0,
         0.06f, 0.08f, 0.14f,  0, 0, 1,  0, 0,
    };
    float cloth_v[3 * 8] = {
        -0.06f, 0.08f, 0.143f, 0, 0, 1,  0, 0,
         0.00f, 0.09f, 0.113f, 0, 0, 1,  0, 0,
         0.06f, 0.08f, 0.143f, 0, 0, 1,  0, 0,
    };
    float chain_v[3 * 8] = {
        -0.06f, 0.08f, 0.145f, 0, 0, 1,  0, 0,
         0.06f, 0.08f, 0.145f, 0, 0, 1,  0, 0,
         0.00f, 0.08f, -0.09f, 0, 0, -1, 0, 0,
    };
    float skin_out[3 * 8] = {0}, cloth_out[3 * 8] = {0}, chain_out[3 * 8] = {0};
    uint16_t idx3[3] = {0, 1, 2};
    RecompCostumeBreastMorph *skin_m = calloc(3u, sizeof *skin_m);
    CHECK(skin_m != NULL);
    for (uint32_t v = 0; v < 3u; ++v) {
        skin_m[v].vertex = v;
        skin_m[v].delta[0][0] =  0.03f; /* +X */
        skin_m[v].delta[1][0] = -0.03f; /* -X */
        skin_m[v].delta[2][1] =  0.05f; /* +Y */
        skin_m[v].delta[3][1] = -0.04f; /* -Y */
        skin_m[v].delta[4][2] =  0.02f; /* +Z */
        skin_m[v].delta[5][2] = -0.02f; /* -Z */
    }

    RecompCostumePart parts[3];
    memset(parts, 0, sizeof parts);
    parts[0].stride = 32u; parts[0].fvf = 0x112u; parts[0].vertex_count = 3u; parts[0].index_count = 3u;
    parts[0].flags = 2u | 32u; parts[0].world_count = 1u; parts[0].bones[0] = 0u;
    parts[0].vertices = (uint8_t *)skin_v; parts[0].indices = idx3; parts[0].skinned = skin_out;
    parts[0].breast_morph = skin_m; parts[0].breast_morph_count = 3u;
    set_identity(parts[0].offsets[0]);

    /* Cloth trim starts with zero morph entries and must inherit from nearby skin. */
    parts[1].stride = 32u; parts[1].fvf = 0x112u; parts[1].vertex_count = 3u; parts[1].index_count = 3u;
    parts[1].flags = 2u | 16u; parts[1].world_count = 1u; parts[1].bones[0] = 0u;
    parts[1].vertices = (uint8_t *)cloth_v; parts[1].indices = idx3; parts[1].skinned = cloth_out;
    set_identity(parts[1].offsets[0]);

    parts[2].stride = 32u; parts[2].fvf = 0x112u; parts[2].vertex_count = 3u; parts[2].index_count = 0u;
    parts[2].flags = 2u | 16u; parts[2].world_count = 1u; parts[2].bones[0] = 0u;
    parts[2].vertices = (uint8_t *)chain_v; parts[2].skinned = chain_out;
    set_identity(parts[2].offsets[0]);

    RecompSuitChainVertex cref[3];
    memset(cref, 0, sizeof cref);
    cref[0].node = 0u; cref[0].part = 2u; cref[0].vertex = 0u;
    cref[1].node = 1u; cref[1].part = 2u; cref[1].vertex = 1u;
    cref[2].node = 0u; cref[2].part = 2u; cref[2].vertex = 2u;
    RecompCostumeAssetChain chains[2];
    memset(chains, 0, sizeof chains);
    /* Chain 0 is a tied cord spanning right breast (-X) to left breast (+X); chain 1 sits on the back. */
    chains[0].shape.bone = 0u; chains[0].shape.nodes = 2u; chains[0].shape.length = 0.06f;
    chains[0].shape.root[0] = -0.06f; chains[0].shape.root[1] = 0.08f; chains[0].shape.root[2] = 0.145f;
    chains[0].tied = true;
    chains[0].rope.bone = 0u;
    chains[0].rope.end[0] = 0.06f; chains[0].rope.end[1] = 0.08f; chains[0].rope.end[2] = 0.145f;
    chains[0].ref = &cref[0]; chains[0].ref_count = 2u;
    chains[1].shape.bone = 0u; chains[1].shape.nodes = 1u; chains[1].shape.length = 0.05f;
    chains[1].shape.root[0] = 0.0f; chains[1].shape.root[1] = 0.08f; chains[1].shape.root[2] = -0.09f;
    chains[1].ref = &cref[2]; chains[1].ref_count = 1u;

    /* Minimal MULTI_CLOTH layer with one bone-0 pin on the left breast. */
    McNode mc_nodes[2] = {{{0.06f, 0.08f, 0.145f}, 0u}, {{0.06f, 0.04f, 0.145f}, 1u}};
    McPin mc_pins[1] = {{0u, 0u, {0.06f, 0.08f, 0.145f}}};
    McEdge mc_edges[1] = {{0u, 1u, 0u, 0.04f}};
    uint16_t mc_free[1] = {1u};
    float mc_pos[6] = {0}, mc_prev[6] = {0}, mc_norm[6] = {0}, mc_stiff[8] = {0};
    McLayer mc_layer;
    memset(&mc_layer, 0, sizeof mc_layer);
    mc_layer.node_count = 2u; mc_layer.pin_count = 1u; mc_layer.edge_count = 1u; mc_layer.free_node_count = 1u;
    mc_layer.gravity = -0.002f; mc_layer.damping = 0.9f; mc_layer.stiff_struct = 1.0f;
    mc_layer.nodes = mc_nodes; mc_layer.pins = mc_pins; mc_layer.edges = mc_edges; mc_layer.free_nodes = mc_free;
    mc_layer.pos = mc_pos; mc_layer.prev = mc_prev; mc_layer.norm = mc_norm; mc_layer.root_stiff = mc_stiff;
    McSlot mc_slot;
    memset(&mc_slot, 0, sizeof mc_slot);
    mc_slot.layer_count = 1u; mc_slot.layers[0] = mc_layer; mc_slot.fitted = true;

    RecompCostumeAsset asset;
    memset(&asset, 0, sizeof asset);
    asset.parts = parts; asset.part_count = 3u;
    asset.chains = chains; asset.chain_count = 2u;
    asset.cloth = &mc_slot;
    asset.serial = 1u;

    float game[RECOMP_COSTUME_DOAX_BONES][16];
    for (unsigned b = 0; b < RECOMP_COSTUME_DOAX_BONES; ++b) set_identity(game[b]);
    const float relaxed[2] = {0.0f, 0.0f};
    RecompCostumeFighterPose pose;
    memset(&pose, 0, sizeof pose);

    /* Frame 1 at rest: exact rest pose, unmorphed cloth matched, both rope ends & cloth pin bound. */
    recomp_costume_pose_fighter(&pose, &asset, (const float (*)[16])game, 1u, false, false, relaxed, relaxed, NULL);
    CHECK(fabsf(skin_out[1] - 0.08f) < 1e-5f && fabsf(cloth_out[1] - 0.08f) < 1e-5f);
    CHECK(parts[1].breast_morph_count == 3u);
    CHECK(chains[0].chest_morph && chains[0].rope_chest_morph && !chains[1].chest_morph);
    CHECK(asset.cloth_pin_morph_count == 1u);

    /* Upward takeoff acceleration: breasts drop (-Y), unmorphed cloth, tied cord end and cloth pin all follow. */
    recomp_costume_pose_fighter(&pose, &asset, (const float (*)[16])game, 2u, false, false, relaxed, relaxed, NULL);
    game[0][13] = 0.01f;
    recomp_costume_pose_fighter(&pose, &asset, (const float (*)[16])game, 3u, false, false, relaxed, relaxed, NULL);
    game[0][13] = 0.03f;
    recomp_costume_pose_fighter(&pose, &asset, (const float (*)[16])game, 4u, false, false, relaxed, relaxed, NULL);
    game[0][13] = 0.06f;
    recomp_costume_pose_fighter(&pose, &asset, (const float (*)[16])game, 5u, false, false, relaxed, relaxed, NULL);
    const float drop_r = skin_out[1] - (0.08f + 0.06f);
    const float drop_l = skin_out[17] - (0.08f + 0.06f);
    const float cloth_drop = cloth_out[1] - (0.08f + 0.06f);
    const float pin_drop = pose.cloth->layers[0].pins[0].local[1] - 0.08f;
    const float *cb = pose.chain[0].bone, *sr = chains[0].shape.root;
    const float cord_root_y = sr[0] * cb[1] + sr[1] * cb[5] + sr[2] * cb[9] + cb[13];
    const float cord_root_drop = cord_root_y - (0.08f + 0.06f);
    const float cord_end_drop = chain_out[9] - (0.08f + 0.06f);
    CHECK(drop_r < -0.005f && fabsf(drop_r - drop_l) < 1e-5f);
    CHECK(fabsf(cloth_drop - drop_r) < 1e-3f);
    CHECK(fabsf(pin_drop - drop_l) < 1e-3f);
    CHECK(fabsf(cord_root_drop - drop_r) < 1e-3f && fabsf(cord_end_drop - drop_l) < 1e-3f);

    /* Reset, then yaw chest around Y: left (+X) and right (-X) move in opposite Z directions. */
    recomp_costume_pose_reset(&pose);
    game[0][13] = 0.0f;
    recomp_costume_pose_fighter(&pose, &asset, (const float (*)[16])game, 10u, false, false, relaxed, relaxed, NULL);
    recomp_costume_pose_fighter(&pose, &asset, (const float (*)[16])game, 11u, false, false, relaxed, relaxed, NULL);
    const float ang = 0.35f;
    game[0][0] = cosf(ang);  game[0][2] = -sinf(ang);
    game[0][8] = sinf(ang);  game[0][10] = cosf(ang);
    recomp_costume_pose_fighter(&pose, &asset, (const float (*)[16])game, 12u, false, false, relaxed, relaxed, NULL);
    float dz[3];
    for (uint32_t v = 0; v < 3u; ++v) {
        const float *o = skin_out + v * 8u;
        const float lz = o[0] * game[0][8] + o[1] * game[0][9] + o[2] * game[0][10];
        dz[v] = lz - skin_v[v * 8u + 2u];
    }
    CHECK(dz[0] * dz[2] < -1e-6f); /* opposite Z signs on left vs right breast */
    CHECK(fabsf(dz[1]) < 0.25f * fabsf(dz[0])); /* sternum smoothly centered */

    /* Cut onto a lying-back pose starts at static gravity equilibrium without wobble. */
    for (unsigned b = 0; b < RECOMP_COSTUME_DOAX_BONES; ++b) set_identity(game[b]);
    /* Rotate +90 deg around X so chest +Z points straight up (+Y) and chest +Y points back (-Z). */
    game[0][5] = 0.0f;  game[0][6] = -1.0f;
    game[0][9] = 1.0f;  game[0][10] = 0.0f;
    recomp_costume_pose_fighter(&pose, &asset, (const float (*)[16])game, 20u, false, false, relaxed, relaxed, NULL);
    const float z_cut = pose.breast_state[0][2];
    recomp_costume_pose_fighter(&pose, &asset, (const float (*)[16])game, 21u, false, false, relaxed, relaxed, NULL);
    CHECK(z_cut < -0.005f && fabsf(pose.breast_state[0][2] - z_cut) < 1e-4f);

    recomp_costume_pose_free(&pose);
    free(parts[0].breast_morph);
    free(parts[1].breast_morph);
    free(parts[2].breast_morph);
    free(asset.cloth_pin_morph);
    free(asset.draped);
    free(asset.body);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "floor") == 0) return test_skirt_starts_over_raised_leg();
    if (test_hand_shift_primary_and_mirror() != 0) return 1;
    if (test_part_classification() != 0) return 1;
    if (test_clavicle_alignment_ignores_captured_tilt() != 0) return 1;
    if (test_chest_fabric_swings_with_the_skin_under_it() != 0) return 1;
    if (test_live_hand_morph_transfer() != 0) return 1;
    if (test_accessory_follows_its_bone() != 0) return 1;
    if (test_heels_shorten_the_legs_and_hide_the_bare_feet() != 0) return 1;
    if (test_skirt_starts_over_raised_leg() != 0) return 1;
    if (test_skirt_stays_outside_the_body() != 0) return 1;
    if (test_lined_skirt_is_one_sided() != 0) return 1;
    if (test_doax2_breast_morphs_bounce_independently_and_match_cloth() != 0) return 1;
    return 0;
}
