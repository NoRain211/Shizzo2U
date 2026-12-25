/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "game_rollback_config.h"

/* DOA2U Live page names matching g_live_page_table (0x7c0040). */
static const char *const doa2u_live_page_names[] = {
    "account_select", "logon_status", "main_menu", "join_pending", "search_setup", "search_results",
    "join_setup", "friend_list", "friend_detail", "friend_voice_mail", "friend_feedback",
    "recent_player_list", "recent_player_detail", "recent_player_confirm", "recent_player_voice_mail",
    "recent_player_feedback", "voice_settings", "volume_settings", "ranking_select", "ranking_list",
    "player_slots", "session_lobby", "session_menu", "session_settings", "match_setup", "match_wait",
    "ranking_resume",
};

/* Each side's Live layer, profile, HUD and draw state differ by design, as
   do the cloth and stage effects keyed to frames since boot, so hash only
   the fight: the match and fighter block, the battle state and the game's
   Mersenne Twister (0x8a5768, 625 words). */
static const RecompRamRange doa2u_hash_kept[] = {
    {0x00863a8cu, 0x0087d56cu}, /* up to g_game_mode_frame_counter, frames since boot */
    {0x0087d570u, 0x0087f53cu},
    {0x008a3968u, 0x008a396cu}, /* g_battle_state */
    {0x008a5768u, 0x008a612cu},
};

/* Sorted per-player / demo / write-only ranges inside doa2u_hash_kept that
   Live desync checks ignore (documented in live_fight_rules.c). */
static const RecompRamRange doa2u_hash_own[] = {
    {0x00877c24u, 0x00877c28u}, {0x00877c6cu, 0x00877c70u}, /* g_view_half_sin_x */
    {0x00877c78u, 0x00877c94u}, /* demo */
    {0x00877c96u, 0x00877c97u}, /* demo */
    {0x00877c98u, 0x00877c9au}, /* battle_round_end write-only */
    {0x00877ca4u, 0x00877ca6u}, /* demo */
    {0x00877ca8u, 0x00877cacu}, /* g_launch_info_result */
    {0x00877cb5u, 0x00877cb6u}, /* battle_one_human_fight_setup write-only */
    {0x00877cb8u, 0x00877e98u}, /* demo */
    {0x00877e9cu, 0x00877ea0u}, /* g_view_half_tan_y */
    {0x00877ea4u, 0x00877ea8u}, {0x00877eb0u, 0x00877ef0u}, /* the world matrix */
    {0x00877ef4u, 0x00877ef8u}, {0x00878300u, 0x00878304u}, /* g_view_half_sin_y */
    {0x00878390u, 0x00878391u}, /* g_pause_menu_player */
    {0x00878393u, 0x00878394u}, /* g_language: only text and menus read it */
    {0x0087839cu, 0x008783a2u}, /* g_view_half_cos_y, battle_round_end write-only */
    {0x008783a4u, 0x008783a8u}, {0x008783a9u, 0x008783aau}, /* g_stage_slot */
    {0x008783b5u, 0x008783b6u}, /* the 2P stage rotation */
    {0x008783e0u, 0x008783e1u}, {0x008783e8u, 0x008783ecu},
    /* demo: copies of each fighter's position that stage effects read */
    {0x008785f0u, 0x008786ecu}, {0x00878730u, 0x0087876cu}, {0x008787b0u, 0x008787ecu},
    {0x008789f0u, 0x00878aecu}, {0x00878b30u, 0x00878b6cu}, {0x00878bb0u, 0x00878becu},
    {0x008794f0u, 0x008795ecu}, {0x008796f0u, 0x008799f0u},
    {0x00879bf0u, 0x00879bf1u}, /* the music rotation */
    {0x00879bf4u, 0x00879bfcu}, /* g_view_half_tan_x, the field of view */
    {0x00879c00u, 0x00879c04u}, {0x00879c10u, 0x00879c50u}, /* the view matrix */
    {0x00879c58u, 0x00879c59u}, /* g_continue_countdown */
    {0x00879cf0u, 0x0087a8f0u}, /* g_launch_data: XAPI LAUNCH_DATA (boot/relaunch/Live UI only) */
    {0x0087a900u, 0x0087a940u}, /* a view-projection matrix */
    {0x0087ad6cu, 0x0087ad70u}, {0x0087ae02u, 0x0087ae03u}, /* g_pause_menu_open */
    {0x0087ae1cu, 0x0087ae2cu},
    {0x0087ae52u, 0x0087ae53u}, {0x0087aee6u, 0x0087aee7u}, /* each side's model slot */
    {0x0087af5cu, 0x0087af78u}, {0x0087af88u, 0x0087af8cu}, /* demo: fighter 2's record */
    {0x0087bfa0u, 0x0087c7a0u}, /* demo */
    {0x0087cfa4u, 0x0087cfa6u}, /* g_stage_ids */
    {0x0087cfacu, 0x0087cfb0u},
    {0x0087cfc0u, 0x0087d0c8u}, /* dynamic allocator and fighter model-section pointers */
    {0x0087d128u, 0x0087d208u}, /* demo: matrix rows */
    {0x0087d214u, 0x0087d224u}, {0x0087d228u, 0x0087d22du}, /* g_view_half_cos_x, g_hud_stage_flash */
    {0x0087d230u, 0x0087d234u}, /* g_launch_data_type */
    {0x0087d238u, 0x0087d23cu}, /* demo: g_match_winner_side */
    {0x0087d320u, 0x0087d340u}, /* demo: four fighters' bone weight lists */
    {0x0087d344u, 0x0087d35cu}, /* demo */
    {0x0087d360u, 0x0087d3a0u}, /* the projection matrix */
    {0x0087d3a4u, 0x0087d3a8u}, {0x0087d3b4u, 0x0087d3b6u}, /* demo */
    {0x0087d3ecu, 0x0087d3edu}, /* g_tag_stage_rotation_index */
    {0x0087d3f0u, 0x0087d400u}, /* offline ladder, view cone, offline score counters */
    {0x0087d408u, 0x0087d480u}, /* the attack hitbox radii */
    {0x0087d488u, 0x0087d48du}, {0x0087d49eu, 0x0087d4a0u}, /* demo, g_team_stage_rotation_index */
    {0x0087d4e0u, 0x0087d550u}, /* demo */
    {0x0087d578u, 0x0087d5a4u}, {0x0087d5a8u, 0x0087d5dcu}, /* demo: the scene manager */
    {0x0087d618u, 0x0087d63cu}, {0x0087d640u, 0x0087d644u}, /* demo */
    {0x0087f2b0u, 0x0087f51cu}, /* demo: the scene manager */
    {0x0087f534u, 0x0087f53cu}, /* demo: g_demo_scene_active..0x87f53b */
};

