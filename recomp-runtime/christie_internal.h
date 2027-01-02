/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef RECOMP_CHRISTIE_INTERNAL_H
#define RECOMP_CHRISTIE_INTERNAL_H

#include "christie.h"
#include "kernel_abi.h"
#include "runner_assets.h"
#include "xbox_memory_layout.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

enum {
    BUILD_GRID = 0x0011e640u,        /* select_build_grid_tables(mode), cdecl */
    CHOOSE = 0x00123760u,            /* select_state_choose_character(state, record) */
    CURSOR_GRID_ROW = 0x00df503cu,   /* u8 per cursor: its grid row */
    CURSOR_COUNT = 0x006e1008u,      /* u32 */
    CHARACTER_CURSOR = 0x00df4af0u,  /* u8 per character: its cursor */
    RECORD_CHAR = 0x12u,
    RECORD_COSTUME = 0x13u,
    RECORD_CURSOR = 0x14u,
    RECORD_SIDE = 0x18u,
    RECORD_COOLDOWN = 0x20u,
    RECORD_RANDOM_HIDDEN = 0x31u,
    RECORD_STATE = 0x38u,
    SELECT_PANEL_COUNT = 4u,
    SELECT_PREVIEW_VISIBLE_BASE = 0x006e1fd4u, /* 0x6e1fc8 + 0x0c, stride 0x2c */
    SELECT_PREVIEW_STRIDE = 0x2cu,
    SELECT_PANEL_STATE_BASE = 0x00df5a70u,     /* stride 0x20 */
    SELECT_PANEL_STATE_STRIDE = 0x20u,
    SELECT_PANEL_PREVIEW_ACTIVE = 0x04u,       /* 0xdf5a74: cleared by 0x1279c0 */
    SELECT_PANEL_RANDOM = 0x07u,               /* 0xdf5a77: set to 1 on Random */
    PAD_INDEX = 0x008a56dcu,         /* u8 per side */
    PAD_SLOTS = 0x006e2264u,         /* 8 bytes per pad */
    PAD_PRESSED_BASE = 0x0087d268u,  /* pressed edges, stride 0x30 */
    PAD_PRESSED_STRIDE = 0x30u,
    REPEAT_RATE = 0x0087d48eu,       /* u8: the handler's repeat is (rate + 3) * 10 / 60 */
    SELECT_CONFIRM_FN = 0x00122fa0u,
    SELECT_CONFIRM_SFX = 0x24u,
    SELECT_FAIL_SFX = 0x29u,
    /* White/LB (0x2000) selects costume col 3 & confirms (0x1235e0/0x122c80/0x123760);
       Black/RB (0x1000) toggles profile+0xb1f6 in frontend_match_update (0x13cb57->0x11f700).
       LT (0x4000, default keyboard E, PlayStation L2) is unused on Character Select. */
    RANDOM_SHORTCUT_BUTTON = 0x4000u,
    FRONTEND_SELECTED_MODE = 0x00df57b4u,
    FRONTEND_BOOSTER = 0x15u,        /* Booster rows index 0x6e0c28, not GRID */
    SHOW_PREVIEW = 0x0012f970u,      /* (flag, slot, icon, draw callback), cdecl */
    CHARACTER_ICON = 0x006e1fa8u,    /* u8 per character */
    ICON_CHARACTER = 0x006e1f98u,    /* u8 per icon */
    CHRISTIE_ICON = 15u,
    TAG_NAMES = 0x00442078u,         /* 15 UTF-16 pointers, followed by Jan Lee's text */
    CHRISTIE_NAME = 0x003c3c06u,
    DUMMY_SIDE = 0x00eb8680u,
    DUMMY_COMBOS = 0x00445310u,
    DUMMY_COUNTS = 0x0044534cu,
    DUMMY_ACTIONS = 0x0044535cu,     /* four u16[16] tables */
    COMBOS = 14u,
    EXTRA_LAUNCHES = 0x0069dd08u + 0xd6u * 12u,
    LAUNCH_BYTES = 4u * 12u,
    POSE_LIST_BYTES = 144u,
    TAG_POSE_OFFSET = POSE_LIST_BYTES + 11u * 20u,
    POSE_BYTES = TAG_POSE_OFFSET + 4u * 16u,
    RUMBLE_ROWS = 88u,
    REPEAT_DOWN = 0x0011b450u,
    RESOLVE_RANDOM = 0x00137530u,
    RESOLVE_RANDOM_ONLINE = 0x00137750u,
    TIME_ATTACK = 1u,                /* frontend modes (g_frontend_selected_mode 0xdf57b4) */
    SURVIVAL = 2u,
    TAG_BATTLE = 3u,
    TEAM = 4u,
    VERSUS = 5u,
    SPARRING = 6u,
    WATCH = 8u,
    ONLINE = 0x12u,                  /* DOA ONLINE's selects */
    TAG_MATCH = 0x0087d49du,         /* g_game_tag_match */
    PICKS = 0x00855bf4u,             /* u8 per pick, 7 a side */
    PICK_SIDE = 7u,
    PLAYER_SIDE = 0x00879bf1u,       /* u8: the side of the player's picks */
    RECORD_RANKS = 0x000c1440u,      /* (int ranks[6], u32 *result), cdecl: 1 when a record is set */
    LIVE_RECORD = 0x002b4a70u,       /* live_ranking_record_capture(void) */
    LIVE_BOARD = 0x00297870u,        /* ranking_write_character_stats_board(stat index, won), cdecl */
    MOTION_LOAD = 0x000d50d0u,       /* fighter_motion_load_step(slot): then the tag pair's motion patch */
    PATCH_READY = 0x000d3e60u,       /* (slot, character, partner): that patch is in, or there is none */
    MODEL_SLOTS = 0x008a3facu,       /* 4 x 0x10 bytes: +0 state, +4 partner, +5 loaded char, +7 loaded partner */
    RESTORE_PREVIOUS_PICKS = 0x001207f0u,
    RESTORE_PREVIOUS_PICKS_ONLINE = 0x00121080u,
    SELECT_RECORD_BASE = 0x00df56b0u,
    SELECT_RECORD_STRIDE = 0x40u,
    SELECT_RECORD_COUNT = 4u,
    PLAYER_PICKS = 0x00855bf4u,      /* u8 per pick, 7 a side */
    PICK_COSTUMES = 0x0087d3b8u,     /* u8 per pick, 7 a side: costume id */
    SELECT_RANDOM_FLAGS = 0x00e0c664u, /* u8 per pick, 7 a side */
    SELECT_RECORD_PICKS = 0x17u,
    MAX_GRID_CHARACTER = 0x1cu,
    FIGHTER_MOT_INDEX = 0x0087d07cu, /* u32[4]: per-slot main MOT pointer table */
    TAG_PATCH_MAX = 0x10000u,        /* 64 KiB cap for pair motion patches (t_go_hi.mot / t_hi_go.mot) */
    NO_PATCH = 12u,                  /* Tengu's stat index: no patch with anyone */
    TAG_PLAYS = 0x000c4900u,         /* (side): +1 to its pair's tag play count, unchecked */
    TEAM_PICKS = 0x0087ae0cu,        /* u8 per member, 7 a side */
    AI_STEP = 0x00016320u,           /* cpu_ai_script_step and cpu_ai_weighted_entry_action read */
    AI_ENTRY = 0x00017e50u,          /* three tag move tables per stat index, 0x20 bytes apart */
    AI_FIGHTER = 0x007ca870u,        /* the fighter they run for, its character at +1 */
    AI_TAG_MOVES = 0x003c1ac4u,
    AI_TAG_MOVE = 0x142u,            /* DOA3's 0x14f for her (0x26c930 in the Japan executable), renumbered */
    TAG_THROWS = 0x006ac2ecu,        /* four tables of a row list per character */
    TAG_ROW = 12u,
    DISC_TAG_THROWS = 0x006ac140u,   /* the empty list the disc gives her */
    TAG_THROW_MOVE = 0x190u,         /* DOA3's 0x19d, her generic tag throw, renumbered */
    TAG_PAIR_CH_MOVE = 0x187u,       /* DOA3 Christie 0x194 (with Helena), renumbered */
    TAG_PAIR_CH_PARTNER = 0x189u,    /* DOA3 Christie 0x196 (Helena partner), renumbered */
    TAG_PAIR_HC_MOVE = 0x1c3u,       /* DOA3 Helena 0x1c1 (with Christie), appended after 0x1c1/0x1c2 poses */
    TAG_PAIR_HC_PARTNER = 0x1c5u,    /* DOA3 Helena 0x1c3 (Christie partner) */
    TAG_WALL_OFFSET = 0x0010ace0u,   /* partner wall-clearance offset lookup (out, side, table_kind) */
    TAG_WALL_TABLE2 = 0x006acd48u,   /* table 2 of 0x10ace0: 12-byte rows {u8 ch, 0, u16 move, f32 x, f32 z} */
    GENERIC_PARTNER = 0xfff0u,       /* the partner plays its TAG_PARTNER move */
    TAG_PARTNER = 0x006ac300u,       /* per character {u16 move, u16, f32 distance} */
    TAG_PARTNER_MOVE = 0x192u,       /* DOA3's 0x19f and 0x1a0 for her (0x2d2900), renumbered */
    SIDE_IN_USE = 0x008a56d4u,       /* u8 per side: a pad plays it */
    SIDE_CHARACTER = 0x0087ae31u,    /* u8, a side every 0x94 bytes */
    SIDE_SIZE = 0x94u,
    STAT_INDEX = 0x006959c0u,        /* u8 per character: its profile record */
    FIRST_PAIR = 106u,               /* pair 105 is the disc's invalid sentinel */
    NO_RECORD = 15u,
    AI_REPLY = 0x000140d0u,          /* tail-jumps past the lookup to 0x13df0, which reads g_cpu_ai_reply_move_by_stat (u16 per stat index) */
    AI_COMEBACK = 0x000149a0u,       /* reads g_cpu_ai_comeback_move_by_stat, fastcall */
    AI_NEUTRAL = 0x00018c50u,        /* tail-jumps past the lookup to 0x149a0 when the opponent is downed */
    AI_OPPONENT = 0x007ca9d4u,       /* g_command_other_record */
    MOTION_CLASS = 0x37u,            /* its motion class: 12 is downed */
    CLASS_DOWNED = 12u,
    AI_REPLY_MOVES = 0x003c1a84u,
    AI_COMEBACK_MOVES = 0x003c1aa4u,
    AI_REPLY_MOVE = 0xdfu,           /* DOA3's 0xec and 0x192 for her, renumbered */
    AI_COMEBACK_MOVE = 0x185u,
    UNLOCKED_ROWS = 0x0011e410u,     /* select_get_unlocked_costume_group_count(character, side) */
    UNLOCKED_ROWS_JUMP = 0x0011ed40u, /* a jump to it, which the costume list calls */
    STATS_START = 0x00025220u,       /* profile_stats_match_start, _win, _loss, _draw */
    STATS_WIN = 0x00025450u,
    STATS_LOSS = 0x00025710u,
    STATS_DRAW = 0x00025850u,
    AWARD_COSTUMES = 0x000dc640u,    /* the parts of profile_award_fight_unlocks(side) */
    AWARD_CHARACTERS = 0x000dc100u,
    AWARD_OTHER = 0x000dc2d0u,
    AWARD_SPARRING = 0x000dc4c0u,
    ALL_COSTUMES_UNLOCKED = 0x000dbcc0u, /* (character): Story / Time Attack unlock preview check */
    SINGLE_PLAYS = 0x000c48c0u,      /* (side): +1 to side fighter's single play count */
    MATCH_PLAYS = 0x000c8040u,       /* (flags): +1 to both sides' single play counts */
    GAME_DATA = 0x0087cfa8u,         /* g_profile_data pointer; single play counts at +0x2c68 */
    PLAY_COUNTS_OFFSET = 0x2c68u,
    SHUFFLE_OPPONENTS = 0x000c3f70u, /* battle_shuffle_opponent_list (Survival Single & Tag) */
    BATTLE_MODE = 0x0087cfa0u,       /* g_battle_game_mode: 4 Time Attack, 7 Tag Battle */
    FIGHTER_COSTUME = 0x000c6b00u,   /* battle_get_fighter_costume(character, index) */
    TIME_ATTACK_POOL = 0x00692b94u,  /* 14 fighters + 0xff + 1 spare byte before 0x692ba4 */
    STAT_TO_CHAR = 0x006959dcu,      /* 15 characters in stat-index order */
    OPPONENT_COUNT = 0x008a3824u,    /* g_battle_opponent_count (Survival block size) */
    OPPONENT_INDEX = 0x008783ecu,    /* g_battle_opponent_index */
    OPPONENT_LIST_PENDING = 0x008a3924u,
    OPPONENT_LIST = 0x008a3a08u,     /* g_battle_opponent_list */
    TEAM_PAIRS = 0x008a3a24u,        /* g_battle_opponent_team_pairs (5 pairs = 10 bytes) */
    TAG_RANDOM_PAIRS = 0x008a3acdu,  /* 0: Tag Battle uses preset pairs; != 0: random pairs */
    SIDE_SETUP = 0x0087ae30u,        /* 1 when side 0 is human; +1 character, +2 costume */
    SIDE_COSTUME = 0x0087ae32u,
    TAG_COSTUMES = 0x0087d24cu,      /* u8 per member, 7 a side */
    TENGU = 0x11u,
    HITOMI = 0x15u,
    BAYMAN = 0x18u,
    START_READ = 0x000d6f60u,        /* file_queue_start_read(id, buffer, size out), cdecl */
    READ_DONE_SLOT = 3u,
    SECTOR = 0x800u,                 /* the queue reports sizes in whole sectors */
    FILE_LISTS = 0x00693b50u,        /* per character: the (BIN, MOT) pairs, the costume pairs */
    COSTUME_ROWS = 0x006e0f08u,      /* u8 per character */
    COSTUME_TOTAL = 0x006e0ee8u,     /* u8 per character */
    COSTUME_IDS = 0x006e0f28u,       /* per character: its costume ids, row by row */
    ROW_SIZES = 0x006e0fa0u,         /* per character: the costumes in each row */
    DISC_COSTUME_IDS = 0x006e0ed4u,  /* the disc's lists for her */
    DISC_ROW_SIZES = 0x00441ddcu,
    KASUMI = 5u,
    MAX_COSTUMES = 16u,
    LISTS = XBOX_KERNEL_DATA_BASE + 0xe00u,
    ID_LIST = LISTS + 12u + 4u * MAX_COSTUMES,
    SIZE_LIST = ID_LIST + MAX_COSTUMES,
    FIRST_ID = 0x7f00u,              /* BIN, MOT, m_ MOT, c_ MOT, sound bank */
    SOUND_BANK_ID = FIRST_ID + 4u,
    HELENA_BIN_ID = 0x20u,           /* first pair in 0x693b50[7] */
    HELENA_MOT_ID = 0x21u,
    HELENA_BIN_SECTIONS = 33u,       /* 0xd3440 copies 0x21 header offsets */
    HELENA_TAG_FIRST = 0x1c1u,       /* Helena's DOA2U bank ends at 0x1c0 */
    HELENA_TAG_MOVES = 2u,           /* 0x1c1 intro (0x29a), 0x1c2 win (0x297) */
    HELENA_TAG_THROW_MOVES = 3u,     /* 0x1c3..0x1c5 pair throw (0x2cb..0x2cd) */
    HELENA_TAG_INTRO_MOT = 0x29au,
    HELENA_TAG_WIN_MOT = 0x297u,
    HELENA_TAG_THROW_MOT0 = 0x2cbu,
    HELENA_TAG_THROW_MOT1 = 0x2ccu,
    HELENA_TAG_THROW_MOT2 = 0x2cdu,
    HELENA_MOT_BYTES = 0x11d9c8u,    /* below her pair patch at 0x120000 */
    FIRST_COSTUME_ID = 0x7f10u,      /* XPR, CAT per costume */
    BIN_ROOM = 0x18000u,
    XPR_ROOM = 0x200000u,
    CAT_ROOM = 0xc0000u,
    MOT_ROOM = 0x168000u,
    SOUND_ROOM = 0x46000u,
    BANK_FILE = 0x000d46f0u,
    BANK_PRELOAD = 0x000d60a0u,
    BANK_FILES = 0x00693d50u,
    BANK_INDEX = 16u,
    DISC_BANK_FILE = 0x0503u,
    BANKS = 0x006a1558u,
    BANK = 0x1800u,
    DISC_BANK = 0x1000u,
    SHOUT_BREAK = 0x00697c38u,
    SHOUT_STAGE = 0x00697d88u,
    COLLISIONS = 0x006ab908u,
    DISC_COLLISIONS = 0x006ab8f8u,
    COLLISION_ROW = 16u,
    MAX_COLLISIONS = 64u,
    VOICE_PLAY = 0x000fbd60u,
    VOICE_PLAY_3D = 0x000fbff0u,
    START_AFS = 0x002fdc30u,
    PARTITIONS = 0x00f5df80u,
    VOICE_PARTITION = 4u,
    HER_PARTITION = 0x40u,
    FIRST_VOICE = 0x8300u,
    STAND_IN = 0x8002u,
    MAX_VOICES = 64u,
    VOICE_SECTOR = 0x800u,
    PARTITION_SIZE = 0x11cu,
    PREVIEW_CAMERA = 0x006e1e58u,
    PREVIEW_CONFIRM_CAMERA = 0x006e1ed8u,
    GENERIC_CAMERA = 0x1dcu,
    HELENA = 7u,
    CONFIRM_CAMERA = 0x1fau,
    POSE_CAMERAS = 0x00637a08u,
    DISC_POSE_CAMERAS = 0x0062e870u,
    DISC_HELENA_POSE_CAMERAS = 0x0062ef38u,
    HELENA_POSE_CAMERA_ROWS = 14u,   /* 13 stock rows + state-2 terminator */
    WIN_CAMERAS = 0x0063f5e8u,       /* g_character_win_camera_tables: per character {pose_ptrs, count} */
    DISC_WIN_CAMERAS = 0x0063c1f8u,  /* the dummy 5-entry table the disc gives her */
    WIN_CAMERA_POSES = 9u,           /* 0xa8..0xac (0..4) and 0xd4..0xd7 (5..8) */
    WIN_CAMERA_RECORD = 80u,         /* 18 start/end fields + i32 duration + i32 orbit_limit */
    MOVE_CAMERAS = 0x00637908u,
    DISC_MOVE_CAMERAS = 0x0062f734u,
    POSE_ROW = 20u,
    FIRST_WIN = 0xa8u,
    WINS = 5u,
    CAMERA_SCRIPT_COUNT = 0x0062e46cu,
    CAMERA_SCRIPTS = 0x0062e470u,
    CAMERA_TABLES = 5u,
    ON_SCRIPT_SIZE = 0xa0u,
    PICKED_SCRIPT_SIZE = 0xe0u,
    SCRIPT_ALT = 12u,
    SCRIPT_LINK = 13u,
    STREAMS = 20u,
    STREAM_END = 9u,
    THROW_CAMERA_HEADER = 24u,
    THROW_CAMERA_MAX = 32768u,
    THROW_CAMERA_LIMIT = 256u,
    SLOPE_CAMERA_CAP = 128u,
    SLOPE_SCRIPT_CAP = 64u,
    TINA = 1u, JANN = 2u,
    TINA_EDGE1 = 0x0168u, TINA_EDGE2 = 0x016au, JANN_EDGE2 = 0x0144u,
    FACE_TABLE = 0x0068ee08u,
    FACE_TABLE_ALT = 0x0068ee88u,
    FACE_LOG_SIZE = 6u, FACE_SIZE = 64u, FACE_ROWS = 51u,
    PANEL_TAG_FACE = 0x000bd120u,
    PANEL_FACE = 0x000bd240u,
    TEAM_ICON = 0x00127580u,
    TEAM_ICON_TOP = 9u, TEAM_ICON_WIDTH = 60u, TEAM_ICON_HEIGHT = 33u,
    SPRITE_GROUPS = 0x00686698u,
    PANEL_GROUP = 0x2au,
    PANEL_ROWS = 0x83u,
    SPRITE_ROW = 12u,
    VIDEO_MODE_FLAGS = 0x00e65a98u,
    RUMBLE_ROW = 0x00292970u,
    COMMON_RUMBLE = 0x00465b30u,
    COMMON_RUMBLE_ROWS = 0x1fu,
    RUMBLE_ROW_SIZE = 10u,
    NO_ICON = 0xfeu,
    HOLD_LINK_APPLY = 0x001091b0u,
    LINK_TABLE = 0x00440f60u,
    LINK_KEPT = 0x00df3de8u,
    LINK_ROW = 20u,
    MAX_LINKS = 8u,
    LINK_COPY = SIZE_LIST + MAX_COSTUMES,
    LEDGE_TRY = 0x0010bec0u,
    LEDGE_PHASE = 0x0010ba60u,
    LEDGE_FALL = 0x0010ebe0u,
    STAGE_DROP_HAS_CAM = 0x0002f120u,
    STAGE_DROP_CAM = 0x0002f2e0u,
    POSE_SAMPLE = 0x000e3df0u,
    POSE_ACTIVE_PTR = 0x008a7550u,
    POSE_YAW_REF = 0x008a75e8u,
    SIDE_FACING_SIGN = 0x0087d248u,
    MOVE_6FK_1 = 0x127u,
    MOVE_6FK_2 = 0x128u,
    CLASS_6FK = 2u,                  /* Ren-Ken-Kyaku (6F+K) motion class */
    SPIN_6FK_START = 23u,            /* smoothstep full 180 deg across frames 24..44 */
    SPIN_6FK_FRAMES = 21u,
    STAGE_AREA = 0x008783a9u,
    STAGE_IDS = 0x0087cfa4u,
    WHITE_STORM_LOWER = 3u,
    WHITE_STORM_FALL_CAMERA = 0x74u,
    LEDGE_TABLE = 0x004417f0u,
    EDGE_ROW = 28u,
    EDGE_ROWS = 2u,
    FUP_DROP_START = 25u,
    FUP_DROP_END = 51u,
    CHRISTIE = 0x14u,
    CHRISTIE_ROW = 16u,
    GRID = 0x006e0a98u,
    MESSAGE_DRAW = 0x000a0b70u,
    MESSAGE_KIND = 0x0067b4b0u,
    LEGEND_ONLY = 2u,
    BACK_BUFFER_HEIGHT = 0x00e65a84u,
    SCENE_CURRENT = 0x00df5dd8u,
    SCENE_TABLE = 0x00df5e08u,
    SCENE_ROW = 0x20u,
    SELECT_UPDATE = 0x0013c9b0u,
    LEGEND_DROP = 12u,
    CONDITION_MATCH = 0x00108cb0u,
    RECORD_VICTIM = 0x36u,
    RECORD_CLASS = 0x37u,
    RECORD_MOVE = 0x32u,
    FACING_TURN = 0x0010f230u,
    UNTURNED_MOVE = 0x113u,
    END_MOVE = 0x0010eff0u,
    CHARGE_MOVE = 0x116u,
    CHARGE_CLASS = 13u,              /* 4P+K charge motion class (0xd) */
    CHARGE_STRIKE = 0x117u,
    CHARGE_THROW = 0x16au,           /* where a 0.8.x import's end entry 0xd0 sends the charge */
    CONTINUE_LINE = 0x000c6750u,
    INTRO_MOVE = 0x00110b70u,
    FEMALE_TABLE = 0x006ac5d0u,
    SFX_QUEUE_PUSH = 0x000fc800u,
    CONTINUE_SUBTITLE_SHOW = 0x000baac0u,
    MATCH_WINNER = 0x0087d23au,
    CONTINUE_DURATION = 0x008a3814u,
    CONTINUE_SUB_TABLE = 0x006903c8u,
    CONTINUE_VOICE = 0x8319u,
    CONTINUE_FRAMES = 0xb4u,
    CONTINUE_LANGS = 6u,
    SUBTITLE_BYTES = 5794u,          /* 20 pose rows + 2 Continue rows + UTF-16LE strings */
    SUBTITLE_ROW = 28u,              /* six language pointers, u16 move, u16 flags */
    SUBTITLE_ROWS = 22u,             /* wins, intros (9 + Helena each), both Continue lines */
    PARTNER_VOICE = 0x000ee420u,
    PARTNER_VOICE_SIDE = 0x008a9730u,
    PARTNER_STATE_0 = 0x008a8c78u,
    PARTNER_STATE_1 = 0x008a8498u,
    BATTLE_PHASE = 0x00878394u,
    SUBTITLE_KIND = 0x008a3ad0u,
    WIN_SUBTITLE_MOVE = 0x008a31a8u,
    TAG_INTRO_CHRISTIE = 0xe1u,
    TAG_WIN_CHRISTIE = 0xe2u,
    TAG_INTRO_HELENA = 0x1c1u,
    TAG_WIN_HELENA = 0x1c2u,
    TAG_INTRO_VOICE = 0x830du,
    TAG_WIN_VOICE_CHRISTIE = 0x8300u,
    TAG_WIN_VOICE_HELENA = 0x831du,
    CMD_LIST_JP_WIDTHS = 0x00447914u,
    CMD_LIST_PAGES = 0x00447950u,
    CMD_LIST_COUNTS = 0x0044798cu,
    CMD_LIST_TITLES = 0x004479c8u,
    CMD_LIST_SYNC = 0x0028b3a0u,
    CMD_LIST_MATCH = 0x0028b4c0u,
    CMD_LIST_NEXT_TODO = 0x0028b590u,
    CMD_LIST_NEXT = 0x0028b760u,
    CMD_LIST_INPUT = 0x0028b8f0u,
    CMD_LIST_EXERCISE_HEADER = 0x0028cf30u,
    CMD_LIST_EXERCISE_HUD = 0x0028d3c0u,
    CMD_LIST_DRAW = 0x0028d580u,
    CMD_LIST_EXERCISE_DRAW = 0x0028d960u,
    CMD_LIST_HEADER = 40u,
    CMD_LIST_HEADER_RUNNING = 64u,   /* + 6 u32 running-situation UTF-16LE offsets */
    CMD_LIST_ENTRY = 48u,
    CMD_LIST_MAX = 32768u,
    CMD_LIST_SIT_CROUCH = 0x31u,
    CMD_LIST_SIT_RUNNING = 0x39u,
    LOCALIZED_TEXT_TABLE = 0x00670bb8u,
    CMD_LIST_CROUCH_TEXT_ID = 0x3d2u,
    SPARRING_EXERCISE_SIDE = 0x00eb867eu,
    MOVE_TEST = 0x0001a5b0u,
    COMMAND_SIDE = 0x007ca98cu,
    PREVIOUS_MOVES = 0x007caa2cu,
    PREVIOUS_MOVE = 0x8000u,
    ANTI_AIR_PUNCH_HOLDS = 0x006ac8bcu,
    ANTI_AIR_KICK_HOLDS = 0x006ac8f0u,
    ANTI_AIR_PUNCH_HOLD = 0x17du,
    ANTI_AIR_KICK_HOLD = 0x181u,
    BANK_ALLOC = 0x000d8500u,
    TIMERS_UPDATE = 0x000e6090u,
    STAGE_GROUND = 0x00e0d690u,
    TASKS_SUSPENDED = 0x008783c9u,
    PELVIS_POS = 0x00879410u,
    PELVIS_STRIDE = 0x200u,
    AIRBORNE_HEIGHT = 0x008a6cfcu,
    COMMON_MOTION_DATA = 0x0087cfc4u,
    COMMON_SCRIPTS_ID = 1u,
    COMMON_SCRIPTS_ROOM = 0xa000u,
    COMMON_MOTIONS_ID = 2u,
    DISC_COMMON_ROOM = 0x130000u,
    COMMON_ROOM = 0x140000u,
    RANDOM = 0xffu,
    GRID_ROWS = 20u,
};

