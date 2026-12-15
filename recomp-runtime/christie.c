/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "christie.h"
#include "kernel_abi.h"
#include "runner_assets.h"
#include "vs_cpu.h"
#include "xbox_memory_layout.h"

#include <stdio.h>
#include <string.h>

/* The disc still knows Christie as character 0x14: her name ("-CHRISTIE",
   0x654e08), a Character Select template row (row 16 of the twenty 20-byte
   rows at 0x6e0c28, with its own sprite ids) and a row of the working grid
   (0x6e0a98). select_build_grid_tables (0x11e640) leaves her, Hayate (0xb)
   and Brad Wong (0x13) out of the cursor list it builds from those rows, so
   no cursor can reach her cell.

   Her row is the last one the game would list (rows 17 to 19 are the other
   two and an unused marker), so one more cursor goes after the game's own
   list, which ends with Random: she takes Random's cursor and Random moves
   to the new one. In Sparring with an older import she follows
   Random, since the dummy lacks her actions (see Limits). The list that
   mode 0x15 builds from 0x6e1270 is left alone (see Limits for the modes).

   The grid draws its cursors in two rows of count / 2, so the extra odd slot
   falls alone on a third row, under the first column. The cursor handler,
   select_state_choose_character (0x123760), moves with the same count / 2
   and count / columns and so never lands there. Her slot is kept out of
   the count while the handler runs for a cursor elsewhere, which leaves the
   game's two rows as they were, and the first column gets its third row:
   Down from the second row or Up from the first lands on it, Up from it
   goes to the second row (the game's own result) and Down to the first.

   For the two moves onto it the handler is left to land where it wraps to,
   with the slot's grid row and costume group standing in at that cursor for
   the call, so its own change path (portrait, slot pick, sound) runs for
   it; the cursor is then put on the slot.

   The select screen's preview takes an icon id, 0 to 14 for the fifteen
   fighters (g_character_icon_ids 0x6e1fa8 by character, and 0x6e1f98 back
   to the character). Hers is 0xfe, "none", which the preview loader
   (0x12f2a0) and its draw refuse. She gets icon 15. The preview's entry
   (0x12f970) takes any icon above 14 as icon 0, so for hers icon 0 names
   her for that call. Limits of icon 15: battle_record_header_validate
   (0x23750) rejects it, so her fights have no replay. Tag Select resolves
   her partner line separately (see tag_icon below).

   In a fight, 0x292970 finds a move's rumble row (five int16: the move, then
   two pairs of attacker and defender effects, selected by 0x292f00) in the
   fighter's own list (0x468698 by save slot) and then in a common one. Its
   switch on the character has no arm for her and jumps to null, so for her
   search her imported strike profiles then the common list.

   The disc has none of her files in DOA2U's formats. The importer
   (tools/import_christie.py) converts her moves from the player's DOA3 disc
   and the two DOA3 costumes of hers on DOA2U's into one folder: christie.bin,
   christie.mot, m_christie.mot, c_christie.mot and a cosNN.xpr/cosNN.cat
   pair per costume. The game names a fighter's files by ids: a character's row at
   0x693b50 points at three (BIN, MOT) pairs (main, m_, c_) and at an (XPR,
   CAT) pair per costume, and file_queue_start_read (0xd6f60) opens an id's
   archive entry through 0x69f120, which has 1450 ids and no room. Her row
   (the disc's is Kasumi's) points at lists in the reserved kernel page
   holding ids from 0x7f00, and the read hook serves those ids from the
   folder, whole and at once: it returns queue slot 3, which the queue's
   poll (0xd72f0) takes as finished and its cancel (0xd7020) ignores, so
   the game registers the file as loaded on its next pass. Her costume
   rows (0x6e0f08), costumes (0x6e0ee8), costume ids (0x6e0f28) and row sizes
   (0x6e0fa0) become one costume a row for the pairs found, all of them
   unlocked (select_get_unlocked_costume_group_count, 0x11e410).

   The post-match panel (0xbd740) shows each side's face through 0xbd240,
   an 80 x 48 sprite of group 0x2a (spvs.xpr) chosen by stat index, so hers
   was Zack's. spvs.xpr has her face too, in the first cell of textures 11
   and 14 (one per g_video_mode_flags bit 0), which no sprite names: the
   group's rect table is copied to runner memory with a row for each, and
   0xbd240 answers her with them.

   Her CPU AI comes converted in her BIN (tools/christie_ai.py). Two AI
   tables are per stat index (g_cpu_ai_reply_move_by_stat 0x3c1a84 read by
   0x13df0, g_cpu_ai_comeback_move_by_stat 0x3c1aa4 read by 0x149a0): their
   unused entry 15 gets her DOA3 moves, and she has index 15 while those run.

   Limits. Story has nothing for her, so her slot is listed in every other
   mode with a Character Select and in DOA ONLINE. Online both games need her
   same files, which the runner folds into its netplay digest.

   Tag. In a tag match fighter_motion_load_step (0xd50d0) loads a motion patch
   for the pair after the MOT, its file id at 0x693518[partner + 15 x own]
   by stat index, at the MOT's base plus 0x6936dc[own]: her MOT (0x14ef5c
   bytes) runs past Zack's 0x120000, and Zack's pairs' motions are not hers.
   The importer folds the two tag poses into Helena's main MOT, below her
   patch area. While the loader and the readiness check 0xd3e60 run
   she has Tengu's index, 12, which no pair patches, so neither she nor her
   partner loads one and the pair has no pair throw. The AI's three tag move
   tables (0x3c1ac4, 0x3c1ae4, 0x3c1b04 by stat index, read by 0x16320 and
   0x17e50) get her DOA3 moves (0x26c930, 0x3f6238 by character in the
   Japan executable) in her index's entries while they run for her. The tag
   play count 0xc4900 skips her team, whose pair has no index. A tag throw's
   rows (0x6ac2ec, read by 0x10ab60 and 0x10de80) are a list per character;
   the disc gives her empty ones and no partner move (0x6ac300), which a
   generic tag throw (partner move 0xfff0) plays on the partner. She gets her
   DOA3 generic tag throw and partner move, renumbered. In older imports without dummy.bin
   only a side a player controls can move onto it: the sparring dummy's
   actions (0x28a110) read per-stat tables that would give her Zack's. There
   the CPU's pick, made with the player's pad, starts on the player's cursor;
   the handler is given
   a Down (its frontend_pad_repeat_down, 0x11b450, answers yes for the
   call), which moves it to the first row through the game's own path.
   Random (select_resolve_random_picks, 0x137530) rolls without her there. The
   profile has fifteen per-fighter records and the disc gives her Zack's
   (g_character_to_stat_index 0x6959c0). The four match statistics updates
   skip an index of 15, so she has that index while they run, and the four
   parts of the post-fight award (0xdc840) are skipped while she is in the
   fight: her fights change no one's statistics or unlocks. Records are by
   stat index too, so a run with her ranks nowhere: the Time Attack and
   Survival ranks (0xc1440, which sets the records) report none, Live's
   capture of that record (0x2b4a70) leaves it empty, and a Live Versus
   with her writes no character board (0x297870).

   The life bar draws a face per character (0xb2fb0) from 0x68ee08, or from
   0x68ee88 when bit 0 of g_video_mode_flags is set; the disc gives her
   Kasumi's faces in both and has none of hers. The importer builds two
   from her select icon (face0.argb and face1.argb, 64 x 64), which become
   runner sprites at each boot, and her entries name them while she is on.

   A throw that catches becomes its next move through the throw-link table
   that fighter_hold_link_apply (0x1091b0) reads at 0x440f60: 20-byte rows
   {u8 character, 0, u16 move, u16 next move, ...}, some only near a wall,
   ended by a row whose move is 0xffff. It is DOA3's table renumbered,
   without her rows, so her wall throws and her other linked throws never
   ran, and the table after it leaves no room for them. The importer writes
   them to links.bin. While the function runs for her, her rows stand in for
   the table's first rows (the other characters' rows cannot match her), and
   the row it keeps for the thrown side (0xdf3de8, whose byte at +0x10
   0x109580 reads later) is moved to a copy that stays.

   A fighter's sounds (grunts, kiai, cries) are script cues of its own bank:
   the cue's high byte names the bank, and game_sfx_play_ex (0xfe450) plays
   it from the slot holding that bank. A fighter's bank file is
   0x693d50[stat index] (0xd46f0, and inline in 0xd60a0), loaded into its
   slot under the bank 0x6a1558[character]; the disc gives her Zack's file
   under Kasumi's bank, 0x10. The importer copies her DOA3 bank
   (voice_go.wva, plus seven samples absent from the shared script map)
   and renumbers her cues to bank 0x18,
   which no fighter has. Her bank is 0x18 while she is on, and while
   those two functions run her stat index is 16, whose entry is the first
   of 0x693d70, the other language's list, which 0xf7880 never picks.
   motion_script_step (0xdd590) also plays per-character shouts from two
   private tables, PTR_DAT_00697c50[character] (op 0x3f: throw-break/tech)
   and PTR_DAT_00697db0[character] (op 0x58: stage-transition jump/fall);
   her entries (0x697c38 and 0x697d88) hold Kasumi's bank 0x10 cues on the
   disc and get her renumbered DOA3 cues in bank 0x18 while her bank is on.

   Only a move listed for the attacker in g_character_collision_records
   (0x6ab908, read by fighter_move_collision_record 0x10b0e0) knocks the
   victim back into the stage, through a window or over an edge: 16-byte rows
   {u16 move, 0, f32 distance, ...} ended by a move of 0xffff. DOA2U retuned
   each fighter's list and gives her an empty one (0x6ab8f8). The importer
   writes her DOA3 rows renumbered to collisions.bin; at each boot they are
   copied to runner memory with an end row, and her entry names them while
   she is on.

   Her intro, win and loss lines are voice cues. A fighter's cue reaches
   adx_voice_play_3d (0xfbff0, thiscall (side, id, position)), the
   announcer's adx_voice_play (0xfbd60, thiscall (id)); they play cue
   0x8000 + n through adx_voice_player_start_3d (0xf8780) or
   adx_voice_player_start (0xf86c0) as entry n of partition 4, the disc's
   voice.afs, with ADXT_StartAfs (0x2fdc30, (adxt, partition, entry));
   all refuse ids past 0x82ea, and that partition's table
   (g_voice_afs_ptinfo 0x8b3024) has room for no more entries. The importer
   renumbers her cues to 0x8300 on and packs her DOA3 clips (the same ADX)
   into her own voice.afs, which the file layer serves as
   d:\christie\voice.afs. For one of her cues either function is given a
   line of the disc's that is always there and has no language variant
   (0x8002), so the game picks the player, volume and mix as for any line;
   ADXT_StartAfs then reads her entry from partition 0x40, whose table
   (g_adxf_partition_infos 0xf5df80, 256 slots) names her archive. The Continue
   screen plays the loser's line in continue_play_loser_line (0xc6750), which
   has no case for her; the hook queues her DOA3 Continue line (0x8319 or 0x831a) via
   sfx_queue_push (0xfc800), sets DAT_008a3814 to 0xb4 frames, and temporarily
   points slot 0 of PTR_DAT_006903c8[6] at the matching UTF-16LE subtitles from
   continue.bin while calling 0xbaac0(0, 0xb4).

   Character Select frames each fighter's preview with a camera script per
   character, g_select_preview_camera_scripts (0x6e1e58) while the cursor is
   on it and g_select_preview_confirm_camera_scripts (0x6e1ed8) once picked.
   The disc gives her the generic far one (0x1dc), framing her whole body.
   The importer makes both of hers from her DOA3 scripts (cameras.bin). A
   script names, per channel (look-at point, camera path, roll, lens), an
   entry of that channel's stream table (op 13), so they go after the disc's
   scripts and streams in copies of g_camera_scripts (0x61fd70) and the four
   stream tables in runner memory, which camera code reads through the
   (count, pointer) pairs from 0x62e46c. Once picked she strikes her DOA3
   pose, motion 0x18e of her MOT (g_select_preview_confirm_motions 0x6e1f58,
   as in DOA3), which her DOA3 script frames. Her win poses get the framed win shot every
   fighter has in g_character_pose_camera_lists (0x637a08); the disc gives
   her an empty list, which leaves the fight camera. Her throws and holds get
   her DOA3 throw cameras in g_character_move_camera_lists (0x637908) and the
   same extended camera tables (throw_cameras.bin); the disc gives her an empty
   list (0x62f734). */
