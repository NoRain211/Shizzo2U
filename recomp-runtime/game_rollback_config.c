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
   the fight: the match and fighter block, the battle state and the RNG reseed
   inputs game_mode_match_update (0xdb030) reads each frame from batch 10 on
   (recomp_live_seed_inputs). Of those, g_online_match_seq (0xf19a57) stays out:
   the host counts it up as the match ends, the other side when it hears of it,
   so a check at the match end would differ. The MT19937 state itself
   (0x8a5768-0x8a612c) stays out: burning Great Opera debris (0x1f2ed0 -> 0x1f6130) triggers
   per-machine camera shakes that draw from it after fight logic, and 0xdb030
   reseeds it before fight logic on every frame from batch 10 on. */
static const RecompRamRange doa2u_hash_kept[] = {
    {0x00875c10u, 0x0087d56cu}, /* g_spectator_view_mode up to g_game_mode_frame_counter; 0x855c10-0x875c0f is draw-only matrix scratch */
    {0x0087d570u, 0x0087f53cu},
    {0x008a3968u, 0x008a396cu}, /* g_battle_state */
    {0x00f09b88u, 0x00f09b8cu}, /* RNG reseed: lockstep token */
    {0x00f0a560u, 0x00f0a564u}, /* RNG reseed: g_lockstep_batch */
    {0x00f21cdcu, 0x00f21ce4u}, /* RNG reseed: session key (two words) */
};
/* Inside the block, what each player's own widescreen and 5.1 choices
   shape, which the fight never reads back: camera_setup_view_cone's copy
   of the camera (16:9 frames it from elsewhere), its field of view and
   view cone, the D3D world, view and projection matrices and a
   view-projection one, the music track, the counter that rotates it
   (0x879bf0: every match load advances it, and it skips tracks this side's
   save has not unlocked), and g_player_pick_side (0x879bf1: each console's
   own side, read only by UI, results and offline unlocks). Each side's pause
   menu is local too: g_pause_menu_player (0x878390, the side whose menu is
   open) and g_pause_menu_open (0x87ae02) are written by the pause poll
   (pause_menu_poll 0xdbb90 -> pause_menu_open 0xdbb50) and read only by
   the menu (pause_menu_page_update 0xdb400), the HUD and draw code, never
   by a fight update, so a pause on one side alone leaves both fights
   identical. The same holds for g_fighter_draw_variant (0x877ca0-0x877ca3,
   written by fighter_demo_variant_select 0x5b050 on each draw pass and read
   only by fighter draw code), g_language (0x878393, set by Options ->
   Language and read only by localized text and menu draws) and g_launch_data
   (0x879cf0-0x87a8f0, XAPI's 3072-byte LAUNCH_DATA buffer, read at boot by
   game_init 0xff312 / FUN_000dab30 and written only by relaunch/dashboard/Live
   menu UI 0xda4d0, 0x26960, 0x1368e0, 0x12fbb0, 0x2ac7a0-0x2afee0; 0x87a8f0 is
   the next battle global, read by battle_state_round_result 0xcebc7).
   Also what the title and menu demo scenes leave behind (marked "demo"):
   their manager's state (0x87d578-0x87d644, 0x87f2b0-0x87f51c; the scene
   is picked at random), the cut scenes' text work table (0x87d648-0x87f2b0,
   used only by 0x67030) and the flag they set for draw code to swap a
   fighter's model (0x87f51c, written by 0x68360 and 0x66a00, read by 0x5b050
   and 0x5b280; the fight does read 0x87f51d), stage-effect position copies, and fighter 2's
   unused bone/scale leftovers. Live fight collision arrays, attack hitbox
   slots/positions/radii, move startup window and g_match_winner_side
   (0x87d23a) are initialized at round start (live_fight.c) and stay hashed;
   the camera side byte 0x87d49f stays hashed too now that
   camera_pick_move_camera (0x376d0) ignores widescreen during a session.
   The match load keeps two stages loaded (its cache at 0x8a3fec) and puts a
   new one in whichever slot is free, so which slot holds the stage
   (g_stage_slot, 0x8783a9) and what the other holds (g_stage_ids,
   0x87cfa4) follow each side's earlier fights; the fight reads the stage
   through the slot, so both sides play the same one.
   A fighter's model has two slots per side in the same way (its cache at
   0x8a3fac): 0xd54d0 takes the side's other slot when that one already holds
   the character and costume, so the slot each side's model is in (the side
   record's +0x22, 0x87ae52 and 0x87aee6) follows each runner's earlier
   matches. The fight reads the model's sections through the slot
   (char_data_section 0xd3360), and their pointers already stay out. The
   fighter's bank slot (+0x21, 0x87ae51 and 0x87aee5) follows them too
   (0xd4fe0 -> 0xd4f30 takes the side's other slot for a bank not loaded yet),
   and with it which of g_fighter_bank_loaded's four flags (0x87ad74) are set.
   Offline 2P Versus's stage rotation (0x8783b5) and its Tag (0x87d3ec) and
   Team (0x87d48c) siblings in FUN_000c7c80 are never read in Live (DAT_00877c9b
   is 1 online).
   Also per-player or never read by a Live fight: XGetLaunchInfo's result
   (0x877ca8), launch type (0x87d230) and 3 KB LAUNCH_DATA buffer
   (0x879cf0-0x87a8f0); back-buffer size and aspect globals (0x877ea0 float,
   0x8783b8 u16 width, 0x87d3b0 u16 height, written by FUN_000d86c0 and host
   display settings; 0x8783ba/bb stay hashed); the dynamic XPhysicalAlloc /
   VirtualAlloc and model-section pointer table (0x87cfc0-0x87d0c8, written by
   FUN_000d8500, fighter_slot_model_setup and FUN_00282390); post-match win/draw
   counts (g_match_result_counts 0x87cfb4-0x87cfb9, incremented by
   battle_round_end 0xcbe80 and read only by the offline Versus scoreboard
   0xbde80) and the post-match counter byte (0x87d49c, incremented by
   battle_state_round_result 0xce8e0 with only an offline wrap in 0xc7c80,
   never cleared on returning-winner/rematch paths); write-only round-end and
   offline 1P bytes (0x877c98-0x877c9a, 0x877cb5, 0x8783a0-0x8783a2, zero
   readers in the XBE); offline continue countdown (0x879c58), ladder check
   (0x87d3f0-0x87d3f2), score/win accumulators (0x87d3f8-0x87d400) and time
   per ladder opponent (0x87d0d8-0x87d108, written by the offline branch of
   battle_state_round_result 0xcec55, read by the results page 0xc0630); the
   HUD-only stage-effect flash flag (0x87d22c, written using CRT _rand() in
   FUN_00188d90); and the full demo scene manager block (0x87f534-0x87f53c,
   whose 0x87f537 and 0x87f53b bytes demo_scene_state_reset leaves behind).
   Sorted, inside doa2u_hash_kept. */
