/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "christie_internal.h"

extern void sub_000140D0(void);
extern void sub_000149A0(void);
extern void sub_00016320(void);
extern void sub_00017E50(void);
extern void sub_00018C50(void);
extern void sub_0001A5B0(void);
extern void sub_00021420(void);
extern void sub_00021430(void);
extern void sub_00025220(void);
extern void sub_00025450(void);
extern void sub_00025710(void);
extern void sub_00025850(void);
extern void sub_0002F120(void);
extern void sub_0002F2E0(void);
extern void sub_000638E0(void);
extern void sub_00097C90(void);
extern void sub_000C3F70(void);
extern void sub_000C48C0(void);
extern void sub_000C4900(void);
extern void sub_000C7410(void);
extern void sub_000C7770(void);
extern void sub_000C8040(void);
extern void sub_000CA010(void);
extern void sub_000D3E60(void);
extern void sub_000D46F0(void);
extern void sub_000D50D0(void);
extern void sub_000D60A0(void);
extern void sub_000DBCC0(void);
extern void sub_000DC100(void);
extern void sub_000DC2D0(void);
extern void sub_000DC4C0(void);
extern void sub_000DC640(void);
extern void sub_000DCBC0(void);
extern void sub_000DFBD0(void);
extern void sub_000E3DF0(void);
extern void sub_000E6090(void);
extern void sub_000F35D0(void);
extern void sub_000F4BE0(void);
extern void sub_000F5AD0(void);
extern void sub_00108CB0(void);
extern void sub_001091B0(void);
extern void sub_0010ACE0(void);
extern void sub_0010BA60(void);
extern void sub_0010BEC0(void);
extern void sub_0010EBE0(void);
extern void sub_0010EFF0(void);
extern void sub_0010F230(void);
extern void sub_00146E90(void);
extern void sub_0028A110(void);
extern void sub_0028A8D0(void);
extern void sub_00292050(void);
extern void sub_00292970(void);
extern void sub_003352A4(void);

static void with_launches(RecompFunction read_rows)
{
    if (!christie.enabled || !christie.assets.launch_rows ||
        (*recomp_memory(SIDE_CHARACTER, 1u) != CHRISTIE &&
         *recomp_memory(SIDE_CHARACTER + SIDE_SIZE, 1u) != CHRISTIE)) {
        read_rows();
        return;
    }
    uint8_t saved[LAUNCH_BYTES];
    uint8_t *rows = recomp_memory(EXTRA_LAUNCHES, LAUNCH_BYTES);
    memcpy(saved, rows, sizeof saved);
    memcpy(rows, recomp_memory(christie.assets.launch_rows, LAUNCH_BYTES), sizeof saved);
    read_rows();
    memcpy(rows, saved, sizeof saved);
}

static void launch_speed(void) { with_launches(sub_000F35D0); }
static void launch_start(void) { with_launches(sub_000F4BE0); }
static void launch_step(void) { with_launches(sub_000F5AD0); }

static void with_dummy(RecompFunction step, bool menu)
{
    if (!christie.enabled || !christie.assets.dummy_actions) {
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
        saved[i] = christie_get_u16(DUMMY_ACTIONS + 0x20u * i);
        christie_put_u16(DUMMY_ACTIONS + 0x20u * i, christie_get_u16(christie.assets.dummy_actions + 2u * i));
    }
    *recomp_memory_u32(DUMMY_COMBOS) = christie.assets.dummy_actions + 8u;
    *recomp_memory(DUMMY_COUNTS, 1u) = COMBOS;
    step();
    *recomp_memory(DUMMY_COUNTS, 1u) = count;
    *recomp_memory_u32(DUMMY_COMBOS) = combos;
    for (unsigned i = 0; i < 4u; ++i) christie_put_u16(DUMMY_ACTIONS + 0x20u * i, saved[i]);
}

static void dummy_step(void) { with_dummy(sub_0028A110, false); }
static void dummy_reply(void) { with_dummy(sub_0028A8D0, false); }
static void dummy_draw(void) { with_dummy(sub_00097C90, true); }
static void dummy_menu(void) { with_dummy(sub_00292050, true); }