/* Boot-time runner-memory handles zeroed together in recomp_christie_install_assets. */
typedef struct ChristieAssets {
    bool faces;
    uint32_t panel_rects, disc_panel_rects;
    uint32_t collision_list;
    uint32_t ko_replay_list;
    uint32_t tag_pose_lists[2][2];
    bool helena_poses;
    bool helena_tag_throw;
    uint32_t tag_patch_ch, tag_patch_hc;
    uint32_t pose_lists, dummy_actions, rumble_list, launch_rows;
    uint32_t pose_cameras, helena_pose_cameras, win_cameras, move_cameras;
    uint32_t helena_move_cameras, disc_helena_move_cameras;
    uint32_t tag_throws_special, tag_throws_generic, helena_tag_throws, disc_helena_tag_throws;
    uint32_t disc_tables[CAMERA_TABLES][2];
    uint32_t her_tables[CAMERA_TABLES];
    uint32_t her_camera_added[CAMERA_TABLES];
    bool preview_cameras;
    uint32_t voice_partition;
    uint32_t pose_subs[2], helena_subs[2], continue_sub[2];
    uint32_t cmd_list_pages, cmd_list_counts, cmd_list_title, cmd_list_running_sit;
    bool has_command_list;
} ChristieAssets;

typedef struct RandomSavedRecord {
    bool valid;
    uint8_t groups[16];
    uint8_t character;
    uint8_t costume;
    uint8_t cursor;
} RandomSavedRecord;

