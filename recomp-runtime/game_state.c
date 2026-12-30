/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "game_state.h"

#include "game_guest_structs.h"
#include "game_rollback_config.h"
#include "runtime.h"

#include <stdio.h>
#include <string.h>

/* One session player's record (g_session_player_records, 8 x 0x30): XUID at +0,
   the peer's sockaddr at +0x14 with sin_addr at +0x18, and +0x2c marks the
   local player. session_players points at one record per session slot.
   Two Live page stacks share one layout: the pages at +0, the top's index at
   +0x96 (a signed byte; the 32 dwords end at +0x80) and a flag at +0x9c that
   live_page_apply_navigation sets while a page is up. Both games' records match;
   addresses in the comments below are DOA2U's. */
enum {
    SESSION_PLAYER_XUID = offsetof(GuestSessionPlayer, xuid),
    SESSION_PLAYER_SOCKADDR_INA = offsetof(GuestSessionPlayer, ina),
    SESSION_PLAYER_LOCAL = offsetof(GuestSessionPlayer, local),
    SESSION_SLOTS = 8u,
    FIGHTER_SLOTS = 2u,
    LIVE_PAGE_INDEX = offsetof(GuestLivePageStack, top),
    LIVE_PAGE_SHOWN = offsetof(GuestLivePageStack, shown),
    LIVE_PAGE_STACK = 0x20u,
};

bool recomp_game_in_fight(void)
{
    const RecompGameRollbackConfig *cfg = recomp_game_rollback_config();
    if (cfg->state.match_mode_addr == 0u ||
        *recomp_memory(cfg->state.match_mode_addr, 1u) != cfg->state.match_mode_value)
        return false;
    if (cfg->state.match_exclude_addr != 0u &&
        *recomp_memory(cfg->state.match_exclude_addr, 1u) == cfg->state.match_exclude_value)
        return false;
    return true;
}

bool recomp_game_round_live(void)
{
    const RecompGameRollbackConfig *cfg = recomp_game_rollback_config();
    if (!recomp_game_in_fight()) return false;
    if (cfg->state.round_live_battle_state_addr != 0u &&
        *recomp_memory_u32(cfg->state.round_live_battle_state_addr) != cfg->state.round_live_battle_state_value)
        return false;
    if (cfg->state.round_live_phase_addr != 0u &&
        *recomp_memory(cfg->state.round_live_phase_addr, 1u) != cfg->state.round_live_phase_value)
        return false;
    if (cfg->state.tasks_suspended_addr != 0u && *recomp_memory(cfg->state.tasks_suspended_addr, 1u) != 0u)
        return false;
    if (cfg->state.round_timer_addr != 0u && *recomp_memory(cfg->state.round_timer_addr, 1u) == 0u &&
        (cfg->state.round_timer_hundredths_addr == 0u ||
            *recomp_memory(cfg->state.round_timer_hundredths_addr, 1u) == 0u))
        return false;
    if (cfg->state.fighter_life_addr != 0u) {
        for (uint32_t side = 0u; side < 2u; ++side) {
            const uint8_t *life = recomp_memory(
                cfg->state.fighter_life_addr + side * cfg->state.fighter_life_stride, 2u);
            if ((int16_t)(life[0] | life[1] << 8) <= 0) return false;
        }
    }
    return true;
}

static uint64_t read_xuid(uint32_t address)
{
    uint64_t xuid;
    memcpy(&xuid, recomp_memory(address, sizeof xuid), sizeof xuid);
    return xuid;
}

static bool session_member_is_local(uint32_t member, bool check_local_xuid)
{
    const RecompGameRollbackConfig *cfg = recomp_game_rollback_config();
    if (*recomp_memory(member + SESSION_PLAYER_LOCAL, 1u) != 0u) return true;
    const uint64_t xuid = read_xuid(member + SESSION_PLAYER_XUID);
    if (xuid == 0u) return false;
    if (check_local_xuid && cfg->state.local_xuid != 0u) {
        const uint64_t local_xuid = read_xuid(cfg->state.local_xuid);
        if (local_xuid != 0u && xuid == local_xuid) return true;
    }
    if (cfg->state.online_users != 0u) {
        const uint64_t online_user = read_xuid(cfg->state.online_users);
        if (online_user != 0u && xuid == online_user) return true;
    }
    return false;
}

