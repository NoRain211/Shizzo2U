/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "christie_test_harness.h"

#include <stdlib.h>
#ifdef _WIN32
#include <direct.h>
#include <process.h>
#define make_folder(path) _mkdir(path)
#define remove_folder(path) _rmdir(path)
#define test_pid() ((unsigned long)_getpid())
#else
#include <sys/stat.h>
#include <unistd.h>
#define make_folder(path) mkdir(path, 0777)
#define remove_folder(path) rmdir(path)
#define test_pid() ((unsigned long)getpid())
#endif

RecompRuntime recomp_runtime;
uint8_t *recomp_fast_ram;

uint8_t *recomp_memory(uint32_t address, size_t width)
{
    if (address + width > RECOMP_XBOX_RAM_SIZE) abort();
    return recomp_fast_ram + address;
}
uint32_t *recomp_memory_u32_checked(uint32_t address)
{
    return (uint32_t *)(void *)recomp_memory(address, 4u);
}

uint8_t *b(uint32_t address) { return recomp_memory(address, 1u); }
uint32_t *u(uint32_t address) { return recomp_memory_u32_checked(address); }
static uint32_t argument(unsigned i) { return *u(recomp_runtime.registers.esp + 4u + 4u * i); }

/* Calls a guest address as the game's code would: through this module's hook. */
int32_t last_esp_delta;
uint32_t call(uint32_t address, unsigned count, uint32_t a, uint32_t c, uint32_t d)
{
    const uint32_t arguments[3] = {a, c, d}, saved = recomp_runtime.registers.esp;
    for (unsigned i = count; i > 0u; --i) *u(recomp_runtime.registers.esp -= 4u) = arguments[i - 1u];
    *u(recomp_runtime.registers.esp -= 4u) = 0u;
    const uint32_t entry = recomp_runtime.registers.esp;
    recomp_christie_lookup_manual(address)();
    last_esp_delta = (int32_t)(recomp_runtime.registers.esp - entry);
    recomp_runtime.registers.esp = saved;
    return recomp_runtime.registers.eax;
}

int pad;                 /* -1 Up, 1 Down */
unsigned pick_slot, changes, disc_reads, awards, random_count;
uint8_t shown_character, stats_index, preview_first, ai_index;
static bool one_pad_versus;
bool recomp_vs_cpu_active(void) { return one_pad_versus; }

void sub_0011E640(void)
{
    for (unsigned i = 0u; i < 16u; ++i) *b(CURSOR_GRID_ROW + i) = (uint8_t)i;
    *u(CURSOR_COUNT) = 16u;
}
static int pad_x;
void sub_0011B3F0(void) { recomp_runtime.registers.eax = pad == -1; }
void sub_0011B450(void) { recomp_runtime.registers.eax = pad == 1; }
void sub_0011B4B0(void) { recomp_runtime.registers.eax = pad_x == -1; }
void sub_0011B510(void) { recomp_runtime.registers.eax = pad_x == 1; }
void sub_0011EFF0(void) { recomp_runtime.registers.eax = pick_slot; }
void sub_00123760(void)
{
    uint8_t *cursor = b(argument(1u) + 0x14u);
    const int columns = (int)(*u(CURSOR_COUNT) / 2u), rows = (int)*u(CURSOR_COUNT) / columns;
    const int dy = call(0x0011b450u, 0u, 0u, 0u, 0u) != 0u ? 1 : pad == -1 ? -1 : 0;
    const int dx = pad_x;
    if (dx == 0 && dy == 0) return;
    int row = *cursor / columns + dy;
    if (row >= rows) row %= rows;
    else if (row < 0) row += rows;
    int col = *cursor % columns + dx;
    if (col >= columns) col %= columns;
    else if (col < 0) col += columns;
    *cursor = (uint8_t)(columns * row + col);
    shown_character = *b(GRID + *b(CURSOR_GRID_ROW + *cursor) * 20u);
    ++changes;
}
void sub_0012F970(void) { preview_first = *b(ICON_CHARACTER); }
enum { PICK_COSTUMES = 0x0087d3b8u, RANDOM_FLAGS = 0x00e0c664u };
static bool stub_restore_online_mode;
static void stub_restore_picks(void)
{
    const uint32_t index = (*b(RECORD + 0x18u) & 1u) * 7u;
    const uint8_t pick = *b(RANDOM_FLAGS + index) == 1u ? 0xffu : *b(PICKS + index);
    const uint8_t cursor = pick == 0xffu ? 15u : pick <= 0x1cu ? *b(CHARACTER_CURSOR + pick) : 15u;
    const uint8_t gridCharacter = *b(GRID + *b(CURSOR_GRID_ROW + cursor) * 20u);
    if (gridCharacter == 0xffu) *b(RECORD + 0x13u) = 0u;
    *b(RECORD + 0x12u) = gridCharacter;
    *b(RECORD + 0x14u) = cursor;
    *b(RECORD + 0x31u) = 0u;
    *b(RECORD + 0x17u) = 0u;
    *u(RECORD + 0x38u) = stub_restore_online_mode ? 5u : 4u;
    *b(RECORD + cursor) = gridCharacter == CHRISTIE ? 2u : 0u;
    *b(PICKS + index) = gridCharacter;
}
void sub_001207F0(void) { stub_restore_online_mode = false; stub_restore_picks(); }
void sub_00121080(void) { stub_restore_online_mode = true; stub_restore_picks(); }
static void stub_cancel_original(void)
{
    uint8_t *record = b(RECORD);
    if ((int8_t)record[0x17] < 1) return;
    --record[0x17];
    const uint32_t index = (record[0x18] & 1u) * 7u + record[0x17];
    const uint8_t pick = *b(PICKS + index);
    record[0x38] = 0u;
    record[0x34] = 1u;
    const uint8_t cursor = pick == 0xffu ? 15u : pick <= 0x1cu ? *b(CHARACTER_CURSOR + pick) : 15u;
    record[0x14] = cursor;
    record[0x12] = pick;
    record[0x13] = *b(PICK_COSTUMES + index);
    record[cursor] = 0u;
}
uint32_t seen_name, seen_partner, seen_launch, seen_combos, seen_action;
static void draw_partner(uint32_t caller)
{
    const uint32_t esp = recomp_runtime.registers.esp;
    *u(recomp_runtime.registers.esp -= 4u) = 15u;
    *u(recomp_runtime.registers.esp -= 4u) = caller;
    recomp_christie_lookup_manual(0x12ec80u)();
    seen_partner = recomp_runtime.registers.eax;
    seen_name = *u(0x442078u + 4u * *b(CHARACTER_ICON + seen_partner));
    recomp_runtime.registers.esp = esp;
}
void sub_00129F00(void) { draw_partner(0x129f91u); }
void sub_0012A100(void) { draw_partner(0x12a3cfu); }
void sub_0012EC80(void) { recomp_runtime.registers.eax = 0u; }
void sub_000F35D0(void) { seen_launch = *u(0x69e710u); }
void sub_000F4BE0(void) { seen_launch = *u(0x69e71cu); }
void sub_000F5AD0(void) { seen_launch = *u(0x69e734u); }
void sub_000638E0(void)
{
    uint32_t p = recomp_runtime.registers.ecx;
    if (!recomp_runtime.registers.eax || !p) return;
    while (*u(p) != 0xffffffffu) {
        *u(p) += 0x1000u;
        p += 4u;
        while (*u(p) != 0xffffffffu) {
            *u(p) += 0x2000u;
            p += 4u;
        }
        p += 4u;
    }
}
void sub_0028A110(void)
{
    seen_action = *b(0x44535cu) + 256u * *b(0x4453bcu);
    seen_combos = *u(0x445310u);
}
void sub_0028A8D0(void) { sub_0028A110(); }
void sub_00097C90(void) { sub_0028A110(); }
void sub_00292050(void) { sub_0028A110(); }
void sub_00292970(void) { recomp_runtime.registers.eax = 0x1234u; }
void sub_000D6F60(void) { ++disc_reads; recomp_runtime.registers.eax = 0u; }
void sub_0011E410(void) { recomp_runtime.registers.eax = 7u; }
void sub_00137530(void) { random_count = *u(CURSOR_COUNT); }
static bool stub_online;
static uint32_t stub_online_slot, stub_confirm_calls, stub_confirm_slot, stub_confirm_col, stub_confirm_ret = 1u;
static uint32_t stub_sfx, stub_sfx_calls;
static uint8_t stub_confirm_char, stub_random_online_seen_char;
static uint32_t stub_random_online_count;
static uint32_t stub_confirm_next_pick_slot = 0xffu;
static bool stub_confirm_calls_random_online;
static bool stub_confirm_hides_preview;
static bool stub_confirm_increment_picks;
static bool stub_confirm_writes_group;
static bool stub_hint_seen, stub_hint_value;
static void test_hint_hook(bool visible) { stub_hint_seen = true; stub_hint_value = visible; }
void sub_00134550(void) { recomp_runtime.registers.eax = stub_online ? 1u : 0u; }
void sub_001304F0(void) { recomp_runtime.registers.eax = stub_online_slot; }
void sub_000FED70(void) { stub_sfx = argument(0u); ++stub_sfx_calls; }
void sub_00137750(void)
{
    stub_random_online_count = *u(CURSOR_COUNT);
    stub_random_online_seen_char = *b(GRID + *b(CURSOR_GRID_ROW + 3u) * 20u);
}
void sub_00122FA0(void)
{
    ++stub_confirm_calls;
    stub_confirm_slot = argument(1u);
    stub_confirm_col = argument(2u);
    const uint8_t cur = *b(RECORD + 0x14u);
    stub_confirm_char = *b(GRID + *b(CURSOR_GRID_ROW + cur) * 20u);
    if (stub_confirm_writes_group) *b(RECORD + cur) = 0xaau;
    if (stub_confirm_hides_preview && pick_slot < SELECT_PANEL_COUNT) {
        *b(SELECT_PREVIEW_VISIBLE_BASE + pick_slot * SELECT_PREVIEW_STRIDE) = 0u;
        *b(RECORD + RECORD_RANDOM_HIDDEN) = 1u;
    }
    if (stub_confirm_increment_picks && stub_confirm_ret != 0u) {
        uint8_t *const rec = b(RECORD);
        const uint32_t index = (rec[0x18] & 1u) * 7u + rec[0x17];
        *b(PICKS + index) = stub_confirm_char;
        *b(PICK_COSTUMES + index) = rec[0x13];
        ++rec[0x17];
    }
    if (stub_confirm_next_pick_slot != 0xffu) pick_slot = stub_confirm_next_pick_slot;
    if (stub_confirm_calls_random_online) {
        const RecompRegisters saved = recomp_runtime.registers;
        call(0x00137750u, 0u, 0u, 0u, 0u);
        recomp_runtime.registers = saved;
    }
    recomp_runtime.registers.eax = stub_confirm_ret;
}
void sub_00025220(void) { stats_index = *b(STAT_INDEX + CHRISTIE); }
void sub_000140D0(void) { ai_index = *b(STAT_INDEX + CHRISTIE); }
void sub_000BD120(void) { recomp_runtime.registers.eax = 0x2a0018u; }
void sub_00127580(void) { recomp_runtime.registers.eax = 0x1a30000u; recomp_runtime.registers.esp += 4u; }
void sub_000BD240(void) { recomp_runtime.registers.eax = 0x2a0036u; }
void sub_00110B70(void)
{
    const uint32_t side = argument(0u);
    const uint8_t self = *b(SIDE_CHARACTER + side * 0x94u);
    const uint8_t opp = *b(SIDE_CHARACTER + (side ^ 1u) * 0x94u);
    recomp_runtime.registers.eax = self == BASS && *b(FEMALE_TABLE + opp) != 0u ? 0xdbu : 0xa7u;
}
void sub_000149A0(void) { ai_index = (uint8_t)(*b(STAT_INDEX + CHRISTIE) + 0x10u); }
void sub_00018C50(void) { ai_index = (uint8_t)(*b(STAT_INDEX + CHRISTIE) + 0x20u); }
void sub_00025450(void) { stats_index = *b(STAT_INDEX + CHRISTIE); }
void sub_00025710(void) { stats_index = *b(STAT_INDEX + CHRISTIE); }
void sub_00025850(void) { stats_index = *b(STAT_INDEX + CHRISTIE); }
void sub_000DC640(void) { ++awards; }
void sub_000DC100(void) { ++awards; }
void sub_000DC2D0(void) { ++awards; }
void sub_000DC4C0(void) { ++awards; }
unsigned ranked, captured, boards;
void sub_000C1440(void) { ++ranked; recomp_runtime.registers.eax = 1u; }
void sub_002B4A70(void) { ++captured; }
void test_records(const char *folder);
unsigned dbcc0_calls, single_play_calls, match_play_calls, ta_calls, ta_tag_calls, tag_battle_calls;
unsigned shuffle_calls;
static uint8_t bayman_unlocked = 1u, hitomi_unlocked = 1u;
uint32_t rand_seq;
void sub_00021420(void) { recomp_runtime.registers.eax = bayman_unlocked; }
void sub_00021430(void) { recomp_runtime.registers.eax = hitomi_unlocked; }
void sub_003352A4(void) { recomp_runtime.registers.eax = rand_seq++; }
void sub_000DBCC0(void) { ++dbcc0_calls; recomp_runtime.registers.eax = 0u; }
void sub_000C48C0(void) { ++single_play_calls; }
void sub_000C8040(void)
{
    ++match_play_calls;
    const uint32_t profile = *u(0x0087cfa8u);
    if (profile != 0u && *b(TAG_MATCH) == 0u) {
        const uint8_t s0 = *b(STAT_INDEX + *b(SIDE_CHARACTER));
        const uint8_t s1 = *b(STAT_INDEX + *b(SIDE_CHARACTER + 0x94u));
        ++*u(profile + 0x2c68u + 4u * s0);
        ++*u(profile + 0x2c68u + 4u * s1);
    }
}
void sub_000C3F70(void) { ++shuffle_calls; }
/* By game mode, as the game's tail jumps pick 0xca010, 0xc7770 or 0xc7410. */
void sub_000CCED0(void)
{
    const uint8_t mode = *b(BATTLE_MODE);
    if (mode == 4u && *b(TAG_MATCH) == 0u) {
        ++ta_calls;
        return;
    }
    if (mode != 4u && mode != 7u) return;
    ++*(mode == 7u ? &tag_battle_calls : &ta_tag_calls);
    *b(0x008a3924u) = 0u;
    for (unsigned i = 0u; i < 10u; ++i) *b(0x008a3a24u + i) = (uint8_t)i;
}
void recomp_dispatch_indirect_site(uint32_t guest_address, uint32_t saved_esp, const char *member, int line)
{
    (void)saved_esp; (void)member; (void)line;
    if (guest_address == 0x000c6b00u) {
        uint8_t c = 0xffu;
        recomp_runtime.registers.eax = recomp_christie_tag_costume((uint8_t)argument(0u), &c) ? c : 0x55u;
    } else if (guest_address == 0x00122fa0u) {
        sub_00122FA0();
    } else abort();
}
unsigned tag_plays;
uint8_t patch_index;
uint16_t tag_moves[3];
uint8_t tag_wall_char;
uint16_t tag_wall_move;
float tag_wall_x;
void sub_000D50D0(void) { patch_index = *b(STAT_INDEX + CHRISTIE); }
void sub_000D3E60(void)
{
    patch_index = (uint8_t)(*b(STAT_INDEX + CHRISTIE) + 0x10u);
    recomp_runtime.registers.eax = 1u;
}
void sub_0010ACE0(void)
{
    tag_wall_char = *b(0x006acd48u);
    memcpy(&tag_wall_move, b(0x006acd48u + 2u), 2u);
    memcpy(&tag_wall_x, b(0x006acd48u + 4u), 4u);
    recomp_runtime.registers.eax = 1u;
}
void sub_000C4900(void) { ++tag_plays; }
void sub_00016320(void)
{
    for (unsigned i = 0u; i < 3u; ++i) memcpy(&tag_moves[i], b(0x003c1ac4u + 0x20u * i), 2u);
}
void sub_00017E50(void) { sub_00016320(); }
uint32_t legend_height;
void sub_000A0B70(void) { legend_height = *u(0x00e65a84u); }
void sub_00108CB0(void) { recomp_runtime.registers.eax = 0x006a8a00u; } /* real func leaves non-zero upper bytes on AL=0 */
unsigned turns;
void sub_0010F230(void) { ++turns; }
unsigned own_move_tests;
void sub_0001A5B0(void) { ++own_move_tests; }
/* fighter_command_to_motion as entry 0xd0 of DOA2U's table has it: her move 0x16a, kind 1. */
uint16_t end_entry_move = 0x16au;
void sub_0010EFF0(void)
{
    *(uint16_t *)(void *)b(0x0087ae30u + 0x94u * argument(0u) + 0x32u) = end_entry_move;
    recomp_runtime.registers.eax = 1u;
}
uint16_t ledge_try_seen, ledge_phase_seen, ledge_fall_seen;
void sub_0010BEC0(void) { ledge_try_seen = *(uint16_t *)(void *)b(0x004417f0u + 4u); }
void sub_0010BA60(void) { ledge_phase_seen = *(uint16_t *)(void *)b(0x004417f0u + 4u); }
void sub_0010EBE0(void) { ledge_fall_seen = *(uint16_t *)(void *)b(0x004417f0u + 4u); }
uint32_t stage_drop_has_result, stage_drop_cam_result = 0xffffffffu;
void sub_0002F120(void) { recomp_runtime.registers.eax = stage_drop_has_result; }
void sub_0002F2E0(void) { recomp_runtime.registers.eax = stage_drop_cam_result; }
void sub_000E3DF0(void)
{
    const uint32_t pose = argument(1u);
    const float x = 2.0f, y = 1.0f;
    memcpy(b(pose), &x, 4u);
    memcpy(b(pose + 0x04u), &y, 4u);
    for (uint32_t i = 0u; i < 4u; ++i) memcpy(b(pose + 0x38u + i * 0x24u), &y, 4u);
}

