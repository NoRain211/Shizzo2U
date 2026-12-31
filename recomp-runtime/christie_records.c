/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "christie_internal.h"
#include "atomic_file.h"
#include "christie_unlocks.h"
#include <errno.h>

extern void sub_00020910(void);
extern void sub_00020920(void);
extern void sub_00021490(void);
extern void sub_00021910(void);
extern void sub_00021960(void);
extern void sub_00022010(void);
extern void sub_00022430(void);
extern void sub_00023BE0(void);
extern void sub_000706A0(void);
extern void sub_000924C0(void);
extern void sub_00092B00(void);
extern void sub_00092C20(void);
extern void sub_00094A50(void);
extern void sub_00094CD0(void);
extern void sub_00099CC0(void);
extern void sub_000BD000(void);
extern void sub_000BD3E0(void);
extern void sub_000C0A50(void);
extern void sub_000C0F10(void);
extern void sub_000C1440(void);
extern void sub_00127690(void);

enum {
    SURVIVAL_SCORE = 0x878308u,
    BONUS_ROWS = 0x8840d0u,
    MAX_TIME = 0x18b820u, TOP = 10, BEST = 3, FIGHTERS = 16,
};

/* Matches both 40-byte profile rows. Time Attack puts the id in the low
   byte of wins, Survival keeps it after the win count. */
typedef struct {
    uint32_t value;
    uint16_t name[16], wins;
    uint8_t id, reserved;
} Record;
_Static_assert(sizeof(Record) == 40, "profile record size");

typedef struct {
    Record overall[TOP];
    Record best[FIGHTERS][BEST]; /* single uses 15 only, tag uses 15 and each partner */
} Board;

typedef struct {
    uint32_t version;
    Board boards[2][2]; /* Time Attack / Survival, single / tag */
    uint32_t plays[FIGHTERS]; /* tag by partner, single at 15 */
} Records;
static Records records;
static char path[2048];
static char loaded_root[1900];
static uint8_t loaded_profile[30];
static bool loaded_has_profile;
static bool records_loaded;
static bool records_writable;
static uint32_t names;

uint64_t christie_profile_hash(const uint8_t key[30])
{
    uint64_t h = UINT64_C(14695981039346656037);
    for (unsigned i = 0; i < 30u; ++i) {
        h ^= key[i];
        h *= UINT64_C(1099511628211);
    }
    return h;
}

bool christie_active_profile(uint8_t out[30])
{
    memset(out, 0, 30u);
    if (!recomp_fast_ram || !*recomp_memory_u32(GAME_DATA)) return false;
    const RecompRegisters saved = recomp_runtime.registers;
    const uint32_t name = kernel_call_lifted(sub_00023BE0, NULL, 0);
    recomp_runtime.registers = saved;
    if (!name) return false;
    memcpy(out, recomp_memory(name, 30u), 30u);
    for (unsigned i = 0; i < 30u; ++i)
        if (out[i] != 0u) return true;
    return false;
}

static void save_records(void)
{
    if (!path[0] || !records_writable) return;
    char temp[sizeof path + 48];
    FILE *out = recomp_atomic_open(path, temp, sizeof temp);
    if (!out || !recomp_atomic_commit(out, temp, path, fwrite(&records, sizeof records, 1u, out) == 1u))
        fprintf(stderr, "recomp christie: could not save local records\n");
}

static bool valid_record(const Record *r, bool survival, bool tag)
{
    if (!r->reserved) return r->name[15] == 0;
    const unsigned id = survival ? r->id : r->wins;
    return r->reserved == 1 && r->name[15] == 0 &&
        (tag ? id >= FIRST_PAIR && id < FIRST_PAIR + NO_RECORD : id == NO_RECORD);
}

static bool valid_records(void)
{
    if (records.version != 1u) return false;
    for (unsigned s = 0; s < 2; ++s)
        for (unsigned t = 0; t < 2; ++t) {
            const Board *board = &records.boards[s][t];
            for (unsigned i = 0; i < TOP; ++i)
                if (!valid_record(&board->overall[i], s, t)) return false;
            for (unsigned i = 0; i < FIGHTERS; ++i)
                for (unsigned j = 0; j < BEST; ++j)
                    if (!valid_record(&board->best[i][j], s, t)) return false;
        }
    return true;
}

