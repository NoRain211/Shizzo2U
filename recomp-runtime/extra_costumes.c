/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "extra_costumes.h"
#include "big_xpr.h"
#include "christie.h"
#include "costume_manifest.h"
#include "costume_pair.h"
#include "costume_unlocks.h"
#include "multi_cloth.h"
#include "kernel_abi.h"
#include "mod_loader.h"
#include "runner_assets.h"
#include "stop_report.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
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
    COSTUMES_MATCH = 0x000c5490u, COSTUME_TAKEN = 0x00121300u,
    APPLY_CURSOR = 0x001214b0u, APPLY_COSTUME = 0x00121540u, SET_SLOT_PICK = 0x0012e890u,
    SELECT_COLUMN = 0x001235e0u, CHOOSE_COSTUME = 0x00123e90u, START_READ = 0x000d6f60u,
    MODEL_SETUP = 0x0005c240u, JOINT_BLENDS = 0x00850710u,
    STORY_KASUMI = 5u,
    RET_SURVIVAL_FALLBACK = 0x000c6c17u,
    RET_KASUMI_CLONE = 0x000c6f28u, RET_KASUMI_CLONE_GROUP = 0x000c6f3fu,
    RET_KASUMI_PLAYER_GROUP = 0x000c6f50u, RET_STORY_UNLOCK_COSTUME = 0x000c6fa5u,
    RET_STORY_FALLBACK_COSTUME = 0x000c7010u,
    RET_TA_MIRROR_CPU = 0x000ca0fcu, RET_TA_MIRROR_PLAYER = 0x000ca10eu,
    RET_TA_FALLBACK = 0x000ca129u, RET_TA_UNLOCK_1 = 0x000ca1b9u, RET_TA_UNLOCK_2 = 0x000ca217u,
    RET_TA_TAG_MIRROR_P0 = 0x000c7864u, RET_TA_TAG_MIRROR_CPU0 = 0x000c7876u,
    RET_TA_TAG_MIRROR_CPU1 = 0x000c78afu, RET_TA_TAG_MIRROR_P1 = 0x000c78c5u,
    RET_TA_TAG_FALLBACK = 0x000c78d8u, RET_TA_TAG_UNLOCK_1 = 0x000c7992u,
    RET_TA_TAG_UNLOCK_2 = 0x000c79fau,
    RET_STORY_THEME_1 = 0x000c40dbu, RET_STORY_THEME_2 = 0x000c4119u, RET_STORY_THEME_3 = 0x000c4159u,
    RET_TAG_RANDOM_PICK = 0x000c434au, RET_TAG_RANDOM_MIRROR_1 = 0x000c43a1u,
    RET_TAG_RANDOM_MIRROR_2 = 0x000c43beu, RET_TAG_RANDOM_FALLBACK = 0x000c43ebu,
    SELECT_STATE_BASE = 0x00df56b0u, SELECT_STATE_STRIDE = 0x40u,
    SIDE_IN_USE = 0x008a56d4u, PAD_FOR_SIDE = 0x008a56dcu, PAD_TO_SIDE = 0x008a56f4u,
    PLAYER_PICKS = 0x00855bf4u, CONFIRMED_GROUPS = 0x00df5898u, CONFIRMED_COSTUMES = 0x0087d3b8u,
    PAD_STATE_BASE = 0x006e2264u,
    FPS_LIMIT = 0x0087d48eu, PREVIEW_READY_BASE = 0x00df5a8du, SFX_CURSOR = 0x23u,
    ONLINE_PICK_CHAR0 = 0x006e2098u, ONLINE_PICK_CHAR1 = 0x006e2099u,
    ONLINE_PICK_COSTUME0 = 0x006e209au, ONLINE_PICK_COSTUME1 = 0x006e209bu,
    ONLINE_PICK_TIMER = 0x00df5cd4u,
    SELECTED_CHARACTERS = 0x00df5d00u, SELECTED_COSTUMES = 0x00df5d04u, /* g_frontend_selected_*: one a side */
    /* What each fighter slot holds, by character and costume ID (fighter_bank_load_step
       0xd36f0, fighter_model_slot_select 0xd54d0): state 0xff is idle. */
    BANK_SLOTS = 0x008a3f92u, BANK_SLOT_BYTES = 6u, MODEL_SLOTS = 0x008a3facu, MODEL_SLOT_BYTES = 0x10u,
    FIGHTER_SLOTS = 4u, SLOT_IDLE = 0xffu, NO_COSTUME = 0xfeu, /* 0xff matches any costume */
    MAX_SIDES = 4u,
    /* Stock IDs end at 79; extras use 80..239. Guest reads that sign-extend
       an ID only store it or compare it with stock IDs, so IDs past 127 are
       safe. Stay below the scene costume codes 0xfb..0xff (0x66ac0) and keep
       stock + extra IDs within the byte count at 0x6e0ee8. */
    FIRST_EXTRA = RECOMP_EXTRA_COSTUME_FIRST, SLOTS = RECOMP_EXTRA_COSTUME_SLOTS, FIRST_FILE = 0x4000u,
    FIRST_STOCK_FILE = FIRST_FILE + 2u * CHARACTERS * SLOTS, MAX_STOCK_REPLACEMENTS = 256u,
    MAX_STOCK_GROUPS = 24u, MAX_STOCK_EXTRAS = 8u,
    MAX_COLS = 8u, /* Left/Right color variants per standalone extra row */
    MAX_HAIRS = 4u, /* Held-button hairstyles per color variant (h0..h3) */
    MAX_VARIANTS = 56u, /* Max Left/Right color variants per visible Cos. row (<= 5 merged stock + 5 x 8 attached) */
    /* Cos. rows, stock included: select_cycle_costume (0x122b20) and
       select_draw_costume_list (0x128a60) treat the row index and count as signed bytes. */
    MAX_GROUPS = 127u,
    COMPLETE = 3u, /* outside the three async slots */
};

extern void sub_0005C240(void);
extern void sub_000C5490(void);
extern void sub_000D8F00(void);
extern void sub_0011E410(void);
extern void sub_0011E490(void);
extern void sub_0011E540(void);
extern void sub_0011E570(void);
extern void sub_00121300(void);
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
    uint8_t stock_count, stock_groups, visible, visible_stock_groups, visible_active_groups, total_groups;
    uint8_t open_added; /* the added lines open when shown, and whether they are earned */
    bool earned;
    uint8_t added, added_groups, standalone_added, stock_replaced;
    uint8_t extra[SLOTS];
    char extra_stem[SLOTS][20];
    /* Duplicate outfits left out, by the name of their first file, and the one listed instead.
       colors holds the listed outfit's number for each color, 0 for one it lacks. */
    struct { char stem[8], kept[8]; uint8_t colors[MAX_COLS]; } aliases[SLOTS + MAX_STOCK_GROUPS * MAX_STOCK_EXTRAS];
    uint8_t alias_count;
    uint8_t extra_source[SLOTS];
    char extra_orig_stem[SLOTS][20];
    bool stock_rep_replaced[FIRST_EXTRA];
    uint8_t stock_rep_source[FIRST_EXTRA];
    char stock_rep_orig_stem[FIRST_EXTRA][20];
    uint32_t stock_bones[FIRST_EXTRA]; /* recomp_mod_cat_bones of each outfit as installed; the disc's have none */
    ExtraGroup extra_groups[SLOTS];
    HairGroup stock_extra[MAX_STOCK_GROUPS][SLOTS];
    uint8_t stock_extra_count[MAX_STOCK_GROUPS];
    uint8_t stock_merge_parent[MAX_STOCK_GROUPS];
    /* The outfits above as the units players compare (RecompCostumeUnit), and
       for each extra ID: its content, who has it (bit 0 and 1, the shared
       list's players), the file here and the stock outfit shown without it. */
    RecompCostumeUnit units[SLOTS];
    uint8_t unit_first[SLOTS], unit_count;
    uint64_t id_hash[SLOTS];
    uint8_t owners[SLOTS], file[SLOTS], fallback[SLOTS];
    uint32_t blends[SLOTS]; /* the fight's joint blending of one that this player or a fighter lacks */
    uint8_t vis_var_count[MAX_GROUPS];
    VariantSpan vis_vars[MAX_GROUPS][MAX_VARIANTS];
} CostumeRow;

enum { NO_FILE = 0xffu, BOTH_OWN = 3u };

static CostumeRow rows[CHARACTERS];
static CostumeRow local_rows[CHARACTERS]; /* as installed, for when no list is shared */
static CostumeRow next_rows[CHARACTERS];  /* a list being built */
static RecompCostumeUnit local_units[CHARACTERS * SLOTS];
static uint8_t local_unit_files[CHARACTERS * SLOTS]; /* each one's first file, of its fighter's SLOTS */
static unsigned local_unit_count;
static uint32_t local_blends[RECOMP_COSTUME_IDS]; /* of each costume in local_units, in order */
static unsigned local_blend_count;
static int shared_local = -1; /* which of a shared list's players this is; -1 for neither */
static CostumeFile files[2u * CHARACTERS * SLOTS];
static CostumeFile stock_files[2u * MAX_STOCK_REPLACEMENTS];
static unsigned stock_file_count;
static bool installed;
static bool session_online;
static RecompFunction unlocked_base_fn;

static uint8_t selected_var[MAX_SIDES];
static uint8_t preview_hair[MAX_SIDES];
static bool preview_hair_override[MAX_SIDES]; /* true locks confirm to preview_hair (including 0) */
static uint8_t last_char[MAX_SIDES];
static uint8_t last_group[MAX_SIDES];
static uint8_t active_side = 0xffu;
static uint32_t active_state;
static uint8_t confirm_preview_col;
static uint8_t confirm_preview_char = 0xffu;
static uint8_t confirm_preview_group = 0xffu;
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
    memset(selected_var, 0, sizeof selected_var);
    memset(preview_hair, 0, sizeof preview_hair);
    memset(preview_hair_override, 0, sizeof preview_hair_override);
    memset(last_char, 0xff, sizeof last_char);
    memset(last_group, 0xff, sizeof last_group);
    active_side = 0xffu;
    active_state = 0u;
    confirm_preview_col = 0u;
    confirm_preview_char = 0xffu;
    confirm_preview_group = 0xffu;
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

static bool find_variant_of_id(const CostumeRow *row, unsigned group, uint8_t id, uint8_t *var_out)
{
    if (row == NULL || group >= row->total_groups || row->vis_var_count[group] == 0u) return false;
    uint8_t found_group = 0u, found_col = 0u;
    if (!find_id_in_row(row, row->total_groups, id, &found_group, &found_col) || found_group != group) return false;
    const unsigned vc = row->vis_var_count[group];
    for (unsigned v = 0u; v < vc; ++v) {
        const VariantSpan span = row->vis_vars[group][v];
        if (found_col >= span.base && found_col < span.base + span.hairs) {
            if (var_out != NULL) *var_out = (uint8_t)v;
            return true;
        }
    }
    return false;
}

static uint8_t variant_of_id(const CostumeRow *row, unsigned group, uint8_t id)
{
    uint8_t v = 0u;
    return find_variant_of_id(row, group, id, &v) ? v : 0u;
}

static bool id_at_group_col(const CostumeRow *row, unsigned group, unsigned col, uint8_t *id_out)
{
    if (row == NULL || group >= row->total_groups) return false;
    const uint8_t *widths = recomp_memory(row->widths, row->total_groups);
    const unsigned total_ids = (unsigned)row->stock_count + row->added;
    const uint8_t *ids = recomp_memory(row->ids, total_ids);
    unsigned at = 0u;
    for (unsigned g = 0u; g < group; ++g) at += widths[g];
    at += col;
    if (at >= total_ids) return false;
    *id_out = ids[at];
    return true;
}

/* Whether the player on this side has the costume. The Live menus run both
   sides from the same pads on both machines, so each skips what its own player
   lacks, wherever that player sits. */
static bool side_owns(const CostumeRow *row, unsigned side, uint8_t id)
{
    if (shared_local < 0 || id < FIRST_EXTRA || row->owners[id - FIRST_EXTRA] == BOTH_OWN) return true;
    const uint32_t slot = kernel_call_lifted(sub_00298F70, NULL, 0u);
    if (slot > 1u) return true;
    const unsigned local_side = (kernel_call_lifted(sub_00299FA0, NULL, 0u) ^ slot ^ 1u) & 1u;
    const unsigned player = (side & 1u) == local_side ? (unsigned)shared_local : 1u - (unsigned)shared_local;
    return (row->owners[id - FIRST_EXTRA] >> player & 1u) != 0u;
}