static const RecompRamRange doa2u_hash_own[] = {
    {0x00877c24u, 0x00877c28u}, {0x00877c6cu, 0x00877c70u}, /* g_view_half_sin_x */
    {0x00877c96u, 0x00877c97u}, /* camera_setup_view_cone flag (0x806a8f) */
    {0x00877c98u, 0x00877c9au}, /* battle_round_end write-only */
    {0x00877ca0u, 0x00877ca4u}, /* g_fighter_draw_variant: draw code only */
    {0x00877ca4u, 0x00877ca6u}, /* last hit attack slot (0xd2e00; read only by 0x53680 draw) */
    {0x00877ca8u, 0x00877cacu}, /* g_launch_info_result */
    {0x00877cb5u, 0x00877cb6u}, /* battle_one_human_fight_setup write-only */
    {0x00877e9cu, 0x00877ea8u}, /* g_view_half_tan_y, g_back_buffer_width_over_height */
    {0x00877eb0u, 0x00877ef0u}, /* the world matrix */
    {0x00877ef4u, 0x00877ef8u}, {0x00878300u, 0x00878304u}, /* g_view_half_sin_y */
    {0x00878390u, 0x00878391u}, /* g_pause_menu_player */
    {0x00878393u, 0x00878394u}, /* g_language: only text and menus read it */
    {0x0087839cu, 0x008783a2u}, /* g_view_half_cos_y, battle_round_end write-only */
    {0x008783a4u, 0x008783a8u}, {0x008783a9u, 0x008783aau}, /* g_stage_slot */
    {0x008783b5u, 0x008783b6u}, /* the 2P stage rotation */
    {0x008783b8u, 0x008783bau}, /* g_back_buffer_width (u16; 0x8783ba/bb stay hashed) */
    {0x008783e0u, 0x008783e1u}, {0x008783e8u, 0x008783ecu},
    /* demo: unused bone position slots (including each final vec4 .w) */
    {0x008785f0u, 0x008786f0u}, {0x00878730u, 0x00878770u}, {0x008787b0u, 0x008787f0u},
    {0x008789f0u, 0x00878af0u}, {0x00878b30u, 0x00878b70u}, {0x00878bb0u, 0x00878bf0u},
    {0x008794f0u, 0x008795f0u}, {0x008796f0u, 0x008799f0u},
    {0x00879bf0u, 0x00879bf2u}, /* the music rotation, g_player_pick_side */
    {0x00879bf4u, 0x00879bfcu}, /* g_view_half_tan_x, the field of view */
    {0x00879c00u, 0x00879c04u}, {0x00879c10u, 0x00879c50u}, /* the view matrix */
    {0x00879c58u, 0x00879c59u}, /* g_continue_countdown */
    {0x00879cf0u, 0x0087a8f0u}, /* g_launch_data: XAPI LAUNCH_DATA (boot/relaunch/Live UI only) */
    {0x0087a900u, 0x0087a940u}, /* a view-projection matrix */
    {0x0087ad6cu, 0x0087ad70u},
    {0x0087ad74u, 0x0087ad78u}, /* g_fighter_bank_loaded */
    {0x0087ae02u, 0x0087ae03u}, /* g_pause_menu_open */
    {0x0087ae1cu, 0x0087ae2cu},
    {0x0087ae51u, 0x0087ae53u}, {0x0087aee5u, 0x0087aee7u}, /* each side's bank and model slots */
    {0x0087af88u, 0x0087af90u}, /* fighter slots 2 and 3 scale floats (leftovers outside Tag) */
    {0x0087bfa0u, 0x0087c7a0u}, /* fighter slot 2 second bone bank */
    {0x0087cfa4u, 0x0087cfa6u}, /* g_stage_ids */
    {0x0087cfacu, 0x0087cfb0u},
    {0x0087cfb4u, 0x0087cfbau}, /* g_match_result_counts (u16[3]; 0x87cfba g_match_kept_side stays) */
    {0x0087cfc0u, 0x0087d0c8u}, /* dynamic allocator and fighter model-section pointers */
    {0x0087d0d8u, 0x0087d108u}, /* time per offline ladder opponent */
    {0x0087d214u, 0x0087d224u}, {0x0087d228u, 0x0087d22du}, /* g_view_half_cos_x, g_hud_stage_flash */
    {0x0087d230u, 0x0087d234u}, /* g_launch_data_type */
    {0x0087d360u, 0x0087d3a0u}, /* the projection matrix */
    {0x0087d3a4u, 0x0087d3a8u},
    {0x0087d3b0u, 0x0087d3b2u}, /* g_back_buffer_height (u16) */
    {0x0087d3b4u, 0x0087d3b6u}, /* last hit hurtbox index (0xd2e00; leftover from earlier fights) */
    {0x0087d3ecu, 0x0087d3edu}, /* g_tag_stage_rotation_index */
    {0x0087d3f0u, 0x0087d400u}, /* offline ladder, view cone, offline score counters */
    {0x0087d488u, 0x0087d48du}, /* camera eye Y, g_team_stage_rotation_index */
    {0x0087d49cu, 0x0087d49du}, /* post-match count (0xce8e0; offline wrap only, 0x87d49d stays) */
    {0x0087d49eu, 0x0087d49fu}, /* UI/demo flag (0x68250/0x682f0); 0x87d49f camera side stays hashed */
    {0x0087d578u, 0x0087d5a4u}, {0x0087d5a8u, 0x0087d5dcu}, /* demo: the scene manager */
    {0x0087d618u, 0x0087d63cu}, {0x0087d640u, 0x0087d644u}, /* demo */
    {0x0087d648u, 0x0087f51du}, /* demo: cut-scene text work table, scene manager, model swap flag */
    {0x0087f534u, 0x0087f53cu}, /* demo: g_demo_scene_active..0x87f53b */
};

