/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "christie.h"
#include "runner_assets.h"
#include "xbox_memory_layout.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <direct.h>
#define make_folder(path) _mkdir(path)
#define remove_folder(path) _rmdir(path)
#else
#include <sys/stat.h>
#include <unistd.h>
#define make_folder(path) mkdir(path, 0777)
#define remove_folder(path) rmdir(path)
#endif

/* Synthetic guest RAM. The stand-ins for the game's functions do what the
   game's do with the tables this module changes: the grid builder lists
   sixteen rows, and the cursor handler moves in two rows of count / 2. */
enum {
    STACK = 0x00f00000u,
    RECORD = 0x00df56b0u,
    GRID = 0x006e0a98u,
    CURSOR_GRID_ROW = 0x00df503cu,
    CURSOR_COUNT = 0x006e1008u,
    CHARACTER_CURSOR = 0x00df4af0u,
    CHARACTER_ICON = 0x006e1fa8u,
    ICON_CHARACTER = 0x006e1f98u,
    TAG_MATCH = 0x0087d49du,
    PICKS = 0x00855bf4u,
    PLAYER_SIDE = 0x00879bf1u,
    RANKS = 0x008a5730u,
    RESULT = 0x008a5748u,
    SIDE_IN_USE = 0x008a56d4u,
    SIDE_CHARACTER = 0x0087ae31u,
    STAT_INDEX = 0x006959c0u,
    FILE_LISTS = 0x00693b50u,
    COSTUME_ROWS = 0x006e0f08u,
    COSTUME_IDS = 0x006e0f28u,
    COMMON_RUMBLE = 0x00465b30u,
    FACE_TABLE = 0x0068ee08u,
    FACE_TABLE_ALT = 0x0068ee88u,
    LINK_TABLE = 0x00440f60u,
    LINK_KEPT = 0x00df3de8u,
    BANK_FILES = 0x00693d50u,
    BANKS = 0x006a1558u,
    COLLISIONS = 0x006ab908u,
    PREVIEW_CAMERA = 0x006e1e58u,
    PREVIEW_CONFIRM_CAMERA = 0x006e1ed8u,
    PARTITIONS = 0x00f5df80u,
    PLAYERS = 0x00df3778u,
    PLAYER = 0x00a00000u,
    HELENA = 7u,
    POSE_CAMERAS = 0x00637a08u,
    MOVE_CAMERAS = 0x00637908u,
    CAMERA_SCRIPT_COUNT = 0x0062e46cu,
    CAMERA_SCRIPTS = 0x0062e470u,
    SCRIPT_TABLE = 0x00b00000u,
    DISC_SCRIPT = 0x00b01000u,
    SPRITE_GROUPS = 0x00686698u,
    PANEL_TABLE = 0x00b02000u,
    STREAM_TABLES = 0x00b03000u,     /* a disc stream table per channel, 0x400 bytes apart */
    VIDEO_MODE_FLAGS = 0x00e65a98u,
    RUNNER_MEMORY = 0x00300000u,
    BUFFER = 0x00200000u,
    CHRISTIE = 0x14u,
    KASUMI = 5u,
    VERSUS = 5u,
    SPARRING = 6u,
    AI_REPLY_MOVES = 0x003c1a84u,
    AI_COMEBACK_MOVES = 0x003c1aa4u,
    CMD_LIST_JP_WIDTHS = 0x00447914u,
    CMD_LIST_PAGES = 0x00447950u,
    CMD_LIST_COUNTS = 0x0044798cu,
    CMD_LIST_TITLES = 0x004479c8u,
};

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

static uint8_t *b(uint32_t address) { return recomp_memory(address, 1u); }
static uint32_t *u(uint32_t address) { return recomp_memory_u32_checked(address); }
static uint32_t argument(unsigned i) { return *u(recomp_runtime.registers.esp + 4u + 4u * i); }

/* Calls a guest address as the game's code would: through this module's hook. */
static int32_t last_esp_delta;
static uint32_t call(uint32_t address, unsigned count, uint32_t a, uint32_t c, uint32_t d)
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

static int pad;          /* -1 Up, 1 Down */
static unsigned pick_slot, changes, disc_reads, awards, random_count;
static uint8_t shown_character, stats_index, preview_first, ai_index;
static bool one_pad_versus;
bool recomp_vs_cpu_active(void) { return one_pad_versus; }

void sub_0011E640(void)
{
    for (unsigned i = 0u; i < 16u; ++i) *b(CURSOR_GRID_ROW + i) = (uint8_t)i;
    *u(CURSOR_COUNT) = 16u;
}
void sub_0011B3F0(void) { recomp_runtime.registers.eax = pad == -1; }
void sub_0011B450(void) { recomp_runtime.registers.eax = pad == 1; }
void sub_0011EFF0(void) { recomp_runtime.registers.eax = pick_slot; }
void sub_00123760(void)
{
    uint8_t *cursor = b(argument(1u) + 0x14u);
    const int columns = (int)(*u(CURSOR_COUNT) / 2u), rows = (int)*u(CURSOR_COUNT) / columns;
    const int move = call(0x0011b450u, 0u, 0u, 0u, 0u) != 0u ? 1 : pad == -1 ? -1 : 0;
    if (move == 0) return;
    int row = *cursor / columns + move;
    if (row >= rows) row %= rows;
    else if (row < 0) row += rows;
    *cursor = (uint8_t)(columns * row + *cursor % columns);
    shown_character = *b(GRID + *b(CURSOR_GRID_ROW + *cursor) * 20u);
    ++changes;
}
void sub_0012F970(void) { preview_first = *b(ICON_CHARACTER); }
static uint32_t seen_name, seen_partner, seen_launch, seen_combos, seen_action;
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
void sub_00025220(void) { stats_index = *b(STAT_INDEX + CHRISTIE); }
void sub_00013DF0(void) { ai_index = *b(STAT_INDEX + CHRISTIE); }
void sub_000BD240(void) { recomp_runtime.registers.eax = 0x2a0036u; }
void sub_000149A0(void) { ai_index = (uint8_t)(*b(STAT_INDEX + CHRISTIE) + 0x10u); }
void sub_00025450(void) { stats_index = *b(STAT_INDEX + CHRISTIE); }
void sub_00025710(void) { stats_index = *b(STAT_INDEX + CHRISTIE); }
void sub_00025850(void) { stats_index = *b(STAT_INDEX + CHRISTIE); }
void sub_000DC640(void) { ++awards; }
void sub_000DC100(void) { ++awards; }
void sub_000DC2D0(void) { ++awards; }
void sub_000DC4C0(void) { ++awards; }
static unsigned ranked, captured, boards;
void sub_000C1440(void) { ++ranked; recomp_runtime.registers.eax = 1u; }
void sub_002B4A70(void) { ++captured; }
void sub_00297870(void) { ++boards; }
static unsigned dbcc0_calls, single_play_calls, match_play_calls, shuffle_calls, ta_calls, ta_tag_calls, tag_battle_calls;
static uint8_t bayman_unlocked = 1u, hitomi_unlocked = 1u;
static uint32_t rand_seq;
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
void sub_000CA010(void) { ++ta_calls; }
void sub_000C7770(void)
{
    ++ta_tag_calls;
    *b(0x008a3924u) = 0u;
    for (unsigned i = 0u; i < 10u; ++i) *b(0x008a3a24u + i) = (uint8_t)i;
}
void sub_000C7410(void)
{
    ++tag_battle_calls;
    *b(0x008a3924u) = 0u;
    for (unsigned i = 0u; i < 10u; ++i) *b(0x008a3a24u + i) = (uint8_t)i;
}
void recomp_dispatch_indirect_site(uint32_t guest_address, uint32_t saved_esp, const char *member, int line)
{
    (void)saved_esp; (void)member; (void)line;
    if (guest_address == 0x000c6b00u) {
        uint8_t c = 0xffu;
        recomp_runtime.registers.eax = recomp_christie_tag_costume((uint8_t)argument(0u), &c) ? c : 0x55u;
    } else abort();
}
static unsigned tag_plays;
static uint8_t patch_index;
static uint16_t tag_moves[3];
void sub_000D50D0(void) { patch_index = *b(STAT_INDEX + CHRISTIE); }
void sub_000D3E60(void) { patch_index = (uint8_t)(*b(STAT_INDEX + CHRISTIE) + 0x10u); }
void sub_000C4900(void) { ++tag_plays; }
void sub_00016320(void)
{
    for (unsigned i = 0u; i < 3u; ++i) memcpy(&tag_moves[i], b(0x003c1ac4u + 0x20u * i), 2u);
}
void sub_00017E50(void) { sub_00016320(); }
static uint32_t legend_height;
void sub_000A0B70(void) { legend_height = *u(0x00e65a84u); }
void sub_00108CB0(void) { recomp_runtime.registers.eax = 0x006a8a00u; } /* real func leaves non-zero upper bytes on AL=0 */
static unsigned turns;
void sub_0010F230(void) { ++turns; }
static unsigned own_move_tests;
void sub_0001A5B0(void) { ++own_move_tests; }
/* fighter_command_to_motion as entry 0xd0 of DOA2U's table has it: her move 0x16a, kind 1. */
void sub_0010EFF0(void)
{
    *(uint16_t *)(void *)b(0x0087ae30u + 0x94u * argument(0u) + 0x32u) = 0x16au;
    recomp_runtime.registers.eax = 1u;
}
static uint16_t ledge_try_seen, ledge_phase_seen, ledge_fall_seen;
void sub_0010BEC0(void) { ledge_try_seen = *(uint16_t *)(void *)b(0x004417f0u + 4u); }
void sub_0010BA60(void) { ledge_phase_seen = *(uint16_t *)(void *)b(0x004417f0u + 4u); }
void sub_0010EBE0(void) { ledge_fall_seen = *(uint16_t *)(void *)b(0x004417f0u + 4u); }
static uint32_t stage_drop_has_result, stage_drop_cam_result = 0xffffffffu;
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