static uint64_t taken_variant_bit(const CostumeRow *row, unsigned group, uint8_t other_group, uint8_t other_id)
{
    uint8_t v = 0u;
    if (find_variant_of_id(row, group, other_id, &v))
        return v < 64u ? (1ULL << v) : 0u;
    /* Only fall back to the group number when the opponent's ID is absent from
       this row's full ID table; an ID found in another group (e.g. across
       differing Earn-mode unlock counts) is a different outfit. */
    if (other_group == (uint8_t)group && !find_id_in_row(row, row->total_groups, other_id, NULL, NULL))
        return 1ULL;
    return 0u;
}

/* Variants of (c, group) this side cannot pick: its player lacks them, or the
   opposite team confirmed them (0x11edb0). */
static uint64_t confirmed_taken_variants_mask(uint32_t state, unsigned c, unsigned group, const CostumeRow *row)
{
    uint64_t mask = 0u;
    const uint32_t pick_slot = kernel_call_lifted(sub_0011EFF0, &state, 1u) & 0xffu;
    const unsigned other_team = 1u - (pick_slot & 1u);
    const uint8_t *confirmed_groups = recomp_memory(CONFIRMED_GROUPS + other_team * 7u, 7u);
    const uint8_t *picks = recomp_memory(PLAYER_PICKS + other_team * 7u, 7u);
    const uint8_t *costumes = recomp_memory(CONFIRMED_COSTUMES + other_team * 7u, 7u);
    for (unsigned i = 0u; i < 7u; ++i) {
        if (confirmed_groups[i] == 0xffu || picks[i] != (uint8_t)c) continue;
        mask |= taken_variant_bit(row, group, confirmed_groups[i], costumes[i]);
    }
    const unsigned side = *recomp_memory(state + 0x18u, 1u);
    for (unsigned v = 0u; v < row->vis_var_count[group] && v < 64u; ++v) {
        uint8_t id = 0u;
        if (id_at_group_col(row, group, row->vis_vars[group][v].base, &id) && !side_owns(row, side, id))
            mask |= 1ULL << v;
    }
    return mask;
}

/* Variants of (c, group) taken by either an active opposite-side cursor or an
   opposite-team confirmed pick, mirroring select_is_costume_taken (0x121300). */
static uint64_t taken_variants_mask(uint32_t state, unsigned c, unsigned group, const CostumeRow *row)
{
    uint64_t mask = confirmed_taken_variants_mask(state, c, group, row);
    const bool online_select = kernel_call_lifted(sub_00134550, NULL, 0u) != 0u;
    const uint8_t my_side = *recomp_memory(state + 0x18u, 1u);
    const uint8_t my_cursor = *recomp_memory(state + 0x14u, 1u);
    for (unsigned slot = 0u; slot < MAX_SIDES; ++slot) {
        const uint32_t other = SELECT_STATE_BASE + slot * SELECT_STATE_STRIDE;
        const uint8_t other_side = *recomp_memory(other + 0x18u, 1u);
        if ((my_side & 1u) == (other_side & 1u)) continue;
        bool active = false;
        if (online_select) {
            active = *recomp_memory(SIDE_IN_USE + slot, 1u) != 0u;
        } else {
            const uint32_t sarg = slot;
            const bool has_side = kernel_call_lifted(sub_000D8F00, &sarg, 1u) != 0u;
            const uint8_t mapped = *recomp_memory(PAD_TO_SIDE + slot, 1u);
            active = has_side && mapped < MAX_SIDES && *recomp_memory(SIDE_IN_USE + mapped, 1u) != 0u;
        }
        if (!active) continue;
        const int8_t other_cursor = (int8_t)*recomp_memory(other + 0x14u, 1u);
        if (other_cursor < 0 || other_cursor >= 0x12 || (uint8_t)other_cursor != my_cursor) continue;
        const uint8_t other_group = *recomp_memory((uint32_t)((int32_t)other + other_cursor), 1u);
        const uint8_t other_id = *recomp_memory(other + 0x13u, 1u);
        mask |= taken_variant_bit(row, group, other_group, other_id);
    }
    return mask;
}