/* Every kept span, the ignored gap after it and each own span become one ignored
   range, so the list must fit what recomp_snapshots_hash accepts. */
_Static_assert(sizeof doa2u_hash_kept / sizeof *doa2u_hash_kept + 1u +
    sizeof doa2u_hash_own / sizeof *doa2u_hash_own <= RECOMP_SNAPSHOT_HASH_RANGES,
    "doa2u_hash_ignored would overflow RECOMP_SNAPSHOT_HASH_RANGES");

/* Zeroed at round start and again at session start (netplay_session.cpp):
   g_pad_state slots 0..3 and 5..6, g_player_pads 0..3, hurtbox slots and
   g_spectator_view_mode. */
static const RecompRamRange doa2u_session_clear_ranges[] = {
    {0x00a94a70u, 0x00a94b30u}, /* g_pad_state slots 0..3 (4 x 0x30) */
    {0x00a94b60u, 0x00a94bc0u}, /* g_pad_state slots 5..6 (2 x 0x30) */
    {0x0087d260u, 0x0087d320u}, /* g_player_pads 0..3 (4 x 0x30) */
    {0x0087a948u, 0x0087ab48u}, /* sphere hurtbox centres (0x200) */
    {0x00878310u, 0x00878390u}, /* sphere hurtbox radii (0x80) */
    {0x00877f00u, 0x00878300u}, /* capsule hurtbox ends (0x400) */
    {0x0087ad80u, 0x0087ae00u}, /* capsule hurtbox radii (0x80) */
    {0x00875c10u, 0x00875c11u}, /* g_spectator_view_mode */
};

/* Zeroed once at round start before the first fight step runs. */
static const RecompRamRange doa2u_round_start_clear_ranges[] = {
    {0x0087d320u, 0x0087d35cu}, /* both fighters' 15 attack slot flag/index pairs */
};