/* The virtual address of the session member with this XUID, or 0. A XUID on
   two records with different addresses names no one: the two sides could pick
   different records and swap the pads. */
static uint32_t session_player_address(uint64_t xuid)
{
    const RecompGameRollbackConfig *cfg = recomp_game_rollback_config();
    if (cfg->state.session_players == 0u || cfg->state.session_player_count == 0u) return 0u;
    uint32_t count = *recomp_memory_u32(cfg->state.session_player_count);
    if (count > SESSION_SLOTS) count = SESSION_SLOTS;
    uint32_t found = 0u;
    for (uint32_t slot = 0u; slot < count; ++slot) {
        const uint32_t member = *recomp_memory_u32(cfg->state.session_players + 4u * slot);
        if (member == 0u || read_xuid(member + SESSION_PLAYER_XUID) != xuid) continue;
        const uint32_t ina = *recomp_memory_u32(member + SESSION_PLAYER_SOCKADDR_INA);
        if (ina == 0u || ina == found) continue;
        if (found != 0u) return 0u;
        found = ina;
    }
    return found;
}

/* The pair the game's own lockstep picked, which in a 3+ player session need
   not be slots 0 and 1. Sets flagged while bit 0 of the lockstep flags names
   that pair; the game then never reads the slots (online_get_local_player_slot
   0x298f70 answers -1 for a local XUID matching neither participant), so the
   caller must not fall back to them. False when it cannot name both, or the
   local player is neither participant (a spectator). */
static bool lockstep_fight_pair(uint32_t *local, uint32_t *opponent, bool *flagged)
{
    const RecompGameRollbackConfig *cfg = recomp_game_rollback_config();
    if (cfg->state.lockstep_flags == 0u || (*recomp_memory(cfg->state.lockstep_flags, 1u) & 1u) == 0u)
        return false;
    *flagged = true;
    if (cfg->state.lockstep_player0 == 0u || cfg->state.lockstep_player1 == 0u || cfg->state.local_xuid == 0u)
        return false;
    const uint64_t first = read_xuid(cfg->state.lockstep_player0);
    const uint64_t second = read_xuid(cfg->state.lockstep_player1);
    if (first == 0u || second == 0u) return false;
    const uint32_t first_ina = session_player_address(first);
    const uint32_t second_ina = session_player_address(second);
    /* Two fighters at one address cannot be ordered into two players: both
       sides would pick the same index and swap the pads. */
    if (first_ina == 0u || second_ina == 0u || first_ina == second_ina) return false;
    const uint64_t user = read_xuid(cfg->state.local_xuid);
    if (user == first) {
        if (local != NULL) *local = first_ina;
        if (opponent != NULL) *opponent = second_ina;
        return true;
    }
    if (user == second) {
        if (local != NULL) *local = second_ina;
        if (opponent != NULL) *opponent = first_ina;
        return true;
    }
    return false;
}

/* The two-player layout: slots 0 and 1 hold the fighters. */
static bool slot_fight_pair(uint32_t *local, uint32_t *opponent)
{
    const RecompGameRollbackConfig *cfg = recomp_game_rollback_config();
    if (cfg->state.session_players == 0u) return false;
    uint32_t address[FIGHTER_SLOTS] = {0u, 0u};
    bool mine[FIGHTER_SLOTS] = {false, false};
    unsigned fighters = 0u;
    for (uint32_t slot = 0u; slot < FIGHTER_SLOTS; ++slot) {
        const uint32_t member = *recomp_memory_u32(cfg->state.session_players + 4u * slot);
        if (member == 0u) continue;
        const uint32_t ina = *recomp_memory_u32(member + SESSION_PLAYER_SOCKADDR_INA);
        if (ina == 0u) continue;
        address[fighters] = ina;
        mine[fighters] = session_member_is_local(member, false);
        ++fighters;
    }
    if (fighters != FIGHTER_SLOTS || mine[0] == mine[1] || address[0] == address[1]) return false;
    const unsigned own = mine[0] ? 0u : 1u;
    if (local != NULL) *local = address[own];
    if (opponent != NULL) *opponent = address[1u - own];
    return true;
}