/* Every kept span, the ignored gap after it and each own span become one ignored
   range, so the list must fit what recomp_snapshots_hash accepts. */
_Static_assert(sizeof doa2u_hash_kept / sizeof *doa2u_hash_kept + 1u +
    sizeof doa2u_hash_own / sizeof *doa2u_hash_own <= RECOMP_SNAPSHOT_HASH_RANGES,
    "doa2u_hash_ignored would overflow RECOMP_SNAPSHOT_HASH_RANGES");

/* Both sides, at the round start and again at the session's start: the pad
   records still hold this side's last pad before the session (the A that
   picked the rematch) and its edges, and frame 0 would turn them into a press
   on one side only. Clear the ports' and the
   session slots' records in g_pad_state (0xa94a70, 0x30 each: buttons,
   held, pressed, released, repeated presses, analog buttons and sticks, at
   +0x24 the D-pad as two axes, then at +0x28 the key-repeat latch, the last
   new press, and at +0x2c its hold count; input_update_pad_state writes them
   all) and the four players' copies in g_player_pads (0x87d260). Left set, the latch keeps each
   side's last frontend press, such as the stage chooser's last direction
   against the other side's A. fighter_hit_shape_slot_load (0xe9c90) fills each
   fighter's 16 move slots as moves start, by the slot's type at 0x87d4a0:
   type 1 a vector (0x87a948, 0x10 each) and a float (0x878310), type 3 two
   vectors (0x877f00, 0x20 each) and a float (0x87ad80). The slots the last
   match's unsynced end (win poses, results) left differ per side, so both
   sides start clear. g_spectator_view_mode (0x875c10): a spectator copies the host's broadcast view mode here
   (spectator_apply_host_state, 0x100970) and only the watch state zeroes it, so
   a fighter who last watched starts with the last one, and the fight's draw and
   bone code branch on it. */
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