enum {
    BUILD_GRID = 0x0011e640u,        /* select_build_grid_tables(mode), cdecl */
    CHOOSE = 0x00123760u,            /* select_state_choose_character(state, record) */
    CURSOR_GRID_ROW = 0x00df503cu,   /* u8 per cursor: its grid row */
    CURSOR_COUNT = 0x006e1008u,      /* u32 */
    CHARACTER_CURSOR = 0x00df4af0u,  /* u8 per character: its cursor */
    RECORD_CURSOR = 0x14u,           /* a costume group per cursor comes first */
    RECORD_SIDE = 0x18u,
    PAD_INDEX = 0x008a56dcu,         /* u8 per side */
    PAD_SLOTS = 0x006e2264u,         /* 8 bytes per pad */
    REPEAT_RATE = 0x0087d48eu,       /* u8: the handler's repeat is (rate + 3) * 10 / 60 */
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
    NO_PATCH = 12u,                  /* Tengu's stat index: no patch with anyone */
    TAG_PLAYS = 0x000c4900u,         /* (side): +1 to its pair's tag play count, unchecked */
    TEAM_PICKS = 0x0087ae0cu,        /* u8 per member, 7 a side */
    AI_STEP = 0x00016320u,           /* cpu_ai_script_step and cpu_ai_weighted_entry_action read */
    AI_ENTRY = 0x00017e50u,          /* three tag move tables per stat index, 0x20 bytes apart */
    AI_FIGHTER = 0x007ca870u,        /* the fighter they run for, its character at +1 */
    AI_TAG_MOVES = 0x003c1ac4u,
    AI_TAG_MOVE = 0x142u,            /* DOA3's 0x14f for her (0x26c930 in the Japan executable), renumbered */
    TAG_THROWS = 0x006ac2ecu,        /* three tables of a row list per character: {u8 partner, 0, */
    TAG_ROW = 12u,                   /* u16 move, u16 partner's move, 0, f32}, partner 0xff any */
    DISC_TAG_THROWS = 0x006ac140u,   /* the empty list the disc gives her */
    TAG_THROW_MOVE = 0x190u,         /* DOA3's 0x19d, her generic tag throw, renumbered */
    GENERIC_PARTNER = 0xfff0u,       /* the partner plays its TAG_PARTNER move */
    TAG_PARTNER = 0x006ac300u,       /* per character {u16 move, u16, f32 distance} */
    TAG_PARTNER_MOVE = 0x192u,       /* DOA3's 0x19f and 0x1a0 for her (0x2d2900), renumbered */
    SIDE_IN_USE = 0x008a56d4u,       /* u8 per side: a pad plays it */
    SIDE_CHARACTER = 0x0087ae31u,    /* u8, a side every 0x94 bytes */
    SIDE_SIZE = 0x94u,
    STAT_INDEX = 0x006959c0u,        /* u8 per character: its profile record */
    NO_RECORD = 15u,
    AI_REPLY = 0x00013df0u,          /* reads g_cpu_ai_reply_move_by_stat (u16 per stat index) */
    AI_COMEBACK = 0x000149a0u,       /* reads g_cpu_ai_comeback_move_by_stat, fastcall */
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
    TIME_ATTACK_SELECT = 0x000ca010u, /* battle_select_opponent_mode4 (Time Attack Single) */
    TIME_ATTACK_TAG_SELECT = 0x000c7770u, /* battle_select_opponent_mode4_tag */
    TAG_BATTLE_SELECT = 0x000c7410u, /* battle_select_opponent_mode7 */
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
    LISTS = XBOX_KERNEL_DATA_BASE + 0xe00u, /* the three (BIN, MOT) pairs, the costume pairs, */
    ID_LIST = LISTS + 12u + 4u * MAX_COSTUMES, /* the costume ids and the row sizes */
    SIZE_LIST = ID_LIST + MAX_COSTUMES,
    FIRST_ID = 0x7f00u,              /* BIN, MOT, m_ MOT, c_ MOT, sound bank */
    SOUND_BANK_ID = FIRST_ID + 4u,
    HELENA_BIN_ID = 0x20u,           /* first pair in 0x693b50[7] */
    HELENA_MOT_ID = 0x21u,
    HELENA_BIN_BYTES = 0x13e54u,
    HELENA_MOT_BYTES = 0x11d9c8u,    /* below her pair patch at 0x120000 */
    FIRST_COSTUME_ID = 0x7f10u,      /* XPR, CAT per costume */
    /* The bank's regions (0xd8500): no file may be larger. */
    BIN_ROOM = 0x18000u,
    XPR_ROOM = 0x200000u,
    CAT_ROOM = 0xc0000u,
    MOT_ROOM = 0x168000u,
    SOUND_ROOM = 0x46000u,           /* a fighter slot's buffer (0x6a2528) holds 0x46040 */
    BANK_FILE = 0x000d46f0u,         /* (kind, character): kind 0 is a fighter's bank file */
    BANK_PRELOAD = 0x000d60a0u,      /* (four characters): their banks' slots and files */
    BANK_FILES = 0x00693d50u,        /* u16 file id per stat index */
    BANK_INDEX = 16u,                /* her index there: 0x693d70's first entry */
    DISC_BANK_FILE = 0x0503u,        /* that entry on the disc */
    BANKS = 0x006a1558u,             /* u16 bank per character */
    BANK = 0x1800u,
    DISC_BANK = 0x1000u,
    SHOUT_BREAK = 0x00697c38u,       /* 3 x u16: op 0x3f throw-break/tech shouts (PTR_DAT_00697c50[20]) */
    SHOUT_STAGE = 0x00697d88u,       /* 6 x u16: op 0x58 stage-transition shouts (PTR_DAT_00697db0[20]) */
    COLLISIONS = 0x006ab908u,        /* g_character_collision_records: a list per character */
    DISC_COLLISIONS = 0x006ab8f8u,   /* the empty list the disc gives her */
    COLLISION_ROW = 16u,
    MAX_COLLISIONS = 64u,
    VOICE_PLAY = 0x000fbd60u,        /* adx_voice_play(id), thiscall */
    VOICE_PLAY_3D = 0x000fbff0u,     /* adx_voice_play_3d(side, id, position), thiscall: fighters' lines */
    START_AFS = 0x002fdc30u,         /* ADXT_StartAfs(adxt, partition, entry), cdecl */
    PARTITIONS = 0x00f5df80u,        /* g_adxf_partition_infos: a table pointer per partition */
    VOICE_PARTITION = 4u,
    HER_PARTITION = 0x40u,
    FIRST_VOICE = 0x8300u,           /* her cues */
    STAND_IN = 0x8002u,              /* a disc line: always there, no language variant */
    MAX_VOICES = 64u,
    VOICE_SECTOR = 0x800u,
    PARTITION_SIZE = 0x11cu,         /* then a u16 sector count per entry */
    PREVIEW_CAMERA = 0x006e1e58u,    /* camera script per character, while on it */
    PREVIEW_CONFIRM_CAMERA = 0x006e1ed8u, /* and once picked */
    GENERIC_CAMERA = 0x1dcu,
    HELENA = 7u,
    CONFIRM_CAMERA = 0x1fau,         /* Hitomi's */
    POSE_CAMERAS = 0x00637a08u,      /* g_character_pose_camera_lists: win shots per character */
    DISC_POSE_CAMERAS = 0x0062e870u, /* the empty list the disc gives her */
    MOVE_CAMERAS = 0x00637908u,      /* g_character_move_camera_lists: throw/hold shots per character */
    DISC_MOVE_CAMERAS = 0x0062f734u, /* the empty list the disc gives her */
    POSE_ROW = 20u,
    FIRST_WIN = 0xa8u,               /* g_default_win_moves 0xa8 to 0xac, which she plays */
    WINS = 5u,
    CAMERA_SCRIPT_COUNT = 0x0062e46cu, /* (count, table) of g_camera_scripts, then of its four */
    CAMERA_SCRIPTS = 0x0062e470u,      /* channels' streams, which camera code reads through these */
    CAMERA_TABLES = 5u,
    ON_SCRIPT_SIZE = 0xa0u,          /* cameras.bin: her script while the cursor is on her, */
    PICKED_SCRIPT_SIZE = 0xe0u,      /* then once picked */
    SCRIPT_ALT = 12u,                /* (mode, script): jumps to an alternate script (0x46450) */
    SCRIPT_LINK = 13u,               /* (channel, stream): the channel runs that stream (0x44090) */
    STREAMS = 20u,                   /* the script's own streams follow, each to its op 9 */
    STREAM_END = 9u,
    THROW_CAMERA_HEADER = 24u,       /* throw_cameras.bin: {rows, scripts, streams[4]} */
    THROW_CAMERA_MAX = 32768u,       /* max file size (her DOA3 set is ~14 KB) */
    THROW_CAMERA_LIMIT = 256u,       /* per-table cap on rows, scripts and streams */
    SLOPE_CAMERA_CAP = 128u,         /* max cloned DOA2U slope-throw camera rows (Tina/Jann = 68) */
    SLOPE_SCRIPT_CAP = 64u,          /* max unique slope scripts + alt scripts (DOA2U uses 50) */
    TINA = 1u, JANN = 2u,
    TINA_EDGE1 = 0x0168u, TINA_EDGE2 = 0x016au, JANN_EDGE2 = 0x0144u,
    FACE_TABLE = 0x0068ee08u,        /* u32 sprite id per character, and the second set: */
    FACE_TABLE_ALT = 0x0068ee88u,
    FACE_LOG_SIZE = 6u, FACE_SIZE = 64u, FACE_ROWS = 51u,
    PANEL_FACE = 0x000bd240u,        /* (character): its 80 x 48 post-match face sprite, cdecl */
    SPRITE_GROUPS = 0x00686698u,     /* a rect table per sprite group: {s16 l, t, r, b, u16 texture, group} */
    PANEL_GROUP = 0x2au,
    PANEL_ROWS = 0x83u,              /* up to group 0x2b's table */
    SPRITE_ROW = 12u,
    VIDEO_MODE_FLAGS = 0x00e65a98u,  /* g_video_mode_flags: bit 0 picks the second face set */
    RUMBLE_ROW = 0x00292970u,        /* (character, move), cdecl: the row or 0 */
    COMMON_RUMBLE = 0x00465b30u,
    COMMON_RUMBLE_ROWS = 0x1fu,
    RUMBLE_ROW_SIZE = 10u,
    NO_ICON = 0xfeu,
    HOLD_LINK_APPLY = 0x001091b0u,   /* fighter_hold_link_apply(side, distance), cdecl */
    LINK_TABLE = 0x00440f60u,
    LINK_KEPT = 0x00df3de8u,         /* u32 per side: the row that threw it */
    LINK_ROW = 20u,
    MAX_LINKS = 8u,
    LINK_COPY = SIZE_LIST + MAX_COSTUMES, /* after her lists, in the same kernel page */
    LEDGE_TRY = 0x0010bec0u,         /* fighter_ledge_throw_try(side), cdecl */
    LEDGE_PHASE = 0x0010ba60u,       /* fighter_ledge_throw_phase(side, out_flag), cdecl */
    LEDGE_FALL = 0x0010ebe0u,        /* ledge_fall_motion_check(void), cdecl */
    STAGE_DROP_HAS_CAM = 0x0002f120u,/* stage_drop_has_camera(void), cdecl */
    STAGE_DROP_CAM = 0x0002f2e0u,    /* stage_drop_camera_script(void), cdecl */
    POSE_SAMPLE = 0x000e3df0u,       /* fighter_motion_pose_sample(side, pose, frame), cdecl */
    POSE_ACTIVE_PTR = 0x008a7550u,   /* u32[2]: active pose pointer read by 0xdfbd0 / 0xdcbc0 */
    POSE_YAW_REF = 0x008a75e8u,      /* u32[2]: yaw reference updated by 0xdfbd0 */
    SIDE_FACING_SIGN = 0x0087d248u,  /* u8[2]: 1 when facing right */
    MOVE_6FK_1 = 0x127u,             /* Ren-Ken-Kyaku (6F+K) hit 1 and hit 2 */
    MOVE_6FK_2 = 0x128u,
    SPIN_6FK_START = 23u,            /* smoothstep full 180 deg across frames 24..44 (done as both feet plant, zero standup slide) */
    SPIN_6FK_FRAMES = 21u,
    STAGE_AREA = 0x008783a9u,        /* u8: active stage area index (0 or 1) */
    STAGE_IDS = 0x0087cfa4u,         /* u8[2]: stage id per area (White Storm: 0 upper, 3 lower) */
    WHITE_STORM_LOWER = 3u,
    WHITE_STORM_FALL_CAMERA = 0x74u, /* Tengu's 27f/60f ice-cavern fall camera (same fup facing) */
    LEDGE_TABLE = 0x004417f0u,       /* g_ledge_throw_table: 28-byte rows */
    EDGE_ROW = 28u,
    EDGE_ROWS = 2u,
    FUP_DROP_START = 25u,            /* DOA4 0x1e6/0x1e7 apex frame before the cliff fall */
    FUP_DROP_END = 51u,              /* ground impact frame (0x33) in both 0x1e6 and 0x1e7 */
    CHRISTIE = 0x14u,
    CHRISTIE_ROW = 16u,
    GRID = 0x006e0a98u,              /* the working grid: 20-byte rows, the character first */
    MESSAGE_DRAW = 0x000a0b70u,      /* the bottom message bar's draw, a task's */
    MESSAGE_KIND = 0x0067b4b0u,      /* 2: a button legend only, drawn at the back buffer's height - 0x24 */
    LEGEND_ONLY = 2u,
    BACK_BUFFER_HEIGHT = 0x00e65a84u,
    SCENE_CURRENT = 0x00df5dd8u,     /* u8: g_frontend_scene_current, a row of */
    SCENE_TABLE = 0x00df5e08u,       /* g_frontend_scene_table_ptr: 0x20 bytes a scene, its update at +4 */
    SCENE_ROW = 0x20u,
    SELECT_UPDATE = 0x0013c9b0u,     /* frontend_match_update: Character Select */
    LEGEND_DROP = 12u,
    CONDITION_MATCH = 0x00108cb0u,   /* fighter_condition_table_match(table, record, record), cdecl */
    RECORD_VICTIM = 0x36u,           /* 0 for throw attacker, 1 for throw victim (DAT_0087ae66) */
    RECORD_CLASS = 0x37u,            /* the second record's motion class and move */
    RECORD_MOVE = 0x32u,
    FACING_TURN = 0x0010f230u,       /* (side, mode), cdecl: turns a fighter toward the other */
    UNTURNED_MOVE = 0x113u,          /* hers that DOA3 does not turn after a hit: its 0x120 */
    END_MOVE = 0x0010eff0u,          /* fighter_command_to_motion(side), cdecl: the move a move ends in */
    CHARGE_MOVE = 0x116u,            /* her 4P+K charge, which DOA3 ends in its strike */
    CHARGE_STRIKE = 0x117u,
    CONTINUE_LINE = 0x000c6750u,     /* continue_play_loser_line(void), cdecl */
    SFX_QUEUE_PUSH = 0x000fc800u,    /* sfx_queue_push(side, id, flag), cdecl */
    CONTINUE_SUBTITLE_SHOW = 0x000baac0u, /* FUN_000baac0(slot, duration), cdecl */
    MATCH_WINNER = 0x0087d23au,      /* u8: g_match_winner_side */
    CONTINUE_DURATION = 0x008a3814u, /* u32: DAT_008a3814 */
    CONTINUE_SUB_TABLE = 0x006903c8u, /* u32[6]: PTR_DAT_006903c8 for slot 0 */
    CONTINUE_VOICE = 0x8319u,        /* DOA3 0x8299 in her voice.afs */
    CONTINUE_FRAMES = 0xb4u,         /* 180 frames, standard Continue line duration */
    CONTINUE_LANGS = 6u,
    CONTINUE_MAX = 2048u,
    SUBTITLE_BYTES = 5500u,
    SUBTITLE_ROW = 28u,              /* six language pointers, u16 move, u16 flags */
    SUBTITLE_ROWS = 21u,             /* wins, intros (9 + Helena each), second Continue */
    PARTNER_VOICE = 0x000ee420u,     /* partner script op 3 sound/voice handler, cdecl */
    PARTNER_VOICE_SIDE = 0x008a9730u,/* u32: active partner's team side (0 or 1) */
    PARTNER_STATE_0 = 0x008a8c78u,   /* side 0 partner state (+0x56, +0x58 mute flags) */
    PARTNER_STATE_1 = 0x008a8498u,   /* side 1 partner state */
    BATTLE_PHASE = 0x00878394u,      /* u8: 1 = intro, 5 = win */
    SUBTITLE_KIND = 0x008a3ad0u,     /* u32: 0 = intro (0xbabf0), 1 = win (0xba910) */
    WIN_SUBTITLE_MOVE = 0x008a31a8u, /* u16: move checked by 0xbb3d0 against slot 0/1 */
    TAG_INTRO_CHRISTIE = 0xe1u,
    TAG_WIN_CHRISTIE = 0xe2u,
    TAG_INTRO_HELENA = 0x1c1u,
    TAG_WIN_HELENA = 0x1c2u,
    TAG_INTRO_VOICE = 0x830du,       /* Christie's "Who do you think you are?" */
    TAG_WIN_VOICE_CHRISTIE = 0x8300u,/* Christie's "You look pathetic" */
    TAG_WIN_VOICE_HELENA = 0x831du,  /* Helena's "How stupid..." */
    CMD_LIST_JP_WIDTHS = 0x00447914u,/* u32[15]: PTR_PTR_00447914 (Hitomi uses 0) */
    CMD_LIST_PAGES = 0x00447950u,    /* u32[15]: g_command_list_pages (7 pages each) */
    CMD_LIST_COUNTS = 0x0044798cu,   /* u32[15]: g_command_list_counts (7 bytes each) */
    CMD_LIST_TITLES = 0x004479c8u,   /* u32[15]: g_command_list_titles (UTF-16LE) */
    CMD_LIST_SYNC = 0x0028b3a0u,     /* FUN_0028b3a0(side), cdecl: sync Exercise scroll */
    CMD_LIST_MATCH = 0x0028b4c0u,    /* sub_0028B4C0(fighter_record, history), cdecl: Exercise check */
    CMD_LIST_NEXT_TODO = 0x0028b590u,/* FUN_0028b590(character, &page, &index), cdecl */
    CMD_LIST_NEXT = 0x0028b760u,     /* FUN_0028b760(character, &page, &index), cdecl */
    CMD_LIST_INPUT = 0x0028b8f0u,    /* pause_command_list_input(side, pad), cdecl */
    CMD_LIST_EXERCISE_HUD = 0x0028d3c0u, /* FUN_0028d3c0(side), cdecl */
    CMD_LIST_DRAW = 0x0028d580u,     /* pause_command_list_draw(side), cdecl */
    CMD_LIST_EXERCISE_DRAW = 0x0028d960u, /* FUN_0028d960(side), cdecl */
    CMD_LIST_HEADER = 40u,           /* u8 counts[7], u8 0, u32 page_offs[7], u32 title_off */
    CMD_LIST_ENTRY = 48u,
    CMD_LIST_MAX = 32768u,
    MOVE_TEST = 0x0001a5b0u,         /* command_op_own_move_is(state), cdecl: op 0x13 */
    COMMAND_SIDE = 0x007ca98cu,      /* u8: g_command_side */
    PREVIOUS_MOVES = 0x007caa2cu,    /* u16 per side: g_command_previous_move */
    PREVIOUS_MOVE = 0x8000u,         /* on her op 0x13 moves: DOA3's op 0x16 (christie_bank.py) */
    ANTI_AIR_PUNCH_HOLDS = 0x006ac8bcu, /* u16 per character: g_anti_air_punch_hold_moves */
    ANTI_AIR_KICK_HOLDS = 0x006ac8f0u,
    ANTI_AIR_PUNCH_HOLD = 0x17du,    /* hers: DOA3's 0x18a and 0x18e */
    ANTI_AIR_KICK_HOLD = 0x181u,
    BANK_ALLOC = 0x000d8500u,        /* fighter_bank_memory_alloc */
    TIMERS_UPDATE = 0x000e6090u,     /* fighter_timers_update(void), cdecl */
    STAGE_GROUND = 0x00e0d690u,      /* g_stage_ground, passed to stage_floor_height_at (0x146e90) */
    TASKS_SUSPENDED = 0x008783c9u,   /* g_game_tasks_suspended */
    PELVIS_POS = 0x00879410u,        /* float[3] x, y, z per side, 0x200 apart */
    PELVIS_STRIDE = 0x200u,
    AIRBORNE_HEIGHT = 0x008a6cfcu,   /* float[2] pelvis height above floor (DOA3 0x5cbc40), read by 0xe3df0 */
    COMMON_MOTION_DATA = 0x0087cfc4u, /* g_common_motion_data */
    COMMON_SCRIPTS_ID = 1u,          /* anime_cm.bin (common_files_load, 0xd35c0) */
    COMMON_SCRIPTS_ROOM = 0xa000u,   /* 0xd8500 allocates this much for it */
    COMMON_MOTIONS_ID = 2u,          /* comon.mot (common_files_load, 0xd35c0) */
    DISC_COMMON_ROOM = 0x130000u,    /* 0xd8500 allocates this much for it */
    COMMON_ROOM = 0x140000u,         /* christie_bank.COMMON_LIMIT */
    RANDOM = 0xffu,
    GRID_ROWS = 20u,
};

extern void sub_0011E640(void);
extern void sub_00123760(void);
extern void sub_0011B3F0(void); /* frontend_pad_repeat_up(slot, period, delay): reads only */
extern void sub_0011B450(void); /* frontend_pad_repeat_down */
extern void sub_0012F970(void);
extern void sub_00129F00(void);
extern void sub_0012A100(void);
extern void sub_0012EC80(void);
extern void sub_0028A110(void);
extern void sub_0028A8D0(void);
extern void sub_00097C90(void);
extern void sub_00292050(void);
extern void sub_000F35D0(void);
extern void sub_000F4BE0(void);
extern void sub_000F5AD0(void);
extern void sub_000638E0(void);
extern void sub_00292970(void);
extern void sub_000D6F60(void);
extern void sub_0011E410(void);
extern void sub_0011EFF0(void); /* select_get_pick_slot_index(record) */
extern void sub_00137530(void);
extern void sub_00025220(void);
extern void sub_00025450(void);
extern void sub_00025710(void);
extern void sub_00025850(void);
extern void sub_000DC640(void);
extern void sub_000DC100(void);
extern void sub_000DC2D0(void);
extern void sub_000DC4C0(void);
extern void sub_001091B0(void);
extern void sub_0010BA60(void);
extern void sub_0010BEC0(void);
extern void sub_0010EBE0(void);
extern void sub_0002F120(void);
extern void sub_0002F2E0(void);
extern void sub_000E3DF0(void);
extern void sub_000DFBD0(void);
extern void sub_000DCBC0(void);
extern void sub_000D46F0(void);
extern void sub_000D60A0(void);
extern void sub_000FBD60(void);
extern void sub_000FBFF0(void);
extern void sub_002FDC30(void);
extern void sub_00013DF0(void);
extern void sub_000BD240(void);
extern void sub_000149A0(void);
extern void sub_000C1440(void);
extern void sub_002B4A70(void);
extern void sub_00297870(void);
extern void sub_000D50D0(void);
extern void sub_000D3E60(void);
extern void sub_000C4900(void);
extern void sub_00016320(void);
extern void sub_00017E50(void);
extern void sub_000A0B70(void);
extern void sub_00108CB0(void);
extern void sub_0010F230(void);
extern void sub_0001A5B0(void);
extern void sub_0010EFF0(void);
extern void sub_000C6750(void);
extern void sub_000FC800(void);
extern void sub_000BA910(void);
extern void sub_000BAAC0(void);
extern void sub_000BABF0(void);
extern void sub_000EE420(void);
extern void sub_000D8500(void);
extern void sub_000E6090(void);
extern void sub_00146E90(void); /* stage_floor_height_at(ground, x, z) -> ST(0) */
extern void sub_00021420(void); /* save_is_char_0x18_unlocked (Bayman) */
extern void sub_00021430(void); /* save_is_char_0x15_unlocked (Hitomi) */
extern void sub_003352A4(void); /* _rand */
extern void sub_000C3F70(void);
extern void sub_000C48C0(void);
extern void sub_000C7410(void);
extern void sub_000C7770(void);
extern void sub_000C8040(void);
extern void sub_000CA010(void);
extern void sub_000DBCC0(void);
extern void sub_0028B3A0(void);
extern void sub_0028B4C0(void);
extern void sub_0028B590(void);
extern void sub_0028B760(void);
extern void sub_0028B8F0(void);
extern void sub_0028D3C0(void);
extern void sub_0028D580(void);
extern void sub_0028D960(void);

static bool enabled;
static bool press_down; /* the cursor handler's next Down reads as pressed */
static uint32_t grid_mode; /* the mode Character Select was last built for */
static bool extra_slot;    /* it has the third-row cursor after the game's own */
static uint8_t tag_costume; /* her costume in the current Time Attack Tag / Tag Battle ladder */
static char folder[1024];
static unsigned costumes;
static bool faces;
static uint32_t panel_rects, disc_panel_rects; /* group 0x2a's rect table with her rows, and the disc's */
static uint8_t links[MAX_LINKS * LINK_ROW];
static uint32_t link_bytes;
static uint8_t edges[EDGE_ROWS * EDGE_ROW];
static bool edge_throws;
static bool sound_bank;
static bool common_motions; /* comon.mot with the DOA3 motions her reactions play, and room for it */
static bool common_scripts; /* anime_cm.bin with the DOA3 scripts for those motions */
static uint32_t collision_list; /* her rows in runner memory, or 0 */
static uint32_t tag_pose_lists[2][2];
static bool helena_poses;
static uint32_t pose_lists, dummy_actions, rumble_list, launch_rows;
static uint32_t pose_cameras;   /* her win camera rows in runner memory, or 0 */
static uint32_t move_cameras;   /* her throw/hold camera rows in runner memory, or 0 */
static uint32_t tag_throws;     /* her generic tag throw row list in runner memory, or 0 */
static uint32_t disc_tables[CAMERA_TABLES][2]; /* the disc's (count, table) of scripts and streams */
static uint32_t her_tables[CAMERA_TABLES];    /* those tables with her scripts/streams after, or 0 */
static uint32_t her_camera_added[CAMERA_TABLES];
static bool preview_cameras;                  /* her two Character Select scripts are in her_tables */
static uint16_t voice_sectors[MAX_VOICES]; /* per entry of her voice.afs */
static uint32_t voice_count;
static uint32_t voice_partition; /* its table in runner memory, or 0 */
static int voice_entry = -1;     /* her entry while adx_voice_play runs for it */
static uint32_t continue_subs[CONTINUE_LANGS];
static bool has_continue_subs;
static uint32_t pose_subs[2], helena_subs[2], alternate_continue;
static uint32_t cmd_list_pages, cmd_list_counts, cmd_list_title;
static bool has_command_list;
static const char VOICE_GUEST_PATH[] = "d:\\christie\\voice.afs";
static const char VOICE_DISC_PATH[] = "christie\\voice.afs"; /* as the file layer compares it */

/* An id's file in the folder and the room its buffer has; false for the disc's ids. */
static bool file_of(uint16_t id, char *path, size_t size, uint32_t *room)
{
    static const char *const bank[4] = {"christie.bin", "christie.mot", "m_christie.mot", "c_christie.mot"};
    if (id >= FIRST_ID && id < FIRST_ID + 4u) {
        snprintf(path, size, "%s/%s", folder, bank[id - FIRST_ID]);
        *room = id == FIRST_ID ? BIN_ROOM : MOT_ROOM;
        return true;
    }
    if (id == COMMON_SCRIPTS_ID) {
        snprintf(path, size, "%s/anime_cm.bin", folder);
        *room = COMMON_SCRIPTS_ROOM;
        return true;
    }
    if (id == HELENA_BIN_ID || id == HELENA_MOT_ID) {
        snprintf(path, size, "%s/helena.%s", folder, id == HELENA_BIN_ID ? "bin" : "mot");
        *room = id == HELENA_BIN_ID ? BIN_ROOM : 0x120000u;
        return true;
    }
    if (id == COMMON_MOTIONS_ID) {
        snprintf(path, size, "%s/comon.mot", folder);
        *room = COMMON_ROOM;
        return true;
    }
    if (id == SOUND_BANK_ID) {
        snprintf(path, size, "%s/voice_go.wva", folder);
        *room = SOUND_ROOM;
        return true;
    }
    if (id < FIRST_COSTUME_ID || id >= FIRST_COSTUME_ID + 2u * MAX_COSTUMES) return false;
    const unsigned part = id - FIRST_COSTUME_ID;
    snprintf(path, size, "%s/cos%02u.%s", folder, part / 2u, part % 2u == 0u ? "xpr" : "cat");
    *room = part % 2u == 0u ? XPR_ROOM : CAT_ROOM;
    return true;
}

