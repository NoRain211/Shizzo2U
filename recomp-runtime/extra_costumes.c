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
    CHARACTER_ORDER = 0x006959dcu, PLAYABLE = 15u, CHRISTIE = 20u, CHARACTERS = 25u,
    ID_COUNT = 0x006e0ee8u, GROUP_COUNT = 0x006e0f08u,
    IDS = 0x006e0f28u, WIDTHS = 0x006e0fa0u,
    FILE_PAIRS = 0x00693b54u, /* second pointer of each 8-byte fighter row */
    COSTUME_VALUES = 0x006b2870u, /* single, tag and team calculations at 0x116840..0x1169b0 */
    UNLOCKED = 0x0011e410u, UNLOCKED_TAIL = 0x0011ed40u,
    FIND_POSITION = 0x0011e490u, GROUP_WIDTH = 0x0011e540u, RESOLVE_COSTUME = 0x0011e570u,
    SELECT_COLUMN = 0x001235e0u, CHOOSE_COSTUME = 0x00123e90u, START_READ = 0x000d6f60u,
    PAD_FOR_SIDE = 0x008a56dcu, PAD_STATE_BASE = 0x006e2264u,
    FPS_LIMIT = 0x0087d48eu, PREVIEW_READY_BASE = 0x00df5a8du, SFX_CURSOR = 0x23u,
    ONLINE_PICK_CHAR0 = 0x006e2098u, ONLINE_PICK_CHAR1 = 0x006e2099u,
    ONLINE_PICK_COSTUME0 = 0x006e209au, ONLINE_PICK_COSTUME1 = 0x006e209bu,
    ONLINE_PICK_TIMER = 0x00df5cd4u,
    /* Stock IDs end at 79. Stay below the signed byte boundary. */
    FIRST_EXTRA = RECOMP_EXTRA_COSTUME_FIRST, SLOTS = RECOMP_EXTRA_COSTUME_SLOTS, FIRST_FILE = 0x4000u,
    FIRST_STOCK_FILE = FIRST_FILE + 2u * CHARACTERS * SLOTS, MAX_STOCK_REPLACEMENTS = 256u,
    MAX_STOCK_GROUPS = 24u, MAX_STOCK_EXTRAS = 8u,
    MAX_COLS = 8u, /* Left/Right color variants per standalone extra row */
    MAX_HAIRS = 4u, /* Held-button hairstyles per color variant (h0..h3) */
    MAX_VARIANTS = 56u, /* Max Left/Right color variants per visible Cos. row (<= 5 merged stock + 48 extra) */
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
extern void sub_00121540(void);
extern void sub_0012E890(void);
extern void sub_0011F1C0(void);
extern void sub_0011F200(void);
extern void sub_001333E0(void);
extern void sub_0011EB50(void);
extern void sub_00293E50(void);
extern void sub_00298F70(void);
extern void sub_00299FA0(void);
extern void sub_000D6F60(void);

typedef struct CostumeFile {
    const char *path;
    uint32_t size;
} CostumeFile;

typedef struct VariantSpan {
    uint8_t base;
    uint8_t hairs;
} VariantSpan;

typedef struct HairGroup {
    uint8_t ids[MAX_HAIRS];
    uint8_t count;
} HairGroup;

typedef struct ExtraGroup {
    uint8_t var_hairs[MAX_COLS];
    uint8_t var_count;
    uint8_t width;
} ExtraGroup;

typedef struct CostumeRow {
    uint32_t ids, widths, pairs, values;
    uint32_t stock_ids, stock_widths, stock_pairs, stock_values;
    uint8_t stock_count, stock_groups, visible, visible_stock_groups, total_groups;
    uint8_t added, added_groups, standalone_added, stock_replaced;
    uint8_t extra[SLOTS];
    char extra_stem[SLOTS][20];
    ExtraGroup extra_groups[SLOTS];
    HairGroup stock_extra[MAX_STOCK_GROUPS][MAX_STOCK_EXTRAS];
    uint8_t stock_extra_count[MAX_STOCK_GROUPS];
    uint8_t stock_merge_parent[MAX_STOCK_GROUPS];
    uint8_t vis_var_count[MAX_GROUPS];
    VariantSpan vis_vars[MAX_GROUPS][MAX_VARIANTS];
} CostumeRow;