static void sync_profile_records(void)
{
    uint8_t profile[30];
    const bool has_profile = christie_active_profile(profile);
    const char *root = recomp_disc_root_path ? recomp_disc_root_path : "";
    if (records_loaded && has_profile == loaded_has_profile &&
        memcmp(profile, loaded_profile, sizeof profile) == 0 &&
        strcmp(root, loaded_root) == 0)
        return;
    loaded_has_profile = has_profile;
    memcpy(loaded_profile, profile, sizeof profile);
    snprintf(loaded_root, sizeof loaded_root, "%s", root);
    path[0] = 0;
    if (root[0]) {
        const int n = has_profile
            ? snprintf(path, sizeof path, "%s/.recomp-storage/christie-records-v1-%016llx",
                root, (unsigned long long)christie_profile_hash(profile))
            : snprintf(path, sizeof path, "%s/.recomp-storage/christie-records-v1", root);
        if (n < 0 || n >= (int)sizeof path) path[0] = 0;
    }
    records_writable = false;
    records_loaded = false;
    if (path[0]) {
        errno = 0;
        FILE *in = fopen(path, "rb");
        if (in) {
            errno = 0;
            const bool read_ok = fread(&records, sizeof records, 1u, in) == 1u && fgetc(in) == EOF;
            const bool read_err = ferror(in) != 0;
            const int err = errno;
            fclose(in);
            if (read_err) {
                fprintf(stderr, "recomp christie: could not read local records (%s); keeping file untouched\n",
                    err ? strerror(err) : "read error");
            } else {
                const bool ok = read_ok && valid_records();
                records_writable = true;
                records_loaded = true;
                if (ok) return;
                fprintf(stderr, "recomp christie: ignoring invalid local records\n");
            }
        } else if (errno == ENOENT) {
            records_writable = true;
            records_loaded = true;
        } else {
            fprintf(stderr, "recomp christie: could not read local records (%s); keeping file untouched\n",
                strerror(errno));
        }
    } else {
        records_loaded = true;
    }
    memset(&records, 0, sizeof records);
    records.version = 1;
}

void christie_records_init(void)
{
    names = recomp_runner_alloc(FIGHTERS * 32u, 4u);
    records_loaded = false;
    records_writable = false;
    loaded_has_profile = false;
    loaded_root[0] = 0;
    memset(loaded_profile, 0, sizeof loaded_profile);
    path[0] = 0;
    memset(&records, 0, sizeof records);
    records.version = 1;
    sync_profile_records();
    christie_unlocks_init();
}

void christie_count_plays(unsigned index, unsigned count)
{
    sync_profile_records();
    uint32_t *plays = &records.plays[index];
    *plays += UINT32_MAX - *plays < count ? UINT32_MAX - *plays : count;
    save_records();
}

static bool better(uint32_t a, unsigned aw, uint32_t b, unsigned bw, bool survival)
{
    return survival ? (a > b || (a == b && aw > bw)) : a < b;
}

static unsigned insert(Record *rows, unsigned count, Record entry, bool survival, bool stock)
{
    unsigned i = 0;
    while (i < count && (stock || rows[i].reserved) &&
           better(rows[i].value, rows[i].wins, entry.value, entry.wins, survival)) ++i;
    if (i < count) {
        memmove(rows + i + 1, rows + i, (count - i - 1) * sizeof entry);
        rows[i] = entry;
    }
    return i;
}

static uint32_t overall_address(bool survival, bool tag)
{
    return *recomp_memory_u32(GAME_DATA) + (survival ? 0x1688u : 0x74u) + (tag ? 0x898u : 0u);
}

static void merge_rows(Record *out, uint32_t address, const Record *extra, unsigned count, bool survival)
{
    memcpy(out, recomp_memory(address, count * sizeof *out), count * sizeof *out);
    for (unsigned i = count; i > 0; --i)
        if (extra[i - 1].reserved) insert(out, count, extra[i - 1], survival, true);
}

