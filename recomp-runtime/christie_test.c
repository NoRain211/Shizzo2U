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
    TAG_CHOICE = 0x00df57bfu,
    SIDE_IN_USE = 0x008a56d4u,
    SIDE_CHARACTER = 0x0087ae31u,
    STAT_INDEX = 0x006959c0u,
    FILE_LISTS = 0x00693b50u,
    COSTUME_ROWS = 0x006e0f08u,
    COSTUME_IDS = 0x006e0f28u,
    COMMON_RUMBLE = 0x00465b30u,
    FACE_TABLE = 0x0068ee08u,
    FACE_TABLE_ALT = 0x0068ee88u,
    BUFFER = 0x00200000u,
    CHRISTIE = 0x14u,
    KASUMI = 5u,
    VERSUS = 5u,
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
static uint8_t shown_character, stats_index, preview_first;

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
void sub_00025450(void) { stats_index = *b(STAT_INDEX + CHRISTIE); }
void sub_00025710(void) { stats_index = *b(STAT_INDEX + CHRISTIE); }
void sub_00025850(void) { stats_index = *b(STAT_INDEX + CHRISTIE); }
void sub_000DC640(void) { ++awards; }
void sub_000DC100(void) { ++awards; }
void sub_000DC2D0(void) { ++awards; }
void sub_000DC4C0(void) { ++awards; }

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
    "cos00.xpr", "cos00.cat", "cos01.xpr", "cos01.cat"};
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

static void remove_files(const char *folder)
{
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
    *u(FACE_TABLE + 4u * KASUMI) = *u(FACE_TABLE + 4u * CHRISTIE) = 0x10077u;
    *u(FACE_TABLE_ALT + 4u * KASUMI) = *u(FACE_TABLE_ALT + 4u * CHRISTIE) = 0x10086u;

    /* Without her files nothing changes. */
    expect("no folder", !recomp_christie_install("christie_test_missing"));
    recomp_christie_set_enabled(true);
    call(0x0011e640u, 1u, VERSUS, 0u, 0u);
    expect("off: sixteen cursors", *u(CURSOR_COUNT) == 16u && *b(CHARACTER_ICON + CHRISTIE) == 0xfeu);
    expect("off: Kasumi's lists", u(FILE_LISTS + CHRISTIE * 8u)[0] == 0x00693420u);
    expect("off: disc read", call(0x000d6f60u, 3u, 0x7f00u, BUFFER, 0u) == 0u && disc_reads == 1u);

    write_files(folder);
    expect("install", recomp_christie_install(folder));
    recomp_christie_set_enabled(true);

    /* Story and Tag do not list her; Versus does, last. */
    call(0x0011e640u, 1u, 0u, 0u, 0u);
    expect("story: not listed", *u(CURSOR_COUNT) == 16u);
    *b(TAG_CHOICE) = 1u;
    call(0x0011e640u, 1u, VERSUS, 0u, 0u);
    expect("tag: not listed", *u(CURSOR_COUNT) == 16u);
    *b(TAG_CHOICE) = 0u;
    call(0x0011e640u, 1u, VERSUS, 0u, 0u);
    expect("versus: listed", *u(CURSOR_COUNT) == 17u && *b(CURSOR_GRID_ROW + 16u) == 16u &&
        *b(CHARACTER_CURSOR + CHRISTIE) == 16u && *b(CHARACTER_ICON + CHRISTIE) == 15u);
    const uint32_t lists = u(FILE_LISTS + CHRISTIE * 8u)[0];
    expect("her lists", lists >= XBOX_KERNEL_DATA_BASE && *b(COSTUME_ROWS + CHRISTIE) == 2u &&
        *(uint16_t *)(void *)b(lists) == 0x7f00u && *(uint16_t *)(void *)b(lists + 10u) == 0x7f03u &&
        *(uint16_t *)(void *)b(u(FILE_LISTS + CHRISTIE * 8u)[1] + 6u) == 0x7f13u &&
        *b(*u(COSTUME_IDS + CHRISTIE * 4u) + 1u) == 1u);

    /* Her life-bar faces: Kasumi's until imported, then runner sprites. */
    recomp_christie_install_faces();
    expect("no faces: Kasumi's", faces_made == 0u && *u(FACE_TABLE + 4u * CHRISTIE) == 0x10077u &&
        *u(FACE_TABLE_ALT + 4u * CHRISTIE) == 0x10086u);
    write_faces(folder);
    recomp_christie_install_faces();
    call(0x0011e640u, 1u, VERSUS, 0u, 0u);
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

    /* The CPU's pick, made with the player's pad, is moved off her slot. */
    *cursor = 16u; pad = 0; pick_slot = 1u;
    call(0x00123760u, 2u, 0u, RECORD, 0u);
    expect("cpu pick leaves her", *cursor == 0u && shown_character == KASUMI);
    *cursor = 8u; pad = 1;
    call(0x00123760u, 2u, 0u, RECORD, 0u);
    expect("cpu pick cannot reach her", *cursor == 0u);
    pick_slot = 0u;
    call(0x00137530u, 0u, 0u, 0u, 0u);
    expect("random rolls without her", random_count == 16u && *u(CURSOR_COUNT) == 17u);

    /* Her preview icon names her for the call; her costumes are all unlocked. */
    call(0x0012f970u, 3u, 0u, 0u, 15u);
    expect("preview", preview_first == CHRISTIE && *b(ICON_CHARACTER) == 0u);
    call(0x0012f970u, 3u, 0u, 0u, 3u);
    expect("other previews", preview_first == 0u);
    expect("unlocked rows", call(0x0011e410u, 2u, CHRISTIE, 0u, 0u) == 2u && call(0x0011e410u, 2u, KASUMI, 0u, 0u) == 7u);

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

    /* Her fights change no profile record. */
    call(0x00025450u, 0u, 0u, 0u, 0u);
    expect("stats skip her", stats_index == 15u && *b(STAT_INDEX + CHRISTIE) == 0u);
    call(0x000dc640u, 1u, 0u, 0u, 0u);
    *b(SIDE_CHARACTER + 0x94u) = CHRISTIE;
    call(0x000dc640u, 1u, 0u, 0u, 0u);
    call(0x000dc4c0u, 1u, 0u, 0u, 0u);
    expect("awards skip her fights", awards == 1u);

    /* Online she is off and the disc's tables are back. */
    recomp_christie_set_enabled(false);
    call(0x0011e640u, 1u, VERSUS, 0u, 0u);
    expect("off again", *u(CURSOR_COUNT) == 16u && *b(CHARACTER_ICON + CHRISTIE) == 0xfeu &&
        u(FILE_LISTS + CHRISTIE * 8u)[0] == 0x00693420u && *b(COSTUME_ROWS + CHRISTIE) == 1u &&
        *u(FACE_TABLE + 4u * CHRISTIE) == 0x10077u && *u(FACE_TABLE_ALT + 4u * CHRISTIE) == 0x10086u);

    remove_files(folder);
    free(recomp_fast_ram);
    if (fails != 0) return 1;
    puts("christie ok");
    return 0;
}