static CostumeRow rows[CHARACTERS];
static CostumeFile files[2u * CHARACTERS * SLOTS];
static CostumeFile stock_files[2u * MAX_STOCK_REPLACEMENTS];
static unsigned stock_file_count;
static bool installed;
static RecompFunction unlocked_base_fn;

static uint8_t selected_var[2];
static uint8_t last_char[2] = { 0xffu, 0xffu };
static uint8_t last_group[2] = { 0xffu, 0xffu };
static uint8_t active_side = 0xffu;
static uint8_t confirm_preview_col;
static bool confirmed_this_tick;

static bool row_active(const CostumeRow *row)
{
    return row->added != 0u || row->stock_replaced != 0u;
}

static CostumeRow *active_row(unsigned c)
{
    if (c >= CHARACTERS) return NULL;
    return row_active(&rows[c]) ? &rows[c] : NULL;
}

static void reset_variant_state(void)
{
    selected_var[0] = selected_var[1] = 0u;
    last_char[0] = last_char[1] = 0xffu;
    last_group[0] = last_group[1] = 0xffu;
    active_side = 0xffu;
    confirm_preview_col = 0u;
    confirmed_this_tick = false;
}

static bool find_id_in_row(const CostumeRow *row, unsigned group_limit, uint8_t id,
    uint8_t *group_out, uint8_t *col_out)
{
    const uint8_t *widths = recomp_memory(row->widths, group_limit);
    const uint8_t *ids = recomp_memory(row->ids, row->stock_count + row->added);
    unsigned at = 0u;
    for (unsigned group = 0u; group < group_limit; ++group) {
        for (unsigned col = 0u; col < widths[group]; ++col) {
            if (ids[at++] != id) continue;
            if (group_out != NULL) *group_out = (uint8_t)group;
            if (col_out != NULL) *col_out = (uint8_t)col;
            return true;
        }
    }
    return false;
}

static uint8_t variant_of_id(const CostumeRow *row, unsigned group, uint8_t id)
{
    if (row == NULL || group >= row->total_groups || row->vis_var_count[group] <= 1u) return 0u;
    uint8_t found_group = 0u, found_col = 0u;
    if (!find_id_in_row(row, row->total_groups, id, &found_group, &found_col) || found_group != group) return 0u;
    const unsigned vc = row->vis_var_count[group];
    for (unsigned v = 0u; v < vc; ++v) {
        const VariantSpan span = row->vis_vars[group][v];
        if (found_col >= span.base && found_col < span.base + span.hairs) return (uint8_t)v;
    }
    return 0u;
}