/* Zero the outer 0xffffffff sentinel of DOA3 C1's joint extra-list after 0x638e0 relocates it. */
static void joint_relocate_extra(void)
{
    const uint32_t obj = recomp_runtime.registers.eax;
    const uint32_t list = recomp_runtime.registers.ecx;
    sub_000638E0();
    if (!christie.enabled || obj == 0u || list == 0u) return;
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
    if (!christie.enabled || *recomp_memory(esp + 4u, 1u) != CHRISTIE) {
        sub_00292970();
        return;
    }
    const uint16_t move = christie_get_u16(esp + 8u);
    uint32_t row = 0u;
    for (unsigned i = 0u; christie.assets.rumble_list && i < RUMBLE_ROWS && !row; ++i) {
        const uint32_t address = christie.assets.rumble_list + i * RUMBLE_ROW_SIZE;
        if (christie_get_u16(address) == move) row = address;
    }
    for (unsigned i = 0u; i < COMMON_RUMBLE_ROWS && row == 0u; ++i) {
        const uint32_t address = COMMON_RUMBLE + i * RUMBLE_ROW_SIZE;
        if (christie_get_u16(address) == move) row = address;
    }
    kernel_return_caller_cleanup(row);
}

static void with_index(RecompFunction update, bool swap, uint8_t stat_index)
{
    uint8_t *index = recomp_memory(STAT_INDEX + CHRISTIE, 1u);
    const uint8_t saved = *index;
    if (swap) *index = stat_index;
    update();
    *index = saved;
}

static void stats_start(void) { with_index(sub_00025220, christie.enabled, NO_RECORD); }
static void stats_win(void) { with_index(sub_00025450, christie.enabled, NO_RECORD); }
static void stats_loss(void) { with_index(sub_00025710, christie.enabled, NO_RECORD); }
static void stats_draw(void) { with_index(sub_00025850, christie.enabled, NO_RECORD); }
static void bank_file(void) { with_index(sub_000D46F0, christie.enabled && christie.sound_bank, BANK_INDEX); }
static void bank_preload(void) { with_index(sub_000D60A0, christie.enabled && christie.sound_bank, BANK_INDEX); }
static void ai_reply(void) { with_index(sub_000140D0, christie.enabled, NO_RECORD); }
static void ai_comeback(void) { with_index(sub_000149A0, christie.enabled, NO_RECORD); }

/* Its other branches read more per-stat tables, whose entry 15 is not hers. */
static void ai_neutral(void)
{
    const bool downed = christie.enabled &&
        *recomp_memory(*recomp_memory_u32(AI_OPPONENT) + MOTION_CLASS, 1u) == CLASS_DOWNED;
    with_index(sub_00018C50, downed, NO_RECORD);
}

static void apply_tag_patch(uint32_t slot, uint32_t patch)
{
    const uint32_t mot_index = *recomp_memory_u32(FIGHTER_MOT_INDEX + slot * 4u);
    if (mot_index == 0u || patch == 0u) return;
    for (uint32_t p = patch; ; p += 8u) {
        const int32_t mot = (int32_t)*recomp_memory_u32(p);
        if (mot < 0) break;
        *recomp_memory_u32(mot_index + (uint32_t)mot * 4u) = patch + *recomp_memory_u32(p + 4u);
    }
}

static void motion_load(void)
{
    const uint8_t slot = *recomp_memory(recomp_runtime.registers.esp + 4u, 1u);
    with_index(sub_000D50D0, christie.enabled, NO_PATCH);
    if (!christie.enabled || slot >= 4u) return;
    const uint32_t entry = MODEL_SLOTS + (uint32_t)slot * 0x10u;
    if (*recomp_memory(entry, 1u) != 0xffu) return;
    const uint8_t loaded = *recomp_memory(entry + 5u, 1u);
    uint8_t partner = *recomp_memory(entry + 4u, 1u);
    if (partner == 0xfeu)
        partner = *recomp_memory(TEAM_PICKS + (uint32_t)(slot & 1u) * PICK_SIDE + ((uint32_t)(slot ^ 2u) >> 1), 1u);
    if (*recomp_memory(entry + 7u, 1u) == partner) return;
    if (loaded == CHRISTIE && partner == HELENA && christie.assets.tag_patch_ch != 0u) {
        apply_tag_patch(slot, christie.assets.tag_patch_ch);
        *recomp_memory(entry + 7u, 1u) = HELENA;
    } else if (loaded == HELENA && partner == CHRISTIE &&
               christie.assets.helena_tag_throw && christie.assets.tag_patch_hc != 0u) {
        apply_tag_patch(slot, christie.assets.tag_patch_hc);
        *recomp_memory(entry + 7u, 1u) = CHRISTIE;
    }
}

