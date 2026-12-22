/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "christie_internal.h"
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
extern void sub_00110B70(void);
extern void sub_0011B3F0(void);
extern void sub_0011B450(void);
extern void sub_0011E410(void);
extern void sub_0011E640(void);
extern void sub_0011EFF0(void);
extern void sub_00123760(void);
extern void sub_00129F00(void);
extern void sub_0012A100(void);
extern void sub_0012EC80(void);
extern void sub_0012F970(void);
extern void sub_00137530(void);
extern void sub_0028B3A0(void);
extern void sub_0028B4C0(void);
extern void sub_0028B590(void);
extern void sub_0028B760(void);
extern void sub_0028B8F0(void);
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

static void build_grid(void)
{
    const uint32_t mode = *recomp_memory_u32(recomp_runtime.registers.esp + 4u);
    christie.grid_mode = mode;
    sub_0011E640();
    *recomp_memory(CHARACTER_ICON + CHRISTIE, 1u) = christie.enabled ? CHRISTIE_ICON : NO_ICON;
    christie_write_lists();
    christie.extra_slot = false;
    if (!christie.enabled || !lists_her(mode)) return;
    uint32_t *count = recomp_memory_u32(CURSOR_COUNT);
    if (*count == 0u || *count >= GRID_ROWS) return;
    uint8_t *last = recomp_memory(CURSOR_GRID_ROW + *count - 1u, 1u), *added = last + 1;
    const bool swap = *recomp_memory(GRID + *last * 20u, 1u) == RANDOM && (!sparring() || christie.assets.dummy_actions);
    *added = swap ? *last : (uint8_t)CHRISTIE_ROW;
    if (swap) *last = CHRISTIE_ROW;
    *recomp_memory(CHARACTER_CURSOR + CHRISTIE, 1u) = (uint8_t)(*count - (swap ? 1u : 0u));
    ++*count;
    christie.extra_slot = true;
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
    if (!christie.enabled || !christie.extra_slot || *count < 3u) {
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

static void resolve_random(void)
{
    uint32_t *count = recomp_memory_u32(CURSOR_COUNT);
    const bool listed = christie.enabled && !christie.assets.dummy_actions && sparring() &&
        christie.extra_slot && *count >= 3u;
    if (listed) --*count;
    sub_00137530();
    if (listed) ++*count;
}

static void unlocked_rows(void)
{
    if (christie.enabled && *recomp_memory(recomp_runtime.registers.esp + 4u, 1u) == CHRISTIE)
        kernel_return_caller_cleanup(christie.costumes);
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
    case REPEAT_DOWN: return repeat_down;
    case RESOLVE_RANDOM: return resolve_random;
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
    case CMD_LIST_EXERCISE_HUD: return cmd_list_exercise_hud;
    case CMD_LIST_DRAW: return cmd_list_draw;
    case CMD_LIST_EXERCISE_DRAW: return cmd_list_exercise_draw;
    default: return NULL;
    }
}