/* Stock DOA2U same-outfit recolor pairs folded onto Left/Right columns of their
   primary Cos. row whenever a fighter has active costume mods. Guarded by exact
   stock_groups and stock_count so unmodded fighters and synthetic tests stay untouched. */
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
    for (unsigned i = 0u; i < sizeof stock_merges / sizeof stock_merges[0]; ++i) {
        const StockMergeRule *r = &stock_merges[i];
        if (r->character == c && r->expected_groups == row->stock_groups &&
            r->expected_count == row->stock_count &&
            r->child < row->stock_groups && r->parent < r->child) {
            row->stock_merge_parent[r->child] = r->parent;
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

static bool inspect_pair(unsigned c, const char *stem, const char *kind_label, CostumeFile pair[2])
{
    char key[48];
    snprintf(key, sizeof key, "costumes/%02u/%s.xpr", c, stem);
    pair[0].path = inspect_costume(key, true, &pair[0].size);
    snprintf(key, sizeof key, "costumes/%02u/%s.cat", c, stem);
    pair[1].path = inspect_costume(key, false, &pair[1].size);
    if (pair[0].path == NULL || pair[1].path == NULL) {
        if (pair[0].path != NULL || pair[1].path != NULL)
            fprintf(stderr, "recomp mods: incomplete %s %02u/%s skipped\n", kind_label, c, stem);
        pair[0].path = pair[1].path = NULL;
        return false;
    }
    return true;
}

static void append_variant(CostumeRow *row, unsigned out_g, unsigned *vc, unsigned *w,
    unsigned *out_id, uint8_t *ids, const uint8_t *src_ids, uint8_t hair_count)
{
    if (*vc < MAX_VARIANTS) {
        row->vis_vars[out_g][*vc] = (VariantSpan){ (uint8_t)*w, hair_count };
        ++(*vc);
    }
    memcpy(ids + *out_id, src_ids, hair_count);
    *out_id += hair_count;
    *w += hair_count;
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
        for (unsigned src = g; src < unlocked; ++src) {
            if (src != g && row->stock_merge_parent[src] != g) continue;
            append_variant(row, out_g, &vc, &w, &out_id, ids, stock_ids + orig_off[src], stock_widths[src]);
        }
        for (unsigned src = g; src < unlocked; ++src) {
            if (src != g && row->stock_merge_parent[src] != g) continue;
            for (unsigned k = 0u; k < row->stock_extra_count[src]; ++k) {
                const HairGroup *hg = &row->stock_extra[src][k];
                append_variant(row, out_g, &vc, &w, &out_id, ids, hg->ids, hg->count);
            }
        }
        row->vis_var_count[out_g] = (uint8_t)vc;
        widths[out_g++] = (uint8_t)w;
    }
    row->visible_stock_groups = (uint8_t)out_g;

    for (unsigned eg = 0u; eg < row->added_groups; ++eg) {
        const ExtraGroup *grp = &row->extra_groups[eg];
        unsigned w = 0u, vc = 0u;
        for (unsigned v = 0u; v < grp->var_count; ++v) {
            if (vc < MAX_VARIANTS) row->vis_vars[out_g][vc++] = (VariantSpan){ (uint8_t)w, grp->var_hairs[v] };
            w += grp->var_hairs[v];
        }
        row->vis_var_count[out_g] = (uint8_t)vc;
        widths[out_g++] = grp->width;
    }
    memcpy(ids + out_id, row->extra, row->standalone_added);
    out_id += row->standalone_added;

    /* Battle records validate against the full list, including locked IDs. */
    for (unsigned g = unlocked; g < row->stock_groups; ++g) {
        row->vis_var_count[out_g] = 1u;
        row->vis_vars[out_g][0] = (VariantSpan){ 0u, stock_widths[g] };
        widths[out_g++] = stock_widths[g];
        memcpy(ids + out_id, stock_ids + orig_off[g], stock_widths[g]);
        out_id += stock_widths[g];
    }
    row->total_groups = (uint8_t)out_g;
    *recomp_memory(ID_COUNT + character, 1u) = (uint8_t)out_id;
    row->visible = (uint8_t)unlocked;
}

void recomp_extra_costumes_set_online(bool online)
{
    (void)online;
    reset_variant_state();
}

static CostumeRow *sync_row_for_side(unsigned c, unsigned side)
{
    CostumeRow *row = active_row(c);
    if (row == NULL) return NULL;
    const RecompRegisters saved = recomp_runtime.registers;
    const uint32_t args[2] = { c, side };
    const unsigned unlocked = kernel_call_lifted(
        unlocked_base_fn != NULL ? unlocked_base_fn : sub_0011E410, args, 2u) & 0xffu;
    recomp_runtime.registers = saved;
    show_groups(c, unlocked);
    return row;
}

static bool load_costume_pair(unsigned c, CostumeRow *row, const char *stem, uint8_t *id_out)
{
    const unsigned raw_idx = row->added;
    CostumeFile *pair = &files[(c * SLOTS + raw_idx) * 2u];
    if (!inspect_pair(c, stem, "costume", pair)) return false;
    snprintf(row->extra_stem[raw_idx], sizeof row->extra_stem[raw_idx], "%s", stem);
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

    /* Mod variants attached to stock rows: costumes/<cc>/s<stock_group>_<col>[h<h>]. */
    const unsigned sg_limit = row->stock_groups < MAX_STOCK_GROUPS ? row->stock_groups : MAX_STOCK_GROUPS;
    for (unsigned g = 0u; g < sg_limit && row->added < SLOTS; ++g) {
        for (unsigned col = 0u; col < MAX_STOCK_EXTRAS && row->added < SLOTS; ++col) {
            char stem[20];
            snprintf(stem, sizeof stem, "s%02u_%u", g, col);
            uint8_t id = 0u;
            if (!load_costume_pair(c, row, stem, &id)) continue;
            HairGroup *hg = &row->stock_extra[g][row->stock_extra_count[g]++];
            hg->ids[0] = id;
            hg->count = 1u;
            for (unsigned h = 1u; h < MAX_HAIRS && row->added < SLOTS; ++h) {
                snprintf(stem, sizeof stem, "s%02u_%uh%u", g, col, h);
                if (!load_costume_pair(c, row, stem, &id)) break;
                hg->ids[hg->count++] = id;
            }
        }
    }

    /* Standalone extra rows: costumes/<cc>/<slot>[_<col>][h<h>]. */
    for (unsigned slot = 0u; slot < SLOTS && row->added < SLOTS; ++slot) {
        ExtraGroup grp = {0};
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
            grp.var_hairs[grp.var_count++] = hairs;
            grp.width = (uint8_t)(grp.width + hairs);
        }
        if (grp.width > 0u) row->extra_groups[row->added_groups++] = grp;
    }

    /* Stock costume replacements: costumes/<cc>/r<raw_id>.{xpr,cat}.
       Overwrites row->pairs[raw_id] (offline and online, matched via mod digest). */
    const uint8_t *ids = recomp_memory(row->stock_ids, row->stock_count);
    unsigned span = 0u;
    for (unsigned i = 0u; i < row->stock_count; ++i)
        if (span <= ids[i]) span = ids[i] + 1u;
    uint16_t stock_rep_file[FIRST_EXTRA] = {0};
    const unsigned rep_limit = span < FIRST_EXTRA ? span : FIRST_EXTRA;
    for (unsigned raw_id = 0u; raw_id < rep_limit && stock_file_count + 2u <= 2u * MAX_STOCK_REPLACEMENTS; ++raw_id) {
        char stem[20];
        snprintf(stem, sizeof stem, "r%02u", raw_id);
        CostumeFile pair[2];
        if (!inspect_pair(c, stem, "stock replacement", pair)) continue;
        const unsigned file = FIRST_STOCK_FILE + stock_file_count;
        stock_files[stock_file_count++] = pair[0];
        stock_files[stock_file_count++] = pair[1];
        stock_rep_file[raw_id] = (uint16_t)file;
        ++row->stock_replaced;
    }
    if (!row_active(row)) return;
    init_stock_merges(c, row);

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
    if (row->stock_values != 0u)
        memcpy(recomp_memory(row->values, span), recomp_memory(row->stock_values, span), span);
    else
        memset(recomp_memory(row->values, span), 0, span);
    for (unsigned raw_id = 0u; raw_id < rep_limit; ++raw_id) {
        if (stock_rep_file[raw_id] == 0u) continue;
        const unsigned file = stock_rep_file[raw_id];
        *recomp_memory_u32(row->pairs + raw_id * 4u) = file | ((file + 1u) << 16);
    }
    for (unsigned i = 0u; i < row->added; ++i) {
        const unsigned id = FIRST_EXTRA + i;
        const unsigned file = FIRST_FILE + (c * SLOTS + i) * 2u;
        *recomp_memory_u32(row->pairs + id * 4u) = file | ((file + 1u) << 16);
        *recomp_memory(row->values + id, 1u) = row->stock_values != 0u
            ? *recomp_memory(row->stock_values + ids[0], 1u) : 0u;
    }
    *recomp_memory_u32(IDS + c * 4u) = row->ids;
    *recomp_memory_u32(WIDTHS + c * 4u) = row->widths;
    *recomp_memory_u32(FILE_PAIRS + c * 8u) = row->pairs;
    *recomp_memory_u32(COSTUME_VALUES + c * 4u) = row->values;
    show_groups(c, row->stock_groups);
    installed = true;
    fprintf(stderr, "recomp mods: fighter %02u: %u stock groups (%u replaced) + %u extra groups (%u extra costumes)\n",
        c, row->stock_groups, row->stock_replaced, row->added_groups, row->added);
}