/* Continue screen hooks and shout tables. */
enum {
    SHOUT_BREAK = 0x00697c38u,
    SHOUT_STAGE = 0x00697d88u,
    MATCH_WINNER = 0x0087d23au,
    CONTINUE_DURATION = 0x008a3814u,
    CONTINUE_SUB_TABLE = 0x006903c8u,
};
static unsigned continue_orig_calls, sfx_queue_calls, continue_sub_calls;
static uint32_t sfx_queue_args[3], continue_sub_args[2], continue_sub_seen[6];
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
static unsigned partner_voice_calls, intro_sub_calls, win_sub_calls;
static uint32_t sub_seen_side;
static uint8_t sub_seen_char;
static uint16_t sub_seen_move;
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

static unsigned timers_calls;
void sub_000E6090(void) { ++timers_calls; }
static unsigned pelvis_rot_calls, limb_rot_calls;
static int32_t pelvis_rot_arg, limb_rot_arg;
static uint32_t rot_seen_pose;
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
static uint8_t bank_index; /* her stat index as the bank functions saw it */
void sub_000D46F0(void) { bank_index = *b(STAT_INDEX + CHRISTIE); }
void sub_000D60A0(void) { bank_index = *b(STAT_INDEX + CHRISTIE); }

static uint16_t link_seen; /* the first row's move as the link function saw it */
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

static unsigned cmd_list_calls;
static uint32_t cmd_list_seen[4];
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
void recomp_runner_sprite_size(unsigned slot, int width, int height)
{
    for (unsigned i = 0u; i < 2u; ++i)
        if (face_slot[i] == slot && width == 64) face_rows[i] = height;
}

static int fails;
static void expect(const char *name, bool ok)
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
static void write_edges(const char *folder)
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

/* Synthetic continue.bin: 6 offsets + 6 NUL-terminated UTF-16LE strings ("L0".."L5"). */
static void write_continue(const char *folder)
{
    uint8_t blob[24u + 6u * 6u];
    for (uint32_t i = 0u; i < 6u; ++i) {
        const uint32_t off = 24u + i * 6u;
        const uint16_t str[3] = {(uint16_t)'L', (uint16_t)('0' + i), 0u};
        memcpy(blob + i * 4u, &off, 4u);
        memcpy(blob + off, str, sizeof str);
    }
    char path[256];
    snprintf(path, sizeof path, "%s/continue.bin", folder);
    FILE *file = fopen(path, "wb");
    if (file == NULL || fwrite(blob, 1u, sizeof blob, file) != sizeof blob) abort();
    fclose(file);
}

/* Synthetic command_list.bin: 1 entry on page 0 ("Jab", sit=0x31, inp="6F", move 0x141),
   title "CHRISTIE", matching christie_bank.command_list layout. */
static void write_command_list(const char *folder)
{
    uint8_t blob[40u + 48u + 4u + 18u + 8u + 6u];
    memset(blob, 0, sizeof blob);
    const uint32_t entry_off = 40u, mv_base = 88u, mv_last = 90u;
    const uint32_t title_off = 92u, en_off = 110u, inp_off = 118u;
    blob[0] = 1u; /* counts[0] = 1, pages 1..6 = 0 */
    memcpy(blob + 8u, &entry_off, 4u);
    memcpy(blob + 36u, &title_off, 4u);
    const uint32_t sit = 0x31u;
    memcpy(blob + entry_off + 0u, &en_off, 4u);
    memcpy(blob + entry_off + 8u, &sit, 4u);
    memcpy(blob + entry_off + 12u, &inp_off, 4u);
    memcpy(blob + entry_off + 20u, &mv_last, 4u);
    const uint16_t seq[2] = {0xffffu, 0x0141u};
    memcpy(blob + mv_base, seq, sizeof seq);
    const uint16_t title[] = {'C', 'H', 'R', 'I', 'S', 'T', 'I', 'E', 0u};
    const uint16_t en[] = {'J', 'a', 'b', 0u};
    const uint16_t inp[] = {'6', 'F', 0u};
    memcpy(blob + title_off, title, sizeof title);
    memcpy(blob + en_off, en, sizeof en);
    memcpy(blob + inp_off, inp, sizeof inp);
    char path[256];
    snprintf(path, sizeof path, "%s/command_list.bin", folder);
    FILE *file = fopen(path, "wb");
    if (file == NULL || fwrite(blob, 1u, sizeof blob, file) != sizeof blob) abort();
    fclose(file);
}

static void write_subtitles(const char *folder, bool malformed)
{
    uint32_t blob[5500 / 4] = {0};
    for (uint32_t i = 0; i < 21u; ++i) {
        for (uint32_t lang = 0; lang < 6u; ++lang) {
            const uint32_t text = 147u + 6u * i + lang;
            blob[7u * i + lang] = text * 4u;
            blob[text] = 'A' + i + lang;
        }
        blob[7u * i + 6u] = 0x10000u + i;
    }
    if (malformed) blob[7u * 20u + 5u] = 0xfffffffeu;
    char path[256];
    snprintf(path, sizeof path, "%s/subtitles.bin", folder);
    FILE *file = fopen(path, "wb");
    if (!file || fwrite(blob, 1u, sizeof blob, file) != sizeof blob) abort();
    fclose(file);
}

static const char *const gameplay[] = {"dummy.bin", "launches.bin", "poses.bin", "rumble.bin",
    "helena.bin", "helena.mot"};

static void write_gameplay(const char *folder)
{
    uint8_t data[880] = {0};
    const unsigned sizes[] = {288u, 48u, 428u, 880u, 0x13e54u, 0x11d9c8u};
    for (unsigned i = 0; i < sizeof gameplay / sizeof *gameplay; ++i) {
        const uint64_t before = recomp_christie_digest();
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
        if (i >= 4u) {
            fputs(gameplay[i], file);
            if (fseek(file, sizes[i] - 1u, SEEK_SET) || fputc(0, file) == EOF) abort();
        } else if (fwrite(data, 1u, sizes[i], file) != sizes[i]) abort();
        fclose(file);
        expect("digest includes gameplay file", before != recomp_christie_digest());
    }
}

