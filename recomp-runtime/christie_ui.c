/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "christie_internal.h"
#include "christie_unlocks.h"
#include "vs_cpu.h"

extern void sub_000A0B70(void);
extern void sub_000BA910(void);
extern void sub_000BAAC0(void);
extern void sub_000BABF0(void);
extern void sub_000BD120(void);
extern void sub_000BD240(void);
extern void sub_000C6750(void);
extern void sub_000EE420(void);
extern void sub_000FBD60(void);
extern void sub_000FBFF0(void);
extern void sub_000FC800(void);
extern void sub_000FED70(void);
extern void sub_00110B70(void);
extern void sub_0011B3F0(void);
extern void sub_0011B450(void);
extern void sub_0011B4B0(void);
extern void sub_0011B510(void);
extern void sub_0011E410(void);
extern void sub_0011E640(void);
extern void sub_0011EFF0(void);
extern void sub_00123760(void);
extern void sub_00127580(void);
extern void sub_00129F00(void);
extern void sub_0012A100(void);
extern void sub_0012EC80(void);
extern void sub_0012F970(void);
extern void sub_001304F0(void);
extern void sub_00134550(void);
extern void sub_00137530(void);
extern void sub_00137750(void);
extern void sub_001207F0(void);
extern void sub_00121080(void);
extern void sub_0028B3A0(void);
extern void sub_0028B4C0(void);
extern void sub_0028B590(void);
extern void sub_0028B760(void);
extern void sub_0028B8F0(void);
extern void sub_0028CF30(void);
extern void sub_0028D3C0(void);
extern void sub_0028D580(void);
extern void sub_0028D960(void);
extern void sub_002FDC30(void);
extern void sub_003352A4(void);

/* Sparring itself, where the other side is the dummy.
   One-pad Versus builds Character Select as Sparring's too (vs_cpu.c). */
static bool sparring(void) { return christie.grid_mode == SPARRING && !recomp_vs_cpu_active(); }

/* Not Story, which has nothing for her, nor mode 0x15's own list. */
static bool lists_her(uint32_t mode)
{
    switch (mode) {
    case TIME_ATTACK: case SURVIVAL: case TAG_BATTLE: case TEAM: case VERSUS: case SPARRING: case WATCH: case ONLINE:
        return true;
    default: return false;
    }
}

static RecompSelectRandomHintHook random_hint_hook;

void recomp_christie_set_random_hint_hook(RecompSelectRandomHintHook hook)
{
    random_hint_hook = hook;
}

static RecompSelectGridHook grid_hook;

void recomp_christie_set_grid_hook(RecompSelectGridHook hook)
{
    grid_hook = hook;
}

static void build_grid(void)
{
    const uint32_t mode = *recomp_memory_u32(recomp_runtime.registers.esp + 4u);
    if (grid_hook != NULL) {
        const RecompRegisters saved = recomp_runtime.registers;
        grid_hook(mode);
        recomp_runtime.registers = saved;
    }
    christie.grid_mode = mode;
    christie.extra_slot = false;
    christie.has_random_row = false;
    christie.random_row = RANDOM;
    christie.confirm_active = false;
    memset(christie.random_saved, 0, sizeof christie.random_saved);
    sub_0011E640();
    *recomp_memory(CHARACTER_ICON + CHRISTIE, 1u) = christie.enabled ? CHRISTIE_ICON : NO_ICON;
    christie_write_lists();
    uint32_t *count = recomp_memory_u32(CURSOR_COUNT);
    if (mode == FRONTEND_BOOSTER || *count == 0u) return;
    for (uint32_t i = 0u; i < *count && i < GRID_ROWS; ++i) {
        const uint8_t row = *recomp_memory(CURSOR_GRID_ROW + i, 1u);
        if (*recomp_memory(GRID + row * 20u, 1u) == RANDOM) {
            christie.has_random_row = true;
            christie.random_row = row;
            break;
        }
    }
    if (!christie.enabled || !lists_her(mode) || *count > GRID_ROWS) return;
    uint8_t *last = recomp_memory(CURSOR_GRID_ROW + *count - 1u, 1u);
    if (*recomp_memory(GRID + *last * 20u, 1u) == RANDOM) {
        /* Random is triggered by LT/L2/E (choose_character), so Christie replaces
           its slot directly and keeps the grid at 2x8 without a 3rd row or legend drop. */
        *last = CHRISTIE_ROW;
        *recomp_memory(CHARACTER_CURSOR + CHRISTIE, 1u) = (uint8_t)(*count - 1u);
        return;
    }
    if (*count >= GRID_ROWS) return;
    last[1] = CHRISTIE_ROW;
    *recomp_memory(CHARACTER_CURSOR + CHRISTIE, 1u) = (uint8_t)*count;
    ++*count;
    christie.extra_slot = true;
}

typedef struct RandomRestoreTarget {
    bool fixed;
    uint8_t character;
    uint8_t costume;
} RandomRestoreTarget;

static bool is_select_record(uint32_t record)
{
    const uint32_t offset = record - SELECT_RECORD_BASE;
    return offset % SELECT_RECORD_STRIDE == 0u && offset / SELECT_RECORD_STRIDE < SELECT_RECORD_COUNT;
}

/* True when the stock RANDOM cell exists in the grid data but no cursor maps to
   it, because Christie took the last cursor slot. */
