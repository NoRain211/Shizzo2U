/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_CUSTOM_STAGE_VAULT_H
#define DOA2U_RECOMP_CUSTOM_STAGE_VAULT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A low wall with a floor on both sides, as the median of DOA4's Casino Street: a fighter knocked into it goes over it,
   and one who dashes or runs at it vaults it. The state lives in the slot's work buffer in guest RAM, so rollback
   rewinds it. */

enum {
    CUSTOM_RAIL_MAX = 8,
    CUSTOM_VAULT_FIGHTER_MAX = 32,
    CUSTOM_VAULT_WORK_OFFSET = 0x3ec00u,
};

/* One of DOA4's motions, as offsets in collision.bin: 44 channel offsets, and the move script. */
typedef struct CustomVaultMotion {
    uint32_t record, script;
} CustomVaultMotion;

typedef struct CustomVaultFighter {
    uint32_t character;
    CustomVaultMotion motions[2]; /* from beside the wall, and from further off */
} CustomVaultFighter;

typedef struct CustomVault {
    float rails[CUSTOM_RAIL_MAX][4]; /* x0, x1, z0, z1: a wall along z */
    unsigned rail_count;
    CustomVaultFighter fighters[CUSTOM_VAULT_FIGHTER_MAX]; /* the first also stands in for one that is not here */
    unsigned fighter_count;
} CustomVault;

typedef struct CustomVaultState {
    uint32_t magic, stage_id;
    struct {
        uint8_t kind, rail, far, pad; /* CUSTOM_CROSS_* */
        float to;                     /* 1 toward +x, -1 toward -x */
    } sides[2];
} CustomVaultState;

enum { CUSTOM_CROSS_NONE = 0, CUSTOM_CROSS_FLIP, CUSTOM_CROSS_VAULT };

/* Whether every motion and script stays inside collision.bin. */
bool custom_vault_valid(const CustomVault *v, const uint8_t *bin, size_t size);
/* The distance to the rail that a heading leads to, within 60 degrees of straight at it, or -1. */
float custom_vault_reach(const CustomVault *v, const float at[3], uint32_t yaw, unsigned *rail);

/* bin is the stage's collision.bin, just copied into the slot's buffer. */
void custom_stage_vault_reset(const CustomVault *v, uint32_t stage_id, uint32_t slot, const uint8_t *bin);
/* Whether the wall that the side is knocked or thrown at is a rail, and which. */
bool custom_stage_vault_aimed(const CustomVault *v, uint32_t side, unsigned *rail);
/* The side was knocked into a wall: whether it is a rail. If so the fighter is on the way over it. */
bool custom_stage_vault_flips(const CustomVault *v, uint32_t stage_id, uint32_t slot, uint32_t side);
/* Whether the side is on the way over a rail, so no wall stops it. */
bool custom_stage_vault_crossing(const CustomVault *v, uint32_t stage_id, uint32_t slot, uint32_t side);
/* Once a battle update. */
void custom_stage_vault_update(const CustomVault *v, uint32_t stage_id, uint32_t slot);
/* The guest addresses of the script (behind its header) and the motion record of a side that vaults. */
bool custom_stage_vault_motion(const CustomVault *v, uint32_t stage_id, uint32_t slot, uint32_t side, uint32_t *script,
    uint32_t *record);

#endif
