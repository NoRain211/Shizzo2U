/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "doa1u_rollback_config.h"

/* The state that decides the fight, and nothing else. Around it lie menus, the
   camera, effects, cloth and the title screen, which keep whatever each PC did
   before the match (an offline fight is enough to make them differ) and which
   the fight never reads back. A real split reaches these within a frame or two.
   Everything here is either set up by the match or cleared at session start.
   Sorted. */
static const RecompRamRange doa1u_hash_kept[] = {
    {0x00301e78u, 0x00301f78u}, /* sub_00016D5F input history ring (2 x 0x80 B) */
    {0x00301f94u, 0x00301f98u}, /* fighter frame counter (2 x int16) */
    {0x00301fb8u, 0x003020b8u}, /* sub_00016D5F input history ring (2 x 0x80 B) */
    {0x003020fcu, 0x00302100u}, /* fighter frame counter (2 x int16) */
    {0x00302298u, 0x0030239cu}, /* sub_00016D5F input history ring (2 x 0x80 B) and the rings' index */
    {0x003076f0u, 0x00307858u}, /* sphere hurtbox centres A */
    {0x0030aac0u, 0x0030ad90u}, /* capsule hurtbox ends */
    {0x0030ad98u, 0x0030ae10u}, /* sphere hurtbox radii B */
    {0x0030ae18u, 0x0030ae19u}, /* g_fight_phase */
    {0x0030c258u, 0x0030c3c0u}, /* fighters' 15-bone world positions */
    {0x0030c448u, 0x0030c4c0u}, /* collision sphere radii */
    {0x0030c518u, 0x0030c680u}, /* sphere hurtbox centres B */
    {0x0030c688u, 0x0030c7f0u}, /* collision sphere centres */
    {0x0030d820u, 0x0030d898u}, /* capsule hurtbox radii */
    {0x0030d8eau, 0x0030d8ebu}, /* g_round_timer_seconds */
    {0x0030d9a0u, 0x0030da50u}, /* g_fighters[2]: character, position, facing, life, move, rounds won */
    {0x0030f928u, 0x0030f964u}, /* which bones can hit */
    {0x00314520u, 0x00314598u}, /* sphere hurtbox radii A */
    {0x00316ff8u, 0x00317034u}, /* which bones can be hit */
    {0x0033227cu, 0x00332280u}, /* g_battle_state */
    {0x00336fb8u, 0x00337120u}, /* fighter bone translations */
    {0x00337198u, 0x00347ea8u}, /* KO replay ring: the last 210 frames of both fighters' poses */
    {0x003480acu, 0x003480bcu}, /* which limbs collide */
    {0x00348210u, 0x00348270u}, /* fighter bone orientation cache */
    {0x00348318u, 0x0034831au}, /* KO replay ring write index */
    {0x00348900u, 0x00348930u}, /* player 1's active attack hitboxes */
    {0x00348960u, 0x00348990u}, /* player 2's active attack hitboxes */
    {0x003489a8u, 0x00348b10u}, /* fighter world bone coordinates */
    {0x00348d30u, 0x003495b0u}, /* fighter per-bone transform and angle tables */
    {0x003495c0u, 0x00349d40u}, /* fighter bone matrices */
    {0x00349e60u, 0x00349ec0u}, /* fighter limb positions */
    {0x00349f08u, 0x00349f68u}, /* fighter limb velocities */
};
/* Zeroed at session start so both peers begin with matching pads, clean scratch,
   and no post-match victory-pose leftovers from the previous match. */
