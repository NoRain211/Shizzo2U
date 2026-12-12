/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "christie.h"
#include "kernel_abi.h"
#include "runner_assets.h"
#include "xbox_memory_layout.h"

#include <stdio.h>
#include <string.h>

/* The disc still knows Christie as character 0x14: her name ("-CHRISTIE",
   0x654e08), a Character Select template row (row 16 of the twenty 20-byte
   rows at 0x6e0c28, with its own sprite ids) and a row of the working grid
   (0x6e0a98). select_build_grid_tables (0x11e640) leaves her, Hayate (0xb)
   and Brad Wong (0x13) out of the cursor list it builds from those rows, so
   no cursor can reach her cell.

   Her row is the last one the game would list (rows 17 to 19 are the other
   two and an unused marker), so adding it after the game's own list keeps
   the grid's order: she becomes one more slot after Random. The list that
   mode 0x15 builds from 0x6e1270 is left alone (see Limits for the modes).

   The grid draws its cursors in two rows of count / 2, so her odd slot falls
   alone on a third row, under the first column. The cursor handler,
   select_state_choose_character (0x123760), moves with the same count / 2
   and count / columns and so never lands there. Her slot is kept out of
   the count while the handler runs for a cursor elsewhere, which leaves the
   game's two rows as they were, and the first column gets its third row:
   Down from the second row or Up from the first lands on her, Up from her
   goes to the second row (the game's own result) and Down to the first.

   For the two moves onto her the handler is left to land where it wraps to,
   with her grid row and her costume group standing in at that cursor for
   the call, so its own change path (portrait, slot pick, sound) runs for
   her; the cursor is then put on her slot.

   The select screen's preview takes an icon id, 0 to 14 for the fifteen
   fighters (g_character_icon_ids 0x6e1fa8 by character, and 0x6e1f98 back
   to the character). Hers is 0xfe, "none", which the preview loader
   (0x12f2a0) and its draw refuse. She gets icon 15. The preview's entry
   (0x12f970) takes any icon above 14 as icon 0, so for hers icon 0 names
   her for that call. Limits of icon 15: battle_record_header_validate
   (0x23750) rejects it, so her fights have no replay, and the tag select's
   partner line (0x129f00, 0x12a100) reads a name past its fifteen.

   In a fight, 0x292970 finds a move's rumble row (five int16: the move, then
   the attacker's and defender's effects for a throw and for a hold) in the
   fighter's own list (0x468698 by save slot) and then in a common one. Its
   switch on the character has no arm for her and jumps to null, so for her
   only the common list is searched.

   The disc has none of her files in DOA2U's formats. The importer
   (tools/import_christie.py) converts her moves from the player's DOA3 disc
   and the two DOA3 costumes of hers on DOA2U's into one folder: christie.bin,
   christie.mot, m_christie.mot, c_christie.mot and a cosNN.xpr/cosNN.cat
   pair per costume. The game names a fighter's files by ids: a character's row at
   0x693b50 points at three (BIN, MOT) pairs (main, m_, c_) and at an (XPR,
   CAT) pair per costume, and file_queue_start_read (0xd6f60) opens an id's
   archive entry through 0x69f120, which has 1450 ids and no room. Her row
   (the disc's is Kasumi's) points at lists in the reserved kernel page
   holding ids from 0x7f00, and the read hook serves those ids from the
   folder, whole and at once: it returns queue slot 3, which the queue's
   poll (0xd72f0) takes as finished and its cancel (0xd7020) ignores, so
   the game registers the file as loaded on its next pass. Her costume
   rows (0x6e0f08), costumes (0x6e0ee8), costume ids (0x6e0f28) and row sizes
   (0x6e0fa0) become one costume a row for the pairs found, all of them
   unlocked (select_get_unlocked_costume_group_count, 0x11e410).

   Limits. Her CPU scripts and her tag data are not converted, and Story has
   nothing for her, so her slot is listed only in Versus and Sparring
   without Tag, and only a side a player controls can move onto it. The
   CPU's pick, made with the player's pad, starts on the player's cursor;
   there the handler is given
   a Down (its frontend_pad_repeat_down, 0x11b450, answers yes for the
   call), which moves it to the first row through the game's own path.
   Random (select_resolve_random_picks, 0x137530) rolls without her. The
   profile has fifteen per-fighter records and the disc gives her Zack's
   (g_character_to_stat_index 0x6959c0). The four match statistics updates
   skip an index of 15, so she has that index while they run, and the four
   parts of the post-fight award (0xdc840) are skipped while she is in the
   fight: her fights change no one's statistics or unlocks.

   The life bar draws a face per character (0xb2fb0) from 0x68ee08, or from
   0x68ee88 when bit 0 of g_video_mode_flags is set; the disc gives her
   Kasumi's faces in both and has none of hers. The importer builds two
   from her select icon (face0.argb and face1.argb, 64 x 64), which become
   runner sprites at each boot, and her entries name them while she is on. */