unsigned continue_orig_calls, sfx_queue_calls, continue_sub_calls;
uint32_t sfx_queue_args[3], continue_sub_args[2], continue_sub_seen[6];
void sub_000C6750(void) { ++continue_orig_calls; }
void sub_000FC800(void)
{
    ++sfx_queue_calls;
    for (unsigned i = 0u; i < 3u; ++i) sfx_queue_args[i] = argument(i);
}
void sub_000BAAC0(void)
{
    ++continue_sub_calls;
    continue_sub_args[0] = argument(0u);
    continue_sub_args[1] = argument(1u);
    for (unsigned i = 0u; i < 6u; ++i) continue_sub_seen[i] = *u(CONTINUE_SUB_TABLE + 4u * i);
}
unsigned partner_voice_calls, intro_sub_calls, win_sub_calls;
uint32_t sub_seen_side;
uint8_t sub_seen_char;
uint16_t sub_seen_move;
void sub_000EE420(void) { ++partner_voice_calls; }
void sub_000BABF0(void)
{
    ++intro_sub_calls;
    sub_seen_side = argument(0u);
    sub_seen_char = *b(SIDE_CHARACTER + sub_seen_side * 0x94u);
    sub_seen_move = *(uint16_t *)(void *)b(0x0087ae30u + sub_seen_side * 0x94u + 0x32u);
}
void sub_000BA910(void)
{
    ++win_sub_calls;
    sub_seen_side = argument(0u);
    sub_seen_char = *b(SIDE_CHARACTER + sub_seen_side * 0x94u);
    sub_seen_move = *(uint16_t *)(void *)b(0x0087ae30u + sub_seen_side * 0x94u + 0x32u);
    *(uint16_t *)(void *)b(0x008a31a8u) = sub_seen_move;
}

unsigned timers_calls;
void sub_000E6090(void) { ++timers_calls; }
unsigned pelvis_rot_calls, limb_rot_calls;
int32_t pelvis_rot_arg, limb_rot_arg;
uint32_t rot_seen_pose;
void sub_000DFBD0(void)
{
    ++pelvis_rot_calls;
    const uint32_t side = argument(0u);
    pelvis_rot_arg = (int32_t)argument(1u);
    rot_seen_pose = *u(0x008a7550u + side * 4u);
    *u(0x008a75e8u + side * 4u) += (uint32_t)pelvis_rot_arg;
}
void sub_000DCBC0(void)
{
    ++limb_rot_calls;
    limb_rot_arg = (int32_t)argument(1u);
}
void sub_00146E90(void)
{
    float x, z;
    const uint32_t xb = argument(1u), zb = argument(2u);
    memcpy(&x, &xb, 4u);
    memcpy(&z, &zb, 4u);
    recomp_runtime.fpu_top = (recomp_runtime.fpu_top - 1u) & 7u;
    recomp_runtime.fpu_stack[recomp_runtime.fpu_top & 7u] = (double)(0.25f * x + 0.5f * z);
}

/* The guest heap only bumps; the bank allocator may allocate after the common motions. */
static uint32_t heap_cursor = 0x01000000u;
static bool heap_tail;
uint32_t xbox_HeapCheckpoint(void) { return heap_cursor; }
uint32_t xbox_HeapAlloc(uint32_t size, uint32_t alignment)
{
    const uint32_t start = (heap_cursor + alignment - 1u) & ~(alignment - 1u);
    heap_cursor = start + size;
    return start;
}
void sub_000D8500(void)
{
    *u(0x0087cfc4u) = xbox_HeapAlloc(0x130000u, 0x1000u);
    if (heap_tail) xbox_HeapAlloc(0x10u, 4u);
}
uint8_t bank_index; /* her stat index as the bank functions saw it */
void sub_000D46F0(void) { bank_index = *b(STAT_INDEX + CHRISTIE); }
void sub_000D60A0(void) { bank_index = *b(STAT_INDEX + CHRISTIE); }

uint16_t link_seen; /* the first row's move as the link function saw it */
void sub_001091B0(void)
{
    link_seen = *(uint16_t *)(void *)b(LINK_TABLE + 2u);
    *u(LINK_KEPT + 4u * (argument(0u) ^ 1u)) = LINK_TABLE + 20u; /* it threw with the second row */
}

static uint32_t runner_cursor = RUNNER_MEMORY;
uint32_t recomp_runner_alloc(uint32_t size, uint32_t alignment)
{
    const uint32_t start = (runner_cursor + alignment - 1u) & ~(alignment - 1u);
    runner_cursor = start + size;
    return start;
}

static char alias_host[256]; /* the file layer's alias, "" when none */
void recomp_kernel_file_alias(const char *disc_path, const char *host_path)
{
    snprintf(alias_host, sizeof alias_host, "%s", host_path != NULL && strcmp(disc_path, "christie\\voice.afs") == 0 ? host_path : "");
}

/* The voice player: ADXT_StartAfs (through the hooks) for its id, which the player keeps. */
static uint32_t played_id, afs_partition, afs_entry;
void sub_000FBD60(void)
{
    played_id = argument(0u);
    call(0x002fdc30u, 3u, 0x1234u, 4u, played_id & 0x7fffu);
    *u(*u(recomp_runtime.registers.ecx) + 4u) = played_id;
}
void sub_000FBFF0(void) /* the fighters' 3D player: (side, id, position) */
{
    played_id = argument(1u);
    call(0x002fdc30u, 3u, 0x1234u, 4u, played_id & 0x7fffu);
    *u(*u(recomp_runtime.registers.ecx) + 4u) = played_id;
}
void sub_002FDC30(void)
{
    afs_partition = argument(1u);
    afs_entry = argument(2u);
}

unsigned cmd_list_calls;
uint32_t cmd_list_seen[4];
unsigned cmd_list_header_calls;
uint32_t cmd_list_header_sit;
uint32_t cmd_list_header_texts[6];
static void record_cmd_list(void)
{
    ++cmd_list_calls;
    cmd_list_seen[0] = *u(CMD_LIST_PAGES);
    cmd_list_seen[1] = *u(CMD_LIST_COUNTS);
    cmd_list_seen[2] = *u(CMD_LIST_TITLES);
    cmd_list_seen[3] = *u(CMD_LIST_JP_WIDTHS);
}
void sub_0028B3A0(void) { record_cmd_list(); }
void sub_0028B4C0(void) { record_cmd_list(); }
void sub_0028B590(void) { record_cmd_list(); }
void sub_0028B760(void) { record_cmd_list(); }
void sub_0028B8F0(void) { record_cmd_list(); }
void sub_0028CF30(void)
{
    ++cmd_list_header_calls;
    const uint32_t entry = argument(0u);
    cmd_list_header_sit = entry != 0u ? *u(entry + 8u) : 0xffffffffu;
    for (unsigned i = 0u; i < 6u; ++i)
        cmd_list_header_texts[i] = *u(LOCALIZED_TEXT_TABLE + (CMD_LIST_CROUCH_TEXT_ID * 6u + i) * 4u);
}
void sub_0028D3C0(void) { record_cmd_list(); }
void sub_0028D580(void) { record_cmd_list(); }
void sub_0028D960(void) { record_cmd_list(); }

static unsigned faces_made;
static uint32_t face_texel[2], face_slot[2];
static int face_rows[2];
void recomp_runner_sprite_argb(unsigned slot, unsigned log_width, unsigned log_height, const uint32_t *argb)
{
    if (faces_made < 2u && log_width == 6u && log_height == 6u) {
        face_slot[faces_made] = slot;
        face_texel[faces_made++] = argb[64u * 64u - 1u];
    }
}
static uint32_t team_icon_texture[2];
void recomp_runner_sprite_cell(unsigned slot, uint32_t texture, int left, int top, int right, int bottom)
{
    if (slot - RECOMP_RUNNER_SPRITE_CHRISTIE_TEAM_ICON < 2u && right - left == 60 && bottom - top == 33)
        team_icon_texture[slot - RECOMP_RUNNER_SPRITE_CHRISTIE_TEAM_ICON] = texture;
}
void recomp_runner_sprite_size(unsigned slot, int width, int height)
{
    for (unsigned i = 0u; i < 2u; ++i)
        if (face_slot[i] == slot && width == 64) face_rows[i] = height;
}

static int fails;
void expect(const char *name, bool ok)
{
    if (!ok) {
        fprintf(stderr, "FAIL %s\n", name);
        ++fails;
    }
}

static const char *const files[] = {"christie.bin", "christie.mot", "m_christie.mot", "c_christie.mot",
    "cos00.xpr", "cos00.cat", "cos01.xpr", "cos01.cat", "voice_go.wva", "comon.mot", "anime_cm.bin"};
enum { FILES = sizeof files / sizeof *files };

static void write_files(const char *folder)
{
    make_folder(folder);
    for (unsigned i = 0u; i < FILES; ++i) {
        char path[256];
        snprintf(path, sizeof path, "%s/%s", folder, files[i]);
        FILE *file = fopen(path, "wb");
        if (file == NULL) abort();
        fputs(files[i], file); /* each file holds its own name */
        fclose(file);
    }
}

/* face0.argb and face1.argb, each texel 0x11111111 or 0x22222222. */
static void write_faces(const char *folder)
{
    static uint32_t texels[64 * 64];
    for (unsigned set = 0u; set < 2u; ++set) {
        char path[256];
        snprintf(path, sizeof path, "%s/face%u.argb", folder, set);
        for (unsigned i = 0u; i < 64u * 64u; ++i) texels[i] = 0x11111111u * (set + 1u);
        FILE *file = fopen(path, "wb");
        if (file == NULL || fwrite(texels, 4u, 64u * 64u, file) != 64u * 64u) abort();
        fclose(file);
    }
}