static void remove_files(const char *folder)
{
    char links[256];
    for (unsigned i = 0; i < sizeof gameplay / sizeof *gameplay; ++i) {
        snprintf(links, sizeof links, "%s/%s", folder, gameplay[i]);
        remove(links);
    }
    snprintf(links, sizeof links, "%s/links.bin", folder);
    remove(links);
    snprintf(links, sizeof links, "%s/edges.bin", folder);
    remove(links);
    snprintf(links, sizeof links, "%s/continue.bin", folder);
    remove(links);
    snprintf(links, sizeof links, "%s/subtitles.bin", folder);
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

int main(void)
{
    const char *folder = "christie_test_files";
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
    expect("install", recomp_christie_install(folder) && strstr(alias_host, "voice.afs") != NULL);
    recomp_christie_set_enabled(true);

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
    const uint32_t lists = u(FILE_LISTS + CHRISTIE * 8u)[0];
    expect("her lists", lists >= XBOX_KERNEL_DATA_BASE && *b(COSTUME_ROWS + CHRISTIE) == 2u &&
        *(uint16_t *)(void *)b(lists) == 0x7f00u && *(uint16_t *)(void *)b(lists + 10u) == 0x7f03u &&
        *(uint16_t *)(void *)b(u(FILE_LISTS + CHRISTIE * 8u)[1] + 6u) == 0x7f13u &&
        *b(*u(COSTUME_IDS + CHRISTIE * 4u) + 1u) == 1u);

    /* Her life-bar faces: Kasumi's until imported, then runner sprites. */
    recomp_christie_install_assets();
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
    const uint64_t digest_no_continue = recomp_christie_digest();
    write_cameras(folder);
    write_throw_cameras(folder);
    write_continue(folder);
    write_command_list(folder);
    expect("digest covers continue.bin and command_list.bin",
        digest_no_continue != 0u && recomp_christie_digest() != digest_no_continue);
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
        *(uint16_t *)(void *)b(poses + 12u) == 0x0bu && *(uint16_t *)(void *)b(poses + 100u) == 2u);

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
        *(uint16_t *)(void *)b(panel + 0x83u * 12u + 10u) == 0x2au && *(uint16_t *)(void *)b(panel + 0x84u * 12u + 10u) == 0x2au);
    expect("her panel face", call(0x000bd240u, 1u, CHRISTIE, 0u, 0u) == 0x2a0083u &&
        call(0x000bd240u, 1u, KASUMI, 0u, 0u) == 0x2a0036u);
    *b(VIDEO_MODE_FLAGS) = 1u;
    expect("her other panel face", call(0x000bd240u, 1u, CHRISTIE, 0u, 0u) == 0x2a0084u);
    *b(VIDEO_MODE_FLAGS) = 0u;

    /* Her CPU AI reads entry 15 of its per-stat tables, which holds her moves. */
    call(0x00013df0u, 0u, 0u, 0u, 0u);
    expect("ai reply", ai_index == 15u && *(uint16_t *)(void *)b(AI_REPLY_MOVES + 30u) == 0xdfu);
    call(0x000149a0u, 0u, 0u, 0u, 0u);
    expect("ai comeback", ai_index == 0x1fu && *(uint16_t *)(void *)b(AI_COMEBACK_MOVES + 30u) == 0x185u &&
        *b(STAT_INDEX + CHRISTIE) == 0u);

    /* Her fights change no profile record; awards still run when she is only the CPU opponent. */
    call(0x00025450u, 0u, 0u, 0u, 0u);
    expect("stats skip her", stats_index == 15u && *b(STAT_INDEX + CHRISTIE) == 0u);
    *b(PLAYER_SIDE) = 0u;
    *b(PICKS) = KASUMI;
    *b(SIDE_CHARACTER) = KASUMI;
    *b(SIDE_CHARACTER + 0x94u) = CHRISTIE;
    call(0x000dc640u, 1u, 0u, 0u, 0u);
    expect("awards run when she is CPU opponent", awards == 1u);
    *b(PICKS) = CHRISTIE;
    call(0x000dc640u, 1u, 0u, 0u, 0u);
    call(0x000dc4c0u, 1u, 0u, 0u, 0u);
    expect("awards skip when player picked her", awards == 1u);
    *b(PICKS) = KASUMI;
    call(0x00297870u, 2u, 0u, 1u, 0u);
    expect("no Live board for her fights", boards == 0u);

    /* Unlock-preview check treats all her costumes as unlocked; single-play counts skip her. */
    expect("all costumes unlocked for her", call(0x000dbcc0u, 1u, CHRISTIE, 0u, 0u) == 1u && dbcc0_calls == 0u);
    expect("all costumes unlocked passes others through", call(0x000dbcc0u, 1u, KASUMI, 0u, 0u) == 0u && dbcc0_calls == 1u);
    call(0x000c48c0u, 1u, 0u, 0u, 0u);
    call(0x000c48c0u, 1u, 1u, 0u, 0u);
    expect("single plays skip her side only", single_play_calls == 1u);
    *u(0x0087cfa8u) = 0x00400000u; /* profile data */
    *b(STAT_INDEX + KASUMI) = 5u;
    *b(STAT_INDEX + CHRISTIE) = 2u; /* Zack's stat index */
    *u(0x00400000u + 0x2c68u + 4u * 5u) = 10u;
    *u(0x00400000u + 0x2c68u + 4u * 2u) = 20u;
    call(0x000c8040u, 1u, 0u, 0u, 0u);
    expect("match plays bump Kasumi but not Zack",
        match_play_calls == 1u && *u(0x00400000u + 0x2c68u + 4u * 5u) == 11u &&
        *u(0x00400000u + 0x2c68u + 4u * 2u) == 20u);
    *b(STAT_INDEX + CHRISTIE) = 0u;

    /* Time Attack Single appends her into the spare byte of 0x692b94. */
    for (unsigned i = 0u; i < 14u; ++i) *b(0x00692b94u + i) = (uint8_t)i;
    *b(0x00692b94u + 14u) = 0xffu;
    *b(0x00692b94u + 15u) = 0u;
    call(0x000ca010u, 0u, 0u, 0u, 0u);
    expect("time attack pool includes her", ta_calls == 1u &&
        *b(0x00692b94u + 14u) == CHRISTIE && *b(0x00692b94u + 15u) == 0xffu);

    /* Survival Single & Tag shuffle draws from the 15-fighter pool including her, without overflowing count. */
    const uint8_t stat_chars[15] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 12, 13, 0x11, 0x18, 0x15};
    memcpy(b(0x006959dcu), stat_chars, 15u);
    *b(0x008a3824u) = 14u;
    *b(0x008783ecu) = 0u;
    *b(TAG_MATCH) = 0u;
    *b(0x008a3a08u + 14u) = 0x5au; /* sentinel right past 14 entries */
    rand_seq = 0u;
    call(0x000c3f70u, 0u, 0u, 0u, 0u);
    bool saw_christie = false, saw_tengu = false, unique = true;
    for (unsigned i = 0u; i < 14u; ++i) {
        const uint8_t c = *b(0x008a3a08u + i);
        if (c == CHRISTIE) saw_christie = true;
        if (c == 0x11u) saw_tengu = true;
        for (unsigned j = i + 1u; j < 14u; ++j)
            if (*b(0x008a3a08u + j) == c) unique = false;
    }
    expect("survival single includes her without overflow",
        shuffle_calls == 0u && saw_christie && !saw_tengu && unique && *b(0x008a3a08u + 14u) == 0x5au);
    /* Tag Survival excludes active CPU opponents by character id (so Christie does not exclude Zack). */
    *b(TAG_MATCH) = 1u;
    *b(0x008a3824u) = 12u;
    *b(0x008783ecu) = 12u;
    *b(0x0087ae30u) = 1u; /* side 0 human -> side 1 CPU */
    *b(0x0087ae0cu + 7u) = CHRISTIE;
    *b(0x0087ae0cu + 8u) = 1u;
    rand_seq = 0u;
    call(0x000c3f70u, 0u, 0u, 0u, 0u);
    bool tag_has_christie = false, tag_has_zack = false;
    for (unsigned i = 0u; i < 12u; ++i) {
        if (*b(0x008a3a08u + i) == CHRISTIE) tag_has_christie = true;
        if (*b(0x008a3a08u + i) == 2u) tag_has_zack = true;
    }
    expect("survival tag excludes active Christie without excluding Zack", !tag_has_christie && tag_has_zack);
    *b(TAG_MATCH) = 0u;
    *b(0x0087ae0cu + 7u) = 0u;
    *b(0x0087ae0cu + 8u) = 0u;

    /* Time Attack Tag & Tag Battle inject her into the 5-pair ladder and track her own costume. */
    *b(0x0087ae30u) = 1u; /* side 0 human -> side 1 CPU */
    *b(0x0087ae0cu) = CHRISTIE;
    *b(0x0087d24cu) = 0u; /* player wears costume 0 -> CPU Christie gets costume 1 */
    *b(0x008783ecu) = 0u;
    *b(0x008a3924u) = 1u;
    rand_seq = 0u; /* slot 0 -> bout 0 first fighter */
    call(0x000c7770u, 0u, 0u, 0u, 0u);
    uint8_t tag_c = 0xffu;
    expect("time attack tag places her and avoids mirror costume",
        ta_tag_calls == 1u && *b(0x008a3a24u) == CHRISTIE &&
        recomp_christie_tag_costume(CHRISTIE, &tag_c) && tag_c == 1u &&
        *b(0x0087ae0cu + 7u) == CHRISTIE && *b(0x0087d24cu + 7u) == 1u &&
        *b(SIDE_CHARACTER + 0x94u) == CHRISTIE && *b(SIDE_CHARACTER + 0x94u + 1u) == 1u);
    /* Tag Battle preset run skips mirroring player's Christie; random-pairs run allows her. */
    *b(0x008a3acdu) = 0u;
    *b(0x008a3924u) = 1u;
    rand_seq = 1u;
    call(0x000c7410u, 0u, 0u, 0u, 0u);
    expect("tag battle preset skips player mirror", tag_battle_calls == 1u && *b(0x008a3a24u + 1u) == 1u);
    *b(0x008a3acdu) = 1u;
    *b(0x008a3924u) = 1u;
    rand_seq = 3u; /* slot 3 -> bout 1 partner */
    call(0x000c7410u, 0u, 0u, 0u, 0u);
    expect("tag battle random pairs places her", tag_battle_calls == 2u && *b(0x008a3a24u + 3u) == CHRISTIE);
    *b(0x0087ae0cu) = 0u;
    *b(0x0087ae0cu + 7u) = 0u;
    *b(0x0087d24cu + 7u) = 0u;

    /* A run the player made with her ranks nowhere, here or on Live. */
    call(0x000c1440u, 2u, RANKS, RESULT, 0u);
    call(0x002b4a70u, 0u, 0u, 0u, 0u);
    expect("others rank", ranked == 1u && captured == 1u);
    *b(PLAYER_SIDE) = 1u;
    *b(PICKS + 7u) = CHRISTIE;
    *u(RESULT) = 7u;
    expect("her run sets no record", call(0x000c1440u, 2u, RANKS, RESULT, 0u) == 0u && ranked == 1u &&
        *u(RANKS) == 0xffu && *u(RANKS + 12u) == 0xffu && *u(RESULT) == 0u);
    call(0x002b4a70u, 0u, 0u, 0u, 0u);
    expect("her run uploads nothing", captured == 1u);
    *b(PICKS + 7u) = 0u;

    /* Tag: her generic tag throw in the first and third kinds, her partner move, */
    const uint32_t throws = *u(0x006ac150u + 4u * CHRISTIE);
    expect("her tag throw", throws != 0u && *u(0x006ac220u + 4u * CHRISTIE) == throws &&
        *u(0x006ac1b8u + 4u * CHRISTIE) == 0u && *b(throws) == 0xffu &&
        *(uint16_t *)(void *)b(throws + 2u) == 0x190u && *(uint16_t *)(void *)b(throws + 4u) == 0xfff0u &&
        *(uint16_t *)(void *)b(throws + 14u) == 0xffffu && *(uint16_t *)(void *)b(0x006ac300u + 8u * CHRISTIE) == 0x192u);
    /* no pair motion patch, her tag AI moves, no tag play count for her team. */
    call(0x000d50d0u, 1u, 0u, 0u, 0u);
    expect("no pair patch", patch_index == 12u && *b(STAT_INDEX + CHRISTIE) == 0u);
    call(0x000d3e60u, 3u, 0u, CHRISTIE, KASUMI);
    expect("no pair patch to wait for", patch_index == 0x1cu && *b(STAT_INDEX + CHRISTIE) == 0u);
    *(uint16_t *)(void *)b(0x003c1ac4u) = 0x13fu;
    *u(0x007ca870u) = PLAYER;
    *b(PLAYER + 1u) = KASUMI;
    call(0x00016320u, 0u, 0u, 0u, 0u);
    expect("others' tag ai moves", tag_moves[0] == 0x13fu);
    *b(PLAYER + 1u) = CHRISTIE;
    call(0x00017e50u, 0u, 0u, 0u, 0u);
    expect("her tag ai moves", tag_moves[0] == 0x142u && tag_moves[1] == 0u && tag_moves[2] == 0x142u &&
        *(uint16_t *)(void *)b(0x003c1ac4u) == 0x13fu);
    *b(PLAYER + 1u) = 0u;
    call(0x000c4900u, 1u, 0u, 0u, 0u);
    *b(0x0087ae0cu + 7u + 1u) = CHRISTIE;
    call(0x000c4900u, 1u, 1u, 0u, 0u);
    expect("no tag play count for her team", tag_plays == 1u);
    *b(0x0087ae0cu + 8u) = 0u;

    /* Her throw links stand in for the table's first rows while it runs for her;
       the row kept for the side she threw moves to a copy that stays. */
    memset(b(LINK_TABLE), 0x77, 60u);
    *b(SIDE_CHARACTER) = KASUMI;
    call(0x001091b0u, 1u, 1u, 0u, 0u);
    const uint32_t kept = *u(LINK_KEPT);
    expect("her links", link_seen == 0x0161u && *b(LINK_TABLE) == 0x77u && *b(LINK_TABLE + 39u) == 0x77u &&
        kept >= XBOX_KERNEL_DATA_BASE && kept < XBOX_KERNEL_DATA_BASE + XBOX_KERNEL_DATA_SIZE &&
        *(uint16_t *)(void *)b(kept + 2u) == 0x0151u);
    call(0x001091b0u, 1u, 0u, 0u, 0u);
    expect("others' links", link_seen == 0x7777u && *u(LINK_KEPT + 4u) == LINK_TABLE + 20u);

    /* Her sound bank: bank 0x18, its file named by stat index 16 while the bank functions run,
       and her op 0x3f / op 0x58 shout tables renumbered to bank 0x18. */
    expect("her bank", *(uint16_t *)(void *)b(BANKS + CHRISTIE * 2u) == 0x1800u &&
        *(uint16_t *)(void *)b(BANK_FILES + 32u) == 0x7f04u);
    static const uint16_t expected_break[3] = {0x1801u, 0x1801u, 0x1801u};
    static const uint16_t expected_stage[6] = {0x1806u, 0x1819u, 0x1819u, 0x1806u, 0x1819u, 0x1819u};
    expect("her shout tables", memcmp(b(SHOUT_BREAK), expected_break, sizeof expected_break) == 0 &&
        memcmp(b(SHOUT_STAGE), expected_stage, sizeof expected_stage) == 0);
    call(0x000d46f0u, 2u, 0u, CHRISTIE, 0u);
    expect("her bank file", bank_index == 16u && *b(STAT_INDEX + CHRISTIE) == 0u);
    call(0x000d60a0u, 1u, 0u, 0u, 0u);
    expect("her bank preload", bank_index == 16u && *b(STAT_INDEX + CHRISTIE) == 0u);

    /* Her digest covers her files' bytes. */
    const uint64_t digest = recomp_christie_digest();
    char cat[256];
    snprintf(cat, sizeof cat, "%s/cos01.cat", folder);
    FILE *grown = fopen(cat, "ab");
    if (grown != NULL) { fputc(1, grown); fclose(grown); }
    expect("digest", digest != 0u && recomp_christie_digest() != digest);

    /* With Random last, she takes its cursor and Random the third-row one; not in Sparring itself. */
    *b(GRID + 15u * 20u) = 0xffu;
    call(0x0011e640u, 1u, VERSUS, 0u, 0u);
    expect("swapped with random", *u(CURSOR_COUNT) == 17u && *b(CURSOR_GRID_ROW + 15u) == 16u &&
        *b(CURSOR_GRID_ROW + 16u) == 15u && *b(CHARACTER_CURSOR + CHRISTIE) == 15u);
    call(0x0011e640u, 1u, SPARRING, 0u, 0u);
    expect("sparring: after random", *b(CURSOR_GRID_ROW + 15u) == 15u && *b(CURSOR_GRID_ROW + 16u) == 16u &&
        *b(CHARACTER_CURSOR + CHRISTIE) == 16u);
    *b(GRID + 15u * 20u) = 0x4fu;

    /* On Character Select a legend-only bar draws 12 px lower; elsewhere as it was. */
    *u(0x00e65a84u) = 480u;
    *u(0x0067b4b0u) = 2u;
    *u(0x00df5e08u) = 0x00442190u;
    *b(0x00df5dd8u) = 3u;
    *u(0x00442190u + 3u * 0x20u + 4u) = 0x0013c9b0u;
    call(0x000a0b70u, 0u, 0u, 0u, 0u);
    expect("legend lower", legend_height == 492u && *u(0x00e65a84u) == 480u);
    *u(0x0067b4b0u) = 0u;
    call(0x000a0b70u, 0u, 0u, 0u, 0u);
    expect("other bars unchanged", legend_height == 480u);

    /* Her DOA3 condition rows answer where the game's tables have none, even when
       sub_00108CB0 leaves non-zero upper bytes in EAX on AL=0: attack-throw 0x121
       and 214P whole-move tracking (0x6a8a48, class 3, move 0x11c). */
    const uint32_t her = 0x0087ae30u, victim = 0x0087ae30u + 0x94u;
    *b(her + 1u) = CHRISTIE;
    *b(her + 0x37u) = 2u;
    *(uint16_t *)(void *)b(her + 0x32u) = 0x121u;
    expect("her condition row", (call(0x00108cb0u, 3u, 0x006a8ae8u, her, her) & 0xffu) == 1u &&
        (call(0x00108cb0u, 3u, 0x006a8b28u, her, her) & 0xffu) == 0u);
    *b(her + 0x37u) = 3u;
    *(uint16_t *)(void *)b(her + 0x32u) = 0x11cu;
    expect("her 214P tracking row", (call(0x00108cb0u, 3u, 0x006a8a48u, her, her) & 0xffu) == 1u);
    *b(her + 1u) = KASUMI;
    *b(her + 0x37u) = 2u;
    *(uint16_t *)(void *)b(her + 0x32u) = 0x121u;
    expect("others' rows unchanged", (call(0x00108cb0u, 3u, 0x006a8ae8u, her, her) & 0xffu) == 0u);
    *b(her + 1u) = CHRISTIE;
    *b(victim + 0x37u) = 9u;
    *(uint16_t *)(void *)b(victim + 0x32u) = 0x285u;
    expect("her reaction row", (call(0x00108cb0u, 3u, 0x006a8b28u, her, victim) & 0xffu) == 1u);

    /* Like DOA3, her move 0x113 does not turn her after it hits. */
    *b(her + 0x37u) = 3u;
    *(uint16_t *)(void *)b(her + 0x32u) = 0x113u;
    turns = 0u;
    call(0x0010f230u, 2u, 0u, 1u, 0u);
    expect("her 0x113 unturned", turns == 0u && last_esp_delta == 4);
    call(0x0010f230u, 2u, 0u, 2u, 0u);
    *b(her + 1u) = KASUMI;
    call(0x0010f230u, 2u, 0u, 1u, 0u);
    expect("other turns unchanged", turns == 2u);
    *b(her + 1u) = CHRISTIE;

    /* continue_play_loser_line delegates for others and plays Christie's DOA3 line + subtitles. */
    for (uint32_t i = 0u; i < 6u; ++i) *u(CONTINUE_SUB_TABLE + 4u * i) = 0x00500000u + 0x10u * i;
    *b(MATCH_WINNER) = 0u; /* loser is side 1 */
    *b(her + 1u) = CHRISTIE;
    *b(victim + 1u) = KASUMI;
    *u(CONTINUE_DURATION) = 0u;
    call(0x000c6750u, 0u, 0u, 0u, 0u);
    expect("continue delegates for non-Christie loser",
        continue_orig_calls == 1u && sfx_queue_calls == 0u && continue_sub_calls == 0u && *u(CONTINUE_DURATION) == 0u);
    *b(her + 1u) = KASUMI;
    *b(victim + 1u) = CHRISTIE;
    call(0x000c6750u, 0u, 0u, 0u, 0u);
    bool subs_ok = true, subs_restored = true;
    for (uint32_t i = 0u; i < 6u; ++i) {
        const uint16_t want[3] = {(uint16_t)'L', (uint16_t)('0' + i), 0u};
        if (continue_sub_seen[i] < RUNNER_MEMORY || memcmp(b(continue_sub_seen[i]), want, sizeof want) != 0)
            subs_ok = false;
        if (*u(CONTINUE_SUB_TABLE + 4u * i) != 0x00500000u + 0x10u * i)
            subs_restored = false;
    }
    expect("continue plays Christie voice and subtitles",
        continue_orig_calls == 1u && sfx_queue_calls == 1u &&
        sfx_queue_args[0] == 1u && sfx_queue_args[1] == 0x8319u && sfx_queue_args[2] == 0u &&
        *u(CONTINUE_DURATION) == 0xb4u && continue_sub_calls == 1u &&
        continue_sub_args[0] == 0u && continue_sub_args[1] == 0xb4u &&
        subs_ok && subs_restored && last_esp_delta == 4);
    *b(her + 1u) = CHRISTIE;

    /* Command list / Exercise hooks swap stat slot 0 to Christie's relocated blob only for her. */
    const uint32_t zack_pages = 0x00445bacu, zack_counts = 0x00445bc8u;
    const uint32_t zack_title = 0x003c3d48u, zack_jp = 0x00446eb8u;
    *u(CMD_LIST_PAGES) = zack_pages;
    *u(CMD_LIST_COUNTS) = zack_counts;
    *u(CMD_LIST_TITLES) = zack_title;
    *u(CMD_LIST_JP_WIDTHS) = zack_jp;
    *b(her + 1u) = CHRISTIE;
    *b(victim + 1u) = KASUMI;
    cmd_list_calls = 0u;
    call(0x0028d580u, 1u, 1u, 0u, 0u); /* non-Christie side keeps Zack's slot 0 */
    expect("command list leaves non-Christie side on disc tables",
        cmd_list_calls == 1u && cmd_list_seen[0] == zack_pages && cmd_list_seen[1] == zack_counts &&
        cmd_list_seen[2] == zack_title && cmd_list_seen[3] == zack_jp);
    call(0x0028d580u, 1u, 0u, 0u, 0u); /* Christie side swaps slot 0 and restores after */
    const uint32_t her_pages = cmd_list_seen[0], her_counts = cmd_list_seen[1], her_title = cmd_list_seen[2];
    const uint32_t page0 = her_pages >= RUNNER_MEMORY ? *u(her_pages) : 0u;
    const uint32_t en_ptr = page0 >= RUNNER_MEMORY ? *u(page0) : 0u;
    const uint32_t inp_ptr = page0 >= RUNNER_MEMORY ? *u(page0 + 12u) : 0u;
    const uint32_t mv_ptr = page0 >= RUNNER_MEMORY ? *u(page0 + 20u) : 0u;
    const uint16_t want_title[] = {'C', 'H', 'R', 'I', 'S', 'T', 'I', 'E', 0u};
    const uint16_t want_en[] = {'J', 'a', 'b', 0u};
    const uint16_t want_inp[] = {'6', 'F', 0u};
    expect("command list relocates and swaps for Christie side",
        cmd_list_calls == 2u && her_pages >= RUNNER_MEMORY && her_counts >= RUNNER_MEMORY &&
        cmd_list_seen[3] == 0u && *b(her_counts) == 1u && *b(her_counts + 1u) == 0u &&
        memcmp(b(her_title), want_title, sizeof want_title) == 0 &&
        en_ptr >= RUNNER_MEMORY && memcmp(b(en_ptr), want_en, sizeof want_en) == 0 &&
        *u(page0 + 8u) == 0x31u &&
        inp_ptr >= RUNNER_MEMORY && memcmp(b(inp_ptr), want_inp, sizeof want_inp) == 0 &&
        mv_ptr >= RUNNER_MEMORY && *(uint16_t *)(void *)b(mv_ptr) == 0x0141u &&
        *(uint16_t *)(void *)b(mv_ptr - 2u) == 0xffffu &&
        *u(CMD_LIST_PAGES) == zack_pages && *u(CMD_LIST_COUNTS) == zack_counts &&
        *u(CMD_LIST_TITLES) == zack_title && *u(CMD_LIST_JP_WIDTHS) == zack_jp);
    /* Exercise character-based (0x28b590, 0x28b760), record-based (0x28b4c0) and remaining side hooks. */
    call(0x0028b590u, 3u, CHRISTIE, 0u, 0u);
    const bool next_todo_ok = cmd_list_seen[0] == her_pages && *u(CMD_LIST_PAGES) == zack_pages;
    call(0x0028b760u, 3u, KASUMI, 0u, 0u);
    const bool next_other_ok = cmd_list_seen[0] == zack_pages;
    call(0x0028b4c0u, 2u, her, 0u, 0u);
    const bool match_her_ok = cmd_list_seen[0] == her_pages && *u(CMD_LIST_PAGES) == zack_pages;
    call(0x0028b8f0u, 2u, 0u, 0u, 0u);
    const bool input_her_ok = cmd_list_seen[0] == her_pages && *u(CMD_LIST_PAGES) == zack_pages;
    call(0x0028b3a0u, 1u, 0u, 0u, 0u);
    call(0x0028d3c0u, 1u, 0u, 0u, 0u);
    call(0x0028d960u, 1u, 0u, 0u, 0u);
    expect("exercise and input command list hooks swap for Christie",
        next_todo_ok && next_other_ok && match_her_ok && input_her_ok &&
        cmd_list_seen[0] == her_pages && *u(CMD_LIST_PAGES) == zack_pages);

    /* Her 4P+K charge ends in its strike, as in DOA3; other moves as the game has them. */
    *(uint16_t *)(void *)b(her + 0x32u) = 0x116u;
    call(0x0010eff0u, 1u, 0u, 0u, 0u);
    expect("her charge ends in its strike", *(uint16_t *)(void *)b(her + 0x32u) == 0x117u);
    *(uint16_t *)(void *)b(her + 0x32u) = 0x115u;
    call(0x0010eff0u, 1u, 0u, 0u, 0u);
    expect("her other ends unchanged", *(uint16_t *)(void *)b(her + 0x32u) == 0x16au);
    *b(her + 1u) = KASUMI;
    *(uint16_t *)(void *)b(her + 0x32u) = 0x116u;
    call(0x0010eff0u, 1u, 0u, 0u, 0u);
    expect("others' ends unchanged", *(uint16_t *)(void *)b(her + 0x32u) == 0x16au);

    /* Optional DOA4 slope throws (edges.bin): no-op without edges.bin, then active for her throws only. */
    memset(b(0x004417f0u), 0x55, 56u);
    *(uint16_t *)(void *)b(0x004417f0u + 4u) = 0x0153u; /* Zack's row 0 move */
    *b(her + 1u) = CHRISTIE;
    *b(victim + 1u) = 0u; /* Zack */
    *b(her + 0x36u) = 0u; *b(her + 0x37u) = 4u;
    *b(victim + 0x36u) = 1u; *b(victim + 0x37u) = 10u;
    call(0x0010bec0u, 1u, 0u, 0u, 0u);
    call(0x0010ba60u, 2u, 0u, 0u, 0u);
    call(0x0010ebe0u, 0u, 0u, 0u, 0u);
    expect("no edges.bin leaves ledge table alone",
        ledge_try_seen == 0x0153u && ledge_phase_seen == 0x0153u && ledge_fall_seen == 0x0153u);
    const uint64_t digest_no_edges = recomp_christie_digest();
    write_edges(folder);
    expect("reinstall with edges.bin", recomp_christie_install(folder) && recomp_christie_digest() != digest_no_edges);
    call(0x0010bec0u, 1u, 0u, 0u, 0u);
    expect("ledge_try swaps for her and restores",
        ledge_try_seen == 0x01aau && *(uint16_t *)(void *)b(0x004417f0u + 4u) == 0x0153u);
    call(0x0010bec0u, 1u, 1u, 0u, 0u);
    expect("ledge_try keeps Zack's rows", ledge_try_seen == 0x0153u);
    call(0x0010ba60u, 2u, 0u, 0u, 0u);
    expect("ledge_phase swaps for her attacker", ledge_phase_seen == 0x01aau);
    call(0x0010ba60u, 2u, 1u, 0u, 0u);
    expect("ledge_phase swaps for her victim", ledge_phase_seen == 0x01aau);
    call(0x0010ebe0u, 0u, 0u, 0u, 0u);
    expect("ledge_fall swaps when she throws", ledge_fall_seen == 0x01aau);
    /* When Zack throws Christie, his rows at slots 0..1 stay untouched. */
    *b(her + 0x36u) = 1u; *b(her + 0x37u) = 10u;
    *b(victim + 0x36u) = 0u; *b(victim + 0x37u) = 4u;
    call(0x0010ba60u, 2u, 0u, 0u, 0u);
    call(0x0010ebe0u, 0u, 0u, 0u, 0u);
    expect("Zack throwing Christie keeps Zack's ledge rows",
        ledge_phase_seen == 0x0153u && ledge_fall_seen == 0x0153u);
    /* end_move chains e1/e2 -> fall -> land for Christie (class 4) and her victim (class 10). */
    *b(her + 0x36u) = 0u; *b(her + 0x37u) = 4u;
    *b(victim + 0x36u) = 1u; *b(victim + 0x37u) = 10u;
    *(uint16_t *)(void *)b(her + 0x32u) = 0x1aau;
    expect("e1 chains to fall", call(0x0010eff0u, 1u, 0u, 0u, 0u) == 0u && *(uint16_t *)(void *)b(her + 0x32u) == 0x1aeu);
    *(uint16_t *)(void *)b(her + 0x32u) = 0x1acu;
    expect("e2 chains to fall", call(0x0010eff0u, 1u, 0u, 0u, 0u) == 0u && *(uint16_t *)(void *)b(her + 0x32u) == 0x1aeu);
    *(uint16_t *)(void *)b(her + 0x32u) = 0x1aeu;
    expect("fall chains to land", call(0x0010eff0u, 1u, 0u, 0u, 0u) == 0u && *(uint16_t *)(void *)b(her + 0x32u) == 0x1b0u);
    *(uint16_t *)(void *)b(victim + 0x32u) = 0x1abu;
    expect("victim e1+1 chains to fall+1", call(0x0010eff0u, 1u, 1u, 0u, 0u) == 0u && *(uint16_t *)(void *)b(victim + 0x32u) == 0x1afu);
    *(uint16_t *)(void *)b(victim + 0x32u) = 0x1afu;
    expect("victim fall+1 chains to land+1", call(0x0010eff0u, 1u, 1u, 0u, 0u) == 0u && *(uint16_t *)(void *)b(victim + 0x32u) == 0x1b1u);
    /* White Storm fup (0x1b2/0x1b3) extends DOA4's -6.03m drop by -11.82m across frames 25..51. */
    const uint32_t pose = 0x00c00200u;
    float px = 0.0f, py0 = 0.0f, py4 = 0.0f;
    *(uint16_t *)(void *)b(her + 0x32u) = 0x1b2u;
    call(0x000e3df0u, 3u, 0u, pose, 25u);
    memcpy(&py0, b(pose + 0x04u), 4u);
    expect("fup frame 25 unchanged", py0 == 1.0f);
    call(0x000e3df0u, 3u, 0u, pose, 38u);
    memcpy(&px, b(pose), 4u);
    memcpy(&py0, b(pose + 0x04u), 4u);
    memcpy(&py4, b(pose + 0xa4u), 4u);
    expect("fup frame 38 midpoint quadratic drop", px == 2.0f && py0 > -1.96f && py0 < -1.95f && py4 == py0);
    call(0x000e3df0u, 3u, 0u, pose, 51u);
    memcpy(&py0, b(pose + 0x04u), 4u);
    memcpy(&py4, b(pose + 0xa4u), 4u);
    expect("fup frame 51 full extra drop on thrower", py0 > -10.83f && py0 < -10.81f && py4 == py0);
    *(uint16_t *)(void *)b(victim + 0x32u) = 0x1b3u;
    call(0x000e3df0u, 3u, 1u, pose, 114u);
    memcpy(&py0, b(pose + 0x04u), 4u);
    memcpy(&py4, b(pose + 0xa4u), 4u);
    expect("fup frame 114 holds extra drop on victim", py0 > -10.83f && py0 < -10.81f && py4 == py0);
    *(uint16_t *)(void *)b(her + 0x32u) = 0x1b0u;
    call(0x000e3df0u, 3u, 0u, pose, 51u);
    memcpy(&py0, b(pose + 0x04u), 4u);
    expect("land move untouched by fup drop", py0 == 1.0f);
    /* White Storm lower ice cavern (stage 3) fall camera hooks (0x2f120 / 0x2f2e0). */
    *b(0x008783a9u) = 1u;
    *b(0x0087cfa4u + 0u) = 0u;
    *b(0x0087cfa4u + 1u) = 3u;
    *b(her + 1u) = CHRISTIE; *b(her + 0x36u) = 0u; *b(her + 0x37u) = 4u;
    *(uint16_t *)(void *)b(her + 0x32u) = 0x1b2u;
    stage_drop_has_result = 0u; stage_drop_cam_result = 0xffffffffu;
    expect("White Storm stage 3 fall cam matches Christie fup",
        call(0x0002f120u, 0u, 0u, 0u, 0u) == 1u && call(0x0002f2e0u, 0u, 0u, 0u, 0u) == 0x74u);
    stage_drop_has_result = 1u; stage_drop_cam_result = 0x1d1u;
    expect("White Storm stage 3 preserves original hit",
        call(0x0002f120u, 0u, 0u, 0u, 0u) == 1u && call(0x0002f2e0u, 0u, 0u, 0u, 0u) == 0x1d1u);
    stage_drop_has_result = 0u; stage_drop_cam_result = 0xffffffffu;
    *b(her + 0x36u) = 1u; /* victim, not thrower */
    expect("White Storm stage 3 ignores Christie as victim",
        call(0x0002f120u, 0u, 0u, 0u, 0u) == 0u && call(0x0002f2e0u, 0u, 0u, 0u, 0u) == 0xffffffffu);
    *b(her + 0x36u) = 0u; *b(0x008783a9u) = 0u; /* stage 0 (upper), not stage 3 */
    expect("White Storm stage 0 untouched",
        call(0x0002f120u, 0u, 0u, 0u, 0u) == 0u && call(0x0002f2e0u, 0u, 0u, 0u, 0u) == 0xffffffffu);
    *b(her + 1u) = 0u; *b(her + 0x36u) = 0u; *b(her + 0x37u) = 0u;

    /* With edges.bin present, install_cameras clones DOA2U's stage-specific Camera A
       (above-slope chase) rows from Tina (0x168 -> e1, plus 0x16a -> e2 for stages Jann
       lacks) and Jann Lee (0x144 -> e2, skipping generic stage -1 and Camera B rows). */
    const uint32_t tina_cams = 0x00c10000u, jann_cams = 0x00c10200u;
    memset(b(tina_cams), 0, 8u * 20u);
    memset(b(jann_cams), 0, 5u * 20u);
    const struct { uint32_t base; uint32_t idx; uint16_t mv; int16_t st; int16_t area; uint16_t scr; } donor_cams[] = {
        {tina_cams, 0u, 0x0168u,  0,  1, 0x04fbu}, /* Tina e1 White Storm A (kept) */
        {tina_cams, 1u, 0x0168u,  0,  1, 0x04fdu}, /* Tina e1 White Storm B (deduped) */
        {tina_cams, 2u, 0x0168u, 18, -1, 0x04ffu}, /* Tina e1 extra stage A (kept) */
        {tina_cams, 3u, 0x016au,  0,  1, 0x053bu}, /* Tina e2 White Storm (overridden by Jann) */
        {tina_cams, 4u, 0x016au, 18, -1, 0x053fu}, /* Tina e2 extra stage A (kept) */
        {tina_cams, 5u, 0x016au, 18, -1, 0x0541u}, /* Tina e2 extra stage B (deduped) */
        {jann_cams, 0u, 0x0144u,  0,  1, 0x062au}, /* Jann e2 White Storm A (kept) */
        {jann_cams, 1u, 0x0144u,  0,  1, 0x062cu}, /* Jann e2 White Storm B (deduped) */
        {jann_cams, 2u, 0x0144u, -1, -1, 0x0714u}, /* Jann generic fallback (skipped) */
    };
    for (size_t i = 0u; i < sizeof donor_cams / sizeof donor_cams[0]; ++i) {
        const uint32_t r = donor_cams[i].base + donor_cams[i].idx * 20u;
        *(uint16_t *)(void *)b(r + 2u) = donor_cams[i].mv;
        *(int16_t *)(void *)b(r + 8u) = donor_cams[i].st;
        *(int16_t *)(void *)b(r + 10u) = donor_cams[i].area;
        *(uint16_t *)(void *)b(r + 12u) = 3u;
        *(uint16_t *)(void *)b(r + 14u) = donor_cams[i].scr;
        *(uint16_t *)(void *)b(r + 16u) = 113u;
    }
    *(uint16_t *)(void *)b(tina_cams + 6u * 20u) = 2u;
    *(uint16_t *)(void *)b(jann_cams + 3u * 20u) = 2u;
    *u(MOVE_CAMERAS + 4u * 1u) = tina_cams;
    *u(MOVE_CAMERAS + 4u * 2u) = jann_cams;
    recomp_christie_set_enabled(false);
    call(0x0011e640u, 1u, VERSUS, 0u, 0u);
    recomp_christie_install_assets();
    recomp_christie_set_enabled(true);
    call(0x0011e640u, 1u, VERSUS, 0u, 0u);
    const uint32_t her_cams = *u(MOVE_CAMERAS + 4u * CHRISTIE);
    /* Expect 2 throw_cameras.bin rows + 4 cloned Camera A slope rows: e1(0,1)=0x4fb,
       e1(18,-1)=0x4ff, e2(0,1)=0x62a (Jann A), e2(18,-1)=0x53f (Tina A), then state==2. */
    bool slope_cams_ok = her_cams != 0u;
    const struct { uint16_t mv; int16_t st; int16_t area; uint16_t scr; } want_cams[] = {
        {0x01aau,  0,  1, 0x04fbu},
        {0x01aau, 18, -1, 0x04ffu},
        {0x01acu,  0,  1, 0x062au},
        {0x01acu, 18, -1, 0x053fu},
    };
    for (size_t i = 0u; slope_cams_ok && i < sizeof want_cams / sizeof want_cams[0]; ++i) {
        const uint32_t r = her_cams + (2u + (uint32_t)i) * 20u;
        slope_cams_ok = *(uint16_t *)(void *)b(r) == 0u &&
            *(uint16_t *)(void *)b(r + 2u) == want_cams[i].mv &&
            *(int16_t *)(void *)b(r + 8u) == want_cams[i].st &&
            *(int16_t *)(void *)b(r + 10u) == want_cams[i].area &&
            *(uint16_t *)(void *)b(r + 14u) == want_cams[i].scr;
    }
    slope_cams_ok = slope_cams_ok && *(uint16_t *)(void *)b(her_cams + 6u * 20u) == 2u;
    expect("slope throws clone Camera A rows from Tina e1 and Jann/Tina e2", slope_cams_ok);

    /* When the disc camera tables contain the donor slope script (and its SCRIPT_ALT
       mirror), install_cameras clones them and raises TGT (+0.80) and EYE (+0.40)
       from the slope-cut frame onward while leaving upper-ledge keyframes untouched. */
    const uint32_t s_scr_tbl = *u(CAMERA_SCRIPTS);
    const uint32_t s_ch0_tbl = *u(CAMERA_SCRIPTS + 8u);
    const uint32_t s_ch1_tbl = *u(CAMERA_SCRIPTS + 16u);
    /* Re-read disc tables by disabling Christie first. */
    recomp_christie_set_enabled(false);
    call(0x0011e640u, 1u, VERSUS, 0u, 0u);
    (void)s_scr_tbl; (void)s_ch0_tbl; (void)s_ch1_tbl;
    const uint32_t d_scr_n = *u(CAMERA_SCRIPT_COUNT);
    const uint32_t d_scr_tbl = *u(CAMERA_SCRIPTS);
    const uint32_t d_ch0_tbl = *u(CAMERA_SCRIPTS + 8u);
    const uint32_t d_ch1_tbl = *u(CAMERA_SCRIPTS + 16u);
    const uint32_t mock_base = 0x00c11000u;
    const uint32_t mock_scr0 = mock_base, mock_scr1 = mock_base + 0x40u;
    const uint32_t mock_ch0 = mock_base + 0x80u, mock_ch1 = mock_base + 0x100u;
    /* Script 0 -> alt=1, ch0=0, ch1=0, end; Script 1 -> ch0=0, ch1=0, end. */
    uint32_t *w = u(mock_scr0);
    w[0] = (3u << 16) | 12u; w[1] = 4u; w[2] = 1u;
    w[3] = (3u << 16) | 13u; w[4] = 0u; w[5] = 0u;
    w[6] = (3u << 16) | 13u; w[7] = 1u; w[8] = 0u;
    w[9] = (1u << 16) | 20u;
    w = u(mock_scr1);
    w[0] = (3u << 16) | 13u; w[1] = 0u; w[2] = 0u;
    w[3] = (3u << 16) | 13u; w[4] = 1u; w[5] = 0u;
    w[6] = (1u << 16) | 20u;
    /* Stream ch0 (TGT): t=0 op=2 (y=1.0 -> 2.0), wait 65, t=65 op=2 (y=0.0 -> -5.0), end. */
    const float pre0 = 1.0f, pre1 = 2.0f, post0 = 0.0f, post1 = -5.0f;
    w = u(mock_ch0);
    w[0] = (9u << 16) | 2u; w[1] = 40u; w[2] = 0u;
    memcpy(&w[4], &pre0, 4u); memcpy(&w[7], &pre1, 4u);
    w[9] = (2u << 16) | 8u; w[10] = 65u;
    w[11] = (9u << 16) | 2u; w[12] = 50u; w[13] = 0u;
    memcpy(&w[15], &post0, 4u); memcpy(&w[18], &post1, 4u);
    w[20] = (1u << 16) | 9u;
    /* Stream ch1 (EYE): identical shape so cut_t=65. */
    memcpy(b(mock_ch1), b(mock_ch0), 21u * 4u);
    const uint32_t save_s0 = *u(d_scr_tbl), save_s1 = *u(d_scr_tbl + 4u);
    const uint32_t save_c0 = *u(d_ch0_tbl), save_c1 = *u(d_ch1_tbl);
    *u(d_scr_tbl) = mock_scr0; *u(d_scr_tbl + 4u) = mock_scr1;
    *u(d_ch0_tbl) = mock_ch0; *u(d_ch1_tbl) = mock_ch1;
    *(uint16_t *)(void *)b(jann_cams + 14u) = 0u; /* point Jann e2 White Storm at mock script 0 */
    recomp_christie_install_assets();
    recomp_christie_set_enabled(true);
    call(0x0011e640u, 1u, VERSUS, 0u, 0u);
    const uint32_t her_cams2 = *u(MOVE_CAMERAS + 4u * CHRISTIE);
    const uint16_t mapped_scr = *(uint16_t *)(void *)b(her_cams2 + 4u * 20u + 14u);
    const uint32_t cur_scr_tbl = *u(CAMERA_SCRIPTS);
    const uint32_t cur_ch0_tbl = *u(CAMERA_SCRIPTS + 8u);
    const uint32_t cur_ch1_tbl = *u(CAMERA_SCRIPTS + 16u);
    bool lifted_ok = mapped_scr >= d_scr_n && mapped_scr < *u(CAMERA_SCRIPT_COUNT);
    if (lifted_ok) {
        const uint32_t csp = *u(cur_scr_tbl + mapped_scr * 4u);
        const uint32_t alt_id = *u(csp + 8u);
        const uint32_t c0_id = *u(csp + 20u), c1_id = *u(csp + 32u);
        const uint32_t cp0 = *u(cur_ch0_tbl + c0_id * 4u);
        const uint32_t cp1 = *u(cur_ch1_tbl + c1_id * 4u);
        float t_pre, t_post0, t_post1, e_pre, e_post0, e_post1;
        memcpy(&t_pre, b(cp0 + 16u), 4u);
        memcpy(&t_post0, b(cp0 + 44u + 16u), 4u);
        memcpy(&t_post1, b(cp0 + 44u + 28u), 4u);
        memcpy(&e_pre, b(cp1 + 16u), 4u);
        memcpy(&e_post0, b(cp1 + 44u + 16u), 4u);
        memcpy(&e_post1, b(cp1 + 44u + 28u), 4u);
        lifted_ok = alt_id == (uint32_t)mapped_scr + 1u &&
            t_pre == pre0 && e_pre == pre0 &&
            t_post0 > 0.79f && t_post0 < 0.81f &&
            t_post1 > -4.21f && t_post1 < -4.19f &&
            e_post0 > 0.39f && e_post0 < 0.41f &&
            e_post1 > -4.61f && e_post1 < -4.59f;
    }
    expect("cloned slope camera scripts lift TGT (+0.80) and EYE (+0.40) after cut_t", lifted_ok);
    *u(d_scr_tbl) = save_s0; *u(d_scr_tbl + 4u) = save_s1;
    *u(d_ch0_tbl) = save_c0; *u(d_ch1_tbl) = save_c1;
    *u(MOVE_CAMERAS + 4u * 1u) = 0u;
    *u(MOVE_CAMERAS + 4u * 2u) = 0u;
    *b(victim + 1u) = 0u; *b(victim + 0x36u) = 0u; *b(victim + 0x37u) = 0u;

    /* Op 0x13 with 0x8000 on its move tests the side's previous move. */
    const uint32_t operand = 0x00c00000u, state = 0x00c00100u;
    *b(operand) = 0x05u;
    *b(operand + 1u) = 0x80u;
    *b(0x007ca98cu) = 1u;
    *(uint16_t *)(void *)b(0x007caa2cu + 2u) = 5u;
    *u(state) = operand + 1u;
    *b(state + 4u) = 0u;
    call(0x0001a5b0u, 1u, state, 0u, 0u);
    expect("previous move matches", *u(state) == operand - 1u && *b(state + 4u) == 0u &&
        own_move_tests == 0u && last_esp_delta == 4);
    *(uint16_t *)(void *)b(0x007caa2cu + 2u) = 6u;
    *u(state) = operand + 1u;
    call(0x0001a5b0u, 1u, state, 0u, 0u);
    expect("previous move differs", *u(state) == operand - 1u && *b(state + 4u) == 1u &&
        own_move_tests == 0u && last_esp_delta == 4);
    *b(operand + 1u) = 0u;
    *u(state) = operand + 1u;
    call(0x0001a5b0u, 1u, state, 0u, 0u);
    expect("current move test unchanged", own_move_tests == 1u);

    /* fighter_timers_update populates 0x8a6cfc[side] with pelvis_y - floor_y while she fights. */
    const float p0[3] = {2.0f, 3.5f, 1.0f}, p1[3] = {-4.0f, 1.25f, 2.0f};
    memcpy(b(0x00879410u), p0, sizeof p0);
    memcpy(b(0x00879610u), p1, sizeof p1);
    *u(0x008a6cfcu) = *u(0x008a6d00u) = 0u;
    *b(0x008783c9u) = 0u;
    *b(her + 1u) = CHRISTIE;
    *b(victim + 1u) = KASUMI;
    recomp_runtime.fpu_top = 3u;
    call(0x000e6090u, 0u, 0u, 0u, 0u);
    float h0 = 0.0f, h1 = 0.0f;
    memcpy(&h0, b(0x008a6cfcu), 4u);
    memcpy(&h1, b(0x008a6d00u), 4u);
    expect("airborne height blend populated", timers_calls == 1u && h0 == 2.5f && h1 == 1.25f &&
        recomp_runtime.fpu_top == 3u);
    *u(0x008a6cfcu) = *u(0x008a6d00u) = 0u;
    *b(0x008783c9u) = 1u;
    call(0x000e6090u, 0u, 0u, 0u, 0u);
    expect("suspended leaves height zero", *u(0x008a6cfcu) == 0u && *u(0x008a6d00u) == 0u);
    *b(0x008783c9u) = 0u;
    *b(her + 1u) = KASUMI;
    call(0x000e6090u, 0u, 0u, 0u, 0u);
    expect("non-christie match leaves height zero", *u(0x008a6cfcu) == 0u && *u(0x008a6d00u) == 0u);

    /* Switched off, the disc's tables are back. */
    recomp_christie_set_enabled(false);
    call(0x0011e640u, 1u, VERSUS, 0u, 0u);
    expect("off again", *u(CURSOR_COUNT) == 16u && *b(CHARACTER_ICON + CHRISTIE) == 0xfeu &&
        u(FILE_LISTS + CHRISTIE * 8u)[0] == 0x00693420u && *b(COSTUME_ROWS + CHRISTIE) == 1u &&
        *u(FACE_TABLE + 4u * CHRISTIE) == 0x10077u && *u(FACE_TABLE_ALT + 4u * CHRISTIE) == 0x10086u);
    call(0x000d46f0u, 2u, 0u, CHRISTIE, 0u);
    expect("off: disc collisions", *u(COLLISIONS + 4u * CHRISTIE) == 0x006ab8f8u &&
        *u(PREVIEW_CAMERA + 4u * CHRISTIE) == 0x1dcu && *u(PREVIEW_CONFIRM_CAMERA + 4u * CHRISTIE) == 0x1dcu &&
        *u(CAMERA_SCRIPTS + 8u) == STREAM_TABLES && *u(CAMERA_SCRIPT_COUNT + 32u) == 0x40u &&
        *u(POSE_CAMERAS + 4u * CHRISTIE) == 0x0062e870u &&
        *u(MOVE_CAMERAS + 4u * CHRISTIE) == 0x0062f734u &&
        *u(CAMERA_SCRIPTS) == SCRIPT_TABLE && *u(CAMERA_SCRIPT_COUNT) == 0x200u &&
        *u(SPRITE_GROUPS + 0x2au * 4u) == PANEL_TABLE && *u(0x006ac150u + 4u * CHRISTIE) == 0x006ac140u &&
        *(uint16_t *)(void *)b(0x006ac300u + 8u * CHRISTIE) == 0xffffu &&
        *(uint16_t *)(void *)b(0x006ac8bcu + 2u * CHRISTIE) == 0xffffu &&
        *(uint16_t *)(void *)b(0x006ac8f0u + 2u * CHRISTIE) == 0xffffu);
    expect("off: disc bank", *(uint16_t *)(void *)b(BANKS + CHRISTIE * 2u) == 0x1000u &&
        *(uint16_t *)(void *)b(BANK_FILES + 32u) == 0x0503u && bank_index == 0u);
    static const uint16_t disc_break[3] = {0x1000u, 0x1000u, 0x1000u};
    static const uint16_t disc_stage[6] = {0x1001u, 0x100cu, 0x100cu, 0x1001u, 0x100cu, 0x100cu};
    expect("off: disc shout tables", memcmp(b(SHOUT_BREAK), disc_break, sizeof disc_break) == 0 &&
        memcmp(b(SHOUT_STAGE), disc_stage, sizeof disc_stage) == 0);
    *b(MATCH_WINNER) = 0u;
    *b(victim + 1u) = CHRISTIE;
    call(0x000c6750u, 0u, 0u, 0u, 0u);
    expect("off: continue delegates", continue_orig_calls == 2u && sfx_queue_calls == 1u && continue_sub_calls == 1u);
    call(0x000ca010u, 0u, 0u, 0u, 0u);
    call(0x000c3f70u, 0u, 0u, 0u, 0u);
    expect("off: opponent pools restored", *b(0x00692b94u + 14u) == 0xffu && *b(0x00692b94u + 15u) == 0u &&
        shuffle_calls == 1u && !recomp_christie_tag_costume(CHRISTIE, &tag_c));

    recomp_christie_set_enabled(true);
    expect("older import uses Helena's disc bank", call(0xd6f60u, 3u, 0x20u, BUFFER, 0u) == 0u);
    write_gameplay(folder);
    const uint64_t before_subs = recomp_christie_digest();
    write_subtitles(folder, true);
    recomp_christie_install_assets();
    call(0x11e640u, 1u, SPARRING, 0u, 0u);
    expect("bad subtitle offset rejects the whole file", *u(0x690348u + CHRISTIE * 4u) == 0x69032cu);
    write_subtitles(folder, false);
    expect("digest includes subtitles", before_subs != recomp_christie_digest());
    *u(0x68fa10u) = 123u;
    *u(0x690b18u) = 456u;
    recomp_christie_install_assets();
    *b(GRID + 15u * 20u) = 0xffu;
    call(0x11e640u, 1u, SPARRING, 0u, 0u);
    *cursor = 7u;
    pad = 1;
    pick_slot = 1u;
    call(0x123760u, 2u, 0u, RECORD, 0u);
    call(0x137530u, 0u, 0u, 0u, 0u);
    expect("dummy and random can pick her", *cursor == 15u && shown_character == CHRISTIE &&
        *b(CHARACTER_CURSOR + CHRISTIE) == 15u && random_count == 17u);
    *b(0xeb8680u) = 1u;
    *b(SIDE_CHARACTER) = CHRISTIE;
    *b(SIDE_CHARACTER + 0x94u) = CHRISTIE;
    *u(0x7ca870u) = SIDE_CHARACTER + 0x94u - 1u;
    *u(0x445310u) = 77u;
    const uint32_t dummy_calls[] = {0x28a110u, 0x28a8d0u, 0x97c90u, 0x292050u};
    for (unsigned i = 0; i < 4u; ++i) {
        call(dummy_calls[i], 0u, 0u, 0u, 0u);
        expect("dummy actions and labels", seen_action == 0x4406u && seen_combos >= RUNNER_MEMORY &&
            *u(seen_combos) == 21u && *b(*u(seen_combos + 4u)) == 'P' && *u(0x445310u) == 77u);
    }
    *b(SIDE_CHARACTER + 0x94u) = KASUMI;
    call(0x28a110u, 0u, 0u, 0u, 0u);
    expect("stock dummy", seen_combos == 77u);
    *b(SIDE_CHARACTER - 1u) = 1u;
    *b(SIDE_CHARACTER + 0x94u - 1u) = 0u;
    *b(PICKS) = KASUMI;
    *b(PICKS + 1u) = CHRISTIE;
    *u(0x442078u) = 123u;
    *b(CHARACTER_ICON) = 0u;
    call(0x129f00u, 0u, 0u, 0u, 0u);
    expect("tag partner name", seen_name == 0x3c3c06u && *u(0x442078u) == 123u);
    *b(PICKS) = CHRISTIE;
    *b(PICKS + 1u) = KASUMI;
    *b(CHARACTER_ICON + KASUMI) = 5u;
    call(0x12a100u, 0u, 0u, 0u, 0u);
    expect("tag lead's partner", seen_partner == KASUMI);
    const uint32_t win_list = *u(0x6ad958u + CHRISTIE * 4u);
    expect("poses and camera", win_list >= RUNNER_MEMORY && *b(win_list + 2u) == 0xd7u &&
        *u(0x6adcf0u + CHRISTIE * 4u) == win_list + 16u &&
        *u(0x6ae098u + CHRISTIE * 4u) == win_list + 108u &&
        *b(*u(POSE_CAMERAS + CHRISTIE * 4u) + 192u) == 12u);
    expect("tag poses for both leads", *b(*u(0x6ae360u + CHRISTIE * 4u)) == HELENA &&
        *b(*u(0x6ae738u + HELENA * 4u)) == CHRISTIE);
    const uint32_t wins = *u(0x690348u + CHRISTIE * 4u), intros = *u(0x691088u + CHRISTIE * 4u);
    const uint32_t hw = *u(0x690348u + HELENA * 4u), hi = *u(0x691088u + HELENA * 4u);
    expect("subtitle lists relocate all languages and terminate", wins >= RUNNER_MEMORY && intros >= RUNNER_MEMORY &&
        *b(*u(wins + 20u)) == 'F' && *b(*u(intros)) == 'K' &&
        (*u(wins + 9u * 28u + 24u) & 0xffffu) == 0xffffu && (*u(intros + 9u * 28u + 24u) & 0xffffu) == 0xffffu);
    expect("partner subtitles retain Helena's other pairs", hw >= RUNNER_MEMORY && hi >= RUNNER_MEMORY &&
        *b(*u(hw)) == 'J' && *b(*u(hi)) == 'T' && *u(hw + 28u) == 123u && *u(hi + 28u) == 456u);
    {
        const uint32_t op = 0x00530000u;
        *u(0x008a9730u) = 0u;
        *b(0x008a8c78u + 0x56u) = 0u;
        *b(0x008a8c78u + 0x58u) = 0u;
        *b(0x00878394u) = 1u;
        *u(0x008a3ad0u) = 0u;
        *b(SIDE_CHARACTER) = HELENA;
        *(uint16_t *)(void *)b(0x0087ae30u + 0x32u) = 0x1c1u;
        *(uint16_t *)(void *)b(op + 2u) = 0x830du;
        partner_voice_calls = intro_sub_calls = win_sub_calls = 0u;
        call(0x000ee420u, 1u, op, 0u, 0u);
        expect("Helena-lead tag intro partner voice triggers intro subtitle",
            partner_voice_calls == 1u && intro_sub_calls == 1u &&
            sub_seen_side == 0u && sub_seen_char == HELENA && sub_seen_move == 0x1c1u);
        *b(0x00878394u) = 5u;
        *u(0x008a3ad0u) = 1u;
        *b(SIDE_CHARACTER) = CHRISTIE;
        *(uint16_t *)(void *)b(0x0087ae30u + 0x32u) = 0xe2u;
        *(uint16_t *)(void *)b(op + 2u) = 0x831du;
        call(0x000ee420u, 1u, op, 0u, 0u);
        expect("Christie-lead tag win partner voice triggers Helena subtitle and keeps lead move",
            win_sub_calls == 1u && sub_seen_char == HELENA && sub_seen_move == 0x1c2u &&
            *b(SIDE_CHARACTER) == CHRISTIE &&
            *(uint16_t *)(void *)b(0x0087ae30u + 0x32u) == 0xe2u &&
            *(uint16_t *)(void *)b(0x008a31a8u) == 0xe2u);
        *b(SIDE_CHARACTER) = HELENA;
        *(uint16_t *)(void *)b(0x0087ae30u + 0x32u) = 0x1c2u;
        *(uint16_t *)(void *)b(op + 2u) = 0x8300u;
        call(0x000ee420u, 1u, op, 0u, 0u);
        expect("Helena-lead tag win partner voice triggers Christie subtitle and keeps lead move",
            win_sub_calls == 2u && sub_seen_char == CHRISTIE && sub_seen_move == 0xe2u &&
            *b(SIDE_CHARACTER) == HELENA &&
            *(uint16_t *)(void *)b(0x0087ae30u + 0x32u) == 0x1c2u &&
            *(uint16_t *)(void *)b(0x008a31a8u) == 0x1c2u);
        *b(0x008a8c78u + 0x56u) = 1u;
        call(0x000ee420u, 1u, op, 0u, 0u);
        expect("muted partner skips subtitle", win_sub_calls == 2u);
        *b(0x008a8c78u + 0x56u) = 0u;
        *b(SIDE_CHARACTER) = CHRISTIE;
        /* 6F+K pose_sample smoothsteps full 180 deg across frames 24..44 (zero slide on standup). */
        const uint32_t pose_buf = 0x00540000u;
        *u(0x008a7550u) = 0x11112222u;
        *u(0x008a75e8u) = 0x33334444u;
        *b(0x0087d248u) = 1u;
        *(uint16_t *)(void *)b(0x0087ae30u + 0x32u) = 0x128u;
        pelvis_rot_calls = limb_rot_calls = 0u;
        call(0x000e3df0u, 3u, 0u, pose_buf, 23u);
        expect("6F+K pose untouched before frame 24", pelvis_rot_calls == 0u && limb_rot_calls == 0u);
        call(0x000e3df0u, 3u, 0u, pose_buf, 24u);
        expect("6F+K pose smoothsteps at frame 24 and restores state",
            pelvis_rot_calls == 1u && limb_rot_calls == 1u && rot_seen_pose == pose_buf &&
            pelvis_rot_arg == 215 && limb_rot_arg == -215 &&
            *u(0x008a7550u) == 0x11112222u && *u(0x008a75e8u) == 0x33334444u);
        call(0x000e3df0u, 3u, 0u, pose_buf, 50u);
        expect("6F+K pose holds full 180 deg at and after frame 44",
            pelvis_rot_arg == 0x8000 && limb_rot_arg == -0x8000);
        *b(0x0087d248u) = 0u;
        call(0x000e3df0u, 3u, 0u, pose_buf, 44u);
        expect("6F+K pose mirrors spin sign on facing-left side",
            pelvis_rot_arg == -0x8000 && limb_rot_arg == 0x8000);
    }
    *b(MATCH_WINNER) = 1u;
    rand_seq = 0u;
    call(0xc6750u, 0u, 0u, 0u, 0u);
    expect("first Continue matches voice", sfx_queue_args[1] == 0x8319u && *b(continue_sub_seen[0]) == 'L');
    call(0xc6750u, 0u, 0u, 0u, 0u);
    expect("alternate Continue matches voice", sfx_queue_args[1] == 0x831au && *b(continue_sub_seen[5]) == 'Z' &&
        *u(CONTINUE_SUB_TABLE) == 0x00500000u);
    expect("Helena's extended bank", call(0xd6f60u, 3u, 0x20u, BUFFER, 0u) == 3u &&
        memcmp(b(BUFFER), "helena.bin", 10u) == 0);
    expect("Helena's extended motions", call(0xd6f60u, 3u, 0x21u, 0x2000000u, 0u) == 3u &&
        memcmp(b(0x2000000u), "helena.mot", 10u) == 0);
    *u(0x69e710u) = 88u;
    call(0xf35d0u, 0u, 0u, 0u, 0u);
    expect("launch speed", seen_launch == 51u && *u(0x69e710u) == 88u);
    call(0xf4be0u, 0u, 0u, 0u, 0u);
    expect("launch start", seen_launch == 52u);
    call(0xf5ad0u, 0u, 0u, 0u, 0u);
    expect("launch step", seen_launch == 54u);
    *b(SIDE_CHARACTER) = KASUMI;
    call(0xf35d0u, 0u, 0u, 0u, 0u);
    expect("stock launch table untouched", seen_launch == 88u);
    const uint32_t own = call(0x292970u, 2u, CHRISTIE, 0x123u, 0u);
    expect("own rumble precedes common", own >= RUNNER_MEMORY && *b(own + 2u) == 42u);
    const uint32_t jlist = 0x00520000u;
    *u(jlist + 0u) = 0x20u;
    *u(jlist + 4u) = 0x40u;
    *u(jlist + 8u) = 0xffffffffu;
    *u(jlist + 12u) = 0xffffffffu;
    recomp_runtime.registers.eax = 0x100u;
    recomp_runtime.registers.ecx = jlist;
    recomp_christie_lookup_manual(0x000638e0u)();
    expect("joint extra list sentinel zeroed",
        *u(jlist + 0u) == 0x1020u && *u(jlist + 4u) == 0x2040u &&
        *u(jlist + 8u) == 0xffffffffu && *u(jlist + 12u) == 0u);
    recomp_christie_set_enabled(false);
    call(0x11e640u, 1u, SPARRING, 0u, 0u);
    expect("stock pose table restored", *u(0x6ad958u + CHRISTIE * 4u) == 0x6ad954u);
    expect("stock subtitles restored", *u(0x690348u + CHRISTIE * 4u) == 0x69032cu &&
        *u(0x691088u + CHRISTIE * 4u) == 0x691068u && *u(0x690348u + HELENA * 4u) == 0x68fa10u &&
        *u(0x691088u + HELENA * 4u) == 0x690b18u);
    expect("stock Helena restored", *u(0x6ae360u + HELENA * 4u) == 0x6ae240u &&
        *u(0x6ae738u + HELENA * 4u) == 0x6ae588u && call(0xd6f60u, 3u, 0x21u, BUFFER, 0u) == 0u);

    remove_files(folder);
    free(recomp_fast_ram);
    if (fails != 0) return 1;
    puts("christie ok");
    return 0;
}