enum {
    BUILD_GRID = 0x0011e640u,        /* select_build_grid_tables(mode), cdecl */
    CHOOSE = 0x00123760u,            /* select_state_choose_character(state, record) */
    CURSOR_GRID_ROW = 0x00df503cu,   /* u8 per cursor: its grid row */
    CURSOR_COUNT = 0x006e1008u,      /* u32 */
    CHARACTER_CURSOR = 0x00df4af0u,  /* u8 per character: its cursor */
    RECORD_CURSOR = 0x14u,           /* a costume group per cursor comes first */
    RECORD_SIDE = 0x18u,
    PAD_INDEX = 0x008a56dcu,         /* u8 per side */
    PAD_SLOTS = 0x006e2264u,         /* 8 bytes per pad */
    REPEAT_RATE = 0x0087d48eu,       /* u8: the handler's repeat is (rate + 3) * 10 / 60 */
    SHOW_PREVIEW = 0x0012f970u,      /* (flag, slot, icon, draw callback), cdecl */
    CHARACTER_ICON = 0x006e1fa8u,    /* u8 per character */
    ICON_CHARACTER = 0x006e1f98u,    /* u8 per icon */
    CHRISTIE_ICON = 15u,
    REPEAT_DOWN = 0x0011b450u,
    RESOLVE_RANDOM = 0x00137530u,
    VERSUS = 5u,                     /* frontend modes */
    SPARRING = 6u,
    TAG_CHOICE = 0x00df57bfu,        /* the Normal/Tag screen's cursor, 1 for Tag */
    SIDE_IN_USE = 0x008a56d4u,       /* u8 per side: a pad plays it */
    SIDE_CHARACTER = 0x0087ae31u,    /* u8, a side every 0x94 bytes */
    SIDE_SIZE = 0x94u,
    STAT_INDEX = 0x006959c0u,        /* u8 per character: its profile record */
    NO_RECORD = 15u,
    UNLOCKED_ROWS = 0x0011e410u,     /* select_get_unlocked_costume_group_count(character, side) */
    STATS_START = 0x00025220u,       /* profile_stats_match_start, _win, _loss, _draw */
    STATS_WIN = 0x00025450u,
    STATS_LOSS = 0x00025710u,
    STATS_DRAW = 0x00025850u,
    AWARD_COSTUMES = 0x000dc640u,    /* the parts of profile_award_fight_unlocks(side) */
    AWARD_CHARACTERS = 0x000dc100u,
    AWARD_OTHER = 0x000dc2d0u,
    AWARD_SPARRING = 0x000dc4c0u,
    START_READ = 0x000d6f60u,        /* file_queue_start_read(id, buffer, size out), cdecl */
    READ_DONE_SLOT = 3u,
    SECTOR = 0x800u,                 /* the queue reports sizes in whole sectors */
    FILE_LISTS = 0x00693b50u,        /* per character: the (BIN, MOT) pairs, the costume pairs */
    COSTUME_ROWS = 0x006e0f08u,      /* u8 per character */
    COSTUME_TOTAL = 0x006e0ee8u,     /* u8 per character */
    COSTUME_IDS = 0x006e0f28u,       /* per character: its costume ids, row by row */
    ROW_SIZES = 0x006e0fa0u,         /* per character: the costumes in each row */
    DISC_COSTUME_IDS = 0x006e0ed4u,  /* the disc's lists for her */
    DISC_ROW_SIZES = 0x00441ddcu,
    KASUMI = 5u,
    MAX_COSTUMES = 16u,
    LISTS = XBOX_KERNEL_DATA_BASE + 0xe00u, /* the three (BIN, MOT) pairs, the costume pairs, */
    ID_LIST = LISTS + 12u + 4u * MAX_COSTUMES, /* the costume ids and the row sizes */
    SIZE_LIST = ID_LIST + MAX_COSTUMES,
    FIRST_ID = 0x7f00u,              /* BIN, MOT, m_ MOT, c_ MOT */
    FIRST_COSTUME_ID = 0x7f10u,      /* XPR, CAT per costume */
    /* The bank's regions (0xd8500): no file may be larger. */
    BIN_ROOM = 0x18000u,
    XPR_ROOM = 0x200000u,
    CAT_ROOM = 0xc0000u,
    MOT_ROOM = 0x168000u,
    FACE_TABLE = 0x0068ee08u,        /* u32 sprite id per character, and the second set: */
    FACE_TABLE_ALT = 0x0068ee88u,
    FACE_LOG_SIZE = 6u, FACE_SIZE = 64u, FACE_ROWS = 51u,
    RUMBLE_ROW = 0x00292970u,        /* (character, move), cdecl: the row or 0 */
    COMMON_RUMBLE = 0x00465b30u,
    COMMON_RUMBLE_ROWS = 0x1fu,
    RUMBLE_ROW_SIZE = 10u,
    NO_ICON = 0xfeu,
    CHRISTIE = 0x14u,
    CHRISTIE_ROW = 16u,
    GRID_ROWS = 20u,
};