/* The file's size if it is there and fits its room, else 0. */
static uint32_t file_size(uint16_t id)
{
    char path[1100];
    uint32_t room;
    if (!file_of(id, path, sizeof path, &room)) return 0u;
    FILE *file = fopen(path, "rb");
    if (file == NULL) return 0u;
    const long size = fseek(file, 0, SEEK_END) == 0 ? ftell(file) : 0;
    fclose(file);
    return size > 0 && (uint32_t)size <= room ? (uint32_t)size : 0u;
}

/* Her voice.afs's sector count per entry, which must follow each other from
   sector 1 as ADXF counts them; 0 entries, and her lines stay silent, otherwise. */
static uint32_t read_voices(const char *path)
{
    uint32_t head[2 + 2u * MAX_VOICES];
    FILE *file = fopen(path, "rb");
    const size_t words = file != NULL ? fread(head, 4u, sizeof head / 4u, file) : 0u;
    if (file != NULL) fclose(file);
    if (words < 2u || memcmp(head, "AFS", 4u) != 0 || head[1] == 0u || head[1] > MAX_VOICES ||
        words < 2u + 2u * head[1])
        return 0u;
    uint32_t at = VOICE_SECTOR;
    for (uint32_t i = 0u; i < head[1]; ++i) {
        const uint32_t sectors = (head[3u + 2u * i] + VOICE_SECTOR - 1u) / VOICE_SECTOR;
        if (head[2u + 2u * i] != at || sectors == 0u || sectors > 0xffffu) return 0u;
        voice_sectors[i] = (uint16_t)sectors;
        at += sectors * VOICE_SECTOR;
    }
    return head[1];
}

bool recomp_christie_install(const char *files)
{
    costumes = 0u;
    if (files == NULL || snprintf(folder, sizeof folder, "%s", files) >= (int)sizeof folder) return false;
    for (uint16_t id = FIRST_ID; id < FIRST_ID + 4u; ++id)
        if (file_size(id) == 0u) return false;
    while (costumes < MAX_COSTUMES && file_size((uint16_t)(FIRST_COSTUME_ID + 2u * costumes)) != 0u &&
        file_size((uint16_t)(FIRST_COSTUME_ID + 2u * costumes + 1u)) != 0u)
        ++costumes;
    if (costumes != 0u) fprintf(stderr, "recomp christie: %u costumes in %s\n", costumes, folder);
    char path[1100];
    snprintf(path, sizeof path, "%s/links.bin", folder);
    FILE *file = fopen(path, "rb");
    link_bytes = file != NULL ? (uint32_t)fread(links, 1u, sizeof links, file) : 0u;
    if (file != NULL) fclose(file);
    if (link_bytes % LINK_ROW != 0u) link_bytes = 0u;
    snprintf(path, sizeof path, "%s/edges.bin", folder);
    file = fopen(path, "rb");
    const size_t edge_size = file != NULL ? fread(edges, 1u, sizeof edges, file) : 0u;
    const bool edge_extra = file != NULL && fgetc(file) != EOF;
    if (file != NULL) fclose(file);
    edge_throws = edge_size == sizeof edges && !edge_extra;
    sound_bank = file_size(SOUND_BANK_ID) != 0u; /* an older import has none: she keeps the disc's */
    common_motions = file_size(COMMON_MOTIONS_ID) != 0u; /* nor its own common motions */
    common_scripts = common_motions && file_size(COMMON_SCRIPTS_ID) != 0u; /* nor their scripts */
    snprintf(path, sizeof path, "%s/voice.afs", folder);
    voice_count = costumes != 0u ? read_voices(path) : 0u;
    recomp_kernel_file_alias(VOICE_DISC_PATH, voice_count != 0u ? path : NULL);
    return costumes != 0u; /* an older import has no links.bin: her throws stay unlinked */
}

void recomp_christie_set_enabled(bool on) { enabled = on && costumes != 0u; }

bool recomp_christie_enabled(void) { return enabled; }

bool recomp_christie_tag_costume(uint8_t character, uint8_t *costume)
{
    if (!enabled || character != CHRISTIE) return false;
    if (costume != NULL) *costume = tag_costume;
    return true;
}

uint64_t recomp_christie_digest(void)
{
    static const char *const names[] = {"christie.bin", "christie.mot", "m_christie.mot", "c_christie.mot",
        "voice_go.wva", "voice.afs", "links.bin", "edges.bin", "collisions.bin", "cameras.bin", "face0.argb",
        "face1.argb", "comon.mot", "anime_cm.bin", "continue.bin", "throw_cameras.bin", "command_list.bin",
        "launches.bin", "dummy.bin", "poses.bin", "rumble.bin", "helena.bin", "helena.mot", "subtitles.bin"};
    if (costumes == 0u) return 0u;
    uint64_t hash = 0xcbf29ce484222325ull;
    char path[1100], name[32];
    uint8_t buffer[32768];
    for (unsigned i = 0u; i < sizeof names / sizeof names[0] + 2u * costumes; ++i) {
        const unsigned costume = i - (unsigned)(sizeof names / sizeof names[0]);
        if (i < sizeof names / sizeof names[0]) snprintf(name, sizeof name, "%s", names[i]);
        else snprintf(name, sizeof name, "cos%02u.%s", costume / 2u, costume % 2u == 0u ? "xpr" : "cat");
        snprintf(path, sizeof path, "%s/%s", folder, name);
        FILE *file = fopen(path, "rb");
        for (const char *c = name; *c != '\0'; ++c) hash = (hash ^ (uint8_t)*c) * 0x100000001b3ull;
        if (file == NULL) continue; /* an older import lacks some: a different digest */
        size_t got;
        while ((got = fread(buffer, 1u, sizeof buffer, file)) != 0u)
            for (size_t k = 0u; k < got; ++k) hash = (hash ^ buffer[k]) * 0x100000001b3ull;
        fclose(file);
    }
    return hash;
}

static uint16_t get_u16(uint32_t address)
{
    uint16_t value;
    memcpy(&value, recomp_memory(address, 2u), sizeof value);
    return value;
}

static void put_u16(uint32_t address, uint16_t value)
{
    memcpy(recomp_memory(address, 2u), &value, sizeof value);
}

/* Her knock-back rows with their end row, in runner memory; 0 without collisions.bin. */
static uint32_t install_collisions(void)
{
    static uint8_t rows[MAX_COLLISIONS * COLLISION_ROW];
    char path[1100];
    snprintf(path, sizeof path, "%s/collisions.bin", folder);
    FILE *file = fopen(path, "rb");
    const size_t size = file != NULL ? fread(rows, 1u, sizeof rows, file) : 0u;
    if (file != NULL) fclose(file);
    if (size == 0u || size % COLLISION_ROW != 0u) return 0u; /* an older import: her hits knock no one through */
    const uint32_t list = recomp_runner_alloc((uint32_t)size + COLLISION_ROW, 4u);
    if (list == 0u) return 0u;
    memcpy(recomp_memory(list, size), rows, size);
    memset(recomp_memory(list + (uint32_t)size, COLLISION_ROW), 0, COLLISION_ROW);
    put_u16(list + (uint32_t)size, 0xffffu);
    return list;
}

/* The win camera rows every fighter's list starts with (mode 0xb, 0x78),
   then the end row (state 2). Not another fighter's list: its later rows
   are that fighter's own moves, which hers would set off mid-fight. */
static uint32_t install_pose_cameras(void)
{
    const uint32_t size = (WINS + 1u) * POSE_ROW;
    const uint32_t list = recomp_runner_alloc(size, 4u);
    if (list == 0u) return 0u;
    memset(recomp_memory(list, size), 0, size);
    for (uint32_t i = 0u; i < WINS; ++i) { /* {state 0, move, distance 0, stage -1, -1, mode, script -1, 0x78, 0} */
        const uint32_t row = list + i * POSE_ROW;
        put_u16(row + 2u, (uint16_t)(FIRST_WIN + i));
        *recomp_memory_u32(row + 8u) = 0xffffffffu;
        put_u16(row + 12u, 0x0bu);
        put_u16(row + 14u, 0xffffu);
        put_u16(row + 16u, 0x78u);
    }
    put_u16(list + WINS * POSE_ROW, 2u);                       /* the end row: state 2, distance 1.0 */
    *recomp_memory_u32(list + WINS * POSE_ROW + 4u) = 0x3f800000u;
    return list;
}

/* Links one of her scripts, at script in runner memory, to its own streams:
   each channel's table gets an entry (stream) for the stream the script
   carries, and its SCRIPT_LINK ops name that entry. False if malformed. */
static bool link_streams(uint32_t script, uint32_t size, uint32_t stream)
{
    uint32_t x = 0u, op = 0u, words = 0u;
    for (; x + 4u <= size && op != STREAMS; x += 4u * (words != 0u ? words : 1u)) {
        op = *(const uint16_t *)(const void *)recomp_memory(script + x, 2u);
        words = *(const uint16_t *)(const void *)recomp_memory(script + x + 2u, 2u);
        if (op == SCRIPT_LINK) {
            const uint32_t channel = *recomp_memory_u32(script + x + 4u);
            if (words != 3u || channel >= CAMERA_TABLES - 1u) return false;
            *recomp_memory_u32(script + x + 8u) = disc_tables[1u + channel][0] + stream;
        }
    }
    for (uint32_t channel = 0u; channel < CAMERA_TABLES - 1u; ++channel) {
        /* Streams may be padded apart; an empty op never advances its stream. */
        while (x + 4u <= size && *recomp_memory_u32(script + x) == 0u) x += 4u;
        if (x + 4u > size) return false;
        *recomp_memory_u32(her_tables[1u + channel] + (disc_tables[1u + channel][0] + stream) * 4u) = script + x;
        do {
            if (x + 4u > size) return false;
            op = *(const uint16_t *)(const void *)recomp_memory(script + x, 2u);
            words = *(const uint16_t *)(const void *)recomp_memory(script + x + 2u, 2u);
            x += 4u * (words != 0u ? words : 1u);
        } while (op != STREAM_END);
    }
    return true;
}

/* Rewrites a throw camera script's relative alt-script and stream indices into
   runner-memory table indices, starting at base_scr and base_st[0..3]. */
static bool link_throw_script(uint32_t payload, uint32_t payload_size, uint32_t start,
    uint32_t nscr, const uint32_t nst[4], uint32_t base_scr, const uint32_t base_st[4])
{
    uint32_t x = start, op = 0u;
    while (x + 4u <= payload_size) {
        op = *(const uint16_t *)(const void *)recomp_memory(payload + x, 2u);
        const uint32_t words = *(const uint16_t *)(const void *)recomp_memory(payload + x + 2u, 2u);
        if (words == 0u || x + 4u * words > payload_size) return false;
        if (op == SCRIPT_ALT) {
            const uint32_t alt = *recomp_memory_u32(payload + x + 8u);
            if (words != 3u || alt >= nscr) return false;
            *recomp_memory_u32(payload + x + 8u) = base_scr + alt;
        } else if (op == SCRIPT_LINK) {
            const uint32_t ch = *recomp_memory_u32(payload + x + 4u);
            const uint32_t st = *recomp_memory_u32(payload + x + 8u);
            if (words != 3u || ch >= CAMERA_TABLES - 1u || st >= nst[ch]) return false;
            *recomp_memory_u32(payload + x + 8u) = base_st[ch] + st;
        }
        x += 4u * words;
        if (op == STREAMS) return true;
    }
    return false;
}

/* When edges.bin is present, Christie has no DOA3 slope-throw camera rows of
   her own. Clone DOA2U's built-in stage-specific rows from Tina (0x168 -> e1,
   91f vs Tina's 100f cut at 94f) and Jann Lee (0x144 -> e2, 72f vs Jann's 84f
   cut at 65f; Tina's 0x16a fills the remaining stages Jann lacks). Keep only
   the first (Camera A, above-slope chase) row per (move, stage, area) because
   DOA2U's second (Camera B, bottom-of-slope) row is calibrated to the donor's
   smaller place distance and sits behind the snow crest for Christie's e1/e2.
   Script ids stay in DOA2U's built-in range (not rebased by base_scr). */
static uint32_t collect_slope_cameras(uint8_t *dst, uint32_t cap)
{
    if (!edge_throws) return 0u;
    uint16_t e1, e2;
    memcpy(&e1, edges + 4u, 2u);
    memcpy(&e2, edges + 28u + 4u, 2u);
    const struct { uint32_t donor; uint16_t src; uint16_t dst; bool skip_any; } passes[] = {
        {TINA, TINA_EDGE1, e1, false},
        {JANN, JANN_EDGE2, e2, true},
        {TINA, TINA_EDGE2, e2, false},
    };
    uint32_t count = 0u;
    for (size_t pass = 0u; pass < sizeof passes / sizeof passes[0]; ++pass) {
        const uint32_t table = *recomp_memory_u32(MOVE_CAMERAS + 4u * passes[pass].donor);
        if (table == 0u) continue;
        for (uint32_t p = table; ; p += POSE_ROW) {
            int16_t state, stage, area;
            uint16_t move;
            memcpy(&state, recomp_memory(p, 2u), 2u);
            if (state >= 2) break;
            memcpy(&move, recomp_memory(p + 2u, 2u), 2u);
            memcpy(&stage, recomp_memory(p + 8u, 2u), 2u);
            if (move != passes[pass].src || (passes[pass].skip_any && stage < 0)) continue;
            memcpy(&area, recomp_memory(p + 10u, 2u), 2u);
            bool seen = false;
            for (uint32_t j = 0u; j < count; ++j) {
                uint16_t jm;
                int16_t js, ja;
                memcpy(&jm, dst + j * POSE_ROW + 2u, 2u);
                memcpy(&js, dst + j * POSE_ROW + 8u, 2u);
                memcpy(&ja, dst + j * POSE_ROW + 10u, 2u);
                if (jm == passes[pass].dst && js == stage && ja == area) { seen = true; break; }
            }
            if (seen) continue;
            if (count >= cap) break;
            memcpy(dst + count * POSE_ROW, recomp_memory(p, POSE_ROW), POSE_ROW);
            memcpy(dst + count * POSE_ROW + 2u, &passes[pass].dst, 2u);
            ++count;
        }
    }
    return count;
}

/* Christie's DOA4 slope-ride (0x1ae) surfs upright on the opponent and starts
   further back (place 1.75 / 2.80) than Tina/Jann's crouched slides. Lift the
   cloned slope-chase camera eye and look-at target from the slope cut onward. */
static const float SLOPE_TGT_LIFT = 0.80f;
static const float SLOPE_EYE_LIFT = 0.40f;

static uint32_t measure_camera_stream(uint32_t addr, uint32_t *cut_t)
{
    if (addr == 0u) return 0u;
    uint32_t x = 0u, t = 0u, found = 0u;
    for (uint32_t n = 0u; n < 512u; ++n) {
        const uint16_t op = *(const uint16_t *)(const void *)recomp_memory(addr + x, 2u);
        const uint16_t words = *(const uint16_t *)(const void *)recomp_memory(addr + x + 2u, 2u);
        if (words == 0u) return 0u;
        if (op == 8u && words >= 2u) t += *recomp_memory_u32(addr + x + 4u);
        else if (op == 2u && t > 0u && found == 0u) found = t;
        x += 4u * (uint32_t)words;
        if (op == STREAM_END) {
            if (cut_t != NULL) *cut_t = found;
            return x;
        }
    }
    return 0u;
}

static void raise_camera_stream_y(uint32_t addr, uint32_t size, uint32_t cut_t, float dy)
{
    uint32_t x = 0u, t = 0u;
    while (x + 4u <= size) {
        const uint16_t op = *(const uint16_t *)(const void *)recomp_memory(addr + x, 2u);
        const uint16_t words = *(const uint16_t *)(const void *)recomp_memory(addr + x + 2u, 2u);
        if (words == 0u || x + 4u * (uint32_t)words > size) break;
        if (op == 8u && words >= 2u) {
            t += *recomp_memory_u32(addr + x + 4u);
        } else if (t >= cut_t) {
            uint32_t pts = 0u;
            if (op == 2u && words == 9u) pts = 2u;
            else if (op == 5u && words == 6u) pts = 1u;
            else if (op == 3u && words == 15u) pts = 4u;
            for (uint32_t k = 0u; k < pts; ++k) {
                float y;
                const uint32_t at = addr + x + 16u + 12u * k;
                memcpy(&y, recomp_memory(at, 4u), 4u);
                y += dy;
                memcpy(recomp_memory(at, 4u), &y, 4u);
            }
        }
        x += 4u * (uint32_t)words;
        if (op == STREAM_END) break;
    }
}

static uint32_t measure_slope_script(uint32_t addr, uint32_t *alt_out, uint32_t *ch0_out, uint32_t *ch1_out)
{
    if (addr == 0u) return 0u;
    uint32_t x = 0u, alt = UINT32_MAX, ch0 = UINT32_MAX, ch1 = UINT32_MAX;
    for (uint32_t n = 0u; n < 64u; ++n) {
        const uint16_t op = *(const uint16_t *)(const void *)recomp_memory(addr + x, 2u);
        const uint16_t words = *(const uint16_t *)(const void *)recomp_memory(addr + x + 2u, 2u);
        if (words == 0u) return 0u;
        if (op == SCRIPT_ALT && words == 3u) alt = *recomp_memory_u32(addr + x + 8u);
        else if (op == SCRIPT_LINK && words == 3u) {
            const uint32_t ch = *recomp_memory_u32(addr + x + 4u);
            const uint32_t st = *recomp_memory_u32(addr + x + 8u);
            if (ch == 0u) ch0 = st;
            else if (ch == 1u) ch1 = st;
        }
        x += 4u * (uint32_t)words;
        if (op == STREAMS) {
            if (alt_out != NULL) *alt_out = alt;
            if (ch0_out != NULL) *ch0_out = ch0;
            if (ch1_out != NULL) *ch1_out = ch1;
            return x;
        }
    }
    return 0u;
}

/* The camera script table and its channels' stream tables, extended with her
   Character Select preview scripts (cameras.bin), DOA3 throw/hold camera
   scripts/streams/rows (throw_cameras.bin), and lifted DOA2U slope-chase
   scripts when edges.bin is present. */