/* voice.afs: 27 entries (0x8300..0x831a), 0x801 then 2 bytes each, from sector 1. */
static void write_voices(const char *folder)
{
    static uint32_t head[0x800u / 4u];
    memset(head, 0, sizeof head);
    head[0] = 0x00534641u; /* AFS */
    head[1] = 27u;
    head[2] = 0x800u; head[3] = 0x801u;
    for (uint32_t i = 1u; i < head[1]; ++i) {
        head[2u + 2u * i] = 0x1800u + 0x800u * (i - 1u);
        head[3u + 2u * i] = 2u;
    }
    char path[256];
    snprintf(path, sizeof path, "%s/voice.afs", folder);
    FILE *file = fopen(path, "wb");
    if (file == NULL || fwrite(head, 1u, sizeof head, file) != sizeof head) abort();
    fclose(file);
}

/* collisions.bin: two rows, moves 0x89 and 0x8a. */
/* Her two camera scripts in the disc's shape: ops 0, 6 and four links
   (op 13: channel, stream), op 20, then a stream per channel to its op 9,
   the picked one's first padded; 0xa0 bytes on her, then 0xe0 once picked. Values are 0x11 words. */
static size_t camera_script(uint32_t *w, size_t size, bool picked)
{
    size_t n = 0u;
    w[n++] = 0x10000u;
    w[n++] = 0x20006u; w[n++] = 6u;
    for (uint32_t channel = 0u; channel < 4u; ++channel) {
        w[n++] = 0x3000du; w[n++] = channel; w[n++] = 0x1d0u;
    }
    w[n++] = 0x10014u;
    const uint32_t streams[4] = {picked ? 0x90002u : 0x40001u, picked ? 0xf0003u : 0x40001u, 0x20001u, 0x20001u};
    for (uint32_t channel = 0u; channel < 4u; ++channel) {
        w[n++] = streams[channel];
        for (uint32_t k = 1u; k < streams[channel] >> 16; ++k) w[n++] = 0x11u;
        w[n++] = 0x10009u;
        if (picked && channel == 0u) w[n++] = 0u; /* padding, as in the disc's */
    }
    while (n < size / 4u) w[n++] = 0u;
    return n;
}

static void write_cameras(const char *folder)
{
    uint32_t scripts[(0xa0 + 0xe0) / 4];
    camera_script(scripts, 0xa0u, false);
    camera_script(scripts + 0xa0 / 4, 0xe0u, true);
    char path[256];
    snprintf(path, sizeof path, "%s/cameras.bin", folder);
    FILE *file = fopen(path, "wb");
    if (file == NULL || fwrite(scripts, 1u, sizeof scripts, file) != sizeof scripts) abort();
    fclose(file);
}

static void write_throw_cameras(const char *folder)
{
    uint8_t blob[512];
    uint32_t at = 0u;
    const uint32_t hdr[6] = {2u, 2u, 1u, 1u, 1u, 1u};
    memcpy(blob + at, hdr, sizeof hdr); at += (uint32_t)sizeof hdr;
    /* Row 0: move 0x83, mode 3, script 0; Row 1: move 0x83, mode 5, frames 0x64. */
    uint8_t rows[40] = {0};
    rows[2] = 0x83u; rows[8] = 0xffu; rows[9] = 0xffu; rows[10] = 0xffu; rows[11] = 0xffu; rows[12] = 3u;
    rows[22] = 0x83u; rows[28] = 0xffu; rows[29] = 0xffu; rows[30] = 0xffu; rows[31] = 0xffu; rows[32] = 5u; rows[36] = 0x64u;
    memcpy(blob + at, rows, sizeof rows); at += (uint32_t)sizeof rows;
    const uint32_t scr0[] = {
        0x3000cu, 4u, 1u,
        0x3000du, 0u, 0u, 0x3000du, 1u, 0u, 0x3000du, 2u, 0u, 0x3000du, 3u, 0u,
        0x20013u, 0x5cu, 0x10014u,
    };
    const uint32_t scr1[] = {0x3000du, 0u, 0u, 0x10014u};
    const uint32_t st[] = {0x10009u, 0x10009u, 0x10009u, 0x10009u};
    const uint32_t offs[6] = {
        0u,
        (uint32_t)sizeof scr0,
        (uint32_t)(sizeof scr0 + sizeof scr1),
        (uint32_t)(sizeof scr0 + sizeof scr1 + 4u),
        (uint32_t)(sizeof scr0 + sizeof scr1 + 8u),
        (uint32_t)(sizeof scr0 + sizeof scr1 + 12u),
    };
    memcpy(blob + at, offs, sizeof offs); at += (uint32_t)sizeof offs;
    memcpy(blob + at, scr0, sizeof scr0); at += (uint32_t)sizeof scr0;
    memcpy(blob + at, scr1, sizeof scr1); at += (uint32_t)sizeof scr1;
    memcpy(blob + at, st, sizeof st); at += (uint32_t)sizeof st;
    char path[256];
    snprintf(path, sizeof path, "%s/throw_cameras.bin", folder);
    FILE *file = fopen(path, "wb");
    if (file == NULL || fwrite(blob, 1u, at, file) != at) abort();
    fclose(file);
}

static void write_collisions(const char *folder)
{
    uint8_t rows[32] = {0};
    rows[0] = 0x89u; rows[16] = 0x8au;
    char path[256];
    snprintf(path, sizeof path, "%s/collisions.bin", folder);
    FILE *file = fopen(path, "wb");
    if (file == NULL || fwrite(rows, 1u, sizeof rows, file) != sizeof rows) abort();
    fclose(file);
}

/* links.bin: two rows, moves 0x161 and 0x151. */
static void write_links(const char *folder)
{
    uint8_t rows[40] = {0};
    rows[0] = rows[20] = CHRISTIE;
    rows[2] = 0x61u; rows[22] = 0x51u;
    rows[3] = rows[23] = 0x01u;
    char path[256];
    snprintf(path, sizeof path, "%s/links.bin", folder);
    FILE *file = fopen(path, "wb");
    if (file == NULL || fwrite(rows, 1u, sizeof rows, file) != sizeof rows) abort();
    fclose(file);
}

/* edges.bin: two 28-byte 4-phase rows (e1=0x1aa, e2=0x1ac, fall=0x1ae, land=0x1b0, fup=0x1b2). */
void write_edges(const char *folder)
{
    uint8_t rows[56] = {0};
    const uint16_t r0[6] = {CHRISTIE, 0x7fu, 0x1aau, 0x1aeu, 0x1b0u, 0x1b2u};
    const uint16_t r1[6] = {CHRISTIE, 0x7fu, 0x1acu, 0x1aeu, 0x1b0u, 0x1b2u};
    memcpy(rows, r0, sizeof r0);
    memcpy(rows + 28u, r1, sizeof r1);
    char path[256];
    snprintf(path, sizeof path, "%s/edges.bin", folder);
    FILE *file = fopen(path, "wb");
    if (file == NULL || fwrite(rows, 1u, sizeof rows, file) != sizeof rows) abort();
    fclose(file);
}

/* Synthetic command_list.bin matching christie_tables.command_list:
   flags=0 -> legacy 40-byte header, flags=1 -> 64-byte header with 6 localized
   "While running" UTF-16LE strings; 2 entries on page 0 ("Jab" sit=0x31,
   "Slide" sit=0x39). */
void write_command_list(const char *folder, uint8_t flags, bool bad_running_off)
{
    uint8_t blob[512];
    memset(blob, 0, sizeof blob);
    const uint32_t hdr = flags != 0u ? 64u : 40u;
    const uint32_t entry0 = hdr, entry1 = hdr + 48u;
    const uint32_t mv0_base = entry1 + 48u, mv0_last = mv0_base + 2u;
    const uint32_t mv1_base = mv0_base + 4u, mv1_last = mv1_base + 2u;
    uint32_t pos = mv1_base + 4u;
    const uint32_t title_off = pos;
    const uint16_t title[] = {'C', 'H', 'R', 'I', 'S', 'T', 'I', 'E', 0u};
    memcpy(blob + pos, title, sizeof title); pos += (uint32_t)sizeof title;
    const uint32_t en0_off = pos;
    const uint16_t en0[] = {'J', 'a', 'b', 0u};
    memcpy(blob + pos, en0, sizeof en0); pos += (uint32_t)sizeof en0;
    const uint32_t inp0_off = pos;
    const uint16_t inp0[] = {'6', 'F', 0u};
    memcpy(blob + pos, inp0, sizeof inp0); pos += (uint32_t)sizeof inp0;
    const uint32_t en1_off = pos;
    const uint16_t en1[] = {'S', 'l', 'i', 'd', 'e', 0u};
    memcpy(blob + pos, en1, sizeof en1); pos += (uint32_t)sizeof en1;
    const uint32_t inp1_off = pos;
    const uint16_t inp1[] = {'2', '_', 'K', 0u};
    memcpy(blob + pos, inp1, sizeof inp1); pos += (uint32_t)sizeof inp1;
    uint32_t run_offs[6] = {0};
    if (flags != 0u) {
        for (uint32_t lang = 0u; lang < 6u; ++lang) {
            run_offs[lang] = pos;
            const uint16_t txt[3] = {'R', (uint16_t)('0' + lang), 0u};
            memcpy(blob + pos, txt, sizeof txt);
            pos += (uint32_t)sizeof txt;
        }
        if (bad_running_off) run_offs[5] = 4u;
    }
    const uint32_t size = (pos + 3u) & ~3u;
    blob[0] = 2u; /* counts[0] = 2, pages 1..6 = 0 */
    blob[7] = flags;
    memcpy(blob + 8u, &entry0, 4u);
    memcpy(blob + 36u, &title_off, 4u);
    if (flags != 0u) memcpy(blob + 40u, run_offs, sizeof run_offs);
    const uint32_t sit0 = 0x31u, sit1 = 0x39u;
    memcpy(blob + entry0 + 0u, &en0_off, 4u);
    memcpy(blob + entry0 + 8u, &sit0, 4u);
    memcpy(blob + entry0 + 12u, &inp0_off, 4u);
    memcpy(blob + entry0 + 20u, &mv0_last, 4u);
    memcpy(blob + entry1 + 0u, &en1_off, 4u);
    memcpy(blob + entry1 + 8u, &sit1, 4u);
    memcpy(blob + entry1 + 12u, &inp1_off, 4u);
    memcpy(blob + entry1 + 20u, &mv1_last, 4u);
    const uint16_t seq0[2] = {0xffffu, 0x0141u};
    const uint16_t seq1[2] = {0xffffu, 0x0133u};
    memcpy(blob + mv0_base, seq0, sizeof seq0);
    memcpy(blob + mv1_base, seq1, sizeof seq1);
    char path[256];
    snprintf(path, sizeof path, "%s/command_list.bin", folder);
    FILE *file = fopen(path, "wb");
    if (file == NULL || fwrite(blob, 1u, size, file) != size) abort();
    fclose(file);
}

void write_subtitles(const char *folder, bool malformed)
{
    uint8_t blob[5794] = {0};
    for (uint32_t i = 0; i < 22u; ++i) {
        for (uint32_t lang = 0; lang < 6u; ++lang) {
            const uint32_t off = 22u * 28u + (6u * i + lang) * 4u;
            const uint16_t ch = (uint16_t)('A' + i + lang);
            memcpy(blob + 28u * i + 4u * lang, &off, 4u);
            memcpy(blob + off, &ch, 2u);
        }
        const uint32_t action = 0x10000u + i;
        memcpy(blob + 28u * i + 24u, &action, 4u);
    }
    const uint16_t spaced[] = {'X', '.', '@', '+', '3', '.', '@', '+', '3', '.', 0};
    const uint32_t offsets[] = {1200u, 1240u, 1240u};
    const unsigned rows[] = {8u, 9u, 19u};
    for (unsigned i = 0; i < 3u; ++i) {
        memcpy(blob + rows[i] * 28u + 4u, &offsets[i], 4u);
        memcpy(blob + offsets[i], spaced, sizeof spaced);
    }
    if (malformed) {
        const uint32_t bad = 0xfffffffeu;
        memcpy(blob + 28u * 21u + 20u, &bad, 4u);
    }
    char path[256];
    snprintf(path, sizeof path, "%s/subtitles.bin", folder);
    FILE *file = fopen(path, "wb");
    if (!file || fwrite(blob, 1u, sizeof blob, file) != sizeof blob) abort();
    fclose(file);
}

void write_win_cameras(const char *folder, bool malformed)
{
    uint8_t blob[9u * 80u];
    memset(blob, 0, sizeof blob);
    for (uint32_t i = 0u; i < 9u; ++i) {
        uint8_t *rec = blob + i * 80u;
        const int32_t p0 = 1820, y0 = -(int32_t)(1000u * i);
        const int32_t p1 = -2366, y1 = (int32_t)(500u * i);
        const float fov0 = 45.0f, d0 = 4.5f, fov1 = 25.0f, d1 = 1.5f;
        const int32_t dur = (malformed && i == 3u) ? 0 : (int32_t)(150u + 10u * i);
        memcpy(rec + 0u, &p0, 4u);
        memcpy(rec + 4u, &y0, 4u);
        memcpy(rec + 12u, &fov0, 4u);
        memcpy(rec + 16u, &d0, 4u);
        memcpy(rec + 36u, &p1, 4u);
        memcpy(rec + 40u, &y1, 4u);
        memcpy(rec + 48u, &fov1, 4u);
        memcpy(rec + 52u, &d1, 4u);
        memcpy(rec + 72u, &dur, 4u);
    }
    char path[256];
    snprintf(path, sizeof path, "%s/win_cameras.bin", folder);
    FILE *file = fopen(path, "wb");
    if (!file || fwrite(blob, 1u, sizeof blob, file) != sizeof blob) abort();
    fclose(file);
}

static const char *const gameplay[] = {"dummy.bin", "launches.bin", "poses.bin", "rumble.bin",
    "helena.bin", "helena.mot"};