static void patch_ready(void)
{
    const uint32_t esp = recomp_runtime.registers.esp;
    const uint8_t slot = *recomp_memory(esp + 4u, 1u);
    const uint8_t lead = *recomp_memory(esp + 8u, 1u);
    const uint8_t partner = *recomp_memory(esp + 12u, 1u);
    with_index(sub_000D3E60, christie.enabled, NO_PATCH);
    if (!christie.enabled || recomp_runtime.registers.eax == 0u || slot >= 4u) return;
    const bool need_patch =
        (lead == CHRISTIE && partner == HELENA && christie.assets.tag_patch_ch != 0u) ||
        (lead == HELENA && partner == CHRISTIE && christie.assets.helena_tag_throw &&
         christie.assets.tag_patch_hc != 0u);
    if (!need_patch) return;
    const uint32_t entry = MODEL_SLOTS + (uint32_t)slot * 0x10u;
    if (*recomp_memory(entry, 1u) != 0xffu ||
        *recomp_memory(entry + 5u, 1u) != lead ||
        *recomp_memory(entry + 7u, 1u) != partner)
        recomp_runtime.registers.eax = 0u;
}

static void tag_wall_offset(void)
{
    const uint32_t esp = recomp_runtime.registers.esp;
    const uint32_t side = *recomp_memory_u32(esp + 8u);
    const uint32_t kind = *recomp_memory_u32(esp + 12u);
    if (christie.enabled && christie.assets.helena_tag_throw && kind == 2u && side < 2u &&
        *recomp_memory(SIDE_CHARACTER + side * SIDE_SIZE, 1u) == HELENA &&
        christie_get_u16(SIDE_SETUP + side * SIDE_SIZE + RECORD_MOVE) == TAG_PAIR_HC_MOVE) {
        uint8_t saved[12], row[12] = {HELENA, 0u};
        const uint16_t mv = TAG_PAIR_HC_MOVE;
        const float x_off = 3.4f, z_off = 0.0f;
        memcpy(row + 2u, &mv, 2u);
        memcpy(row + 4u, &x_off, 4u);
        memcpy(row + 8u, &z_off, 4u);
        uint8_t *table = recomp_memory(TAG_WALL_TABLE2, sizeof saved);
        memcpy(saved, table, sizeof saved);
        memcpy(table, row, sizeof row);
        sub_0010ACE0();
        memcpy(table, saved, sizeof saved);
        return;
    }
    sub_0010ACE0();
}

static void with_tag_moves(RecompFunction step)
{
    const uint32_t fighter = *recomp_memory_u32(AI_FIGHTER);
    if (!christie.enabled || fighter == 0u || *recomp_memory(fighter + 1u, 1u) != CHRISTIE) {
        step();
        return;
    }
    const uint32_t entry = AI_TAG_MOVES + 2u * *recomp_memory(STAT_INDEX + CHRISTIE, 1u);
    const uint16_t mine[3] = {AI_TAG_MOVE, 0u, AI_TAG_MOVE};
    uint16_t saved[3];
    for (uint32_t i = 0u; i < 3u; ++i) {
        saved[i] = christie_get_u16(entry + 0x20u * i);
        christie_put_u16(entry + 0x20u * i, mine[i]);
    }
    step();
    for (uint32_t i = 0u; i < 3u; ++i) christie_put_u16(entry + 0x20u * i, saved[i]);
}

static void ai_step(void) { with_tag_moves(sub_00016320); }
static void ai_entry(void) { with_tag_moves(sub_00017E50); }

static void tag_plays(void)
{
    const uint32_t team = TEAM_PICKS + PICK_SIDE * (kernel_arg(1) & 1u);
    const uint8_t a = *recomp_memory(team, 1u), b = *recomp_memory(team + 1u, 1u);
    if (!christie.enabled || (a != CHRISTIE && b != CHRISTIE)) {
        sub_000C4900();
        return;
    }
    const uint8_t other = a == CHRISTIE ? b : a;
    if (other != CHRISTIE && other <= BAYMAN) {
        const uint8_t partner = *recomp_memory(STAT_INDEX + other, 1u);
        if (partner < NO_RECORD) christie_count_plays(partner, 1u);
    }
    kernel_return_caller_cleanup(0u);
}

