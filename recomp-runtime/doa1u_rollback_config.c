/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "doa1u_rollback_config.h"

/* Core fight simulation RAM hashed for DOA1U rollback desync checks. */
static const RecompRamRange doa1u_hash_kept[] = {
    {0x002bf000u, 0x002fdd60u}, /* initialized .data touched during fights */
    {0x00300000u, 0x0034b000u}, /* core fight sim, fighters, FSM, anim, KO replay */
    {0x006ea8d4u, 0x006ec260u}, /* fiber slots 4 and 6 fight state */
};

/* Host-local / cosmetic / UI / wall-clock bytes inside doa1u_hash_kept[],
   excluded from cross-peer desync hashes (strictly sorted, non-overlapping).
   Every range is verified against Doa1.xbe lifted code and 2-player dumps. */
static const RecompRamRange doa1u_hash_own[] = {
    {0x002e670cu, 0x002e6710u}, /* loc_000826EF: GetTickCount() for 1s link-status poll */
    {0x002f2758u, 0x002f2780u}, /* sub_0009EA00: static 2-vertex DrawVerticesUP(0x166270) scratch for 2D UI box borders (local pause/quit dialog; written before every draw, read only by draw) */
    {0x002f538cu, 0x002f5390u}, /* CXHVEngine (0x2f5380) +0x0c DPC/work pending flag */
    {0x002f53b8u, 0x002f53c0u}, /* CXHVEngine (0x2f5380) KTIMER 64-bit DueTime (DPC sub_000B97B7) */
    {0x002f5548u, 0x002f554cu}, /* XHV subobject (0x2f553c, vtable 0x282298) +0x0c pending flag */
    {0x002fcc80u, 0x002fcc84u}, /* MSVC __security_cookie initialized from boot entropy */
    {0x003035c0u, 0x00303680u}, /* sub_0001A940/sub_0001AA80 (slot 11): 12x0x10 stage tex anim cursors */
    {0x003047b4u, 0x003047b5u}, /* sub_0001C1B0: stage ambient camera state driven by XNetRandom */
    {0x00304824u, 0x00304828u}, /* sub_0001C1B0: stage ambient camera angle copied from 0x304944 */
    {0x00304870u, 0x00304874u}, /* sub_0001C1B0: stage ambient camera pitch driven by XNetRandom */
    {0x00304944u, 0x00304948u}, /* sub_0001C1B0: XNetRandom stage ambient phase */
    {0x003049e8u, 0x003049ecu}, /* sub_0001C1B0: stage ambient camera height driven by XNetRandom */
    {0x00305112u, 0x00305113u}, /* recomp_0001.c: character-select UI blink counter leftover */
    {0x00305468u, 0x0030546au}, /* recomp_0001.c: character-select UI cursor/slot leftover */
    {0x00305478u, 0x0030547cu}, /* loc_00024524: host-only msg0f send GetTickCount() */
    {0x003054b8u, 0x003054bcu}, /* recomp_0001.c: character-select UI timer leftover */
    {0x0030590cu, 0x00305b0au}, /* sub_00030BC0/00030370: local profile char play counts & 9x9x6 matchup stats */
    {0x0030f9b4u, 0x0030f9bcu}, /* g_player_pad_index[2]: local/remote pad slot mapping (7/8 vs 8/7) */
    {0x003139d4u, 0x003139dcu}, /* sub_00038180: total play-time minutes (0x3139d4) and seconds (0x3139d8) */
    {0x00331500u, 0x00331900u}, /* loc_0002CD10: Live UI UTF-16 button prompt buffer (1024 B) */
    {0x00331910u, 0x00331b10u}, /* sub_0002CF50/CFE0: Live UI UTF-16 status string buffer (512 B) */
    {0x00331b18u, 0x00331f18u}, /* loc_0002CD10: Live UI UTF-16 secondary prompt buffer (1024 B) */
    {0x003321e0u, 0x003321e4u}, /* loc_0002FDC3: g_local_fighter_side (0 on P1, 1 on P2) */
    {0x003321ecu, 0x003321f0u}, /* loc_000330BD: local/opponent online rating UI (sub_000790D0 +0x08) */
    {0x003321f8u, 0x003321fcu}, /* loc_000330BD: local/opponent online rating UI (sub_000790D0 +0x2c) */
    {0x00332200u, 0x00332204u}, /* loc_0003311E: local online win streak UI (sub_00075460) */
    {0x00332208u, 0x0033220cu}, /* loc_000330BD: local/opponent online rating UI (sub_000790D0 +0x04) */
    {0x00332270u, 0x00332274u}, /* loc_000330BD: local/opponent online rating UI (sub_000790D0 +0x10) */
    {0x00332278u, 0x0033227cu}, /* loc_000330BD: local/opponent online rating UI (sub_000790D0 +0x28) */
    {0x00332280u, 0x00332284u}, /* loc_000330BD: local/opponent online rating UI (sub_000790D0 +0x20) */
    {0x003322bcu, 0x003322ccu}, /* loc_000330BD: local/opponent online rating UI (+0x1c/+0x0c/+0x00/+0x24) */
    {0x00332830u, 0x00332970u}, /* sub_000356F0: 16x0x14 stage tex-swap queue fed by slot 11 */
    {0x00334828u, 0x0033482cu}, /* sub_00038180: total play-time frame counter (0..59) since boot */
    {0x0033489cu, 0x003348a0u}, /* g_frontend_active_pad: host-local active controller port */
    {0x0034ad54u, 0x0034ad56u}, /* sub_0004D4B0: profile total play-time sub-minute counters */
};