const char *recomp_extra_costume_stem(unsigned character, unsigned id)
{
    const CostumeRow *row = active_row(character);
    if (row == NULL || id < FIRST_EXTRA) return NULL;
    const unsigned idx = id - FIRST_EXTRA;
    return idx < row->added && row->extra_stem[idx][0] != '\0' ? row->extra_stem[idx] : NULL;
}

bool recomp_extra_costume_position(unsigned character, unsigned id, unsigned unlocked,
    uint8_t *group_out, uint8_t *col_out)
{
    CostumeRow *row = active_row(character);
    if (row == NULL) return false;
    show_groups(character, unlocked);
    const unsigned active_groups = (unsigned)row->visible_stock_groups + row->added_groups;
    return find_id_in_row(row, active_groups, (uint8_t)id, group_out, col_out);
}

bool recomp_extra_costume_resolve_stem(unsigned character, const char *stem, unsigned unlocked,
    uint8_t *group_out, uint8_t *col_out)
{
    CostumeRow *row = active_row(character);
    if (row == NULL || stem == NULL || stem[0] == '\0') return false;
    for (unsigned i = 0u; i < row->added; ++i) {
        if (strcmp(row->extra_stem[i], stem) == 0) {
            return recomp_extra_costume_position(character, FIRST_EXTRA + i, unlocked, group_out, col_out);
        }
    }
    return false;
}

