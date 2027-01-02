/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef RECOMP_CHRISTIE_TEST_HARNESS_H
#define RECOMP_CHRISTIE_TEST_HARNESS_H

#include "christie.h"
#include "runner_assets.h"
#include "xbox_memory_layout.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum {
    STACK = 0x00f00000u,
    RECORD = 0x00df56b0u,
    GRID = 0x006e0a98u,
    CURSOR_GRID_ROW = 0x00df503cu,
    CURSOR_COUNT = 0x006e1008u,
    CHARACTER_CURSOR = 0x00df4af0u,
    CHARACTER_ICON = 0x006e1fa8u,
    ICON_CHARACTER = 0x006e1f98u,
    TAG_MATCH = 0x0087d49du,
    BATTLE_MODE = 0x0087cfa0u,
    PICKS = 0x00855bf4u,
    PLAYER_SIDE = 0x00879bf1u,
    RANKS = 0x008a5730u,
    RESULT = 0x008a5748u,
    SIDE_IN_USE = 0x008a56d4u,
    SIDE_CHARACTER = 0x0087ae31u,
    STAT_INDEX = 0x006959c0u,
    FILE_LISTS = 0x00693b50u,
    COSTUME_TOTAL = 0x006e0ee8u,
    COSTUME_ROWS = 0x006e0f08u,
    COSTUME_IDS = 0x006e0f28u,
    ROW_SIZES = 0x006e0fa0u,
    COMMON_RUMBLE = 0x00465b30u,
    FACE_TABLE = 0x0068ee08u,
    FACE_TABLE_ALT = 0x0068ee88u,
    LINK_TABLE = 0x00440f60u,
    LINK_KEPT = 0x00df3de8u,
    BANK_FILES = 0x00693d50u,
    BANKS = 0x006a1558u,
    COLLISIONS = 0x006ab908u,
    PREVIEW_CAMERA = 0x006e1e58u,
    PREVIEW_CONFIRM_CAMERA = 0x006e1ed8u,
    PARTITIONS = 0x00f5df80u,
    PLAYERS = 0x00df3778u,
    PLAYER = 0x00a00000u,
    HELENA = 7u,
    POSE_CAMERAS = 0x00637a08u,
    WIN_CAMERAS = 0x0063f5e8u,
    MOVE_CAMERAS = 0x00637908u,
    CAMERA_SCRIPT_COUNT = 0x0062e46cu,
    CAMERA_SCRIPTS = 0x0062e470u,
    SCRIPT_TABLE = 0x00b00000u,
    DISC_SCRIPT = 0x00b01000u,
    SPRITE_GROUPS = 0x00686698u,
    PANEL_TABLE = 0x00b02000u,
    STREAM_TABLES = 0x00b03000u,
    VIDEO_MODE_FLAGS = 0x00e65a98u,
    RUNNER_MEMORY = 0x00300000u,
    BUFFER = 0x00200000u,
    CHRISTIE = 0x14u,
    KASUMI = 5u,
    TIME_ATTACK = 1u,
    SURVIVAL = 2u,
    TAG_BATTLE = 3u,
    TEAM = 4u,
    VERSUS = 5u,
    SPARRING = 6u,
    RECORD_RANDOM_HIDDEN = 0x31u,
    SELECT_PANEL_COUNT = 4u,
    SELECT_PREVIEW_VISIBLE_BASE = 0x006e1fd4u,
    SELECT_PREVIEW_STRIDE = 0x2cu,
    SELECT_PANEL_STATE_BASE = 0x00df5a70u,
    SELECT_PANEL_STATE_STRIDE = 0x20u,
    SELECT_PANEL_PREVIEW_ACTIVE = 0x04u,
    SELECT_PANEL_RANDOM = 0x07u,
    AI_REPLY_MOVES = 0x003c1a84u,
    AI_COMEBACK_MOVES = 0x003c1aa4u,
    CMD_LIST_JP_WIDTHS = 0x00447914u,
    CMD_LIST_PAGES = 0x00447950u,
    CMD_LIST_COUNTS = 0x0044798cu,
    CMD_LIST_TITLES = 0x004479c8u,
    LOCALIZED_TEXT_TABLE = 0x00670bb8u,
    CMD_LIST_CROUCH_TEXT_ID = 0x3d2u,
    SPARRING_EXERCISE_SIDE = 0x00eb867eu,
    SHOUT_BREAK = 0x00697c38u,
    SHOUT_STAGE = 0x00697d88u,
    MATCH_WINNER = 0x0087d23au,
    CONTINUE_DURATION = 0x008a3814u,
    CONTINUE_SUB_TABLE = 0x006903c8u,
    FEMALE_TABLE = 0x006ac5d0u,
    BASS = 9u,
};

extern int32_t last_esp_delta;
extern int pad;
extern unsigned pick_slot, changes, disc_reads, awards, random_count;
extern uint8_t shown_character, stats_index, preview_first, ai_index, bank_index;
extern uint32_t seen_name, seen_partner, seen_launch, seen_combos, seen_action;
extern unsigned shuffle_calls, turns, own_move_tests, timers_calls;
extern uint16_t end_entry_move;
extern unsigned ranked, captured, boards, dbcc0_calls, single_play_calls, match_play_calls;
extern unsigned ta_calls, ta_tag_calls, tag_battle_calls, tag_plays;
extern uint8_t patch_index;
extern uint16_t tag_moves[3], link_seen;
extern uint8_t tag_wall_char;
extern uint16_t tag_wall_move;
extern float tag_wall_x;
extern uint32_t rand_seq, legend_height;
extern uint16_t ledge_try_seen, ledge_phase_seen, ledge_fall_seen;
extern uint32_t stage_drop_has_result, stage_drop_cam_result;
extern unsigned continue_orig_calls, sfx_queue_calls, continue_sub_calls;
extern uint32_t sfx_queue_args[3], continue_sub_args[2], continue_sub_seen[6];
extern unsigned partner_voice_calls, intro_sub_calls, win_sub_calls;
extern uint32_t sub_seen_side;
extern uint8_t sub_seen_char;
extern uint16_t sub_seen_move;
extern unsigned pelvis_rot_calls, limb_rot_calls;
extern int32_t pelvis_rot_arg, limb_rot_arg;
extern uint32_t rot_seen_pose;
extern unsigned cmd_list_calls;
extern uint32_t cmd_list_seen[4];
extern unsigned cmd_list_header_calls;
extern uint32_t cmd_list_header_sit;
extern uint32_t cmd_list_header_texts[6];

uint8_t *b(uint32_t address);
uint32_t *u(uint32_t address);
uint32_t call(uint32_t address, unsigned count, uint32_t a, uint32_t c, uint32_t d);
void expect(const char *name, bool ok);
void write_command_list(const char *folder, uint8_t flags, bool bad_running_off);
void write_edges(const char *folder);
void write_subtitles(const char *folder, bool malformed);
void write_win_cameras(const char *folder, bool malformed);
void write_gameplay(const char *folder);
void write_helena_bin(const char *folder, bool extended, uint32_t script_bytes, uint8_t s6_slot);
void write_tag_patch_file(const char *folder, const char *name, const uint32_t mots[3]);
void write_pair_throws(const char *folder);

void test_combat_and_subtitles(const char *folder);

#endif
