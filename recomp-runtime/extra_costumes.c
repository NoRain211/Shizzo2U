/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "extra_costumes.h"
#include "big_xpr.h"
#include "multi_cloth.h"
#include "kernel_abi.h"
#include "mod_loader.h"
#include "runner_assets.h"
#include "stop_report.h"

#include <stdio.h>
#include <string.h>

/* A group is one menu line, possibly with several hairstyles. The game
   inlines the walk from group widths to costume IDs in several places.
   Give it longer rows in runner memory. Keep the profile's group limits
   (also used to award the next unlock) and the disc file IDs unchanged. */
enum {
    CHARACTER_ORDER = 0x006959dcu, PLAYABLE = 15u, CHARACTERS = 25u,
    ID_COUNT = 0x006e0ee8u, GROUP_COUNT = 0x006e0f08u,
    IDS = 0x006e0f28u, WIDTHS = 0x006e0fa0u,
    FILE_PAIRS = 0x00693b54u, /* second pointer of each 8-byte fighter row */
    COSTUME_VALUES = 0x006b2870u, /* single, tag and team calculations at 0x116840..0x1169b0 */
    UNLOCKED = 0x0011e410u, UNLOCKED_TAIL = 0x0011ed40u,
    FIND_POSITION = 0x0011e490u, GROUP_WIDTH = 0x0011e540u, RESOLVE_COSTUME = 0x0011e570u,
    SELECT_COLUMN = 0x001235e0u, CHOOSE_COSTUME = 0x00123e90u, START_READ = 0x000d6f60u,
    PAD_FOR_SIDE = 0x008a56dcu, PAD_STATE_BASE = 0x006e2264u,
    FPS_LIMIT = 0x0087d48eu, PREVIEW_READY_BASE = 0x00df5a8du, SFX_CURSOR = 0x23u,
    /* Stock IDs end at 79. Stay below the signed byte boundary. */
    FIRST_EXTRA = RECOMP_EXTRA_COSTUME_FIRST, SLOTS = RECOMP_EXTRA_COSTUME_SLOTS, FIRST_FILE = 0x4000u,
    FIRST_STOCK_FILE = FIRST_FILE + 2u * CHARACTERS * SLOTS, MAX_STOCK_REPLACEMENTS = 256u,
    MAX_STOCK_GROUPS = 24u, MAX_STOCK_EXTRAS = 8u,
    MAX_COLS = 8u, /* Left/Right color variants per standalone extra row */
    MAX_HAIRS = 4u, /* Held-button hairstyles per color variant (h0..h3) */
    MAX_VARIANTS = 16u, /* Max Left/Right color variants per visible Cos. row */
    MAX_GROUPS = MAX_STOCK_GROUPS + SLOTS,
    CAT_MAX_BYTES = 0x000c0000u,
    COMPLETE = 3u, /* outside the three async slots */
};

extern void sub_0011E410(void);
extern void sub_0011E490(void);
extern void sub_0011E540(void);
extern void sub_0011E570(void);
extern void sub_001235E0(void);
extern void sub_00123E90(void);
extern void sub_00134550(void);
extern void sub_0011B4B0(void);
extern void sub_0011B510(void);
extern void sub_0011EFF0(void);
extern void sub_000FED70(void);
extern void sub_001214B0(void);
extern void sub_0012E890(void);
extern void sub_0011F1C0(void);
extern void sub_000D6F60(void);

typedef struct CostumeFile {
    const char *path;
    uint32_t size;
} CostumeFile;

typedef struct CostumeRow {
    uint32_t ids, widths, pairs, values;
    uint32_t stock_ids, stock_widths, stock_pairs, stock_values;
    uint8_t stock_count, stock_groups, visible, visible_stock_groups, total_groups;
    uint8_t added, added_groups, standalone_added, stock_replaced;
    uint8_t extra[SLOTS];
    uint8_t group_widths[SLOTS];
    uint8_t extra_var_count[SLOTS];
    uint8_t extra_var_hairs[SLOTS][MAX_COLS];
    uint8_t stock_extra[MAX_STOCK_GROUPS][MAX_STOCK_EXTRAS][MAX_HAIRS];
    uint8_t stock_extra_hairs[MAX_STOCK_GROUPS][MAX_STOCK_EXTRAS];
    uint8_t stock_extra_count[MAX_STOCK_GROUPS];
    uint8_t stock_merge_parent[MAX_STOCK_GROUPS];
    uint8_t vis_var_count[MAX_GROUPS];
    uint8_t vis_var_base[MAX_GROUPS][MAX_VARIANTS];
    uint8_t vis_var_hairs[MAX_GROUPS][MAX_VARIANTS];
    bool has_stock_merges;
} CostumeRow;

static CostumeRow rows[CHARACTERS];
static CostumeFile files[2u * CHARACTERS * SLOTS];
static CostumeFile stock_files[2u * MAX_STOCK_REPLACEMENTS];
static unsigned stock_file_count;
static bool installed, session_online;

