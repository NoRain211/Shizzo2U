/* SPDX-License-Identifier: GPL-3.0-or-later */
/* DOA2U guest records shared by the fight, HUD, Live and decompiled modules.

   Every address, stride and field here is already read or written by the file
   named beside it; unknown bytes stay in reserved_XX (XX is their offset).
   Add a field only once a module uses it and it is confirmed in Ghidra.
   Guest records are little-endian and may sit at any 4-byte address, so use
   GUEST_FIELD_AT with the recomp_memory accessors instead of host pointers. */
#ifndef DOA2U_RECOMP_GAME_GUEST_STRUCTS_H
#define DOA2U_RECOMP_GAME_GUEST_STRUCTS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
#define GUEST_ASSERT(condition, text) static_assert(condition, text)
#else
#define GUEST_ASSERT(condition, text) _Static_assert(condition, text)
#endif
#define GUEST_OFFSET(type, field, offset) \
    GUEST_ASSERT(offsetof(type, field) == (offset), #type "." #field)

/* The guest address of a field in element index of the array at base. */
#define GUEST_FIELD_AT(base, index, type, field) \
    ((uint32_t)(base) + (uint32_t)(index) * (uint32_t)sizeof(type) + (uint32_t)offsetof(type, field))

enum {
    GUEST_GAME_MODE_STATE = 0x008a56d0u,  /* u8, 5 in a match (frame_data.c, game_rollback_config.c) */
    GUEST_GAME_MODE_FRONTEND = 4u,
    GUEST_BATTLE_STATE = 0x008a3968u,     /* u32 round state machine, 0xcf900 (ko_replay.c) */
    GUEST_BATTLE_GAME_MODE = 0x0087cfa0u, /* u8, recomp_game_presence's modes (game_state.c) */
    GUEST_PAUSE_MENU_OPEN = 0x0087ae02u,  /* u8 (combo_hud.c, frame_data.c) */
    GUEST_ROUND_TIMER = 0x0087ae08u,      /* u8 seconds (game_rollback_config.c) */
    GUEST_TASKS_SUSPENDED = 0x008783c9u,  /* u8 (frame_data.c, game_decomp_abi.h) */
    GUEST_MATCH_WINNER_SIDE = 0x0087d23au, /* u8, 2 while undecided (live_fight.c) */
    GUEST_GAME_TAG_MATCH = 0x0087d49du,   /* u8 (game_state.c, live_fight.c) */
};

/* g_match_side_setup: one record per side. */
enum { GUEST_MATCH_SIDES = 0x0087ae30u, GUEST_MATCH_SIDE_COUNT = 2u };
typedef struct GuestMatchSide {
    uint8_t human;           /* 1 while human-controlled (live_fight.c) */
    uint8_t character;       /* recomp_game_character_name's ids (game_state.c) */
    uint8_t costume;         /* (live_fight.c) */
    uint8_t reserved_03[0x21 - 0x03];
    uint8_t bank_slot;       /* character data slot (live_fight.c, frame_data.c, hold_feedback.c) */
    uint8_t model_slot;      /* (game_rollback_config.c) */
    uint8_t reserved_23;
    int16_t life;            /* (game_state.c, combo_hud.c, hit_voice.c) */
    uint16_t pending_damage; /* (combo_hud.c, hit_voice.c) */
    uint8_t reserved_28[0x32 - 0x28];
    uint16_t move_id;        /* (frame_data.c, hold_feedback.c) */
    uint8_t reserved_34[0x36 - 0x34];
    uint8_t paired_partner;  /* 1 in a paired move (frame_data.c, hold_feedback.c) */
    uint8_t motion_class;    /* (frame_data.c, combo_hud.c, hold_feedback.c) */
    uint8_t crouching;       /* (frame_data.c) */
    uint8_t reserved_39;
    uint8_t airborne;        /* (frame_data.c) */
    uint8_t reserved_3b[0x40 - 0x3b];
    uint8_t new_motion;      /* (frame_data.c) */
    uint8_t reserved_41;
    uint8_t hit_overlap;     /* (frame_data.c) */
    uint8_t reserved_43[0x4c - 0x43];
    uint8_t actionable;      /* (frame_data.c) */
    uint8_t attack_active;   /* (hold_feedback.c) */
    uint8_t reserved_4e[0x94 - 0x4e];
} GuestMatchSide;
GUEST_OFFSET(GuestMatchSide, character, 0x01u);
GUEST_OFFSET(GuestMatchSide, costume, 0x02u);
GUEST_OFFSET(GuestMatchSide, bank_slot, 0x21u);
GUEST_OFFSET(GuestMatchSide, model_slot, 0x22u);
GUEST_OFFSET(GuestMatchSide, life, 0x24u);
GUEST_OFFSET(GuestMatchSide, pending_damage, 0x26u);
GUEST_OFFSET(GuestMatchSide, move_id, 0x32u);
GUEST_OFFSET(GuestMatchSide, paired_partner, 0x36u);
GUEST_OFFSET(GuestMatchSide, motion_class, 0x37u);
GUEST_OFFSET(GuestMatchSide, crouching, 0x38u);
GUEST_OFFSET(GuestMatchSide, airborne, 0x3au);
GUEST_OFFSET(GuestMatchSide, new_motion, 0x40u);
GUEST_OFFSET(GuestMatchSide, hit_overlap, 0x42u);
GUEST_OFFSET(GuestMatchSide, actionable, 0x4cu);
GUEST_OFFSET(GuestMatchSide, attack_active, 0x4du);
GUEST_ASSERT(sizeof(GuestMatchSide) == 0x94u, "GuestMatchSide stride");

/* g_pad_state's port and session slots, and g_player_pads' four copies. */
enum { GUEST_PAD_STATE = 0x00a94a70u, GUEST_PLAYER_PADS = 0x0087d260u };
typedef struct GuestPad {
    uint32_t held;        /* (fight_menu.c) */
    uint32_t reserved_04;
    uint32_t pressed;     /* new this frame (fight_menu.c, live_tv_ui.c, stage_select.c) */
    uint32_t reserved_0c;
    uint32_t repeat;      /* pressed, or a held direction repeating (fight_menu.c) */
    uint8_t reserved_14[0x30 - 0x14];
} GuestPad;
GUEST_OFFSET(GuestPad, pressed, 0x08u);
GUEST_OFFSET(GuestPad, repeat, 0x10u);
GUEST_ASSERT(sizeof(GuestPad) == 0x30u, "GuestPad stride");

/* The fight HUD's combo counter, per attacking side (combo_hud.c). */
enum { GUEST_COMBO_COUNTERS = 0x008a212cu };
typedef struct GuestComboCounter {
    uint32_t hits;
    uint8_t reserved_04[0x0c - 0x04];
    int32_t timer;        /* frames left, 64 when a hit lands */
} GuestComboCounter;
GUEST_OFFSET(GuestComboCounter, timer, 0x0cu);
GUEST_ASSERT(sizeof(GuestComboCounter) == 0x10u, "GuestComboCounter stride");

/* Sparring's last-hit damage readout, per side (frame_data.c). */
enum { GUEST_FIGHTER_INFO = 0x008a61ccu };
typedef struct GuestFighterInfo {
    uint16_t damage;
    uint16_t reserved_02;
    float damage_scale;
    uint8_t reserved_08[0x14 - 0x08];
} GuestFighterInfo;
GUEST_OFFSET(GuestFighterInfo, damage_scale, 0x04u);
GUEST_ASSERT(sizeof(GuestFighterInfo) == 0x14u, "GuestFighterInfo stride");

/* g_session_player_records: eight, reached through the pointer table at
   0xf192a8 (game_state.c). The XUID is two words because records are only
   4-byte aligned. */
typedef struct GuestSessionPlayer {
    uint32_t xuid[2];
    uint8_t reserved_08[0x18 - 0x08];
    uint32_t ina;         /* sin_addr of the sockaddr at +0x14, network order */
    uint8_t reserved_1c[0x2c - 0x1c];
    uint8_t local;        /* marks the local player */
    uint8_t reserved_2d[0x30 - 0x2d];
} GuestSessionPlayer;
GUEST_OFFSET(GuestSessionPlayer, ina, 0x18u);
GUEST_OFFSET(GuestSessionPlayer, local, 0x2cu);
GUEST_ASSERT(sizeof(GuestSessionPlayer) == 0x30u, "GuestSessionPlayer stride");

/* A Live page stack (0xf25208 and 0xf25bc0, game_state.c). Its full size is
   unknown, so never index an array of these. */
typedef struct GuestLivePageStack {
    int32_t pages[0x20];
    uint8_t reserved_80[0x96 - 0x80];
    int8_t top;           /* index of the page on top, negative for none */
    uint8_t reserved_97[0x9c - 0x97];
    uint8_t shown;
} GuestLivePageStack;
GUEST_OFFSET(GuestLivePageStack, top, 0x96u);
GUEST_OFFSET(GuestLivePageStack, shown, 0x9cu);

#endif