void write_helena_bin(const char *folder, bool extended, uint32_t script_bytes, uint8_t s6_slot)
{
    const uint32_t hdr_bytes = 33u * 4u;
    const uint32_t s21_off = (hdr_bytes + 3u) & ~3u;
    const uint32_t s6_off = (s21_off + 0x2ceu * 4u + 15u) & ~15u;
    const uint32_t s6_rows = extended ? ((uint32_t)s6_slot + 2u) : 1u;
    const uint32_t s6_bytes = extended ? (s6_rows * 24u + 4u) : 24u;
    const uint32_t scr_off = (s6_off + s6_bytes + 3u) & ~3u;
    const uint32_t s0_off = (scr_off + script_bytes + 3u) & ~3u;
    const uint32_t moves = extended ? (0x1c1u + 5u) : (0x1c1u + 2u);
    const uint32_t s20_off = s0_off + (moves + 1u) * 8u;
    const uint32_t total = s20_off + moves * 12u;
    uint8_t *buf = (uint8_t *)calloc(1u, total);
    if (buf == NULL) abort();
    memcpy(buf + 0u, &s0_off, 4u);
    memcpy(buf + 6u * 4u, &s6_off, 4u);
    memcpy(buf + 20u * 4u, &s20_off, 4u);
    memcpy(buf + 21u * 4u, &s21_off, 4u);
    const uint32_t term = 0xffffffffu;
    if (extended) {
        const uint32_t dmg_off = s6_off + s6_rows * 24u;
        for (uint32_t k = 0u; k < s6_slot; ++k) {
            const uint32_t prior_off = dmg_off;
            memcpy(buf + s6_off + k * 24u + 8u, &prior_off, 4u);
        }
        memcpy(buf + s6_off + (uint32_t)s6_slot * 24u + 8u, &dmg_off, 4u);
        memcpy(buf + s6_off + ((uint32_t)s6_slot + 1u) * 24u + 8u, &term, 4u);
        buf[dmg_off] = 30u;
        buf[dmg_off + 1u] = 0xffu;
    } else {
        memcpy(buf + s6_off + 8u, &term, 4u);
    }
    const uint16_t end_op = 0xffffu;
    memcpy(buf + scr_off, &end_op, 2u);
    const uint16_t tag_mots[5] = {0x29au, 0x297u, 0x2cbu, 0x2ccu, 0x2cdu};
    for (uint32_t i = 0u; i < (extended ? 5u : 2u); ++i) {
        memcpy(buf + s0_off + (0x1c1u + i) * 8u, &tag_mots[i], 2u);
        memcpy(buf + s21_off + (uint32_t)tag_mots[i] * 4u, &scr_off, 4u);
    }
    if (extended) {
        buf[s0_off + 0x1c3u * 8u + 4u] = s6_slot;
        buf[s0_off + 0x1c4u * 8u + 4u] = s6_slot;
    }
    char path[256];
    snprintf(path, sizeof path, "%s/helena.bin", folder);
    FILE *file = fopen(path, "wb");
    if (file == NULL || fwrite(buf, 1u, total, file) != total) abort();
    fclose(file);
    free(buf);
}

void write_gameplay(const char *folder)
{
    uint8_t data[880] = {0};
    const unsigned sizes[] = {288u, 48u, 428u, 880u, 0u, 0x11d9c8u};
    for (unsigned i = 0; i < sizeof gameplay / sizeof *gameplay; ++i) {
        const uint64_t before = recomp_christie_digest();
        if (i == 4u) {
            write_helena_bin(folder, false, 16u, 0u);
            expect("digest includes gameplay file", before != recomp_christie_digest());
            continue;
        }
        char path[256];
        snprintf(path, sizeof path, "%s/%s", folder, gameplay[i]);
        FILE *file = fopen(path, "wb");
        memset(data, 0, sizeof data);
        if (i == 0u) {
            data[0] = 6u;
            data[6] = 68u;
            data[8] = 21u;
            data[12] = 'P';
        } else if (i == 1u) {
            for (unsigned k = 0; k < 4u; ++k) data[k * 12u] = (uint8_t)(51u + k);
        } else if (i == 2u) {
            data[2] = 0xd7u;
            const unsigned ends[] = {12u, 68u, 104u, 140u};
            for (unsigned j = 0; j < 4u; ++j) {
                data[ends[j]] = 0xffu;
                data[ends[j] + 2u] = data[ends[j] + 3u] = 0xffu;
            }
            data[144u + 9u * 20u + 12u] = 12u;
            data[344] = 2u;
            const uint16_t pairs[4][8] = {
                {HELENA, 0x1c1u, 0xe1u}, {CHRISTIE, 0xe1u, 0x1c1u},
                {HELENA, 0x1c2u, 0xe2u}, {CHRISTIE, 0xe2u, 0x1c2u}
            };
            memcpy(data + 364, pairs, sizeof pairs);
        } else if (i == 3u) {
            data[0] = 0x23u;
            data[1] = 1u;
            data[2] = 42u;
        }
        if (!file) abort();
        if (i == 5u) {
            fputs(gameplay[i], file);
            if (fseek(file, sizes[i] - 1u, SEEK_SET) || fputc(0, file) == EOF) abort();
        } else if (fwrite(data, 1u, sizes[i], file) != sizes[i]) abort();
        fclose(file);
        expect("digest includes gameplay file", before != recomp_christie_digest());
    }
}

void write_tag_patch_file(const char *folder, const char *name, const uint32_t mots[3])
{
    /* Header: 3 {mot, rec_off} pairs + {-1, 0} terminator (32 bytes), 4-byte channel data, 3 x 176-byte records. */
    uint8_t blob[32u + 4u + 3u * 176u];
    memset(blob, 0, sizeof blob);
    const uint32_t ch_off = 32u;
    for (uint32_t i = 0u; i < 3u; ++i) {
        const uint32_t rec_off = 36u + i * 176u;
        memcpy(blob + i * 8u, &mots[i], 4u);
        memcpy(blob + i * 8u + 4u, &rec_off, 4u);
        for (uint32_t ch = 0u; ch < 44u; ++ch)
            memcpy(blob + rec_off + ch * 4u, &ch_off, 4u);
    }
    const uint32_t end_mot = 0xffffffffu;
    memcpy(blob + 24u, &end_mot, 4u);
    char path[256];
    snprintf(path, sizeof path, "%s/%s", folder, name);
    FILE *file = fopen(path, "wb");
    if (file == NULL || fwrite(blob, 1u, sizeof blob, file) != sizeof blob) abort();
    fclose(file);
}

void write_pair_throws(const char *folder)
{
    static const uint32_t ch_mots[3] = {0x2bcu, 0x2bdu, 0x2beu};
    static const uint32_t hc_mots[3] = {0x2cbu, 0x2ccu, 0x2cdu};
    write_tag_patch_file(folder, "tag_ch.mot", ch_mots);
    write_tag_patch_file(folder, "tag_hc.mot", hc_mots);
    /* Upgrade helena.bin to extended layout (tag poses + Christie pair throw). */
    write_helena_bin(folder, true, 16u, 0u);
    /* Synthetic helena_cameras.bin: 1 row (move 0x1c3, mode 3, script 0), 1 script, 4 streams. */
    char path[256];
    uint8_t blob[256];
    uint32_t at = 0u;
    const uint32_t hdr[6] = {1u, 1u, 1u, 1u, 1u, 1u};
    memcpy(blob + at, hdr, sizeof hdr); at += (uint32_t)sizeof hdr;
    uint8_t row[20] = {0};
    row[2] = 0xc3u; row[3] = 0x01u;
    row[8] = 0xffu; row[9] = 0xffu; row[10] = 0xffu; row[11] = 0xffu; row[12] = 3u;
    memcpy(blob + at, row, sizeof row); at += (uint32_t)sizeof row;
    const uint32_t scr0[] = {
        0x3000du, 0u, 0u, 0x3000du, 1u, 0u, 0x3000du, 2u, 0u, 0x3000du, 3u, 0u, 0x10014u,
    };
    const uint32_t st[] = {0x10009u, 0x10009u, 0x10009u, 0x10009u};
    const uint32_t offs[5] = {
        0u, (uint32_t)sizeof scr0, (uint32_t)sizeof scr0 + 4u,
        (uint32_t)sizeof scr0 + 8u, (uint32_t)sizeof scr0 + 12u,
    };
    memcpy(blob + at, offs, sizeof offs); at += (uint32_t)sizeof offs;
    memcpy(blob + at, scr0, sizeof scr0); at += (uint32_t)sizeof scr0;
    memcpy(blob + at, st, sizeof st); at += (uint32_t)sizeof st;
    snprintf(path, sizeof path, "%s/helena_cameras.bin", folder);
    FILE *file = fopen(path, "wb");
    if (file == NULL || fwrite(blob, 1u, at, file) != at) abort();
    fclose(file);
}

static void remove_files(const char *folder)
{
    char links[256];
    for (unsigned i = 0; i < sizeof gameplay / sizeof *gameplay; ++i) {
        snprintf(links, sizeof links, "%s/%s", folder, gameplay[i]);
        remove(links);
    }
    snprintf(links, sizeof links, "%s/tag_ch.mot", folder);
    remove(links);
    snprintf(links, sizeof links, "%s/tag_hc.mot", folder);
    remove(links);
    snprintf(links, sizeof links, "%s/helena_cameras.bin", folder);
    remove(links);
    snprintf(links, sizeof links, "%s/links.bin", folder);
    remove(links);
    snprintf(links, sizeof links, "%s/edges.bin", folder);
    remove(links);
    snprintf(links, sizeof links, "%s/subtitles.bin", folder);
    remove(links);
    snprintf(links, sizeof links, "%s/win_cameras.bin", folder);
    remove(links);
    snprintf(links, sizeof links, "%s/command_list.bin", folder);
    remove(links);
    snprintf(links, sizeof links, "%s/collisions.bin", folder);
    remove(links);
    snprintf(links, sizeof links, "%s/voice.afs", folder);
    remove(links);
    snprintf(links, sizeof links, "%s/cameras.bin", folder);
    remove(links);
    snprintf(links, sizeof links, "%s/throw_cameras.bin", folder);
    remove(links);
    for (unsigned set = 0u; set < 2u; ++set) {
        char path[256];
        snprintf(path, sizeof path, "%s/face%u.argb", folder, set);
        remove(path);
    }
    for (unsigned i = 0u; i < FILES; ++i) {
        char path[256];
        snprintf(path, sizeof path, "%s/%s", folder, files[i]);
        remove(path);
    }
    remove_folder(folder);
}