extern void sub_0011E640(void);
extern void sub_00123760(void);
extern void sub_0011B3F0(void); /* frontend_pad_repeat_up(slot, period, delay): reads only */
extern void sub_0011B450(void); /* frontend_pad_repeat_down */
extern void sub_0012F970(void);
extern void sub_00292970(void);
extern void sub_000D6F60(void);
extern void sub_0011E410(void);
extern void sub_0011EFF0(void); /* select_get_pick_slot_index(record) */
extern void sub_00137530(void);
extern void sub_00025220(void);
extern void sub_00025450(void);
extern void sub_00025710(void);
extern void sub_00025850(void);
extern void sub_000DC640(void);
extern void sub_000DC100(void);
extern void sub_000DC2D0(void);
extern void sub_000DC4C0(void);

static bool enabled;
static bool press_down; /* the cursor handler's next Down reads as pressed */
static char folder[1024];
static unsigned costumes;
static bool faces;

/* An id's file in the folder and the room its buffer has; false for the disc's ids. */
static bool file_of(uint16_t id, char *path, size_t size, uint32_t *room)
{
    static const char *const bank[4] = {"christie.bin", "christie.mot", "m_christie.mot", "c_christie.mot"};
    if (id >= FIRST_ID && id < FIRST_ID + 4u) {
        snprintf(path, size, "%s/%s", folder, bank[id - FIRST_ID]);
        *room = id == FIRST_ID ? BIN_ROOM : MOT_ROOM;
        return true;
    }
    if (id < FIRST_COSTUME_ID || id >= FIRST_COSTUME_ID + 2u * MAX_COSTUMES) return false;
    const unsigned part = id - FIRST_COSTUME_ID;
    snprintf(path, size, "%s/cos%02u.%s", folder, part / 2u, part % 2u == 0u ? "xpr" : "cat");
    *room = part % 2u == 0u ? XPR_ROOM : CAT_ROOM;
    return true;
}