/* Audio worker counters and QPC bookkeeping ignored by SyncTest. */
static const RecompRamRange doa2u_synctest_ram_ignore[] = {
    {0x00f2ad60u, 0x00f2adb0u},
    {0x00f3e800u, 0x00f3e810u},
    {0x00f5cde0u, 0x00f5ce00u},
    {0x01056c80u, 0x01056d20u},
    {0x00df3790u, 0x00df37c0u},
    {0x00a94810u, 0x00a94870u},
};

const RecompGameRollbackConfig recomp_game_rollback_doa2u = {
    .state = {
        .match_mode_addr = 0x008a56d0u,
        .match_mode_value = 5u,
        .match_exclude_addr = 0u,
        .match_exclude_value = 0u,
        .tasks_suspended_addr = 0x008783c9u,
        .round_timer_addr = 0x0087ae08u,
        .fighter_life_addr = 0x0087ae54u,
        .fighter_life_stride = 0x94u,
        .round_live_battle_state_addr = 0u,
        .round_live_battle_state_value = 0u,
        .round_live_phase_addr = 0u,
        .round_live_phase_value = 0u,

        .pause_menu_open_addr = 0x0087ae02u,
        .online_pause_open_addr = 0u,
        .sparring_menu_open_addr = 0x00eb8672u,
        .battle_demo_scene_addr = 0x0087d5a8u,
        .battle_players_addr = 0x008783a8u,
        .battle_players_max = 1u,
        .battle_game_mode_addr = 0x0087cfa0u,
        .watch_mode_first = 0xdu,
        .watch_mode_last = 0x10u,
        .battle_state_addr = 0x008a3968u,
        .battle_state_fight = 2u,
        .battle_state_round_end = 3u,
        .fight_phase_addr = 0u,
        .fight_phase_paused = 0u,

        .session_players = 0x00f192a8u,
        .session_player_count = 0x00f099ecu,
        .session_player0_flags = 0x00f09754u,
        .session_player_stride = 0x5eu,
        .online_users = 0x00f1cba8u,
        .local_xuid = 0x00f191f4u,
        .lockstep_flags = 0x00f0a548u,
        .lockstep_player0 = 0x00f1a190u,
        .lockstep_player1 = 0x00f1a198u,
        .online_host_task = 0x00f1c93cu,
        .frontend_active_pad = 0x00df57bcu,

        .game_mode_addr = 0x00878392u,
        .frontend_scene_addr = 0x00df5dd8u,
        .frontend_scene_table_addr = 0x00df5e08u,
        .live_pages_addr = 0x00f25208u,
        .live_overlay_pages_addr = 0x00f25bc0u,
        .live_screen_direct_addr = 0u,
        .live_overlay_direct_addr = 0u,
        .live_overlay_save_addr = 0u,
        .live_page_names = doa2u_live_page_names,
        .live_page_name_count = sizeof doa2u_live_page_names / sizeof *doa2u_live_page_names,
        .live_page_save_mask = (UINT64_C(1) << 16) | (UINT64_C(1) << 17),
        .match_role_addr = 0x00f09a44u,
    },
    .fight = {
        .hash_kept = doa2u_hash_kept,
        .hash_kept_count = sizeof doa2u_hash_kept / sizeof *doa2u_hash_kept,
        .hash_own = doa2u_hash_own,
        .hash_own_count = sizeof doa2u_hash_own / sizeof *doa2u_hash_own,
        .window_start_frame = 10u,
        .session_clear_ranges = doa2u_session_clear_ranges,
        .session_clear_range_count = sizeof doa2u_session_clear_ranges / sizeof *doa2u_session_clear_ranges,
        .round_start_clear_ranges = doa2u_round_start_clear_ranges,
        .round_start_clear_range_count = sizeof doa2u_round_start_clear_ranges / sizeof *doa2u_round_start_clear_ranges,
        .test_flip_address = 0x0087ae54u,
    },
    .synctest = {
        .ram_ignore = doa2u_synctest_ram_ignore,
        .ram_ignore_count = sizeof doa2u_synctest_ram_ignore / sizeof *doa2u_synctest_ram_ignore,
    },
};

const RecompGameRollbackConfig *recomp_game_rollback_active = &recomp_game_rollback_doa2u;

void recomp_game_rollback_set_config(const RecompGameRollbackConfig *config)
{
    recomp_game_rollback_active = config != NULL ? config : &recomp_game_rollback_doa2u;
}