int recomp_extra_costume_resolve_stock(unsigned character, unsigned stock_id, unsigned unlocked,
    uint8_t *group_out, uint8_t *col_out)
{
    if (character >= CHARACTERS) return -1;
    CostumeRow *row = active_row(character);
    if (row != NULL) {
        show_groups(character, unlocked);
        return find_id_in_row(row, row->visible_stock_groups, (uint8_t)stock_id, group_out, col_out) ? 1 : 0;
    }
    const unsigned stock_groups = *recomp_memory(GROUP_COUNT + character, 1u);
    const unsigned stock_count = *recomp_memory(ID_COUNT + character, 1u);
    const uint32_t widths_addr = *recomp_memory_u32(WIDTHS + character * 4u);
    const uint32_t ids_addr = *recomp_memory_u32(IDS + character * 4u);
    if (stock_groups == 0u || stock_count == 0u || widths_addr == 0u || ids_addr == 0u) return -1;
    const unsigned group_limit = unlocked < stock_groups ? unlocked : stock_groups;
    const uint8_t *widths = recomp_memory(widths_addr, stock_groups);
    const uint8_t *ids = recomp_memory(ids_addr, stock_count);
    unsigned at = 0u;
    for (unsigned g = 0u; g < group_limit && at < stock_count; ++g) {
        for (unsigned col = 0u; col < widths[g] && at < stock_count; ++col) {
            if (ids[at++] != (uint8_t)stock_id) continue;
            if (group_out != NULL) *group_out = (uint8_t)g;
            if (col_out != NULL) *col_out = (uint8_t)col;
            return 1;
        }
    }
    return 0;
}

bool recomp_extra_costume_resolve_legacy_stock(unsigned character, unsigned orig_stock_group,
    unsigned unlocked, uint8_t *group_out, uint8_t *col_out)
{
    CostumeRow *row = active_row(character);
    if (row == NULL || orig_stock_group >= unlocked || orig_stock_group >= row->stock_groups) return false;
    const uint8_t *stock_widths = recomp_memory(row->stock_widths, row->stock_groups);
    const uint8_t *stock_ids = recomp_memory(row->stock_ids, row->stock_count);
    unsigned off = 0u;
    for (unsigned g = 0u; g < orig_stock_group; ++g) off += stock_widths[g];
    if (off >= row->stock_count) return false;
    show_groups(character, unlocked);
    return find_id_in_row(row, row->visible_stock_groups, stock_ids[off], group_out, col_out);
}

void recomp_extra_costumes_refresh_character(unsigned character)
{
    CostumeRow *row = active_row(character);
    if (row == NULL) return;
    *recomp_memory_u32(IDS + character * 4u) = row->ids;
    *recomp_memory_u32(WIDTHS + character * 4u) = row->widths;
    *recomp_memory_u32(FILE_PAIRS + character * 8u) = row->pairs;
    *recomp_memory_u32(COSTUME_VALUES + character * 4u) = row->values;
    row->visible = 0xffu;
    show_groups(character, row->stock_groups);
}