static const RecompRamRange doa1u_session_clear_ranges[] = {
    {0x00301e50u, 0x00301e54u}, /* loc_0001690A fighter prev state-duration counter[2] (not reset between matches) */
    {0x00301e78u, 0x00301f78u}, /* sub_00016D5F input history ring (2 x 0x80 B; only its index 0x302398 is reset between matches) */
    {0x00301f94u, 0x00301f98u}, /* fighter frame counter (2 x int16, stops at 999, not reset between matches) */
    {0x00301f98u, 0x00301f99u}, /* sub_00016D5F input ring lag-2 slot (loc_00016568 only zeroes 0x302398) */
    {0x00301fb8u, 0x003020b8u}, /* sub_00016D5F input history ring (2 x 0x80 B) */
    {0x003020fcu, 0x00302100u}, /* fighter frame counter (2 x int16, stops at 999) */
    {0x0030226cu, 0x00302270u}, /* loc_0001690A fighter curr state-duration counter[2] (copied to 0x301e50 on init) */
    {0x00302298u, 0x00302398u}, /* sub_00016D5F input history ring (2 x 0x80 B) */
    {0x003026d8u, 0x003026d9u}, /* sub_00016D5F input ring lag-1 slot (left over from previous match) */
    {0x003047c0u, 0x003047ccu}, /* sub_00022CB0 write-before-read camera scratch (left over from demo) */
    {0x00304a20u, 0x00304b88u}, /* loc_0001EF70 camera copy of fighters' 15 bone positions (2 x 0xb4, victory leftover) */
    {0x003076f0u, 0x00307858u}, /* sub_00034830 sphere hurtbox centres A (2 x 15 x 12 B, victory leftover) */
    {0x0030aac0u, 0x0030ad90u}, /* sub_00034A3D capsule hurtbox ends (2 x 15 x 24 B, victory leftover) */
    {0x0030ad98u, 0x0030ae10u}, /* sub_000348C0 sphere hurtbox radii B (2 x 15 x 4 B, victory leftover) */
    {0x0030c258u, 0x0030c3c0u}, /* fighters' 15-bone world positions (2 x 0xb4, victory leftover) */
    {0x0030c448u, 0x0030c4c0u}, /* sub_000347A0 collision sphere radii (2 x 15 x 4 B, victory leftover) */
    {0x0030c518u, 0x0030c680u}, /* sub_000348C0 sphere hurtbox centres B (2 x 15 x 12 B, victory leftover) */
    {0x0030c688u, 0x0030c7f0u}, /* sub_000340B0 collision sphere centres (2 x 15 x 12 B, victory leftover) */
    {0x0030d820u, 0x0030d898u}, /* sub_00034A3D capsule hurtbox radii (2 x 15 x 4 B, victory leftover) */
    {0x0030f928u, 0x0030f964u}, /* sub_00034BF0 which bones can hit (2 x 15 x 2 B, kept until the fighter's first attack) */
    {0x00314520u, 0x00314598u}, /* sub_00034830 sphere hurtbox radii A (2 x 15 x 4 B, victory leftover) */
    {0x00316ff8u, 0x00317034u}, /* sub_00034C50 which bones can be hit (2 x 15 x 2 B, kept until the fighter's first move) */
    {0x00336a10u, 0x00336a14u}, /* sub_0003F0F0 each fighter's last voice line (2 x int16), cut off and logged for the replay at the next hit */
    {0x00336e48u, 0x00336ec0u}, /* sub_00041A10 fighter root motion stream pointers (2 x 0x3c, victory leftover) */
    {0x00336f3cu, 0x00336f5cu}, /* sub_00041A10 fighter limb-pos stream pointers (2 x 0x10, victory leftover) */
    {0x00336fb8u, 0x00337120u}, /* sub_0003F4E0/406F0 fighter bone translations (2 x 0xb4, victory leftover) */
    {0x00337198u, 0x00347ea8u}, /* KO replay ring buffer (2 x 210 x 0xa4 B, not cleared on rematch) */
    {0x00347ec8u, 0x00347ecau}, /* sub_00041A10 fighter motion stream prefetch flag (2 B, victory leftover) */
    {0x00347ef4u, 0x00347efcu}, /* sub_00041A10/40440 fighter motion frame pointers (2 x 4 B, victory leftover) */
    {0x00347f08u, 0x00348070u}, /* sub_00040764/41BBB fighter bone translation cache (2 x 0xb4, victory leftover) */
    {0x003480acu, 0x003480bcu}, /* sub_00034CB0 which limbs collide (2 x 4 x 2 B, kept until the fighter's first move) */
    {0x0034814cu, 0x0034816cu}, /* sub_00041A10 fighter limb-rot stream pointers (2 x 0x10, victory leftover) */
    {0x00348210u, 0x00348270u}, /* sub_00041C2F fighter bone orientation cache (2 x 0x30, victory leftover) */
    {0x00348318u, 0x0034831au}, /* KO replay ring write index (not cleared on rematch) */
    {0x003487ecu, 0x0034880cu}, /* sub_00040929/41C7D fighter bone rotation cache (2 x 0x10, victory leftover) */
    {0x00348850u, 0x003488d0u}, /* sub_0003F000 prefetched bone quaternion cache (2 x 4 x 0x10, victory leftover) */
    {0x00348900u, 0x00348930u}, /* sub_000340B0 P0 active attack hitbox capsules (2 x 24 B, victory leftover) */
    {0x00348960u, 0x00348990u}, /* sub_000340B0 P1 active attack hitbox capsules (2 x 24 B, victory leftover) */
    {0x003489a8u, 0x00348b10u}, /* fighter world bone coordinates (2 x 0xb4, victory leftover) */
    {0x00348bd8u, 0x00348be8u}, /* sub_00044C80/sub_00044EE0/loc_000456CC P0 look-at yaw/pitch angles (2 pairs, victory leftover) */
    {0x00348c50u, 0x00348c60u}, /* sub_00044C80/sub_00044EE0/loc_000456CC P1 look-at yaw/pitch angles (2 pairs, victory leftover) */
    {0x00348d30u, 0x003495b0u}, /* sub_0003F561 fighter per-bone transform/angle tables (2 x 0x440, victory leftover) */
    {0x003495c0u, 0x00349d40u}, /* fighter 15 x 4x4 bone matrices (2 x 15 x 0x40, victory leftover) */
    {0x00349e48u, 0x00349e4cu}, /* sub_00040440 previous motion id (2 x int16, compared before it is written; victory leftover) */
    {0x00349e60u, 0x00349ec0u}, /* loc_00011450 fighter limb current positions (2 x 4 x 12 B, victory leftover) */
    {0x00349edcu, 0x00349f04u}, /* sub_00045660 fighter look-at reference positions and angles (2 x 12 B, 2 x 8 B, victory leftover) */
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
        .round_timer_hundredths_addr = 0u,     /* not identified: the last second runs in lockstep */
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
        .hash_own = NULL,
        .hash_own_count = 0u,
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