static bool install_cameras(void)
{
    static uint8_t scripts[ON_SCRIPT_SIZE + PICKED_SCRIPT_SIZE];
    static uint8_t throw_blob[THROW_CAMERA_MAX];
    static uint8_t slope_rows[SLOPE_CAMERA_CAP * POSE_ROW];
    struct slope_clone {
        uint32_t orig_scr, orig_alt, orig_ch0, orig_ch1;
        uint32_t scr_size, ch0_size, ch1_size, cut_t;
    } slope_clones[SLOPE_SCRIPT_CAP];
    char path[1100];
    snprintf(path, sizeof path, "%s/cameras.bin", folder);
    FILE *file = fopen(path, "rb");
    bool has_preview = file != NULL && fread(scripts, 1u, sizeof scripts, file) == sizeof scripts;
    if (file != NULL) fclose(file);

    snprintf(path, sizeof path, "%s/throw_cameras.bin", folder);
    file = fopen(path, "rb");
    const size_t throw_size = file != NULL ? fread(throw_blob, 1u, sizeof throw_blob, file) : 0u;
    if (file != NULL) fclose(file);
    bool has_throw = false;
    uint32_t hdr[6] = {0}, rows_off = 0u, offs_off = 0u, payload_off = 0u, payload_size = 0u;
    if (throw_size >= THROW_CAMERA_HEADER && throw_size < sizeof throw_blob) {
        memcpy(hdr, throw_blob, sizeof hdr);
        bool ok = hdr[0] > 0u && hdr[0] <= THROW_CAMERA_LIMIT && hdr[1] <= THROW_CAMERA_LIMIT;
        uint32_t total_offs = hdr[1];
        for (uint32_t ch = 0u; ch < 4u; ++ch) {
            ok = ok && hdr[2u + ch] <= THROW_CAMERA_LIMIT;
            total_offs += hdr[2u + ch];
        }
        rows_off = THROW_CAMERA_HEADER;
        offs_off = rows_off + hdr[0] * POSE_ROW;
        payload_off = offs_off + total_offs * 4u;
        if (ok && payload_off <= throw_size) {
            payload_size = (uint32_t)throw_size - payload_off;
            ok = (payload_size & 3u) == 0u;
            for (uint32_t k = 0u; ok && k < total_offs; ++k) {
                uint32_t off;
                memcpy(&off, throw_blob + offs_off + k * 4u, 4u);
                ok = (off & 3u) == 0u && off + 4u <= payload_size;
            }
            has_throw = ok;
        }
    }
    const uint32_t slope_count = collect_slope_cameras(slope_rows, SLOPE_CAMERA_CAP);
    if (!has_preview && !has_throw && slope_count == 0u) return false;

    /* Discover unique built-in slope scripts (plus their SCRIPT_ALT mirrors) that
       exist in the disc's camera tables so we can clone and raise their slope chase. */
    uint32_t slope_scr_count = 0u;
    const uint32_t disc_scr_n = *recomp_memory_u32(CAMERA_SCRIPT_COUNT);
    const uint32_t disc_scr_tbl = *recomp_memory_u32(CAMERA_SCRIPTS);
    const uint32_t disc_ch0_n = *recomp_memory_u32(CAMERA_SCRIPT_COUNT + 8u);
    const uint32_t disc_ch0_tbl = *recomp_memory_u32(CAMERA_SCRIPTS + 8u);
    const uint32_t disc_ch1_n = *recomp_memory_u32(CAMERA_SCRIPT_COUNT + 16u);
    const uint32_t disc_ch1_tbl = *recomp_memory_u32(CAMERA_SCRIPTS + 16u);
    for (uint32_t pass = 0u; pass < 2u && disc_scr_tbl != 0u && disc_ch0_tbl != 0u && disc_ch1_tbl != 0u; ++pass) {
        const uint32_t lim = pass == 0u ? slope_count : slope_scr_count;
        for (uint32_t i = 0u; i < lim && slope_scr_count < SLOPE_SCRIPT_CAP; ++i) {
            uint32_t sid;
            if (pass == 0u) {
                uint16_t mode, scr;
                memcpy(&mode, slope_rows + i * POSE_ROW + 12u, 2u);
                memcpy(&scr, slope_rows + i * POSE_ROW + 14u, 2u);
                if (mode != 3u) continue;
                sid = scr;
            } else {
                sid = slope_clones[i].orig_alt;
            }
            if (sid >= disc_scr_n) continue;
            bool dup = false;
            for (uint32_t j = 0u; j < slope_scr_count; ++j)
                if (slope_clones[j].orig_scr == sid) { dup = true; break; }
            if (dup) continue;
            const uint32_t sp = *recomp_memory_u32(disc_scr_tbl + sid * 4u);
            uint32_t alt = UINT32_MAX, ch0 = UINT32_MAX, ch1 = UINT32_MAX, cut_t = 0u;
            const uint32_t sn = measure_slope_script(sp, &alt, &ch0, &ch1);
            if (sn == 0u || ch0 >= disc_ch0_n || ch1 >= disc_ch1_n) continue;
            const uint32_t n0 = measure_camera_stream(*recomp_memory_u32(disc_ch0_tbl + ch0 * 4u), NULL);
            const uint32_t n1 = measure_camera_stream(*recomp_memory_u32(disc_ch1_tbl + ch1 * 4u), &cut_t);
            if (n0 == 0u || n1 == 0u || cut_t == 0u) continue;
            slope_clones[slope_scr_count++] = (struct slope_clone){sid, alt, ch0, ch1, sn, n0, n1, cut_t};
        }
    }

    const uint32_t preview_count = has_preview ? 2u : 0u;
    if (has_preview || has_throw || slope_scr_count > 0u) {
        for (uint32_t t = 0u; t < CAMERA_TABLES; ++t) {
            const uint32_t add = preview_count + (has_throw ? hdr[1u + t] : 0u) + (t < 3u ? slope_scr_count : 0u);
            const uint32_t count = *recomp_memory_u32(CAMERA_SCRIPT_COUNT + 8u * t);
            const uint32_t table = *recomp_memory_u32(CAMERA_SCRIPTS + 8u * t);
            disc_tables[t][0] = count;
            disc_tables[t][1] = table;
            her_camera_added[t] = preview_count;
            her_tables[t] = recomp_runner_alloc((count + add) * 4u, 4u);
            if (her_tables[t] == 0u) return false;
            memcpy(recomp_memory(her_tables[t], count * 4u), recomp_memory(table, count * 4u), count * 4u);
        }
    }

    if (has_preview) {
        const uint32_t copy = recomp_runner_alloc((uint32_t)sizeof scripts, 4u);
        if (copy == 0u) return false;
        memcpy(recomp_memory(copy, sizeof scripts), scripts, sizeof scripts);
        *recomp_memory_u32(her_tables[0] + disc_tables[0][0] * 4u) = copy;
        *recomp_memory_u32(her_tables[0] + (disc_tables[0][0] + 1u) * 4u) = copy + ON_SCRIPT_SIZE;
        if (!link_streams(copy, ON_SCRIPT_SIZE, 0u) || !link_streams(copy + ON_SCRIPT_SIZE, PICKED_SCRIPT_SIZE, 1u))
            return false;
        preview_cameras = true;
    }

    uint32_t base_scr = 0u;
    if (has_throw) {
        base_scr = disc_tables[0][0] + preview_count;
        uint32_t base_st[4];
        for (uint32_t ch = 0u; ch < 4u; ++ch) base_st[ch] = disc_tables[1u + ch][0] + preview_count;
        if (base_scr + hdr[1] > 0x7fffu) return preview_cameras;
        const uint32_t payload = payload_size != 0u ? recomp_runner_alloc(payload_size, 4u) : 0u;
        if (payload_size != 0u && payload == 0u) return preview_cameras;
        if (payload_size != 0u) memcpy(recomp_memory(payload, payload_size), throw_blob + payload_off, payload_size);
        uint32_t k = 0u;
        for (uint32_t i = 0u; i < hdr[1]; ++i, ++k) {
            uint32_t off;
            memcpy(&off, throw_blob + offs_off + k * 4u, 4u);
            *recomp_memory_u32(her_tables[0] + (base_scr + i) * 4u) = payload + off;
        }
        for (uint32_t ch = 0u; ch < 4u; ++ch) {
            for (uint32_t i = 0u; i < hdr[2u + ch]; ++i, ++k) {
                uint32_t off;
                memcpy(&off, throw_blob + offs_off + k * 4u, 4u);
                *recomp_memory_u32(her_tables[1u + ch] + (base_st[ch] + i) * 4u) = payload + off;
            }
        }
        for (uint32_t i = 0u; i < hdr[1]; ++i) {
            uint32_t off;
            memcpy(&off, throw_blob + offs_off + i * 4u, 4u);
            if (!link_throw_script(payload, payload_size, off, hdr[1], hdr + 2, base_scr, base_st))
                return preview_cameras;
        }
    }
    uint32_t slope_cloned = 0u;
    if (slope_scr_count > 0u) {
        const uint32_t s_base_scr = disc_tables[0][0] + preview_count + (has_throw ? hdr[1] : 0u);
        const uint32_t s_base_ch0 = disc_tables[1][0] + preview_count + (has_throw ? hdr[2] : 0u);
        const uint32_t s_base_ch1 = disc_tables[2][0] + preview_count + (has_throw ? hdr[3] : 0u);
        uint32_t bytes = 0u;
        for (uint32_t i = 0u; i < slope_scr_count; ++i)
            bytes += slope_clones[i].scr_size + slope_clones[i].ch0_size + slope_clones[i].ch1_size;
        const uint32_t buf = s_base_scr + slope_scr_count <= 0x7fffu ? recomp_runner_alloc(bytes, 4u) : 0u;
        if (buf != 0u) {
            uint32_t cur = buf;
            for (uint32_t i = 0u; i < slope_scr_count; ++i) {
                const struct slope_clone *c = &slope_clones[i];
                const uint32_t sp = *recomp_memory_u32(disc_tables[0][1] + c->orig_scr * 4u);
                const uint32_t p0 = *recomp_memory_u32(disc_tables[1][1] + c->orig_ch0 * 4u);
                const uint32_t p1 = *recomp_memory_u32(disc_tables[2][1] + c->orig_ch1 * 4u);
                const uint32_t dst_sp = cur; cur += c->scr_size;
                const uint32_t dst_p0 = cur; cur += c->ch0_size;
                const uint32_t dst_p1 = cur; cur += c->ch1_size;
                memcpy(recomp_memory(dst_sp, c->scr_size), recomp_memory(sp, c->scr_size), c->scr_size);
                memcpy(recomp_memory(dst_p0, c->ch0_size), recomp_memory(p0, c->ch0_size), c->ch0_size);
                memcpy(recomp_memory(dst_p1, c->ch1_size), recomp_memory(p1, c->ch1_size), c->ch1_size);
                raise_camera_stream_y(dst_p0, c->ch0_size, c->cut_t, SLOPE_TGT_LIFT);
                raise_camera_stream_y(dst_p1, c->ch1_size, c->cut_t, SLOPE_EYE_LIFT);
                for (uint32_t x = 0u; x + 4u <= c->scr_size; ) {
                    const uint16_t op = *(const uint16_t *)(const void *)recomp_memory(dst_sp + x, 2u);
                    const uint16_t words = *(const uint16_t *)(const void *)recomp_memory(dst_sp + x + 2u, 2u);
                    if (op == SCRIPT_ALT && words == 3u) {
                        for (uint32_t j = 0u; j < slope_scr_count; ++j)
                            if (slope_clones[j].orig_scr == c->orig_alt) {
                                *recomp_memory_u32(dst_sp + x + 8u) = s_base_scr + j;
                                break;
                            }
                    } else if (op == SCRIPT_LINK && words == 3u) {
                        const uint32_t ch = *recomp_memory_u32(dst_sp + x + 4u);
                        if (ch == 0u) *recomp_memory_u32(dst_sp + x + 8u) = s_base_ch0 + i;
                        else if (ch == 1u) *recomp_memory_u32(dst_sp + x + 8u) = s_base_ch1 + i;
                    }
                    x += 4u * (uint32_t)words;
                    if (op == STREAMS) break;
                }
                *recomp_memory_u32(her_tables[0] + (s_base_scr + i) * 4u) = dst_sp;
                *recomp_memory_u32(her_tables[1] + (s_base_ch0 + i) * 4u) = dst_p0;
                *recomp_memory_u32(her_tables[2] + (s_base_ch1 + i) * 4u) = dst_p1;
            }
            for (uint32_t r = 0u; r < slope_count; ++r) {
                uint16_t mode, scr;
                memcpy(&mode, slope_rows + r * POSE_ROW + 12u, 2u);
                memcpy(&scr, slope_rows + r * POSE_ROW + 14u, 2u);
                if (mode != 3u) continue;
                for (uint32_t j = 0u; j < slope_scr_count; ++j)
                    if (slope_clones[j].orig_scr == scr) {
                        const uint16_t mapped = (uint16_t)(s_base_scr + j);
                        memcpy(slope_rows + r * POSE_ROW + 14u, &mapped, 2u);
                        break;
                    }
            }
            slope_cloned = slope_scr_count;
        }
    }
    if (has_throw || slope_count > 0u) {
        const uint32_t base_rows = has_throw ? hdr[0] : 0u;
        const uint32_t total_rows = base_rows + slope_count;
        const uint32_t list_size = (total_rows + 1u) * POSE_ROW;
        const uint32_t list = recomp_runner_alloc(list_size, 4u);
        if (list == 0u) return preview_cameras;
        if (base_rows > 0u) {
            memcpy(recomp_memory(list, base_rows * POSE_ROW), throw_blob + rows_off, base_rows * POSE_ROW);
            for (uint32_t i = 0u; i < base_rows; ++i) {
                const uint32_t row = list + i * POSE_ROW;
                const uint16_t mode = *(const uint16_t *)(const void *)recomp_memory(row + 12u, 2u);
                if (mode == 3u) {
                    const uint16_t rel = *(const uint16_t *)(const void *)recomp_memory(row + 14u, 2u);
                    if (rel >= hdr[1]) return preview_cameras;
                    put_u16(row + 14u, (uint16_t)(base_scr + rel));
                }
            }
        }
        if (slope_count > 0u)
            memcpy(recomp_memory(list + base_rows * POSE_ROW, slope_count * POSE_ROW),
                   slope_rows, slope_count * POSE_ROW);
        memset(recomp_memory(list + total_rows * POSE_ROW, POSE_ROW), 0, POSE_ROW);
        put_u16(list + total_rows * POSE_ROW, 2u);
        *recomp_memory_u32(list + total_rows * POSE_ROW + 4u) = 0x3f800000u;
        move_cameras = list;
        if (has_throw)
            for (uint32_t t = 0u; t < CAMERA_TABLES; ++t) her_camera_added[t] += hdr[1u + t];
        for (uint32_t t = 0u; t < 3u; ++t) her_camera_added[t] += slope_cloned;
    }
    return preview_cameras || move_cameras != 0u;
}

/* Group 0x2a's rect table with two more rows, her face in spvs.xpr's
   textures 11 and 14, for the two face sets. */
static uint32_t install_panel_rects(void)
{
    disc_panel_rects = *recomp_memory_u32(SPRITE_GROUPS + PANEL_GROUP * 4u);
    const uint32_t size = PANEL_ROWS * SPRITE_ROW;
    const uint32_t table = recomp_runner_alloc(size + 2u * SPRITE_ROW, 4u);
    if (table == 0u || disc_panel_rects == 0u) return 0u;
    memcpy(recomp_memory(table, size), recomp_memory(disc_panel_rects, size), size);
    for (uint32_t set = 0u; set < 2u; ++set) {
        const uint32_t row = table + size + set * SPRITE_ROW;
        memset(recomp_memory(row, SPRITE_ROW), 0, SPRITE_ROW);
        put_u16(row + 4u, 80u);                   /* {0, 0, 80, 48}: the first cell */
        put_u16(row + 6u, 48u);
        put_u16(row + 8u, set == 0u ? 11u : 14u);
        put_u16(row + 10u, PANEL_GROUP);          /* the row's own group: its textures */
    }
    return table;
}

/* Partition HER_PARTITION's table in runner memory, as adxf_load_partition
   (0x2fb930) leaves one: the entry count at +8, 16-bit sizes (+0xf 0), the
   file name at +0x10, the first sector at +0x118 and each entry's sectors. */
static uint32_t install_voice_partition(void)
{
    if (voice_count == 0u) return 0u;
    const uint32_t size = PARTITION_SIZE + 2u * voice_count;
    const uint32_t table = recomp_runner_alloc(size, 4u);
    if (table == 0u) return 0u;
    memset(recomp_memory(table, size), 0, size);
    *recomp_memory_u32(table + 8u) = voice_count;
    memcpy(recomp_memory(table + 0x10u, sizeof VOICE_GUEST_PATH), VOICE_GUEST_PATH, sizeof VOICE_GUEST_PATH);
    put_u16(table + 0x118u, 1u);
    for (uint32_t i = 0u; i < voice_count; ++i) put_u16(table + 0x11au + 2u * i, voice_sectors[i]);
    return table;
}

/* Her DOA3 generic tag throw (any partner), then the end row. DOA3 also pairs
   her with Helena and Brad Wong; DOA2U's Helena has no move for it. */
static uint32_t install_tag_throws(void)
{
    const float distance = 4.5f;
    const uint32_t list = recomp_runner_alloc(2u * TAG_ROW, 4u);
    if (list == 0u) return 0u;
    memset(recomp_memory(list, 2u * TAG_ROW), 0, 2u * TAG_ROW);
    for (uint32_t row = 0u; row < 2u; ++row) *recomp_memory(list + row * TAG_ROW, 1u) = 0xffu;
    put_u16(list + 2u, TAG_THROW_MOVE);
    put_u16(list + 4u, GENERIC_PARTNER);
    memcpy(recomp_memory(list + 8u, 4u), &distance, 4u);
    put_u16(list + TAG_ROW + 2u, 0xffffu);
    put_u16(list + TAG_ROW + 4u, 0xffffu);
    return list;
}

/* Her six Continue screen subtitles (UTF-16LE) from continue.bin: six u32
   byte offsets followed by six NUL-terminated UTF-16LE strings. */
static void install_continue_subs(void)
{
    static uint8_t blob[CONTINUE_MAX + 1u];
    char path[1100];
    snprintf(path, sizeof path, "%s/continue.bin", folder);
    FILE *file = fopen(path, "rb");
    const size_t size = file != NULL ? fread(blob, 1u, sizeof blob, file) : 0u;
    if (file != NULL) fclose(file);
    const uint32_t header = CONTINUE_LANGS * 4u;
    if (size < header || size > CONTINUE_MAX) return;
    uint32_t offs[CONTINUE_LANGS];
    for (uint32_t i = 0u; i < CONTINUE_LANGS; ++i) {
        memcpy(&offs[i], blob + i * 4u, 4u);
        if (offs[i] < header || offs[i] > size - 2u || (offs[i] & 1u) != 0u) return;
        bool terminated = false;
        for (uint32_t pos = offs[i]; pos + 2u <= size; pos += 2u) {
            uint16_t ch;
            memcpy(&ch, blob + pos, 2u);
            if (ch == 0u) { terminated = true; break; }
        }
        if (!terminated) return;
    }
    const uint32_t copy = recomp_runner_alloc((uint32_t)size, 4u);
    if (copy == 0u) return;
    memcpy(recomp_memory(copy, size), blob, size);
    for (uint32_t i = 0u; i < CONTINUE_LANGS; ++i) continue_subs[i] = copy + offs[i];
    has_continue_subs = true;
}

static bool valid_utf16_off(const uint8_t *blob, size_t size, uint32_t off, uint32_t header)
{
    if (off < header || off > size - 2u || (off & 1u) != 0u) return false;
    for (uint32_t pos = off; pos + 2u <= size; pos += 2u) {
        uint16_t ch;
        memcpy(&ch, blob + pos, 2u);
        if (ch == 0u) return true;
    }
    return false;
}

static bool valid_move_seq_off(const uint8_t *blob, size_t size, uint32_t off)
{
    if (off < CMD_LIST_HEADER + 2u || off + 2u > size || (off & 1u) != 0u) return false;
    uint16_t last;
    memcpy(&last, blob + off, 2u);
    if (last == 0xffffu) return false;
    for (uint32_t pos = off; pos >= CMD_LIST_HEADER + 2u; pos -= 2u) {
        uint16_t prev;
        memcpy(&prev, blob + pos - 2u, 2u);
        if (prev == 0xffffu) return true;
    }
    return false;
}

/* Her DOA3 Pause / Exercise command list from command_list.bin:
   {u8 counts[7], u8 0, u32 page_offs[7], u32 title_off} followed by 48-byte
   entries whose non-zero string/move pointers are offsets from the start of the
   file. Relocated in runner memory and swapped into stat slot 0 while command
   list / Exercise code runs for Christie (whose g_character_to_stat_index is 0). */
static void install_command_list(void)
{
    static uint8_t blob[CMD_LIST_MAX + 1u];
    char path[1100];
    snprintf(path, sizeof path, "%s/command_list.bin", folder);
    FILE *file = fopen(path, "rb");
    const size_t size = file != NULL ? fread(blob, 1u, sizeof blob, file) : 0u;
    if (file != NULL) fclose(file);
    if (size < CMD_LIST_HEADER || size > CMD_LIST_MAX || (size & 3u) != 0u) return;

    uint32_t page_offs[7], title_off;
    memcpy(page_offs, blob + 8u, sizeof page_offs);
    memcpy(&title_off, blob + 36u, 4u);
    if (!valid_utf16_off(blob, size, title_off, CMD_LIST_HEADER)) return;

    for (uint32_t p = 0u; p < 7u; ++p) {
        const uint32_t count = blob[p];
        if (count == 0u) {
            if (page_offs[p] != 0u) return;
            continue;
        }
        if (page_offs[p] < CMD_LIST_HEADER || (page_offs[p] & 3u) != 0u ||
            page_offs[p] + count * CMD_LIST_ENTRY > size)
            return;
        for (uint32_t j = 0u; j < count; ++j) {
            const uint32_t entry = page_offs[p] + j * CMD_LIST_ENTRY;
            static const uint32_t str_fields[4] = {0u, 4u, 12u, 16u};
            for (uint32_t f = 0u; f < 4u; ++f) {
                uint32_t off;
                memcpy(&off, blob + entry + str_fields[f], 4u);
                if (off != 0u && !valid_utf16_off(blob, size, off, CMD_LIST_HEADER)) return;
            }
            for (uint32_t m = 0u; m < 6u; ++m) {
                uint32_t off;
                memcpy(&off, blob + entry + 20u + m * 4u, 4u);
                if (off != 0u && !valid_move_seq_off(blob, size, off)) return;
            }
        }
    }

    const uint32_t base = recomp_runner_alloc((uint32_t)size, 4u);
    if (base == 0u) return;
    memcpy(recomp_memory(base, size), blob, size);
    for (uint32_t p = 0u; p < 7u; ++p) {
        const uint32_t count = blob[p];
        if (count == 0u) continue;
        *recomp_memory_u32(base + 8u + p * 4u) = base + page_offs[p];
        for (uint32_t j = 0u; j < count; ++j) {
            const uint32_t entry = base + page_offs[p] + j * CMD_LIST_ENTRY;
            static const uint32_t ptr_fields[10] = {0u, 4u, 12u, 16u, 20u, 24u, 28u, 32u, 36u, 40u};
            for (uint32_t f = 0u; f < 10u; ++f) {
                uint32_t *slot = recomp_memory_u32(entry + ptr_fields[f]);
                if (*slot != 0u) *slot += base;
            }
            *recomp_memory(entry + 44u, 1u) = 0u;
        }
    }
    cmd_list_counts = base;
    cmd_list_pages = base + 8u;
    cmd_list_title = base + title_off;
    has_command_list = true;
}

