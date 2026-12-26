/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Pure DOAXBV skeleton retargeting, CPU skinning, neck carriage, wrist shift,
   and breast/skirt/chain simulation. No DOA2U guest RAM, D3D8, or UI deps. */
#ifndef DOA2U_RECOMP_COSTUME_POSE_H
#define DOA2U_RECOMP_COSTUME_POSE_H

#include "costume_asset.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct RecompCostumeFighterPose {
    float *soft_state;
    float history[2][RECOMP_COSTUME_DOAX_BONES][3];
    uint32_t history_present, history_count;
    RecompSuitSkirt *skirt;
    RecompSuitChain *chain;
    uint32_t skirt_serial;
    const RecompCostumeAsset *skirt_asset;
    uint32_t skirt_count, chain_count;
    float *normal_scratch;
    size_t normal_scratch_cap;
    /* Bone-local wrist translation (left=bone 5, right=bone 11) that seats
       DOA2U's live animated hand onto DOAXBV's posed wrist. */
    float hand_shift[2][3];
} RecompCostumeFighterPose;

#ifdef __cplusplus
extern "C" {
#endif

void recomp_costume_mat_mul(const float a[16], const float b[16], float out[16]);

/* Projects (doax_bone.translation - game_bone.translation) onto game_bone's
   row-vector basis so multiplying shift * world keeps both primary and mirror
   passes aligned with doax_bone. */
void recomp_costume_hand_shift(const float game_bone[16], const float doax_bone[16], float shift[3]);

bool recomp_costume_part_is_head(const RecompCostumePart *part);
bool recomp_costume_part_is_skin(const RecompCostumePart *part);

/* Resets spring/history state when a fighter changes swimsuit or resets. */
void recomp_costume_pose_reset(RecompCostumeFighterPose *pose);

/* Frees all dynamically allocated simulation state in pose. */
void recomp_costume_pose_free(RecompCostumeFighterPose *pose);

/* Poses asset a from DOA2U's 32-bone palette into CPU-skinned part buffers,
   stepping soft/skirt/chain physics and updating pose->hand_shift. */
void recomp_costume_pose_fighter(RecompCostumeFighterPose *pose, RecompCostumeAsset *a,
    const float game_bones[RECOMP_COSTUME_DOAX_BONES][16], uint32_t present,
    bool keep_head, bool keep_native_hands,
    const float hand_fist[2], const float hand_flat[2]);

#ifdef __cplusplus
}
#endif

#endif