static void test_random_restores(void)
{
    const uint8_t savedRow15 = *b(GRID + 15u * 20u);
    const uint8_t savedRow16 = *b(GRID + 16u * 20u);
    *b(GRID + 15u * 20u) = 0xffu;
    *b(GRID + 16u * 20u) = CHRISTIE;
    *b(CHARACTER_CURSOR + KASUMI) = 0u;
    recomp_christie_set_enabled(true);

    const uint32_t modes[] = {TIME_ATTACK, SURVIVAL, TAG_BATTLE, TEAM, VERSUS, SPARRING, 8u, 0x12u};
    for (unsigned m = 0u; m < sizeof modes / sizeof modes[0]; ++m) {
        *u(0x00df57b4u) = modes[m];
        call(0x0011e640u, 1u, modes[m], 0u, 0u);
        expect("restore grid stays 2x8 with Christie", *u(CURSOR_COUNT) == 16u &&
            *b(CURSOR_GRID_ROW + 15u) == 16u);
        uint8_t *record = b(RECORD);
        memset(record, 0, 0x40u);
        record[0x18] = 0u;
        record[0x17] = 1u;
        record[0x12] = 0x43u;
        record[0x13] = 7u;
        record[0x14] = 3u;
        memset(b(PICKS), 0, 14u);
        memset(b(RANDOM_FLAGS), 0, 14u);
        memset(b(PICK_COSTUMES), 0, 14u);
        *b(PICKS) = KASUMI;
        *b(PICK_COSTUMES) = 4u;
        *b(RANDOM_FLAGS) = 1u;
        call(0x001207f0u, 1u, 0u, 0u, 0u);
        expect("restore random uses the resolved fighter and costume",
            record[0x12] == KASUMI && record[0x14] == 0u && record[0x13] == 4u &&
            *b(PICKS) == KASUMI && *b(RANDOM_FLAGS) == 0u && *u(RECORD + 0x38u) == 4u);
    }

    /* Online restore uses the same resolved pick and leaves state 5. */
    *u(0x00df57b4u) = 0x12u;
    call(0x0011e640u, 1u, 0x12u, 0u, 0u);
    uint8_t *record = b(RECORD);
    memset(record, 0, 0x40u);
    record[0x18] = 0u;
    record[0x17] = 1u;
    record[0x12] = 0x43u;
    record[0x13] = 9u;
    *b(PICKS) = KASUMI;
    *b(PICK_COSTUMES) = 2u;
    *b(RANDOM_FLAGS) = 1u;
    call(0x00121080u, 1u, 0u, 0u, 0u);
    expect("online restore random uses the resolved fighter and costume",
        record[0x12] == KASUMI && record[0x14] == 0u && record[0x13] == 2u &&
        *b(PICKS) == KASUMI && *b(RANDOM_FLAGS) == 0u && *u(RECORD + 0x38u) == 5u);

    /* A Random draw that really resolved to Christie keeps her and her costume. */
    *u(0x00df57b4u) = VERSUS;
    call(0x0011e640u, 1u, VERSUS, 0u, 0u);
    memset(record, 0, 0x40u);
    record[0x18] = 0u;
    record[0x17] = 1u;
    record[0x12] = 0x43u;
    record[0x13] = 9u;
    *b(PICKS) = CHRISTIE;
    *b(PICK_COSTUMES) = 3u;
    *b(RANDOM_FLAGS) = 1u;
    call(0x001207f0u, 1u, 0u, 0u, 0u);
    expect("resolved Christie random restores her own costume",
        record[0x12] == CHRISTIE && record[0x14] == 15u && record[0x13] == 3u &&
        *b(PICKS) == CHRISTIE && *b(RANDOM_FLAGS) == 0u);

    /* An unresolved offline Random falls back to the record's pre-shortcut pick. */
    *u(0x00df57b4u) = VERSUS;
    call(0x0011e640u, 1u, VERSUS, 0u, 0u);
    memset(record, 0, 0x40u);
    record[0x18] = 0u;
    record[0x17] = 1u;
    record[0x12] = KASUMI;
    record[0x13] = 5u;
    record[0x14] = 0u;
    *b(PICKS) = 0xffu;
    *b(PICK_COSTUMES) = 0u;
    *b(RANDOM_FLAGS) = 1u;
    call(0x001207f0u, 1u, 0u, 0u, 0u);
    expect("unresolved offline restore keeps pre-shortcut fighter",
        record[0x12] == KASUMI && record[0x14] == 0u && record[0x13] == 5u &&
        *b(PICKS) == KASUMI && *b(RANDOM_FLAGS) == 0u);

    /* With Christie disabled the stock Random cursor remains, untouched. */
    recomp_christie_set_enabled(false);
    call(0x0011e640u, 1u, VERSUS, 0u, 0u);
    expect("disabled grid keeps the stock random cursor", *b(CURSOR_GRID_ROW + 15u) == 15u);
    memset(record, 0, 0x40u);
    record[0x18] = 0u;
    record[0x17] = 1u;
    *b(PICKS) = KASUMI;
    *b(PICK_COSTUMES) = 4u;
    *b(RANDOM_FLAGS) = 1u;
    call(0x001207f0u, 1u, 0u, 0u, 0u);
    expect("disabled restore keeps retail random state",
        record[0x12] == 0xffu && record[0x14] == 15u && *b(PICKS) == 0xffu && *b(RANDOM_FLAGS) == 1u);

    /* Cancelling a confirmed Random pick returns to the pre-shortcut record. */
    recomp_christie_set_enabled(true);
    call(0x0011e640u, 1u, VERSUS, 0u, 0u);
    memset(record, 0, 0x40u);
    record[0x18] = 0u;
    record[0x17] = 1u;
    record[0x12] = KASUMI;
    record[0x13] = 3u;
    record[0x14] = 0u;
    record[0] = 5u;
    record[15] = 9u;
    record[0x31] = 1u;
    *b(PICKS) = 0xffu;
    *b(PICK_COSTUMES) = 0u;
    *b(SELECT_PANEL_STATE_BASE + SELECT_PANEL_RANDOM) = 1u;
    *b(SELECT_PANEL_STATE_BASE + SELECT_PANEL_PREVIEW_ACTIVE) = 0u;
    *b(SELECT_PREVIEW_VISIBLE_BASE) = 0u;
    pick_slot = 0u;
    const uint32_t savedEsp = recomp_runtime.registers.esp;
    recomp_runtime.registers.esp = STACK;
    *u(STACK) = 0xdeadbeefu;
    const bool cancelledRandom = recomp_christie_cancel_confirmation(RECORD, stub_cancel_original);
    recomp_runtime.registers.esp = savedEsp;
    expect("cancelled random restores the pre-shortcut record",
        cancelledRandom &&
        record[0x12] == KASUMI && record[0x14] == 0u && record[0x13] == 3u &&
        record[0] == 5u && record[15] == 9u && record[0x31] == 0u &&
        record[0x38] == 0u && record[0x17] == 0u &&
        *b(SELECT_PANEL_STATE_BASE + SELECT_PANEL_RANDOM) == 0u &&
        *b(SELECT_PANEL_STATE_BASE + SELECT_PANEL_PREVIEW_ACTIVE) == 1u &&
        *b(SELECT_PREVIEW_VISIBLE_BASE) == 1u);

    /* A cancelled concrete pick still keeps the guest confirmation undo. */
    memset(record, 0, 0x40u);
    record[0x18] = 0u;
    record[0x17] = 1u;
    record[0x12] = 0xffu;
    record[0x13] = 9u;
    record[0x14] = 5u;
    record[0] = 7u;
    *b(PICKS) = KASUMI;
    *b(PICK_COSTUMES) = 6u;
    recomp_runtime.registers.esp = STACK;
    *u(STACK) = 0xdeadbeefu;
    const bool cancelledConcrete = recomp_christie_cancel_confirmation(RECORD, stub_cancel_original);
    recomp_runtime.registers.esp = savedEsp;
    expect("cancelled concrete pick keeps the guest undo",
        !cancelledConcrete &&
        record[0x12] == KASUMI && record[0x14] == 0u && record[0x13] == 6u &&
        record[0x38] == 0u && record[0x17] == 0u);

    /* Multi-pick (Tag/Team): confirming Pick 1 via LT Random while hovering Fighter A,
       then moving cursor to Fighter B for Pick 2 and cancelling Pick 1 restores Fighter A. */
    *u(0x00df57b4u) = TAG_BATTLE;
    *b(TAG_MATCH) = 1u;
    call(0x0011e640u, 1u, TAG_BATTLE, 0u, 0u);
    memset(record, 0, 0x40u);
    memset(b(PICKS), 0, 14u);
    memset(b(PICK_COSTUMES), 0, 14u);
    record[0x18] = 0u;
    record[0x17] = 0u;
    record[0x12] = KASUMI;
    record[0x13] = 3u;
    record[0x14] = 0u;
    record[0] = 5u;
    *b(0x008a56dcu) = 1u;
    *b(0x006e2264u + 1u * 8u) = 2u;
    *u(0x0087d268u + 2u * 0x30u) = 0x4000u;
    stub_online = false;
    stub_confirm_ret = 1u;
    stub_confirm_increment_picks = true;
    stub_confirm_next_pick_slot = 2u;
    pick_slot = 0u;
    call(0x00123760u, 2u, 0x00df5698u, RECORD, 0u);
    stub_confirm_increment_picks = false;
    stub_confirm_next_pick_slot = 0xffu;
    *u(0x0087d268u + 2u * 0x30u) = 0u;
    /* Move cursor to Fighter B for Pick 2 before cancelling Pick 1. */
    record[0x12] = *b(GRID + 3u * 20u);
    record[0x13] = 7u;
    record[0x14] = 3u;
    record[0] = 1u;
    record[3] = 2u;
    pick_slot = 0u;
    recomp_runtime.registers.esp = STACK;
    *u(STACK) = 0xdeadbeefu;
    const bool cancelledTagPick1 = recomp_christie_cancel_confirmation(RECORD, stub_cancel_original);
    recomp_runtime.registers.esp = savedEsp;
    expect("multi-pick cancel random restores pre-random fighter instead of pick 2 hover",
        cancelledTagPick1 &&
        record[0x17] == 0u && record[0x12] == KASUMI && record[0x14] == 0u &&
        record[0x13] == 3u && record[0] == 5u &&
        *b(SELECT_PANEL_STATE_BASE + SELECT_PANEL_RANDOM) == 0u &&
        *b(SELECT_PANEL_STATE_BASE + SELECT_PANEL_PREVIEW_ACTIVE) == 1u &&
        *b(SELECT_PREVIEW_VISIBLE_BASE) == 1u);
    *b(TAG_MATCH) = 0u;

    *b(GRID + 15u * 20u) = savedRow15;
    *b(GRID + 16u * 20u) = savedRow16;
    *u(0x00df57b4u) = VERSUS;
    call(0x0011e640u, 1u, VERSUS, 0u, 0u);
    pick_slot = 0u;
}

/* RANDOM away from the last cell, so Christie takes an extra cursor 16, past the
   16 group bytes the shortcut copies. */
static void test_random_extra_slot(void)
{
    const uint8_t saved_row14 = *b(GRID + 14u * 20u);
    *b(GRID + 14u * 20u) = 0xffu;
    *u(0x00df57b4u) = VERSUS;
    recomp_christie_set_enabled(true);
    call(0x0011e640u, 1u, VERSUS, 0u, 0u);
    memset(b(RECORD), 0, 0x40u);
    *b(RECORD + 0x14u) = 16u;
    *b(RECORD + 0x12u) = CHRISTIE;
    *b(RECORD + 16u) = 1u;
    *b(0x008a56dcu) = 1u;
    *b(0x006e2264u + 1u * 8u) = 2u;
    *u(0x0087d268u + 2u * 0x30u) = 0x4000u; /* LT */
    stub_online = false;
    stub_confirm_calls = 0u;
    stub_confirm_ret = 1u;
    stub_confirm_writes_group = true;
    pick_slot = 0u;
    call(0x00123760u, 2u, 0x00df5698u, RECORD, 0u);
    stub_confirm_writes_group = false;
    *u(0x0087d268u + 2u * 0x30u) = 0u;
    expect("random from her extra slot restores its group byte",
        *u(CURSOR_COUNT) == 17u && stub_confirm_calls == 1u && stub_confirm_char == 0xffu &&
        *b(CURSOR_GRID_ROW + 16u) == 16u && *b(RECORD + 0x14u) == 16u &&
        *b(RECORD + 0x12u) == CHRISTIE && *b(RECORD + 16u) == 1u);
    *b(GRID + 14u * 20u) = saved_row14;
    call(0x0011e640u, 1u, VERSUS, 0u, 0u);
}