static uint32_t install_table(const char *name, uint32_t size)
{
    char path[1100];
    snprintf(path, sizeof path, "%s/%s", folder, name);
    FILE *file = fopen(path, "rb");
    if (!file) return 0u;
    const uint32_t table = recomp_runner_alloc(size, 4u);
    const bool ok = table && fread(recomp_memory(table, size), 1u, size, file) == size && fgetc(file) == EOF;
    fclose(file);
    return ok ? table : 0u;
}

/* 0xdd290 dispatches the current move to 0xba910 (win) or 0xbabf0 (intro).
   Both walk 28-byte rows until move 0xffff. Preserve Helena's original lists. */
static const struct { uint32_t table, empty, helena, rows; } subtitle_lists[] = {
    {0x690348u, 0x69032cu, 0x68fa10u, 11u},
    {0x691088u, 0x691068u, 0x690b18u, 7u}
};

static void install_pose_subtitles(void)
{
    const uint32_t base = install_table("subtitles.bin", SUBTITLE_BYTES);
    if (!base) return;
    const uint8_t *blob = recomp_memory(base, SUBTITLE_BYTES);
    for (unsigned i = 0; i < SUBTITLE_ROWS; ++i) {
        const uint32_t row = base + i * SUBTITLE_ROW;
        for (unsigned lang = 0; lang < CONTINUE_LANGS; ++lang) {
            uint32_t *offset = recomp_memory_u32(row + 4u * lang);
            if (!valid_utf16_off(blob, SUBTITLE_BYTES, *offset, SUBTITLE_ROWS * SUBTITLE_ROW)) return;
            *offset += base;
        }
    }
    alternate_continue = base + (SUBTITLE_ROWS - 1u) * SUBTITLE_ROW;
    for (unsigned i = 0; i < 2u; ++i) {
        pose_subs[i] = base + i * 10u * SUBTITLE_ROW;
        const uint32_t partner = pose_subs[i] + 9u * SUBTITLE_ROW;
        if (helena_poses) {
            const uint32_t size = (subtitle_lists[i].rows + 1u) * SUBTITLE_ROW;
            const uint32_t list = recomp_runner_alloc(SUBTITLE_ROW + size, 4u);
            if (list) {
                memcpy(recomp_memory(list, SUBTITLE_ROW), recomp_memory(partner, SUBTITLE_ROW), SUBTITLE_ROW);
                memcpy(recomp_memory(list + SUBTITLE_ROW, size), recomp_memory(subtitle_lists[i].helena, size), size);
                helena_subs[i] = list;
            }
        }
        put_u16(partner + 24u, 0xffffu);
    }
}

static uint32_t install_dummy(void)
{
    /* Four words, then {u32 script, u16 label[8]}. Leave labels in place
       while compacting the records into {script, pointer} after a copy. */
    const uint32_t data = install_table("dummy.bin", 8u + COMBOS * 20u);
    if (!data || (*recomp_memory_u32(data) & 0xffffu) >= 0xfcu ||
        (*recomp_memory_u32(data) >> 16) >= 0xfcu) return 0u;
    const uint32_t list = recomp_runner_alloc(8u + COMBOS * 8u, 4u);
    if (!list) return 0u;
    memcpy(recomp_memory(list, 8u), recomp_memory(data, 8u), 8u);
    for (uint32_t i = 0; i < COMBOS; ++i) {
        const uint32_t src = data + 8u + i * 20u, dst = list + 8u + i * 8u;
        if (*recomp_memory_u32(src) >= 0xfcu || (*recomp_memory_u32(src + 16u) >> 16) != 0u) return 0u;
        *recomp_memory_u32(dst) = *recomp_memory_u32(src);
        *recomp_memory_u32(dst + 4u) = src + 4u;
    }
    return list;
}

/* Each list begins with the imported pair, then the original list
   including its terminator. Helena keeps her two intro and five win pairs. */
static const struct { uint32_t table, empty, helena, rows; } tag_poses[] = {
    {0x6ae360u, 0x6ae350u, 0x6ae240u, 2u},
    {0x6ae738u, 0x6ae728u, 0x6ae588u, 5u}
};

static void install_tag_poses(void)
{
    /* The old poses file has the same size. Check partner, partner move
       and lead move before enabling either order with the extended bank. */
    static const uint16_t pairs[4][3] = {
        {HELENA, 0x1c1u, 0xe1u}, {CHRISTIE, 0xe1u, 0x1c1u},
        {HELENA, 0x1c2u, 0xe2u}, {CHRISTIE, 0xe2u, 0x1c2u}
    };
    if (file_size(HELENA_BIN_ID) != HELENA_BIN_BYTES || file_size(HELENA_MOT_ID) != HELENA_MOT_BYTES)
        return;
    for (unsigned i = 0; i < 4u; ++i)
        if (memcmp(recomp_memory(pose_lists + TAG_POSE_OFFSET + 16u * i, sizeof pairs[i]),
                   pairs[i], sizeof pairs[i]) != 0) return;
    helena_poses = true;
    for (unsigned t = 0; t < 2u; ++t) {
        for (unsigned lead = 0; lead < 2u; ++lead) {
            const uint32_t size = (lead ? tag_poses[t].rows + 1u : 1u) * 16u;
            const uint32_t list = recomp_runner_alloc(size + 16u, 4u);
            if (!list) continue;
            memcpy(recomp_memory(list, 16u),
                   recomp_memory(pose_lists + TAG_POSE_OFFSET + (2u * t + lead) * 16u, 16u), 16u);
            memcpy(recomp_memory(list + 16u, size),
                   recomp_memory(lead ? tag_poses[t].helena : tag_poses[t].empty, size), size);
            tag_pose_lists[t][lead] = list;
        }
    }
}

void recomp_christie_install_assets(void)
{
    static uint32_t argb[2][FACE_SIZE * FACE_SIZE];
    faces = false;
    has_continue_subs = false;
    alternate_continue = 0u;
    memset(pose_subs, 0, sizeof pose_subs);
    memset(helena_subs, 0, sizeof helena_subs);
    memset(continue_subs, 0, sizeof continue_subs);
    has_command_list = false;
    cmd_list_pages = cmd_list_counts = cmd_list_title = 0u;
    panel_rects = 0u;
    memset(tag_pose_lists, 0, sizeof tag_pose_lists);
    helena_poses = false;
    pose_lists = dummy_actions = rumble_list = launch_rows = 0u;
    collision_list = voice_partition = pose_cameras = move_cameras = tag_throws = 0u;
    preview_cameras = false;
    memset(her_tables, 0, sizeof her_tables);
    memset(her_camera_added, 0, sizeof her_camera_added);
    if (costumes == 0u) return;
    collision_list = install_collisions();
    tag_throws = install_tag_throws();
    launch_rows = install_table("launches.bin", LAUNCH_BYTES);
    for (unsigned i = 0; launch_rows && i < LAUNCH_BYTES; i += 12u)
        if (*recomp_memory(launch_rows + i + 8u, 1u) >= 5u) launch_rows = 0u;
    rumble_list = install_table("rumble.bin", RUMBLE_ROWS * RUMBLE_ROW_SIZE);
    dummy_actions = install_dummy();
    pose_lists = install_table("poses.bin", POSE_BYTES);
    /* The game's list walks have no bound beyond their sentinel. */
    if (pose_lists && (*recomp_memory_u32(pose_lists + 12u) != 0xffff00ffu ||
                       *recomp_memory_u32(pose_lists + 68u) != 0xffff00ffu ||
                       *recomp_memory_u32(pose_lists + 104u) != 0xffff00ffu ||
                       *recomp_memory_u32(pose_lists + 140u) != 0xffff00ffu ||
                       *recomp_memory_u32(pose_lists + TAG_POSE_OFFSET - POSE_ROW) != 2u))
        pose_lists = 0u;
    if (pose_lists) install_tag_poses();
    pose_cameras = pose_lists ? pose_lists + POSE_LIST_BYTES : install_pose_cameras();
    if (!install_cameras()) {
        memset(her_tables, 0, sizeof her_tables);
        memset(her_camera_added, 0, sizeof her_camera_added);
        move_cameras = 0u;
        preview_cameras = false;
    }
    voice_partition = install_voice_partition();
    install_continue_subs();
    install_pose_subtitles();
    install_command_list();
    panel_rects = install_panel_rects();
    for (unsigned set = 0u; set < 2u; ++set) {
        char path[1100];
        snprintf(path, sizeof path, "%s/face%u.argb", folder, set);
        FILE *file = fopen(path, "rb");
        const bool read = file != NULL && fread(argb[set], 4u, FACE_SIZE * FACE_SIZE, file) == FACE_SIZE * FACE_SIZE;
        if (file != NULL) fclose(file);
        if (!read) return; /* an older import: she keeps Kasumi's face */
    }
    for (unsigned set = 0u; set < 2u; ++set) {
        const unsigned slot = set == 0u ? RECOMP_RUNNER_SPRITE_CHRISTIE_FACE : RECOMP_RUNNER_SPRITE_CHRISTIE_FACE_ALT;
        recomp_runner_sprite_argb(slot, FACE_LOG_SIZE, FACE_LOG_SIZE, argb[set]);
        recomp_runner_sprite_size(slot, FACE_SIZE, FACE_ROWS);
    }
    faces = true;
}

/* Her file lists and faces, or the disc's (Kasumi's) again when she is off. */
static void write_lists(void)
{
    for (unsigned set = 0u; set < 2u; ++set) {
        const uint32_t table = set == 0u ? FACE_TABLE : FACE_TABLE_ALT;
        *recomp_memory_u32(table + 4u * CHRISTIE) = enabled && faces
            ? recomp_runner_sprite_id(set == 0u ? RECOMP_RUNNER_SPRITE_CHRISTIE_FACE : RECOMP_RUNNER_SPRITE_CHRISTIE_FACE_ALT)
            : *recomp_memory_u32(table + 4u * KASUMI);
    }
    const bool own_sounds = enabled && sound_bank;
    put_u16(BANKS + CHRISTIE * 2u, own_sounds ? BANK : DISC_BANK);
    put_u16(BANK_FILES + BANK_INDEX * 2u, own_sounds ? SOUND_BANK_ID : DISC_BANK_FILE);
    static const uint16_t her_break[3] = {0x1801u, 0x1801u, 0x1801u};
    static const uint16_t disc_break[3] = {0x1000u, 0x1000u, 0x1000u};
    static const uint16_t her_stage[6] = {0x1806u, 0x1819u, 0x1819u, 0x1806u, 0x1819u, 0x1819u};
    static const uint16_t disc_stage[6] = {0x1001u, 0x100cu, 0x100cu, 0x1001u, 0x100cu, 0x100cu};
    for (uint32_t i = 0u; i < 3u; ++i) put_u16(SHOUT_BREAK + i * 2u, (own_sounds ? her_break : disc_break)[i]);
    for (uint32_t i = 0u; i < 6u; ++i) put_u16(SHOUT_STAGE + i * 2u, (own_sounds ? her_stage : disc_stage)[i]);
    *recomp_memory_u32(COLLISIONS + CHRISTIE * 4u) = enabled && collision_list != 0u ? collision_list : DISC_COLLISIONS;
    /* Entry 15 is no fighter's: read only through her hooks, so it can stay when she is off. */
    put_u16(AI_REPLY_MOVES + NO_RECORD * 2u, AI_REPLY_MOVE);
    put_u16(AI_COMEBACK_MOVES + NO_RECORD * 2u, AI_COMEBACK_MOVE);
    if (panel_rects != 0u)
        *recomp_memory_u32(SPRITE_GROUPS + PANEL_GROUP * 4u) = enabled ? panel_rects : disc_panel_rects;
    /* 0x1106c0 and 0x110b70 read these four terminated lists. */
    static const struct { uint32_t table, offset, empty; } poses[] = {
        {0x6ad958u, 0u, 0x6ad954u}, {0x6adcf0u, 16u, 0x6adce8u},
        {0x6adf00u, 72u, 0x6adefcu}, {0x6ae098u, 108u, 0x6adefcu}
    };
    for (unsigned i = 0; i < sizeof poses / sizeof poses[0]; ++i)
        *recomp_memory_u32(poses[i].table + 4u * CHRISTIE) =
            enabled && pose_lists ? pose_lists + poses[i].offset : poses[i].empty;
    for (unsigned i = 0; i < 2u; ++i) {
        *recomp_memory_u32(subtitle_lists[i].table + 4u * CHRISTIE) =
            enabled && pose_subs[i] ? pose_subs[i] : subtitle_lists[i].empty;
        if (helena_subs[i])
            *recomp_memory_u32(subtitle_lists[i].table + 4u * HELENA) =
                enabled ? helena_subs[i] : subtitle_lists[i].helena;
    }
    for (unsigned t = 0; t < 2u; ++t)
        for (unsigned lead = 0; lead < 2u; ++lead)
            if (tag_pose_lists[t][lead])
                *recomp_memory_u32(tag_poses[t].table + 4u * (lead ? HELENA : CHRISTIE)) =
                    enabled ? tag_pose_lists[t][lead] : (lead ? tag_poses[t].helena : tag_poses[t].empty);
    *recomp_memory_u32(POSE_CAMERAS + CHRISTIE * 4u) = enabled && pose_cameras != 0u ? pose_cameras : DISC_POSE_CAMERAS;
    *recomp_memory_u32(MOVE_CAMERAS + CHRISTIE * 4u) = enabled && move_cameras != 0u ? move_cameras : DISC_MOVE_CAMERAS;
    for (uint32_t kind = 0u; kind < 3u; kind += 2u) /* the second kind has no row for her, as in DOA3 */
        *recomp_memory_u32(*recomp_memory_u32(TAG_THROWS + 4u * kind) + CHRISTIE * 4u) =
            enabled && tag_throws != 0u ? tag_throws : DISC_TAG_THROWS;
    /* Without her partner move a generic tag throw plays move 0xffff on her, and she freezes. */
    const float distance = enabled ? 2.16f : 0.0f;
    put_u16(TAG_PARTNER + CHRISTIE * 8u, enabled ? TAG_PARTNER_MOVE : 0xffffu);
    put_u16(TAG_PARTNER + CHRISTIE * 8u + 2u, enabled ? TAG_PARTNER_MOVE + 1u : 0xffffu);
    memcpy(recomp_memory(TAG_PARTNER + CHRISTIE * 8u + 4u, 4u), &distance, 4u);
    /* Without them her 4H and 6H against a jump play the generic evade. */
    put_u16(ANTI_AIR_PUNCH_HOLDS + CHRISTIE * 2u, enabled ? ANTI_AIR_PUNCH_HOLD : 0xffffu);
    put_u16(ANTI_AIR_KICK_HOLDS + CHRISTIE * 2u, enabled ? ANTI_AIR_KICK_HOLD : 0xffffu);
    if (her_tables[0] != 0u) /* every script and stream keeps its entry: hers are past the disc's */
        for (uint32_t t = 0u; t < CAMERA_TABLES; ++t) {
            *recomp_memory_u32(CAMERA_SCRIPT_COUNT + 8u * t) = disc_tables[t][0] + (enabled ? her_camera_added[t] : 0u);
            *recomp_memory_u32(CAMERA_SCRIPTS + 8u * t) = enabled ? her_tables[t] : disc_tables[t][1];
        }
    *recomp_memory_u32(PREVIEW_CAMERA + CHRISTIE * 4u) = !enabled ? GENERIC_CAMERA
        : preview_cameras ? disc_tables[0][0] : *recomp_memory_u32(PREVIEW_CAMERA + HELENA * 4u);
    *recomp_memory_u32(PREVIEW_CONFIRM_CAMERA + CHRISTIE * 4u) = !enabled ? GENERIC_CAMERA
        : preview_cameras ? disc_tables[0][0] + 1u : CONFIRM_CAMERA;
    uint32_t *row = recomp_memory_u32(FILE_LISTS + CHRISTIE * 8u);
    if (!enabled) {
        memcpy(row, recomp_memory_u32(FILE_LISTS + KASUMI * 8u), 8u);
        *recomp_memory(COSTUME_ROWS + CHRISTIE, 1u) = *recomp_memory(COSTUME_TOTAL + CHRISTIE, 1u) = 1u;
        *recomp_memory_u32(COSTUME_IDS + CHRISTIE * 4u) = DISC_COSTUME_IDS;
        *recomp_memory_u32(ROW_SIZES + CHRISTIE * 4u) = DISC_ROW_SIZES;
        return;
    }
    for (unsigned i = 0u; i < 3u; ++i) {
        put_u16(LISTS + i * 4u, FIRST_ID);
        put_u16(LISTS + i * 4u + 2u, (uint16_t)(FIRST_ID + 1u + i));
    }
    for (unsigned i = 0u; i < 2u * costumes; ++i) put_u16(LISTS + 12u + i * 2u, (uint16_t)(FIRST_COSTUME_ID + i));
    for (unsigned i = 0u; i < MAX_COSTUMES; ++i) {
        *recomp_memory(ID_LIST + i, 1u) = (uint8_t)i;
        *recomp_memory(SIZE_LIST + i, 1u) = 1u;
    }
    row[0] = LISTS;
    row[1] = LISTS + 12u;
    *recomp_memory(COSTUME_ROWS + CHRISTIE, 1u) = *recomp_memory(COSTUME_TOTAL + CHRISTIE, 1u) = (uint8_t)costumes;
    *recomp_memory_u32(COSTUME_IDS + CHRISTIE * 4u) = ID_LIST;
    *recomp_memory_u32(ROW_SIZES + CHRISTIE * 4u) = SIZE_LIST;
}

static void start_read(void)
{
    const uint32_t esp = recomp_runtime.registers.esp;
    const uint16_t id = *(const uint16_t *)(const void *)recomp_memory(esp + 4u, 2u);
    char path[1100];
    uint32_t room;
    if (!enabled || !file_of(id, path, sizeof path, &room) ||
        ((id == HELENA_BIN_ID || id == HELENA_MOT_ID) && !helena_poses) ||
        (id == COMMON_MOTIONS_ID && !common_motions) ||
        (id == COMMON_SCRIPTS_ID && (!common_scripts || !common_motions))) {
        sub_000D6F60();
        return;
    }
    const uint32_t buffer = *recomp_memory_u32(esp + 8u), size_out = *recomp_memory_u32(esp + 12u);
    const uint32_t size = file_size(id), sectors = (size + SECTOR - 1u) / SECTOR * SECTOR;
    FILE *file = size != 0u ? fopen(path, "rb") : NULL;
    uint8_t *target = recomp_memory(buffer, sectors);
    if (file == NULL || fread(target, 1u, size, file) != size)
        fprintf(stderr, "recomp christie: cannot read %s\n", path); /* the install check passed: a file went away */
    else memset(target + size, 0, sectors - size);
    if (file != NULL) fclose(file);
    if (size_out != 0u) *recomp_memory_u32(size_out) = sectors;
    kernel_return_caller_cleanup(READ_DONE_SLOT);
}

/* Sparring itself, where the other side is the dummy.
   One-pad Versus builds Character Select as Sparring's too (vs_cpu.c). */
static bool sparring(void) { return grid_mode == SPARRING && !recomp_vs_cpu_active(); }

/* Not Story, which has nothing for her, nor mode 0x15's own list. */
static bool lists_her(uint32_t mode)
{
    switch (mode) {
    case TIME_ATTACK: case SURVIVAL: case TAG_BATTLE: case TEAM: case VERSUS: case SPARRING: case WATCH: case ONLINE:
        return true;
    default: return false;
    }
}