static bool row_active(const CostumeRow *row)
{
    return row->added != 0u || row->has_stock_merges || row->stock_replaced != 0u;
}
static uint8_t selected_var[2];
static uint8_t last_char[2] = { 0xffu, 0xffu };
static uint8_t last_group[2] = { 0xffu, 0xffu };
static uint8_t active_side = 0xffu;
static uint8_t confirm_preview_col;
static bool confirmed_this_tick;

static void reset_variant_state(void)
{
    selected_var[0] = selected_var[1] = 0u;
    last_char[0] = last_char[1] = 0xffu;
    last_group[0] = last_group[1] = 0xffu;
    active_side = 0xffu;
    confirm_preview_col = 0u;
    confirmed_this_tick = false;
}

static uint8_t current_variant_count(unsigned c, unsigned group)
{
    if (session_online || c >= CHARACTERS) return 1u;
    const CostumeRow *row = &rows[c];
    if (!row_active(row) || group >= row->total_groups) return 1u;
    return row->vis_var_count[group] > 0u ? row->vis_var_count[group] : 1u;
}

static uint8_t variant_base_col(unsigned c, unsigned group, unsigned var_idx)
{
    if (session_online || c >= CHARACTERS) return 0u;
    const CostumeRow *row = &rows[c];
    if (!row_active(row) || group >= row->total_groups) return 0u;
    if (var_idx >= row->vis_var_count[group]) return 0u;
    return row->vis_var_base[group][var_idx];
}

static uint8_t variant_of_id(unsigned c, unsigned group, uint8_t id)
{
    if (session_online || c >= CHARACTERS) return 0u;
    const CostumeRow *row = &rows[c];
    if (!row_active(row) || group >= row->total_groups) return 0u;
    const unsigned vc = row->vis_var_count[group];
    if (vc <= 1u) return 0u;
    const uint32_t widths_ptr = *recomp_memory_u32(WIDTHS + c * 4u);
    const uint32_t ids_ptr = *recomp_memory_u32(IDS + c * 4u);
    const unsigned id_count = *recomp_memory(ID_COUNT + c, 1u);
    if (widths_ptr == 0u || ids_ptr == 0u) return 0u;
    const uint8_t *widths = recomp_memory(widths_ptr, group + 1u);
    unsigned base = 0u;
    for (unsigned g = 0u; g < group; ++g) base += widths[g];
    if (base + widths[group] > id_count) return 0u;
    const uint8_t *ids = recomp_memory(ids_ptr, id_count);
    for (unsigned v = 0u; v < vc; ++v) {
        const unsigned vb = row->vis_var_base[group][v];
        const unsigned vh = row->vis_var_hairs[group][v];
        for (unsigned h = 0u; h < vh && vb + h < widths[group]; ++h) {
            if (ids[base + vb + h] == id) return (uint8_t)v;
        }
    }
    return 0u;
}

/* Offline stock DOA2U same-outfit recolor pairs folded onto Left/Right columns
   of their primary Cos. row. Guarded by exact stock_groups and stock_count so
   online tables and synthetic tests stay untouched. */
typedef struct StockMergeRule {
    uint8_t character, expected_groups, expected_count, child, parent;
} StockMergeRule;

static const StockMergeRule stock_merges[] = {
    /* Zack (00): rainbow tank, alien suit */
    { 0u, 8u, 8u, 5u, 1u }, { 0u, 8u, 8u, 6u, 2u },
    /* Tina (01): skull leather, ABOVE BOARD swimsuit, twin-star bikini */
    { 1u, 16u, 16u, 5u, 2u }, { 1u, 16u, 16u, 10u, 7u }, { 1u, 16u, 16u, 15u, 11u },
    /* Jann Lee (02): mandarin kung-fu, formal waiter vest */
    { 2u, 8u, 8u, 1u, 0u }, { 2u, 8u, 8u, 5u, 4u },
    /* Ryu (04): Black Falcon/Fiend, sleeveless gi, hooded ninja, split-tabard */
    { 4u, 9u, 9u, 8u, 0u }, { 4u, 9u, 9u, 2u, 1u }, { 4u, 9u, 9u, 4u, 3u }, { 4u, 9u, 9u, 6u, 5u },
    /* Kasumi (05): kunoichi, puff-sleeve kunoichi, sailor, floral halter, overalls, Xbox black */
    { 5u, 20u, 80u, 1u, 0u }, { 5u, 20u, 80u, 3u, 2u }, { 5u, 20u, 80u, 5u, 4u },
    { 5u, 20u, 80u, 11u, 6u }, { 5u, 20u, 80u, 19u, 8u }, { 5u, 20u, 80u, 14u, 9u },
    /* Gen Fu (06): tiger-stripe robes, kung-fu tunic */
    { 6u, 8u, 8u, 1u, 0u }, { 6u, 8u, 8u, 4u, 0u }, { 6u, 8u, 8u, 6u, 5u },
    /* Helena (07): lace-up catsuit, DOAXBV bikini */
    { 7u, 13u, 13u, 7u, 5u }, { 7u, 13u, 13u, 12u, 11u },
    /* Leon (08): collared button-down shirt */
    { 8u, 7u, 7u, 6u, 4u },
    /* Lei Fang (12): 5 phoenix qipaos, Tai Chi blouse, sleeveless phoenix tank, wreath top */
    { 12u, 20u, 47u, 1u, 0u }, { 12u, 20u, 47u, 6u, 0u }, { 12u, 20u, 47u, 10u, 0u }, { 12u, 20u, 47u, 15u, 0u },
    { 12u, 20u, 47u, 11u, 2u }, { 12u, 20u, 47u, 7u, 5u }, { 12u, 20u, 47u, 12u, 5u }, { 12u, 20u, 47u, 13u, 9u },
    /* Ayane (13): butterfly dress, western school uniform, denim overalls */
    { 13u, 20u, 20u, 2u, 1u }, { 13u, 20u, 20u, 4u, 3u }, { 13u, 20u, 20u, 18u, 8u },
    /* Hitomi (21): lace-up corset, collared tennis/cheer, polka-dot bikini */
    { 21u, 14u, 14u, 5u, 4u }, { 21u, 14u, 14u, 9u, 8u }, { 21u, 14u, 14u, 13u, 12u },
    /* Bayman (24): tactical flak vest + camo */
    { 24u, 6u, 6u, 2u, 0u },
};