void recomp_extra_costumes_install(void)
{
    memset(rows, 0, sizeof rows);
    memset(files, 0, sizeof files);
    memset(stock_files, 0, sizeof stock_files);
    stock_file_count = 0u;
    installed = false;
    unlocked_base_fn = NULL;
    reset_variant_state();
    for (unsigned i = 0u; i < PLAYABLE; ++i) {
        const unsigned character = *recomp_memory(CHARACTER_ORDER + i, 1u);
        if (character < CHARACTERS) install_row(character);
    }
    /* Optional playable Christie (character 20, outside CHARACTER_ORDER): extend
       her installed costume tables with mods/costumes/20/ additions. */
    if (*recomp_memory(ID_COUNT + CHRISTIE, 1u) != 0u &&
        *recomp_memory(GROUP_COUNT + CHRISTIE, 1u) != 0u &&
        *recomp_memory_u32(IDS + CHRISTIE * 4u) != 0u &&
        *recomp_memory_u32(WIDTHS + CHRISTIE * 4u) != 0u &&
        *recomp_memory_u32(FILE_PAIRS + CHRISTIE * 8u) != 0u) {
        install_row(CHRISTIE);
    }
}

/* Both cdecl (character, side) entries reach the same body. The draw path
   calls a tail jump that bypasses the first entry's manual binding. */
void recomp_extra_costumes_unlocked_groups_with_base(RecompFunction base)
{
    const unsigned c = (uint8_t)kernel_arg(1u);
    if (base != NULL) unlocked_base_fn = base;
    (base != NULL ? base : sub_0011E410)();
    CostumeRow *row = active_row(c);
    if (row == NULL) return;
    const unsigned unlocked = (uint8_t)recomp_runtime.registers.eax;
    show_groups(c, unlocked);
    recomp_runtime.registers.eax = (recomp_runtime.registers.eax & ~0xffu)
        | (uint32_t)(row->visible_stock_groups + row->added_groups);
}

static void unlocked_groups(void)
{
    recomp_extra_costumes_unlocked_groups_with_base(sub_0011E410);
}

/* select_find_costume_position(character, id, column_out) stops at the
   original group count. Give each addition its own identity in mirrors. */