static int32_t live_top_page(uint32_t stack, uint32_t direct_addr, size_t name_count)
{
    if (stack != 0u) {
        const int8_t index = (int8_t)*recomp_memory(stack + LIVE_PAGE_INDEX, 1u);
        if (*recomp_memory(stack + LIVE_PAGE_SHOWN, 1u) == 0u || index < 0 || (uint32_t)index >= LIVE_PAGE_STACK)
            return -1;
        const int32_t page = (int32_t)*recomp_memory_u32(stack + 4u * (uint32_t)index);
        return page >= 0 && (size_t)page < name_count ? page : -1;
    }
    if (direct_addr != 0u) {
        const uint32_t val = *recomp_memory_u32(direct_addr);
        return val != 0u ? (int32_t)val : -1;
    }
    return -1;
}

void recomp_game_live_screen(RecompGameLiveScreen *screen)
{
    const RecompGameRollbackConfig *cfg = recomp_game_rollback_config();
    screen->game_mode = cfg->state.game_mode_addr != 0u ? *recomp_memory(cfg->state.game_mode_addr, 1u) : 0u;
    screen->scene = cfg->state.frontend_scene_addr != 0u ? *recomp_memory(cfg->state.frontend_scene_addr, 1u) : 0u;
    screen->scene_table = cfg->state.frontend_scene_table_addr != 0u
        ? *recomp_memory_u32(cfg->state.frontend_scene_table_addr) : 0u;
    screen->live_page = live_top_page(cfg->state.live_pages_addr, cfg->state.live_screen_direct_addr,
        cfg->state.live_page_name_count);
    screen->live_overlay = live_top_page(cfg->state.live_overlay_pages_addr, cfg->state.live_overlay_direct_addr,
        cfg->state.live_page_name_count);
    screen->session_players = cfg->state.session_player_count != 0u
        ? *recomp_memory_u32(cfg->state.session_player_count) : 0u;
    screen->match_role = cfg->state.match_role_addr != 0u ? *recomp_memory_u32(cfg->state.match_role_addr) : 0u;
    screen->lockstep_flags = cfg->state.lockstep_flags != 0u
        ? *recomp_memory(cfg->state.lockstep_flags, 1u) : 0u;
}

const char *recomp_game_live_page_name(int32_t page)
{
    const RecompGameRollbackConfig *cfg = recomp_game_rollback_config();
    if (page < 0 || (size_t)page >= cfg->state.live_page_name_count || cfg->state.live_page_names == NULL)
        return "none";
    return cfg->state.live_page_names[page];
}

bool recomp_game_live_page_saves(int32_t page)
{
    const RecompGameRollbackConfig *cfg = recomp_game_rollback_config();
    if (page < 0 || page >= 64) return false;
    return (cfg->state.live_page_save_mask & (UINT64_C(1) << (unsigned)page)) != 0u;
}

bool recomp_game_live_overlay_saves(void)
{
    const RecompGameRollbackConfig *cfg = recomp_game_rollback_config();
    if (cfg->state.live_overlay_pages_addr != 0u) {
        return recomp_game_live_page_saves(live_top_page(cfg->state.live_overlay_pages_addr, 0u,
            cfg->state.live_page_name_count));
    }
    if (cfg->state.live_overlay_save_addr != 0u) {
        return *recomp_memory_u32(cfg->state.live_overlay_save_addr) != 0u;
    }
    return false;
}