static void init_stock_merges(unsigned c, CostumeRow *row)
{
    memset(row->stock_merge_parent, 0xff, sizeof row->stock_merge_parent);
    row->has_stock_merges = false;
    for (unsigned i = 0u; i < sizeof stock_merges / sizeof stock_merges[0]; ++i) {
        const StockMergeRule *r = &stock_merges[i];
        if (r->character == c && r->expected_groups == row->stock_groups &&
            r->expected_count == row->stock_count &&
            r->child < row->stock_groups && r->parent < r->child) {
            row->stock_merge_parent[r->child] = r->parent;
            row->has_stock_merges = true;
        }
    }
}

static uint8_t read_group(uint32_t state)
{
    const int8_t slot = (int8_t)*recomp_memory(state + 0x14u, 1u);
    return *recomp_memory((uint32_t)((int32_t)state + slot), 1u);
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static const char *inspect_costume(const char *key, bool model, uint32_t *bytes)
{
    const char *path = recomp_mod_replacement(key);
    if (path == NULL) return NULL;
    FILE *f = fopen(path, "rb");
    if (f == NULL) return NULL;
    uint8_t head[12];
    const bool ok = fseek(f, 0, SEEK_END) == 0;
    const long end = ok ? ftell(f) : -1;
    const bool read_ok = end >= 12 && fseek(f, 0, SEEK_SET) == 0 && fread(head, 1u, sizeof head, f) == sizeof head;
    fclose(f);
    if (!read_ok || (unsigned long)end > UINT32_MAX) return NULL;
    uint32_t size = (uint32_t)end;
    if (model) {
        const uint32_t header = le32(head + 8u);
        if (memcmp(head, "XPR0", 4u) != 0 || le32(head + 4u) != size || header < 20u || header > size) return NULL;
        if (size > RECOMP_BIG_XPR_SLOT_BYTES) {
            if (header > RECOMP_BIG_XPR_SLOT_BYTES || size - header > RECOMP_BIG_XPR_MAX_DATA) return NULL;
            size = header; /* big_xpr.c loads the data section when the model opens */
        }
    } else if (size < 32u || size > CAT_MAX_BYTES || le32(head) != 32u) {
        return NULL;
    }
    *bytes = size;
    return path;
}

/* In Earn mode only the unlocked prefix precedes the new outfits. Restore
   that prefix from the original rows whenever the profile or setting changes,
   folding same-outfit stock recolors and stock-attached mod variants onto
   their primary Cos. row. */
static void show_groups(unsigned character, unsigned unlocked)
{
    CostumeRow *row = &rows[character];
    if (unlocked == row->visible) return;
    if (unlocked > row->stock_groups || row->stock_groups > MAX_STOCK_GROUPS) recomp_stop(2, "extra-costumes:count");
    const unsigned max_groups = row->stock_groups + row->added_groups;
    uint8_t *widths = recomp_memory(row->widths, max_groups > 0x15u ? max_groups : 0x15u);
    uint8_t *ids = recomp_memory(row->ids, row->stock_count + row->added);
    const uint8_t *stock_widths = recomp_memory(row->stock_widths, row->stock_groups);
    const uint8_t *stock_ids = recomp_memory(row->stock_ids, row->stock_count);

    unsigned orig_off[MAX_STOCK_GROUPS];
    unsigned pos = 0u;
    for (unsigned g = 0u; g < row->stock_groups; ++g) {
        orig_off[g] = pos;
        pos += stock_widths[g];
    }
    if (pos > row->stock_count) recomp_stop(2, "extra-costumes:groups");

    unsigned out_g = 0u, out_id = 0u;
    for (unsigned g = 0u; g < unlocked; ++g) {
        if (row->stock_merge_parent[g] < unlocked) continue;
        unsigned w = 0u, vc = 0u;
        if (vc < MAX_VARIANTS) {
            row->vis_var_base[out_g][vc] = (uint8_t)w;
            row->vis_var_hairs[out_g][vc] = stock_widths[g];
            ++vc;
        }
        for (unsigned k = 0u; k < stock_widths[g]; ++k) {
            ids[out_id++] = stock_ids[orig_off[g] + k];
            ++w;
        }
        for (unsigned ch = g + 1u; ch < unlocked; ++ch) {
            if (row->stock_merge_parent[ch] != g) continue;
            if (vc < MAX_VARIANTS) {
                row->vis_var_base[out_g][vc] = (uint8_t)w;
                row->vis_var_hairs[out_g][vc] = stock_widths[ch];
                ++vc;
            }
            for (unsigned k = 0u; k < stock_widths[ch]; ++k) {
                ids[out_id++] = stock_ids[orig_off[ch] + k];
                ++w;
            }
        }
        for (unsigned k = 0u; k < row->stock_extra_count[g]; ++k) {
            const uint8_t hairs = row->stock_extra_hairs[g][k];
            if (vc < MAX_VARIANTS) {
                row->vis_var_base[out_g][vc] = (uint8_t)w;
                row->vis_var_hairs[out_g][vc] = hairs;
                ++vc;
            }
            for (unsigned h = 0u; h < hairs; ++h) {
                ids[out_id++] = row->stock_extra[g][k][h];
                ++w;
            }
        }
        for (unsigned ch = g + 1u; ch < unlocked; ++ch) {
            if (row->stock_merge_parent[ch] != g) continue;
            for (unsigned k = 0u; k < row->stock_extra_count[ch]; ++k) {
                const uint8_t hairs = row->stock_extra_hairs[ch][k];
                if (vc < MAX_VARIANTS) {
                    row->vis_var_base[out_g][vc] = (uint8_t)w;
                    row->vis_var_hairs[out_g][vc] = hairs;
                    ++vc;
                }
                for (unsigned h = 0u; h < hairs; ++h) {
                    ids[out_id++] = row->stock_extra[ch][k][h];
                    ++w;
                }
            }
        }
        row->vis_var_count[out_g] = (uint8_t)vc;
        widths[out_g++] = (uint8_t)w;
    }
    row->visible_stock_groups = (uint8_t)out_g;

    for (unsigned eg = 0u; eg < row->added_groups; ++eg) {
        unsigned w = 0u, vc = 0u;
        for (unsigned v = 0u; v < row->extra_var_count[eg]; ++v) {
            const uint8_t hairs = row->extra_var_hairs[eg][v];
            if (vc < MAX_VARIANTS) {
                row->vis_var_base[out_g][vc] = (uint8_t)w;
                row->vis_var_hairs[out_g][vc] = hairs;
                ++vc;
            }
            w += hairs;
        }
        row->vis_var_count[out_g] = (uint8_t)vc;
        widths[out_g++] = row->group_widths[eg];
    }
    memcpy(ids + out_id, row->extra, row->standalone_added);
    out_id += row->standalone_added;

    /* Battle records validate against the full list, including locked IDs. */
    for (unsigned g = unlocked; g < row->stock_groups; ++g) {
        row->vis_var_count[out_g] = 1u;
        row->vis_var_base[out_g][0] = 0u;
        row->vis_var_hairs[out_g][0] = stock_widths[g];
        widths[out_g++] = stock_widths[g];
        for (unsigned k = 0u; k < stock_widths[g]; ++k) {
            ids[out_id++] = stock_ids[orig_off[g] + k];
        }
    }
    row->total_groups = (uint8_t)out_g;
    *recomp_memory(ID_COUNT + character, 1u) = (uint8_t)out_id;
    row->visible = (uint8_t)unlocked;
}

void recomp_extra_costumes_set_online(bool online)
{
    session_online = online;
    reset_variant_state();
    for (unsigned c = 0u; c < CHARACTERS; ++c) {
        CostumeRow *row = &rows[c];
        if (!row_active(row)) continue;
        *recomp_memory_u32(IDS + c * 4u) = online ? row->stock_ids : row->ids;
        *recomp_memory_u32(WIDTHS + c * 4u) = online ? row->stock_widths : row->widths;
        *recomp_memory_u32(FILE_PAIRS + c * 8u) = online ? row->stock_pairs : row->pairs;
        *recomp_memory_u32(COSTUME_VALUES + c * 4u) = online ? row->stock_values : row->values;
        if (online) {
            *recomp_memory(ID_COUNT + c, 1u) = row->stock_count;
            row->visible = 0xffu;
        } else {
            show_groups(c, row->stock_groups);
        }
    }
}

static bool load_costume_pair(unsigned c, CostumeRow *row, const char *stem, uint8_t *id_out)
{
    const unsigned raw_idx = row->added;
    const unsigned index = (c * SLOTS + raw_idx) * 2u;
    CostumeFile *pair = &files[index];
    char key[48];
    snprintf(key, sizeof key, "costumes/%02u/%s.xpr", c, stem);
    pair[0].path = inspect_costume(key, true, &pair[0].size);
    snprintf(key, sizeof key, "costumes/%02u/%s.cat", c, stem);
    pair[1].path = inspect_costume(key, false, &pair[1].size);
    if (pair[0].path == NULL || pair[1].path == NULL) {
        if (pair[0].path != NULL || pair[1].path != NULL)
            fprintf(stderr, "recomp mods: incomplete costume %02u/%s skipped\n", c, stem);
        pair[0].path = pair[1].path = NULL;
        return false;
    }
    *id_out = (uint8_t)(FIRST_EXTRA + raw_idx);
    ++row->added;
    return true;
}

static void install_row(unsigned c)
{
    CostumeRow *row = &rows[c];
    row->stock_count = *recomp_memory(ID_COUNT + c, 1u);
    row->stock_groups = *recomp_memory(GROUP_COUNT + c, 1u);
    row->stock_ids = *recomp_memory_u32(IDS + c * 4u);
    row->stock_widths = *recomp_memory_u32(WIDTHS + c * 4u);
    row->stock_pairs = *recomp_memory_u32(FILE_PAIRS + c * 8u);
    row->stock_values = *recomp_memory_u32(COSTUME_VALUES + c * 4u);
    init_stock_merges(c, row);

    /* Mod variants attached to stock rows: costumes/<cc>/s<stock_group>_<col>[h<h>]. */
    const unsigned sg_limit = row->stock_groups < MAX_STOCK_GROUPS ? row->stock_groups : MAX_STOCK_GROUPS;
    for (unsigned g = 0u; g < sg_limit && row->added < SLOTS; ++g) {
        for (unsigned col = 0u; col < MAX_STOCK_EXTRAS && row->added < SLOTS; ++col) {
            char stem[20];
            snprintf(stem, sizeof stem, "s%02u_%u", g, col);
            uint8_t id = 0u;
            if (!load_costume_pair(c, row, stem, &id)) continue;
            const unsigned idx = row->stock_extra_count[g]++;
            row->stock_extra[g][idx][0] = id;
            uint8_t hairs = 1u;
            for (unsigned h = 1u; h < MAX_HAIRS && row->added < SLOTS; ++h) {
                snprintf(stem, sizeof stem, "s%02u_%uh%u", g, col, h);
                if (!load_costume_pair(c, row, stem, &id)) break;
                row->stock_extra[g][idx][hairs++] = id;
            }
            row->stock_extra_hairs[g][idx] = hairs;
        }
    }

    /* Standalone extra rows: costumes/<cc>/<slot>[_<col>][h<h>]. */
    for (unsigned slot = 0u; slot < SLOTS && row->added < SLOTS; ++slot) {
        uint8_t group_width = 0u, var_count = 0u;
        for (unsigned col = 0u; col < MAX_COLS && row->added < SLOTS; ++col) {
            char stem[20];
            if (col == 0u) snprintf(stem, sizeof stem, "%02u", slot);
            else snprintf(stem, sizeof stem, "%02u_%u", slot, col);
            uint8_t id = 0u;
            if (!load_costume_pair(c, row, stem, &id)) {
                if (col == 0u) break;
                continue;
            }
            row->extra[row->standalone_added++] = id;
            uint8_t hairs = 1u;
            for (unsigned h = 1u; h < MAX_HAIRS && row->added < SLOTS; ++h) {
                if (col == 0u) snprintf(stem, sizeof stem, "%02uh%u", slot, h);
                else snprintf(stem, sizeof stem, "%02u_%uh%u", slot, col, h);
                if (!load_costume_pair(c, row, stem, &id)) break;
                row->extra[row->standalone_added++] = id;
                ++hairs;
            }
            row->extra_var_hairs[row->added_groups][var_count++] = hairs;
            group_width = (uint8_t)(group_width + hairs);
        }
        if (group_width > 0u) {
            row->extra_var_count[row->added_groups] = var_count;
            row->group_widths[row->added_groups++] = group_width;
        }
    }

    /* Offline stock costume replacements: costumes/<cc>/r<raw_id>.{xpr,cat,mcl}.
       Overwrites row->pairs[raw_id] offline; online restores row->stock_pairs. */
    const uint8_t *ids = recomp_memory(row->stock_ids, row->stock_count);
    unsigned span = 0u;
    for (unsigned i = 0u; i < row->stock_count; ++i)
        if (span <= ids[i]) span = ids[i] + 1u;
    uint16_t stock_rep_file[FIRST_EXTRA];
    memset(stock_rep_file, 0, sizeof stock_rep_file);
    const unsigned rep_limit = span < FIRST_EXTRA ? span : FIRST_EXTRA;
    for (unsigned raw_id = 0u; raw_id < rep_limit && stock_file_count + 2u <= 2u * MAX_STOCK_REPLACEMENTS; ++raw_id) {
        char key[48];
        uint32_t xpr_size = 0u, cat_size = 0u;
        snprintf(key, sizeof key, "costumes/%02u/r%02u.xpr", c, raw_id);
        const char *xpr_path = inspect_costume(key, true, &xpr_size);
        snprintf(key, sizeof key, "costumes/%02u/r%02u.cat", c, raw_id);
        const char *cat_path = inspect_costume(key, false, &cat_size);
        if (xpr_path == NULL || cat_path == NULL) {
            if (xpr_path != NULL || cat_path != NULL)
                fprintf(stderr, "recomp mods: incomplete stock replacement %02u/r%02u skipped\n", c, raw_id);
            continue;
        }
        const unsigned file = FIRST_STOCK_FILE + stock_file_count;
        stock_files[stock_file_count++] = (CostumeFile){ xpr_path, xpr_size };
        stock_files[stock_file_count++] = (CostumeFile){ cat_path, cat_size };
        stock_rep_file[raw_id] = (uint16_t)file;
        ++row->stock_replaced;
    }
    if (!row_active(row)) return;

    const unsigned width_alloc = row->stock_groups + row->added_groups > 0x15u
        ? (unsigned)(row->stock_groups + row->added_groups) : 0x15u;
    row->ids = recomp_runner_alloc(row->stock_count + row->added, 1u);
    row->widths = recomp_runner_alloc(width_alloc, 1u);
    row->pairs = recomp_runner_alloc((FIRST_EXTRA + SLOTS) * 4u, 4u);
    row->values = recomp_runner_alloc(FIRST_EXTRA + SLOTS, 1u);
    row->visible = 0xffu;

    /* These two tables use the raw ID, including gaps and story-only
       costumes. Preserve every original index. Added outfits borrow the
       first selectable outfit's value for the battle calculation. */
    if (!span || span > FIRST_EXTRA) recomp_stop(2, "extra-costumes:ids");
    memcpy(recomp_memory(row->pairs, span * 4u), recomp_memory(row->stock_pairs, span * 4u), span * 4u);
    memcpy(recomp_memory(row->values, span), recomp_memory(row->stock_values, span), span);
    for (unsigned raw_id = 0u; raw_id < rep_limit; ++raw_id) {
        if (stock_rep_file[raw_id] == 0u) continue;
        const unsigned file = stock_rep_file[raw_id];
        *recomp_memory_u32(row->pairs + raw_id * 4u) = file | ((file + 1u) << 16);
    }
    for (unsigned i = 0u; i < row->added; ++i) {
        const unsigned id = FIRST_EXTRA + i;
        const unsigned file = FIRST_FILE + (c * SLOTS + i) * 2u;
        *recomp_memory_u32(row->pairs + id * 4u) = file | ((file + 1u) << 16);
        *recomp_memory(row->values + id, 1u) = *recomp_memory(row->stock_values + ids[0], 1u);
    }
    installed = true;
    fprintf(stderr, "recomp mods: fighter %02u: %u stock groups (%u replaced) + %u extra groups (%u extra costumes)\n",
        c, row->stock_groups, row->stock_replaced, row->added_groups, row->added);
}

uint8_t recomp_extra_costume_group(unsigned character, unsigned id, unsigned unlocked)
{
    if (session_online || character >= CHARACTERS) return 0u;
    const CostumeRow *row = &rows[character];
    if (!row_active(row)) return 0u;
    show_groups(character, unlocked);
    const unsigned active_groups = (unsigned)row->visible_stock_groups + row->added_groups;
    const uint8_t *widths = recomp_memory(row->widths, active_groups);
    const uint8_t *ids = recomp_memory(row->ids, row->stock_count + row->added);
    unsigned at = 0u;
    for (unsigned group = 0u; group < active_groups; ++group) {
        for (unsigned col = 0u; col < widths[group]; ++col) {
            if (ids[at++] == id) return (uint8_t)group;
        }
    }
    return 0u;
}

void recomp_extra_costumes_install(void)
{
    memset(rows, 0, sizeof rows);
    memset(files, 0, sizeof files);
    memset(stock_files, 0, sizeof stock_files);
    stock_file_count = 0u;
    installed = false;
    reset_variant_state();
    for (unsigned i = 0u; i < PLAYABLE; ++i) {
        const unsigned character = *recomp_memory(CHARACTER_ORDER + i, 1u);
        if (character < CHARACTERS) install_row(character);
    }
}

/* Both cdecl (character, side) entries reach the same body. The draw path
   calls a tail jump that bypasses the first entry's manual binding. */
static void unlocked_groups(void)
{
    const unsigned c = (uint8_t)kernel_arg(1u);
    sub_0011E410();
    if (session_online || c >= CHARACTERS || !row_active(&rows[c])) return;
    const unsigned unlocked = (uint8_t)recomp_runtime.registers.eax;
    show_groups(c, unlocked);
    recomp_runtime.registers.eax = (recomp_runtime.registers.eax & ~0xffu)
        | (uint32_t)(rows[c].visible_stock_groups + rows[c].added_groups);
}

/* select_find_costume_position(character, id, column_out) stops at the
   original group count. Give each addition its own identity in mirrors. */
static void find_position(void)
{
    const unsigned c = (uint8_t)kernel_arg(1u);
    const unsigned id = (uint8_t)kernel_arg(2u);
    if (!session_online && c < CHARACTERS && row_active(&rows[c])) {
        const CostumeRow *row = &rows[c];
        const unsigned total_groups = row->total_groups;
        const uint8_t *widths = recomp_memory(row->widths, total_groups);
        const uint8_t *ids = recomp_memory(row->ids, row->stock_count + row->added);
        unsigned at = 0u;
        for (unsigned group = 0u; group < total_groups; ++group) {
            for (unsigned col = 0u; col < widths[group]; ++col) {
                if (ids[at++] != id) continue;
                *recomp_memory(kernel_arg(3u), 1u) = (uint8_t)col;
                kernel_return_caller_cleanup(group);
                return;
            }
        }
        *recomp_memory(kernel_arg(3u), 1u) = 0u;
        kernel_return_caller_cleanup(0u);
        return;
    }
    sub_0011E490();
}

/* costume_group_width(character, group), cdecl: stock clamps group to 0x14 (20).
   Extend the bound to the fighter's extra groups so button-held hairstyle/variant
   columns work on Cos. 21+. */
static void group_width(void)
{
    const unsigned c = (uint8_t)kernel_arg(1u);
    const unsigned group = (uint8_t)kernel_arg(2u);
    if (!session_online && c < CHARACTERS && row_active(&rows[c])) {
        const CostumeRow *row = &rows[c];
        const unsigned total = row->total_groups;
        const unsigned clamped = group < total ? group : total - 1u;
        const uint8_t w = *recomp_memory(row->widths + clamped, 1u);
        recomp_runtime.registers.eax = (recomp_runtime.registers.eax & ~0xffu) | w;
        recomp_runtime.registers.esp += 4u;
        return;
    }
    sub_0011E540();
}

/* select_costume_column_from_pad (0x1235e0, regcall CL=char, AL=group, ESI=side):
   Left/Right picks the color variant (base column); held modifier buttons pick
   the hairstyle offset within that color variant only. Feed the selected color
   variant's hairstyle count to the native pad check and add its base column. */
static void select_column(void)
{
    const unsigned c = (uint8_t)recomp_runtime.registers.ecx;
    const unsigned group = (uint8_t)recomp_runtime.registers.eax;
    const unsigned side = active_side;
    confirmed_this_tick = true;
    if (!session_online && c < CHARACTERS && row_active(&rows[c])) {
        const CostumeRow *row = &rows[c];
        const unsigned total = row->total_groups;
        const unsigned clamped = group < total ? group : total - 1u;
        const unsigned vc = row->vis_var_count[clamped];
        const unsigned v = (side < 2u && selected_var[side] < vc) ? selected_var[side] : 0u;
        const uint8_t base = vc > 0u ? row->vis_var_base[clamped][v] : 0u;
        const uint8_t hairs = vc > 0u ? row->vis_var_hairs[clamped][v] : 1u;
        const unsigned slot = clamped < 0x14u ? clamped : 0x14u;
        uint8_t *wslot = recomp_memory(row->widths + slot, 1u);
        const uint8_t saved = *wslot;
        *wslot = hairs;
        sub_001235E0();
        *wslot = saved;
        const uint8_t hair_off = (uint8_t)(recomp_runtime.registers.eax & 0xffu);
        const uint8_t final_col = (uint8_t)(base + (hair_off < hairs ? hair_off : 0u));
        recomp_runtime.registers.eax = (recomp_runtime.registers.eax & ~0xffu) | final_col;
        confirm_preview_col = base;
        return;
    }
    sub_001235E0();
}

/* sub_00122FA0 resolves the chosen column for the fight and then calls
   sub_0011E570(char, group, 0, side) to keep the Character Select confirm pose
   on column 0 (hiding classic held-button hairstyles). When the player picked
   a visible variant with Left/Right, keep the confirm pose on that variant. */
static void resolve_costume(void)
{
    if (confirm_preview_col != 0u && !session_online && (uint8_t)kernel_arg(3u) == 0u) {
        uint32_t *col_arg = recomp_memory_u32(recomp_runtime.registers.esp + 12u);
        const uint32_t saved = *col_arg;
        *col_arg = (saved & ~0xffu) | confirm_preview_col;
        sub_0011E570();
        *col_arg = saved;
        return;
    }
    sub_0011E570();
}

/* select_state_choose_costume(menu, state): the costume list only reads Up,
   Down, A and B. Poll Left and Right while the list stays open so grouped
   color variants cycle live on the 3D preview without moving the fighter
   cursor; hairstyles stay on held modifier buttons per color variant. */
static void costume_menu_tick(void)
{
    const uint32_t state = kernel_arg(2u);
    const unsigned side = *recomp_memory(state + 0x18u, 1u);
    const uint8_t char_before = *recomp_memory(state + 0x12u, 1u);
    const uint8_t group_before = read_group(state);
    const uint32_t open_before = *recomp_memory_u32(state + 0x38u);
    if (!session_online && side < 2u && (char_before != last_char[side] || group_before != last_group[side])) {
        last_char[side] = char_before;
        last_group[side] = group_before;
        selected_var[side] = variant_of_id(char_before, group_before, *recomp_memory(state + 0x13u, 1u));
    }
    active_side = side < 2u ? (uint8_t)side : 0xffu;
    confirm_preview_col = 0u;
    confirmed_this_tick = false;
    sub_00123E90();
    active_side = 0xffu;
    confirm_preview_col = 0u;

    if (session_online || side >= 2u) return;
    const uint32_t open_after = *recomp_memory_u32(state + 0x38u);
    if (confirmed_this_tick || open_after == 0u || open_after != open_before) {
        selected_var[side] = 0u;
        last_char[side] = 0xffu;
        last_group[side] = 0xffu;
        return;
    }

    const RecompRegisters saved = recomp_runtime.registers;
    if (kernel_call_lifted(sub_00134550, NULL, 0u) != 0u) {
        recomp_runtime.registers = saved;
        return;
    }

    const uint8_t c = *recomp_memory(state + 0x12u, 1u);
    const uint8_t group = read_group(state);
    const unsigned var_count = current_variant_count(c, group);
    if (c != last_char[side] || group != last_group[side] || c != char_before || group != group_before) {
        last_char[side] = c;
        last_group[side] = group;
        selected_var[side] = variant_of_id(c, group, *recomp_memory(state + 0x13u, 1u));
        recomp_runtime.registers = saved;
        return;
    }
    if (var_count <= 1u) {
        selected_var[side] = 0u;
        recomp_runtime.registers = saved;
        return;
    }

    const unsigned pad = *recomp_memory(PAD_FOR_SIDE + side, 1u);
    const uint32_t pad_struct = PAD_STATE_BASE + pad * 8u;
    unsigned rep = (((unsigned)*recomp_memory(FPS_LIMIT, 1u) + 2u) * 15u) / 60u;
    if (rep == 0u) rep = 1u;
    const uint32_t dir_args[3] = { pad_struct, rep, rep };
    const bool left = kernel_call_lifted(sub_0011B4B0, dir_args, 3u) != 0u;
    const bool right = kernel_call_lifted(sub_0011B510, dir_args, 3u) != 0u;
    if (left != right) {
        const unsigned cur = selected_var[side] < var_count ? selected_var[side] : 0u;
        const uint8_t next_var = (uint8_t)(right ? (cur + 1u) % var_count : (cur + var_count - 1u) % var_count);
        const uint8_t next_col = variant_base_col(c, group, next_var);
        selected_var[side] = next_var;

        const uint32_t pslot = kernel_call_lifted(sub_0011EFF0, &state, 1u) & 0xffu;
        *recomp_memory(PREVIEW_READY_BASE + (pslot << 5), 1u) = 0u;
        const uint32_t sfx = SFX_CURSOR;
        kernel_call_lifted(sub_000FED70, &sfx, 1u);
        const uint32_t resolve_args[2] = { state, next_col };
        kernel_call_lifted(sub_001214B0, resolve_args, 2u);
        const uint32_t costume = (uint32_t)(int32_t)(int8_t)*recomp_memory(state + 0x13u, 1u);
        const uint32_t set_args[3] = { pslot, c, costume };
        kernel_call_lifted(sub_0012E890, set_args, 3u);
        const uint32_t load_args[3] = { pslot, 0u, state };
        kernel_call_lifted(sub_0011F1C0, load_args, 3u);
        *recomp_memory_u32(state + 0x28u) = 0u;
    }
    recomp_runtime.registers = saved;
}

/* file_queue_start_read(file_id, destination, size_out), cdecl. Both the
   queue pump and the blocking reader poll the returned slot. A loose file
   is already complete: poll and cancel both ignore indices outside 0..2.
   Keep sector rounding and the game's own file cache bookkeeping. */
static void start_read(void)
{
    const uint16_t file_id = (uint16_t)kernel_arg(1u);
    const CostumeFile *file = NULL;
    if (file_id >= FIRST_FILE && file_id < FIRST_FILE + (unsigned)(sizeof files / sizeof files[0])) {
        file = &files[file_id - FIRST_FILE];
    } else if (file_id >= FIRST_STOCK_FILE && file_id < FIRST_STOCK_FILE + stock_file_count) {
        file = &stock_files[file_id - FIRST_STOCK_FILE];
    }
    if (file == NULL) {
        recomp_multi_cloth_note_cat(kernel_arg(2u), 0u, NULL);
        sub_000D6F60();
        return;
    }
    const uint32_t size = (file->size + 2047u) & ~2047u;
    uint8_t *out = recomp_memory(kernel_arg(2u), size);
    FILE *f = file->path != NULL ? fopen(file->path, "rb") : NULL;
    const bool ok = f != NULL && fread(out, 1u, file->size, f) == file->size;
    if (f != NULL) fclose(f);
    if (!ok) recomp_stop(2, "extra-costumes:read:%u", file_id);
    memset(out + file->size, 0, size - file->size);
    recomp_multi_cloth_note_cat(kernel_arg(2u), file->size, file->path);
    if (kernel_arg(3u) != 0u) *recomp_memory_u32(kernel_arg(3u)) = size;
    kernel_return_caller_cleanup(COMPLETE);
}

RecompFunction recomp_extra_costumes_lookup_manual(uint32_t address)
{
    if (!installed) return NULL;
    switch (address) {
    case UNLOCKED:
    case UNLOCKED_TAIL: return unlocked_groups;
    case FIND_POSITION: return find_position;
    case GROUP_WIDTH: return group_width;
    case RESOLVE_COSTUME: return resolve_costume;
    case SELECT_COLUMN: return select_column;
    case CHOOSE_COSTUME: return costume_menu_tick;
    case START_READ: return start_read;
    default: return NULL;
    }
}
