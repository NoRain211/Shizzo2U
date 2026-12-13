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
static uint32_t call(uint32_t address, unsigned count, uint32_t a, uint32_t c, uint32_t d)
{
    const uint32_t arguments[3] = {a, c, d}, saved = recomp_runtime.registers.esp;
    for (unsigned i = count; i > 0u; --i) *u(recomp_runtime.registers.esp -= 4u) = arguments[i - 1u];
    *u(recomp_runtime.registers.esp -= 4u) = 0u;
    recomp_christie_lookup_manual(address)();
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
void sub_00108CB0(void) { recomp_runtime.registers.eax = 0u; }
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
    "cos00.xpr", "cos00.cat", "cos01.xpr", "cos01.cat", "voice_go.wva"};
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

/* voice.afs: two entries, 0x801 and 2 bytes, from sector 1. */
static void write_voices(const char *folder)
{
    static uint32_t head[0x800u / 4u];
    head[0] = 0x00534641u; /* AFS */
    head[1] = 2u;
    head[2] = 0x800u; head[3] = 0x801u;
    head[4] = 0x1800u; head[5] = 2u;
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

static void remove_files(const char *folder)
{
    char links[256];
    snprintf(links, sizeof links, "%s/links.bin", folder);
    remove(links);
    snprintf(links, sizeof links, "%s/collisions.bin", folder);
    remove(links);
    snprintf(links, sizeof links, "%s/voice.afs", folder);
    remove(links);
    snprintf(links, sizeof links, "%s/cameras.bin", folder);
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
        *u(PREVIEW_CONFIRM_CAMERA + 4u * CHRISTIE) == 0x1fau && *u(CAMERA_SCRIPTS) == SCRIPT_TABLE);
    /* Group 0x2a's rect table, ending at row 0x82. */
    *u(SPRITE_GROUPS + 0x2au * 4u) = PANEL_TABLE;
    *u(PANEL_TABLE + 0x82u * 12u) = 0x12345678u;
    write_cameras(folder);
    recomp_christie_install_assets();
    call(0x0011e640u, 1u, VERSUS, 0u, 0u);
    /* Her knock-back rows: copied to runner memory with an end row, named by her entry. */
    const uint32_t rows = *u(COLLISIONS + 4u * CHRISTIE);
    expect("her collisions", rows >= RUNNER_MEMORY &&
        *(uint16_t *)(void *)b(rows) == 0x89u && *(uint16_t *)(void *)b(rows + 16u) == 0x8au &&
        *(uint16_t *)(void *)b(rows + 32u) == 0xffffu);

    /* Character Select frames her with her own two scripts, the next ids after the disc's,
       each linked to streams of its own after the disc's in each channel's table. */
    const uint32_t scripts = *u(CAMERA_SCRIPTS), on = *u(scripts + 0x200u * 4u);
    bool linked = true;
    for (uint32_t channel = 0u; channel < 4u; ++channel) {
        const uint32_t count = 0x10u * (channel + 1u), table = *u(CAMERA_SCRIPTS + 8u + 8u * channel);
        const uint32_t on_stream = channel == 0u ? 0x40u : channel == 1u ? 0x54u : channel == 2u ? 0x68u : 0x74u;
        const uint32_t picked_stream = channel == 0u ? 0x40u : channel == 1u ? 0x6cu : channel == 2u ? 0xacu : 0xb8u;
        linked = linked && table >= RUNNER_MEMORY && *u(CAMERA_SCRIPT_COUNT + 8u + 8u * channel) == count + 2u &&
            *u(table) == 0xcafe0000u + channel &&
            *u(table + count * 4u) == on + on_stream &&
            *u(table + (count + 1u) * 4u) == on + 0xa0u + picked_stream &&
            *u(on + 12u + 12u * channel + 8u) == count && *u(on + 0xa0u + 12u + 12u * channel + 8u) == count + 1u;
    }
    expect("her preview cameras", *u(PREVIEW_CAMERA + 4u * CHRISTIE) == 0x200u &&
        *u(PREVIEW_CONFIRM_CAMERA + 4u * CHRISTIE) == 0x201u && *u(CAMERA_SCRIPT_COUNT) == 0x202u &&
        scripts >= RUNNER_MEMORY && *u(scripts + 0x1ffu * 4u) == DISC_SCRIPT &&
        *u(scripts + 0x201u * 4u) == on + 0xa0u && *u(on) == 0x10000u && linked);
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
        *u(PLAYER + 4u) == 0x8301u && *u(table + 8u) == 2u && *(uint16_t *)(void *)b(table + 0x118u) == 1u &&
        *(uint16_t *)(void *)b(table + 0x11au) == 2u && *(uint16_t *)(void *)b(table + 0x11cu) == 1u &&
        strcmp((const char *)b(table + 0x10u), "d:\\christie\\voice.afs") == 0);
    call(0x000fbd60u, 1u, 0x8001u, 0u, 0u);
    expect("the disc's line", played_id == 0x8001u && afs_partition == 4u && afs_entry == 1u);
    call(0x000fbd60u, 1u, 0x8302u, 0u, 0u);
    expect("past her lines", played_id == 0x8302u && afs_partition == 4u);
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

    /* Her fights change no profile record. */
    call(0x00025450u, 0u, 0u, 0u, 0u);
    expect("stats skip her", stats_index == 15u && *b(STAT_INDEX + CHRISTIE) == 0u);
    call(0x000dc640u, 1u, 0u, 0u, 0u);
    *b(SIDE_CHARACTER + 0x94u) = CHRISTIE;
    call(0x000dc640u, 1u, 0u, 0u, 0u);
    call(0x000dc4c0u, 1u, 0u, 0u, 0u);
    expect("awards skip her fights", awards == 1u);
    call(0x00297870u, 2u, 0u, 1u, 0u);
    expect("no Live board for her fights", boards == 0u);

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

    /* Her sound bank: bank 0x18, its file named by stat index 16 while the bank functions run. */
    expect("her bank", *(uint16_t *)(void *)b(BANKS + CHRISTIE * 2u) == 0x1800u &&
        *(uint16_t *)(void *)b(BANK_FILES + 32u) == 0x7f04u);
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

    /* Her DOA3 condition rows answer where the game's tables have none: the
       victim's checks stop while she is in attack-throw 0x121. */
    const uint32_t her = 0x0087ae30u, victim = 0x0087ae30u + 0x94u;
    *b(her + 1u) = CHRISTIE;
    *b(her + 0x37u) = 2u;
    *(uint16_t *)(void *)b(her + 0x32u) = 0x121u;
    expect("her condition row", call(0x00108cb0u, 3u, 0x006a8ae8u, her, her) == 1u &&
        call(0x00108cb0u, 3u, 0x006a8b28u, her, her) == 0u);
    *b(her + 1u) = KASUMI;
    expect("others' rows unchanged", call(0x00108cb0u, 3u, 0x006a8ae8u, her, her) == 0u);
    *b(her + 1u) = CHRISTIE;
    *b(victim + 0x37u) = 9u;
    *(uint16_t *)(void *)b(victim + 0x32u) = 0x285u;
    expect("her reaction row", call(0x00108cb0u, 3u, 0x006a8b28u, her, victim) == 1u);
    *b(her + 1u) = 0u;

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
        *u(CAMERA_SCRIPTS) == SCRIPT_TABLE && *u(CAMERA_SCRIPT_COUNT) == 0x200u &&
        *u(SPRITE_GROUPS + 0x2au * 4u) == PANEL_TABLE && *u(0x006ac150u + 4u * CHRISTIE) == 0x006ac140u &&
        *(uint16_t *)(void *)b(0x006ac300u + 8u * CHRISTIE) == 0xffffu);
    expect("off: disc bank", *(uint16_t *)(void *)b(BANKS + CHRISTIE * 2u) == 0x1000u &&
        *(uint16_t *)(void *)b(BANK_FILES + 32u) == 0x0503u && bank_index == 0u);

    remove_files(folder);
    free(recomp_fast_ram);
    if (fails != 0) return 1;
    puts("christie ok");
    return 0;
}
