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
    recomp_costume_pose_fighter(&pose, &asset, game, 1u, false, true, NULL, NULL);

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
    recomp_costume_pose_fighter(&pose, &asset, game, 2u, false, true, NULL, NULL);
    for (unsigned c = 0; c < 3u; ++c) {
        CHECK(approx_eq(skinned_r[c], prev_r[c]));
        CHECK(approx_eq(skinned_l[c], prev_l[c]));
        CHECK(approx_eq(pose.hand_shift[0][c], want_shift[0][c]));
        CHECK(approx_eq(pose.hand_shift[1][c], want_shift[1][c]));
    }
    recomp_costume_pose_free(&pose);
    return 0;
}

int main(void)
{
    if (test_hand_shift_primary_and_mirror() != 0) return 1;
    if (test_part_classification() != 0) return 1;
    if (test_clavicle_alignment_ignores_captured_tilt() != 0) return 1;
    return 0;
}
