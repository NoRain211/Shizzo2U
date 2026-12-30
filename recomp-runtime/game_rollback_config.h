/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_GAME_ROLLBACK_CONFIG_H
#define DOA2U_RECOMP_GAME_ROLLBACK_CONFIG_H

#include "guest_snapshot.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Per-title guest addresses and RAM ranges for shared rollback, netplay,
   game-state and SyncTest code. Zero in any optional address disables that
   check or read. Mirrors xdk5849_config.h: DOA2U is the default active table. */
typedef struct RecompGameRollbackConfig {
    struct {
        /* Fight and round liveness predicates (game_state.c). */
        uint32_t match_mode_addr;
        uint8_t match_mode_value;
        uint32_t match_exclude_addr;
        uint8_t match_exclude_value;
        uint32_t tasks_suspended_addr;
        uint32_t round_timer_addr;            /* whole seconds left */
        uint32_t round_timer_hundredths_addr; /* the last second runs on in these */
        uint32_t fighter_life_addr;
        uint32_t fighter_life_stride;
        uint32_t round_live_battle_state_addr;
        uint32_t round_live_battle_state_value;
        uint32_t round_live_phase_addr;
        uint8_t round_live_phase_value;

        /* Active human fight predicate (recomp_game_in_active_fight). */
        uint32_t pause_menu_open_addr;
        uint32_t online_pause_open_addr;
        uint32_t sparring_menu_open_addr;
        uint32_t battle_demo_scene_addr;
        uint32_t battle_players_addr;
        uint8_t battle_players_max;
        uint32_t battle_game_mode_addr;
        uint8_t watch_mode_first;
        uint8_t watch_mode_last;
        uint32_t battle_state_addr;
        uint32_t battle_state_fight;
        uint32_t battle_state_round_end;
        uint32_t fight_phase_addr;
        uint8_t fight_phase_paused;

        /* Xbox Live session and lockstep tables. */
        uint32_t session_players;       /* g_session_player_record_ptrs[8] */
        uint32_t session_player_count;  /* g_session_player_count */
        uint32_t session_player0_flags; /* g_session_players[0] + 0x5c, bit 7 = host */
        uint32_t session_player_stride; /* bytes per session player entry */
        uint32_t online_users;          /* g_online_users (XUID at +0) */
        uint32_t local_xuid;            /* g_local_xuid (8 bytes) */
        /* The game's own lockstep participants, XUIDs refreshed from the session
           table whenever g_match_role changes; bit 0 of the flags marks them usable. */
        uint32_t lockstep_flags;        /* g_online_lockstep_flags */
        uint32_t lockstep_player0;      /* g_lockstep_player0_id (8 bytes) */
        uint32_t lockstep_player1;      /* g_lockstep_player1_id (8 bytes) */
        uint32_t lockstep_player0_side; /* g_lockstep_player0_side, 0 = not found for this title */
        uint32_t online_host_task;      /* g_online_host_task */
        uint32_t frontend_active_pad;   /* g_frontend_active_pad */

        /* Live screen logging and save-overlay detection. */
        uint32_t game_mode_addr;
        uint32_t frontend_scene_addr;
        uint32_t frontend_scene_table_addr;
        uint32_t live_pages_addr;
        uint32_t live_overlay_pages_addr;
        uint32_t live_screen_direct_addr;
        uint32_t live_overlay_direct_addr;
        uint32_t live_overlay_save_addr;
        const char *const *live_page_names;
        size_t live_page_name_count;
        /* Pages that edit the profile. live_voice_settings_update calls
           profile_main_save on the frame it starts leaving, 30 frames before the
           stack pops the page, so the write lands while the page is on top. */
        uint64_t live_page_save_mask;
        uint32_t match_role_addr;
        uint32_t msg10_state; /* 2: a spectator waits for the fight's header */
    } state;

    struct {
        /* Desync check RAM spans (live_fight_rules.c). */
        const RecompRamRange *hash_kept;
        size_t hash_kept_count;
        const RecompRamRange *hash_own;
        size_t hash_own_count;

        /* First session frame at which the rollback window may open. */
        uint32_t window_start_frame;

        /* Guest RAM spans zeroed at round start and session start (netplay_session.cpp). */
        const RecompRamRange *session_clear_ranges;
        size_t session_clear_range_count;
        const RecompRamRange *round_start_clear_ranges;
        size_t round_start_clear_range_count;

        /* live_fight.c keeps a desynced match out of the rankings. */
        bool desync_voids_ranking;

        /* Persistent fight byte flipped by RECOMP_ROLLBACK_FLIP (0 disables). */
        uint32_t test_flip_address;
    } fight;

    struct {
        /* Host-scheduled guest RAM ranges ignored by SyncTest (synctest_modules.c). */
        const RecompRamRange *ram_ignore;
        size_t ram_ignore_count;
    } synctest;
} RecompGameRollbackConfig;

extern const RecompGameRollbackConfig recomp_game_rollback_doa2u;

extern const RecompGameRollbackConfig *recomp_game_rollback_active;
static inline const RecompGameRollbackConfig *recomp_game_rollback_config(void)
{
    return recomp_game_rollback_active;
}
void recomp_game_rollback_set_config(const RecompGameRollbackConfig *config);

#ifdef __cplusplus
}
#endif

#endif