static void record_ranks(void)
{
    if (!christie.enabled) {
        sub_000C1440();
        return;
    }
    sync_profile_records();
    const uint32_t ranks = kernel_arg(1), result = kernel_arg(2);
    const bool tag = *recomp_memory(TAG_MATCH, 1u) != 0;
    const unsigned mode = *recomp_memory(BATTLE_MODE, 1u);
    const bool survival = mode == 6;
    Board *board = &records.boards[survival][tag];
    const unsigned overall = tag ? 2 : 0;
    if (!christie_player_picked()) {
        sub_000C1440();
        if (!christie.enabled || !board->overall[0].reserved || (mode != 4 && !survival)) return;
        /* The stock insertion still owns the save. Shift the highlight past
           Christie results that sort ahead of it on the combined screen. */
        uint32_t *rank = recomp_memory_u32(ranks + 4u * overall);
        if (*rank < TOP) {
            Record row;
            memcpy(&row, recomp_memory(overall_address(survival, tag) + *rank * 40u, 40u), 40u);
            for (unsigned i = 0; i < TOP && board->overall[i].reserved; ++i) {
                const Record r = board->overall[i];
                if (!better(row.value, row.wins, r.value, r.wins, survival)) ++*rank;
            }
            if (*rank >= TOP) *rank = 0xffu;
        }
        if (tag) {
            for (unsigned p = 4u; p < 6u; ++p) {
                uint32_t *prank = recomp_memory_u32(ranks + 4u * p);
                const unsigned idx = *prank & 0xffu;
                unsigned place = *prank >> 8;
                if (idx >= NO_RECORD || place >= BEST || !board->best[idx][0].reserved) continue;
                const uint32_t addr = overall_address(survival, true) + (10u + idx * BEST) * 40u;
                Record row;
                memcpy(&row, recomp_memory(addr + place * 40u, 40u), 40u);
                for (unsigned i = 0; i < BEST && board->best[idx][i].reserved; ++i) {
                    const Record r = board->best[idx][i];
                    if (!better(row.value, row.wins, r.value, r.wins, survival)) ++place;
                }
                *prank = place < BEST ? (idx | (place << 8)) : 0xffu;
            }
        }
        return;
    }

    for (unsigned i = 0; i < (tag ? 6u : 4u); ++i) *recomp_memory_u32(ranks + 4u * i) = 0xffu;
    *recomp_memory_u32(result) = overall;
    const uint32_t picks = PICKS + PICK_SIDE * (*recomp_memory(PLAYER_SIDE, 1u) & 1u);
    const unsigned second = *recomp_memory(picks, 1u) == CHRISTIE ? 0 : 1;
    const uint8_t other = *recomp_memory(picks + (second ^ 1u), 1u);
    const unsigned partner = tag && other <= BAYMAN ? *recomp_memory(STAT_INDEX + other, 1u) : NO_RECORD;
    if ((!survival && mode != 4) || !*recomp_memory_u32(GAME_DATA) ||
        (tag && (partner >= NO_RECORD || other == CHRISTIE))) {
        kernel_return_caller_cleanup(0u);
        return;
    }
    /* Only a finished ladder reaches the results screen. */
    if (!survival && !tag) christie_unlocks_clear();
    const RecompRegisters saved = recomp_runtime.registers;
    Record entry = {0};
    entry.value = survival ? *recomp_memory_u32(SURVIVAL_SCORE) : kernel_call_lifted(sub_000BD3E0, NULL, 0);
    const uint32_t name = kernel_call_lifted(sub_00023BE0, NULL, 0);
    recomp_runtime.registers = saved;
    if (name) memcpy(entry.name, recomp_memory(name, 30u), 30u);
    const uint8_t id = tag ? (uint8_t)(FIRST_PAIR + partner) : NO_RECORD;
    entry.wins = survival ? *recomp_memory(OPPONENT_INDEX, 1u) : id;
    entry.id = survival ? id : 0;
    entry.reserved = 1;
    Record combined[TOP];
    merge_rows(combined, overall_address(survival, tag), board->overall, TOP, survival);
    const unsigned place = insert(combined, TOP, entry, survival, true);
    const unsigned own = insert(board->best[NO_RECORD], BEST, entry, survival, false);
    const unsigned pair = tag ? insert(board->best[partner], BEST, entry, survival, false) : BEST;
    const unsigned page = tag ? 4 + second : 1;
    if (place < TOP) *recomp_memory_u32(ranks + 4u * overall) = place;
    if (own < BEST) {
        *recomp_memory_u32(ranks + 4u * page) = NO_RECORD | (own << 8);
        if (place >= TOP) *recomp_memory_u32(result) = page;
    }
    if (tag && pair < BEST) {
        const uint32_t addr = overall_address(survival, true) + (10u + partner * BEST) * 40u;
        Record partner_rows[BEST];
        merge_rows(partner_rows, addr, board->best[partner], BEST, survival);
        for (unsigned i = 0; i < BEST; ++i) {
            if (memcmp(&partner_rows[i], &entry, sizeof entry) != 0) continue;
            *recomp_memory_u32(ranks + 4u * (page ^ 1u)) = partner | (i << 8);
            if (place >= TOP && own >= BEST) *recomp_memory_u32(result) = page ^ 1u;
            break;
        }
    }
    const bool changed = insert(board->overall, TOP, entry, survival, false) < TOP || own < BEST || pair < BEST;
    if (changed) save_records();
    kernel_return_caller_cleanup(place < TOP || own < BEST || pair < BEST);
}