/* Zeroed at session start so both peers begin with matching pads, clean scratch,
   and no post-match victory-pose leftovers from the previous match. */
static const RecompRamRange doa1u_session_clear_ranges[] = {
    {0x00301e50u, 0x00301e54u}, /* loc_0001690A fighter prev state-duration counter[2] (not reset between matches) */
    {0x00301f98u, 0x00301f99u}, /* sub_00016D5F input ring lag-2 slot (loc_00016568 only zeroes 0x302398) */
    {0x0030226cu, 0x00302270u}, /* loc_0001690A fighter curr state-duration counter[2] (copied to 0x301e50 on init) */
    {0x003026d8u, 0x003026d9u}, /* sub_00016D5F input ring lag-1 slot (left over from previous match) */
    {0x003047c0u, 0x003047ccu}, /* sub_00022CB0 write-before-read camera scratch (left over from demo) */
    {0x00304a20u, 0x00304b88u}, /* loc_0001EF70 camera copy of fighters' 15 bone positions (2 x 0xb4, victory leftover) */
    {0x003076f0u, 0x00307858u}, /* sub_00034830 sphere hurtbox centres A (2 x 15 x 12 B, victory leftover) */
    {0x0030aac0u, 0x0030ad90u}, /* sub_00034A3D capsule hurtbox ends (2 x 15 x 24 B, victory leftover) */
    {0x0030ad98u, 0x0030ae10u}, /* sub_000348C0 sphere hurtbox radii B (2 x 15 x 4 B, victory leftover) */
    {0x0030c258u, 0x0030c3c0u}, /* fighters' 15-bone world positions (2 x 0xb4, victory leftover) */
    {0x0030c518u, 0x0030c680u}, /* sub_000348C0 sphere hurtbox centres B (2 x 15 x 12 B, victory leftover) */
    {0x0030c688u, 0x0030c7f0u}, /* sub_000340B0 collision sphere centres (2 x 15 x 12 B, victory leftover) */
    {0x0030d820u, 0x0030d898u}, /* sub_00034A3D capsule hurtbox radii (2 x 15 x 4 B, victory leftover) */
    {0x00314520u, 0x00314598u}, /* sub_00034830 sphere hurtbox radii A (2 x 15 x 4 B, victory leftover) */
    {0x00336e48u, 0x00336ec0u}, /* sub_00041A10 fighter root motion stream pointers (2 x 0x3c, victory leftover) */
    {0x00336f3cu, 0x00336f5cu}, /* sub_00041A10 fighter limb-pos stream pointers (2 x 0x10, victory leftover) */
    {0x00336fb8u, 0x00337120u}, /* sub_0003F4E0/406F0 fighter bone translations (2 x 0xb4, victory leftover) */
    {0x00337198u, 0x00347ea8u}, /* KO replay ring buffer (2 x 210 x 0xa4 B, not cleared on rematch) */
    {0x00347ec8u, 0x00347ecau}, /* sub_00041A10 fighter motion stream prefetch flag (2 B, victory leftover) */
    {0x00347ef4u, 0x00347efcu}, /* sub_00041A10/40440 fighter motion frame pointers (2 x 4 B, victory leftover) */
    {0x00347f08u, 0x00348070u}, /* sub_00040764/41BBB fighter bone translation cache (2 x 0xb4, victory leftover) */
    {0x0034814cu, 0x0034816cu}, /* sub_00041A10 fighter limb-rot stream pointers (2 x 0x10, victory leftover) */
    {0x00348210u, 0x00348270u}, /* sub_00041C2F fighter bone orientation cache (2 x 0x30, victory leftover) */
    {0x00348318u, 0x0034831au}, /* KO replay ring write index (not cleared on rematch) */
    {0x003487ecu, 0x0034880cu}, /* sub_00040929/41C7D fighter bone rotation cache (2 x 0x10, victory leftover) */
    {0x00348850u, 0x003488d0u}, /* sub_0003F000 prefetched bone quaternion cache (2 x 4 x 0x10, victory leftover) */
    {0x00348900u, 0x00348930u}, /* sub_000340B0 P0 active attack hitbox capsules (2 x 24 B, victory leftover) */
    {0x00348960u, 0x00348990u}, /* sub_000340B0 P1 active attack hitbox capsules (2 x 24 B, victory leftover) */
    {0x003489a8u, 0x00348b10u}, /* fighter world bone coordinates (2 x 0xb4, victory leftover) */
    {0x00348be0u, 0x00348be8u}, /* loc_000456CC P0 look-at yaw/pitch angles (victory leftover) */
    {0x00348c58u, 0x00348c60u}, /* loc_000456CC P1 look-at yaw/pitch angles (victory leftover) */
    {0x00348d30u, 0x003495b0u}, /* sub_0003F561 fighter per-bone transform/angle tables (2 x 0x440, victory leftover) */
    {0x003495c0u, 0x00349d40u}, /* fighter 15 x 4x4 bone matrices (2 x 15 x 0x40, victory leftover) */
    {0x00349e60u, 0x00349ec0u}, /* loc_00011450 fighter limb current positions (2 x 4 x 12 B, victory leftover) */
    {0x00349edcu, 0x00349ef4u}, /* loc_00045660 fighter look-at reference positions (2 x 12 B, victory leftover) */
    {0x00349f08u, 0x00349f68u}, /* loc_00011450 fighter limb frame-delta velocities (2 x 4 x 12 B, victory leftover) */
    {0x00349ff8u, 0x0034a058u}, /* loc_00011450 fighter limb prev-frame positions (2 x 4 x 12 B, victory leftover) */
    {0x006e9a90u, 0x006e9b40u}, /* g_pad_state slots 0..3 (4 x 0x2c) */
    {0x006e9bc4u, 0x006e9c1cu}, /* g_pad_state slots 7..8 (2 x 0x2c) */
};

