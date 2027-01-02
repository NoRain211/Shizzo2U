/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Pure DOAXBV skeleton retargeting, CPU skinning, neck carriage, wrist shift,
   and breast/skirt/chain/cloth simulation. No DOA2U guest RAM, D3D8, or UI deps. */
#ifndef DOA2U_RECOMP_COSTUME_POSE_H
#define DOA2U_RECOMP_COSTUME_POSE_H

#include "costume_asset.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { RECOMP_COSTUME_HAND_K = 4 };

/* Live DOA2U hand morph cloud in hand-bone local space (index 0 = bone 5,
   index 1 = bone 11). When count > 0, costume_pose transfers per-vertex
   displacements (live - rest) onto DOAXBV's bare hand meshes so arbitrary
   finger gestures match DOA2U directly instead of collapsing to 1D fist/flat
   blending. */
typedef struct RecompCostumeHandMorph {
    uint32_t count;      /* morphed vertex count; 0 falls back to fist/flat */
    uint64_t source_key; /* changes whenever the source hand's rest cloud changes */
    const float *rest;   /* count * 3 floats: rest-pose XYZ in hand-bone space */
    const float *delta;  /* count * 3 floats: live - rest XYZ in hand-bone space */
} RecompCostumeHandMorph;

typedef struct RecompCostumeHandBind {
    uint16_t idx[RECOMP_COSTUME_HAND_K];
    float w[RECOMP_COSTUME_HAND_K];
} RecompCostumeHandBind;

typedef struct RecompCostumeHandMap {
    uint32_t asset_serial;
    const RecompCostumeAsset *asset;
    uint32_t asset_part_count;
    uint64_t source_key;
    uint32_t source_count;
    bool built;
    bool usable;
    uint32_t *part_offsets;       /* asset_part_count entries; UINT32_MAX = not this hand */
    RecompCostumeHandBind *binds; /* flat bind table across all parts of this hand */
} RecompCostumeHandMap;

typedef struct RecompCostumeFighterPose {
    float *soft_state;
    float history[2][RECOMP_COSTUME_DOAX_BONES][3];
    uint32_t history_present, history_count;
    float breast_state[2][6];      /* side 0 (-X), side 1 (+X): chest-local pos[3], vel[3] */
    float breast_history[2][2][3]; /* last 2 frames of world-space breast centre per side */
    uint32_t breast_present, breast_history_count;
    RecompSuitSkirt *skirt;
    RecompSuitChain *chain;
    uint32_t skirt_serial;
    const RecompCostumeAsset *skirt_asset;
    uint32_t skirt_count, chain_count;
    struct McSlot *cloth; /* this fighter's own copy of cloth_asset's */
    const RecompCostumeAsset *cloth_asset;
    uint32_t cloth_serial;
    const RecompCostumeAsset *settled; /* the suit whose skirts, chains and cloth have started */
    uint32_t settled_serial;
    float *normal_scratch;
    size_t normal_scratch_cap;
    RecompCostumeHandMap hand_map[2];
    /* Bone-local wrist translation (left=bone 5, right=bone 11) that seats
       DOA2U's live animated hand onto DOAXBV's posed wrist. */
    float hand_shift[2][3];
    float bank[RECOMP_COSTUME_DOAX_BONES][16]; /* DOAXBV's bones as last posed */
    bool heels; /* set by the caller: she wears heels, which bring their own feet */
} RecompCostumeFighterPose;

#ifdef __cplusplus
extern "C" {
#endif

void recomp_costume_mat_mul(const float a[16], const float b[16], float out[16]);

/* Where the asset's bones are at rest, from the pelvis (bone 2), out of its hierarchy
   offsets and relative matrices. */
void recomp_costume_rest_bones(const RecompCostumeAsset *a, float rest[RECOMP_COSTUME_DOAX_BONES][3]);

/* Projects (doax_bone.translation - game_bone.translation) onto game_bone's
   row-vector basis so multiplying shift * world keeps both primary and mirror
   passes aligned with doax_bone. */
void recomp_costume_hand_shift(const float game_bone[16], const float doax_bone[16], float shift[3]);

bool recomp_costume_part_is_head(const RecompCostumePart *part);
bool recomp_costume_part_is_skin(const RecompCostumePart *part);
/* Bare feet and toes, which heels replace with their own. */
bool recomp_costume_part_is_foot(const RecompCostumePart *part);

/* Resets spring/history state when a fighter changes swimsuit or resets. */
void recomp_costume_pose_reset(RecompCostumeFighterPose *pose);

/* Frees all dynamically allocated simulation state in pose. */
void recomp_costume_pose_free(RecompCostumeFighterPose *pose);

/* Poses asset a from DOA2U's 32-bone palette into CPU-skinned part buffers,
   stepping soft/skirt/chain/cloth physics and updating pose->hand_shift. When
   hand_morph is non-NULL, live DOA2U hand morph clouds drive DOAXBV's bare
   hand meshes when they match closely enough, falling back to
   hand_fist/hand_flat when absent, collapsed, or poorly matched. */
void recomp_costume_pose_fighter(RecompCostumeFighterPose *pose, RecompCostumeAsset *a,
    const float game_bones[RECOMP_COSTUME_DOAX_BONES][16], uint32_t present,
    bool keep_head, bool keep_native_hands,
    const float hand_fist[2], const float hand_flat[2],
    const RecompCostumeHandMorph hand_morph[2]);

/* Poses an accessory's rigid parts, and the ankles heels bring, on bank's bones. */
void recomp_costume_pose_accessory(RecompCostumeAsset *a, const float bank[RECOMP_COSTUME_DOAX_BONES][16]);

#ifdef __cplusplus
}
#endif

#endif
