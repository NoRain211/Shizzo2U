/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "doa1u_rollback_config.h"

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
        .live_overlay_save_addr = 0u,
        .live_page_names = NULL,
        .live_page_name_count = 0u,
        .live_page_save_mask = 0u,
        .match_role_addr = 0u,
    },
    .fight = {
        .hash_kept = NULL,
        .hash_kept_count = 0u,
        .hash_own = NULL,
        .hash_own_count = 0u,
        .window_start_frame = 0u,
        .session_clear_ranges = NULL,
        .session_clear_range_count = 0u,
        .round_start_clear_ranges = NULL,
        .round_start_clear_range_count = 0u,
        .test_flip_address = 0x0030d9c0u,      /* g_fighters[0].life */
    },
    .synctest = {
        .ram_ignore = doa1u_synctest_ram_ignore,
        .ram_ignore_count = sizeof doa1u_synctest_ram_ignore / sizeof *doa1u_synctest_ram_ignore,
    },
};