static bool random_slot_replaced(void)
{
    if (!christie.enabled || !christie.has_random_row) return false;
    const uint32_t count = *recomp_memory_u32(CURSOR_COUNT);
    if (count == 0u) return false;
    for (uint32_t i = 0u; i < count && i < GRID_ROWS; ++i) {
        const uint8_t row = *recomp_memory(CURSOR_GRID_ROW + i, 1u);
        if (*recomp_memory(GRID + row * 20u, 1u) == RANDOM) return false;
    }
    return true;
}

static bool character_on_grid(uint8_t character)
{
    if (character > MAX_GRID_CHARACTER) return false;
    const uint32_t count = *recomp_memory_u32(CURSOR_COUNT);
    if (count == 0u) return false;
    const uint8_t cursor = *recomp_memory(CHARACTER_CURSOR + character, 1u);
    if (cursor >= count || cursor >= GRID_ROWS) return false;
    const uint8_t row = *recomp_memory(CURSOR_GRID_ROW + cursor, 1u);
    return *recomp_memory(GRID + row * 20u, 1u) == character;
}

/* Retail select_restore_previous_picks (0x1207f0) and its online counterpart
   (0x121080) restore a Random pick as 0xff: character_to_cursor_index maps 0xff
   to the last cursor, then select_player_reset reads that slot's grid character.
   With Christie at that slot, the pick becomes Christie and the resolved
   costume id is searched in her list. Substitute the resolved character (or
   the pre-shortcut record as a fallback) before the guest restore runs. */
static uint8_t restore_random_character(uint32_t team, uint32_t index, bool online, uint8_t *costume)
{
    const uint8_t resolved = *recomp_memory(PLAYER_PICKS + index, 1u);
    if (character_on_grid(resolved)) {
        *costume = *recomp_memory(PICK_COSTUMES + index, 1u);
        return resolved;
    }
    if (!online) {
        for (uint32_t pad = 0u; pad < SELECT_RECORD_COUNT; ++pad) {
            const uint32_t record = SELECT_RECORD_BASE + pad * SELECT_RECORD_STRIDE;
            if ((*recomp_memory(record + RECORD_SIDE, 1u) & 1u) != team) continue;
            const uint8_t character = *recomp_memory(record + RECORD_CHAR, 1u);
            if (!character_on_grid(character)) continue;
            *costume = *recomp_memory(record + RECORD_COSTUME, 1u);
            return character;
        }
    }
    return RANDOM;
}

static void prepare_random_restores(bool online, RandomRestoreTarget targets[2])
{
    memset(targets, 0, 2u * sizeof targets[0]);
    if (!random_slot_replaced()) return;
    for (uint32_t team = 0u; team < 2u; ++team) {
        const uint32_t index = team * 7u;
        if (*recomp_memory(SELECT_RANDOM_FLAGS + index, 1u) == 0u) continue;
        uint8_t costume = 0u;
        const uint8_t character = restore_random_character(team, index, online, &costume);
        if (character > MAX_GRID_CHARACTER) continue;
        targets[team].fixed = true;
        targets[team].character = character;
        targets[team].costume = costume;
        *recomp_memory(PLAYER_PICKS + index, 1u) = character;
        *recomp_memory(PICK_COSTUMES + index, 1u) = costume;
        *recomp_memory(SELECT_RANDOM_FLAGS + index, 1u) = 0u;
    }
}

static void finish_random_restores(const RandomRestoreTarget targets[2])
{
    for (uint32_t team = 0u; team < 2u; ++team) {
        if (!targets[team].fixed) continue;
        for (uint32_t pad = 0u; pad < SELECT_RECORD_COUNT; ++pad) {
            const uint32_t record = SELECT_RECORD_BASE + pad * SELECT_RECORD_STRIDE;
            if ((*recomp_memory(record + RECORD_SIDE, 1u) & 1u) != team) continue;
            const uint32_t state = *recomp_memory_u32(record + RECORD_STATE);
            if (state != 4u && state != 5u) continue;
            if (*recomp_memory(record + RECORD_CHAR, 1u) != targets[team].character) continue;
            const uint8_t cursor = *recomp_memory(record + RECORD_CURSOR, 1u);
            if (cursor >= GRID_ROWS) continue;
            const uint8_t row = *recomp_memory(CURSOR_GRID_ROW + cursor, 1u);
            if (*recomp_memory(GRID + row * 20u, 1u) != targets[team].character) continue;
            *recomp_memory(record + RECORD_COSTUME, 1u) = targets[team].costume;
        }
    }
}

static void restore_previous_picks(void)
{
    RandomRestoreTarget targets[2];
    prepare_random_restores(false, targets);
    sub_001207F0();
    finish_random_restores(targets);
}

static void restore_previous_picks_online(void)
{
    RandomRestoreTarget targets[2];
    prepare_random_restores(true, targets);
    sub_00121080();
    finish_random_restores(targets);
}