/* The file's size if it is there and fits its room, else 0. */
static uint32_t file_size(uint16_t id)
{
    char path[1100];
    uint32_t room;
    if (!file_of(id, path, sizeof path, &room)) return 0u;
    FILE *file = fopen(path, "rb");
    if (file == NULL) return 0u;
    const long size = fseek(file, 0, SEEK_END) == 0 ? ftell(file) : 0;
    fclose(file);
    return size > 0 && (uint32_t)size <= room ? (uint32_t)size : 0u;
}

bool recomp_christie_install(const char *files)
{
    costumes = 0u;
    if (files == NULL || snprintf(folder, sizeof folder, "%s", files) >= (int)sizeof folder) return false;
    for (uint16_t id = FIRST_ID; id < FIRST_ID + 4u; ++id)
        if (file_size(id) == 0u) return false;
    while (costumes < MAX_COSTUMES && file_size((uint16_t)(FIRST_COSTUME_ID + 2u * costumes)) != 0u &&
        file_size((uint16_t)(FIRST_COSTUME_ID + 2u * costumes + 1u)) != 0u)
        ++costumes;
    if (costumes != 0u) fprintf(stderr, "recomp christie: %u costumes in %s\n", costumes, folder);
    return costumes != 0u;
}

void recomp_christie_set_enabled(bool on) { enabled = on && costumes != 0u; }

static void put_u16(uint32_t address, uint16_t value)
{
    memcpy(recomp_memory(address, 2u), &value, sizeof value);
}

void recomp_christie_install_faces(void)
{
    static uint32_t argb[2][FACE_SIZE * FACE_SIZE];
    faces = false;
    if (costumes == 0u) return;
    for (unsigned set = 0u; set < 2u; ++set) {
        char path[1100];
        snprintf(path, sizeof path, "%s/face%u.argb", folder, set);
        FILE *file = fopen(path, "rb");
        const bool read = file != NULL && fread(argb[set], 4u, FACE_SIZE * FACE_SIZE, file) == FACE_SIZE * FACE_SIZE;
        if (file != NULL) fclose(file);
        if (!read) return; /* an older import: she keeps Kasumi's face */
    }
    for (unsigned set = 0u; set < 2u; ++set) {
        const unsigned slot = set == 0u ? RECOMP_RUNNER_SPRITE_CHRISTIE_FACE : RECOMP_RUNNER_SPRITE_CHRISTIE_FACE_ALT;
        recomp_runner_sprite_argb(slot, FACE_LOG_SIZE, FACE_LOG_SIZE, argb[set]);
        recomp_runner_sprite_size(slot, FACE_SIZE, FACE_ROWS);
    }
    faces = true;
}

/* Her file lists and faces, or the disc's (Kasumi's) again when she is off. */
static void write_lists(void)
{
    for (unsigned set = 0u; set < 2u; ++set) {
        const uint32_t table = set == 0u ? FACE_TABLE : FACE_TABLE_ALT;
        *recomp_memory_u32(table + 4u * CHRISTIE) = enabled && faces
            ? recomp_runner_sprite_id(set == 0u ? RECOMP_RUNNER_SPRITE_CHRISTIE_FACE : RECOMP_RUNNER_SPRITE_CHRISTIE_FACE_ALT)
            : *recomp_memory_u32(table + 4u * KASUMI);
    }
    uint32_t *row = recomp_memory_u32(FILE_LISTS + CHRISTIE * 8u);
    if (!enabled) {
        memcpy(row, recomp_memory_u32(FILE_LISTS + KASUMI * 8u), 8u);
        *recomp_memory(COSTUME_ROWS + CHRISTIE, 1u) = *recomp_memory(COSTUME_TOTAL + CHRISTIE, 1u) = 1u;
        *recomp_memory_u32(COSTUME_IDS + CHRISTIE * 4u) = DISC_COSTUME_IDS;
        *recomp_memory_u32(ROW_SIZES + CHRISTIE * 4u) = DISC_ROW_SIZES;
        return;
    }
    for (unsigned i = 0u; i < 3u; ++i) {
        put_u16(LISTS + i * 4u, FIRST_ID);
        put_u16(LISTS + i * 4u + 2u, (uint16_t)(FIRST_ID + 1u + i));
    }
    for (unsigned i = 0u; i < 2u * costumes; ++i) put_u16(LISTS + 12u + i * 2u, (uint16_t)(FIRST_COSTUME_ID + i));
    for (unsigned i = 0u; i < MAX_COSTUMES; ++i) {
        *recomp_memory(ID_LIST + i, 1u) = (uint8_t)i;
        *recomp_memory(SIZE_LIST + i, 1u) = 1u;
    }
    row[0] = LISTS;
    row[1] = LISTS + 12u;
    *recomp_memory(COSTUME_ROWS + CHRISTIE, 1u) = *recomp_memory(COSTUME_TOTAL + CHRISTIE, 1u) = (uint8_t)costumes;
    *recomp_memory_u32(COSTUME_IDS + CHRISTIE * 4u) = ID_LIST;
    *recomp_memory_u32(ROW_SIZES + CHRISTIE * 4u) = SIZE_LIST;
}