bool christie_player_picked(void)
{
    const uint32_t picks = PICKS + PICK_SIDE * (*recomp_memory(PLAYER_SIDE, 1u) & 1u);
    return christie.enabled && (*recomp_memory(picks, 1u) == CHRISTIE ||
        (*recomp_memory(TAG_MATCH, 1u) != 0u && *recomp_memory(picks + 1u, 1u) == CHRISTIE));
}

static void unless_player_is_her(RecompFunction award)
{
    if (christie_player_picked()) kernel_return_caller_cleanup(0u);
    else award();
}

static void award_costumes(void) { unless_player_is_her(sub_000DC640); }
static void award_characters(void) { unless_player_is_her(sub_000DC100); }
static void award_other(void) { unless_player_is_her(sub_000DC2D0); }
static void award_sparring(void) { unless_player_is_her(sub_000DC4C0); }

static void all_costumes_unlocked(void)
{
    if (christie.enabled && *recomp_memory(recomp_runtime.registers.esp + 4u, 1u) == CHRISTIE)
        kernel_return_caller_cleanup(1u);
    else sub_000DBCC0();
}

static void single_plays(void)
{
    const uint32_t side = *recomp_memory(recomp_runtime.registers.esp + 4u, 1u) & 1u;
    if (christie.enabled && *recomp_memory(SIDE_CHARACTER + side * SIDE_SIZE, 1u) == CHRISTIE) {
        christie_count_plays(NO_RECORD, 1u);
        kernel_return_caller_cleanup(0u);
    } else sub_000C48C0();
}

static void match_plays(void)
{
    if (!christie.enabled || *recomp_memory(TAG_MATCH, 1u) != 0u) {
        sub_000C8040();
        return;
    }
    const uint32_t profile = *recomp_memory_u32(GAME_DATA);
    const uint32_t christies = (uint32_t)(*recomp_memory(SIDE_CHARACTER, 1u) == CHRISTIE) +
        (uint32_t)(*recomp_memory(SIDE_CHARACTER + SIDE_SIZE, 1u) == CHRISTIE);
    const uint32_t slot = profile + PLAY_COUNTS_OFFSET + 4u * *recomp_memory(STAT_INDEX + CHRISTIE, 1u);
    const uint32_t before = profile != 0u && christies != 0u ? *recomp_memory_u32(slot) : 0u;
    sub_000C8040();
    if (christies) christie_count_plays(NO_RECORD, christies);
    if (profile != 0u && christies != 0u && before != 0xffffffffu) {
        const uint32_t added = *recomp_memory_u32(slot) - before;
        *recomp_memory_u32(slot) -= added < christies ? added : christies;
    }
}

static void time_attack_select(void)
{
    uint8_t *end = recomp_memory(TIME_ATTACK_POOL + 14u, 2u);
    const bool known = *recomp_memory(TIME_ATTACK_POOL, 1u) == 0u &&
        ((end[0] == 0xffu && end[1] == 0u) || (end[0] == CHRISTIE && end[1] == 0xffu));
    if (known) {
        end[0] = christie.enabled ? CHRISTIE : 0xffu;
        end[1] = christie.enabled ? 0xffu : 0u;
    }
    sub_000CA010();
}