/* Host-scheduled guest RAM ranges ignored by DOA1U SyncTest.
   Every range here is confirmed directly against Doa1.xbe lifted code and
   live SyncTest verification. */
static const RecompRamRange doa1u_synctest_ram_ignore[] = {
    /* sub_000521C0 / sub_000521E0: per-fiber QPC profiling timestamps
       (+0x10..+0x1f of each 0x20-byte slot in 0x006e95c0[0..17]) and the
       trailing end-of-frame QPC pair at 0x006e9810..0x006e9820. */
    {0x006e95d0u, 0x006e95e0u},
    {0x006e95f0u, 0x006e9600u},
    {0x006e9610u, 0x006e9620u},
    {0x006e9630u, 0x006e9640u},
    {0x006e9650u, 0x006e9660u},
    {0x006e9670u, 0x006e9680u},
    {0x006e9690u, 0x006e96a0u},
    {0x006e96b0u, 0x006e96c0u},
    {0x006e96d0u, 0x006e96e0u},
    {0x006e96f0u, 0x006e9700u},
    {0x006e9710u, 0x006e9720u},
    {0x006e9730u, 0x006e9740u},
    {0x006e9750u, 0x006e9760u},
    {0x006e9770u, 0x006e9780u},
    {0x006e9790u, 0x006e97a0u},
    {0x006e97b0u, 0x006e97c0u},
    {0x006e97d0u, 0x006e97e0u},
    {0x006e97f0u, 0x006e9800u},
    {0x006e9810u, 0x006e9820u},
    /* sub_00052C60 / sub_00052D30 / main_loop (0x00053090): wall-clock QPC
       frame timing, FPS ring buffer, and GetTickCount() at 0x006ea874. */
    {0x006e9c20u, 0x006e9c38u},
    {0x006ea838u, 0x006ea880u},
};