static void start_read(void)
{
    const uint32_t esp = recomp_runtime.registers.esp;
    const uint16_t id = *(const uint16_t *)(const void *)recomp_memory(esp + 4u, 2u);
    char path[1100];
    uint32_t room;
    if (!enabled || !file_of(id, path, sizeof path, &room)) {
        sub_000D6F60();
        return;
    }
    const uint32_t buffer = *recomp_memory_u32(esp + 8u), size_out = *recomp_memory_u32(esp + 12u);
    const uint32_t size = file_size(id), sectors = (size + SECTOR - 1u) / SECTOR * SECTOR;
    FILE *file = size != 0u ? fopen(path, "rb") : NULL;
    uint8_t *target = recomp_memory(buffer, sectors);
    if (file == NULL || fread(target, 1u, size, file) != size)
        fprintf(stderr, "recomp christie: cannot read %s\n", path); /* the install check passed: a file went away */
    else memset(target + size, 0, sectors - size);
    if (file != NULL) fclose(file);
    if (size_out != 0u) *recomp_memory_u32(size_out) = sectors;
    kernel_return_caller_cleanup(READ_DONE_SLOT);
}

static void build_grid(void)
{
    const uint32_t mode = *recomp_memory_u32(recomp_runtime.registers.esp + 4u);
    sub_0011E640();
    *recomp_memory(CHARACTER_ICON + CHRISTIE, 1u) = enabled ? CHRISTIE_ICON : NO_ICON;
    write_lists();
    if (!enabled || (mode != VERSUS && mode != SPARRING) || *recomp_memory(TAG_CHOICE, 1u) != 0u) return;
    uint32_t *count = recomp_memory_u32(CURSOR_COUNT);
    if (*count >= GRID_ROWS) return;
    *recomp_memory(CURSOR_GRID_ROW + *count, 1u) = CHRISTIE_ROW;
    *recomp_memory(CHARACTER_CURSOR + CHRISTIE, 1u) = (uint8_t)*count;
    ++*count;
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
    if (!enabled || *count < 3u || *recomp_memory(CURSOR_GRID_ROW + *count - 1u, 1u) != CHRISTIE_ROW) {
        sub_00123760();
        return;
    }
    const uint8_t mine = (uint8_t)(*count - 1u), columns = mine / 2u;
    uint8_t *cursor = recomp_memory(record + RECORD_CURSOR, 1u);
    /* One pad picks the CPU's fighter too: then the slot it fills is the other side's. */
    const uint8_t side = *recomp_memory(record + RECORD_SIDE, 1u);
    const bool played = *recomp_memory(SIDE_IN_USE + side, 1u) != 0u &&
        ((kernel_call_lifted(sub_0011EFF0, &record, 1u) ^ side) & 1u) == 0u;
    const int move = played ? vertical_move(record) : 0;
    if (*cursor == mine) {
        if (played && move != 1) {
            sub_00123760();
            return;
        }
        *cursor = columns; /* the second row, from where Down wraps to the first */
        press_down = !played;
        --*count;
        sub_00123760();
        ++*count;
        press_down = false;
        if (*cursor == columns) *cursor = mine; /* the handler did not move after all */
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
    *row = CHRISTIE_ROW;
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
    if (!enabled || *recomp_memory_u32(recomp_runtime.registers.esp + 12u) != CHRISTIE_ICON) {
        sub_0012F970();
        return;
    }
    uint8_t *first = recomp_memory(ICON_CHARACTER, 1u);
    const uint8_t saved = *first;
    *first = CHRISTIE;
    sub_0012F970();
    *first = saved;
}

static void rumble_row(void)
{
    const uint32_t esp = recomp_runtime.registers.esp;
    if (!enabled || *recomp_memory(esp + 4u, 1u) != CHRISTIE) {
        sub_00292970();
        return;
    }
    const uint16_t move = *(const uint16_t *)(const void *)recomp_memory(esp + 8u, 2u);
    uint32_t row = 0u;
    for (unsigned i = 0u; i < COMMON_RUMBLE_ROWS && row == 0u; ++i) {
        const uint32_t address = COMMON_RUMBLE + i * RUMBLE_ROW_SIZE;
        if (*(const uint16_t *)(const void *)recomp_memory(address, 2u) == move) row = address;
    }
    kernel_return_caller_cleanup(row);
}

static void repeat_down(void)
{
    if (press_down) kernel_return_caller_cleanup(1u);
    else sub_0011B450();
}

static void resolve_random(void)
{
    uint32_t *count = recomp_memory_u32(CURSOR_COUNT);
    const bool listed = enabled && *count >= 3u && *recomp_memory(CURSOR_GRID_ROW + *count - 1u, 1u) == CHRISTIE_ROW;
    if (listed) --*count;
    sub_00137530();
    if (listed) ++*count;
}

static void unlocked_rows(void)
{
    if (enabled && *recomp_memory(recomp_runtime.registers.esp + 4u, 1u) == CHRISTIE) kernel_return_caller_cleanup(costumes);
    else sub_0011E410();
}

static void without_record(RecompFunction update)
{
    uint8_t *index = recomp_memory(STAT_INDEX + CHRISTIE, 1u);
    const uint8_t saved = *index;
    if (enabled) *index = NO_RECORD;
    update();
    *index = saved;
}

static void stats_start(void) { without_record(sub_00025220); }
static void stats_win(void) { without_record(sub_00025450); }
static void stats_loss(void) { without_record(sub_00025710); }
static void stats_draw(void) { without_record(sub_00025850); }

static void unless_fighting(RecompFunction award)
{
    if (enabled && (*recomp_memory(SIDE_CHARACTER, 1u) == CHRISTIE ||
            *recomp_memory(SIDE_CHARACTER + SIDE_SIZE, 1u) == CHRISTIE))
        kernel_return_caller_cleanup(0u);
    else award();
}

static void award_costumes(void) { unless_fighting(sub_000DC640); }
static void award_characters(void) { unless_fighting(sub_000DC100); }
static void award_other(void) { unless_fighting(sub_000DC2D0); }
static void award_sparring(void) { unless_fighting(sub_000DC4C0); }

RecompFunction recomp_christie_lookup_manual(uint32_t guest_address)
{
    switch (guest_address) {
    case BUILD_GRID: return build_grid;
    case SHOW_PREVIEW: return show_preview;
    case RUMBLE_ROW: return rumble_row;
    case START_READ: return start_read;
    case REPEAT_DOWN: return repeat_down;
    case RESOLVE_RANDOM: return resolve_random;
    case UNLOCKED_ROWS: return unlocked_rows;
    case STATS_START: return stats_start;
    case STATS_WIN: return stats_win;
    case STATS_LOSS: return stats_loss;
    case STATS_DRAW: return stats_draw;
    case AWARD_COSTUMES: return award_costumes;
    case AWARD_CHARACTERS: return award_characters;
    case AWARD_OTHER: return award_other;
    case AWARD_SPARRING: return award_sparring;
    case CHOOSE: return choose_character;
    default: return NULL;
    }
}