static void build_grid(void)
{
    const uint32_t mode = *recomp_memory_u32(recomp_runtime.registers.esp + 4u);
    grid_mode = mode;
    sub_0011E640();
    *recomp_memory(CHARACTER_ICON + CHRISTIE, 1u) = enabled ? CHRISTIE_ICON : NO_ICON;
    write_lists();
    extra_slot = false;
    if (!enabled || !lists_her(mode)) return;
    uint32_t *count = recomp_memory_u32(CURSOR_COUNT);
    if (*count == 0u || *count >= GRID_ROWS) return;
    uint8_t *last = recomp_memory(CURSOR_GRID_ROW + *count - 1u, 1u), *added = last + 1;
    const bool swap = *recomp_memory(GRID + *last * 20u, 1u) == RANDOM && (!sparring() || dummy_actions);
    *added = swap ? *last : (uint8_t)CHRISTIE_ROW;
    if (swap) *last = CHRISTIE_ROW;
    *recomp_memory(CHARACTER_CURSOR + CHRISTIE, 1u) = (uint8_t)(*count - (swap ? 1u : 0u));
    ++*count;
    extra_slot = true;
}

/* Up is -1 and Down 1, Down winning, as the handler reads them. */
static int vertical_move(uint32_t record)
{
    const uint8_t pad = *recomp_memory(PAD_INDEX + *recomp_memory(record + RECORD_SIDE, 1u), 1u);
    const uint32_t period = (*recomp_memory(REPEAT_RATE, 1u) + 3u) * 10u / 60u;
    const uint32_t arguments[3] = {PAD_SLOTS + pad * 8u, period, period};
    if (kernel_call_lifted(sub_0011B450, arguments, 3u) != 0u) return 1;
    return kernel_call_lifted(sub_0011B3F0, arguments, 3u) != 0u ? -1 : 0;
}

static void choose_character(void)
{
    const uint32_t record = *recomp_memory_u32(recomp_runtime.registers.esp + 8u);
    uint32_t *count = recomp_memory_u32(CURSOR_COUNT);
    if (!enabled || !extra_slot || *count < 3u) {
        sub_00123760();
        return;
    }
    const uint8_t mine = (uint8_t)(*count - 1u), columns = mine / 2u;
    uint8_t *cursor = recomp_memory(record + RECORD_CURSOR, 1u);
    /* One pad picks the CPU's fighter too: then the slot it fills is the other
       side's, which in Sparring needs her imported dummy actions. */
    const uint8_t side = *recomp_memory(record + RECORD_SIDE, 1u);
    const bool played = dummy_actions || !sparring() || (*recomp_memory(SIDE_IN_USE + side, 1u) != 0u &&
        ((kernel_call_lifted(sub_0011EFF0, &record, 1u) ^ side) & 1u) == 0u);
    const int move = played ? vertical_move(record) : 0;
    if (*cursor == mine) {
        if (played && move != 1) {
            sub_00123760();
            return;
        }
        *cursor = columns; /* the second row, from where Down wraps to the first */
        press_down = !played;
        --*count;
        sub_00123760();
        ++*count;
        press_down = false;
        if (*cursor == columns) *cursor = mine; /* the handler did not move after all */
        return;
    }
    const int landing = *cursor == columns && move == 1 ? 0 : *cursor == 0u && move == -1 ? (int)columns : -1;
    --*count;
    if (landing < 0) {
        sub_00123760();
        ++*count;
        return;
    }
    uint8_t *row = recomp_memory(CURSOR_GRID_ROW + (uint32_t)landing, 1u);
    uint8_t *group = recomp_memory(record + (uint32_t)landing, 1u);
    uint8_t *my_group = recomp_memory(record + mine, 1u);
    const uint8_t saved_row = *row, saved_group = *group;
    *row = *recomp_memory(CURSOR_GRID_ROW + mine, 1u);
    *group = *my_group;
    sub_00123760();
    ++*count;
    if (*cursor == (uint8_t)landing) {
        *cursor = mine;
        *my_group = *group;
    }
    *row = saved_row;
    *group = saved_group;
}

static void show_preview(void)
{
    if (!enabled || *recomp_memory_u32(recomp_runtime.registers.esp + 12u) != CHRISTIE_ICON) {
        sub_0012F970();
        return;
    }
    uint8_t *first = recomp_memory(ICON_CHARACTER, 1u);
    const uint8_t saved = *first;
    *first = CHRISTIE;
    sub_0012F970();
    *first = saved;
}

/* 0x21490 decodes only the 105 pairs of the original 15 icons. For an
   unrepresentable pair it returns (15,15), and 0x12ec80 clamps both to
   Zack. At the final name lookup use the actual partner of the selected
   team. Borrow just Zack's name pointer for Christie, never slot 15. */
static void tag_icon(void)
{
    const uint32_t esp = recomp_runtime.registers.esp, caller = *recomp_memory_u32(esp);
    if (enabled && (caller == 0x129f91u || caller == 0x12a3cfu) &&
        *recomp_memory(esp + 4u, 1u) == CHRISTIE_ICON) {
        const uint8_t left = *recomp_memory(SIDE_CHARACTER - 1u, 1u);
        const uint8_t right = *recomp_memory(SIDE_CHARACTER + SIDE_SIZE - 1u, 1u);
        const uint32_t side = left == right ? 2u : left == 1u ? 0u : 1u;
        const uint32_t team = PICKS + side * PICK_SIDE;
        const uint8_t partner = *recomp_memory(team + 1u, 1u);
        if (partner == CHRISTIE) {
            *recomp_memory_u32(TAG_NAMES) = CHRISTIE_NAME;
            kernel_return_caller_cleanup(0u);
            return;
        }
        if (*recomp_memory(team, 1u) == CHRISTIE && partner < 25u &&
            *recomp_memory(CHARACTER_ICON + partner, 1u) < CHRISTIE_ICON) {
            kernel_return_caller_cleanup(partner);
            return;
        }
    }
    sub_0012EC80();
}

static void with_tag_name(RecompFunction draw)
{
    const uint32_t saved = *recomp_memory_u32(TAG_NAMES);
    draw();
    *recomp_memory_u32(TAG_NAMES) = saved;
}

static void tag_line(void) { with_tag_name(sub_00129F00); }
static void tag_detail(void) { with_tag_name(sub_0012A100); }

/* Only these three functions address the launch rows. The four extension
   indices span a zero-filled part of another table, 0x69e710..0x69e73f.
   Keep it intact outside those reads, including across nested calls. */
static void with_launches(RecompFunction read_rows)
{
    if (!enabled || !launch_rows || (*recomp_memory(SIDE_CHARACTER, 1u) != CHRISTIE &&
        *recomp_memory(SIDE_CHARACTER + SIDE_SIZE, 1u) != CHRISTIE)) {
        read_rows();
        return;
    }
    uint8_t saved[LAUNCH_BYTES];
    uint8_t *rows = recomp_memory(EXTRA_LAUNCHES, LAUNCH_BYTES);
    memcpy(saved, rows, sizeof saved);
    memcpy(rows, recomp_memory(launch_rows, LAUNCH_BYTES), sizeof saved);
    read_rows();
    memcpy(rows, saved, sizeof saved);
}

static void launch_speed(void) { with_launches(sub_000F35D0); }
static void launch_start(void) { with_launches(sub_000F4BE0); }
static void launch_step(void) { with_launches(sub_000F5AD0); }

/* 0x28a110 and 0x28a8d0 run with the active AI fighter. The menu draws
   and cycles the same combos by the dummy side, outside the AI update. */
static void with_dummy(RecompFunction step, bool menu)
{
    if (!enabled || !dummy_actions) {
        step();
        return;
    }
    const uint32_t side = *recomp_memory(DUMMY_SIDE, 1u);
    const uint32_t fighter = menu ? (side < 2u ? SIDE_CHARACTER - 1u + side * SIDE_SIZE : 0u)
                                  : *recomp_memory_u32(AI_FIGHTER);
    if (!fighter || *recomp_memory(fighter + 1u, 1u) != CHRISTIE) {
        step();
        return;
    }
    const uint32_t combos = *recomp_memory_u32(DUMMY_COMBOS);
    const uint8_t count = *recomp_memory(DUMMY_COUNTS, 1u);
    uint16_t saved[4];
    for (unsigned i = 0; i < 4u; ++i) {
        uint8_t *slot = recomp_memory(DUMMY_ACTIONS + 0x20u * i, 2u);
        memcpy(&saved[i], slot, 2u);
        memcpy(slot, recomp_memory(dummy_actions + 2u * i, 2u), 2u);
    }
    *recomp_memory_u32(DUMMY_COMBOS) = dummy_actions + 8u;
    *recomp_memory(DUMMY_COUNTS, 1u) = COMBOS;
    step();
    *recomp_memory(DUMMY_COUNTS, 1u) = count;
    *recomp_memory_u32(DUMMY_COMBOS) = combos;
    for (unsigned i = 0; i < 4u; ++i) put_u16(DUMMY_ACTIONS + 0x20u * i, saved[i]);
}

static void dummy_step(void) { with_dummy(sub_0028A110, false); }
static void dummy_reply(void) { with_dummy(sub_0028A8D0, false); }
/* 0x291900 tail-jumps to 0x2905f0 without a lookup. Wrap fight_screen_update
   so fight_menu.c retains both its 0xba120 and 0x291900 hooks. */
static void dummy_draw(void) { with_dummy(sub_00097C90, true); }
static void dummy_menu(void) { with_dummy(sub_00292050, true); }

/* DOA2U's joint extra-list relocator (0x638e0, eax=source_obj, ecx=list_ptr)
   stops on 0xffffffff, while both runtime consumers (0x633f0 copy, 0x63460
   transform) stop on 0x00000000. No shipping DOA2U costume sets flags 0x10/0x20,
   but DOA3 Christie's C1 (cos00.cat) does, so zero the outer 0xffffffff sentinel
   after relocation. */
static void joint_relocate_extra(void)
{
    const uint32_t obj = recomp_runtime.registers.eax;
    const uint32_t list = recomp_runtime.registers.ecx;
    sub_000638E0();
    if (!enabled || obj == 0u || list == 0u) return;
    uint32_t p = list;
    for (unsigned guard = 0u; guard < 4096u; ++guard) {
        uint32_t *src = recomp_memory_u32(p);
        if (*src == 0xffffffffu) {
            *src = 0u;
            return;
        }
        p += 4u;
        while (guard < 4096u) {
            const uint32_t dst = *recomp_memory_u32(p);
            p += 4u;
            if (dst == 0xffffffffu) break;
            ++guard;
        }
    }
}

static void rumble_row(void)
{
    const uint32_t esp = recomp_runtime.registers.esp;
    if (!enabled || *recomp_memory(esp + 4u, 1u) != CHRISTIE) {
        sub_00292970();
        return;
    }
    const uint16_t move = *(const uint16_t *)(const void *)recomp_memory(esp + 8u, 2u);
    uint32_t row = 0u;
    for (unsigned i = 0u; rumble_list && i < RUMBLE_ROWS && !row; ++i) {
        const uint32_t address = rumble_list + i * RUMBLE_ROW_SIZE;
        if (*(const uint16_t *)(const void *)recomp_memory(address, 2u) == move) row = address;
    }
    for (unsigned i = 0u; i < COMMON_RUMBLE_ROWS && row == 0u; ++i) {
        const uint32_t address = COMMON_RUMBLE + i * RUMBLE_ROW_SIZE;
        if (*(const uint16_t *)(const void *)recomp_memory(address, 2u) == move) row = address;
    }
    kernel_return_caller_cleanup(row);
}

static void repeat_down(void)
{
    if (press_down) kernel_return_caller_cleanup(1u);
    else sub_0011B450();
}

static void resolve_random(void)
{
    uint32_t *count = recomp_memory_u32(CURSOR_COUNT);
    const bool listed = enabled && !dummy_actions && sparring() && extra_slot && *count >= 3u; /* there she is the extra slot */
    if (listed) --*count;
    sub_00137530();
    if (listed) ++*count;
}

static void unlocked_rows(void)
{
    if (enabled && *recomp_memory(recomp_runtime.registers.esp + 4u, 1u) == CHRISTIE) kernel_return_caller_cleanup(costumes);
    else sub_0011E410();
}

static void with_index(RecompFunction update, bool swap, uint8_t stat_index)
{
    uint8_t *index = recomp_memory(STAT_INDEX + CHRISTIE, 1u);
    const uint8_t saved = *index;
    if (swap) *index = stat_index;
    update();
    *index = saved;
}

static void stats_start(void) { with_index(sub_00025220, enabled, NO_RECORD); }
static void stats_win(void) { with_index(sub_00025450, enabled, NO_RECORD); }
static void stats_loss(void) { with_index(sub_00025710, enabled, NO_RECORD); }
static void stats_draw(void) { with_index(sub_00025850, enabled, NO_RECORD); }
static void bank_file(void) { with_index(sub_000D46F0, enabled && sound_bank, BANK_INDEX); }
static void bank_preload(void) { with_index(sub_000D60A0, enabled && sound_bank, BANK_INDEX); }
static void ai_reply(void) { with_index(sub_00013DF0, enabled, NO_RECORD); }

static void panel_face(void)
{
    const uint16_t character = *(const uint16_t *)(const void *)recomp_memory(recomp_runtime.registers.esp + 4u, 2u);
    if (!enabled || panel_rects == 0u || character != CHRISTIE) {
        sub_000BD240();
        return;
    }
    const uint32_t row = PANEL_ROWS + (*recomp_memory(VIDEO_MODE_FLAGS, 1u) & 1u);
    kernel_return_caller_cleanup(PANEL_GROUP << 16 | row);
}
static void ai_comeback(void) { with_index(sub_000149A0, enabled, NO_RECORD); }
static void motion_load(void) { with_index(sub_000D50D0, enabled, NO_PATCH); }
static void patch_ready(void) { with_index(sub_000D3E60, enabled, NO_PATCH); }

/* Her tag moves stand in for her stat index's (Zack's) while the AI runs for her;
   the second table has none for her, as in DOA3. */
static void with_tag_moves(RecompFunction step)
{
    const uint32_t fighter = *recomp_memory_u32(AI_FIGHTER);
    if (!enabled || fighter == 0u || *recomp_memory(fighter + 1u, 1u) != CHRISTIE) {
        step();
        return;
    }
    const uint32_t entry = AI_TAG_MOVES + 2u * *recomp_memory(STAT_INDEX + CHRISTIE, 1u);
    const uint16_t mine[3] = {AI_TAG_MOVE, 0u, AI_TAG_MOVE};
    uint16_t saved[3];
    for (uint32_t i = 0u; i < 3u; ++i) {
        memcpy(&saved[i], recomp_memory(entry + 0x20u * i, 2u), 2u);
        put_u16(entry + 0x20u * i, mine[i]);
    }
    step();
    for (uint32_t i = 0u; i < 3u; ++i) put_u16(entry + 0x20u * i, saved[i]);
}

static void ai_step(void) { with_tag_moves(sub_00016320); }
static void ai_entry(void) { with_tag_moves(sub_00017E50); }

/* Her pair has no index (she and Zack would make 0x69, past the counts). */
static void tag_plays(void)
{
    const uint32_t team = TEAM_PICKS + PICK_SIDE * (*recomp_memory(recomp_runtime.registers.esp + 4u, 1u) & 1u);
    if (enabled && (*recomp_memory(team, 1u) == CHRISTIE || *recomp_memory(team + 1u, 1u) == CHRISTIE))
        kernel_return_caller_cleanup(0u);
    else sub_000C4900();
}

static void unless_fighting(RecompFunction award)
{
    if (enabled && (*recomp_memory(SIDE_CHARACTER, 1u) == CHRISTIE ||
            *recomp_memory(SIDE_CHARACTER + SIDE_SIZE, 1u) == CHRISTIE))
        kernel_return_caller_cleanup(0u);
    else award();
}

/* Records, at home and on Live, are by stat index, and hers is Zack's. */
static bool player_picked_her(void)
{
    const uint32_t picks = PICKS + PICK_SIDE * (*recomp_memory(PLAYER_SIDE, 1u) & 1u);
    return enabled && (*recomp_memory(picks, 1u) == CHRISTIE ||
        (*recomp_memory(TAG_MATCH, 1u) != 0u && *recomp_memory(picks + 1u, 1u) == CHRISTIE));
}

static void unless_player_is_her(RecompFunction award)
{
    if (player_picked_her()) kernel_return_caller_cleanup(0u);
    else award();
}

/* Story and Time Attack check whether an opponent still has locked costumes to
   preview, reading g_profile_data[stat_index + 0x2ed8]. All of hers are unlocked. */
static void all_costumes_unlocked(void)
{
    if (enabled && *recomp_memory(recomp_runtime.registers.esp + 4u, 1u) == CHRISTIE)
        kernel_return_caller_cleanup(1u);
    else sub_000DBCC0();
}

/* Single-fighter play counters index g_profile_data + 0x2c68 by stat index;
   skip her so fighting with or against her does not bump Zack's tally. */
static void single_plays(void)
{
    const uint32_t side = *recomp_memory(recomp_runtime.registers.esp + 4u, 1u) & 1u;
    if (enabled && *recomp_memory(SIDE_CHARACTER + side * SIDE_SIZE, 1u) == CHRISTIE)
        kernel_return_caller_cleanup(0u);
    else sub_000C48C0();
}

static void match_plays(void)
{
    if (!enabled || *recomp_memory(TAG_MATCH, 1u) != 0u) {
        sub_000C8040();
        return;
    }
    const uint32_t profile = *recomp_memory_u32(GAME_DATA);
    const uint32_t christies = (uint32_t)(*recomp_memory(SIDE_CHARACTER, 1u) == CHRISTIE) +
        (uint32_t)(*recomp_memory(SIDE_CHARACTER + SIDE_SIZE, 1u) == CHRISTIE);
    const uint32_t slot = profile + PLAY_COUNTS_OFFSET + 4u * *recomp_memory(STAT_INDEX + CHRISTIE, 1u);
    const uint32_t before = profile != 0u && christies != 0u ? *recomp_memory_u32(slot) : 0u;
    sub_000C8040();
    if (profile != 0u && christies != 0u && before != 0xffffffffu) {
        const uint32_t added = *recomp_memory_u32(slot) - before;
        *recomp_memory_u32(slot) -= added < christies ? added : christies;
    }
}

/* Time Attack Single reads the 0xff-ended list at 0x692b94 (14 fighters, 0xff
   and one alignment byte before 0x692ba4); she fits in that spare byte. */
static void time_attack_select(void)
{
    uint8_t *end = recomp_memory(TIME_ATTACK_POOL + 14u, 2u);
    const bool known = *recomp_memory(TIME_ATTACK_POOL, 1u) == 0u &&
        ((end[0] == 0xffu && end[1] == 0u) || (end[0] == CHRISTIE && end[1] == 0xffu));
    if (known) {
        end[0] = enabled ? CHRISTIE : 0xffu;
        end[1] = enabled ? 0xffu : 0u;
    }
    sub_000CA010();
}

/* Survival (Single & Tag): draw the game's opponent block size (14 or 12,
   never growing past g_battle_opponent_list's existing span) from the unlocked
   non-Tengu roster plus Christie, excluding active Tag opponents by character
   id rather than stat index so she and Zack do not collide. */
static void shuffle_opponents(void)
{
    if (!enabled) {
        sub_000C3F70();
        return;
    }
    const bool tag = *recomp_memory(TAG_MATCH, 1u) != 0u;
    const uint8_t index = *recomp_memory(OPPONENT_INDEX, 1u);
    const uint8_t count = *recomp_memory(OPPONENT_COUNT, 1u);
    const uint32_t cpu_side = *recomp_memory(SIDE_SETUP, 1u) == 1u ? 1u : 0u;
    const uint8_t active0 = tag && index != 0u ? *recomp_memory(TEAM_PICKS + PICK_SIDE * cpu_side, 1u) : 0xffu;
    const uint8_t active1 = tag && index != 0u ? *recomp_memory(TEAM_PICKS + PICK_SIDE * cpu_side + 1u, 1u) : 0xffu;
    const uint8_t prev_last = !tag && index != 0u && count != 0u ? *recomp_memory(OPPONENT_LIST + count - 1u, 1u) : 0xffu;
    const bool bayman = kernel_call_lifted(sub_00021420, NULL, 0u) != 0u;
    const bool hitomi = kernel_call_lifted(sub_00021430, NULL, 0u) != 0u;
    uint8_t pool[16];
    uint32_t pool_size = 0u;
    for (uint32_t i = 0u; i < 15u; ++i) {
        const uint8_t ch = *recomp_memory(STAT_TO_CHAR + i, 1u);
        if (ch == TENGU || (ch == BAYMAN && !bayman) || (ch == HITOMI && !hitomi)) continue;
        if (ch == active0 || ch == active1) continue;
        pool[pool_size++] = ch;
    }
    if (CHRISTIE != active0 && CHRISTIE != active1) pool[pool_size++] = CHRISTIE;
    const uint32_t draw = count < pool_size ? count : pool_size;
    for (uint32_t i = 0u; i < draw; ++i) {
        const uint32_t pick = kernel_call_lifted(sub_003352A4, NULL, 0u) % (pool_size - i);
        *recomp_memory(OPPONENT_LIST + i, 1u) = pool[pick];
        pool[pick] = pool[pool_size - 1u - i];
    }
    if (!tag && index != 0u && draw > 1u && *recomp_memory(OPPONENT_LIST, 1u) == prev_last) {
        const uint32_t swap = 1u + (kernel_call_lifted(sub_003352A4, NULL, 0u) % (draw - 1u));
        *recomp_memory(OPPONENT_LIST, 1u) = *recomp_memory(OPPONENT_LIST + swap, 1u);
        *recomp_memory(OPPONENT_LIST + swap, 1u) = prev_last;
    }
    kernel_return_caller_cleanup(0u);
}