static void test_random_shortcut(void)
{
    /* Retail 2x8 grid: row 15 is RANDOM (0xff). */
    const uint8_t saved_row15 = *b(GRID + 15u * 20u);
    *b(GRID + 15u * 20u) = 0xffu;
    *u(0x00df57b4u) = VERSUS;
    recomp_christie_set_random_hint_hook(test_hint_hook);

    /* Without Christie, RANDOM stays in slot 15 (keeps 2x8) and LT still triggers Random. */
    recomp_christie_set_enabled(false);
    call(0x0011e640u, 1u, VERSUS, 0u, 0u);
    expect("retail 2x8 keeps random slot", *u(CURSOR_COUNT) == 16u && *b(CURSOR_GRID_ROW + 15u) == 15u);

    uint8_t *cursor = b(RECORD + 0x14u);
    *cursor = 3u;
    *b(RECORD + 0x12u) = 0x43u;
    *b(RECORD + 0x13u) = 2u;
    *b(RECORD + 3u) = 2u;
    *b(RECORD + 0x18u) = 0u;
    *u(RECORD + 0x20u) = 0u;
    *u(RECORD + 0x38u) = 0u;
    *b(0x008a56dcu) = 1u; /* side 0 -> pad slot 1 */
    *b(0x006e2264u + 1u * 8u) = 2u; /* pad slot 1 -> physical pad 2 */
    *u(0x0087d268u + 2u * 0x30u) = 0x4000u; /* LT */
    stub_confirm_calls = stub_sfx_calls = 0u;
    stub_confirm_ret = 1u;
    stub_hint_seen = stub_hint_value = false;
    stub_online = false;
    call(0x00123760u, 2u, 0x00df5698u, RECORD, 0u);
    expect("LT confirms random without christie", stub_confirm_calls == 1u && stub_confirm_slot == 1u &&
        stub_confirm_col == 0u && stub_confirm_char == 0xffu &&
        stub_sfx_calls == 1u && stub_sfx == 0x24u &&
        *b(CURSOR_GRID_ROW + 3u) == 3u && *cursor == 3u &&
        *b(RECORD + 0x12u) == 0x43u && *b(RECORD + 0x13u) == 2u && *b(RECORD + 3u) == 2u &&
        *u(RECORD + 0x20u) == 1u && stub_hint_seen && stub_hint_value);

    /* Failure plays SFX 0x29 and leaves the hovered preview visible. */
    *u(RECORD + 0x20u) = 0u;
    pick_slot = 0u;
    *b(SELECT_PREVIEW_VISIBLE_BASE) = 1u;
    *b(SELECT_PANEL_STATE_BASE + SELECT_PANEL_PREVIEW_ACTIVE) = 1u;
    *b(SELECT_PANEL_STATE_BASE + SELECT_PANEL_RANDOM) = 0u;
    *b(RECORD + RECORD_RANDOM_HIDDEN) = 0u;
    stub_confirm_ret = 0u;
    stub_confirm_calls = stub_sfx_calls = 0u;
    call(0x00123760u, 2u, 0x00df5698u, RECORD, 0u);
    expect("LT fail plays 0x29 and keeps preview", stub_confirm_calls == 1u && stub_sfx == 0x29u &&
        *b(SELECT_PREVIEW_VISIBLE_BASE) == 1u &&
        *b(SELECT_PANEL_STATE_BASE + SELECT_PANEL_PREVIEW_ACTIVE) == 1u &&
        *b(SELECT_PANEL_STATE_BASE + SELECT_PANEL_RANDOM) == 0u &&
        *b(RECORD + RECORD_RANDOM_HIDDEN) == 0u);
    stub_confirm_ret = 1u;
    *u(RECORD + 0x20u) = 0u;
    *u(0x0087d268u + 2u * 0x30u) = 0x2000u | 0x1000u;
    stub_confirm_calls = 0u;
    call(0x00123760u, 2u, 0x00df5698u, RECORD, 0u);
    expect("LB and RB do not trigger random", stub_confirm_calls == 0u);

    /* Confirming Random via LT hides the pre-confirm preview slot and marks panel
       state random across Time Attack (solo/tag), Tag Battle, Survival (solo/tag),
       Versus, and Sparring. */
    static const struct {
        const char *name;
        uint32_t mode;
        uint8_t tag;
        uint32_t start_slot;
        uint32_t next_slot;
        bool confirm_hides;
    } preview_cases[] = {
        {"time attack solo", TIME_ATTACK, 0u, 0u, 0xffu, false},
        {"time attack tag pick 1", TIME_ATTACK, 1u, 0u, 2u, false},
        {"time attack tag pick 2", TIME_ATTACK, 1u, 2u, 0xffu, false},
        {"tag battle pick 1", TAG_BATTLE, 1u, 0u, 2u, false},
        {"tag battle pick 2", TAG_BATTLE, 1u, 2u, 0xffu, false},
        {"survival solo", SURVIVAL, 0u, 0u, 0xffu, false},
        {"survival tag pick 1", SURVIVAL, 1u, 0u, 2u, false},
        {"survival tag pick 2", SURVIVAL, 1u, 2u, 0xffu, false},
        {"versus", VERSUS, 0u, 1u, 0xffu, false},
        {"sparring pick 1", SPARRING, 0u, 0u, 1u, true},
        {"sparring pick 2", SPARRING, 0u, 1u, 0xffu, false},
    };
    *u(0x0087d268u + 2u * 0x30u) = 0x4000u;
    for (unsigned i = 0u; i < sizeof preview_cases / sizeof preview_cases[0]; ++i) {
        const uint32_t slot = preview_cases[i].start_slot;
        const uint32_t other = slot ^ 2u;
        *u(0x00df57b4u) = preview_cases[i].mode;
        *b(TAG_MATCH) = preview_cases[i].tag;
        call(0x0011e640u, 1u, preview_cases[i].mode, 0u, 0u);
        *u(RECORD + 0x20u) = 0u;
        *u(RECORD + 0x38u) = 0u;
        pick_slot = slot;
        stub_confirm_next_pick_slot = preview_cases[i].next_slot;
        stub_confirm_hides_preview = preview_cases[i].confirm_hides;
        *b(SELECT_PREVIEW_VISIBLE_BASE + slot * SELECT_PREVIEW_STRIDE) = 1u;
        *b(SELECT_PREVIEW_VISIBLE_BASE + other * SELECT_PREVIEW_STRIDE) = 1u;
        *b(SELECT_PANEL_STATE_BASE + slot * SELECT_PANEL_STATE_STRIDE + SELECT_PANEL_PREVIEW_ACTIVE) = 1u;
        *b(SELECT_PANEL_STATE_BASE + slot * SELECT_PANEL_STATE_STRIDE + SELECT_PANEL_RANDOM) = 0u;
        *b(SELECT_PANEL_STATE_BASE + other * SELECT_PANEL_STATE_STRIDE + SELECT_PANEL_PREVIEW_ACTIVE) = 1u;
        *b(SELECT_PANEL_STATE_BASE + other * SELECT_PANEL_STATE_STRIDE + SELECT_PANEL_RANDOM) = 0u;
        *b(RECORD + RECORD_RANDOM_HIDDEN) = 0u;
        stub_confirm_calls = 0u;
        call(0x00123760u, 2u, 0x00df5698u, RECORD, 0u);
        char label[96];
        snprintf(label, sizeof label, "LT hides preview in %s", preview_cases[i].name);
        expect(label, stub_confirm_calls == 1u &&
            *b(SELECT_PREVIEW_VISIBLE_BASE + slot * SELECT_PREVIEW_STRIDE) == 0u &&
            *b(SELECT_PANEL_STATE_BASE + slot * SELECT_PANEL_STATE_STRIDE + SELECT_PANEL_PREVIEW_ACTIVE) == 0u &&
            *b(SELECT_PANEL_STATE_BASE + slot * SELECT_PANEL_STATE_STRIDE + SELECT_PANEL_RANDOM) == 1u &&
            *b(RECORD + RECORD_RANDOM_HIDDEN) == 1u &&
            *b(SELECT_PREVIEW_VISIBLE_BASE + other * SELECT_PREVIEW_STRIDE) == 1u &&
            *b(SELECT_PANEL_STATE_BASE + other * SELECT_PANEL_STATE_STRIDE + SELECT_PANEL_PREVIEW_ACTIVE) == 1u &&
            *b(SELECT_PANEL_STATE_BASE + other * SELECT_PANEL_STATE_STRIDE + SELECT_PANEL_RANDOM) == 0u);
    }
    stub_confirm_calls = 0u;
    stub_confirm_next_pick_slot = 0xffu;
    stub_confirm_hides_preview = false;
    *b(TAG_MATCH) = 0u;
    *u(0x00df57b4u) = VERSUS;
    pick_slot = 0u;

    /* Ignored while in costume list (+0x38 != 0) or cooldown (+0x20 > 0);
       neither emits false so a second active player's pill does not flicker. */
    *u(0x0087d268u + 2u * 0x30u) = 0x4000u;
    *u(RECORD + 0x38u) = 1u;
    stub_hint_seen = stub_hint_value = false;
    call(0x00123760u, 2u, 0x00df5698u, RECORD, 0u);
    expect("costume list suppresses random without clearing hint", stub_confirm_calls == 0u && !stub_hint_seen);
    *u(RECORD + 0x38u) = 0u;
    *u(RECORD + 0x20u) = 1u;
    stub_hint_seen = stub_hint_value = false;
    call(0x00123760u, 2u, 0x00df5698u, RECORD, 0u);
    expect("cooldown suppresses random without clearing hint", stub_confirm_calls == 0u && !stub_hint_seen);
    /* Two-record frame: active record publishes true; a following cooldown record leaves it true. */
    *u(RECORD + 0x20u) = 0u;
    *u(0x0087d268u + 2u * 0x30u) = 0u;
    stub_hint_seen = stub_hint_value = false;
    call(0x00123760u, 2u, 0x00df5698u, RECORD, 0u);
    *u(RECORD + 0x20u) = 1u;
    call(0x00123760u, 2u, 0x00df5698u, RECORD, 0u);
    expect("two-player frame keeps hint visible", stub_hint_seen && stub_hint_value);
    *u(RECORD + 0x20u) = 0u;

    /* With Christie enabled: she replaces RANDOM directly on row 2 (2x8, no 3rd row, no legend drop).
       Extended costume-mod tables stay intact across Versus/Survival grid rebuilds, LT Random, and random rolls. */
    uint32_t *const mod_files_row = u(FILE_LISTS + CHRISTIE * 8u);
    const uint32_t saved_mod_lists = mod_files_row[0], saved_mod_pairs = mod_files_row[1];
    const uint32_t saved_mod_ids = *u(COSTUME_IDS + CHRISTIE * 4u), saved_mod_widths = *u(ROW_SIZES + CHRISTIE * 4u);
    const uint8_t saved_mod_total = *b(COSTUME_TOTAL + CHRISTIE), saved_mod_rows = *b(COSTUME_ROWS + CHRISTIE);
    recomp_christie_set_enabled(true);
    *b(COSTUME_TOTAL + CHRISTIE) = 7u;
    *u(COSTUME_IDS + CHRISTIE * 4u) = BUFFER;
    *u(ROW_SIZES + CHRISTIE * 4u) = BUFFER + 4u;
    mod_files_row[1] = BUFFER + 8u;
    call(0x0011e640u, 1u, VERSUS, 0u, 0u);
    expect("christie replaces random on 2x8", *u(CURSOR_COUNT) == 16u &&
        *b(CURSOR_GRID_ROW + 15u) == 16u && *b(CHARACTER_CURSOR + CHRISTIE) == 15u);
    stub_confirm_calls = 0u;
    *u(0x0087d268u + 2u * 0x30u) = 0x4000u;
    call(0x00123760u, 2u, 0x00df5698u, RECORD, 0u);
    call(0x00137530u, 0u, 0u, 0u, 0u);
    call(0x0011e640u, 1u, SURVIVAL, 0u, 0u);
    expect("random and survival preserve christie mod tables",
        stub_confirm_calls == 1u && *b(COSTUME_ROWS + CHRISTIE) == 2u &&
        *b(COSTUME_TOTAL + CHRISTIE) == 7u && *u(COSTUME_IDS + CHRISTIE * 4u) == BUFFER &&
        *u(ROW_SIZES + CHRISTIE * 4u) == BUFFER + 4u && mod_files_row[1] == BUFFER + 8u &&
        call(0x0011e410u, 2u, CHRISTIE, 0u, 0u) == 2u &&
        call(0x0011ed40u, 2u, CHRISTIE, 0u, 0u) == 2u);
    *u(0x00df57b4u) = VERSUS;
    *u(RECORD + 0x20u) = 0u;
    *u(0x0087d268u + 2u * 0x30u) = 0u;
    call(0x0011e640u, 1u, VERSUS, 0u, 0u);
    mod_files_row[0] = saved_mod_lists;
    mod_files_row[1] = saved_mod_pairs;
    *u(COSTUME_IDS + CHRISTIE * 4u) = saved_mod_ids;
    *u(ROW_SIZES + CHRISTIE * 4u) = saved_mod_widths;
    *b(COSTUME_TOTAL + CHRISTIE) = saved_mod_total;
    *b(COSTUME_ROWS + CHRISTIE) = saved_mod_rows;
    *u(0x00e65a84u) = 480u;
    *u(0x0067b4b0u) = 2u;
    *u(0x00df5e08u) = 0x00442190u;
    *b(0x00df5dd8u) = 3u;
    *u(0x00442190u + 3u * 0x20u + 4u) = 0x0013c9b0u;
    call(0x000a0b70u, 0u, 0u, 0u, 0u);
    expect("2x8 keeps retail legend height", *u(0x00e65a84u) == 480u);

    /* Online lockstep uses sub_001304F0 pad slot and restores hovered fighter for nested 0x137750. */
    stub_online = true;
    stub_online_slot = 1u;
    *u(0x0087d268u + 1u * 0x30u) = 0x4000u;
    *u(0x0087d268u + 2u * 0x30u) = 0u;
    stub_confirm_calls = 0u;
    stub_confirm_calls_random_online = true;
    stub_random_online_seen_char = 0u;
    call(0x00123760u, 2u, 0x00df5698u, RECORD, 0u);
    expect("online LT confirms random uniformly", stub_confirm_calls == 1u && stub_confirm_slot == 1u &&
        stub_confirm_char == 0xffu && stub_random_online_count == 16u &&
        stub_random_online_seen_char == *b(GRID + 3u * 20u) &&
        *b(CURSOR_GRID_ROW + 3u) == 3u);
    stub_confirm_calls_random_online = false;
    stub_online = false;

    /* Booster mode (0x15) and Story mode (0, no RANDOM row): no Random shortcut and no hint publish. */
    *u(0x00df57b4u) = 0x15u;
    call(0x0011e640u, 1u, 0x15u, 0u, 0u);
    *u(0x0087d268u + 2u * 0x30u) = 0x4000u;
    stub_confirm_calls = 0u;
    stub_hint_seen = stub_hint_value = false;
    call(0x00123760u, 2u, 0x00df5698u, RECORD, 0u);
    expect("booster mode disables random shortcut and hint", stub_confirm_calls == 0u && !stub_hint_seen);
    *u(0x00df57b4u) = 0u;
    *b(GRID + 15u * 20u) = 0x4fu; /* Story grid omits RANDOM */
    call(0x0011e640u, 1u, 0u, 0u, 0u);
    stub_confirm_calls = 0u;
    stub_hint_seen = stub_hint_value = false;
    call(0x00123760u, 2u, 0x00df5698u, RECORD, 0u);
    expect("story disables random shortcut and hint", stub_confirm_calls == 0u && !stub_hint_seen);
    *b(GRID + 15u * 20u) = 0xffu;

    /* Sparring without dummy.bin on 2x8: dummy cannot stay on or land on cursor 15,
       stepping cleanly in the direction of travel in a single move call, and both
       0x137530 and 0x137750 exclude Christie then restore *count == 16. */
    *u(0x00df57b4u) = SPARRING;
    call(0x0011e640u, 1u, SPARRING, 0u, 0u);
    expect("sparring 2x8 without dummy", *u(CURSOR_COUNT) == 16u &&
        *b(CURSOR_GRID_ROW + 15u) == 16u && *b(CHARACTER_CURSOR + CHRISTIE) == 15u);
    *u(0x0087d268u + 2u * 0x30u) = 0u;
    *u(RECORD + 0x20u) = 0u;
    *u(RECORD + 0x38u) = 0u;
    *cursor = 15u;
    pad = 0; pad_x = 0;
    pick_slot = 1u;
    *b(SIDE_IN_USE) = 1u;
    call(0x00123760u, 2u, 0x00df5698u, RECORD, 0u);
    expect("sparring 2x8 dummy leaves cursor 15", *cursor == 0u && shown_character == KASUMI);
    /* Right from 14 wraps past 15 to 8 in one step. */
    *cursor = 14u; pad = 0; pad_x = 1; changes = 0u;
    call(0x00123760u, 2u, 0x00df5698u, RECORD, 0u);
    expect("sparring 2x8 dummy right from 14 wraps to 8", *cursor == 8u && changes == 1u);
    /* Left from 8 wraps past 15 to 14 in one step. */
    *cursor = 8u; pad = 0; pad_x = -1; changes = 0u;
    call(0x00123760u, 2u, 0x00df5698u, RECORD, 0u);
    expect("sparring 2x8 dummy left from 8 wraps to 14", *cursor == 14u && changes == 1u);
    /* Down from 7 stays on 7 in one step. */
    *cursor = 7u; pad = 1; pad_x = 0; changes = 0u;
    call(0x00123760u, 2u, 0x00df5698u, RECORD, 0u);
    expect("sparring 2x8 dummy down from 7 stays on 7", *cursor == 7u && changes == 1u);
    /* Inside costume list (+0x38 != 0) at cursor 14, Right does not pre-step cursor. */
    *u(RECORD + 0x38u) = 1u;
    *cursor = 14u; pad = 0; pad_x = 1;
    call(0x00123760u, 2u, 0x00df5698u, RECORD, 0u);
    expect("sparring 2x8 costume list skips cursor pre-step", *cursor == 15u);
    *u(RECORD + 0x38u) = 0u;
    pad = 0; pad_x = 0;
    random_count = 0u;
    stub_random_online_count = 0u;
    call(0x00137530u, 0u, 0u, 0u, 0u);
    call(0x00137750u, 0u, 0u, 0u, 0u);
    expect("sparring 2x8 random rolls exclude her", random_count == 15u &&
        stub_random_online_count == 15u && *u(CURSOR_COUNT) == 16u &&
        *b(CURSOR_GRID_ROW + 15u) == 16u);

    recomp_christie_set_random_hint_hook(NULL);
    *b(GRID + 15u * 20u) = saved_row15;
    *u(0x0087d268u + 1u * 0x30u) = 0u;
    *u(0x0087d268u + 2u * 0x30u) = 0u;
    *u(0x00df57b4u) = VERSUS;
    pick_slot = 0u;
}