bool recomp_game_in_active_fight(void)
{
    const RecompGameRollbackConfig *cfg = recomp_game_rollback_config();
    if (recomp_fast_ram == NULL) return false;
    if (!recomp_game_in_fight()) return false;
    if (cfg->state.pause_menu_open_addr != 0u && *recomp_memory(cfg->state.pause_menu_open_addr, 1u) != 0u)
        return false;
    if (cfg->state.online_pause_open_addr != 0u && *recomp_memory_u32(cfg->state.online_pause_open_addr) != 0u)
        return false;
    if (cfg->state.sparring_menu_open_addr != 0u && *recomp_memory(cfg->state.sparring_menu_open_addr, 1u) != 0u)
        return false;
    if (cfg->state.battle_demo_scene_addr != 0u && *recomp_memory(cfg->state.battle_demo_scene_addr, 1u) != 0u)
        return false;
    if (cfg->state.battle_players_addr != 0u &&
        *recomp_memory(cfg->state.battle_players_addr, 1u) > cfg->state.battle_players_max)
        return false;
    if (cfg->state.battle_game_mode_addr != 0u) {
        const uint8_t battle_mode = *recomp_memory(cfg->state.battle_game_mode_addr, 1u);
        if (battle_mode >= cfg->state.watch_mode_first && battle_mode <= cfg->state.watch_mode_last) return false;
    }
    if (cfg->state.battle_state_addr != 0u) {
        const uint32_t battle_state = *recomp_memory_u32(cfg->state.battle_state_addr);
        if (battle_state != cfg->state.battle_state_fight && battle_state != cfg->state.battle_state_round_end)
            return false;
    }
    if (cfg->state.fight_phase_addr != 0u &&
        *recomp_memory(cfg->state.fight_phase_addr, 1u) == cfg->state.fight_phase_paused)
        return false;
    if (cfg->state.live_overlay_pages_addr != 0u &&
        live_top_page(cfg->state.live_overlay_pages_addr, 0u, cfg->state.live_page_name_count) >= 0)
        return false;
    return true;
}

RecompGameProgress recomp_game_progress(void)
{
    const RecompGameRollbackConfig *cfg = recomp_game_rollback_config();
    if (!recomp_game_in_fight()) {
        return *recomp_memory(GUEST_GAME_MODE_STATE, 1u) == GUEST_GAME_MODE_FRONTEND
            ? RECOMP_GAME_PROGRESS_MENU : RECOMP_GAME_PROGRESS_BOOT;
    }
    /* The KO freeze can be shorter than the replay and the result after it (battle states 4 and 5). */
    if (*recomp_memory_u32(cfg->state.battle_state_addr) >= cfg->state.battle_state_round_end)
        return RECOMP_GAME_PROGRESS_ROUND_OVER;
    if (!recomp_game_in_active_fight() || *recomp_memory(cfg->state.tasks_suspended_addr, 1u) != 0u)
        return RECOMP_GAME_PROGRESS_BATTLE;
    return recomp_game_round_live() ? RECOMP_GAME_PROGRESS_FIGHT : RECOMP_GAME_PROGRESS_ROUND_OVER;
}

uint32_t recomp_game_active_pad(void)
{
    const uint32_t addr = recomp_game_rollback_config()->state.frontend_active_pad;
    if (addr == 0u) return 0u;
    const uint8_t pad = *recomp_memory(addr, 1u);
    return pad < 4u ? (uint32_t)pad : 0u;
}

bool recomp_game_live_is_host(void)
{
    const uint32_t addr = recomp_game_rollback_config()->state.online_host_task;
    return addr != 0u && *recomp_memory_u32(addr) != 0u;
}

bool recomp_game_live_host_awaits_fight(void)
{
    enum { MATCH_ROLE_FIGHT = 4u, MSG10_AWAITS_HEADER = 2u, BATTLE_MODE_SURVIVAL = 6u, BATTLE_MODE_TEAM = 8u };
    const RecompGameRollbackConfig *cfg = recomp_game_rollback_config();
    if (cfg->state.msg10_state == 0u || cfg->state.battle_game_mode_addr == 0u || cfg->state.match_role_addr == 0u ||
        !recomp_game_live_is_host()) return false;
    const uint8_t mode = *recomp_memory(cfg->state.battle_game_mode_addr, 1u);
    return *recomp_memory_u32(cfg->state.match_role_addr) == MATCH_ROLE_FIGHT &&
        *recomp_memory_u32(cfg->state.msg10_state) == MSG10_AWAITS_HEADER &&
        mode != BATTLE_MODE_SURVIVAL && mode != BATTLE_MODE_TEAM;
}

static bool session_slot_is_host(uint32_t slot)
{
    const RecompGameRollbackConfig *cfg = recomp_game_rollback_config();
    if (cfg->state.session_player0_flags == 0u) return false;
    return (*recomp_memory(cfg->state.session_player0_flags + slot * cfg->state.session_player_stride, 1u) & 0x80u) != 0u;
}