/* Time Attack Tag (mode 4 tag) and Tag Battle (mode 7) pick five opponent pairs
   into 0x8a3a24 and keep costumes in the 15-byte stat-indexed table 0x8a388c.
   Let the game build the ladder cleanly (leaving Zack's costume slot untouched),
   then place Christie into one of the ten pair slots with uniform probability
   10 / unlocked_roster and keep her costume in tag_costume. */
static void tag_ladder_select(RecompFunction select, bool mode7)
{
    const bool pending = enabled && *recomp_memory(OPPONENT_INDEX, 1u) == 0u &&
        *recomp_memory(OPPONENT_LIST_PENDING, 1u) == 1u;
    select();
    if (!pending) return;
    const bool random_pairs = !mode7 || *recomp_memory(TAG_RANDOM_PAIRS, 1u) != 0u;
    const uint32_t human_side = *recomp_memory(SIDE_SETUP, 1u) != 1u ? 1u : 0u;
    const uint32_t human_team = TEAM_PICKS + PICK_SIDE * human_side;
    const uint32_t human_costumes = TAG_COSTUMES + PICK_SIDE * human_side;
    if (mode7 && !random_pairs &&
        (*recomp_memory(human_team, 1u) == CHRISTIE || *recomp_memory(human_team + 1u, 1u) == CHRISTIE))
        return;
    uint32_t pool = 13u; /* 12 base + Christie */
    if (kernel_call_lifted(sub_00021420, NULL, 0u) != 0u) ++pool;
    if (kernel_call_lifted(sub_00021430, NULL, 0u) != 0u) ++pool;
    const uint32_t slot = kernel_call_lifted(sub_003352A4, NULL, 0u) % pool;
    if (slot >= 10u) return;
    *recomp_memory(TEAM_PAIRS + slot, 1u) = CHRISTIE;
    uint8_t first = 0u;
    if (mode7 && random_pairs && costumes > 1u)
        first = (uint8_t)(kernel_call_lifted(sub_003352A4, NULL, 0u) % costumes);
    tag_costume = first;
    for (uint32_t step = 0u; step < costumes; ++step) {
        const uint8_t candidate = (uint8_t)((first + step) % costumes);
        bool clash = false;
        for (uint32_t i = 0u; i < 2u; ++i)
            if (*recomp_memory(human_team + i, 1u) == CHRISTIE &&
                *recomp_memory(human_costumes + i, 1u) == candidate)
                clash = true;
        if (!clash) { tag_costume = candidate; break; }
    }
    if (slot < 2u) {
        const uint32_t cpu_side = human_side ^ 1u;
        const uint32_t args[2] = {CHRISTIE, 0u};
        kernel_call_guest(FIGHTER_COSTUME, args, 2u);
        const uint8_t picked = (uint8_t)recomp_runtime.registers.eax;
        *recomp_memory(TEAM_PICKS + PICK_SIDE * cpu_side + slot, 1u) = CHRISTIE;
        *recomp_memory(TAG_COSTUMES + PICK_SIDE * cpu_side + slot, 1u) = picked;
        if (slot == 0u) {
            *recomp_memory(SIDE_CHARACTER + SIDE_SIZE * cpu_side, 1u) = CHRISTIE;
            *recomp_memory(SIDE_COSTUME + SIDE_SIZE * cpu_side, 1u) = picked;
        }
    }
}

static void time_attack_tag_select(void) { tag_ladder_select(sub_000C7770, false); }
static void tag_battle_select(void) { tag_ladder_select(sub_000C7410, true); }

/* Her Time Attack and Survival runs rank nowhere: no ranks, as the game reports
   when none is set (a tag match's result is 2). */
static void record_ranks(void)
{
    if (!player_picked_her()) {
        sub_000C1440();
        return;
    }
    const uint32_t esp = recomp_runtime.registers.esp;
    const bool tag = *recomp_memory(TAG_MATCH, 1u) != 0u;
    const uint32_t ranks = *recomp_memory_u32(esp + 4u);
    for (uint32_t i = 0u; i < (tag ? 6u : 4u); ++i) *recomp_memory_u32(ranks + 4u * i) = 0xffu;
    *recomp_memory_u32(*recomp_memory_u32(esp + 8u)) = tag ? 2u : 0u;
    kernel_return_caller_cleanup(0u);
}

static void live_record(void)
{
    if (player_picked_her()) kernel_return_caller_cleanup(0u); /* the record stays empty: nothing uploads */
    else sub_002B4A70();
}

static void live_board(void) { unless_fighting(sub_00297870); }

/* The engine's special cases are {character, motion class, move} rows in
   tables fighter_condition_table_match (0x108cb0) walks: the character from
   its first record, the class and move from its second. DOA2U kept five
   without DOA3's rows for her (Japan 0x2cde60, 0x2ce058, 0x2ce0d0, 0x2ce228,
   0x2d3070), among them the one that keeps a victim's own state checks from
   running during her attack-throws (0x6a8ae8). Her rows, renumbered, answer
   when the game's do not. */
static const struct { uint32_t table; uint8_t motion_class; uint16_t move; } CONDITIONS[] = {
    {0x006a8a48u, 0xd, 0xe7}, {0x006a8a48u, 0xd, 0xe6}, {0x006a8a48u, 3, 0x136},
    {0x006a8a48u, 3, 0x137}, {0x006a8a48u, 3, 0x11c}, {0x006a8a48u, 3, 0x100},
    {0x006a8ae8u, 2, 0x120}, {0x006a8ae8u, 2, 0x121},
    {0x006a8b28u, 9, 0x285}, /* a reaction: her first own (DOA3 0x42b1) */
    {0x006a8ca4u, 0xb, 0x178},
    {0x006ac928u, 2, 0x120}, {0x006ac928u, 2, 0x121}, {0x006ac928u, 2, 0x11f},
};

static void condition_match(void)
{
    const uint32_t esp = recomp_runtime.registers.esp;
    const uint32_t table = *recomp_memory_u32(esp + 4u), who = *recomp_memory_u32(esp + 8u);
    const uint32_t what = *recomp_memory_u32(esp + 12u);
    sub_00108CB0();
    /* sub_00108CB0 walks EAX over the table and returns false via XOR AL, AL,
       leaving non-zero upper bytes in EAX; test AL only. */
    if (!enabled || (recomp_runtime.registers.eax & 0xffu) != 0u || *recomp_memory(who + 1u, 1u) != CHRISTIE) return;
    const uint8_t motion_class = *recomp_memory(what + RECORD_CLASS, 1u);
    uint16_t move;
    memcpy(&move, recomp_memory(what + RECORD_MOVE, 2u), 2u);
    for (size_t i = 0u; i < sizeof CONDITIONS / sizeof CONDITIONS[0]; ++i)
        if (CONDITIONS[i].table == table && CONDITIONS[i].motion_class == motion_class && CONDITIONS[i].move == move)
            recomp_runtime.registers.eax = 1u;
}

/* fighter_command_conditions_run (0x10f990) turns an attacker whose hit left
   the victim reeling toward it (mode 1), but not Bass in his move 0x113.
   DOA3 (Japan 0xac060) spares her move 0x120 too, DOA2U's 0x113. Its other
   mode-1 call, a 0x6a8a48 row, never names that move for her. */
static void facing_turn(void)
{
    const uint32_t esp = recomp_runtime.registers.esp;
    const uint32_t record = SIDE_SETUP + SIDE_SIZE * *recomp_memory_u32(esp + 4u);
    uint16_t move;
    memcpy(&move, recomp_memory(record + RECORD_MOVE, 2u), 2u);
    if (enabled && *recomp_memory_u32(esp + 8u) == 1u && *recomp_memory(record + 1u, 1u) == CHRISTIE &&
        *recomp_memory(record + RECORD_CLASS, 1u) == 3u && move == UNTURNED_MOVE) {
        kernel_return_caller_cleanup(0u);
        return;
    }
    sub_0010F230();
}

/* A move ends in the move its row's byte 2 picks from a table (0x6b23a0) whose
   entries past 0xb9 serve each game's own fighters. christie_bank.py renumbers
   hers, but DOA2U has no entry for her 4P+K charge's end in its strike (DOA3
   Japan 0x2cbfd0, entry 0xd0) or for her optional DOA4 slope-throw phases
   (e1/e2 -> fall -> land, and +1 for the victim). */
static void end_move(void)
{
    const uint32_t side = *recomp_memory_u32(recomp_runtime.registers.esp + 4u);
    const uint32_t record = SIDE_SETUP + SIDE_SIZE * side;
    const uint8_t cls = *recomp_memory(record + RECORD_CLASS, 1u);
    uint16_t move;
    memcpy(&move, recomp_memory(record + RECORD_MOVE, 2u), 2u);
    sub_0010EFF0();
    if (!enabled) return;
    if (*recomp_memory(record + 1u, 1u) == CHRISTIE && move == CHARGE_MOVE) {
        put_u16(record + RECORD_MOVE, CHARGE_STRIKE); /* entry 0xd0 is kind 0, her own move, too */
        return;
    }
    if (!edge_throws || side > 1u) return;
    uint16_t e1, e2, fall, land;
    memcpy(&e1, edges + 4u, 2u);
    memcpy(&fall, edges + 6u, 2u);
    memcpy(&land, edges + 8u, 2u);
    memcpy(&e2, edges + EDGE_ROW + 4u, 2u);
    if (cls == 4u && *recomp_memory(record + 1u, 1u) == CHRISTIE) {
        if (move == e1 || move == e2) {
            put_u16(record + RECORD_MOVE, fall);
            recomp_runtime.registers.eax = 0u;
        } else if (move == fall) {
            put_u16(record + RECORD_MOVE, land);
            recomp_runtime.registers.eax = 0u;
        }
    } else if (cls == 10u && *recomp_memory(SIDE_CHARACTER + (side ^ 1u) * SIDE_SIZE, 1u) == CHRISTIE) {
        if (move == (uint16_t)(e1 + 1u) || move == (uint16_t)(e2 + 1u)) {
            put_u16(record + RECORD_MOVE, (uint16_t)(fall + 1u));
            recomp_runtime.registers.eax = 0u;
        } else if (move == (uint16_t)(fall + 1u)) {
            put_u16(record + RECORD_MOVE, (uint16_t)(land + 1u));
            recomp_runtime.registers.eax = 0u;
        }
    }
}

/* continue_play_loser_line has no switch arm for her. Queue her DOA3 Continue
   voice and show her imported subtitles in slot 0 of PTR_DAT_006903c8[6]. */
static void continue_line(void)
{
    const uint32_t loser = (uint32_t)(*recomp_memory(MATCH_WINNER, 1u) ^ 1u);
    if (!enabled || loser > 1u || *recomp_memory(SIDE_CHARACTER + loser * SIDE_SIZE, 1u) != CHRISTIE) {
        sub_000C6750();
        return;
    }
    const RecompRegisters saved_regs = recomp_runtime.registers;
    /* DOA3 0x7c710 chooses between two unconditional rows with rand() % 2. */
    const bool alternate = alternate_continue && CONTINUE_VOICE + 1u - FIRST_VOICE < voice_count &&
        kernel_call_lifted(sub_003352A4, NULL, 0u) % 2u != 0u;
    if (voice_partition != 0u && CONTINUE_VOICE - FIRST_VOICE < voice_count) {
        const uint32_t args[3] = {loser, CONTINUE_VOICE + alternate, 0u};
        kernel_call_lifted(sub_000FC800, args, 3u);
    }
    *recomp_memory_u32(CONTINUE_DURATION) = CONTINUE_FRAMES;
    if (alternate || has_continue_subs) {
        uint32_t saved_subs[CONTINUE_LANGS];
        for (uint32_t i = 0u; i < CONTINUE_LANGS; ++i) {
            saved_subs[i] = *recomp_memory_u32(CONTINUE_SUB_TABLE + 4u * i);
            *recomp_memory_u32(CONTINUE_SUB_TABLE + 4u * i) =
                alternate ? *recomp_memory_u32(alternate_continue + 4u * i) : continue_subs[i];
        }
        const uint32_t args[2] = {0u, CONTINUE_FRAMES};
        kernel_call_lifted(sub_000BAAC0, args, 2u);
        for (uint32_t i = 0u; i < CONTINUE_LANGS; ++i)
            *recomp_memory_u32(CONTINUE_SUB_TABLE + 4u * i) = saved_subs[i];
    }
    recomp_runtime.registers = saved_regs;
    kernel_return_caller_cleanup(0u);
}

/* Partner script op 3 (0xee420) queues voices via 0xfc800 but never calls
   0xbabf0 (intro) or 0xba910 (win) for subtitles. Fire the matching Christie /
   Helena tag-pose subtitle when the partner speaks, keeping 0x8a31a8 on the
   lead's move so 0xbb3d0 does not clear the win subtitle on the next frame. */
static void partner_voice(void)
{
    const uint32_t op = *recomp_memory_u32(recomp_runtime.registers.esp + 4u);
    const uint32_t side = *recomp_memory_u32(PARTNER_VOICE_SIDE);
    const uint32_t state = side == 1u ? PARTNER_STATE_1 : PARTNER_STATE_0;
    const uint16_t sound = op ? get_u16(op + 2u) : 0u;
    const bool active = enabled && helena_poses && pose_subs[0] && pose_subs[1] &&
        helena_subs[0] && helena_subs[1] && side <= 1u &&
        *recomp_memory(state + 0x56u, 1u) == 0u && *recomp_memory(state + 0x58u, 1u) == 0u &&
        sound >= 0x1000u;
    sub_000EE420();
    if (!active) return;
    const uint8_t phase = *recomp_memory(BATTLE_PHASE, 1u);
    if (phase != 1u && phase != 5u) return;
    const uint32_t kind = *recomp_memory_u32(SUBTITLE_KIND);
    uint8_t *const lead_char = recomp_memory(SIDE_CHARACTER + side * SIDE_SIZE, 1u);
    const uint32_t lead_move_addr = SIDE_SETUP + side * SIDE_SIZE + 0x32u;
    const uint16_t lead_move = get_u16(lead_move_addr);
    const RecompRegisters saved_regs = recomp_runtime.registers;
    if (kind == 0u && *lead_char == HELENA && lead_move == TAG_INTRO_HELENA && sound == TAG_INTRO_VOICE) {
        kernel_call_lifted(sub_000BABF0, &side, 1u);
    } else if (kind == 1u && *lead_char == CHRISTIE && lead_move == TAG_WIN_CHRISTIE &&
               sound == TAG_WIN_VOICE_HELENA) {
        *lead_char = HELENA;
        put_u16(lead_move_addr, TAG_WIN_HELENA);
        kernel_call_lifted(sub_000BA910, &side, 1u);
        *lead_char = CHRISTIE;
        put_u16(lead_move_addr, TAG_WIN_CHRISTIE);
        put_u16(WIN_SUBTITLE_MOVE, TAG_WIN_CHRISTIE);
    } else if (kind == 1u && *lead_char == HELENA && lead_move == TAG_WIN_HELENA &&
               sound == TAG_WIN_VOICE_CHRISTIE) {
        *lead_char = CHRISTIE;
        put_u16(lead_move_addr, TAG_WIN_CHRISTIE);
        kernel_call_lifted(sub_000BA910, &side, 1u);
        *lead_char = HELENA;
        put_u16(lead_move_addr, TAG_WIN_HELENA);
        put_u16(WIN_SUBTITLE_MOVE, TAG_WIN_HELENA);
    }
    recomp_runtime.registers = saved_regs;
}

/* Her import's common motions outgrow the 0x130000 bytes fighter_bank_memory_alloc
   gives them; the guest heap only bumps, so the buffer grows at its end or moves. */
static void bank_alloc(void)
{
    sub_000D8500();
    if (!enabled || !common_motions) return;
    uint32_t *data = recomp_memory_u32(COMMON_MOTION_DATA);
    if (xbox_HeapCheckpoint() == *data + DISC_COMMON_ROOM &&
        xbox_HeapAlloc(COMMON_ROOM - DISC_COMMON_ROOM, 4u) == *data + DISC_COMMON_ROOM)
        return;
    const uint32_t moved = xbox_HeapAlloc(COMMON_ROOM, 0x1000u);
    if (moved != 0u) *data = moved;
    else common_motions = false; /* the disc's then: her added reactions play its default motion */
}

/* motion_script_start (0xe00d0) starts a 10-frame height blend (0x8a6d88) for
   DOA3's airborne slam motions 0x2257, 0x227a and 0x227b (236KK's second kick,
   among others), and fighter_motion_pose_sample (0xe3df0) lowers the victim
   from 0x8a6cfc[side]. DOA2U dropped DOA3's per-frame write (Japan 0x990f0 ->
   0x5cbc40) of pelvis_y - floor_y(x, z), leaving 0x8a6cfc at 0 and snapping
   the victim straight to the floor on frame 1 (most visible on downward slopes). */
static void timers_update(void)
{
    sub_000E6090();
    if (!enabled || *recomp_memory(TASKS_SUSPENDED, 1u) != 0u) return;
    if (*recomp_memory(SIDE_CHARACTER, 1u) != CHRISTIE &&
        *recomp_memory(SIDE_CHARACTER + SIDE_SIZE, 1u) != CHRISTIE) return;
    const RecompRegisters saved_regs = recomp_runtime.registers;
    RecompXmm saved_xmm[8];
    RecompMmx saved_mmx[8];
    double saved_fpu[8];
    memcpy(saved_xmm, recomp_runtime.xmm, sizeof saved_xmm);
    memcpy(saved_mmx, recomp_runtime.mmx, sizeof saved_mmx);
    memcpy(saved_fpu, recomp_runtime.fpu_stack, sizeof saved_fpu);
    const uint32_t saved_top = recomp_runtime.fpu_top;
    const uint16_t saved_cw = recomp_runtime.fpu_control_word, saved_cc = recomp_runtime.fpu_status_cc;
    const int saved_cmp = recomp_runtime.fpu_compare, saved_df = recomp_runtime.direction_flag;
    const uint32_t saved_eflags = recomp_runtime.arithmetic_flags;
    for (uint32_t side = 0u; side < 2u; ++side) {
        const uint32_t pelvis = PELVIS_POS + side * PELVIS_STRIDE;
        uint32_t x, z;
        float y;
        memcpy(&x, recomp_memory(pelvis, 4u), 4u);
        memcpy(&y, recomp_memory(pelvis + 4u, 4u), 4u);
        memcpy(&z, recomp_memory(pelvis + 8u, 4u), 4u);
        const uint32_t args[3] = {STAGE_GROUND, x, z};
        kernel_call_lifted(sub_00146E90, args, 3u);
        const double floor_y = recomp_runtime.fpu_stack[recomp_runtime.fpu_top & 7u];
        recomp_runtime.fpu_top = (recomp_runtime.fpu_top + 1u) & 7u;
        const float height = (float)((double)y - floor_y);
        memcpy(recomp_memory(AIRBORNE_HEIGHT + side * 4u, 4u), &height, 4u);
    }
    recomp_runtime.registers = saved_regs;
    memcpy(recomp_runtime.xmm, saved_xmm, sizeof saved_xmm);
    memcpy(recomp_runtime.mmx, saved_mmx, sizeof saved_mmx);
    memcpy(recomp_runtime.fpu_stack, saved_fpu, sizeof saved_fpu);
    recomp_runtime.fpu_top = saved_top;
    recomp_runtime.fpu_control_word = saved_cw;
    recomp_runtime.fpu_status_cc = saved_cc;
    recomp_runtime.fpu_compare = saved_cmp;
    recomp_runtime.direction_flag = saved_df;
    recomp_runtime.arithmetic_flags = saved_eflags;
}