static void find_position(void)
{
    const unsigned c = (uint8_t)kernel_arg(1u);
    const CostumeRow *row = active_row(c);
    if (row != NULL) {
        uint8_t group = 0u, col = 0u;
        find_id_in_row(row, row->total_groups, (uint8_t)kernel_arg(2u), &group, &col);
        *recomp_memory(kernel_arg(3u), 1u) = col;
        kernel_return_caller_cleanup(group);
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
    const CostumeRow *row = active_row(c);
    if (row != NULL && row->total_groups > 0u) {
        const unsigned clamped = group < row->total_groups ? group : row->total_groups - 1u;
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
    const CostumeRow *row = side < 2u ? sync_row_for_side(c, side) : active_row(c);
    if (row != NULL && row->total_groups > 0u) {
        const unsigned clamped = group < row->total_groups ? group : row->total_groups - 1u;
        const unsigned vc = row->vis_var_count[clamped];
        const unsigned v = (side < 2u && selected_var[side] < vc) ? selected_var[side] : 0u;
        const VariantSpan span = vc > 0u ? row->vis_vars[clamped][v] : (VariantSpan){ 0u, 1u };
        const unsigned slot = clamped < 0x14u ? clamped : 0x14u;
        uint8_t *wslot = recomp_memory(row->widths + slot, 1u);
        const uint8_t saved = *wslot;
        *wslot = span.hairs;
        sub_001235E0();
        *wslot = saved;
        const uint8_t hair_off = (uint8_t)(recomp_runtime.registers.eax & 0xffu);
        const uint8_t final_col = (uint8_t)(span.base + (hair_off < span.hairs ? hair_off : 0u));
        recomp_runtime.registers.eax = (recomp_runtime.registers.eax & ~0xffu) | final_col;
        confirm_preview_col = span.base;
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
    if (confirm_preview_col != 0u && (uint8_t)kernel_arg(3u) == 0u) {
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
   cursor; hairstyles stay on held modifier buttons per color variant.
   Works both offline and in lockstep online Character Select (0x134550). */
static void costume_menu_tick(void)
{
    const uint32_t menu = kernel_arg(1u);
    const uint32_t state = kernel_arg(2u);
    const unsigned side = *recomp_memory(state + 0x18u, 1u);
    const uint8_t char_before = *recomp_memory(state + 0x12u, 1u);
    const uint8_t group_before = read_group(state);
    const uint32_t open_before = *recomp_memory_u32(state + 0x38u);
    if (side < 2u && (char_before != last_char[side] || group_before != last_group[side])) {
        last_char[side] = char_before;
        last_group[side] = group_before;
        selected_var[side] = variant_of_id(sync_row_for_side(char_before, side),
            group_before, *recomp_memory(state + 0x13u, 1u));
    }
    active_side = side < 2u ? (uint8_t)side : 0xffu;
    confirm_preview_col = 0u;
    confirmed_this_tick = false;
    sub_00123E90();
    active_side = 0xffu;
    confirm_preview_col = 0u;

    if (side >= 2u) return;
    const uint32_t open_after = *recomp_memory_u32(state + 0x38u);
    if (confirmed_this_tick || open_after == 0u || open_after != open_before) {
        selected_var[side] = 0u;
        last_char[side] = 0xffu;
        last_group[side] = 0xffu;
        return;
    }

    const RecompRegisters saved = recomp_runtime.registers;
    const uint8_t c = *recomp_memory(state + 0x12u, 1u);
    const uint8_t group = read_group(state);
    const CostumeRow *row = sync_row_for_side(c, side);
    if (c != last_char[side] || group != last_group[side] || c != char_before || group != group_before) {
        last_char[side] = c;
        last_group[side] = group;
        selected_var[side] = variant_of_id(row, group, *recomp_memory(state + 0x13u, 1u));
        recomp_runtime.registers = saved;
        return;
    }
    const unsigned var_count = (row != NULL && group < row->total_groups && row->vis_var_count[group] > 0u)
        ? row->vis_var_count[group] : 1u;
    if (var_count <= 1u) {
        selected_var[side] = 0u;
        recomp_runtime.registers = saved;
        return;
    }

    const bool online_select = kernel_call_lifted(sub_00134550, NULL, 0u) != 0u;
    const unsigned pad = online_select ? side : *recomp_memory(PAD_FOR_SIDE + side, 1u);
    const uint32_t pad_struct = PAD_STATE_BASE + pad * 8u;
    unsigned rep = (((unsigned)*recomp_memory(FPS_LIMIT, 1u) + 2u) * 15u) / 60u;
    if (rep == 0u) rep = 1u;
    const uint32_t dir_args[3] = { pad_struct, rep, rep };
    const bool left = kernel_call_lifted(sub_0011B4B0, dir_args, 3u) != 0u;
    const bool right = kernel_call_lifted(sub_0011B510, dir_args, 3u) != 0u;
    if (left != right) {
        const unsigned cur = selected_var[side] < var_count ? selected_var[side] : 0u;
        const uint8_t next_var = (uint8_t)(right ? (cur + 1u) % var_count : (cur + var_count - 1u) % var_count);
        const uint8_t next_col = row->vis_vars[group][next_var].base;
        selected_var[side] = next_var;

        const uint32_t pslot = kernel_call_lifted(sub_0011EFF0, &state, 1u) & 0xffu;
        *recomp_memory(PREVIEW_READY_BASE + (pslot << 5), 1u) = 0u;
        const uint32_t sfx = SFX_CURSOR;
        kernel_call_lifted(sub_000FED70, &sfx, 1u);
        const uint32_t menu_state_args[2] = { menu, state };
        const bool use_online_apply = online_select &&
            kernel_call_lifted(sub_001333E0, menu_state_args, 2u) != 0u;
        const uint32_t resolve_args[2] = { state, next_col };
        kernel_call_lifted(use_online_apply ? sub_00121540 : sub_001214B0, resolve_args, 2u);
        const uint32_t costume = (uint32_t)(int32_t)(int8_t)*recomp_memory(state + 0x13u, 1u);
        const uint32_t set_args[3] = { pslot, c, costume };
        kernel_call_lifted(sub_0012E890, set_args, 3u);
        const uint32_t load_args[3] = { pslot, 0u, state };
        kernel_call_lifted(use_online_apply ? sub_0011F200 : sub_0011F1C0, load_args, 3u);
        if (online_select) {
            const uint32_t p0_side = kernel_call_lifted(sub_00299FA0, NULL, 0u);
            const uint32_t local_slot = kernel_call_lifted(sub_00298F70, NULL, 0u);
            if ((p0_side ^ local_slot ^ 1u) == side) {
                kernel_call_lifted(sub_0011EB50, &state, 1u);
                if (*recomp_memory(state + 0x17u, 1u) == 0u) {
                    *recomp_memory(ONLINE_PICK_CHAR0, 1u) = c;
                    *recomp_memory(ONLINE_PICK_COSTUME0, 1u) = *recomp_memory(state + 0x13u, 1u);
                } else {
                    *recomp_memory(ONLINE_PICK_CHAR1, 1u) = c;
                    *recomp_memory(ONLINE_PICK_COSTUME1, 1u) = *recomp_memory(state + 0x13u, 1u);
                }
                const uint32_t bcast_args[4] = {
                    *recomp_memory(ONLINE_PICK_CHAR0, 1u), *recomp_memory(ONLINE_PICK_COSTUME0, 1u),
                    *recomp_memory(ONLINE_PICK_CHAR1, 1u), *recomp_memory(ONLINE_PICK_COSTUME1, 1u),
                };
                kernel_call_lifted(sub_00293E50, bcast_args, 4u);
                *recomp_memory_u32(ONLINE_PICK_TIMER) = 0u;
            }
        }
        *recomp_memory_u32(state + 0x28u) = 0u;
    }
    recomp_runtime.registers = saved;
}

/* file_queue_start_read(file_id, destination, size_out), cdecl. Both the
   queue pump and the blocking reader poll the returned slot. A loose file
   is already complete: poll and cancel both ignore indices outside 0..2.
   Keep sector rounding and the game's own file cache bookkeeping. */
void recomp_extra_costumes_start_read_with_fallback(RecompFunction fallback)
{
    RecompFunction next = fallback != NULL ? fallback : sub_000D6F60;
    if (!installed) {
        next();
        return;
    }
    const uint16_t file_id = (uint16_t)kernel_arg(1u);
    const CostumeFile *file = NULL;
    if (file_id >= FIRST_FILE && file_id < FIRST_FILE + (unsigned)(sizeof files / sizeof files[0])) {
        file = &files[file_id - FIRST_FILE];
    } else if (file_id >= FIRST_STOCK_FILE && file_id < FIRST_STOCK_FILE + stock_file_count) {
        file = &stock_files[file_id - FIRST_STOCK_FILE];
    }
    if (file == NULL) {
        const uint32_t fallback_dest = kernel_arg(2u);
        const uint32_t size_out_ptr = kernel_arg(3u);
        recomp_multi_cloth_note_cat(fallback_dest, 0u, NULL);
        if (size_out_ptr != 0u) *recomp_memory_u32(size_out_ptr) = 0u;
        next();
        if (size_out_ptr != 0u) {
            const uint32_t stock_size = *recomp_memory_u32(size_out_ptr);
            if (stock_size > 0u) recomp_multi_cloth_note_cat(fallback_dest, stock_size, NULL);
        }
        return;
    }
    const uint32_t dest = kernel_arg(2u);
    const uint32_t size = (file->size + 2047u) & ~2047u;
    uint8_t *out = recomp_memory(dest, size);
    FILE *f = file->path != NULL ? fopen(file->path, "rb") : NULL;
    const bool ok = f != NULL && fread(out, 1u, file->size, f) == file->size;
    if (f != NULL) fclose(f);
    if (!ok) recomp_stop(2, "extra-costumes:read:%u", file_id);
    memset(out + file->size, 0, size - file->size);
    recomp_multi_cloth_note_cat(dest, file->size, file->path);
    recomp_mod_note_xpr_read(dest, file->path);
    if (kernel_arg(3u) != 0u) *recomp_memory_u32(kernel_arg(3u)) = size;
    kernel_return_caller_cleanup(COMPLETE);
}

static void start_read(void)
{
    recomp_extra_costumes_start_read_with_fallback(sub_000D6F60);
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