RecompGameLiveLeave recomp_game_live_leave_action(uint32_t opponent_ina)
{
    const RecompGameRollbackConfig *cfg = recomp_game_rollback_config();
    RecompGameLiveLeave action = {RECOMP_GAME_LIVE_LEAVE_NONE, 0u, 0u};
    if (opponent_ina == 0u || cfg->state.session_players == 0u || cfg->state.session_player_count == 0u)
        return action;
    uint32_t count = *recomp_memory_u32(cfg->state.session_player_count);
    if (count > SESSION_SLOTS) count = SESSION_SLOTS;

    /* One scan over g_session_players finds the opponent's XUID, the live host,
       and the first remaining member (slot-0 successor if the host dropped). */
    uint32_t host_ina = 0u, successor_member = 0u, successor_ina = 0u;
    bool host_is_local = false;
    for (uint32_t slot = 0u; slot < count; ++slot) {
        const uint32_t member = *recomp_memory_u32(cfg->state.session_players + 4u * slot);
        if (member == 0u) continue;
        const uint32_t ina = *recomp_memory_u32(member + SESSION_PLAYER_SOCKADDR_INA);
        if (action.opponent_xuid == 0u && ina == opponent_ina)
            action.opponent_xuid = read_xuid(member + SESSION_PLAYER_XUID);
        if (successor_member == 0u && ina != opponent_ina) {
            successor_member = member;
            successor_ina = ina;
        }
        if (host_ina == 0u && !host_is_local && session_slot_is_host(slot)) {
            if (session_member_is_local(member, true)) host_is_local = true;
            else host_ina = ina;
        }
    }
    if (action.opponent_xuid == 0u) return action;
    if (cfg->state.online_host_task != 0u && *recomp_memory_u32(cfg->state.online_host_task) != 0u) {
        action.kind = RECOMP_GAME_LIVE_LEAVE_LOCAL;
        return action;
    }
    /* Local slot still carries the host bit while ONLINE_HOST_TASK is 0 (mid-teardown):
       do not target our own address or queue locally into host migration. */
    if (host_is_local || host_ina == 0u) return action;
    if (host_ina != opponent_ina) {
        action.kind = RECOMP_GAME_LIVE_LEAVE_FORWARD;
        action.target_ina = host_ina;
        return action;
    }
    /* The dropped opponent was the host: only the first remaining member in
       g_session_players should handle type 6 and call FUN_002a29c0 to migrate
       the session, matching retail's slot-0 election (FUN_00293610). */
    if (successor_member == 0u) return action;
    if (session_member_is_local(successor_member, true)) {
        action.kind = RECOMP_GAME_LIVE_LEAVE_LOCAL;
    } else if (successor_ina != 0u) {
        action.kind = RECOMP_GAME_LIVE_LEAVE_FORWARD;
        action.target_ina = successor_ina;
    }
    return action;
}

/* Player 0's address, then player 1's. */
static bool live_players(uint32_t at[2])
{
    const RecompGameRollbackConfig *cfg = recomp_game_rollback_config();
    if (cfg->state.session_players == 0u || cfg->state.session_player_count == 0u) return false;
    at[0] = at[1] = 0u;
    if (cfg->state.lockstep_flags != 0u && (*recomp_memory(cfg->state.lockstep_flags, 1u) & 1u) != 0u) {
        if (cfg->state.lockstep_player0 == 0u || cfg->state.lockstep_player1 == 0u) return false;
        const uint64_t first = read_xuid(cfg->state.lockstep_player0), second = read_xuid(cfg->state.lockstep_player1);
        if (first == 0u || second == 0u) return false;
        at[0] = session_player_address(first);
        at[1] = session_player_address(second);
    } else {
        if (*recomp_memory_u32(cfg->state.session_player_count) < FIGHTER_SLOTS) return false;
        for (uint32_t slot = 0u; slot < FIGHTER_SLOTS; ++slot) {
            const uint32_t member = *recomp_memory_u32(cfg->state.session_players + 4u * slot);
            if (member != 0u) at[slot] = *recomp_memory_u32(member + SESSION_PLAYER_SOCKADDR_INA);
        }
    }
    return at[0] != 0u && at[1] != 0u && at[0] != at[1];
}