/* A demo can leave attack slots active. Cleared once at round start, before
   fighter_hitbox_test runs: by the next frame boundary the fight may already
   have loaded its own slots. */
static const RecompRamRange doa2u_round_start_clear_ranges[] = {
    {0x0087d320u, 0x0087d35cu}, /* both fighters' 15 attack slot flag/index pairs */
};

/* Audio worker counters and their copies on worker stacks advance with host
   scheduling, not with the frame. Rollback excludes audio the same way. Then
   QPC bookkeeping: frame start/elapsed/fps and the task scheduler's last QPC,
   host-time observations and not simulation state. Last, the lens flares' GPU
   visibility query counts (flare_poll_and_start_visibility_test, 0x276d40):
   two 8-dword arrays at 0xe5d728 and 0xe5d748, drawing only. */
static const RecompRamRange doa2u_synctest_ram_ignore[] = {
    {0x00f2ad60u, 0x00f2adb0u},
    {0x00f3e800u, 0x00f3e810u},
    {0x00f5cde0u, 0x00f5ce00u},
    {0x01056c80u, 0x01056d20u},
    {0x00df3790u, 0x00df37c0u},
    {0x00a94810u, 0x00a94870u},
    {0x00e5d728u, 0x00e5d768u},
};

const RecompGameRollbackConfig recomp_game_rollback_doa2u = {
    .state = {
        .match_mode_addr = 0x008a56d0u,
        .match_mode_value = 5u,
        .match_exclude_addr = 0u,
        .match_exclude_value = 0u,
        .tasks_suspended_addr = 0x008783c9u,
        .round_timer_addr = 0x0087ae08u,
        .round_timer_hundredths_addr = 0x0087d400u, /* g_round_timer_hundredths (round_timer_tick, 0x119320) */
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
        .lockstep_player0_side = 0x00f1a1a4u,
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
        .msg10_state = 0x00f1ac04u,
    },
    .fight = {
        .hash_kept = doa2u_hash_kept,
        .hash_kept_count = sizeof doa2u_hash_kept / sizeof *doa2u_hash_kept,
        .hash_own = doa2u_hash_own,
        .hash_own_count = sizeof doa2u_hash_own / sizeof *doa2u_hash_own,
        .window_start_frame = 10u,
        .desync_voids_ranking = true,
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