bool recomp_christie_cancel_confirmation(uint32_t record, RecompFunction original)
{
    if (!is_select_record(record) || !random_slot_replaced()) {
        original();
        return false;
    }
    const uint32_t pad = (record - SELECT_RECORD_BASE) / SELECT_RECORD_STRIDE;
    const uint8_t beforePicks = *recomp_memory(record + SELECT_RECORD_PICKS, 1u);
    uint8_t savedGroups[16];
    memcpy(savedGroups, recomp_memory(record, 16u), 16u);
    const uint8_t savedCharacter = *recomp_memory(record + RECORD_CHAR, 1u);
    const uint8_t savedCostume = *recomp_memory(record + RECORD_COSTUME, 1u);
    const uint8_t savedCursor = *recomp_memory(record + RECORD_CURSOR, 1u);
    original();
    if (beforePicks == 0u) return false;
    const uint8_t afterPicks = *recomp_memory(record + SELECT_RECORD_PICKS, 1u);
    if (afterPicks + 1u != beforePicks) return false;
    if (*recomp_memory(record + RECORD_CHAR, 1u) != RANDOM) {
        if (afterPicks < PICK_SIDE) christie.random_saved[pad][afterPicks].valid = false;
        return false;
    }
    if (afterPicks < PICK_SIDE && christie.random_saved[pad][afterPicks].valid) {
        const RandomSavedRecord *saved = &christie.random_saved[pad][afterPicks];
        memcpy(recomp_memory(record, 16u), saved->groups, 16u);
        *recomp_memory(record + RECORD_CHAR, 1u) = saved->character;
        *recomp_memory(record + RECORD_COSTUME, 1u) = saved->costume;
        *recomp_memory(record + RECORD_CURSOR, 1u) = saved->cursor;
        christie.random_saved[pad][afterPicks].valid = false;
    } else {
        memcpy(recomp_memory(record, 16u), savedGroups, 16u);
        *recomp_memory(record + RECORD_CHAR, 1u) = savedCharacter;
        *recomp_memory(record + RECORD_COSTUME, 1u) = savedCostume;
        *recomp_memory(record + RECORD_CURSOR, 1u) = savedCursor;
    }
    *recomp_memory(record + RECORD_RANDOM_HIDDEN, 1u) = 0u;
    uint32_t recordArgument = record;
    const RecompRegisters savedRegisters = recomp_runtime.registers;
    const uint32_t slot = kernel_call_lifted(sub_0011EFF0, &recordArgument, 1u) & 0xffu;
    recomp_runtime.registers = savedRegisters;
    if (slot < SELECT_PANEL_COUNT) {
        *recomp_memory(SELECT_PANEL_STATE_BASE + slot * SELECT_PANEL_STATE_STRIDE + SELECT_PANEL_RANDOM, 1u) = 0u;
        *recomp_memory(SELECT_PANEL_STATE_BASE + slot * SELECT_PANEL_STATE_STRIDE + SELECT_PANEL_PREVIEW_ACTIVE, 1u) = 1u;
        *recomp_memory(SELECT_PREVIEW_VISIBLE_BASE + slot * SELECT_PREVIEW_STRIDE, 1u) = 1u;
    }
    return true;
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

/* Left is -1 and Right 1, Right winning, as the handler reads them. */
static int horizontal_move(uint32_t record)
{
    const uint8_t pad = *recomp_memory(PAD_INDEX + *recomp_memory(record + RECORD_SIDE, 1u), 1u);
    const uint32_t period = (*recomp_memory(REPEAT_RATE, 1u) + 3u) * 10u / 60u;
    const uint32_t arguments[3] = {PAD_SLOTS + pad * 8u, period, period};
    if (kernel_call_lifted(sub_0011B510, arguments, 3u) != 0u) return 1;
    return kernel_call_lifted(sub_0011B4B0, arguments, 3u) != 0u ? -1 : 0;
}

static uint32_t read_choose_pressed(uint32_t record, uint32_t *out_pad_slot)
{
    const uint32_t side = *recomp_memory(record + RECORD_SIDE, 1u);
    const bool online = kernel_call_lifted(sub_00134550, NULL, 0u) != 0u;
    const uint32_t pad_slot = online
        ? (kernel_call_lifted(sub_001304F0, &side, 1u) & 0xffu)
        : *recomp_memory(PAD_INDEX + side, 1u);
    const uint32_t pad = online ? pad_slot : *recomp_memory(PAD_SLOTS + pad_slot * 8u, 1u);
    if (out_pad_slot != NULL) *out_pad_slot = pad_slot;
    return *recomp_memory_u32(PAD_PRESSED_BASE + pad * PAD_PRESSED_STRIDE);
}

static bool try_random_shortcut(uint32_t state, uint32_t record)
{
    const uint32_t mode = *recomp_memory_u32(FRONTEND_SELECTED_MODE);
    const bool on_grid = *recomp_memory_u32(record + RECORD_STATE) == 0u &&
        *(int32_t *)(void *)recomp_memory(record + RECORD_COOLDOWN, 4u) <= 0;
    const bool allowed = mode != FRONTEND_BOOSTER && christie.has_random_row && on_grid;
    /* Only publish true while active so a second player in cooldown or costume
       select does not clear the pill; stage_variant_hud_on_frame auto-clears it. */
    if (allowed && random_hint_hook != NULL) random_hint_hook(true);
    if (!allowed) return false;
    const RecompRegisters saved_regs = recomp_runtime.registers;
    uint32_t pad_slot = 0u;
    const uint32_t pressed = read_choose_pressed(record, &pad_slot);
    if ((pressed & RANDOM_SHORTCUT_BUTTON) == 0u) {
        recomp_runtime.registers = saved_regs;
        return false;
    }
    uint8_t *cursor_ptr = recomp_memory(record + RECORD_CURSOR, 1u);
    const uint8_t saved_cursor = *cursor_ptr;
    const uint32_t count = *recomp_memory_u32(CURSOR_COUNT);
    if (saved_cursor >= GRID_ROWS || saved_cursor >= count) {
        recomp_runtime.registers = saved_regs;
        return false;
    }
    uint8_t *row_ptr = recomp_memory(CURSOR_GRID_ROW + saved_cursor, 1u);
    const uint8_t saved_row = *row_ptr;
    const uint8_t before_picks = *recomp_memory(record + SELECT_RECORD_PICKS, 1u);
    uint8_t saved_groups[16];
    memcpy(saved_groups, recomp_memory(record, 16u), 16u);
    /* Not saved_groups[saved_cursor]: her extra slot is cursor 16, at record+0x10. */
    const uint8_t saved_group = *recomp_memory(record + saved_cursor, 1u);
    const uint8_t saved_char = *recomp_memory(record + RECORD_CHAR, 1u);
    const uint8_t saved_costume = *recomp_memory(record + RECORD_COSTUME, 1u);

    const uint32_t pick_slot = kernel_call_lifted(sub_0011EFF0, &record, 1u) & 0xffu;
    *recomp_memory_u32(record + RECORD_COOLDOWN) = 1u;
    *row_ptr = christie.random_row;
    christie.confirm_active = true;
    christie.confirm_saved_cursor = saved_cursor;
    christie.confirm_saved_row = saved_row;
    const uint32_t confirm_args[3] = {state, pad_slot, 0u};
    /* Route through manual lookup (recomp_dispatch_indirect_site) so hooks such as
       select_memory.cpp's confirm_character wrapper stay in the path. */
    kernel_call_guest(SELECT_CONFIRM_FN, confirm_args, 3u);
    const uint32_t ok = recomp_runtime.registers.eax;
    christie.confirm_active = false;
    *row_ptr = saved_row;
    *recomp_memory(record + saved_cursor, 1u) = saved_group;
    *cursor_ptr = saved_cursor;
    *recomp_memory(record + RECORD_CHAR, 1u) = saved_char;
    *recomp_memory(record + RECORD_COSTUME, 1u) = saved_costume;
    if (ok != 0u && is_select_record(record) && before_picks < PICK_SIDE &&
        *recomp_memory(record + SELECT_RECORD_PICKS, 1u) == before_picks + 1u) {
        const uint32_t pad = (record - SELECT_RECORD_BASE) / SELECT_RECORD_STRIDE;
        RandomSavedRecord *slot_saved = &christie.random_saved[pad][before_picks];
        slot_saved->valid = true;
        memcpy(slot_saved->groups, saved_groups, 16u);
        slot_saved->character = saved_char;
        slot_saved->costume = saved_costume;
        slot_saved->cursor = saved_cursor;
    }
    if (ok != 0u && pick_slot < SELECT_PANEL_COUNT) {
        /* Match retail select_state_choose_character (0x123ab5..0x123ada), which
           hides the hovered preview before select_confirm_character runs. Without
           this, modes where confirm returns early or skips 0x12e6a0 leave the
           3D preview visible alongside the "RANDOM" label. */
        *recomp_memory(SELECT_PREVIEW_VISIBLE_BASE + pick_slot * SELECT_PREVIEW_STRIDE, 1u) = 0u;
        *recomp_memory(SELECT_PANEL_STATE_BASE + pick_slot * SELECT_PANEL_STATE_STRIDE + SELECT_PANEL_PREVIEW_ACTIVE, 1u) = 0u;
        *recomp_memory(SELECT_PANEL_STATE_BASE + pick_slot * SELECT_PANEL_STATE_STRIDE + SELECT_PANEL_RANDOM, 1u) = 1u;
        *recomp_memory(record + RECORD_RANDOM_HIDDEN, 1u) = 1u;
    }

    const uint32_t sfx = ok != 0u ? SELECT_CONFIRM_SFX : SELECT_FAIL_SFX;
    kernel_call_lifted(sub_000FED70, &sfx, 1u);
    recomp_runtime.registers = saved_regs;
    return true;
}

static void choose_character(void)
{
    const uint32_t state = *recomp_memory_u32(recomp_runtime.registers.esp + 4u);
    const uint32_t record = *recomp_memory_u32(recomp_runtime.registers.esp + 8u);
    if (try_random_shortcut(state, record)) {
        kernel_return_caller_cleanup(1u);
        return;
    }
    uint32_t *count = recomp_memory_u32(CURSOR_COUNT);
    if (!christie.enabled || *count < 3u) {
        sub_00123760();
        return;
    }
    if (!christie.extra_slot) {
        /* 2x8 layout: exclude Christie from Sparring dummy picks without shrinking *count
           (15 / 2 = 7 would break sub_00123760's row math). */
        const uint8_t side = *recomp_memory(record + RECORD_SIDE, 1u);
        const bool played = christie.assets.dummy_actions || !sparring() ||
            (*recomp_memory(SIDE_IN_USE + side, 1u) != 0u &&
             ((kernel_call_lifted(sub_0011EFF0, &record, 1u) ^ side) & 1u) == 0u);
        const uint8_t mine = *recomp_memory(CHARACTER_CURSOR + CHRISTIE, 1u);
        const bool on_grid = *recomp_memory_u32(record + RECORD_STATE) == 0u &&
            *(int32_t *)(void *)recomp_memory(record + RECORD_COOLDOWN, 4u) <= 0;
        uint8_t *cursor = recomp_memory(record + RECORD_CURSOR, 1u);
        if (played || !on_grid || mine >= *count ||
            *recomp_memory(GRID + *recomp_memory(CURSOR_GRID_ROW + mine, 1u) * 20u, 1u) != CHRISTIE) {
            sub_00123760();
            return;
        }
        const uint8_t columns = (uint8_t)(*count / 2u);
        const uint8_t rows = (uint8_t)(*count / columns);
        const int dx = horizontal_move(record), dy = vertical_move(record);
        if (*cursor == mine) {
            if (dx != 0 || dy != 0) {
                sub_00123760();
                if (*cursor != mine) return;
            }
            *cursor = columns;
            christie.press_down = true;
            sub_00123760();
            christie.press_down = false;
            return;
        }
        if (dx != 0 || dy != 0) {
            const int cur_row = (int)(*cursor / columns), cur_col = (int)(*cursor % columns);
            const int next_row = (cur_row + dy + rows) % rows;
            const int next_col = (cur_col + dx + columns) % columns;
            if ((uint8_t)(next_row * columns + next_col) == mine) {
                if (dx != 0) *cursor = (uint8_t)(cur_row * columns + (mine % columns));
                else *cursor = mine;
            }
        }
        sub_00123760();
        return;
    }
    const uint8_t mine = (uint8_t)(*count - 1u), columns = mine / 2u;
    uint8_t *cursor = recomp_memory(record + RECORD_CURSOR, 1u);
    const uint8_t side = *recomp_memory(record + RECORD_SIDE, 1u);
    const bool played = christie.assets.dummy_actions || !sparring() ||
        (*recomp_memory(SIDE_IN_USE + side, 1u) != 0u &&
         ((kernel_call_lifted(sub_0011EFF0, &record, 1u) ^ side) & 1u) == 0u);
    const int move = played ? vertical_move(record) : 0;
    if (*cursor == mine) {
        if (played && move != 1) {
            sub_00123760();
            return;
        }
        *cursor = columns;
        christie.press_down = !played;
        --*count;
        sub_00123760();
        ++*count;
        christie.press_down = false;
        if (*cursor == columns) *cursor = mine;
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
    if (!christie.enabled || *recomp_memory_u32(recomp_runtime.registers.esp + 12u) != CHRISTIE_ICON) {
        sub_0012F970();
        return;
    }
    uint8_t *first = recomp_memory(ICON_CHARACTER, 1u);
    const uint8_t saved = *first;
    *first = CHRISTIE;
    sub_0012F970();
    *first = saved;
}

static void tag_icon(void)
{
    const uint32_t esp = recomp_runtime.registers.esp, caller = *recomp_memory_u32(esp);
    if (christie.enabled && (caller == 0x129f91u || caller == 0x12a3cfu) &&
        *recomp_memory(esp + 4u, 1u) == CHRISTIE_ICON) {
        const uint8_t left = *recomp_memory(SIDE_CHARACTER - 1u, 1u);
        const uint8_t right = *recomp_memory(SIDE_CHARACTER + SIDE_SIZE - 1u, 1u);
        const uint32_t side = left == right ? 2u : left == 1u ? 0u : 1u;
        const uint32_t team = PICKS + side * PICK_SIDE;
        const uint8_t partner = *recomp_memory(team + 1u, 1u);
        if (partner == CHRISTIE || *recomp_memory(team, 1u) != CHRISTIE) {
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

/* 0x127580 (character in al; argument 0 for a wide picture) looks its icon up in a table
   of 15 on the stack, and her cursor is past its end. */
static void team_icon(void)
{
    if (!christie.enabled || (uint8_t)recomp_runtime.registers.eax != CHRISTIE) {
        sub_00127580();
        return;
    }
    kernel_return_caller_cleanup(recomp_runner_sprite_id(kernel_arg(1u) == 0u
        ? RECOMP_RUNNER_SPRITE_CHRISTIE_TEAM_ICON_ALT : RECOMP_RUNNER_SPRITE_CHRISTIE_TEAM_ICON));
}

static void with_tag_name(RecompFunction draw)
{
    const uint32_t saved = *recomp_memory_u32(TAG_NAMES);
    draw();
    *recomp_memory_u32(TAG_NAMES) = saved;
}

static void tag_line(void) { with_tag_name(sub_00129F00); }
static void tag_detail(void) { with_tag_name(sub_0012A100); }

static void repeat_down(void)
{
    if (christie.press_down) kernel_return_caller_cleanup(1u);
    else sub_0011B450();
}

static void call_with_random_pool(RecompFunction fn)
{
    uint32_t *count = recomp_memory_u32(CURSOR_COUNT);
    bool restored_confirm = false;
    uint8_t confirm_random_row = 0u;
    if (christie.confirm_active && christie.confirm_saved_cursor < *count) {
        uint8_t *slot = recomp_memory(CURSOR_GRID_ROW + christie.confirm_saved_cursor, 1u);
        confirm_random_row = *slot;
        *slot = christie.confirm_saved_row;
        restored_confirm = true;
    }
    const bool exclude = christie.enabled && !christie.assets.dummy_actions && sparring() && *count >= 2u;
    const uint8_t christie_at = *recomp_memory(CHARACTER_CURSOR + CHRISTIE, 1u);
    bool excluded = false;
    uint8_t saved_last = 0u;
    if (exclude && christie_at < *count &&
        *recomp_memory(GRID + *recomp_memory(CURSOR_GRID_ROW + christie_at, 1u) * 20u, 1u) == CHRISTIE) {
        uint8_t *last = recomp_memory(CURSOR_GRID_ROW + *count - 1u, 1u);
        saved_last = *last;
        *recomp_memory(CURSOR_GRID_ROW + christie_at, 1u) = saved_last;
        *last = CHRISTIE_ROW;
        --*count;
        excluded = true;
    }
    fn();
    if (excluded) {
        ++*count;
        *recomp_memory(CURSOR_GRID_ROW + *count - 1u, 1u) = saved_last;
        *recomp_memory(CURSOR_GRID_ROW + christie_at, 1u) = CHRISTIE_ROW;
    }
    if (restored_confirm) {
        *recomp_memory(CURSOR_GRID_ROW + christie.confirm_saved_cursor, 1u) = confirm_random_row;
    }
}

static void resolve_random(void) { call_with_random_pool(sub_00137530); }
static void resolve_random_online(void) { call_with_random_pool(sub_00137750); }

static void unlocked_rows(void)
{
    if (christie.enabled && *recomp_memory(recomp_runtime.registers.esp + 4u, 1u) == CHRISTIE)
        kernel_return_caller_cleanup(christie_unlocks_stock_open(christie.costumes));
    else sub_0011E410();
}

static void panel_face_row(RecompFunction fallback, uint32_t base_row)
{
    const uint16_t character = christie_get_u16(recomp_runtime.registers.esp + 4u);
    if (!christie.enabled || christie.assets.panel_rects == 0u || character != CHRISTIE) {
        fallback();
        return;
    }
    const uint32_t row = base_row + (*recomp_memory(VIDEO_MODE_FLAGS, 1u) & 1u);
    kernel_return_caller_cleanup(PANEL_GROUP << 16 | row);
}

static void panel_face(void) { panel_face_row(sub_000BD240, PANEL_ROWS); }
static void panel_tag_face(void) { panel_face_row(sub_000BD120, PANEL_ROWS + 2u); }

/* Let match_intro_move_select treat Christie as female (e.g. Bass's 0xa7 -> 0xdb
   intro line) without altering 0x6ac5d0 for get-up / combat move swaps. */
static void intro_move(void)
{
    uint8_t *const female = recomp_memory(FEMALE_TABLE + CHRISTIE, 1u);
    const uint8_t saved = *female;
    if (christie.enabled) *female = 1u;
    sub_00110B70();
    *female = saved;
}

/* With the third row, Character Select's Select/Back legend sits lower. */
static void message_draw(void)
{
    const uint32_t scene = *recomp_memory_u32(SCENE_TABLE) + SCENE_ROW * *recomp_memory(SCENE_CURRENT, 1u);
    if (!christie.enabled || !christie.extra_slot || *recomp_memory_u32(MESSAGE_KIND) != LEGEND_ONLY ||
        *recomp_memory_u32(scene + 4u) != SELECT_UPDATE) {
        sub_000A0B70();
        return;
    }
    uint32_t *height = recomp_memory_u32(BACK_BUFFER_HEIGHT);
    *height += LEGEND_DROP;
    sub_000A0B70();
    *height -= LEGEND_DROP;
}

/* Queue her DOA3 Continue voice and show the matching row from subtitles.bin. */
static void continue_line(void)
{
    const uint32_t loser = (uint32_t)(*recomp_memory(MATCH_WINNER, 1u) ^ 1u);
    if (!christie.enabled || loser > 1u || *recomp_memory(SIDE_CHARACTER + loser * SIDE_SIZE, 1u) != CHRISTIE) {
        sub_000C6750();
        return;
    }
    const ChristieAssets *const a = &christie.assets;
    const RecompRegisters saved_regs = recomp_runtime.registers;
    const unsigned pick = a->continue_sub[1] && CONTINUE_VOICE + 1u - FIRST_VOICE < christie.voice_count &&
        kernel_call_lifted(sub_003352A4, NULL, 0u) % 2u != 0u ? 1u : 0u;
    if (a->voice_partition != 0u && CONTINUE_VOICE - FIRST_VOICE < christie.voice_count) {
        const uint32_t args[3] = {loser, CONTINUE_VOICE + pick, 0u};
        kernel_call_lifted(sub_000FC800, args, 3u);
    }
    *recomp_memory_u32(CONTINUE_DURATION) = CONTINUE_FRAMES;
    if (a->continue_sub[pick] != 0u) {
        uint32_t saved_subs[CONTINUE_LANGS];
        for (uint32_t i = 0u; i < CONTINUE_LANGS; ++i) {
            saved_subs[i] = *recomp_memory_u32(CONTINUE_SUB_TABLE + 4u * i);
            *recomp_memory_u32(CONTINUE_SUB_TABLE + 4u * i) = *recomp_memory_u32(a->continue_sub[pick] + 4u * i);
        }
        const uint32_t args[2] = {0u, CONTINUE_FRAMES};
        kernel_call_lifted(sub_000BAAC0, args, 2u);
        for (uint32_t i = 0u; i < CONTINUE_LANGS; ++i)
            *recomp_memory_u32(CONTINUE_SUB_TABLE + 4u * i) = saved_subs[i];
    }
    recomp_runtime.registers = saved_regs;
    kernel_return_caller_cleanup(0u);
}

/* Fire the matching Christie / Helena tag-pose subtitle when the partner speaks. */
static void partner_voice(void)
{
    const ChristieAssets *const a = &christie.assets;
    const uint32_t op = *recomp_memory_u32(recomp_runtime.registers.esp + 4u);
    const uint32_t side = *recomp_memory_u32(PARTNER_VOICE_SIDE);
    const uint32_t state = side == 1u ? PARTNER_STATE_1 : PARTNER_STATE_0;
    const uint16_t sound = op ? christie_get_u16(op + 2u) : 0u;
    const bool active = christie.enabled && a->helena_poses && a->pose_subs[0] && a->pose_subs[1] &&
        a->helena_subs[0] && a->helena_subs[1] && side <= 1u &&
        *recomp_memory(state + 0x56u, 1u) == 0u && *recomp_memory(state + 0x58u, 1u) == 0u &&
        sound >= 0x1000u;
    sub_000EE420();
    if (!active) return;
    const uint8_t phase = *recomp_memory(BATTLE_PHASE, 1u);
    if (phase != 1u && phase != 5u) return;
    const uint32_t kind = *recomp_memory_u32(SUBTITLE_KIND);
    uint8_t *const lead_char = recomp_memory(SIDE_CHARACTER + side * SIDE_SIZE, 1u);
    const uint32_t lead_move_addr = SIDE_SETUP + side * SIDE_SIZE + 0x32u;
    const uint16_t lead_move = christie_get_u16(lead_move_addr);
    const RecompRegisters saved_regs = recomp_runtime.registers;
    if (kind == 0u && *lead_char == HELENA && lead_move == TAG_INTRO_HELENA && sound == TAG_INTRO_VOICE) {
        kernel_call_lifted(sub_000BABF0, &side, 1u);
    } else if (kind == 1u && *lead_char == CHRISTIE && lead_move == TAG_WIN_CHRISTIE &&
               sound == TAG_WIN_VOICE_HELENA) {
        *lead_char = HELENA;
        christie_put_u16(lead_move_addr, TAG_WIN_HELENA);
        kernel_call_lifted(sub_000BA910, &side, 1u);
        *lead_char = CHRISTIE;
        christie_put_u16(lead_move_addr, TAG_WIN_CHRISTIE);
        christie_put_u16(WIN_SUBTITLE_MOVE, TAG_WIN_CHRISTIE);
    } else if (kind == 1u && *lead_char == HELENA && lead_move == TAG_WIN_HELENA &&
               sound == TAG_WIN_VOICE_CHRISTIE) {
        *lead_char = CHRISTIE;
        christie_put_u16(lead_move_addr, TAG_WIN_CHRISTIE);
        kernel_call_lifted(sub_000BA910, &side, 1u);
        *lead_char = HELENA;
        christie_put_u16(lead_move_addr, TAG_WIN_HELENA);
        christie_put_u16(WIN_SUBTITLE_MOVE, TAG_WIN_HELENA);
    }
    recomp_runtime.registers = saved_regs;
}

static void play_voice(RecompFunction play, uint32_t offset)
{
    const uint32_t argument = recomp_runtime.registers.esp + offset, players = recomp_runtime.registers.ecx;
    const uint32_t id = *recomp_memory_u32(argument);
    if (!christie.enabled || christie.assets.voice_partition == 0u ||
        id < FIRST_VOICE || id - FIRST_VOICE >= christie.voice_count) {
        play();
        return;
    }
    christie.voice_entry = (int)(id - FIRST_VOICE);
    *recomp_memory_u32(argument) = STAND_IN;
    play();
    christie.voice_entry = -1;
    for (uint32_t i = 0u; i < 2u; ++i) {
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
    if (christie.voice_entry < 0 || *partition != VOICE_PARTITION || *entry != (STAND_IN & 0x7fffu)) {
        sub_002FDC30();
        return;
    }
    *recomp_memory_u32(PARTITIONS + 4u * HER_PARTITION) = christie.assets.voice_partition;
    *partition = HER_PARTITION;
    *entry = (uint32_t)christie.voice_entry;
    sub_002FDC30();
    *partition = VOICE_PARTITION;
    *entry = STAND_IN & 0x7fffu;
}

static void with_command_list(RecompFunction fn)
{
    uint32_t *const pages = recomp_memory_u32(CMD_LIST_PAGES);
    uint32_t *const counts = recomp_memory_u32(CMD_LIST_COUNTS);
    uint32_t *const titles = recomp_memory_u32(CMD_LIST_TITLES);
    uint32_t *const jp_widths = recomp_memory_u32(CMD_LIST_JP_WIDTHS);
    const uint32_t saved_pages = *pages, saved_counts = *counts;
    const uint32_t saved_titles = *titles, saved_jp = *jp_widths;
    *pages = christie.assets.cmd_list_pages;
    *counts = christie.assets.cmd_list_counts;
    *titles = christie.assets.cmd_list_title;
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
    if (christie.enabled && christie.assets.has_command_list && side < 4u &&
        *recomp_memory(SIDE_CHARACTER + side * SIDE_SIZE, 1u) == CHRISTIE)
        with_command_list(fn);
    else fn();
}

static void cmd_list_for_character(RecompFunction fn)
{
    const uint8_t character = *recomp_memory(recomp_runtime.registers.esp + 4u, 1u);
    if (christie.enabled && christie.assets.has_command_list && character == CHRISTIE) with_command_list(fn);
    else fn();
}

static void cmd_list_match(void)
{
    const uint32_t record = *recomp_memory_u32(recomp_runtime.registers.esp + 4u);
    if (christie.enabled && christie.assets.has_command_list && record != 0u &&
        *recomp_memory(record + 1u, 1u) == CHRISTIE)
        with_command_list(sub_0028B4C0);
    else sub_0028B4C0();
}

/* DOA2U has no "While running" situation string (DOA3 sit 0x31). Swap Christie's
   6-language label from command_list.bin over the "While crouching" row (0x3d2)
   and pass sit 0x31 to sub_0028CF30 while her running Exercise header draws. */
static void cmd_list_exercise_header(void)
{
    const uint32_t entry = *recomp_memory_u32(recomp_runtime.registers.esp + 4u);
    const uint8_t side = *recomp_memory(SPARRING_EXERCISE_SIDE, 1u);
    if (!christie.enabled || christie.assets.cmd_list_running_sit == 0u || entry == 0u ||
        side >= 4u || *recomp_memory(SIDE_CHARACTER + side * SIDE_SIZE, 1u) != CHRISTIE ||
        *recomp_memory_u32(entry + 8u) != CMD_LIST_SIT_RUNNING) {
        sub_0028CF30();
        return;
    }
    uint32_t *const sit = recomp_memory_u32(entry + 8u);
    uint32_t *const row = recomp_memory_u32(LOCALIZED_TEXT_TABLE + CMD_LIST_CROUCH_TEXT_ID * CONTINUE_LANGS * 4u);
    uint32_t saved_row[CONTINUE_LANGS];
    memcpy(saved_row, row, sizeof saved_row);
    memcpy(row, recomp_memory(christie.assets.cmd_list_running_sit, sizeof saved_row), sizeof saved_row);
    *sit = CMD_LIST_SIT_CROUCH;
    sub_0028CF30();
    *sit = CMD_LIST_SIT_RUNNING;
    memcpy(row, saved_row, sizeof saved_row);
}

static void cmd_list_sync(void) { cmd_list_for_side(sub_0028B3A0); }
static void cmd_list_next_todo(void) { cmd_list_for_character(sub_0028B590); }
static void cmd_list_next(void) { cmd_list_for_character(sub_0028B760); }
static void cmd_list_input(void) { cmd_list_for_side(sub_0028B8F0); }
static void cmd_list_exercise_hud(void) { cmd_list_for_side(sub_0028D3C0); }
static void cmd_list_draw(void) { cmd_list_for_side(sub_0028D580); }
static void cmd_list_exercise_draw(void) { cmd_list_for_side(sub_0028D960); }

RecompFunction christie_lookup_ui(uint32_t guest_address)
{
    switch (guest_address) {
    case BUILD_GRID: return build_grid;
    case CHOOSE: return choose_character;
    case SHOW_PREVIEW: return show_preview;
    case 0x00129f00u: return tag_line;
    case 0x0012a100u: return tag_detail;
    case 0x0012ec80u: return tag_icon;
    case TEAM_ICON: return team_icon;
    case REPEAT_DOWN: return repeat_down;
    case RESOLVE_RANDOM: return resolve_random;
    case RESOLVE_RANDOM_ONLINE: return resolve_random_online;
    case RESTORE_PREVIOUS_PICKS: return restore_previous_picks;
    case RESTORE_PREVIOUS_PICKS_ONLINE: return restore_previous_picks_online;
    case UNLOCKED_ROWS:
    case UNLOCKED_ROWS_JUMP: return unlocked_rows;
    case PANEL_TAG_FACE: return panel_tag_face;
    case PANEL_FACE: return panel_face;
    case INTRO_MOVE: return intro_move;
    case MESSAGE_DRAW: return message_draw;
    case CONTINUE_LINE: return continue_line;
    case PARTNER_VOICE: return partner_voice;
    case VOICE_PLAY: return voice_play;
    case VOICE_PLAY_3D: return voice_play_3d;
    case START_AFS: return start_afs;
    case CMD_LIST_SYNC: return cmd_list_sync;
    case CMD_LIST_MATCH: return cmd_list_match;
    case CMD_LIST_NEXT_TODO: return cmd_list_next_todo;
    case CMD_LIST_NEXT: return cmd_list_next;
    case CMD_LIST_INPUT: return cmd_list_input;
    case CMD_LIST_EXERCISE_HEADER: return cmd_list_exercise_header;
    case CMD_LIST_EXERCISE_HUD: return cmd_list_exercise_hud;
    case CMD_LIST_DRAW: return cmd_list_draw;
    case CMD_LIST_EXERCISE_DRAW: return cmd_list_exercise_draw;
    default: return NULL;
    }
}