bool recomp_game_live_member(uint32_t ina)
{
    const RecompGameRollbackConfig *cfg = recomp_game_rollback_config();
    if (cfg->state.session_players == 0u || cfg->state.session_player_count == 0u) return false;
    uint32_t count = *recomp_memory_u32(cfg->state.session_player_count);
    if (count > SESSION_SLOTS) count = SESSION_SLOTS;
    for (uint32_t slot = 0u; slot < count; ++slot) {
        const uint32_t member = *recomp_memory_u32(cfg->state.session_players + 4u * slot);
        if (member != 0u && *recomp_memory_u32(member + SESSION_PLAYER_SOCKADDR_INA) == ina) return true;
    }
    return false;
}

bool recomp_game_live_sides(uint32_t side[2])
{
    uint32_t at[2];
    const RecompGameRollbackConfig *cfg = recomp_game_rollback_config();
    if (cfg->state.lockstep_player0_side == 0u || cfg->state.session_player0_flags == 0u || !live_players(at))
        return false;
    const unsigned first = cfg->state.lockstep_flags != 0u && (*recomp_memory(cfg->state.lockstep_flags, 1u) & 1u) != 0u
        ? *recomp_memory_u32(cfg->state.lockstep_player0_side) & 1u
        : *recomp_memory(cfg->state.session_player0_flags, 1u) >> 3 & 1u;
    side[first] = at[0];
    side[1u - first] = at[1];
    return true;
}

bool recomp_game_live_fighters(uint32_t pair[2])
{
    uint32_t at[2];
    if (!live_players(at)) return false;
    pair[0] = at[0] < at[1] ? at[0] : at[1];
    pair[1] = at[0] < at[1] ? at[1] : at[0];
    return true;
}

bool recomp_game_live_fight_pair(uint32_t *local, uint32_t *opponent)
{
    bool flagged = false;
    if (lockstep_fight_pair(local, opponent, &flagged)) return true;
    /* A flagged pair the runner cannot use names no fighters: a spectator, or
       a participant gone from the table. The slots would roll back someone
       else's fight. */
    if (flagged) return false;
    /* Without the lockstep pair the game itself takes slots 0 and 1 as the
       fighters and the slot marked at +0x2c as the local one
       (online_get_local_player_slot 0x298f70), in a lobby of any size. A
       spectator sits outside slots 0 and 1, so neither slot carries its
       marks and the slots name no local fighter. */
    return slot_fight_pair(local, opponent);
}

/* The fighters' ids as hit_voice.c and story_roster.c name them. */
const char *recomp_game_character_name(uint8_t id)
{
    static const char *const names[25] = {
        [0] = "Zack", [1] = "Tina", [2] = "Jann Lee", [3] = "Ein", [4] = "Ryu", [5] = "Kasumi",
        [6] = "Gen Fu", [7] = "Helena", [8] = "Leon", [9] = "Bass", [12] = "Leifang", [13] = "Ayane",
        [17] = "Tengu", [20] = "Christie", [21] = "Hitomi", [24] = "Bayman",
    };
    return id < 25u && names[id] != NULL ? names[id] : "";
}

/* DOA2U's alone: only its runner shows presence. */
enum {
    TAG_MATCH = GUEST_GAME_TAG_MATCH,
    TEAM_PICKS = 0x0087ae0cu,       /* u8 per member, 7 a side; a tag pair is the first two */
    TEAM_PICKS_SIDE = 7u,
    SIDE_HUMAN = GUEST_FIELD_AT(GUEST_MATCH_SIDES, 0, GuestMatchSide, human), /* u8; the character follows */
    SIDE_STRIDE = sizeof(GuestMatchSide),
    GAME_MODE_LIVE_MENUS = 21u,
    BATTLE_PLAYERS_DEMO = 4u,
};

/* The side the local player fights on online, or -1 for a spectator
   (online_get_local_player_slot 0x298f70, online_get_player0_side 0x299fa0). */