int main(void)
{
    char folder[64];
    snprintf(folder, sizeof folder, "christie_test_files_%lu", test_pid());
    remove_files(folder);
    recomp_fast_ram = calloc(1u, RECOMP_XBOX_RAM_SIZE);
    if (recomp_fast_ram == NULL) return 2;
    recomp_runtime.registers.esp = STACK;
    for (unsigned i = 0u; i < 20u; ++i) *b(GRID + i * 20u) = (uint8_t)(i == 16u ? CHRISTIE : i == 0u ? KASUMI : 0x40u + i);
    *b(CHARACTER_ICON + CHRISTIE) = 0xfeu;
    *b(ICON_CHARACTER) = 0u;
    u(FILE_LISTS + KASUMI * 8u)[0] = 0x00693420u;
    u(FILE_LISTS + KASUMI * 8u)[1] = 0x00693718u;
    *b(SIDE_IN_USE) = 1u;
    *u(PLAYERS) = PLAYER;
    *u(PLAYERS + 4u) = PLAYER + 0x100u;
    *u(PREVIEW_CAMERA + 4u * HELENA) = 0x1e2u;
    *u(PREVIEW_CONFIRM_CAMERA + 4u * HELENA) = 0x1f1u;
    *u(FACE_TABLE + 4u * KASUMI) = *u(FACE_TABLE + 4u * CHRISTIE) = 0x10077u;
    for (uint32_t kind = 0u; kind < 3u; ++kind) *u(0x006ac2ecu + 4u * kind) = 0x006ac150u + 0x68u * kind;
    *u(FACE_TABLE_ALT + 4u * KASUMI) = *u(FACE_TABLE_ALT + 4u * CHRISTIE) = 0x10086u;

    /* Without her files nothing changes. */
    expect("no folder", !recomp_christie_install("christie_test_missing"));
    recomp_christie_set_enabled(true);
    call(0x0011e640u, 1u, VERSUS, 0u, 0u);
    expect("off: sixteen cursors", *u(CURSOR_COUNT) == 16u && *b(CHARACTER_ICON + CHRISTIE) == 0xfeu);
    expect("off: Kasumi's lists", u(FILE_LISTS + CHRISTIE * 8u)[0] == 0x00693420u);
    expect("off: disc read", call(0x000d6f60u, 3u, 0x7f00u, BUFFER, 0u) == 0u && disc_reads == 1u);

    write_files(folder);
    write_links(folder);
    write_voices(folder);
    {
        char marker[256];
        snprintf(marker, sizeof marker, "%s/.installing", folder);
        FILE *f = fopen(marker, "wb");
        if (f == NULL) abort();
        fclose(f);
        expect("incomplete marker blocks install", !recomp_christie_install(folder) && alias_host[0] == '\0');
        remove(marker);
    }
    expect("install", recomp_christie_install(folder) && strstr(alias_host, "voice.afs") != NULL);
    recomp_christie_set_enabled(true);
    recomp_christie_install_assets();
    uint32_t *files_row = u(FILE_LISTS + CHRISTIE * 8u);
    const uint32_t lists = files_row[0], pairs = files_row[1];
    const uint32_t ids = *u(COSTUME_IDS + CHRISTIE * 4u), widths = *u(ROW_SIZES + CHRISTIE * 4u);
    expect("imported lists ready before costume mods", lists >= XBOX_KERNEL_DATA_BASE &&
        *b(COSTUME_ROWS + CHRISTIE) == 2u && *b(COSTUME_TOTAL + CHRISTIE) == 2u &&
        *(uint16_t *)(void *)b(lists) == 0x7f00u && *(uint16_t *)(void *)b(lists + 10u) == 0x7f03u &&
        *(uint16_t *)(void *)b(pairs + 6u) == 0x7f13u && *b(ids + 1u) == 1u && *b(widths + 1u) == 1u);

    /* extra_costumes redirects these tables and adds an ID without changing the base group count. */
    *b(COSTUME_TOTAL + CHRISTIE) = 3u;
    *u(COSTUME_IDS + CHRISTIE * 4u) = BUFFER;
    *u(ROW_SIZES + CHRISTIE * 4u) = BUFFER + 4u;
    files_row[1] = BUFFER + 8u;

    /* Story and mode 0x15 do not list her; the other modes, Tag included, do, last. */
    const uint32_t unlisted[] = {0u, 0x15u}, listed[] = {1u, 2u, 3u, 4u, 6u, 8u, 0x12u};
    for (unsigned i = 0u; i < 2u; ++i) {
        call(0x0011e640u, 1u, unlisted[i], 0u, 0u);
        expect("story, 0x15: not listed", *u(CURSOR_COUNT) == 16u);
    }
    for (unsigned i = 0u; i < 7u; ++i) {
        call(0x0011e640u, 1u, listed[i], 0u, 0u);
        expect("other modes and online: listed", *u(CURSOR_COUNT) == 17u);
    }
    *b(TAG_MATCH) = 1u;
    call(0x0011e640u, 1u, VERSUS, 0u, 0u);
    expect("tag: listed", *u(CURSOR_COUNT) == 17u);
    *b(TAG_MATCH) = 0u;
    call(0x0011e640u, 1u, VERSUS, 0u, 0u);
    expect("versus: listed", *u(CURSOR_COUNT) == 17u && *b(CURSOR_GRID_ROW + 16u) == 16u &&
        *b(CHARACTER_CURSOR + CHRISTIE) == 16u && *b(CHARACTER_ICON + CHRISTIE) == 15u);
    expect("grid rebuilds preserve costume mods", files_row[0] == lists && *b(COSTUME_ROWS + CHRISTIE) == 2u &&
        *b(COSTUME_TOTAL + CHRISTIE) == 3u && *u(COSTUME_IDS + CHRISTIE * 4u) == BUFFER &&
        *u(ROW_SIZES + CHRISTIE * 4u) == BUFFER + 4u && files_row[1] == BUFFER + 8u);
    /* Team Battle (frontend mode TEAM=4, g_game_mode=8) keeps Christie's extended
       costume tables across grid rebuild and returns her base count on both sides. */
    *b(0x00878392u) = 8u;
    call(0x0011e640u, 1u, TEAM, 0u, 0u);
    expect("team battle: listed and preserves costume mods", *u(CURSOR_COUNT) == 17u &&
        *b(CHARACTER_CURSOR + CHRISTIE) == 16u && files_row[0] == lists &&
        *b(COSTUME_ROWS + CHRISTIE) == 2u && *b(COSTUME_TOTAL + CHRISTIE) == 3u &&
        *u(COSTUME_IDS + CHRISTIE * 4u) == BUFFER && *u(ROW_SIZES + CHRISTIE * 4u) == BUFFER + 4u &&
        files_row[1] == BUFFER + 8u);
    expect("team battle: unlocked rows both sides",
        call(0x0011e410u, 2u, CHRISTIE, 0u, 0u) == 2u &&
        call(0x0011e410u, 2u, CHRISTIE, 1u, 0u) == 2u &&
        call(0x0011ed40u, 2u, CHRISTIE, 0u, 0u) == 2u &&
        call(0x0011ed40u, 2u, CHRISTIE, 1u, 0u) == 2u);
    *b(0x00878392u) = 0u;
    *b(COSTUME_TOTAL + CHRISTIE) = 2u;
    *u(COSTUME_IDS + CHRISTIE * 4u) = ids;
    *u(ROW_SIZES + CHRISTIE * 4u) = widths;
    files_row[1] = pairs;

    /* Her life-bar faces: Kasumi's until imported, then runner sprites. */
    expect("no faces: Kasumi's", faces_made == 0u && *u(FACE_TABLE + 4u * CHRISTIE) == 0x10077u &&
        *u(FACE_TABLE_ALT + 4u * CHRISTIE) == 0x10086u);
    expect("no collisions: the disc's list", *u(COLLISIONS + 4u * CHRISTIE) == 0x006ab8f8u);
    write_faces(folder);
    write_collisions(folder);
    *u(CAMERA_SCRIPT_COUNT) = 0x200u;
    *u(CAMERA_SCRIPTS) = SCRIPT_TABLE;
    *u(SCRIPT_TABLE + 0x1ffu * 4u) = DISC_SCRIPT;
    for (uint32_t channel = 0u; channel < 4u; ++channel) { /* 0x10, 0x20, 0x30 and 0x40 streams */
        *u(CAMERA_SCRIPT_COUNT + 8u + 8u * channel) = 0x10u * (channel + 1u);
        *u(CAMERA_SCRIPTS + 8u + 8u * channel) = STREAM_TABLES + 0x400u * channel;
        *u(STREAM_TABLES + 0x400u * channel) = 0xcafe0000u + channel;
    }
    /* Without cameras.bin (an older import) she has Helena's and character 8's. */
    recomp_christie_install_assets();
    call(0x0011e640u, 1u, VERSUS, 0u, 0u);
    expect("no cameras: other fighters'", *u(PREVIEW_CAMERA + 4u * CHRISTIE) == 0x1e2u &&
        *u(PREVIEW_CONFIRM_CAMERA + 4u * CHRISTIE) == 0x1fau && *u(CAMERA_SCRIPTS) == SCRIPT_TABLE &&
        *u(MOVE_CAMERAS + 4u * CHRISTIE) == 0x0062f734u);
    /* Group 0x2a's rect table, ending at row 0x82. */
    *u(SPRITE_GROUPS + 0x2au * 4u) = PANEL_TABLE;
    *u(PANEL_TABLE + 0x82u * 12u) = 0x12345678u;
    const uint64_t digest_no_cmd = recomp_christie_digest();
    write_cameras(folder);
    write_throw_cameras(folder);
    write_command_list(folder, 1u, false);
    expect("digest covers cameras and command_list.bin",
        digest_no_cmd != 0u && recomp_christie_digest() != digest_no_cmd);
    recomp_christie_install_assets();
    call(0x0011e640u, 1u, VERSUS, 0u, 0u);
    /* Her knock-back rows: copied to runner memory with an end row, named by her entry. */
    const uint32_t rows = *u(COLLISIONS + 4u * CHRISTIE);
    expect("her collisions", rows >= RUNNER_MEMORY &&
        *(uint16_t *)(void *)b(rows) == 0x89u && *(uint16_t *)(void *)b(rows + 16u) == 0x8au &&
        *(uint16_t *)(void *)b(rows + 32u) == 0xffffu);

    /* Character Select frames her with her own two scripts, followed by her throw camera
       scripts and streams in each channel's table. */
    const uint32_t scripts = *u(CAMERA_SCRIPTS), on = *u(scripts + 0x200u * 4u);
    bool linked = true;
    for (uint32_t channel = 0u; channel < 4u; ++channel) {
        const uint32_t count = 0x10u * (channel + 1u), table = *u(CAMERA_SCRIPTS + 8u + 8u * channel);
        const uint32_t on_stream = channel == 0u ? 0x40u : channel == 1u ? 0x54u : channel == 2u ? 0x68u : 0x74u;
        const uint32_t picked_stream = channel == 0u ? 0x40u : channel == 1u ? 0x6cu : channel == 2u ? 0xacu : 0xb8u;
        linked = linked && table >= RUNNER_MEMORY && *u(CAMERA_SCRIPT_COUNT + 8u + 8u * channel) == count + 3u &&
            *u(table) == 0xcafe0000u + channel &&
            *u(table + count * 4u) == on + on_stream &&
            *u(table + (count + 1u) * 4u) == on + 0xa0u + picked_stream &&
            *u(table + (count + 2u) * 4u) >= RUNNER_MEMORY &&
            *u(on + 12u + 12u * channel + 8u) == count && *u(on + 0xa0u + 12u + 12u * channel + 8u) == count + 1u;
    }
    expect("her preview cameras", *u(PREVIEW_CAMERA + 4u * CHRISTIE) == 0x200u &&
        *u(PREVIEW_CONFIRM_CAMERA + 4u * CHRISTIE) == 0x201u && *u(CAMERA_SCRIPT_COUNT) == 0x204u &&
        scripts >= RUNNER_MEMORY && *u(scripts + 0x1ffu * 4u) == DISC_SCRIPT &&
        *u(scripts + 0x201u * 4u) == on + 0xa0u && *u(on) == 0x10000u && linked);
    const uint32_t move_cams = *u(MOVE_CAMERAS + 4u * CHRISTIE);
    const uint32_t throw_scr0 = *u(scripts + 0x202u * 4u), throw_scr1 = *u(scripts + 0x203u * 4u);
    expect("her throw cameras", move_cams >= RUNNER_MEMORY && throw_scr0 >= RUNNER_MEMORY &&
        throw_scr1 == throw_scr0 + 72u &&
        *(uint16_t *)(void *)b(move_cams + 2u) == 0x83u && *(uint16_t *)(void *)b(move_cams + 12u) == 3u &&
        *(uint16_t *)(void *)b(move_cams + 14u) == 0x202u && *(uint16_t *)(void *)b(move_cams + 32u) == 5u &&
        *(uint16_t *)(void *)b(move_cams + 36u) == 0x64u && *(uint16_t *)(void *)b(move_cams + 40u) == 2u &&
        *u(throw_scr0 + 8u) == 0x203u && *u(throw_scr0 + 20u) == 0x12u && *u(throw_scr0 + 32u) == 0x22u &&
        *u(throw_scr0 + 44u) == 0x32u && *u(throw_scr0 + 56u) == 0x42u && *u(throw_scr1 + 8u) == 0x12u);
    /* Her wins 0xa8 to 0xac get the framed win shot, then the end row. */
    const uint32_t poses = *u(POSE_CAMERAS + 4u * CHRISTIE);
    expect("her win cameras", poses >= RUNNER_MEMORY &&
        *(uint16_t *)(void *)b(poses + 2u) == 0xa8u && *(uint16_t *)(void *)b(poses + 82u) == 0xacu &&
        *(uint16_t *)(void *)b(poses + 12u) == 0x0bu && *(uint16_t *)(void *)b(poses + 100u) == 2u &&
        *u(WIN_CAMERAS + 4u * CHRISTIE) == 0x0063c1f8u);

    /* Her lines: the player is given the stand-in, ADXT_StartAfs her entry of partition 0x40. */
    recomp_runtime.registers.ecx = PLAYERS;
    call(0x000fbd60u, 1u, 0x8301u, 0u, 0u);
    const uint32_t table = *u(PARTITIONS + 4u * 0x40u);
    expect("her line", played_id == 0x8002u && afs_partition == 0x40u && afs_entry == 1u &&
        *u(PLAYER + 4u) == 0x8301u && *u(table + 8u) == 27u && *(uint16_t *)(void *)b(table + 0x118u) == 1u &&
        *(uint16_t *)(void *)b(table + 0x11au) == 2u && *(uint16_t *)(void *)b(table + 0x11cu) == 1u &&
        strcmp((const char *)b(table + 0x10u), "d:\\christie\\voice.afs") == 0);
    call(0x000fbd60u, 1u, 0x8001u, 0u, 0u);
    expect("the disc's line", played_id == 0x8001u && afs_partition == 4u && afs_entry == 1u);
    call(0x000fbd60u, 1u, 0x831bu, 0u, 0u);
    expect("past her lines", played_id == 0x831bu && afs_partition == 4u);
    call(0x000fbff0u, 3u, 1u, 0x8300u, 0u);
    expect("her fight line", played_id == 0x8002u && afs_partition == 0x40u && afs_entry == 0u &&
        *u(PLAYER + 4u) == 0x8300u);
    expect("her faces", faces_made == 2u && face_texel[0] == 0x11111111u && face_texel[1] == 0x22222222u &&
        face_rows[0] == 51 && face_rows[1] == 51 &&
        *u(FACE_TABLE + 4u * CHRISTIE) == recomp_runner_sprite_id(RECOMP_RUNNER_SPRITE_CHRISTIE_FACE) &&
        *u(FACE_TABLE_ALT + 4u * CHRISTIE) == recomp_runner_sprite_id(RECOMP_RUNNER_SPRITE_CHRISTIE_FACE_ALT));

    /* The first column has a third row: Down from the second, Up from the first. */
    uint8_t *cursor = b(RECORD + 0x14u);
    *b(RECORD + 16u) = 1u; /* her costume row */
    *cursor = 8u; pad = 1; changes = 0u;
    call(0x00123760u, 2u, 0u, RECORD, 0u);
    expect("down onto her", *cursor == 16u && shown_character == CHRISTIE && changes == 1u &&
        *b(CURSOR_GRID_ROW) == 0u && *b(RECORD) == 0u && *u(CURSOR_COUNT) == 17u);
    call(0x00123760u, 2u, 0u, RECORD, 0u);
    expect("down from her", *cursor == 0u && shown_character == KASUMI);
    pad = -1;
    call(0x00123760u, 2u, 0u, RECORD, 0u);
    expect("up onto her", *cursor == 16u && shown_character == CHRISTIE && *b(CURSOR_GRID_ROW + 8u) == 8u);
    call(0x00123760u, 2u, 0u, RECORD, 0u);
    expect("up from her", *cursor == 8u);
    *cursor = 9u; pad = 1;
    call(0x00123760u, 2u, 0u, RECORD, 0u);
    expect("other columns keep two rows", *cursor == 1u && *u(CURSOR_COUNT) == 17u);

    /* In Versus the CPU's pick, made with the player's pad, reaches her. */
    *cursor = 8u; pad = 1; pick_slot = 1u;
    call(0x00123760u, 2u, 0u, RECORD, 0u);
    expect("versus cpu pick reaches her", *cursor == 16u && shown_character == CHRISTIE);
    call(0x00137530u, 0u, 0u, 0u, 0u);
    expect("versus random rolls with her", random_count == 17u);

    /* In Sparring the CPU's pick (the dummy) is moved off her slot. */
    call(0x0011e640u, 1u, SPARRING, 0u, 0u);
    *cursor = 16u; pad = 0;
    call(0x00123760u, 2u, 0u, RECORD, 0u);
    expect("cpu pick leaves her", *cursor == 0u && shown_character == KASUMI);
    *cursor = 8u; pad = 1;
    call(0x00123760u, 2u, 0u, RECORD, 0u);
    expect("cpu pick cannot reach her", *cursor == 0u);
    pick_slot = 0u;
    call(0x00137530u, 0u, 0u, 0u, 0u);
    expect("random rolls without her", random_count == 16u && *u(CURSOR_COUNT) == 17u);

    /* One-pad Versus has Sparring's Character Select, and its CPU can be her. */
    one_pad_versus = true;
    *cursor = 8u; pad = 1; pick_slot = 1u;
    call(0x00123760u, 2u, 0u, RECORD, 0u);
    expect("one-pad versus cpu pick reaches her", *cursor == 16u && shown_character == CHRISTIE);
    call(0x00137530u, 0u, 0u, 0u, 0u);
    expect("one-pad versus random rolls with her", random_count == 17u);
    one_pad_versus = false;
    pick_slot = 0u;

    /* Her preview icon names her for the call; her costumes are all unlocked. */
    call(0x0012f970u, 3u, 0u, 0u, 15u);
    expect("preview", preview_first == CHRISTIE && *b(ICON_CHARACTER) == 0u);
    call(0x0012f970u, 3u, 0u, 0u, 3u);
    expect("other previews", preview_first == 0u);
    expect("unlocked rows", call(0x0011e410u, 2u, CHRISTIE, 0u, 0u) == 2u && call(0x0011e410u, 2u, KASUMI, 0u, 0u) == 7u);
    expect("costume list rows", call(0x0011ed40u, 2u, CHRISTIE, 0u, 0u) == 2u);

    /* Her ids read from the folder; the disc's go to the game. */
    memset(b(BUFFER), 0xee, 0x1000u);
    expect("her file", call(0x000d6f60u, 3u, 0x7f13u, BUFFER, BUFFER + 0x2000u) == 3u &&
        memcmp(b(BUFFER), "cos01.cat", 9u) == 0 && *b(BUFFER + 9u) == 0u && *b(BUFFER + 0x7ffu) == 0u &&
        *b(BUFFER + 0x800u) == 0xeeu && *u(BUFFER + 0x2000u) == 0x800u);
    {
        char missing_path[256];
        snprintf(missing_path, sizeof missing_path, "%s/cos01.cat", folder);
        remove(missing_path);
        *u(BUFFER + 0x2000u) = 0x1234u;
        expect("missing christie file fails read", call(0x000d6f60u, 3u, 0x7f13u, BUFFER, BUFFER + 0x2000u) == 0xffffffffu &&
            *u(BUFFER + 0x2000u) == 0u && disc_reads == 1u);
        FILE *empty = fopen(missing_path, "wb");
        if (empty == NULL) abort();
        fclose(empty);
        *u(BUFFER + 0x2000u) = 0x1234u;
        expect("empty christie file fails read", call(0x000d6f60u, 3u, 0x7f13u, BUFFER, BUFFER + 0x2000u) == 0xffffffffu &&
            *u(BUFFER + 0x2000u) == 0u && disc_reads == 1u);
        FILE *restored = fopen(missing_path, "wb");
        if (restored == NULL) abort();
        fputs("cos01.cat", restored);
        fclose(restored);
    }
    expect("disc file", call(0x000d6f60u, 3u, 0x0018u, BUFFER, 0u) == 0u && disc_reads == 2u);
    expect("her common motions", call(0x000d6f60u, 3u, 2u, BUFFER, 0u) == 3u &&
        memcmp(b(BUFFER), "comon.mot", 9u) == 0 && disc_reads == 2u);
    expect("her common scripts", call(0x000d6f60u, 3u, 1u, BUFFER, 0u) == 3u &&
        memcmp(b(BUFFER), "anime_cm.bin", 12u) == 0 && disc_reads == 2u);

    /* Their buffer grows at the heap's end, or moves when something follows it. */
    call(0x000d8500u, 0u, 0u, 0u, 0u);
    const uint32_t in_place = *u(0x0087cfc4u);
    expect("common motions grown", heap_cursor == in_place + 0x140000u);
    heap_tail = true;
    call(0x000d8500u, 0u, 0u, 0u, 0u);
    const uint32_t moved = *u(0x0087cfc4u);
    expect("common motions moved", moved > in_place + 0x140000u && moved % 0x1000u == 0u &&
        heap_cursor == moved + 0x140000u);

    /* Her anti-air holds. */
    expect("anti-air holds", *(uint16_t *)(void *)b(0x006ac8bcu + 2u * CHRISTIE) == 0x17du &&
        *(uint16_t *)(void *)b(0x006ac8f0u + 2u * CHRISTIE) == 0x181u);

    /* Her rumble rows come from the common list only. */
    *(uint16_t *)(void *)b(COMMON_RUMBLE + 20u) = 0x0123u;
    expect("rumble", call(0x00292970u, 2u, CHRISTIE, 0x0123u, 0u) == COMMON_RUMBLE + 20u &&
        call(0x00292970u, 2u, CHRISTIE, 0x0456u, 0u) == 0u && call(0x00292970u, 2u, KASUMI, 0x0123u, 0u) == 0x1234u);

    /* The post-match panel shows her face from spvs.xpr's cells no sprite named, per face set. */
    const uint32_t panel = *u(SPRITE_GROUPS + 0x2au * 4u);
    expect("her panel rows", panel >= RUNNER_MEMORY && *u(panel + 0x82u * 12u) == 0x12345678u &&
        *(uint16_t *)(void *)b(panel + 0x83u * 12u + 4u) == 80u && *(uint16_t *)(void *)b(panel + 0x83u * 12u + 6u) == 48u &&
        *(uint16_t *)(void *)b(panel + 0x83u * 12u + 8u) == 11u && *(uint16_t *)(void *)b(panel + 0x84u * 12u + 8u) == 14u &&
        *(uint16_t *)(void *)b(panel + 0x83u * 12u + 10u) == 0x2au && *(uint16_t *)(void *)b(panel + 0x84u * 12u + 10u) == 0x2au &&
        *(uint16_t *)(void *)b(panel + 0x85u * 12u + 4u) == 60u && *(uint16_t *)(void *)b(panel + 0x85u * 12u + 6u) == 48u &&
        *(uint16_t *)(void *)b(panel + 0x85u * 12u + 8u) == 5u && *(uint16_t *)(void *)b(panel + 0x86u * 12u + 8u) == 8u &&
        *(uint16_t *)(void *)b(panel + 0x85u * 12u + 10u) == 0x2au && *(uint16_t *)(void *)b(panel + 0x86u * 12u + 10u) == 0x2au);
    expect("her panel face", call(0x000bd240u, 1u, CHRISTIE, 0u, 0u) == 0x2a0083u &&
        call(0x000bd240u, 1u, 0u, 0u, 0u) == 0x2a0036u &&
        call(0x000bd240u, 1u, KASUMI, 0u, 0u) == 0x2a0036u);
    expect("her tag panel face", call(0x000bd120u, 1u, CHRISTIE, 0u, 0u) == 0x2a0085u && last_esp_delta == 4 &&
        call(0x000bd120u, 1u, 0u, 0u, 0u) == 0x2a0018u &&
        call(0x000bd120u, 1u, KASUMI, 0u, 0u) == 0x2a0018u);
    uint32_t team_icon[3];
    for (uint32_t i = 0u; i < 3u; ++i) {
        recomp_runtime.registers.eax = 0xabcd00u | (i < 2u ? CHRISTIE : KASUMI);
        team_icon[i] = call(0x00127580u, 1u, i & 1u, 0u, 0u);
        expect("team icon stack", last_esp_delta == 4);
    }
    expect("team icons", team_icon[0] == recomp_runner_sprite_id(RECOMP_RUNNER_SPRITE_CHRISTIE_TEAM_ICON_ALT) &&
        team_icon[1] == recomp_runner_sprite_id(RECOMP_RUNNER_SPRITE_CHRISTIE_TEAM_ICON) &&
        team_icon[2] == 0x1a30000u);
    expect("team icon textures", team_icon_texture[0] == 0x40001u && team_icon_texture[1] == 0x40004u);
    *b(VIDEO_MODE_FLAGS) = 1u;
    expect("her other panel face", call(0x000bd240u, 1u, CHRISTIE, 0u, 0u) == 0x2a0084u &&
        call(0x000bd120u, 1u, CHRISTIE, 0u, 0u) == 0x2a0086u);
    *b(VIDEO_MODE_FLAGS) = 0u;

    /* Bass picks his female-opponent intro (0xdb) against Christie without leaving 0x6ac5d0 set. */
    *b(FEMALE_TABLE + KASUMI) = 1u;
    *b(FEMALE_TABLE + CHRISTIE) = 0u;
    *b(FEMALE_TABLE + 0u) = 0u;
    *b(SIDE_CHARACTER) = BASS;
    *b(SIDE_CHARACTER + 0x94u) = CHRISTIE;
    expect("bass female intro vs christie p2", call(0x00110b70u, 1u, 0u, 0u, 0u) == 0xdbu &&
        *b(FEMALE_TABLE + CHRISTIE) == 0u);
    *b(SIDE_CHARACTER) = CHRISTIE;
    *b(SIDE_CHARACTER + 0x94u) = BASS;
    expect("bass female intro vs christie p1", call(0x00110b70u, 1u, 1u, 0u, 0u) == 0xdbu &&
        *b(FEMALE_TABLE + CHRISTIE) == 0u);
    *b(SIDE_CHARACTER) = BASS;
    *b(SIDE_CHARACTER + 0x94u) = 0u;
    expect("bass male intro vs zack", call(0x00110b70u, 1u, 0u, 0u, 0u) == 0xa7u &&
        *b(FEMALE_TABLE + 0u) == 0u);
    *b(SIDE_CHARACTER + 0x94u) = KASUMI;
    expect("bass female intro vs kasumi", call(0x00110b70u, 1u, 0u, 0u, 0u) == 0xdbu);
    test_random_shortcut();
    test_random_restores();
    test_random_extra_slot();

    test_combat_and_subtitles(folder);

    test_records(folder);
    remove_files(folder);
    free(recomp_fast_ram);
    if (fails != 0) return 1;
    puts("christie ok");
    return 0;
}