/* Character Select asks for the two record types together. The highlighted
   fighter can change before the player has confirmed a character. */
static void select_record(void)
{
    if (!christie.enabled) {
        sub_00127690();
        return;
    }
    sync_profile_records();
    const uint32_t side = *recomp_memory(SIDE_SETUP, 1u) == 1u ? 0u : 1u;
    const bool her = *recomp_memory(PICKS + side * PICK_SIDE, 1u) == CHRISTIE;
    const bool tag = *recomp_memory(TAG_MATCH, 1u) != 0;
    const unsigned index = her ? NO_RECORD : kernel_arg(3) & 0xffu;
    const unsigned rank = kernel_arg(4);
    if (!christie.enabled || rank >= BEST || index >= FIGHTERS ||
        (!her && (!tag || (!records.boards[0][1].best[index][0].reserved &&
                           !records.boards[1][1].best[index][0].reserved)))) {
        sub_00127690();
        return;
    }
    for (unsigned survival = 0; survival < 2; ++survival) {
        const Record *extra = records.boards[survival][tag].best[index];
        Record row = extra[rank];
        if (!her) {
            Record view[BEST];
            merge_rows(view, overall_address(survival, tag) + (10u + index * BEST) * 40u, extra, BEST, survival);
            row = view[rank];
        } else if (!row.reserved) {
            row.value = survival ? 0 : MAX_TIME;
            row.name[0] = '-';
            if (survival) row.id = tag ? 105 : NO_RECORD;
            else row.wins = tag ? 105 : NO_RECORD;
        }
        memcpy(recomp_memory(kernel_arg(survival ? 1 : 2), sizeof row), &row, sizeof row);
    }
    kernel_return_caller_cleanup(0u);
}

/* The game reads Overall directly from the profile during draw. Its other
   Bonus pages use a separate sorted array with guest pointers to names. */
static void draw_records(RecompFunction draw, bool survival, bool bonus)
{
    if (!christie.enabled) {
        draw();
        return;
    }
    sync_profile_records();
    const unsigned page = bonus ? christie_get_u16(recomp_runtime.registers.ecx + 2u) % 4u : kernel_arg(3);
    if (!christie.enabled || (bonus && page != 0 && page != 2) || !*recomp_memory_u32(GAME_DATA)) {
        draw();
        return;
    }
    const bool tag = page >= 2, overall = page == 0 || page == 2;
    const Board *board = &records.boards[survival][tag];
    const unsigned index = overall ? 0 : kernel_arg(4) & 0xffu;
    if (index >= FIGHTERS) { draw(); return; }
    const unsigned count = overall ? TOP : BEST;
    const unsigned slot = index == NO_RECORD ? 0 : index;
    const uint32_t addr = overall_address(survival, tag) + (overall ? 0 : (10u + slot * BEST) * 40u);
    Record original[TOP], view[TOP];
    memcpy(original, recomp_memory(addr, count * 40u), count * 40u);
    if (index == NO_RECORD) {
        memcpy(view, board->best[index], BEST * sizeof *view);
        for (unsigned i = 0; i < BEST; ++i)
            if (!view[i].reserved) {
                view[i].value = survival ? 0 : MAX_TIME;
                if (survival) view[i].id = tag ? board->best[index][0].id : NO_RECORD;
                else view[i].wins = tag ? board->best[index][0].wins : NO_RECORD;
            }
    } else merge_rows(view, addr, overall ? board->overall : board->best[index], count, survival);

    const uint32_t arg = recomp_runtime.registers.esp + 16u;
    uint8_t *map = recomp_memory(STAT_TO_CHAR + NO_RECORD, 1u);
    const uint8_t old = *map;
    *map = CHRISTIE;
    if (index == NO_RECORD) *recomp_memory(arg, 1u) = 0;
    memcpy(recomp_memory(addr, count * 40u), view, count * 40u);
    draw();
    memcpy(recomp_memory(addr, count * 40u), original, count * 40u);
    if (index == NO_RECORD) *recomp_memory(arg, 1u) = NO_RECORD;
    *map = old;
}