static int online_local_side(void)
{
    const RecompGameRollbackConfig *cfg = recomp_game_rollback_config();
    const bool flagged = (*recomp_memory(cfg->state.lockstep_flags, 1u) & 1u) != 0u;
    int slot = -1; /* 1 when the local player is session player 0, 0 for player 1 */
    if (flagged) {
        const uint64_t local = read_xuid(cfg->state.local_xuid);
        if (read_xuid(cfg->state.lockstep_player0) == local) slot = 1;
        else if (read_xuid(cfg->state.lockstep_player1) == local) slot = 0;
    } else {
        for (uint32_t member = 0u; member < 2u && slot < 0; ++member) {
            const uint32_t record = *recomp_memory_u32(cfg->state.session_players + 4u * member);
            if (record != 0u && *recomp_memory(record + SESSION_PLAYER_LOCAL, 1u) != 0u) slot = 1 - (int)member;
        }
    }
    if (slot < 0) return -1;
    const uint32_t player0_side = flagged ? *recomp_memory_u32(cfg->state.lockstep_player0_side) & 1u
                                          : (*recomp_memory(cfg->state.session_player0_flags, 1u) >> 3) & 1u;
    return (int)(player0_side ^ (uint32_t)slot ^ 1u);
}

static void side_names(char *out, size_t size, uint32_t side, bool tag)
{
    const uint8_t first = tag ? *recomp_memory(TEAM_PICKS + side * TEAM_PICKS_SIDE, 1u)
        : *recomp_memory(SIDE_HUMAN + side * SIDE_STRIDE + 1u, 1u);
    const char *partner = tag ?
        recomp_game_character_name(*recomp_memory(TEAM_PICKS + side * TEAM_PICKS_SIDE + 1u, 1u)) : "";
    snprintf(out, size, "%s%s%s", recomp_game_character_name(first), partner[0] != '\0' ? " & " : "", partner);
}

static const char *battle_mode_name(uint8_t mode)
{
    static const char *const modes[] = {
        [3] = "Story", [4] = "Time Attack", [5] = "Versus", [6] = "Survival", [7] = "Tag Battle",
        [8] = "Team Battle", [9] = "Sparring", [10] = "Tag Sparring", [11] = "Watch", [12] = "Tag Watch",
        [13] = "Replay", [14] = "Replay", [15] = "Replay", [16] = "Replay",
    };
    return mode < sizeof modes / sizeof *modes ? modes[mode] : NULL;
}

const char *recomp_game_mode_name(void)
{
    const char *name = battle_mode_name(*recomp_memory(GUEST_BATTLE_GAME_MODE, 1u));
    return name != NULL ? name : "none";
}

void recomp_game_presence(char *details, size_t details_size, char *state, size_t state_size)
{
    const RecompGameRollbackConfig *cfg = recomp_game_rollback_config();
    const uint32_t session = *recomp_memory_u32(cfg->state.session_player_count);
    const uint8_t mode = *recomp_memory(cfg->state.battle_game_mode_addr, 1u);
    const uint8_t players = *recomp_memory(cfg->state.battle_players_addr, 1u);
    state[0] = '\0';
    if (!recomp_game_in_fight() || battle_mode_name(mode) == NULL ||
        players == BATTLE_PLAYERS_DEMO || *recomp_memory(cfg->state.battle_demo_scene_addr, 1u) != 0u) {
        if (session != 0u) {
            snprintf(details, details_size, "Online lobby");
            snprintf(state, state_size, "%u player%s", (unsigned)session, session == 1u ? "" : "s");
        } else {
            snprintf(details, details_size, "%s",
                *recomp_memory(cfg->state.game_mode_addr, 1u) == GAME_MODE_LIVE_MENUS ? "Browsing DOA ONLINE" : "In menus");
        }
        return;
    }

    const bool tag = *recomp_memory(TAG_MATCH, 1u) != 0u;
    const bool named_tag = mode == 7u || mode == 10u || mode == 12u;
    const int online_side = session != 0u ? online_local_side() : 0;
    const bool watching = online_side < 0; /* the player flag's 3 also follows an offline fight */
    snprintf(details, details_size, "%s%s%s%s", watching ? "Spectating " : "", session != 0u ? "Online " : "",
        battle_mode_name(mode), tag && !named_tag ? " Tag" : "");

    uint32_t first = online_side > 0 ? 1u : 0u;
    if (session == 0u && *recomp_memory(SIDE_HUMAN, 1u) == 0u &&
        *recomp_memory(SIDE_HUMAN + SIDE_STRIDE, 1u) != 0u)
        first = 1u;
    char own[48], other[48];
    side_names(own, sizeof own, first, tag);
    side_names(other, sizeof other, 1u - first, tag);
    if (own[0] != '\0' && other[0] != '\0') snprintf(state, state_size, "%s vs %s", own, other);
}