typedef struct ChristieState {
    bool enabled;
    bool press_down;
    uint32_t grid_mode;
    bool extra_slot;
    bool has_random_row;
    uint8_t random_row;
    bool confirm_active;
    uint8_t confirm_saved_cursor;
    uint8_t confirm_saved_row;
    RandomSavedRecord random_saved[SELECT_RECORD_COUNT][PICK_SIDE];
    uint8_t tag_costume;
    char folder[1024];
    unsigned costumes;
    uint8_t links[MAX_LINKS * LINK_ROW];
    uint32_t link_bytes;
    uint8_t edges[EDGE_ROWS * EDGE_ROW];
    bool edge_throws;
    bool sound_bank;
    bool common_motions;
    bool common_scripts;
    uint16_t voice_sectors[MAX_VOICES];
    uint32_t voice_count;
    int voice_entry;
    ChristieAssets assets;
} ChristieState;

extern ChristieState christie;

static inline uint16_t christie_get_u16(uint32_t address)
{
    uint16_t value;
    memcpy(&value, recomp_memory(address, 2u), sizeof value);
    return value;
}

static inline void christie_put_u16(uint32_t address, uint16_t value)
{
    memcpy(recomp_memory(address, 2u), &value, sizeof value);
}

static inline uint16_t christie_buf_u16(const uint8_t *buf, size_t offset)
{
    uint16_t value;
    memcpy(&value, buf + offset, sizeof value);
    return value;
}

static inline uint32_t christie_buf_u32(const uint8_t *buf, size_t offset)
{
    uint32_t value;
    memcpy(&value, buf + offset, sizeof value);
    return value;
}

uint32_t christie_install_pose_cameras(void);
uint32_t christie_install_helena_pose_cameras(void);
uint32_t christie_install_win_cameras(void);
bool christie_install_cameras(void);
void christie_write_lists(void);
void christie_records_init(void);
void christie_record_face(unsigned set, const uint32_t *face);
void christie_count_plays(unsigned index, unsigned count);
bool christie_player_picked(void);
RecompFunction christie_lookup_records(uint32_t guest_address);
RecompFunction christie_lookup_online(uint32_t guest_address);
RecompFunction christie_lookup_ui(uint32_t guest_address);
RecompFunction christie_lookup_combat(uint32_t guest_address);

#endif