static void bonus_time(void) { draw_records(sub_00094A50, false, true); }
static void bonus_survival(void) { draw_records(sub_00094CD0, true, true); }
static void result_time(void) { draw_records(sub_000C0A50, false, false); }
static void result_survival(void) { draw_records(sub_000C0F10, true, false); }

static void bonus_count(void)
{
    const uint32_t ui = recomp_runtime.registers.ecx;
    sub_000924C0();
    const unsigned page = christie_get_u16(ui + 2u);
    if (christie.enabled && names && (page == 1 || page == 5 || page == 8))
        christie_put_u16(ui + 4u, christie_get_u16(ui + 4u) + 1u);
}

typedef struct {
    uint8_t id, pad[3];
    uint32_t name, value;
    uint8_t wins, unused[3];
} BonusRow;
_Static_assert(sizeof(BonusRow) == 16, "ranking display row");

static void bonus_rows(void)
{
    if (!christie.enabled) {
        sub_00092B00();
        return;
    }
    sync_profile_records();
    const uint32_t ui = recomp_runtime.registers.ecx;
    const unsigned page = christie_get_u16(ui + 2u);
    const bool single = page == 1 || page == 5 || page == 8;
    if (!christie.enabled || !names || (!single && page != 3 && page != 7 && page != 9)) {
        sub_00092B00();
        return;
    }
    /* Sort only the disc rows before inserting ours. */
    const uint16_t height = christie_get_u16(ui + 4u);
    if (single && height) christie_put_u16(ui + 4u, height - 1u);
    sub_00092B00();
    christie_put_u16(ui + 4u, height);
    unsigned count = christie_get_u16(ui + 0x1c8u);
    const bool usage = page >= 8, survival = page >= 5;
    const unsigned limit = single ? FIGHTERS : 30;
    if (count > limit) count = limit;
    BonusRow rows[30];
    memcpy(rows, recomp_memory(BONUS_ROWS, count * sizeof *rows), count * sizeof *rows);
    for (unsigned index = single ? NO_RECORD : 0; index < (single ? FIGHTERS : NO_RECORD); ++index) {
        BonusRow add = {0};
        add.id = single ? NO_RECORD : (uint8_t)(FIRST_PAIR + index);
        if (usage) {
            add.value = records.plays[index];
            uint32_t *total = recomp_memory_u32(ui + 0x1c4u);
            *total += add.value;
        } else {
            const Record *best = records.boards[survival][!single].best[index];
            if (!single && !best->reserved) continue;
            add.value = best->reserved ? best->value : (survival ? 0 : MAX_TIME);
            add.wins = survival ? (uint8_t)best->wins : 0;
            add.name = names + index * 32u;
            memcpy(recomp_memory(add.name, 32u), best->name, 32u);
            if (!best->reserved) christie_put_u16(add.name, '-');
        }
        unsigned at = 0;
        while (at < count && !better(add.value, add.wins, rows[at].value,
                page == 7 || page == 5 ? rows[at].wins : 0, survival)) ++at;
        if (at == limit) continue;
        if (count < limit) ++count;
        memmove(rows + at + 1, rows + at, (count - at - 1) * sizeof *rows);
        rows[at] = add;
    }
    memcpy(recomp_memory(BONUS_ROWS, count * sizeof *rows), rows, count * sizeof *rows);
    christie_put_u16(ui + 0x1c8u, (uint16_t)count);
}