static bool first_free_variant(unsigned vc, uint64_t taken, uint8_t *var_out)
{
    for (unsigned v = 0u; v < vc; ++v) {
        if (v >= 64u || (taken & (1ULL << v)) == 0u) {
            if (var_out != NULL) *var_out = (uint8_t)v;
            return true;
        }
    }
    return false;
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
    /* Christie (20), all five imported: pinstripe suit, leather coat-dress */
    { 20u, 5u, 5u, 2u, 1u }, { 20u, 5u, 5u, 4u, 3u },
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

/* Whether added costumes are earned (costume_unlocks.h). Online, both machines
   need the same list, so every added line stays open. */
static bool earns_added(void)
{
    return !session_online && recomp_costume_unlocks_earn();
}

unsigned recomp_extra_costumes_added_lines(unsigned character)
{
    return character < CHARACTERS ? local_rows[character].added_groups : 0u;
}

static bool is_recolor(const CostumeRow *row, unsigned group)
{
    return row->stock_merge_parent[group] < row->stock_groups;
}

/* The profile counts the stock list in order, and for some fighters its first
   two costumes are one outfit in two colors. Two outfits are open from the start. */
static unsigned with_starting_outfits(const CostumeRow *row, unsigned unlocked)
{
    unsigned outfits = 0u;
    for (unsigned g = 0u; g < row->stock_groups; ++g) {
        if (is_recolor(row, g)) continue;
        if (++outfits == 2u) return unlocked > g ? unlocked : g + 1u;
    }
    return unlocked;
}

unsigned recomp_extra_costumes_next_stock(unsigned character, unsigned unlocked)
{
    if (character >= CHARACTERS) return unlocked;
    const CostumeRow *row = &local_rows[character];
    if (!row_active(row)) {
        const unsigned total = *recomp_memory(GROUP_COUNT + character, 1u);
        return unlocked < total ? unlocked + 1u : unlocked;
    }
    unsigned next = with_starting_outfits(row, unlocked);
    while (next < row->stock_groups && is_recolor(row, next)) ++next;
    if (next >= row->stock_groups) return unlocked;
    do ++next; while (next < row->stock_groups && is_recolor(row, next));
    return next;
}

static void append_added_group(CostumeRow *row, unsigned eg, unsigned out_g, uint8_t *widths)
{
    const ExtraGroup *grp = &row->extra_groups[eg];
    unsigned w = 0u, vc = 0u;
    for (unsigned v = 0u; v < grp->var_count; ++v) {
        if (vc < MAX_VARIANTS) row->vis_vars[out_g][vc++] = (VariantSpan){ (uint8_t)w, grp->var_hairs[v] };
        w += grp->var_hairs[v];
    }
    row->vis_var_count[out_g] = (uint8_t)vc;
    widths[out_g] = grp->width;
}

/* In Earn mode only the unlocked prefix precedes the new outfits. Restore
   that prefix from the original rows whenever the profile or setting changes,
   folding same-outfit stock recolors and stock-attached mod variants onto
   their primary Cos. row. When added costumes are earned, the locked ones
   follow the active rows. */
static void show_groups(unsigned character, unsigned unlocked)
{
    CostumeRow *row = &rows[character];
    const bool earned = earns_added();
    const unsigned open = earned ? recomp_costume_unlocks_added_open(character, row->added_groups) : row->added_groups;
    if (unlocked == row->visible && open == row->open_added && earned == row->earned) return;
    if (unlocked > row->stock_groups || row->stock_groups > MAX_STOCK_GROUPS) recomp_stop(2, "extra-costumes:count");
    row->visible = (uint8_t)unlocked;
    row->open_added = (uint8_t)open;
    row->earned = earned;
    if (earned) unlocked = with_starting_outfits(row, unlocked);
    const unsigned max_groups = row->stock_groups + SLOTS;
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

    bool emitted_stock[MAX_STOCK_GROUPS] = {0};
    bool emitted_stock_extra[MAX_STOCK_GROUPS] = {0};
    unsigned out_g = 0u, out_id = 0u;
    for (unsigned g = 0u; g < unlocked; ++g) {
        if (row->stock_merge_parent[g] < unlocked) continue;
        unsigned w = 0u, vc = 0u;
        /* Fold same-outfit stock recolors onto their unlocked merge parent. */
        for (unsigned src = g; src < row->stock_groups; ++src) {
            if (src != g && row->stock_merge_parent[src] != g) continue;
            append_variant(row, out_g, &vc, &w, &out_id, ids, stock_ids + orig_off[src], stock_widths[src]);
            emitted_stock[src] = true;
        }
        /* Fold stock-attached add-ons whose target group or merge parent is unlocked. */
        for (unsigned src = g; src < row->stock_groups; ++src) {
            if (src != g && row->stock_merge_parent[src] != g) continue;
            for (unsigned k = 0u; k < row->stock_extra_count[src]; ++k) {
                const HairGroup *hg = &row->stock_extra[src][k];
                append_variant(row, out_g, &vc, &w, &out_id, ids, hg->ids, hg->count);
            }
            emitted_stock_extra[src] = true;
        }
        row->vis_var_count[out_g] = (uint8_t)vc;
        widths[out_g++] = (uint8_t)w;
    }
    row->visible_stock_groups = (uint8_t)out_g;

    unsigned open_ids = 0u;
    for (unsigned eg = 0u; eg < open; ++eg) {
        open_ids += row->extra_groups[eg].width;
        append_added_group(row, eg, out_g++, widths);
    }
    memcpy(ids + out_id, row->extra, open_ids);
    out_id += open_ids;
    if (earned) row->visible_active_groups = (uint8_t)out_g;

    /* Stock-attached add-ons targeting still-locked stock groups stay selectable
       as extra rows in Earn mode until their stock group (or its merge parent)
       is unlocked. When added costumes are earned, they wait for it. */
    for (unsigned g = unlocked; g < row->stock_groups; ++g) {
        if (emitted_stock_extra[g]) continue;
        unsigned w = 0u, vc = 0u;
        for (unsigned src = g; src < row->stock_groups; ++src) {
            if (emitted_stock_extra[src]) continue;
            if (src != g && row->stock_merge_parent[src] != g) continue;
            for (unsigned k = 0u; k < row->stock_extra_count[src]; ++k) {
                const HairGroup *hg = &row->stock_extra[src][k];
                append_variant(row, out_g, &vc, &w, &out_id, ids, hg->ids, hg->count);
            }
            emitted_stock_extra[src] = true;
        }
        if (w > 0u) {
            row->vis_var_count[out_g] = (uint8_t)vc;
            widths[out_g++] = (uint8_t)w;
        }
    }
    if (!earned) row->visible_active_groups = (uint8_t)out_g;

    /* Battle records validate against the full list, including locked IDs. */
    for (unsigned g = unlocked; g < row->stock_groups; ++g) {
        if (emitted_stock[g]) continue;
        row->vis_var_count[out_g] = 1u;
        row->vis_vars[out_g][0] = (VariantSpan){ 0u, stock_widths[g] };
        widths[out_g++] = stock_widths[g];
        memcpy(ids + out_id, stock_ids + orig_off[g], stock_widths[g]);
        out_id += stock_widths[g];
    }
    for (unsigned eg = open; eg < row->added_groups; ++eg) append_added_group(row, eg, out_g++, widths);
    memcpy(ids + out_id, row->extra + open_ids, row->standalone_added - open_ids);
    out_id += row->standalone_added - open_ids;
    row->total_groups = (uint8_t)out_g;
    *recomp_memory(ID_COUNT + character, 1u) = (uint8_t)out_id;
}

void recomp_extra_costumes_set_online(bool online)
{
    session_online = online;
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

/* Prefix end of the mod's costumes directory, before <cc> in
   <mod>/costumes/<cc>/<stem>.<ext>, or NULL when the path has fewer separators. */
static const char *costumes_dir_end(const char *path)
{
    const char *sep1 = NULL, *sep2 = NULL;
    for (const char *p = path; *p != '\0'; ++p) {
        if (*p == '/' || *p == '\\') {
            sep2 = sep1;
            sep1 = p;
        }
    }
    return sep2;
}

static bool path_prefix_equals(const char *a, const char *b, size_t len)
{
    for (size_t i = 0u; i < len; ++i) {
        const char ca = a[i] == '\\' ? '/' : a[i];
        const char cb = b[i] == '\\' ? '/' : b[i];
        if (ca != cb) return false;
    }
    return true;
}

/* Authoritative mod-source lookup from importer manifests only: never guesses
   from mod folder names or sidecars. XPR and CAT must resolve from the same
   mod's costumes directory; mixed ownership is UNKNOWN. */
static RecompCostumeSource detect_manifest_source(const char *xpr_path, const char *cat_path,
    unsigned character, const char *stem, char *orig_out, size_t orig_size)
{
    if (orig_out != NULL && orig_size > 0u) orig_out[0] = '\0';
    if (xpr_path == NULL || cat_path == NULL || stem == NULL || stem[0] == '\0')
        return RECOMP_COSTUME_SOURCE_UNKNOWN;
    const char *sep2 = costumes_dir_end(xpr_path);
    const char *cat_sep2 = costumes_dir_end(cat_path);
    if (sep2 == NULL || cat_sep2 == NULL) return RECOMP_COSTUME_SOURCE_UNKNOWN;
    const size_t dir_len = (size_t)(sep2 - xpr_path);
    if (dir_len != (size_t)(cat_sep2 - cat_path) ||
        !path_prefix_equals(xpr_path, cat_path, dir_len))
        return RECOMP_COSTUME_SOURCE_UNKNOWN;
    char target_rel[64];
    snprintf(target_rel, sizeof target_rel, "costumes/%02u/%s", character, stem);

    static const RecompCostumeSource sources[RECOMP_COSTUME_MANIFEST_COUNT] = {
        RECOMP_COSTUME_SOURCE_DOA1, RECOMP_COSTUME_SOURCE_DOA1U, RECOMP_COSTUME_SOURCE_DOA2HC,
        RECOMP_COSTUME_SOURCE_DOA3, RECOMP_COSTUME_SOURCE_DOA4, RECOMP_COSTUME_SOURCE_DOA5,
    };
    char path[1024], orig[20] = {0};
    if (dir_len + 32u >= sizeof path) return RECOMP_COSTUME_SOURCE_UNKNOWN;
    RecompCostumeSource source = RECOMP_COSTUME_SOURCE_UNKNOWN;
    for (unsigned i = 0u; i < RECOMP_COSTUME_MANIFEST_COUNT; ++i) {
        char claimed[20] = {0};
        snprintf(path, sizeof path, "%.*s/%s", (int)dir_len, xpr_path, recomp_costume_manifests[i]);
        if (!recomp_costume_manifest_claims(path, target_rel, claimed, sizeof claimed)) continue;
        if (source != RECOMP_COSTUME_SOURCE_UNKNOWN) return RECOMP_COSTUME_SOURCE_UNKNOWN;
        source = sources[i];
        memcpy(orig, claimed, sizeof orig);
    }
    if (orig_out != NULL && orig_size > 0u) snprintf(orig_out, orig_size, "%s", orig);
    return source;
}

static uint64_t mix(uint64_t hash, uint64_t value)
{
    for (unsigned i = 0u; i < 8u; ++i) hash = (hash ^ (value >> 8u * i & 0xffu)) * 0x100000001b3ull;
    return hash;
}

static unsigned variant_hairs(const RecompCostumeUnit *unit, unsigned variant)
{
    return (unit->hairs >> 2u * variant & 3u) + 1u;
}

static unsigned unit_ids(const RecompCostumeUnit *unit)
{
    if (unit->group == RECOMP_COSTUME_HAIR) return 1u;
    unsigned ids = 0u;
    for (unsigned v = 0u; v < unit->variants && v < MAX_COLS; ++v) ids += variant_hairs(unit, v);
    return ids;
}

static bool same_unit(const RecompCostumeUnit *a, const RecompCostumeUnit *b)
{
    return a->hash == b->hash && a->character == b->character && a->group == b->group &&
        a->variants == b->variants && a->hairs == b->hairs;
}

/* A unit another player named may hold anything. */
static bool unit_fits(const RecompCostumeUnit *unit, const CostumeRow *row, unsigned first)
{
    const bool standalone = unit->group >= RECOMP_COSTUME_HAIR;
    return row->pairs != 0u && (unit->group != RECOMP_COSTUME_HAIR || unit->hairs == 0u) && (standalone || (unit->group < row->stock_groups && unit->group < MAX_STOCK_GROUPS)) &&
        unit->variants >= 1u && unit->variants <= (standalone ? MAX_COLS : 1u) && first + unit_ids(unit) <= SLOTS;
}

/* A line of its own needs one of the menu's. */
static bool has_line(const CostumeRow *row, const RecompCostumeUnit *unit)
{
    return unit->group != RECOMP_COSTUME_STANDALONE || row->stock_groups + row->added_groups < MAX_GROUPS;
}

/* The stock outfit that shows for one missing here: its line's, or the first. */
static uint8_t stand_in(const CostumeRow *row, const RecompCostumeUnit *unit)
{
    unsigned at = 0u;
    if (unit->group < RECOMP_COSTUME_HAIR) {
        const uint8_t *widths = recomp_memory(row->stock_widths, row->stock_groups);
        for (unsigned g = 0u; g < unit->group; ++g) at += widths[g];
    }
    return *recomp_memory(row->stock_ids + (at < row->stock_count ? at : 0u), 1u);
}

static void record_unit(CostumeRow *row, const RecompCostumeUnit *unit, unsigned first, uint8_t owners, uint8_t file)
{
    const uint8_t stock = stand_in(row, unit);
    for (unsigned k = 0u, index = first; k < unit_ids(unit); ++k, ++index) {
        row->id_hash[index] = mix(unit->hash, (uint64_t)unit->hairs << 16u | (uint64_t)unit->group << 8u | k);
        row->owners[index] = owners;
        row->file[index] = file == NO_FILE ? NO_FILE : (uint8_t)(file + k);
        row->fallback[index] = stock;
    }
    row->unit_first[row->unit_count] = (uint8_t)first;
    row->units[row->unit_count++] = *unit;
}

/* Adds an outfit to a row: on its stock line, or a line of its own. A DOA TV
   viewer's pinned hairstyle gets one too: nobody picks from that list. */
static void place_unit(CostumeRow *row, const RecompCostumeUnit *unit, unsigned first, uint8_t owners, uint8_t file)
{
    if (unit->group < RECOMP_COSTUME_HAIR) {
        HairGroup *hg = &row->stock_extra[unit->group][row->stock_extra_count[unit->group]++];
        hg->count = (uint8_t)unit_ids(unit);
        for (unsigned h = 0u; h < hg->count; ++h) hg->ids[h] = (uint8_t)(FIRST_EXTRA + first + h);
    } else {
        ExtraGroup *group = &row->extra_groups[row->added_groups++];
        group->var_count = unit->group == RECOMP_COSTUME_HAIR ? 1u : unit->variants;
        for (unsigned v = 0u; v < group->var_count; ++v) group->var_hairs[v] = (uint8_t)variant_hairs(unit, v);
        group->width = (uint8_t)unit_ids(unit);
        for (unsigned i = 0u; i < group->width; ++i)
            row->extra[row->standalone_added++] = (uint8_t)(FIRST_EXTRA + first + i);
    }
    record_unit(row, unit, first, owners, file);
}

/* Adds a RECOMP_COSTUME_HAIR to the outfit placed as units[at], as its color's style-th (0 is the outfit's own). */
static bool place_hair(CostumeRow *row, unsigned at, const RecompCostumeUnit *unit, unsigned style, unsigned first, uint8_t file)
{
    if (style >= MAX_HAIRS) return false;
    const uint8_t outfit = (uint8_t)(FIRST_EXTRA + row->unit_first[at]), id = (uint8_t)(FIRST_EXTRA + first);
    const unsigned color = unit->variants - 1u;
    if (row->units[at].group < RECOMP_COSTUME_HAIR) {
        HairGroup *hg = row->stock_extra[row->units[at].group];
        while (hg->ids[0] != outfit) ++hg;
        if (color != 0u || hg->count != style) return false;
        hg->ids[hg->count++] = id;
    } else {
        ExtraGroup *group = row->extra_groups;
        unsigned end = 0u;
        while (row->extra[end] != outfit) end += (group++)->width;
        if (color >= group->var_count || group->var_hairs[color] != style) return false;
        for (unsigned v = 0u; v <= color; ++v) end += group->var_hairs[v];
        memmove(row->extra + end + 1u, row->extra + end, row->standalone_added - end);
        row->extra[end] = id;
        ++group->var_hairs[color];
        ++group->width;
        ++row->standalone_added;
    }
    record_unit(row, unit, first, BOTH_OWN, file);
    return true;
}

/* Loads one hairstyle of an outfit into the fighter's next file. */
static bool load_costume_pair(unsigned c, CostumeRow *row, const char *stem, RecompCostumeUnit *unit)
{
    const unsigned raw_idx = row->added;
    CostumeFile *pair = &files[(c * SLOTS + raw_idx) * 2u];
    if (!costume_pair_inspect(c, stem, "costume", pair)) return false;
    snprintf(row->extra_stem[raw_idx], sizeof row->extra_stem[raw_idx], "%s", stem);
    row->extra_source[raw_idx] = (uint8_t)detect_manifest_source(pair[0].path, pair[1].path, c, stem,
        row->extra_orig_stem[raw_idx], sizeof row->extra_orig_stem[raw_idx]);
    if (unit->hash == 0u) {
        unit->hash = 0xcbf29ce484222325ull;
        unit->source = row->extra_source[raw_idx];
        unit->bones = recomp_mod_cat_bones(pair[1].path);
    } else if (unit->bones != recomp_mod_cat_bones(pair[1].path)) {
        unit->bones = UINT32_MAX; /* no stock outfit matches both */
    }
    static const char *const KINDS[2] = {"xpr", "cat"};
    for (unsigned k = 0u; k < 2u; ++k) {
        char key[48];
        snprintf(key, sizeof key, "costumes/%02u/%s.%s", c, stem, KINDS[k]);
        unit->hash = mix(unit->hash, recomp_mod_replacement_hash(key));
    }
    ++row->added;
    return true;
}

/* Cloth loads beside the winning CAT. A later mod can override just one file. */
static bool cloth_belongs_to_cat(unsigned c, const char *stem, const char *cloth)
{
    char key[48];
    snprintf(key, sizeof key, "costumes/%02u/%s.cat", c, stem);
    const char *cat = recomp_mod_replacement(key);
    const size_t n = strlen(cloth);
    return cat && n >= 4u && strlen(cat) == n && path_prefix_equals(cat, cloth, n - 3u);
}

/* Online identity covers the XPR and CAT. A local cloth sidecar can still
   distinguish two copies, and an unavailable file hash proves nothing. */
static bool same_local_files(unsigned c, const char *a, const char *b)
{
    static const char *const extensions[] = {"xpr", "cat", "mcl"};
    for (unsigned i = 0u; i < 3u; ++i) {
        char left[48], right[48];
        snprintf(left, sizeof left, "costumes/%02u/%s.%s", c, a, extensions[i]);
        snprintf(right, sizeof right, "costumes/%02u/%s.%s", c, b, extensions[i]);
        if (i == 2u) {
            const char *x = recomp_mod_replacement(left), *y = recomp_mod_replacement(right);
            if (!x && !y) continue;
            if (!x || !y || !cloth_belongs_to_cat(c, a, x) || !cloth_belongs_to_cat(c, b, y)) return false;
        }
        const uint64_t hash = recomp_mod_replacement_hash(left);
        if (!hash || hash != recomp_mod_replacement_hash(right)) return false;
    }
    return true;
}

static void list_local_unit(unsigned c, const CostumeRow *row, unsigned at)
{
    const unsigned first = row->unit_first[at];
    for (unsigned k = 0u; k < unit_ids(&row->units[at]); ++k)
        local_blends[local_blend_count++] = recomp_mod_cat_blends(files[(c * SLOTS + first + k) * 2u + 1u].path);
    local_units[local_unit_count] = row->units[at];
    local_unit_files[local_unit_count++] = (uint8_t)first;
}

static RecompCostumeSource stem_source(unsigned c, const char *stem)
{
    char key[48];
    snprintf(key, sizeof key, "costumes/%02u/%s.xpr", c, stem);
    const char *xpr = recomp_mod_replacement(key);
    snprintf(key, sizeof key, "costumes/%02u/%s.cat", c, stem);
    return detect_manifest_source(xpr, recomp_mod_replacement(key), c, stem, NULL, 0u);
}

static bool pair_loads(unsigned c, const char *stem)
{
    CostumeFile pair[2];
    return costume_pair_inspect(c, stem, NULL, pair);
}

static void costume_stem(char stem[20], const char *outfit, unsigned col, unsigned hair)
{
    char color[4] = "", style[4] = "";
    if (col != 0u) snprintf(color, sizeof color, "_%u", col % MAX_COLS);
    if (hair != 0u) snprintf(style, sizeof style, "h%u", hair % MAX_HAIRS);
    snprintf(stem, 20u, "%.7s%s%s", outfit, color, style);
}

/* The outfit's first color from col up, MAX_COLS for none: the menu skips missing ones. */
static unsigned next_color(unsigned c, const char *outfit, unsigned col)
{
    char stem[20];
    for (; col < MAX_COLS; ++col) {
        costume_stem(stem, outfit, col, 0u);
        if (pair_loads(c, stem)) break;
    }
    return col;
}

/* Whether two outfits' colors have the same files for every hairstyle, loaded or not.
   One that waits for a slot as DOA4's differs from a player's own, which has one. */
static bool same_color(unsigned c, const char *a, unsigned col_a, const char *b, unsigned col_b)
{
    for (unsigned h = 0u; h < MAX_HAIRS; ++h) {
        char left[20], right[20];
        costume_stem(left, a, col_a, h);
        costume_stem(right, b, col_b, h);
        if (h != 0u && !pair_loads(c, left) && !pair_loads(c, right)) return true; /* nor any after it */
        if (!same_local_files(c, left, right)) return false;
        if (h != 0u && (stem_source(c, left) == RECOMP_COSTUME_SOURCE_DOA4) !=
            (stem_source(c, right) == RECOMP_COSTUME_SOURCE_DOA4)) return false;
    }
    return true;
}

/* Compares whole outfits by name, so colors past the last slot count too. */
static bool same_outfit(unsigned c, const char *kept, const char *stem, bool standalone, uint8_t colors[MAX_COLS])
{
    memset(colors, 0, MAX_COLS);
    for (unsigned a = 0u, b = 0u; a < MAX_COLS && b < MAX_COLS;) {
        if (!same_color(c, kept, a, stem, b)) return false;
        colors[b] = (uint8_t)a;
        if (!standalone) return true;
        a = next_color(c, kept, a + 1u);
        b = next_color(c, stem, b + 1u);
        if ((a == MAX_COLS) != (b == MAX_COLS)) return false;
    }
    return true;
}

/* The DOA3 disc and Booster Pack can supply the same outfit. Lists only the
   first, and remembers the other's name for picks saved with it. */
static bool alias_duplicate(unsigned c, CostumeRow *row, const char *stem, unsigned group)
{
    for (unsigned i = 0u; i < row->unit_count; ++i) {
        const char *kept = row->extra_stem[row->unit_first[i]];
        if (row->units[i].group != group || !same_outfit(c, kept, stem, group == RECOMP_COSTUME_STANDALONE,
            row->aliases[row->alias_count].colors)) continue;
        snprintf(row->aliases[row->alias_count].stem, sizeof row->aliases[0].stem, "%.7s", stem);
        snprintf(row->aliases[row->alias_count++].kept, sizeof row->aliases[0].kept, "%.7s", kept);
        return true;
    }
    return false;
}

/* The last hairstyle of a color that is not DOA4's, as far as the game reaches. */
static unsigned own_hairs(unsigned c, const char *color)
{
    unsigned own = 0u;
    for (unsigned h = 1u; h < MAX_HAIRS; ++h) {
        char stem[20];
        CostumeFile pair[2];
        snprintf(stem, sizeof stem, "%.16sh%u", color, h);
        if (!costume_pair_inspect(c, stem, NULL, pair)) break;
        if (stem_source(c, stem) != RECOMP_COSTUME_SOURCE_DOA4) own = h;
    }
    return own;
}

/* After every outfit, DOA4's hairstyles take the slots left: first those before a
   player's own style, with it, then one more for each color before any gets its
   next. Then lists the fighter's units. A hairstyle's
   hash covers its outfit and the styles before it, so players who share one
   share those too. */
static void add_doa4_hairs(unsigned c, CostumeRow *row)
{
    const unsigned outfits = row->unit_count;
    uint64_t chain[SLOTS][MAX_COLS]; /* 0 from the first style that is missing: the game stops there */
    uint8_t outfit_of[SLOTS], next[SLOTS][MAX_COLS];
    for (unsigned u = 0u; u < outfits; ++u) {
        const RecompCostumeUnit *unit = &row->units[u];
        for (unsigned v = 0u; v < MAX_COLS; ++v) {
            chain[u][v] = mix(unit->hash + v, (uint64_t)unit->hairs << 16u | (uint64_t)unit->group << 8u | unit->variants);
            next[u][v] = (uint8_t)variant_hairs(unit, v);
        }
    }
    for (unsigned round = 0u; round < MAX_HAIRS; ++round) {
        for (unsigned u = 0u; u < outfits; ++u) {
            unsigned base = row->unit_first[u];
            for (unsigned v = 0u; v < row->units[u].variants; base += variant_hairs(&row->units[u], v++)) {
                const unsigned last = round == 0u ? own_hairs(c, row->extra_stem[base]) : next[u][v];
                if (round == 0u && row->added + last + 1u > SLOTS + next[u][v]) continue; /* theirs would not fit */
                while (next[u][v] <= last && next[u][v] < MAX_HAIRS && row->added < SLOTS && chain[u][v] != 0u) {
                    const unsigned first = row->added, style = next[u][v]++;
                    char stem[20];
                    snprintf(stem, sizeof stem, "%.16sh%u", row->extra_stem[base], style);
                    RecompCostumeUnit hair = {.character = (uint8_t)c, .group = RECOMP_COSTUME_HAIR, .variants = (uint8_t)(v + 1u)};
                    if (!load_costume_pair(c, row, stem, &hair)) {
                        chain[u][v] = 0u;
                        break;
                    }
                    chain[u][v] = hair.hash = mix(hair.hash, chain[u][v]);
                    outfit_of[row->unit_count] = (uint8_t)u;
                    place_hair(row, u, &hair, style, first, (uint8_t)first);
                }
            }
        }
    }
    for (unsigned u = 0u; u < outfits; ++u) {
        list_local_unit(c, row, u);
        for (unsigned h = outfits; h < row->unit_count; ++h)
            if (outfit_of[h] == u) list_local_unit(c, row, h);
    }
}

/* Points the game's tables at a row: longer menu lists only when it adds
   something, the file pairs always, so an ID nobody here knows still loads. */
static void publish_row(unsigned c)
{
    CostumeRow *row = &rows[c];
    uint32_t *pairs = recomp_memory_u32(row->pairs);
    for (unsigned i = 0u; i < SLOTS; ++i) {
        const unsigned file = FIRST_FILE + (c * SLOTS + row->file[i]) * 2u;
        pairs[FIRST_EXTRA + i] = row->file[i] != NO_FILE ? file | (file + 1u) << 16 : pairs[row->fallback[i]];
    }
    const bool lists = row_active(row);
    *recomp_memory_u32(IDS + c * 4u) = lists ? row->ids : row->stock_ids;
    *recomp_memory_u32(WIDTHS + c * 4u) = lists ? row->widths : row->stock_widths;
    *recomp_memory_u32(FILE_PAIRS + c * 8u) = row->pairs;
    *recomp_memory_u32(COSTUME_VALUES + c * 4u) = row->values;
    row->visible = 0xffu;
    if (lists) show_groups(c, row->stock_groups);
    else *recomp_memory(ID_COUNT + c, 1u) = row->stock_count;
}

/* Slots in the order their costumes are listed: each game's together, oldest game first,
   whatever order they were imported in. Costumes of no known game come last. */
static void order_slots(unsigned c, uint8_t order[SLOTS])
{
    static const uint8_t GAMES[] = {RECOMP_COSTUME_SOURCE_DOA1, RECOMP_COSTUME_SOURCE_DOA1U,
        RECOMP_COSTUME_SOURCE_DOA2HC, RECOMP_COSTUME_SOURCE_DOA3, RECOMP_COSTUME_SOURCE_DOA4,
        RECOMP_COSTUME_SOURCE_DOA5};
    uint8_t rank[SLOTS];
    for (unsigned slot = 0u; slot < SLOTS; ++slot) {
        char stem[20];
        snprintf(stem, sizeof stem, "%02u", slot);
        const RecompCostumeSource game = stem_source(c, stem);
        for (rank[slot] = 0u; rank[slot] < sizeof GAMES && GAMES[rank[slot]] != game;) ++rank[slot];
    }
    unsigned count = 0u;
    for (unsigned g = 0u; g <= sizeof GAMES; ++g)
        for (unsigned slot = 0u; slot < SLOTS; ++slot)
            if (rank[slot] == g) order[count++] = (uint8_t)slot;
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

    memset(row->file, NO_FILE, sizeof row->file);
    if (row->stock_count != 0u)
        memset(row->fallback, *recomp_memory(row->stock_ids, 1u), sizeof row->fallback);

    /* Mod variants attached to stock rows: costumes/<cc>/s<stock_group>_<col>[h<h>]. */
    const unsigned sg_limit = row->stock_groups < MAX_STOCK_GROUPS ? row->stock_groups : MAX_STOCK_GROUPS;
    for (unsigned g = 0u; g < sg_limit; ++g) {
        for (unsigned col = 0u; col < MAX_STOCK_EXTRAS; ++col) {
            char stem[20];
            snprintf(stem, sizeof stem, "s%02u_%u", g, col);
            RecompCostumeUnit unit = {.character = (uint8_t)c, .group = (uint8_t)g, .variants = 1u};
            const unsigned first = row->added;
            if (alias_duplicate(c, row, stem, g) || row->added == SLOTS ||
                !load_costume_pair(c, row, stem, &unit)) continue;
            for (unsigned h = 1u; h < MAX_HAIRS && row->added < SLOTS; ++h) {
                snprintf(stem, sizeof stem, "s%02u_%uh%u", g, col, h);
                if (stem_source(c, stem) == RECOMP_COSTUME_SOURCE_DOA4) break; /* add_doa4_hairs */
                if (!load_costume_pair(c, row, stem, &unit)) break;
                ++unit.hairs;
            }
            place_unit(row, &unit, first, BOTH_OWN, (uint8_t)first);
        }
    }

    /* Standalone extra rows: costumes/<cc>/<slot>[_<col>][h<h>]. */
    uint8_t order[SLOTS];
    order_slots(c, order);
    for (unsigned at = 0u; at < SLOTS; ++at) {
        const unsigned slot = order[at];
        RecompCostumeUnit unit = {.character = (uint8_t)c, .group = RECOMP_COSTUME_STANDALONE};
        if (!has_line(row, &unit)) {
            char stem[20];
            CostumeFile probe[2];
            snprintf(stem, sizeof stem, "%02u", slot);
            if (costume_pair_inspect(c, stem, "costume", probe))
                fprintf(stderr, "recomp mods: %02u/%s skipped: %u Cos. rows per fighter\n", c, stem, (unsigned)MAX_GROUPS);
            continue;
        }
        const unsigned first = row->added;
        char name[20];
        snprintf(name, sizeof name, "%02u", slot);
        if (alias_duplicate(c, row, name, RECOMP_COSTUME_STANDALONE)) continue;
        for (unsigned col = 0u; col < MAX_COLS && row->added < SLOTS; ++col) {
            char stem[20];
            if (col == 0u) snprintf(stem, sizeof stem, "%02u", slot);
            else snprintf(stem, sizeof stem, "%02u_%u", slot, col);
            if (!load_costume_pair(c, row, stem, &unit)) {
                if (col == 0u) break;
                continue;
            }
            for (unsigned h = 1u; h < MAX_HAIRS && row->added < SLOTS; ++h) {
                if (col == 0u) snprintf(stem, sizeof stem, "%02uh%u", slot, h);
                else snprintf(stem, sizeof stem, "%02u_%uh%u", slot, col, h);
                if (stem_source(c, stem) == RECOMP_COSTUME_SOURCE_DOA4) break; /* add_doa4_hairs */
                if (!load_costume_pair(c, row, stem, &unit)) break;
                unit.hairs = (uint16_t)(unit.hairs + (1u << 2u * unit.variants));
            }
            ++unit.variants;
        }
        if (unit.variants != 0u) place_unit(row, &unit, first, BOTH_OWN, (uint8_t)first);
    }
    add_doa4_hairs(c, row);

    /* Stock costume replacements: costumes/<cc>/r<raw_id>.{xpr,cat}.
       Overwrites row->pairs[raw_id], here only: an opponent sees the stock outfit. */
    const uint8_t *ids = recomp_memory(row->stock_ids, row->stock_count);
    unsigned span = 0u;
    for (unsigned i = 0u; i < row->stock_count; ++i)
        if (span <= ids[i]) span = ids[i] + 1u;
    uint16_t stock_rep_file[FIRST_EXTRA] = {0};
    const unsigned rep_limit = span < FIRST_EXTRA ? span : FIRST_EXTRA;
    char cat[1100];
    for (unsigned id = 0u; c == CHRISTIE && id < rep_limit; ++id)
        if (recomp_christie_cat(id, cat, sizeof cat)) row->stock_bones[id] = recomp_mod_cat_bones(cat);
    for (unsigned raw_id = 0u; raw_id < rep_limit && stock_file_count + 2u <= 2u * MAX_STOCK_REPLACEMENTS; ++raw_id) {
        char stem[20];
        snprintf(stem, sizeof stem, "r%02u", raw_id);
        CostumeFile pair[2];
        if (!costume_pair_inspect(c, stem, "stock replacement", pair)) continue;
        const unsigned file = FIRST_STOCK_FILE + stock_file_count;
        stock_files[stock_file_count++] = pair[0];
        stock_files[stock_file_count++] = pair[1];
        stock_rep_file[raw_id] = (uint16_t)file;
        row->stock_rep_replaced[raw_id] = true;
        row->stock_bones[raw_id] = recomp_mod_cat_bones(pair[1].path);
        row->stock_rep_source[raw_id] = (uint8_t)detect_manifest_source(pair[0].path, pair[1].path, c, stem,
            row->stock_rep_orig_stem[raw_id], sizeof row->stock_rep_orig_stem[raw_id]);
        ++row->stock_replaced;
    }
    if (!span || span > FIRST_EXTRA) {
        if (row_active(row)) recomp_stop(2, "extra-costumes:ids");
        return;
    }
    init_stock_merges(c, row);

    /* Room for any list an opponent may share, so every fighter has a row. */
    row->ids = recomp_runner_alloc(row->stock_count + SLOTS, 1u);
    row->widths = recomp_runner_alloc(row->stock_groups + SLOTS, 1u);
    row->pairs = recomp_runner_alloc((FIRST_EXTRA + SLOTS) * 4u, 4u);
    row->values = recomp_runner_alloc(FIRST_EXTRA + SLOTS, 1u);

    /* These two tables use the raw ID, including gaps and story-only
       costumes. Preserve every original index. Added outfits borrow the
       first selectable outfit's value for the battle calculation. */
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
    memset(recomp_memory(row->values + FIRST_EXTRA, SLOTS), row->stock_values != 0u
        ? *recomp_memory(row->stock_values + ids[0], 1u) : 0u, SLOTS);
    publish_row(c);
    if (!row_active(row)) return;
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
    const unsigned active_groups = row->visible_active_groups;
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
    for (unsigned i = 0u; i < row->alias_count; ++i) {
        const size_t length = strlen(row->aliases[i].stem);
        if (strncmp(row->aliases[i].stem, stem, length) != 0 || strchr("_h", stem[length]) == NULL) continue;
        char kept[20]; /* its color and hairstyle, of the outfit listed instead */
        snprintf(kept, sizeof kept, "%s%.11s", row->aliases[i].kept, stem + length);
        if (stem[length] == '_') {
            const unsigned col = (unsigned)(stem[length + 1u] - '0');
            if (col >= MAX_COLS || row->aliases[i].colors[col] == 0u) return false;
            kept[strlen(row->aliases[i].kept) + 1u] = (char)('0' + row->aliases[i].colors[col]);
        }
        return recomp_extra_costume_resolve_stem(character, kept, unlocked, group_out, col_out);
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

int recomp_extra_costume_stock_id(unsigned character, unsigned stock_group, unsigned col,
    uint8_t *id_out)
{
    const CostumeRow *row = active_row(character);
    if (row == NULL) return -1;
    if (stock_group >= row->stock_groups || row->stock_widths == 0u || row->stock_ids == 0u)
        return 0;
    const uint8_t *stock_widths = recomp_memory(row->stock_widths, row->stock_groups);
    if (col >= stock_widths[stock_group]) return 0;
    unsigned off = 0u;
    for (unsigned g = 0u; g < stock_group; ++g) off += stock_widths[g];
    if (off + col >= row->stock_count) return 0;
    if (id_out != NULL) *id_out = *recomp_memory(row->stock_ids + off + col, 1u);
    return 1;
}

bool recomp_extra_costume_resolve_legacy_stock(unsigned character, unsigned orig_stock_group,
    unsigned unlocked, uint8_t *group_out, uint8_t *col_out)
{
    CostumeRow *row = active_row(character);
    if (row == NULL || orig_stock_group >= row->stock_groups) return false;
    const uint8_t *stock_widths = recomp_memory(row->stock_widths, row->stock_groups);
    const uint8_t *stock_ids = recomp_memory(row->stock_ids, row->stock_count);
    unsigned off = 0u;
    for (unsigned g = 0u; g < orig_stock_group; ++g) off += stock_widths[g];
    if (off >= row->stock_count) return false;
    show_groups(character, unlocked);
    return find_id_in_row(row, row->visible_stock_groups, stock_ids[off], group_out, col_out);
}

void recomp_extra_costumes_install(void)
{
    memset(rows, 0, sizeof rows);
    memset(files, 0, sizeof files);
    memset(stock_files, 0, sizeof stock_files);
    stock_file_count = 0u;
    local_unit_count = local_blend_count = 0u;
    shared_local = -1;
    installed = true;
    session_online = false;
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
    memcpy(local_rows, rows, sizeof local_rows);
}

unsigned recomp_extra_costumes_units(const RecompCostumeUnit **units)
{
    *units = local_units;
    return local_unit_count;
}

unsigned recomp_extra_costumes_blends(const uint32_t **blends)
{
    *blends = local_blends;
    return local_blend_count;
}

static int find_unit(const RecompCostumeUnit *units, unsigned count, const RecompCostumeUnit *unit)
{
    for (unsigned i = 0u; i < count; ++i)
        if (same_unit(&units[i], unit)) return (int)i;
    return -1;
}

static uint8_t local_file(const RecompCostumeUnit *unit)
{
    const int at = find_unit(local_units, local_unit_count, unit);
    return at >= 0 ? local_unit_files[at] : NO_FILE;
}

/* The installed rows without their outfits. A replaced stock outfit
   (r<id>) keeps showing here, but no longer folds this menu alone. */
static void start_next_rows(void)
{
    memcpy(next_rows, local_rows, sizeof next_rows);
    for (unsigned c = 0u; c < CHARACTERS; ++c) {
        CostumeRow *row = &next_rows[c];
        row->added = row->added_groups = row->standalone_added = row->stock_replaced = row->unit_count = 0u;
        memset(row->extra_stem, 0, sizeof row->extra_stem);
        row->alias_count = 0u;
        memset(row->extra_source, 0, sizeof row->extra_source);
        memset(row->extra_orig_stem, 0, sizeof row->extra_orig_stem);
        memset(row->stock_extra_count, 0, sizeof row->stock_extra_count);
        memset(row->id_hash, 0, sizeof row->id_hash);
        memset(row->file, NO_FILE, sizeof row->file);
        if (row->pairs != 0u) memset(row->fallback, *recomp_memory(row->stock_ids, 1u), sizeof row->fallback);
    }
}

/* An extra ID that names another outfit now: the same outfit's new ID, or the
   stock one it fell back to. */
static void renumber(uint32_t character_at, uint32_t costume_at)
{
    const unsigned c = *recomp_memory(character_at, 1u);
    uint8_t *id = recomp_memory(costume_at, 1u);
    if (c >= CHARACTERS || *id < FIRST_EXTRA || *id >= FIRST_EXTRA + SLOTS || rows[c].pairs == 0u) return;
    const unsigned was = *id - FIRST_EXTRA;
    if (rows[c].id_hash[was] == next_rows[c].id_hash[was]) return;
    *id = rows[c].fallback[was];
    for (unsigned i = 0u; i < SLOTS; ++i)
        if (next_rows[c].id_hash[i] != 0u && next_rows[c].id_hash[i] == rows[c].id_hash[was]) {
            *id = (uint8_t)(FIRST_EXTRA + i);
            break;
        }
}

/* Idle fighter slots find what they hold by ID: one whose outfit changed must
   not serve the old model. A load under way checks its files itself. */
static void forget_slot(uint32_t slot, unsigned character, unsigned costume)
{
    const unsigned c = *recomp_memory(slot + character, 1u);
    uint8_t *id = recomp_memory(slot + costume, 1u);
    if (c >= CHARACTERS || *id < FIRST_EXTRA || *id >= FIRST_EXTRA + SLOTS) return;
    const unsigned extra = *id - FIRST_EXTRA;
    if (rows[c].id_hash[extra] != next_rows[c].id_hash[extra] ||
        rows[c].blends[extra] != next_rows[c].blends[extra] ||
        (rows[c].owners[extra] == BOTH_OWN) != (next_rows[c].owners[extra] == BOTH_OWN)) /* model_setup */
        *id = NO_COSTUME;
}

static void use_next_rows(bool christie)
{
    for (unsigned side = 0u; side < 2u; ++side) {
        renumber(SELECTED_CHARACTERS + side, SELECTED_COSTUMES + side);
        for (unsigned i = 0u; i < 7u; ++i) renumber(PLAYER_PICKS + side * 7u + i, CONFIRMED_COSTUMES + side * 7u + i);
    }
    renumber(ONLINE_PICK_CHAR0, ONLINE_PICK_COSTUME0);
    renumber(ONLINE_PICK_CHAR1, ONLINE_PICK_COSTUME1);
    for (unsigned i = 0u; i < FIGHTER_SLOTS; ++i) {
        const uint32_t bank = BANK_SLOTS + i * BANK_SLOT_BYTES, model = MODEL_SLOTS + i * MODEL_SLOT_BYTES;
        if (*recomp_memory(bank, 1u) == SLOT_IDLE) {
            forget_slot(bank, 2u, 3u);
            forget_slot(bank, 4u, 5u);
        }
        if (*recomp_memory(model, 1u) == SLOT_IDLE) {
            forget_slot(model, 2u, 3u);
            forget_slot(model, 5u, 6u);
        }
    }
    memcpy(rows, next_rows, sizeof rows);
    for (unsigned c = 0u; c < CHARACTERS; ++c)
        if (rows[c].pairs != 0u && (c != CHRISTIE || christie)) publish_row(c);
    reset_variant_state();
}

enum { NOT_SHARED = 0xffu };

/* Whether a player lists this hairstyle as the given one, from 0, after that color of the outfit. */
static bool lists_hair(const RecompCostumeUnit *units, unsigned count, const RecompCostumeUnit *outfit,
    const RecompCostumeUnit *hair, unsigned at)
{
    for (unsigned i = 0u; i < count; ++i) {
        if (!same_unit(&units[i], outfit)) continue;
        unsigned seen = 0u;
        for (unsigned h = i + 1u; h < count && units[h].group == RECOMP_COSTUME_HAIR; ++h)
            if (units[h].variants == hair->variants && seen++ == at && same_unit(&units[h], hair)) return true;
    }
    return false;
}

/* As add_doa4_hairs, with the hairstyles both players have and the slots the
   outfits of both leave. placed: where each of the first player's is among its
   fighter's units. */
static void share_hairs(const RecompCostumeShare *share, const uint8_t placed[RECOMP_COSTUME_IDS])
{
    for (unsigned more = 0u; more + 1u < MAX_HAIRS; ++more) {
        unsigned outfit = 0u;
        unsigned styles[MAX_COLS] = {0};
        for (unsigned i = 0u, id = 0u; i < share->count[0] && i < RECOMP_COSTUME_IDS; id += unit_ids(&share->units[0][i++])) {
            const RecompCostumeUnit *unit = &share->units[0][i];
            if (unit->group != RECOMP_COSTUME_HAIR) {
                outfit = i;
                memset(styles, 0, sizeof styles);
                continue;
            }
            if (placed[outfit] == NOT_SHARED || unit->character != share->units[0][outfit].character) continue;
            CostumeRow *row = &next_rows[unit->character];
            if (!unit_fits(unit, row, row->added) || styles[unit->variants - 1u]++ != more) continue;
            const RecompCostumeUnit *of = &share->units[0][outfit];
            const unsigned color = unit->variants - 1u;
            if (color >= of->variants || !lists_hair(share->units[1], share->count[1], of, unit, more) ||
                !place_hair(row, placed[outfit], unit, variant_hairs(of, color) + more, row->added, local_file(unit)))
                continue;
            if (share->blends != NULL && id < RECOMP_COSTUME_IDS)
                row->blends[row->added] = share->blends[id] & 0x0f0f0f0fu;
            ++row->added;
        }
    }
}

void recomp_extra_costumes_share(const RecompCostumeShare *share)
{
    uint8_t placed[RECOMP_COSTUME_IDS];
    memset(placed, NOT_SHARED, sizeof placed);
    start_next_rows();
    for (unsigned player = 0u; player < 2u; ++player) {
        const unsigned other = 1u - player;
        for (unsigned i = 0u, id = 0u; i < share->count[player]; id += unit_ids(&share->units[player][i++])) {
            const RecompCostumeUnit *unit = &share->units[player][i];
            if (unit->character >= CHARACTERS || (unit->character == CHRISTIE && !share->christie)) continue;
            if (unit->group == RECOMP_COSTUME_HAIR) continue; /* share_hairs */
            const bool both = find_unit(share->units[other], share->count[other], unit) >= 0;
            if (both && player == 1u) continue; /* placed with the first player's */
            CostumeRow *row = &next_rows[unit->character];
            if (!unit_fits(unit, row, row->added) || !has_line(row, unit)) continue;
            /* Its bones move the fight: without the files, its stand-in's must be the same. */
            if (!both && unit->bones != row->stock_bones[stand_in(row, unit)]) continue;
            if (both && i < RECOMP_COSTUME_IDS) placed[i] = row->unit_count;
            place_unit(row, unit, row->added, both ? BOTH_OWN : (uint8_t)(1u << player), local_file(unit));
            for (unsigned k = 0u; both && share->blends != NULL && k < unit_ids(unit) && id + k < RECOMP_COSTUME_IDS; ++k)
                row->blends[row->added + k] = share->blends[id + k] & 0x0f0f0f0fu;
            row->added = (uint8_t)(row->added + unit_ids(unit));
        }
    }
    share_hairs(share, placed);
    use_next_rows(share->christie);
    shared_local = share->local;
}

void recomp_extra_costumes_unshare(bool christie)
{
    memcpy(next_rows, local_rows, sizeof next_rows);
    use_next_rows(christie);
    shared_local = -1;
}

bool recomp_extra_costumes_pin(unsigned character, unsigned id, RecompCostumePin *pin)
{
    const CostumeRow *row = active_row(character);
    if (row == NULL || id < FIRST_EXTRA) return false;
    for (unsigned i = 0u; i < row->unit_count; ++i) {
        const unsigned first = row->unit_first[i];
        if (id - FIRST_EXTRA < first || id - FIRST_EXTRA >= first + unit_ids(&row->units[i])) continue;
        const unsigned at = id - FIRST_EXTRA;
        const bool kept = row->owners[at] == BOTH_OWN && row->file[at] != NO_FILE;
        *pin = (RecompCostumePin){row->units[i], (uint8_t)first, (uint8_t)id,
            kept ? recomp_mod_cat_blends(files[(character * SLOTS + row->file[at]) * 2u + 1u].path) : row->blends[at]};
        return true;
    }
    return false;
}

bool recomp_extra_costumes_watchable(const RecompCostumeUnit *unit)
{
    if (unit->character >= CHARACTERS || !unit_fits(unit, &local_rows[unit->character], 0u)) return false;
    const CostumeRow *row = &local_rows[unit->character];
    return local_file(unit) != NO_FILE || unit->bones == row->stock_bones[stand_in(row, unit)];
}

void recomp_extra_costumes_show_pins(const RecompCostumePin *pins, unsigned count, bool christie)
{
    start_next_rows();
    for (unsigned i = 0u; i < count; ++i) {
        const RecompCostumeUnit *unit = &pins[i].unit;
        if (unit->character >= CHARACTERS || (unit->character == CHRISTIE && !christie)) continue;
        CostumeRow *row = &next_rows[unit->character];
        const unsigned at = (unsigned)pins[i].id - FIRST_EXTRA;
        if (!unit_fits(unit, row, pins[i].first) || at - pins[i].first >= unit_ids(unit)) continue;
        bool free_ids = true;
        for (unsigned k = 0u; free_ids && k < unit_ids(unit); ++k) free_ids = row->id_hash[pins[i].first + k] == 0u;
        if (free_ids) {
            place_unit(row, unit, pins[i].first, 0u, local_file(unit));
            row->added = (uint8_t)(row->added + unit_ids(unit));
        }
        /* Taken IDs are the same outfit's, whose other fighter picked another color or hairstyle. */
        row->blends[at] = pins[i].blends & 0x0f0f0f0fu;
    }
    use_next_rows(christie);
    shared_local = -1;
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
        | (uint32_t)row->visible_active_groups;
}

static void unlocked_groups(void)
{
    recomp_extra_costumes_unlocked_groups_with_base(sub_0011E410);
}

static bool find_stock_id_in_row(const CostumeRow *row, uint8_t id,
    uint8_t *group_out, uint8_t *col_out)
{
    if (row->stock_widths == 0u || row->stock_ids == 0u) return false;
    const uint8_t *stock_widths = recomp_memory(row->stock_widths, row->stock_groups);
    const uint8_t *stock_ids = recomp_memory(row->stock_ids, row->stock_count);
    unsigned at = 0u;
    for (unsigned group = 0u; group < row->stock_groups; ++group) {
        for (unsigned col = 0u; col < stock_widths[group] && at < row->stock_count; ++col) {
            if (stock_ids[at++] != id) continue;
            if (group_out != NULL) *group_out = (uint8_t)group;
            if (col_out != NULL) *col_out = (uint8_t)col;
            return true;
        }
    }
    return false;
}

static bool caller_uses_stock_position(uint32_t caller, unsigned c)
{
    switch (caller) {
    case RET_KASUMI_CLONE_GROUP:
    case RET_KASUMI_PLAYER_GROUP:
        return c == STORY_KASUMI;
    case RET_TA_MIRROR_CPU:
    case RET_TA_MIRROR_PLAYER:
    case RET_TA_TAG_MIRROR_P0:
    case RET_TA_TAG_MIRROR_CPU0:
    case RET_TA_TAG_MIRROR_CPU1:
    case RET_TA_TAG_MIRROR_P1:
    case RET_STORY_THEME_1:
    case RET_STORY_THEME_2:
    case RET_STORY_THEME_3:
    case RET_TAG_RANDOM_MIRROR_1:
    case RET_TAG_RANDOM_MIRROR_2:
        return true;
    default:
        return false;
    }
}

static bool caller_uses_stock_costume(uint32_t caller, unsigned c, unsigned group, unsigned col)
{
    if (col != 0u) return false;
    switch (caller) {
    case RET_KASUMI_CLONE:
        return c == STORY_KASUMI && group == 2u;
    case RET_STORY_FALLBACK_COSTUME:
        return group == 1u || (c == STORY_KASUMI && group == 3u);
    case RET_SURVIVAL_FALLBACK:
    case RET_TA_FALLBACK:
    case RET_TA_TAG_FALLBACK:
        return group == 1u;
    case RET_STORY_UNLOCK_COSTUME:
    case RET_TA_UNLOCK_1:
    case RET_TA_UNLOCK_2:
    case RET_TA_TAG_UNLOCK_1:
    case RET_TA_TAG_UNLOCK_2:
    case RET_TAG_RANDOM_PICK:
    case RET_TAG_RANDOM_FALLBACK:
        return true;
    default:
        return false;
    }
}

/* select_find_costume_position(character, id, column_out) stops at the
   original group count. Give each addition its own identity in mirrors.
   Keep retail battle-mode stock comparisons (Kasumi Story clone, Time Attack
   mirror checks, Start-Story themes, Start-Tag mirrors) on original stock groups. */
static void find_position(void)
{
    const uint32_t caller = *recomp_memory_u32(recomp_runtime.registers.esp);
    const unsigned c = (uint8_t)kernel_arg(1u);
    const CostumeRow *row = active_row(c);
    if (row != NULL) {
        uint8_t group = 0u, col = 0u;
        if (caller_uses_stock_position(caller, c)) {
            if (!find_stock_id_in_row(row, (uint8_t)kernel_arg(2u), &group, &col)) {
                group = row->stock_groups;
                col = 0u;
            }
        } else {
            find_id_in_row(row, row->total_groups, (uint8_t)kernel_arg(2u), &group, &col);
        }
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

/* select_costumes_match (0xc5490, cdecl char1, cos1, char2, cos2): two picks
   in a merged/multi-variant group only collide when they share the same color
   variant, not merely the same menu row. */
static void costumes_match(void)
{
    const uint8_t c1 = (uint8_t)kernel_arg(1u);
    const uint8_t cos1 = (uint8_t)kernel_arg(2u);
    const uint8_t c2 = (uint8_t)kernel_arg(3u);
    const uint8_t cos2 = (uint8_t)kernel_arg(4u);
    if (c1 != c2) {
        kernel_return_caller_cleanup(0u);
        return;
    }
    const CostumeRow *row = active_row(c1);
    if (row == NULL) {
        sub_000C5490();
        return;
    }
    uint8_t g1 = 0u, g2 = 0u;
    const bool found1 = find_id_in_row(row, row->total_groups, cos1, &g1, NULL);
    const bool found2 = find_id_in_row(row, row->total_groups, cos2, &g2, NULL);
    if (!found1 || !found2) {
        kernel_return_caller_cleanup(cos1 == cos2 ? 1u : 0u);
        return;
    }
    if (g1 != g2) {
        kernel_return_caller_cleanup(0u);
        return;
    }
    if (g1 < row->total_groups && row->vis_var_count[g1] > 1u) {
        kernel_return_caller_cleanup(
            variant_of_id(row, g1, cos1) == variant_of_id(row, g2, cos2) ? 1u : 0u);
        return;
    }
    kernel_return_caller_cleanup(1u);
}

/* select_is_costume_taken (0x121300, EDI=state, stack arg1=group, caller cleanup):
   a multi-variant Cos. row stays selectable in mirror matches as long as at
   least one color variant in that row is still untaken by the opposite side. */
static void costume_group_taken(void)
{
    const uint32_t state = recomp_runtime.registers.edi;
    const uint8_t group = (uint8_t)kernel_arg(1u);
    const uint8_t c = *recomp_memory(state + 0x12u, 1u);
    const CostumeRow *row = active_row(c);
    const RecompRegisters saved = recomp_runtime.registers;
    if (row == NULL || group >= row->total_groups || row->vis_var_count[group] <= 1u) {
        uint8_t id = 0u;
        const bool lacks = row != NULL && id_at_group_col(row, group, 0u, &id) &&
            !side_owns(row, *recomp_memory(state + 0x18u, 1u), id);
        recomp_runtime.registers = saved;
        if (lacks) kernel_return_caller_cleanup(1u);
        else sub_00121300();
        return;
    }
    const uint64_t taken = taken_variants_mask(state, c, group, row);
    const bool has_free = first_free_variant(row->vis_var_count[group], taken, NULL);
    recomp_runtime.registers = saved;
    kernel_return_caller_cleanup(has_free ? 0u : 1u);
}

/* When the game applies default column 0 of a multi-variant row (on cursor
   move, Up/Down, or switching from P1 to COM/2P), automatically advance off
   any color variant already taken by the opposite side. */
static void apply_selection_common(RecompFunction base)
{
    const uint32_t state = kernel_arg(1u);
    const uint8_t col_arg = (uint8_t)kernel_arg(2u);
    base();
    if (recomp_runtime.registers.eax == 0u || col_arg != 0u) return;
    const uint8_t c = *recomp_memory(state + 0x12u, 1u);
    const CostumeRow *row = active_row(c);
    if (row == NULL) return;
    const uint8_t group = read_group(state);
    if (group >= row->total_groups || row->vis_var_count[group] <= 1u) return;
    const RecompRegisters saved = recomp_runtime.registers;
    const uint64_t taken = taken_variants_mask(state, c, group, row);
    const uint8_t cur_id = *recomp_memory(state + 0x13u, 1u);
    const uint8_t cur_v = variant_of_id(row, group, cur_id);
    uint8_t free_v = cur_v;
    if (cur_v < 64u && (taken & (1ULL << cur_v)) != 0u &&
        first_free_variant(row->vis_var_count[group], taken, &free_v)) {
        uint8_t new_id = 0u;
        if (id_at_group_col(row, group, row->vis_vars[group][free_v].base, &new_id)) {
            *recomp_memory(state + 0x13u, 1u) = new_id;
            const uint8_t side = *recomp_memory(state + 0x18u, 1u);
            if (side < MAX_SIDES) selected_var[side] = free_v;
        }
    }
    recomp_runtime.registers = saved;
}

static void apply_cursor_selection(void)
{
    apply_selection_common(sub_001214B0);
}

static void apply_costume_selection(void)
{
    apply_selection_common(sub_00121540);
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
    const bool has_hair = side < MAX_SIDES && preview_hair_override[side];
    const unsigned hair = has_hair ? preview_hair[side] : 0u;
    confirmed_this_tick = true;
    const CostumeRow *row = side < MAX_SIDES ? sync_row_for_side(c, side) : active_row(c);
    if (row != NULL && row->total_groups > 0u) {
        const unsigned clamped = group < row->total_groups ? group : row->total_groups - 1u;
        const unsigned vc = row->vis_var_count[clamped];
        unsigned v = (side < MAX_SIDES && selected_var[side] < vc) ? selected_var[side] : 0u;
        if (vc > 1u && active_state != 0u) {
            const RecompRegisters saved = recomp_runtime.registers;
            const uint64_t taken = confirmed_taken_variants_mask(active_state, c, clamped, row);
            recomp_runtime.registers = saved;
            uint8_t free_v = (uint8_t)v;
            if (v < 64u && (taken & (1ULL << v)) != 0u && first_free_variant(vc, taken, &free_v))
                v = free_v;
        }
        const VariantSpan span = vc > 0u ? row->vis_vars[clamped][v] : (VariantSpan){ 0u, 1u };
        const unsigned slot = clamped < 0x14u ? clamped : 0x14u;
        uint8_t *wslot = recomp_memory(row->widths + slot, 1u);
        const uint8_t saved = *wslot;
        *wslot = span.hairs;
        sub_001235E0();
        *wslot = saved;
        const uint8_t hair_off = has_hair ? (uint8_t)hair : (uint8_t)(recomp_runtime.registers.eax & 0xffu);
        const uint8_t final_col = (uint8_t)(span.base + (hair_off < span.hairs ? hair_off : 0u));
        recomp_runtime.registers.eax = (recomp_runtime.registers.eax & ~0xffu) | final_col;
        confirm_preview_col = has_hair ? final_col : span.base;
        confirm_preview_char = (uint8_t)c;
        confirm_preview_group = (uint8_t)clamped;
        return;
    }
    sub_001235E0();
    if (!has_hair) return;
    const unsigned hairs = recomp_extra_costumes_hairs(c, side, group, 0u);
    const uint8_t final_col = (uint8_t)(hair < hairs ? hair : 0u);
    recomp_runtime.registers.eax = (recomp_runtime.registers.eax & ~0xffu) | final_col;
    confirm_preview_col = final_col;
    confirm_preview_char = (uint8_t)c;
    confirm_preview_group = (uint8_t)group;
}

/* sub_00122FA0 resolves the chosen column for the fight and then calls
   sub_0011E570(char, group, 0, side) to keep the Character Select confirm pose
   on column 0 (hiding classic held-button hairstyles). When the player picked
   a visible variant with Left/Right, keep the confirm pose on that variant
   (one-shot so a following COM/partner default pick is not affected). */
static void resolve_costume(void)
{
    const uint32_t caller = *recomp_memory_u32(recomp_runtime.registers.esp);
    const unsigned c = (uint8_t)kernel_arg(1u);
    const unsigned group = (uint8_t)kernel_arg(2u);
    const unsigned col = (uint8_t)kernel_arg(3u);
    /* Retail battle-mode callers pass original unfolded stock group indices:
       Kasumi Story's clone (0xc6f28: (5,2), 0xc7010: (5,3)), Default mirror
       fallbacks (0xc6c17, 0xc7010, 0xca129, 0xc78d8: (c,1)), Earn-mode unlock
       previews (0xc6fa5, 0xca1b9, 0xca217, 0xc7992, 0xc79fa) and Start-Tag
       random stock picks (0xc434a, 0xc43eb). */
    if (caller_uses_stock_costume(caller, c, group, col)) {
        uint8_t id = 0u;
        if (recomp_extra_costume_stock_id(c, group, col, &id) == 1) {
            kernel_return_caller_cleanup(id);
            return;
        }
    }
    if (confirm_preview_col != 0u &&
        c == confirm_preview_char &&
        group == confirm_preview_group &&
        col == 0u) {
        uint32_t *col_arg = recomp_memory_u32(recomp_runtime.registers.esp + 12u);
        const uint32_t saved = *col_arg;
        const uint8_t preview_col = confirm_preview_col;
        confirm_preview_col = 0u;
        confirm_preview_char = 0xffu;
        confirm_preview_group = 0xffu;
        *col_arg = (saved & ~0xffu) | preview_col;
        sub_0011E570();
        *col_arg = saved;
        return;
    }
    sub_0011E570();
}

/* select_state_apply_preset_picks passes column zero to select_set_slot_pick
   via 0x11fa95 or an inline width walk. The record still holds the actual
   pick. Show its color's base hairstyle, just like the confirm pose. */
static void set_slot_pick(void)
{
    if (session_online) {
        sub_0012E890();
        return;
    }
    const uint32_t caller = *recomp_memory_u32(recomp_runtime.registers.esp);
    uint32_t state;
    switch (caller) {
    case 0x0011fb64u: state = recomp_runtime.registers.edi; break;
    case 0x0011fe88u: state = recomp_runtime.registers.esi; break;
    default: sub_0012E890(); return;
    }
    const uint8_t slot = (uint8_t)kernel_arg(1u);
    const uint8_t c = (uint8_t)kernel_arg(2u);
    const CostumeRow *row = active_row(c);
    uint8_t group, col;
    if (state != 0u && slot < MAX_SIDES && row != NULL &&
        *recomp_memory(state + 0x12u, 1u) == c &&
        find_id_in_row(row, row->total_groups, (uint8_t)kernel_arg(3u), &group, &col) &&
        col == 0u && row->vis_var_count[group] > 1u) {
        const uint8_t v = variant_of_id(row, group, *recomp_memory(state + 0x13u, 1u));
        uint8_t preview;
        if (v != 0u && id_at_group_col(row, group, row->vis_vars[group][v].base, &preview)) {
            uint32_t *costume = recomp_memory_u32(recomp_runtime.registers.esp + 12u);
            const uint32_t saved = *costume;
            *costume = preview;
            sub_0012E890();
            *costume = saved;
            return;
        }
    }
    sub_0012E890();
}

static void apply_variant_preview(uint32_t menu, uint32_t state, unsigned side, uint8_t c,
    uint8_t group, const CostumeRow *row, uint8_t next_var, uint8_t hair, bool override_hair, bool play_sfx)
{
    const bool online_select = kernel_call_lifted(sub_00134550, NULL, 0u) != 0u;
    const uint8_t next_col = (uint8_t)(row->vis_vars[group][next_var].base + hair);
    selected_var[side] = next_var;
    preview_hair[side] = hair;
    preview_hair_override[side] = override_hair;

    const uint32_t pslot = kernel_call_lifted(sub_0011EFF0, &state, 1u) & 0xffu;
    *recomp_memory(PREVIEW_READY_BASE + (pslot << 5), 1u) = 0u;
    if (play_sfx) {
        const uint32_t sfx = SFX_CURSOR;
        kernel_call_lifted(sub_000FED70, &sfx, 1u);
    }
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
    if (side < MAX_SIDES) {
        const bool changed = char_before != last_char[side] || group_before != last_group[side];
        const CostumeRow *init_row = sync_row_for_side(char_before, side);
        uint8_t init_var;
        if (changed) {
            const bool switched = last_char[side] != 0xffu;
            last_char[side] = char_before;
            last_group[side] = group_before;
            if (switched) {
                preview_hair[side] = 0u;
                preview_hair_override[side] = false;
            }
            init_var = variant_of_id(init_row, group_before, *recomp_memory(state + 0x13u, 1u));
        } else {
            init_var = selected_var[side];
        }
        bool defer_confirm = false;
        if (init_row != NULL && group_before < init_row->total_groups && init_row->vis_var_count[group_before] > 1u) {
            if (init_var >= init_row->vis_var_count[group_before]) init_var = 0u;
            const RecompRegisters saved = recomp_runtime.registers;
            const uint64_t taken = confirmed_taken_variants_mask(state, char_before, group_before, init_row);
            uint8_t free_v = init_var;
            if (init_var < 64u && (taken & (1ULL << init_var)) != 0u &&
                first_free_variant(init_row->vis_var_count[group_before], taken, &free_v)) {
                const bool keep_override = !changed && preview_hair_override[side];
                const uint8_t old_hair = preview_hair[side];
                const uint8_t next_hair = (keep_override && old_hair < init_row->vis_vars[group_before][free_v].hairs)
                    ? old_hair : 0u;
                init_var = free_v;
                apply_variant_preview(menu, state, side, char_before, group_before, init_row, init_var,
                    next_hair, keep_override, false);
                defer_confirm = keep_override && next_hair != old_hair;
            }
            recomp_runtime.registers = saved;
        }
        selected_var[side] = init_var;
        if (defer_confirm) {
            kernel_return_caller_cleanup(1u);
            return;
        }
    }
    active_side = side < MAX_SIDES ? (uint8_t)side : 0xffu;
    active_state = state;
    confirm_preview_col = 0u;
    confirm_preview_char = 0xffu;
    confirm_preview_group = 0xffu;
    confirmed_this_tick = false;
    sub_00123E90();
    active_side = 0xffu;
    active_state = 0u;
    confirm_preview_col = 0u;
    confirm_preview_char = 0xffu;
    confirm_preview_group = 0xffu;

    if (side >= MAX_SIDES) return;
    const uint32_t open_after = *recomp_memory_u32(state + 0x38u);
    if (confirmed_this_tick || open_after == 0u || open_after != open_before) {
        selected_var[side] = 0u;
        preview_hair[side] = 0u;
        preview_hair_override[side] = false;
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
        preview_hair[side] = 0u;
        preview_hair_override[side] = false;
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
        const uint64_t taken = taken_variants_mask(state, c, group, row);
        unsigned next_var = cur;
        for (unsigned step = 1u; step < var_count; ++step) {
            const unsigned cand = right
                ? (cur + step) % var_count
                : (cur + var_count - step) % var_count;
            if (cand >= 64u || (taken & (1ULL << cand)) == 0u) {
                next_var = cand;
                break;
            }
        }
        if (next_var != cur)
            apply_variant_preview(menu, state, side, c, group, row, (uint8_t)next_var, 0u, false, true);
    }
    recomp_runtime.registers = saved;
}

/* file_queue_start_read(file_id, destination, size_out), cdecl. Both the
   queue pump and the blocking reader poll the returned slot. A loose file
   is already complete: poll and cancel both ignore indices outside 0..2.
   Keep sector rounding and the game's own file cache bookkeeping. */
void recomp_extra_costumes_start_read_with_fallback(RecompFunction fallback)
{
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
        (fallback != NULL ? fallback : sub_000D6F60)();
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
    bool ok = f != NULL;
    uint8_t bounce[16384];
    for (size_t done = 0u; ok && done < file->size;) {
        const size_t step = file->size - done < sizeof bounce ? file->size - done : sizeof bounce;
        const size_t got = fread(bounce, 1u, step, f);
        if (got == 0u) { ok = false; break; }
        /* Copy in user space so mprotect write-tracking faults instead of EFAULT. */
        memcpy(out + done, bounce, got);
        done += got;
    }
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

static void format_costume_entry_label(char *out, size_t size, unsigned group,
    unsigned variant, unsigned var_count, const char *orig_stem)
{
    if (orig_stem != NULL && orig_stem[0] != '\0')
        snprintf(out, size, "COS. %u  %s", group + 1u, orig_stem);
    else if (var_count > 1u)
        snprintf(out, size, "COS. %u (%u/%u)", group + 1u, variant + 1u, var_count);
    else
        snprintf(out, size, "COS. %u", group + 1u);
}

unsigned recomp_extra_costumes_list_entries(unsigned character, unsigned side,
    RecompCostumeEntry *out, unsigned cap)
{
    if (character >= CHARACTERS) return 0u;
    const RecompRegisters saved = recomp_runtime.registers;
    const uint32_t args[2] = { character, side };
    const unsigned unlocked = kernel_call_lifted(
        unlocked_base_fn != NULL ? unlocked_base_fn : sub_0011E410, args, 2u) & 0xffu;
    recomp_runtime.registers = saved;

    const RecompCostumeSource stock_source = character == CHRISTIE
        ? RECOMP_COSTUME_SOURCE_DOA3 : RECOMP_COSTUME_SOURCE_DOA2U;
    unsigned count = 0u;
    CostumeRow *row = active_row(character);
    if (row != NULL) {
        show_groups(character, unlocked);
        const unsigned groups = row->visible_active_groups;
        for (unsigned g = 0u; g < groups; ++g) {
            const unsigned vc = row->vis_var_count[g];
            bool previous_blue_maid = false;
            for (unsigned v = 0u; v < vc; ++v) {
                uint8_t raw_id = 0u;
                if (!id_at_group_col(row, g, row->vis_vars[g][v].base, &raw_id)) continue;
                RecompCostumeSource src = stock_source;
                const char *orig = NULL;
                if (raw_id >= FIRST_EXTRA) {
                    const unsigned idx = raw_id - FIRST_EXTRA;
                    src = idx < row->added
                        ? (RecompCostumeSource)row->extra_source[idx]
                        : RECOMP_COSTUME_SOURCE_UNKNOWN;
                    orig = idx < row->added ? row->extra_orig_stem[idx] : NULL;
                } else if (row->stock_rep_replaced[raw_id]) {
                    src = (RecompCostumeSource)row->stock_rep_source[raw_id];
                    orig = row->stock_rep_orig_stem[raw_id];
                }
                if (out != NULL && count < cap) {
                    RecompCostumeEntry *e = &out[count];
                    e->group = (uint8_t)g;
                    e->variant = (uint8_t)v;
                    e->raw_id = raw_id;
                    e->source = src;
                    /* Hitomi's two blue maid variants give identical front views. */
                    const bool hitomi_doa4 = character == 21u && src == RECOMP_COSTUME_SOURCE_DOA4 && orig != NULL;
                    e->shares_previous_tile = previous_blue_maid && hitomi_doa4 && strcmp(orig, "kor07") == 0;
                    previous_blue_maid = hitomi_doa4 && strcmp(orig, "kor06") == 0;
                    format_costume_entry_label(e->label, sizeof e->label, g, v, vc, orig);
                }
                ++count;
            }
        }
        return count;
    }

    const unsigned stock_groups = *recomp_memory(GROUP_COUNT + character, 1u);
    const unsigned stock_count = *recomp_memory(ID_COUNT + character, 1u);
    const uint32_t widths_addr = *recomp_memory_u32(WIDTHS + character * 4u);
    const uint32_t ids_addr = *recomp_memory_u32(IDS + character * 4u);
    if (stock_groups == 0u || stock_count == 0u || widths_addr == 0u || ids_addr == 0u) return 0u;
    const unsigned group_limit = unlocked < stock_groups ? unlocked : stock_groups;
    const uint8_t *widths = recomp_memory(widths_addr, stock_groups);
    const uint8_t *ids = recomp_memory(ids_addr, stock_count);
    unsigned at = 0u;
    for (unsigned g = 0u; g < group_limit && at < stock_count; ++g) {
        if (out != NULL && count < cap) {
            RecompCostumeEntry *e = &out[count];
            e->group = (uint8_t)g;
            e->variant = 0u;
            e->raw_id = ids[at];
            e->source = stock_source;
            e->shares_previous_tile = false;
            format_costume_entry_label(e->label, sizeof e->label, g, 0u, 1u, NULL);
        }
        ++count;
        at += widths[g];
    }
    return count;
}

uint8_t recomp_extra_costumes_selected_variant(unsigned side)
{
    return side < MAX_SIDES ? selected_var[side] : 0u;
}

unsigned recomp_extra_costumes_hairs(unsigned character, unsigned side, unsigned group, unsigned variant)
{
    const CostumeRow *row = side < MAX_SIDES ? sync_row_for_side(character, side) : active_row(character);
    if (row != NULL)
        return group < row->total_groups && variant < row->vis_var_count[group]
            ? row->vis_vars[group][variant].hairs : 0u;
    if (character >= CHARACTERS || variant != 0u || group >= *recomp_memory(GROUP_COUNT + character, 1u)) return 0u;
    const uint32_t widths = *recomp_memory_u32(WIDTHS + character * 4u);
    return widths != 0u ? *recomp_memory(widths + group, 1u) : 0u;
}

void recomp_extra_costumes_set_hair_override(unsigned side, int hair)
{
    if (side >= MAX_SIDES) return;
    if (hair < 0) {
        preview_hair[side] = 0u;
        preview_hair_override[side] = false;
        return;
    }
    preview_hair[side] = (uint8_t)(hair < 0xff ? hair : 0xff);
    preview_hair_override[side] = true;
}

bool recomp_extra_costumes_preview_entry(uint32_t menu, uint32_t state,
    unsigned group, unsigned variant, int hair, bool check_taken, bool play_sfx)
{
    if (state == 0u || hair < RECOMP_EXTRA_COSTUME_HAIR_NATIVE) return false;
    const uint8_t c = *recomp_memory(state + 0x12u, 1u);
    const uint8_t cursor = *recomp_memory(state + 0x14u, 1u);
    const unsigned side = *recomp_memory(state + 0x18u, 1u);
    if (c >= CHARACTERS || cursor >= 0x12u || side >= MAX_SIDES) return false;

    const bool override_hair = hair >= 0;
    const unsigned hair_col = override_hair ? (unsigned)hair : 0u;

    const RecompRegisters saved = recomp_runtime.registers;
    const CostumeRow *row = sync_row_for_side(c, side);
    if (row != NULL) {
        const unsigned active_groups = row->visible_active_groups;
        if (group >= active_groups || variant >= row->vis_var_count[group] ||
            hair_col >= row->vis_vars[group][variant].hairs) {
            recomp_runtime.registers = saved;
            return false;
        }
        if (check_taken) {
            const uint64_t taken = taken_variants_mask(state, c, group, row);
            if (variant < 64u && (taken & (1ULL << variant)) != 0u) {
                recomp_runtime.registers = saved;
                return false;
            }
        }
        *recomp_memory(state + cursor, 1u) = (uint8_t)group;
        last_char[side] = c;
        last_group[side] = (uint8_t)group;
        apply_variant_preview(menu, state, side, c, (uint8_t)group, row, (uint8_t)variant,
            (uint8_t)hair_col, override_hair, play_sfx);
        recomp_runtime.registers = saved;
        return true;
    }

    if (variant != 0u) {
        recomp_runtime.registers = saved;
        return false;
    }
    const uint32_t uargs[2] = { c, side };
    const unsigned unlocked = kernel_call_lifted(
        unlocked_base_fn != NULL ? unlocked_base_fn : sub_0011E410, uargs, 2u) & 0xffu;
    const unsigned stock_groups = *recomp_memory(GROUP_COUNT + c, 1u);
    const unsigned limit = unlocked < stock_groups ? unlocked : stock_groups;
    if (group >= limit || hair_col >= recomp_extra_costumes_hairs(c, side, group, variant)) {
        recomp_runtime.registers = saved;
        return false;
    }
    if (check_taken) {
        const uint32_t targ = group;
        recomp_runtime.registers.edi = state;
        const uint32_t taken = kernel_call_lifted(sub_00121300, &targ, 1u) & 0xffu;
        if (taken != 0u) {
            recomp_runtime.registers = saved;
            return false;
        }
    }
    *recomp_memory(state + cursor, 1u) = (uint8_t)group;
    last_char[side] = c;
    last_group[side] = (uint8_t)group;
    selected_var[side] = 0u;
    preview_hair[side] = (uint8_t)hair_col;
    preview_hair_override[side] = override_hair;
    const uint32_t pslot = kernel_call_lifted(sub_0011EFF0, &state, 1u) & 0xffu;
    *recomp_memory(PREVIEW_READY_BASE + (pslot << 5), 1u) = 0u;
    if (play_sfx) {
        const uint32_t sfx = SFX_CURSOR;
        kernel_call_lifted(sub_000FED70, &sfx, 1u);
    }
    const uint32_t resolve_args[2] = { state, hair_col };
    kernel_call_lifted(sub_001214B0, resolve_args, 2u);
    const uint32_t costume = (uint32_t)(int32_t)(int8_t)*recomp_memory(state + 0x13u, 1u);
    const uint32_t set_args[3] = { pslot, c, costume };
    kernel_call_lifted(sub_0012E890, set_args, 3u);
    const uint32_t load_args[3] = { pslot, 0u, state };
    kernel_call_lifted(sub_0011F1C0, load_args, 3u);
    *recomp_memory_u32(state + 0x28u) = 0u;
    recomp_runtime.registers = saved;
    return true;
}

/* fighter_slot_model_setup (slot, character, costume). A CAT's tag 10 turns two
   joints' matrices 30% toward the root's (fighter_bone_matrices_update, 0xeb880)
   and the fight's desync check reads those. A quarter of the stock outfits have
   it, so one standing in for an outfit goes without, on both machines, and a
   spectator or DOA TV viewer has what the fight has. */
static void model_setup(void)
{
    const unsigned slot = kernel_arg(1u) & 0xffu, c = kernel_arg(2u) & 0xffu, id = kernel_arg(3u) & 0xffu;
    sub_0005C240();
    if (slot < FIGHTER_SLOTS && c < CHARACTERS && id >= FIRST_EXTRA && id < FIRST_EXTRA + SLOTS &&
        (rows[c].owners[id - FIRST_EXTRA] != BOTH_OWN || rows[c].file[id - FIRST_EXTRA] == NO_FILE))
        *recomp_memory_u32(JOINT_BLENDS + slot * 4u) = rows[c].blends[id - FIRST_EXTRA];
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
    case COSTUMES_MATCH: return costumes_match;
    case COSTUME_TAKEN: return costume_group_taken;
    case APPLY_CURSOR: return apply_cursor_selection;
    case APPLY_COSTUME: return apply_costume_selection;
    case SET_SLOT_PICK: return set_slot_pick;
    case SELECT_COLUMN: return select_column;
    case CHOOSE_COSTUME: return costume_menu_tick;
    case START_READ: return start_read;
    case MODEL_SETUP: return model_setup;
    default: return NULL;
    }
}