/* command_op_own_move_is, op 0x13, tests the current move, and no DOA2U
   fighter's records use it. Hers mark the move with PREVIOUS_MOVE for DOA3's
   op 0x16, which tests the move before it: her running 2K slide. */
static void move_test(void)
{
    const uint32_t state = *recomp_memory_u32(recomp_runtime.registers.esp + 4u);
    const uint32_t cursor = *recomp_memory_u32(state); /* the operand's high byte, read backwards */
    const uint16_t operand = (uint16_t)(*recomp_memory(cursor, 1u) << 8 | *recomp_memory(cursor - 1u, 1u));
    if (!(operand & PREVIOUS_MOVE)) {
        sub_0001A5B0();
        return;
    }
    uint16_t previous;
    memcpy(&previous, recomp_memory(PREVIOUS_MOVES + 2u * *recomp_memory(COMMAND_SIDE, 1u), 2u), 2u);
    *recomp_memory_u32(state) = cursor - 2u;
    if (previous != (operand & ~PREVIOUS_MOVE)) *recomp_memory(state + 4u, 1u) = 1u;
    kernel_return_caller_cleanup(0u);
}

/* With the third row, Character Select's Select/Back legend sits lower. */
static void message_draw(void)
{
    const uint32_t scene = *recomp_memory_u32(SCENE_TABLE) + SCENE_ROW * *recomp_memory(SCENE_CURRENT, 1u);
    if (!enabled || !extra_slot || *recomp_memory_u32(MESSAGE_KIND) != LEGEND_ONLY ||
        *recomp_memory_u32(scene + 4u) != SELECT_UPDATE) {
        sub_000A0B70();
        return;
    }
    uint32_t *height = recomp_memory_u32(BACK_BUFFER_HEIGHT);
    *height += LEGEND_DROP; /* in this kind the legend's y is the only reader */
    sub_000A0B70();
    *height -= LEGEND_DROP;
}

static void hold_link_apply(void)
{
    const uint8_t side = *recomp_memory(recomp_runtime.registers.esp + 4u, 1u);
    if (!enabled || link_bytes == 0u || side > 1u || *recomp_memory(SIDE_CHARACTER + side * SIDE_SIZE, 1u) != CHRISTIE) {
        sub_001091B0();
        return;
    }
    uint8_t *table = recomp_memory(LINK_TABLE, link_bytes), saved[sizeof links];
    memcpy(saved, table, link_bytes);
    memcpy(table, links, link_bytes);
    sub_001091B0();
    memcpy(table, saved, link_bytes);
    memcpy(recomp_memory(LINK_COPY, link_bytes), links, link_bytes);
    for (uint32_t kept = 0u; kept < 2u; ++kept) {
        uint32_t *row = recomp_memory_u32(LINK_KEPT + 4u * kept);
        if (*row >= LINK_TABLE && *row < LINK_TABLE + link_bytes) *row += LINK_COPY - LINK_TABLE;
    }
}

/* Optional DOA4 slope throws (edges.bin): stand in for the first two rows of
   g_ledge_throw_table (0x4417f0) only when Christie is the thrower, so Zack's
   own rows at slots 0..1 stay intact when he throws her. */
static void with_edge_rows(RecompFunction fn)
{
    uint8_t *table = recomp_memory(LEDGE_TABLE, sizeof edges), saved[sizeof edges];
    memcpy(saved, table, sizeof edges);
    memcpy(table, edges, sizeof edges);
    fn();
    memcpy(table, saved, sizeof edges);
}

static void ledge_try(void)
{
    const uint32_t side = *recomp_memory(recomp_runtime.registers.esp + 4u, 1u);
    if (enabled && edge_throws && side < 2u && *recomp_memory(SIDE_CHARACTER + side * SIDE_SIZE, 1u) == CHRISTIE)
        with_edge_rows(sub_0010BEC0);
    else sub_0010BEC0();
}

static void ledge_phase(void)
{
    const uint32_t side = *recomp_memory(recomp_runtime.registers.esp + 4u, 1u);
    if (enabled && edge_throws && side < 2u) {
        const uint32_t who = *recomp_memory(SIDE_SETUP + side * SIDE_SIZE + RECORD_VICTIM, 1u) == 0u ? side : (side ^ 1u);
        if (*recomp_memory(SIDE_CHARACTER + who * SIDE_SIZE, 1u) == CHRISTIE) {
            with_edge_rows(sub_0010BA60);
            return;
        }
    }
    sub_0010BA60();
}

static void ledge_fall(void)
{
    if (enabled && edge_throws) {
        bool her = false;
        for (uint32_t s = 0u; s < 2u; ++s) {
            const uint32_t rec = SIDE_SETUP + s * SIDE_SIZE;
            const uint32_t opp = SIDE_SETUP + (s ^ 1u) * SIDE_SIZE;
            const uint8_t cls = *recomp_memory(rec + RECORD_CLASS, 1u);
            const uint8_t ocls = *recomp_memory(opp + RECORD_CLASS, 1u);
            if (*recomp_memory(rec + 1u, 1u) == CHRISTIE &&
                ((*recomp_memory(rec + RECORD_VICTIM, 1u) == 0u && (cls == 4u || cls == 6u)) ||
                 (*recomp_memory(opp + RECORD_VICTIM, 1u) == 1u && (ocls == 10u || ocls == 11u))))
                her = true;
        }
        if (her) {
            with_edge_rows(sub_0010EBE0);
            return;
        }
    }
    sub_0010EBE0();
}

/* On The White Storm's lower ice cavern (stage 3), 0x2f120 and 0x2f2e0 check
   character id <= 0x11 for the six 4-phase ride-down fighters (0x6d..0x74),
   skipping Christie (0x14) and falling back to the generic cavern camera.
   Match her thrower side and return Tengu's 27f/60f fall camera (0x74), which
   tracks her ~17-25f cliff drop and shares her fup facing (no op 0x84). */
static bool her_white_storm_fall(void)
{
    if (!enabled || !edge_throws) return false;
    const uint8_t area = *recomp_memory(STAGE_AREA, 1u);
    if (*recomp_memory(STAGE_IDS + area, 1u) != WHITE_STORM_LOWER) return false;
    uint16_t e1, e2, fall, land, fup;
    memcpy(&e1, edges + 4u, 2u);
    memcpy(&fall, edges + 6u, 2u);
    memcpy(&land, edges + 8u, 2u);
    memcpy(&fup, edges + 10u, 2u);
    memcpy(&e2, edges + EDGE_ROW + 4u, 2u);
    for (uint32_t side = 0u; side < 2u; ++side) {
        const uint32_t rec = SIDE_SETUP + side * SIDE_SIZE;
        if (*recomp_memory(rec + 1u, 1u) != CHRISTIE || *recomp_memory(rec + RECORD_VICTIM, 1u) != 0u) continue;
        const uint8_t cls = *recomp_memory(rec + RECORD_CLASS, 1u);
        if (cls != 4u && cls != 10u) continue;
        uint16_t move;
        memcpy(&move, recomp_memory(rec + RECORD_MOVE, 2u), 2u);
        if (move == e1 || move == e2 || move == fall || move == land || move == fup) return true;
    }
    return false;
}

static void stage_drop_has_cam(void)
{
    sub_0002F120();
    if (recomp_runtime.registers.eax == 0u && her_white_storm_fall())
        recomp_runtime.registers.eax = 1u;
}

static void stage_drop_cam(void)
{
    sub_0002F2E0();
    if (recomp_runtime.registers.eax == 0xffffffffu && her_white_storm_fall())
        recomp_runtime.registers.eax = WHITE_STORM_FALL_CAMERA;
}

/* DOA2U only enters phase 4 (fup) on The White Storm (stage 0), whose cliff
   drops 17.85 m to the ice cavern floor (every DOA2U 4-phase fup lands at
   -17.85 m). DOA4's 0x1e6/0x1e7 lands at -6.03 m, leaving both fighters 11.82 m
   above the cavern floor until move end releases danger_flag. Add the missing
   -11.82 m quadratically across the fall (frames 25..51) and hold it through
   the landing on all five floor-relative pose Y slots (root + 4 IK limbs). */
static void pose_sample(void)
{
    const uint32_t esp = recomp_runtime.registers.esp;
    const uint32_t side = *recomp_memory_u32(esp + 4u);
    const uint32_t pose = *recomp_memory_u32(esp + 8u);
    const int32_t frame = (int32_t)*recomp_memory_u32(esp + 12u);
    sub_000E3DF0();
    if (!enabled || side > 1u || pose == 0u) return;
    const uint32_t record = SIDE_SETUP + side * SIDE_SIZE;
    uint16_t move;
    memcpy(&move, recomp_memory(record + RECORD_MOVE, 2u), 2u);
    /* 6F+K (mot 0xed) spins 0->180 itself through frame ~42; smoothstep an extra
       180 deg across frames 24..44 so the turn finishes on one leg as both feet
       plant (f44) and holds 180 deg so crouch/standup have zero foot slide. */
    if (*recomp_memory(record + 1u, 1u) == CHRISTIE &&
        (move == MOVE_6FK_1 || move == MOVE_6FK_2) && frame > (int32_t)SPIN_6FK_START) {
        const int32_t n = (int32_t)SPIN_6FK_FRAMES;
        const int32_t s = frame >= (int32_t)(SPIN_6FK_START + SPIN_6FK_FRAMES)
            ? n : (frame - (int32_t)SPIN_6FK_START);
        int32_t delta = (int32_t)(((int64_t)0x8000 * s * s * (3 * n - 2 * s)) / ((int64_t)n * n * n));
        if (*recomp_memory(SIDE_FACING_SIGN + side, 1u) == 1u) delta = -delta;
        const RecompRegisters saved_regs = recomp_runtime.registers;
        uint32_t *const active_pose = recomp_memory_u32(POSE_ACTIVE_PTR + side * 4u);
        uint32_t *const yaw_ref = recomp_memory_u32(POSE_YAW_REF + side * 4u);
        const uint32_t saved_pose = *active_pose, saved_ref = *yaw_ref;
        *active_pose = pose;
        const uint32_t pelvis_args[2] = {side, (uint32_t)(-delta)};
        const uint32_t limb_args[2] = {side, (uint32_t)(delta)};
        kernel_call_lifted(sub_000DFBD0, pelvis_args, 2u);
        kernel_call_lifted(sub_000DCBC0, limb_args, 2u);
        *active_pose = saved_pose;
        *yaw_ref = saved_ref;
        recomp_runtime.registers = saved_regs;
        return;
    }
    if (!edge_throws || frame <= (int32_t)FUP_DROP_START) return;
    uint16_t fup;
    memcpy(&fup, edges + 10u, 2u);
    if (fup == 0xffffu) return;
    const uint8_t cls = *recomp_memory(record + RECORD_CLASS, 1u);
    const bool hers = (cls == 4u && *recomp_memory(record + 1u, 1u) == CHRISTIE && move == fup) ||
        (cls == 10u && *recomp_memory(SIDE_CHARACTER + (side ^ 1u) * SIDE_SIZE, 1u) == CHRISTIE &&
         move == (uint16_t)(fup + 1u));
    if (!hers) return;
    float dy = -11.82f;
    if (frame < (int32_t)FUP_DROP_END) {
        const float u = (float)(frame - (int32_t)FUP_DROP_START) /
            (float)(FUP_DROP_END - FUP_DROP_START);
        dy *= u * u;
    }
    /* Root Y at +0x04 and the four IK limb Y coordinates at +0x38, stride 0x24. */
    for (uint32_t i = 0u; i < 5u; ++i) {
        const uint32_t off = i == 0u ? 0x04u : (0x38u + (i - 1u) * 0x24u);
        float y;
        memcpy(&y, recomp_memory(pose + off, 4u), 4u);
        y += dy;
        memcpy(recomp_memory(pose + off, 4u), &y, 4u);
    }
}

/* adx_voice_play or adx_voice_play_3d (thiscall, ECX the two players) with
   the stand-in for one of her cues; the id is the argument at esp + offset. */
static void play_voice(RecompFunction play, uint32_t offset)
{
    const uint32_t argument = recomp_runtime.registers.esp + offset, players = recomp_runtime.registers.ecx;
    const uint32_t id = *recomp_memory_u32(argument);
    if (!enabled || voice_partition == 0u || id < FIRST_VOICE || id - FIRST_VOICE >= voice_count) {
        play();
        return;
    }
    voice_entry = (int)(id - FIRST_VOICE);
    *recomp_memory_u32(argument) = STAND_IN;
    play(); /* pops its arguments */
    voice_entry = -1;
    for (uint32_t i = 0u; i < 2u; ++i) { /* the player keeps the id it plays: hers, not the stand-in */
        uint32_t *played = recomp_memory_u32(*recomp_memory_u32(players + 4u * i) + 4u);
        if (*played == STAND_IN) *played = id;
    }
}

static void voice_play(void) { play_voice(sub_000FBD60, 4u); }
static void voice_play_3d(void) { play_voice(sub_000FBFF0, 8u); }

static void start_afs(void)
{
    const uint32_t esp = recomp_runtime.registers.esp;
    uint32_t *partition = recomp_memory_u32(esp + 8u), *entry = recomp_memory_u32(esp + 12u);
    if (voice_entry < 0 || *partition != VOICE_PARTITION || *entry != (STAND_IN & 0x7fffu)) {
        sub_002FDC30();
        return;
    }
    *recomp_memory_u32(PARTITIONS + 4u * HER_PARTITION) = voice_partition; /* each time: an ADXF reset clears it */
    *partition = HER_PARTITION;
    *entry = (uint32_t)voice_entry;
    sub_002FDC30();
    *partition = VOICE_PARTITION;
    *entry = STAND_IN & 0x7fffu;
}

static void award_costumes(void) { unless_player_is_her(sub_000DC640); }
static void award_characters(void) { unless_player_is_her(sub_000DC100); }
static void award_other(void) { unless_player_is_her(sub_000DC2D0); }
static void award_sparring(void) { unless_player_is_her(sub_000DC4C0); }

/* Swap Christie's relocated command list into stat slot 0 (which her
   g_character_to_stat_index entry maps to) for the duration of a Pause Command
   List or Sparring Exercise call. Save/restore makes nested calls re-entrant. */
static void with_command_list(RecompFunction fn)
{
    uint32_t *const pages = recomp_memory_u32(CMD_LIST_PAGES);
    uint32_t *const counts = recomp_memory_u32(CMD_LIST_COUNTS);
    uint32_t *const titles = recomp_memory_u32(CMD_LIST_TITLES);
    uint32_t *const jp_widths = recomp_memory_u32(CMD_LIST_JP_WIDTHS);
    const uint32_t saved_pages = *pages, saved_counts = *counts;
    const uint32_t saved_titles = *titles, saved_jp = *jp_widths;
    *pages = cmd_list_pages;
    *counts = cmd_list_counts;
    *titles = cmd_list_title;
    *jp_widths = 0u;
    fn();
    *pages = saved_pages;
    *counts = saved_counts;
    *titles = saved_titles;
    *jp_widths = saved_jp;
}

static void cmd_list_for_side(RecompFunction fn)
{
    const uint8_t side = *recomp_memory(recomp_runtime.registers.esp + 4u, 1u);
    if (enabled && has_command_list && side < 4u &&
        *recomp_memory(SIDE_CHARACTER + side * SIDE_SIZE, 1u) == CHRISTIE)
        with_command_list(fn);
    else fn();
}

static void cmd_list_for_character(RecompFunction fn)
{
    const uint8_t character = *recomp_memory(recomp_runtime.registers.esp + 4u, 1u);
    if (enabled && has_command_list && character == CHRISTIE) with_command_list(fn);
    else fn();
}

static void cmd_list_match(void)
{
    const uint32_t record = *recomp_memory_u32(recomp_runtime.registers.esp + 4u);
    if (enabled && has_command_list && record != 0u && *recomp_memory(record + 1u, 1u) == CHRISTIE)
        with_command_list(sub_0028B4C0);
    else sub_0028B4C0();
}

static void cmd_list_sync(void) { cmd_list_for_side(sub_0028B3A0); }
static void cmd_list_next_todo(void) { cmd_list_for_character(sub_0028B590); }
static void cmd_list_next(void) { cmd_list_for_character(sub_0028B760); }
static void cmd_list_input(void) { cmd_list_for_side(sub_0028B8F0); }
static void cmd_list_exercise_hud(void) { cmd_list_for_side(sub_0028D3C0); }
static void cmd_list_draw(void) { cmd_list_for_side(sub_0028D580); }
static void cmd_list_exercise_draw(void) { cmd_list_for_side(sub_0028D960); }

RecompFunction recomp_christie_lookup_manual(uint32_t guest_address)
{
    switch (guest_address) {
    case BUILD_GRID: return build_grid;
    case SHOW_PREVIEW: return show_preview;
    case 0x00129f00u: return tag_line;
    case 0x0012a100u: return tag_detail;
    case 0x0012ec80u: return tag_icon;
    case 0x0028a110u: return dummy_step;
    case 0x0028a8d0u: return dummy_reply;
    case 0x00097c90u: return dummy_draw;
    case 0x00292050u: return dummy_menu;
    case 0x000f35d0u: return launch_speed;
    case 0x000f4be0u: return launch_start;
    case 0x000f5ad0u: return launch_step;
    case 0x000638e0u: return joint_relocate_extra;
    case RUMBLE_ROW: return rumble_row;
    case START_READ: return start_read;
    case REPEAT_DOWN: return repeat_down;
    case RESOLVE_RANDOM: return resolve_random;
    case UNLOCKED_ROWS:
    case UNLOCKED_ROWS_JUMP: return unlocked_rows;
    case STATS_START: return stats_start;
    case STATS_WIN: return stats_win;
    case STATS_LOSS: return stats_loss;
    case STATS_DRAW: return stats_draw;
    case AWARD_COSTUMES: return award_costumes;
    case AWARD_CHARACTERS: return award_characters;
    case AWARD_OTHER: return award_other;
    case AWARD_SPARRING: return award_sparring;
    case ALL_COSTUMES_UNLOCKED: return all_costumes_unlocked;
    case SINGLE_PLAYS: return single_plays;
    case MATCH_PLAYS: return match_plays;
    case SHUFFLE_OPPONENTS: return shuffle_opponents;
    case TIME_ATTACK_SELECT: return time_attack_select;
    case TIME_ATTACK_TAG_SELECT: return time_attack_tag_select;
    case TAG_BATTLE_SELECT: return tag_battle_select;
    case RECORD_RANKS: return record_ranks;
    case LIVE_RECORD: return live_record;
    case LIVE_BOARD: return live_board;
    case MOTION_LOAD: return motion_load;
    case PATCH_READY: return patch_ready;
    case TAG_PLAYS: return tag_plays;
    case AI_STEP: return ai_step;
    case AI_ENTRY: return ai_entry;
    case MESSAGE_DRAW: return message_draw;
    case CONDITION_MATCH: return condition_match;
    case FACING_TURN: return facing_turn;
    case MOVE_TEST: return move_test;
    case END_MOVE: return end_move;
    case CONTINUE_LINE: return continue_line;
    case PARTNER_VOICE: return partner_voice;
    case BANK_ALLOC: return bank_alloc;
    case TIMERS_UPDATE: return timers_update;
    case CHOOSE: return choose_character;
    case HOLD_LINK_APPLY: return hold_link_apply;
    case LEDGE_TRY: return ledge_try;
    case LEDGE_PHASE: return ledge_phase;
    case LEDGE_FALL: return ledge_fall;
    case STAGE_DROP_HAS_CAM: return stage_drop_has_cam;
    case STAGE_DROP_CAM: return stage_drop_cam;
    case POSE_SAMPLE: return pose_sample;
    case BANK_FILE: return bank_file;
    case BANK_PRELOAD: return bank_preload;
    case AI_REPLY: return ai_reply;
    case PANEL_FACE: return panel_face;
    case AI_COMEBACK: return ai_comeback;
    case VOICE_PLAY: return voice_play;
    case VOICE_PLAY_3D: return voice_play_3d;
    case START_AFS: return start_afs;
    case CMD_LIST_SYNC: return cmd_list_sync;
    case CMD_LIST_MATCH: return cmd_list_match;
    case CMD_LIST_NEXT_TODO: return cmd_list_next_todo;
    case CMD_LIST_NEXT: return cmd_list_next;
    case CMD_LIST_INPUT: return cmd_list_input;
    case CMD_LIST_EXERCISE_HUD: return cmd_list_exercise_hud;
    case CMD_LIST_DRAW: return cmd_list_draw;
    case CMD_LIST_EXERCISE_DRAW: return cmd_list_exercise_draw;
    default: return NULL;
    }
}