static void shuffle_opponents(void)
{
    if (!christie.enabled) {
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

static void tag_ladder_select(RecompFunction select, bool mode7)
{
    const bool pending = christie.enabled && *recomp_memory(OPPONENT_INDEX, 1u) == 0u &&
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
    uint32_t pool = 13u;
    if (kernel_call_lifted(sub_00021420, NULL, 0u) != 0u) ++pool;
    if (kernel_call_lifted(sub_00021430, NULL, 0u) != 0u) ++pool;
    const uint32_t slot = kernel_call_lifted(sub_003352A4, NULL, 0u) % pool;
    if (slot >= 10u) return;
    *recomp_memory(TEAM_PAIRS + slot, 1u) = CHRISTIE;
    uint8_t first = 0u;
    if (mode7 && random_pairs && christie.costumes > 1u)
        first = (uint8_t)(kernel_call_lifted(sub_003352A4, NULL, 0u) % christie.costumes);
    christie.tag_costume = first;
    for (uint32_t step = 0u; step < christie.costumes; ++step) {
        const uint8_t candidate = (uint8_t)((first + step) % christie.costumes);
        bool clash = false;
        for (uint32_t i = 0u; i < 2u; ++i)
            if (*recomp_memory(human_team + i, 1u) == CHRISTIE &&
                *recomp_memory(human_costumes + i, 1u) == candidate)
                clash = true;
        if (!clash) { christie.tag_costume = candidate; break; }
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

static const struct { uint32_t table; uint8_t motion_class; uint16_t move; } CONDITIONS[] = {
    {0x006a8a48u, 3, 0x136}, {0x006a8a48u, 3, 0x137}, {0x006a8a48u, 3, 0x11c}, {0x006a8a48u, 3, 0x100},
    {0x006a8ae8u, 2, 0x120}, {0x006a8ae8u, 2, 0x121},
    {0x006a8b28u, 9, 0x285},
    {0x006a8ca4u, 0xb, 0x178},
    {0x006ac928u, 2, 0x120}, {0x006ac928u, 2, 0x121}, {0x006ac928u, 2, 0x11f},
};

static void condition_match(void)
{
    const uint32_t esp = recomp_runtime.registers.esp;
    const uint32_t table = *recomp_memory_u32(esp + 4u), who = *recomp_memory_u32(esp + 8u);
    const uint32_t what = *recomp_memory_u32(esp + 12u);
    sub_00108CB0();
    if (!christie.enabled || (recomp_runtime.registers.eax & 0xffu) != 0u || *recomp_memory(who + 1u, 1u) != CHRISTIE)
        return;
    const uint8_t motion_class = *recomp_memory(what + RECORD_CLASS, 1u);
    const uint16_t move = christie_get_u16(what + RECORD_MOVE);
    for (size_t i = 0u; i < sizeof CONDITIONS / sizeof CONDITIONS[0]; ++i)
        if (CONDITIONS[i].table == table && CONDITIONS[i].motion_class == motion_class && CONDITIONS[i].move == move)
            recomp_runtime.registers.eax = 1u;
}

static void facing_turn(void)
{
    const uint32_t esp = recomp_runtime.registers.esp;
    const uint32_t record = SIDE_SETUP + SIDE_SIZE * *recomp_memory_u32(esp + 4u);
    const uint16_t move = christie_get_u16(record + RECORD_MOVE);
    if (christie.enabled && *recomp_memory_u32(esp + 8u) == 1u && *recomp_memory(record + 1u, 1u) == CHRISTIE &&
        *recomp_memory(record + RECORD_CLASS, 1u) == 3u && move == UNTURNED_MOVE) {
        kernel_return_caller_cleanup(0u);
        return;
    }
    sub_0010F230();
}

static void end_move(void)
{
    const uint32_t side = *recomp_memory_u32(recomp_runtime.registers.esp + 4u);
    const uint32_t record = SIDE_SETUP + SIDE_SIZE * side;
    const uint8_t cls = *recomp_memory(record + RECORD_CLASS, 1u);
    const uint16_t move = christie_get_u16(record + RECORD_MOVE);
    sub_0010EFF0();
    if (!christie.enabled) return;
    // Only a 0.8.x import still ends her charge in the throw; newer ones end it standing.
    if (*recomp_memory(record + 1u, 1u) == CHRISTIE && cls == CHARGE_CLASS && move == CHARGE_MOVE &&
        christie_get_u16(record + RECORD_MOVE) == CHARGE_THROW) {
        christie_put_u16(record + RECORD_MOVE, CHARGE_STRIKE);
        return;
    }
    if (!christie.edge_throws || side > 1u) return;
    const uint16_t e1 = christie_buf_u16(christie.edges, 4u);
    const uint16_t fall = christie_buf_u16(christie.edges, 6u);
    const uint16_t land = christie_buf_u16(christie.edges, 8u);
    const uint16_t e2 = christie_buf_u16(christie.edges, EDGE_ROW + 4u);
    if (cls == 4u && *recomp_memory(record + 1u, 1u) == CHRISTIE) {
        if (move == e1 || move == e2) {
            christie_put_u16(record + RECORD_MOVE, fall);
            recomp_runtime.registers.eax = 0u;
        } else if (move == fall) {
            christie_put_u16(record + RECORD_MOVE, land);
            recomp_runtime.registers.eax = 0u;
        }
    } else if (cls == 10u && *recomp_memory(SIDE_CHARACTER + (side ^ 1u) * SIDE_SIZE, 1u) == CHRISTIE) {
        if (move == (uint16_t)(e1 + 1u) || move == (uint16_t)(e2 + 1u)) {
            christie_put_u16(record + RECORD_MOVE, (uint16_t)(fall + 1u));
            recomp_runtime.registers.eax = 0u;
        } else if (move == (uint16_t)(fall + 1u)) {
            christie_put_u16(record + RECORD_MOVE, (uint16_t)(land + 1u));
            recomp_runtime.registers.eax = 0u;
        }
    }
}

/* Restore DOA3's per-frame pelvis_y - floor_y(x, z) write for airborne slam height blends.
   Only a 0.8.x import still plays those slams. */
static void timers_update(void)
{
    sub_000E6090();
    if (!christie.enabled || *recomp_memory(TASKS_SUSPENDED, 1u) != 0u) return;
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

static void move_test(void)
{
    const uint32_t state = *recomp_memory_u32(recomp_runtime.registers.esp + 4u);
    const uint32_t cursor = *recomp_memory_u32(state);
    const uint16_t operand = (uint16_t)(*recomp_memory(cursor, 1u) << 8 | *recomp_memory(cursor - 1u, 1u));
    if (!(operand & PREVIOUS_MOVE)) {
        sub_0001A5B0();
        return;
    }
    const uint16_t previous = christie_get_u16(PREVIOUS_MOVES + 2u * *recomp_memory(COMMAND_SIDE, 1u));
    *recomp_memory_u32(state) = cursor - 2u;
    if (previous != (operand & ~PREVIOUS_MOVE)) *recomp_memory(state + 4u, 1u) = 1u;
    kernel_return_caller_cleanup(0u);
}

static void hold_link_apply(void)
{
    const uint8_t side = *recomp_memory(recomp_runtime.registers.esp + 4u, 1u);
    if (!christie.enabled || christie.link_bytes == 0u || side > 1u ||
        *recomp_memory(SIDE_CHARACTER + side * SIDE_SIZE, 1u) != CHRISTIE) {
        sub_001091B0();
        return;
    }
    uint8_t *table = recomp_memory(LINK_TABLE, christie.link_bytes), saved[sizeof christie.links];
    memcpy(saved, table, christie.link_bytes);
    memcpy(table, christie.links, christie.link_bytes);
    sub_001091B0();
    memcpy(table, saved, christie.link_bytes);
    memcpy(recomp_memory(LINK_COPY, christie.link_bytes), christie.links, christie.link_bytes);
    for (uint32_t kept = 0u; kept < 2u; ++kept) {
        uint32_t *row = recomp_memory_u32(LINK_KEPT + 4u * kept);
        if (*row >= LINK_TABLE && *row < LINK_TABLE + christie.link_bytes) *row += LINK_COPY - LINK_TABLE;
    }
}

static void with_edge_rows(RecompFunction fn)
{
    uint8_t *table = recomp_memory(LEDGE_TABLE, sizeof christie.edges), saved[sizeof christie.edges];
    memcpy(saved, table, sizeof christie.edges);
    memcpy(table, christie.edges, sizeof christie.edges);
    fn();
    memcpy(table, saved, sizeof christie.edges);
}

static void ledge_try(void)
{
    const uint32_t side = *recomp_memory(recomp_runtime.registers.esp + 4u, 1u);
    if (christie.enabled && christie.edge_throws && side < 2u &&
        *recomp_memory(SIDE_CHARACTER + side * SIDE_SIZE, 1u) == CHRISTIE)
        with_edge_rows(sub_0010BEC0);
    else sub_0010BEC0();
}

static void ledge_phase(void)
{
    const uint32_t side = *recomp_memory(recomp_runtime.registers.esp + 4u, 1u);
    if (christie.enabled && christie.edge_throws && side < 2u) {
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
    if (christie.enabled && christie.edge_throws) {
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

static bool her_white_storm_fall(void)
{
    if (!christie.enabled || !christie.edge_throws) return false;
    const uint8_t area = *recomp_memory(STAGE_AREA, 1u);
    if (*recomp_memory(STAGE_IDS + area, 1u) != WHITE_STORM_LOWER) return false;
    const uint16_t e1 = christie_buf_u16(christie.edges, 4u);
    const uint16_t fall = christie_buf_u16(christie.edges, 6u);
    const uint16_t land = christie_buf_u16(christie.edges, 8u);
    const uint16_t fup = christie_buf_u16(christie.edges, 10u);
    const uint16_t e2 = christie_buf_u16(christie.edges, EDGE_ROW + 4u);
    for (uint32_t side = 0u; side < 2u; ++side) {
        const uint32_t rec = SIDE_SETUP + side * SIDE_SIZE;
        if (*recomp_memory(rec + 1u, 1u) != CHRISTIE || *recomp_memory(rec + RECORD_VICTIM, 1u) != 0u) continue;
        const uint8_t cls = *recomp_memory(rec + RECORD_CLASS, 1u);
        if (cls != 4u && cls != 10u) continue;
        const uint16_t move = christie_get_u16(rec + RECORD_MOVE);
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

static void pose_sample(void)
{
    const uint32_t esp = recomp_runtime.registers.esp;
    const uint32_t side = *recomp_memory_u32(esp + 4u);
    const uint32_t pose = *recomp_memory_u32(esp + 8u);
    const int32_t frame = (int32_t)*recomp_memory_u32(esp + 12u);
    sub_000E3DF0();
    if (!christie.enabled || side > 1u || pose == 0u) return;
    const uint32_t record = SIDE_SETUP + side * SIDE_SIZE;
    const uint8_t cls = *recomp_memory(record + RECORD_CLASS, 1u);
    const uint16_t move = christie_get_u16(record + RECORD_MOVE);
    /* 6F+K (cls 2, mot 0xed) smoothsteps an extra 180 deg across frames 24..44. */
    if (*recomp_memory(record + 1u, 1u) == CHRISTIE && cls == CLASS_6FK &&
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
    if (!christie.edge_throws || frame <= (int32_t)FUP_DROP_START) return;
    const uint16_t fup = christie_buf_u16(christie.edges, 10u);
    if (fup == 0xffffu) return;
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
    for (uint32_t i = 0u; i < 5u; ++i) {
        const uint32_t off = i == 0u ? 0x04u : (0x38u + (i - 1u) * 0x24u);
        float y;
        memcpy(&y, recomp_memory(pose + off, 4u), 4u);
        y += dy;
        memcpy(recomp_memory(pose + off, 4u), &y, 4u);
    }
}

RecompFunction christie_lookup_combat(uint32_t guest_address)
{
    switch (guest_address) {
    case 0x0028a110u: return dummy_step;
    case 0x0028a8d0u: return dummy_reply;
    case 0x00097c90u: return dummy_draw;
    case 0x00292050u: return dummy_menu;
    case 0x000f35d0u: return launch_speed;
    case 0x000f4be0u: return launch_start;
    case 0x000f5ad0u: return launch_step;
    case 0x000638e0u: return joint_relocate_extra;
    case RUMBLE_ROW: return rumble_row;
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
    case MOTION_LOAD: return motion_load;
    case PATCH_READY: return patch_ready;
    case TAG_PLAYS: return tag_plays;
    case AI_STEP: return ai_step;
    case AI_ENTRY: return ai_entry;
    case CONDITION_MATCH: return condition_match;
    case FACING_TURN: return facing_turn;
    case MOVE_TEST: return move_test;
    case END_MOVE: return end_move;
    case TIMERS_UPDATE: return timers_update;
    case HOLD_LINK_APPLY: return hold_link_apply;
    case TAG_WALL_OFFSET: return tag_wall_offset;
    case LEDGE_TRY: return ledge_try;
    case LEDGE_PHASE: return ledge_phase;
    case LEDGE_FALL: return ledge_fall;
    case STAGE_DROP_HAS_CAM: return stage_drop_has_cam;
    case STAGE_DROP_CAM: return stage_drop_cam;
    case POSE_SAMPLE: return pose_sample;
    case BANK_FILE: return bank_file;
    case BANK_PRELOAD: return bank_preload;
    case AI_REPLY: return ai_reply;
    case AI_COMEBACK: return ai_comeback;
    case AI_NEUTRAL: return ai_neutral;
    default: return NULL;
    }
}