static void reset_records(RecompFunction reset, uint32_t caller, unsigned group)
{
    if (!christie.enabled) {
        reset();
        return;
    }
    sync_profile_records();
    const bool clear = christie.enabled && kernel_arg(0) == caller;
    reset();
    if (!clear) return;
    if (group < 4) memset(&records.boards[group / 2][group % 2], 0, sizeof(Board));
    else if (group == 4) records.plays[NO_RECORD] = 0;
    else memset(records.plays, 0, NO_RECORD * sizeof *records.plays);
    save_records();
}

static void clear_time(void) { reset_records(sub_00021910, 0x11dafcu, 0); }
static void clear_tag_time(void) { reset_records(sub_00022010, 0x11db0cu, 1); }
static void clear_survival(void) { reset_records(sub_00021960, 0x11db1fu, 2); }
static void clear_tag_survival(void) { reset_records(sub_00022430, 0x11db32u, 3); }
static void clear_usage(void) { reset_records(sub_00020910, 0x11db45u, 4); }
static void clear_tag_usage(void) { reset_records(sub_00020920, 0x11db58u, 5); }

static void decode_pair(void)
{
    const unsigned pair = kernel_arg(1) & 0xffu;
    if (!christie.enabled || pair < FIRST_PAIR || pair >= FIRST_PAIR + NO_RECORD) {
        sub_00021490();
        return;
    }
    *recomp_memory(kernel_arg(2), 1u) = (uint8_t)(pair - FIRST_PAIR);
    *recomp_memory(kernel_arg(3), 1u) = NO_RECORD;
    kernel_return_caller_cleanup(0u);
}

/* Use the eye strip from the existing 64x51 HUD portrait, in a silver frame. */
void christie_record_face(unsigned set, const uint32_t *face)
{
    uint32_t pixels[64 * 32] = {0};
    for (unsigned y = 0; y < 24; ++y)
        for (unsigned x = 0; x < 52; ++x)
            pixels[64 * y + x] = !x || !y || x == 51 || y == 23
                ? 0xffc0c0c0u : face[(y + 3) * FACE_SIZE + x + 1];
    const unsigned slot = RECOMP_RUNNER_SPRITE_CHRISTIE_RECORD_FACE + set;
    recomp_runner_sprite_argb(slot, 6u, 5u, pixels);
    recomp_runner_sprite_size(slot, 52, 24);
}

static void face(RecompFunction original, unsigned pop, bool her)
{
    if (!her || !christie.enabled || !christie.assets.faces) { original(); return; }
    const unsigned set = *recomp_memory(VIDEO_MODE_FLAGS, 1u) & 1u;
    kernel_return(pop, recomp_runner_sprite_id(RECOMP_RUNNER_SPRITE_CHRISTIE_RECORD_FACE + set));
}

static void result_face(void) { face(sub_000BD000, 0, (uint16_t)kernel_arg(1) == CHRISTIE); }
static void bonus_face(void) { face(sub_00092C20, 1, (uint16_t)kernel_arg(1) == NO_RECORD); }
static void personal_face(void) { face(sub_00099CC0, 1, (uint16_t)kernel_arg(1) == NO_RECORD); }
static void online_face(void)
{
    face(sub_000706A0, 2, (uint16_t)kernel_arg(1) != 0 && (uint16_t)kernel_arg(2) == NO_RECORD);
}

RecompFunction christie_lookup_records(uint32_t address)
{
    switch (address) {
    case RECORD_RANKS: return record_ranks;
    case 0x127690: return select_record;
    case 0xc0a50: return result_time;
    case 0xc0f10: return result_survival;
    case 0x924c0: return bonus_count;
    case 0x92b00: return bonus_rows;
    case 0x94a50: return bonus_time;
    case 0x94cd0: return bonus_survival;
    case 0x21910: return clear_time;
    case 0x22010: return clear_tag_time;
    case 0x21960: return clear_survival;
    case 0x22430: return clear_tag_survival;
    case 0x20910: return clear_usage;
    case 0x20920: return clear_tag_usage;
    case 0x21490: return decode_pair;
    case 0xbd000: return result_face;
    case 0x92c20: return bonus_face;
    case 0x99cc0: return personal_face;
    case 0x706a0: return online_face;
    default: return christie_lookup_unlocks(address);
    }
}