const RecompGameRollbackConfig recomp_game_rollback_doa1u = {
    .state = {
        .match_mode_addr = 0x0030c680u,        /* g_scene_mode: 1 = Battle */
        .match_mode_value = 1u,
        .match_exclude_addr = 0x0030ae30u,     /* g_battle_submode: 4 = Attract demo */
        .match_exclude_value = 4u,
        .tasks_suspended_addr = 0x0030ae36u,   /* g_lockstep_tasks_paused */
        .round_timer_addr = 0x0030d8eau,       /* g_round_timer_seconds */
        .fighter_life_addr = 0x0030d9c0u,      /* g_fighters[0].life (+0x20), stride 0x58 */
        .fighter_life_stride = 0x58u,
        .round_live_battle_state_addr = 0x0033227cu, /* g_battle_state: 1 = Fighting */
        .round_live_battle_state_value = 1u,
        .round_live_phase_addr = 0x0030ae18u,  /* g_fight_phase: 1 = Fighting */
        .round_live_phase_value = 1u,

        .pause_menu_open_addr = 0u,
        .online_pause_open_addr = 0x009237e0u, /* g_online_pause_menu_open */
        .sparring_menu_open_addr = 0u,
        .battle_demo_scene_addr = 0u,
        .battle_players_addr = 0u,
        .battle_players_max = 0u,
        .battle_game_mode_addr = 0u,
        .watch_mode_first = 0u,
        .watch_mode_last = 0u,
        .battle_state_addr = 0x0033227cu,
        .battle_state_fight = 1u,
        .battle_state_round_end = 2u,
        .fight_phase_addr = 0x0030ae18u,
        .fight_phase_paused = 6u,

        .session_players = 0x00912a40u,        /* g_session_player_record_ptrs[8] */
        .session_player_count = 0x0090315cu,   /* g_session_player_count */
        .session_player0_flags = 0x00902ec4u,  /* g_session_players[0] + 0x5c */
        .session_player_stride = 0x5eu,
        .online_users = 0u,
        .local_xuid = 0x0091298cu,             /* g_local_xuid */
        .lockstep_flags = 0x00903cd4u,         /* g_online_lockstep_flags */
        .lockstep_player0 = 0x00902da8u,       /* g_lockstep_player0_id */
        .lockstep_player1 = 0x00902db0u,       /* g_lockstep_player1_id */
        .online_host_task = 0x009150ccu,       /* g_online_host_task */
        .frontend_active_pad = 0x0033489cu,    /* g_frontend_active_pad */

        .game_mode_addr = 0x003139cbu,         /* g_game_mode */
        .frontend_scene_addr = 0x0030c680u,    /* g_scene_mode */
        .frontend_scene_table_addr = 0x0033227cu, /* g_battle_state */
        .live_pages_addr = 0u,
        .live_overlay_pages_addr = 0u,
        .live_screen_direct_addr = 0x0091f590u, /* g_live_screen */
        .live_overlay_direct_addr = 0x009237e0u, /* g_online_pause_menu_open */
        .live_overlay_save_addr = 0x009237e0u,  /* close rollback window while online pause overlay is open */
        .live_page_names = NULL,
        .live_page_name_count = 0u,
        .live_page_save_mask = 0u,
        .match_role_addr = 0u,
    },
    .fight = {
        .hash_kept = doa1u_hash_kept,
        .hash_kept_count = sizeof doa1u_hash_kept / sizeof *doa1u_hash_kept,
        .hash_own = doa1u_hash_own,
        .hash_own_count = sizeof doa1u_hash_own / sizeof *doa1u_hash_own,
        .window_start_frame = 10u,
        .session_clear_ranges = doa1u_session_clear_ranges,
        .session_clear_range_count = sizeof doa1u_session_clear_ranges / sizeof *doa1u_session_clear_ranges,
        .round_start_clear_ranges = NULL,
        .round_start_clear_range_count = 0u,
        .test_flip_address = 0x0030d9c0u,      /* g_fighters[0].life */
    },
    .synctest = {
        .ram_ignore = doa1u_synctest_ram_ignore,
        .ram_ignore_count = sizeof doa1u_synctest_ram_ignore / sizeof *doa1u_synctest_ram_ignore,
    },
};
