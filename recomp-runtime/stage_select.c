/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "stage_select.h"
#include "christie.h"
#include "overlay_stage_select.h"
#include "stage_select_voronoi.h"
#include "host_time.h"
#include "custom_stages.h"
#include "game_hud_text.h"
#include "kernel_abi.h"
#include "xbox_memory_layout.h"

#include <string.h>

/* Stage Select (issue #117). The game keeps 24-byte stage entries at 0x6e22b0:
   +0 Random flag, +1..3 the stage id per variant, +4 the name label, +8 and
   +0xc the 4:3 and wide thumbnails. 0x1354a0 lists a mode's entry numbers as
   byte rows at 0xdf5f10 and appends Random (entry 0x15); the extra row ends
   at 0xdf5f26, short of the next data the game uses (0xdf5f30). Rows are
   read only through 0x135410, 0x135510 and 0x135580, and a row's confirm runs
   through 0x1357f0. These replace all five to add Tengu's boss stage (id 18,
   the Miyama his story fights use) before Random. Tag and Team Battle use
   the same list as singles. Other data follows the table, so Miyama's
   entry lives in the reserved kernel page.
   Labels 61, 14 and 36 are the game's unused Miyama name and thumbnails.

   Up and Down on that row step its id through the ids that share the boss stage's
   data, because retail offers only 18 of them and its own hidden X, Y and Left
   trigger picks reach the others only from 64. 27 is left out (and X with it):
   it showed a black void in game. The same pair of presses steps The Aerial
   Gardens (15, day, and 1, night) and The Great Opera (10, on fire, and 11,
   calm) through their alternate stage ids, and steps The White Storm through its
   four combinations of storm (0x6fe9d0, the value its own X confirm sets) and
   the Koku An snowman it sometimes shows. The White Storm keeps one stage id, so
   its preview never reloads on a step; the step also sets stage 0's live storm
   flag (0x6fe9d8, which 0x1a3eb0 copies from 0x6fe9d0 at stage init) and its
   live object mode (0xe28658, which 0x1a9720 sets from 0x6ffa0c at stage init),
   letting the running preview show the snowing weather and the snowman. All
   four rows step offline and online: both fighters run 0x1357f0 in lockstep on
   0x1318e0, 0x293f00 packs White Storm's two-bit variant in bits 8..9 of the
   32-bit stage word sent to spectators (whose 0x132520 unpacks it through
   0x135580 and 0x12f360), and 0x1a3eb0 / 0x1a9720 apply the confirmed online
   choice instead of forcing clear / no-snowman when online_session_active. */
enum {
    STAGE_AERIAL_DAY = 15u,
    STAGE_AERIAL_NIGHT = 1u,
    STAGE_OPERA_FIRE = 10u,
    STAGE_OPERA_CALM = 11u,
    STAGE_WHITE_STORM = 0u,
    WHITE_STORM_STORM = 0x006fe9d0u, /* u32: 0 clear, 1 snowing */
    WHITE_STORM_LIVE = 0x006fe9d8u, /* u32: stage 0's active storm flag */
    WHITE_STORM_SNOWMAN_FORCE = 0x006ffa0cu, /* u32: stage 0 init mode, -1 random */
    WHITE_STORM_SNOWMAN_MODE = 0x00e28658u, /* u32: stage 0's active object mode */
    ONLINE_LOCAL_XUID_LO = 0x00f191f4u,
    ONLINE_LOCAL_XUID_HI = 0x00f191f8u,
    ONLINE_SESSION_PLAYER_COUNT = 0x00f099ecu,
    STAGE_ENTRIES = 0x006e22b0u,
    STAGE_ENTRY_SIZE = 0x18u,
    STAGE_MODES = 0x006e22a4u, /* per list: first entry, entry count */
    STAGE_ROW_COUNT = 0x006e22aau,
    STAGE_PAD_SLOTS = 0x006e2264u, /* per pad slot: its pad index at +0 */
    STAGE_ROWS = 0x00df5f10u,
    STAGE_CURSOR = 0x00df57c4u, /* the row Left and Right move */
    STAGE_CONFIRMING = 0x00df57ceu, /* u16, set once a row is confirmed */
    STAGE_SELECTION_RANDOM = 0x00df5812u, /* u8, set when Random is confirmed */
    ONLINE_RETRY_TIMEOUT_PREVIEW = 0x001331cbu, /* return addr of 0x12f360 in 0x1330e0 */
    STAGE_PAD_PRESSED = 0x0087d268u, /* per pad: pressed edges, 0x30 apart */
    STAGE_TAG_MATCH = 0x0087d49du,
    GAME_MODE = 0x00878392u,
    FRONTEND_SELECTED_MODE = 0x00df57b4u, /* u32, 0x12 for the online scenes */
    FRONTEND_ONLINE_MODE = 0x12u,
    ONLINE_SELECT_FLAG = 0x00f252a4u,
    STAGE_PAD_STRIDE = 0x30u,
    STAGE_PAD_UP = 0x00000001u,
    STAGE_PAD_STICK_UP = 0x00010000u,
    STAGE_PAD_DOWN = 0x00000002u,
    STAGE_PAD_STICK_DOWN = 0x00020000u,
    STAGE_PAD_X = 0x00000400u, /* the game's pick of 27 from 64 */
    STAGE_CURSOR_SFX = 0x23u,
    STAGE_LOAD_SLOT_DATA = 0x001364e0u,
    STAGE_REGULAR_LIST = 2u,
    STAGE_TAG_LIST = 1u,
    STAGE_RANDOM_ENTRY = 0x15u,
    MIYAMA_ENTRY = 0x16u,
    CUSTOM_STAGE_ENTRY_FIRST = 0x17u,
    CUSTOM_STAGE_MAX = 8u,
    STAGE_ROWS_MAX = 32u,
    MIYAMA_STAGE = 18u,
    STAGE_PREVIEW_LOADED = 0x00df5c67u, /* the stage id the preview last loaded */
    STAGE_PREVIEW_PENDING = 0x00df5c68u, /* 0xff once no load waits (stage_preview_ready, 0x12e710) */
    STAGE_PAD_Y = 0x00000800u, /* variant cycle in Shattered Glass layout */
    STAGE_STRIP_WIDGET = 0x00df5ec8u, /* retail horizontal strip object */
    STAGE_ONLINE_TIMER_ON = 0x00df5ce3u,
    STAGE_ONLINE_TIMER_EXPIRED = 0x00df5ce4u,
    STAGE_ONLINE_TIMER_TEAM = 0x00df5ce5u,
    STAGE_ONLINE_TIMER_FALLBACK = 0x00df5d0cu,
    STAGE_ONLINE_PLAYER_MAP = 0x008a56f4u,
    STAGE_FRAME_RATE = 0x0087af58u,
    AERIAL_ENTRY = 4u,
    OPERA_ENTRY = 9u,
};
#define MIYAMA_ENTRY_ADDRESS (XBOX_KERNEL_DATA_BASE + 0xc00u)
#define WHITE_STORM_VARIANT_ADDRESS (XBOX_KERNEL_DATA_BASE + 0xc40u)
#define WHITE_STORM_ONLINE_ACTIVE_ADDRESS (XBOX_KERNEL_DATA_BASE + 0xc41u)
#define AERIAL_ENTRY_ADDRESS (XBOX_KERNEL_DATA_BASE + 0xc50u)
#define OPERA_ENTRY_ADDRESS (XBOX_KERNEL_DATA_BASE + 0xc68u)
#define ONLINE_STAGE_MSG_ADDRESS (XBOX_KERNEL_DATA_BASE + 0xc80u)
/* 8 * 24 bytes (0xf20..0xfdf), clear of unlock_profile (0xd00..0xdff) and
   christie's tables/links (0xe00..0xf0b). */
#define CUSTOM_STAGE_ENTRY_BASE (XBOX_KERNEL_DATA_BASE + 0xf20u)
_Static_assert(CUSTOM_STAGE_ENTRY_BASE + CUSTOM_STAGE_MAX * STAGE_ENTRY_SIZE <=
    XBOX_KERNEL_DATA_BASE + XBOX_KERNEL_DATA_SIZE,
    "custom stage entries exceed the reserved kernel page");

/* Drawing a sprite, opening the grid, confirming on a row, committing a side's stage, playing a
   sound, stage 0's weather/snowman inits, and the 0x1354a0 grid's stage
   broadcast to the session's other players. */
extern void sub_00075A50(void);
extern void sub_000FED70(void);
extern void sub_0012F360(void);
extern void sub_001357A0(void);
extern void sub_001357F0(void);
extern void sub_001A3EB0(void);
extern void sub_001A9720(void);
extern void sub_00293F00(void);
extern void sub_00298F70(void);
extern void sub_0029F790(void);
extern void sub_002A2BE0(void);

extern void sub_0011B3F0(void);
extern void sub_0011B450(void);
extern void sub_0011B4B0(void);
extern void sub_0011B510(void);
extern void sub_0012A480(void);
extern void sub_0012C880(void);
extern void sub_00130CA0(void);
extern void sub_00130CC0(void);
extern void sub_00130CF0(void);
extern void sub_00293A40(void);

static RecompStageSelectStyle select_style;
static RecompStageVoronoiLayout cached_voronoi;

void recomp_stage_select_set_style(RecompStageSelectStyle style)
{
    select_style = style;
    if (style == RECOMP_STAGE_SELECT_CLASSIC) recomp_overlay_stage_select_clear();
}

/* One stage group (0x693370) holds these and 27 with identical descriptors. */
static const uint8_t MIYAMA_STAGES[4] = {MIYAMA_STAGE, 64u, 63u, 65u};
/* The two ids of each retail stage with a selectable alternate. */
static const uint8_t AERIAL_STAGES[2] = {STAGE_AERIAL_DAY, STAGE_AERIAL_NIGHT};
static const uint8_t OPERA_STAGES[2] = {STAGE_OPERA_FIRE, STAGE_OPERA_CALM};

static bool miyama_stage(uint8_t id)
{
    for (unsigned i = 0u; i < 4u; ++i) if (id == MIYAMA_STAGES[i]) return true;
    return false;
}

/* steps is 1 forward or the group size minus one (one back) */
static uint8_t stage_group_step(const uint8_t *ids, unsigned count, uint8_t id, unsigned steps)
{
    for (unsigned i = 0u; i < count; ++i)
        if (id == ids[i]) return ids[(i + steps) % count];
    return ids[0];
}

static uint8_t miyama_step_stage(uint8_t id, unsigned steps)
{
    return stage_group_step(MIYAMA_STAGES, 4u, id, steps);
}

/* The ids of this retail row's alt group, or NULL for a row with no alt. */
static const uint8_t *stage_alt_ids(uint8_t id, unsigned *count)
{
    if (id == STAGE_AERIAL_DAY || id == STAGE_AERIAL_NIGHT) {
        *count = 2u;
        return AERIAL_STAGES;
    }
    if (id == STAGE_OPERA_FIRE || id == STAGE_OPERA_CALM) {
        *count = 2u;
        return OPERA_STAGES;
    }
    return NULL;
}

static uint8_t guest_byte(uint32_t address) { return *recomp_memory(address, 1u); }

static bool stage_confirming(void)
{
    return (guest_byte(STAGE_CONFIRMING) | guest_byte(STAGE_CONFIRMING + 1u)) != 0u;
}

/* frontend_online_select_enabled (0xcfa20). Offline modes also set game mode
   5, so the mode alone does not mark a Live match. */
static bool frontend_online_select_enabled(void)
{
    return *recomp_memory_u32(FRONTEND_SELECTED_MODE) == FRONTEND_ONLINE_MODE &&
        guest_byte(ONLINE_SELECT_FLAG) != 0u;
}

/* The storm and snowman choices are flags, not stage ids, so they persist in
   the kernel page like Miyama's entry: bit 0 is snowing, bit 1 is the snowman.
   Stage 0's preview does not reload for the same id, so apply them to its live
   flags directly. Only a confirmed offline pick may force the next stage
   load, since backing out of a preview need not visit another row. */
static void white_storm_apply(bool confirmed)
{
    uint8_t *variant = recomp_memory(WHITE_STORM_VARIANT_ADDRESS, 1u);
    if (*variant > 3u) *variant = 0u;
    const uint32_t storm = (*variant & 1u) != 0u;
    const uint32_t snowman = (*variant & 2u) != 0u ? 1u : 0u;
    *recomp_memory_u32(WHITE_STORM_STORM) = storm;
    *recomp_memory_u32(WHITE_STORM_LIVE) = storm;
    if (confirmed) *recomp_memory_u32(WHITE_STORM_SNOWMAN_FORCE) = snowman;
    *recomp_memory_u32(WHITE_STORM_SNOWMAN_MODE) = snowman;
}

/* steps is 1 forward or 3 back through the four combinations. */
static void white_storm_step(unsigned steps)
{
    uint8_t *variant = recomp_memory(WHITE_STORM_VARIANT_ADDRESS, 1u);
    if (*variant > 3u) *variant = 0u;
    *variant = (uint8_t)((*variant + steps) & 3u);
}

/* Keep the alt rows' ids in the kernel page, which rollback restores, instead
   of writing the game's stage table. Online rows start from the retail ids, not
   the variant this peer left saved offline, so both peers' rows match. */
static void stage_alt_entry_init(uint8_t entry, uint32_t address, bool keep_saved)
{
    uint8_t *dst = recomp_memory(address, STAGE_ENTRY_SIZE);
    const uint8_t saved = keep_saved ? dst[1] : 0u;
    memcpy(dst, recomp_memory(STAGE_ENTRIES + entry * STAGE_ENTRY_SIZE, STAGE_ENTRY_SIZE), STAGE_ENTRY_SIZE);
    unsigned count = 0u;
    const uint8_t *ids = stage_alt_ids(dst[1], &count);
    for (unsigned i = 0u; ids != NULL && i < count; ++i)
        if (saved == ids[i]) dst[1] = dst[2] = dst[3] = saved;
}

/* True once the copy holds this row's variant ids; a zeroed copy does not. */
static bool stage_alt_entry_seeded(uint8_t entry, uint32_t address)
{
    const uint8_t *copy = recomp_memory(address, STAGE_ENTRY_SIZE);
    if (copy[1] != copy[2] || copy[1] != copy[3]) return false;
    unsigned count = 0u;
    const uint8_t *ids = stage_alt_ids(guest_byte(STAGE_ENTRIES + entry * STAGE_ENTRY_SIZE + 1u), &count);
    for (unsigned i = 0u; ids != NULL && i < count; ++i)
        if (copy[1] == ids[i]) return true;
    return false;
}

/* Seed the copy on first use, so a lookup before the grid opens (a remembered
   stage restored at boot) reads the retail row instead of a zeroed one. */
static uint32_t stage_alt_entry(uint8_t entry)
{
    const uint32_t address = entry == AERIAL_ENTRY ? AERIAL_ENTRY_ADDRESS : OPERA_ENTRY_ADDRESS;
    if (!stage_alt_entry_seeded(entry, address)) stage_alt_entry_init(entry, address, !frontend_online_select_enabled());
    return address;
}

static uint32_t stage_entry(uint8_t entry)
{
    if (entry == MIYAMA_ENTRY) return MIYAMA_ENTRY_ADDRESS;
    if (entry == AERIAL_ENTRY || entry == OPERA_ENTRY) return stage_alt_entry(entry);
    if (entry >= CUSTOM_STAGE_ENTRY_FIRST && entry < CUSTOM_STAGE_ENTRY_FIRST + CUSTOM_STAGE_MAX)
        return CUSTOM_STAGE_ENTRY_BASE + (uint32_t)(entry - CUSTOM_STAGE_ENTRY_FIRST) * STAGE_ENTRY_SIZE;
    return STAGE_ENTRIES + entry * STAGE_ENTRY_SIZE;
}

static bool stage_is_tag_or_team(void)
{
    return guest_byte(STAGE_TAG_MATCH) != 0u || guest_byte(GAME_MODE) == 8u;
}

static bool custom_stage_visible(bool tag_list, uint8_t id)
{
    return !tag_list || recomp_custom_stage_tag_allowed(id);
}

/* 0x1357a0 asks for list 1 in Tag and Team Battle, 2 otherwise. The
   cursor and Remember Picks must use the expanded list before it is built. */
static uint8_t stage_random_row(void)
{
    uint8_t row = (uint8_t)(guest_byte(STAGE_MODES + STAGE_REGULAR_LIST * 2u + 1u) + 1u);
    const bool tag_list = stage_is_tag_or_team();
    const unsigned custom_count = recomp_custom_stages_count();
    for (unsigned i = 0u; i < custom_count && i < CUSTOM_STAGE_MAX; ++i) {
        const uint8_t id = recomp_custom_stage_id(i);
        if (id == 0xffu || !custom_stage_visible(tag_list, id) || row >= STAGE_ROWS_MAX - 1u) continue;
        ++row;
    }
    return row;
}

uint8_t recomp_stage_select_row_for_stage(uint8_t stage)
{
    const uint32_t list = STAGE_REGULAR_LIST;
    const uint8_t first = guest_byte(STAGE_MODES + list * 2u);
    const uint8_t count = guest_byte(STAGE_MODES + list * 2u + 1u);
    for (uint8_t row = 0u; row < count; ++row) {
        const uint32_t entry = stage_entry((uint8_t)(first + row));
        for (uint32_t variant = 1u; variant <= 3u; ++variant)
            if (guest_byte(entry + variant) == stage) return row;
        /* An alt row's copy starts on the retail id, so a remembered other
           variant is matched through the row's group. */
        unsigned alt_count = 0u;
        const uint8_t *alt = stage_alt_ids(guest_byte(entry + 1u), &alt_count);
        for (unsigned i = 0u; alt != NULL && i < alt_count; ++i)
            if (alt[i] == stage) return row;
    }
    if (miyama_stage(stage))
        return count; /* build_rows puts Miyama after the regular entries */
    uint8_t next_row = (uint8_t)(count + 1u);
    const bool tag_list = stage_is_tag_or_team();
    const unsigned custom_count = recomp_custom_stages_count();
    for (unsigned i = 0u; i < custom_count && i < CUSTOM_STAGE_MAX; ++i) {
        const uint8_t id = recomp_custom_stage_id(i);
        if (id == 0xffu || !custom_stage_visible(tag_list, id) || next_row >= STAGE_ROWS_MAX - 1u) continue;
        if (id == stage) return next_row;
        ++next_row;
    }
    return 0xffu;
}

void recomp_stage_select_show_stage(uint8_t stage)
{
    if (miyama_stage(stage)) {
        uint8_t *miyama = recomp_memory(MIYAMA_ENTRY_ADDRESS, STAGE_ENTRY_SIZE);
        miyama[1] = miyama[2] = miyama[3] = stage;
        return;
    }
    /* An alt row's variant, which stage_select_build_rows keeps offline. */
    unsigned count = 0u;
    const uint8_t *ids = stage_alt_ids(stage, &count);
    if (ids != AERIAL_STAGES && ids != OPERA_STAGES) return; /* only these two rows have copies */
    const uint8_t entry = ids == AERIAL_STAGES ? AERIAL_ENTRY : OPERA_ENTRY;
    uint8_t *alt = recomp_memory(stage_alt_entry(entry), STAGE_ENTRY_SIZE);
    alt[1] = alt[2] = alt[3] = stage;
}

static RecompStageOpenHook open_hook;
static RecompStageConfirmHook confirm_hook;
static RecompStageVariantHook variant_hook;

void recomp_stage_select_set_open_hook(RecompStageOpenHook hook)
{
    open_hook = hook;
}

void recomp_stage_select_set_confirm_hook(RecompStageConfirmHook hook)
{
    confirm_hook = hook;
}

void recomp_stage_select_set_variant_hook(RecompStageVariantHook hook)
{
    variant_hook = hook;
}

static uint8_t stage_row_entry(uint32_t row);

static uint8_t read_alt_stage_readonly(uint8_t entry, uint32_t address)
{
    if (stage_alt_entry_seeded(entry, address)) return guest_byte(address + 1u);
    return guest_byte(STAGE_ENTRIES + entry * STAGE_ENTRY_SIZE + 1u);
}

bool recomp_stage_select_current_variant(RecompStageVariantState *out)
{
    RecompStageVariantState state;
    memset(&state, 0, sizeof state);
    if (out != NULL) *out = state;
    if (guest_byte(STAGE_ROW_COUNT) == 0u) return false;
    const uint8_t row_entry = stage_row_entry(guest_byte(STAGE_CURSOR));
    if (row_entry == STAGE_RANDOM_ENTRY || row_entry >= CUSTOM_STAGE_ENTRY_FIRST) return false;
    const bool online = frontend_online_select_enabled();
    const bool confirming = stage_confirming();
    if (row_entry == MIYAMA_ENTRY) {
        const uint8_t id = guest_byte(MIYAMA_ENTRY_ADDRESS + 1u);
        uint8_t idx = 0u;
        for (uint8_t i = 0u; i < 4u; ++i) {
            if (id == MIYAMA_STAGES[i]) {
                idx = i;
                break;
            }
        }
        state.kind = RECOMP_STAGE_VARIANT_MIYAMA;
        state.index = idx;
        state.count = 4u;
        state.stage_id = MIYAMA_STAGES[idx];
        state.online = online;
        state.confirming = confirming;
        if (out != NULL) *out = state;
        return true;
    }
    if (row_entry == AERIAL_ENTRY) {
        const uint8_t id = read_alt_stage_readonly(AERIAL_ENTRY, AERIAL_ENTRY_ADDRESS);
        const uint8_t idx = id == STAGE_AERIAL_NIGHT ? 1u : 0u;
        state.kind = RECOMP_STAGE_VARIANT_AERIAL_GARDENS;
        state.index = idx;
        state.count = 2u;
        state.stage_id = AERIAL_STAGES[idx];
        state.online = online;
        state.confirming = confirming;
        if (out != NULL) *out = state;
        return true;
    }
    if (row_entry == OPERA_ENTRY) {
        const uint8_t id = read_alt_stage_readonly(OPERA_ENTRY, OPERA_ENTRY_ADDRESS);
        const uint8_t idx = id == STAGE_OPERA_CALM ? 1u : 0u;
        state.kind = RECOMP_STAGE_VARIANT_GREAT_OPERA;
        state.index = idx;
        state.count = 2u;
        state.stage_id = OPERA_STAGES[idx];
        state.online = online;
        state.confirming = confirming;
        if (out != NULL) *out = state;
        return true;
    }
    const uint8_t retail_id = guest_byte(STAGE_ENTRIES + row_entry * STAGE_ENTRY_SIZE + 1u);
    if (retail_id == STAGE_WHITE_STORM) {
        uint8_t variant = guest_byte(WHITE_STORM_VARIANT_ADDRESS);
        if (variant > 3u) variant = 0u;
        state.kind = RECOMP_STAGE_VARIANT_WHITE_STORM;
        state.index = variant;
        state.count = 4u;
        state.stage_id = STAGE_WHITE_STORM;
        state.online = online;
        state.confirming = confirming;
        if (out != NULL) *out = state;
        return true;
    }
    return false;
}

static void notify_variant(bool force_confirming)
{
    if (variant_hook == NULL) return;
    RecompStageVariantState state;
    if (recomp_stage_select_current_variant(&state)) {
        if (force_confirming) state.confirming = true;
        variant_hook(&state);
    } else {
        variant_hook(NULL);
    }
}

static uint8_t stage_row_entry(uint32_t row)
{
    const uint32_t count = guest_byte(STAGE_ROW_COUNT);
    return guest_byte(STAGE_ROWS + (row < count ? row : count - 1u));
}

static void init_stage_entry(uint32_t address, uint8_t id, uint8_t thumbnail)
{
    uint8_t *dst = recomp_memory(address, STAGE_ENTRY_SIZE);
    memcpy(dst, recomp_memory(STAGE_ENTRIES, STAGE_ENTRY_SIZE), STAGE_ENTRY_SIZE);
    dst[1] = dst[2] = dst[3] = id;
    const uint16_t labels[3] = {61u, 14u, 36u};
    for (unsigned i = 0u; i < 3u; ++i) memcpy(dst + 4u + i * 4u, &labels[i], 2u);
    for (uint32_t entry = STAGE_ENTRIES; entry < STAGE_ENTRIES + STAGE_RANDOM_ENTRY * STAGE_ENTRY_SIZE;
         entry += STAGE_ENTRY_SIZE)
        if (guest_byte(entry + 1u) == thumbnail) memcpy(dst + 8u, recomp_memory(entry + 8u, 8u), 8u);
    uint32_t custom_normal = 0u, custom_wide = 0u;
    if (recomp_custom_stage_thumb_sprites(id, &custom_normal, &custom_wide)) {
        memcpy(dst + 8u, &custom_normal, 4u);
        memcpy(dst + 12u, &custom_wide, 4u);
    }
}

static void stage_select_build_rows(void)
{
    const uint32_t requested = kernel_arg(1u);
    const uint32_t list = requested == STAGE_TAG_LIST ? STAGE_REGULAR_LIST : requested;
    const bool tag_list = requested == STAGE_TAG_LIST || stage_is_tag_or_team();
    const uint8_t first = guest_byte(STAGE_MODES + list * 2u);
    const uint8_t count = guest_byte(STAGE_MODES + list * 2u + 1u);
    const bool online = frontend_online_select_enabled();
    stage_alt_entry_init(AERIAL_ENTRY, AERIAL_ENTRY_ADDRESS, !online);
    stage_alt_entry_init(OPERA_ENTRY, OPERA_ENTRY_ADDRESS, !online);
    if (online) {
        *recomp_memory(WHITE_STORM_VARIANT_ADDRESS, 1u) = 0u;
        *recomp_memory(WHITE_STORM_ONLINE_ACTIVE_ADDRESS, 1u) = 0u;
    }
    uint8_t *rows = recomp_memory(STAGE_ROWS, STAGE_ROWS_MAX);
    uint8_t row = 0u;
    for (; row < count; ++row) rows[row] = (uint8_t)(first + row);
    if (list == STAGE_REGULAR_LIST) {
        const uint8_t selected = guest_byte(MIYAMA_ENTRY_ADDRESS + 1u);
        init_stage_entry(MIYAMA_ENTRY_ADDRESS, miyama_stage(selected) ? selected : MIYAMA_STAGE, MIYAMA_STAGE);
        rows[row++] = MIYAMA_ENTRY;
        const unsigned custom_count = recomp_custom_stages_count();
        for (unsigned i = 0u; i < custom_count && i < CUSTOM_STAGE_MAX; ++i) {
            const uint8_t id = recomp_custom_stage_id(i);
            if (id == 0xffu || !custom_stage_visible(tag_list, id) || row >= STAGE_ROWS_MAX - 1u) continue;
            init_stage_entry(CUSTOM_STAGE_ENTRY_BASE + i * STAGE_ENTRY_SIZE, id, recomp_custom_stage_thumbnail(id));
            rows[row++] = (uint8_t)(CUSTOM_STAGE_ENTRY_FIRST + i);
        }
    }
    rows[row] = STAGE_RANDOM_ENTRY;
    *recomp_memory(STAGE_ROW_COUNT, 1u) = (uint8_t)(row + 1u);
    kernel_return(0u, row + 1u);
}

static void stage_select_row_entry(void)
{
    const uint8_t row = *recomp_memory(recomp_runtime.registers.esp + 4u, 1u);
    kernel_return(0u, stage_entry(stage_row_entry(row)));
}

static void stage_select_row_stage(void)
{
    const int8_t row = (int8_t)*recomp_memory(recomp_runtime.registers.esp + 4u, 1u);
    uint8_t variant = *recomp_memory(recomp_runtime.registers.esp + 8u, 1u);
    /* The callers read a row's variant from the bytes at 0xdf5698. The costumes that player 1 last picked, one per place
       in the character grid, follow at 0xdf56b0, so from row 24 on they pass a costume. Those rows, custom stages and
       Random, have one id for all variants. */
    if (variant > 2u) variant = 0u;
    kernel_return(0u, guest_byte(stage_entry(stage_row_entry(row < 0 ? 0u : (uint32_t)row)) + 1u + variant));
}

static void stage_broadcast_stage_id_word(uint32_t stage_word)
{
    /* Retail 0x293f00 truncates its argument to a byte (MOVZX EDX, byte ptr).
       Delegate directly when bits 8..31 are clear; when White Storm carries a
       non-zero variant in bits 8..9, send the same 13-byte msg08 subtype 0xc
       record via sub_002A2BE0 so spectators receive the full 32-bit word. */
    if ((stage_word & ~0xffu) == 0u) {
        kernel_call_lifted(sub_00293F00, &stage_word, 1u);
        return;
    }
    const uint32_t count = *recomp_memory_u32(ONLINE_SESSION_PLAYER_COUNT);
    if (count <= 2u) return;
    uint8_t *msg = recomp_memory(ONLINE_STAGE_MSG_ADDRESS, 13u);
    msg[0] = 0x0cu;
    const uint32_t xuid_lo = *recomp_memory_u32(ONLINE_LOCAL_XUID_LO);
    const uint32_t xuid_hi = *recomp_memory_u32(ONLINE_LOCAL_XUID_HI);
    memcpy(msg + 1u, &xuid_lo, 4u);
    memcpy(msg + 5u, &xuid_hi, 4u);
    memcpy(msg + 9u, &stage_word, 4u);
    for (uint32_t slot = 2u; slot < count; ++slot) {
        const uint32_t args[2] = {ONLINE_STAGE_MSG_ADDRESS, slot};
        kernel_call_lifted(sub_002A2BE0, args, 2u);
    }
}

static void stage_select_broadcast_stage_id(void)
{
    uint32_t stage = *recomp_memory(recomp_runtime.registers.esp + 4u, 1u);
    if (stage == STAGE_WHITE_STORM) {
        const uint8_t variant = guest_byte(WHITE_STORM_VARIANT_ADDRESS);
        if (variant <= 3u) stage |= ((uint32_t)variant << 8);
    }
    stage_broadcast_stage_id_word(stage);
    kernel_return(0u, 0u);
}

static void stage_select_find_stage(void)
{
    const uint32_t raw_stage = *recomp_memory_u32(recomp_runtime.registers.esp + 4u);
    const uint8_t stage = (uint8_t)(raw_stage & 0xffu);
    const uint32_t variant_out = *recomp_memory_u32(recomp_runtime.registers.esp + 8u);
    if (frontend_online_select_enabled()) {
        if (stage == STAGE_WHITE_STORM) {
            const uint8_t ws_variant = (uint8_t)((raw_stage >> 8) & 3u);
            *recomp_memory(WHITE_STORM_VARIANT_ADDRESS, 1u) = ws_variant;
            *recomp_memory(WHITE_STORM_ONLINE_ACTIVE_ADDRESS, 1u) = 1u;
            white_storm_apply(true);
        } else {
            *recomp_memory(WHITE_STORM_ONLINE_ACTIVE_ADDRESS, 1u) = 0u;
        }
    }
    const uint32_t count = guest_byte(STAGE_ROW_COUNT);
    for (uint32_t row = 0u; row < count; ++row) {
        const uint32_t entry = stage_entry(guest_byte(STAGE_ROWS + row));
        if (entry == MIYAMA_ENTRY_ADDRESS && miyama_stage(stage)) {
            /* A spectator's scene passes the id player 1 sent; it picks that variant again. */
            uint8_t *miyama = recomp_memory(entry, STAGE_ENTRY_SIZE);
            miyama[1] = miyama[2] = miyama[3] = stage;
            *recomp_memory(variant_out, 1u) = 1u;
            kernel_return(0u, row);
            return;
        }
        unsigned alt_count = 0u;
        const uint8_t *alt_ids = stage_alt_ids(guest_byte(entry + 1u), &alt_count);
        for (unsigned i = 0u; alt_ids != NULL && i < alt_count; ++i) {
            if (alt_ids[i] != stage) continue;
            uint8_t *alt = recomp_memory(entry, STAGE_ENTRY_SIZE);
            alt[1] = alt[2] = alt[3] = stage;
            *recomp_memory(variant_out, 1u) = 1u;
            kernel_return(0u, row);
            return;
        }
        for (uint32_t step = 1u; step <= 3u; ++step) {
            const uint8_t variant = (uint8_t)(step % 3u); /* the game tries 1, 2, then 0 */
            const uint8_t id = guest_byte(entry + 1u + variant);
            if (id < 0x80u && id == stage) { /* Random's 0xff never matches */
                *recomp_memory(variant_out, 1u) = variant;
                kernel_return(0u, row);
                return;
            }
        }
    }
    *recomp_memory(variant_out, 1u) = 0u;
    kernel_return(0u, 0u);
}

/* stage_select_open_grid (0x1357a0): every mode opens here with row 2. Start
   on Random unless Remember Picks overrides it offline, and clear any stale
   Random-confirm flag from an earlier match. */
static void stage_select_open_grid(void)
{
    *recomp_memory(STAGE_SELECTION_RANDOM, 1u) = 0u;
    *recomp_memory_u32(WHITE_STORM_SNOWMAN_FORCE) = 0xffffffffu;
    *recomp_memory(WHITE_STORM_ONLINE_ACTIVE_ADDRESS, 1u) = 0u;
    if (frontend_online_select_enabled())
        *recomp_memory(WHITE_STORM_VARIANT_ADDRESS, 1u) = 0u;
    if (variant_hook != NULL) variant_hook(NULL);
    uint32_t row = stage_random_row();
    if (open_hook != NULL) row = open_hook((uint8_t)row);
    kernel_return(0u, kernel_call_lifted(sub_001357A0, &row, 1u));
}

/* stage_preview_request (0x12f360, cdecl enable, stage, callback, slot): the
   interactive enters (0x139660, 0x131720, 0x132fd0) and the online retry
   timeout (0x1330e0) pass stage_select_row_stage directly here. When the row
   is Random (0xff) and both stage slots are occupied, retail queues 0xff for
   stage_preview_task (0x12eb70), wedging it on stage_find_slot(0xff). Skip
   0xff loads, and mark Random confirmed only on the online retry timeout
   (which unlike 0x1318e0 forgets 0xdf5812). Match its return address, not
   0xdf57ce: a second player's interactive enter still runs once the first
   side confirms. Also mask off White Storm's packed variant bits before
   forwarding to sub_0012F360, which passes the 32-bit word to stage_find_slot. */
static void stage_preview_request(void)
{
    const uint32_t from = *recomp_memory_u32(recomp_runtime.registers.esp);
    const uint32_t enable = *recomp_memory_u32(recomp_runtime.registers.esp + 4u);
    const uint32_t raw_stage = *recomp_memory_u32(recomp_runtime.registers.esp + 8u);
    const uint8_t stage = (uint8_t)(raw_stage & 0xffu);
    if (enable != 0u && stage == 0xffu) {
        if (from == ONLINE_RETRY_TIMEOUT_PREVIEW) *recomp_memory(STAGE_SELECTION_RANDOM, 1u) = 1u;
        kernel_return(0u, 0u);
        return;
    }
    if (enable != 0u && stage == STAGE_WHITE_STORM && (raw_stage >> 8) != 0u)
        *recomp_memory_u32(recomp_runtime.registers.esp + 8u) = STAGE_WHITE_STORM;
    sub_0012F360();
}

/* Random has no stage to load, so while the cursor rests on it the scene behind
   tours the whole list from a random stage, by the request a cursor move makes.
   It is only a backdrop: confirming Random draws its own stage and waits for it
   (0x135700). Offline only, as online both sides load what the cursor shows. */
enum { TOUR_LAND_FRAMES = 20, TOUR_STAGE_FRAMES = 300, TOUR_STEP = 11 /* rows; prime to 23..31, the rows with custom stages */ };
static bool tour_off;
static unsigned tour_wait;
static uint32_t tour_row;

void recomp_stage_select_set_online(bool online)
{
    tour_off = online;
}

static void stage_random_tour(bool resting)
{
    if (!resting) {
        tour_wait = TOUR_LAND_FRAMES; /* scrolling past Random loads nothing */
        return;
    }
    if (guest_byte(STAGE_PREVIEW_PENDING) != 0xffu) return; /* still loading */
    const uint8_t loaded = guest_byte(STAGE_PREVIEW_LOADED);
    if (loaded != 0xffu && tour_wait > 0u) {
        --tour_wait;
        return;
    }
    const uint32_t count = guest_byte(STAGE_ROW_COUNT);
    if (loaded == 0xffu) tour_row = (uint32_t)recomp_host_monotonic_ms_u64(); /* the screen just opened */
    for (uint32_t i = 0u; i < count; ++i) {
        tour_row = (tour_row % count + TOUR_STEP) % count;
        const uint8_t id = guest_byte(stage_entry(guest_byte(STAGE_ROWS + tour_row)) + 1u);
        if (id == 0xffu || id == loaded) continue;
        const uint32_t request[4] = {1u, id, STAGE_LOAD_SLOT_DATA, 0xffffffffu};
        kernel_call_lifted(sub_0012F360, request, 4u);
        tour_wait = TOUR_STAGE_FRAMES;
        return;
    }
}

/* 0x1357f0 (pad slot): Up/Down steps Miyama (18, 64, 63, 65), The Aerial
   Gardens (15/1), The Great Opera (10/11), and The White Storm (4 storm +
   snowman combinations) both offline and online, reloading the preview and
   broadcasting to spectators online. Both fighters run 0x1357f0 in lockstep
   during online Stage Select (0x1318e0) with identical pad edges at 0x87d268. */
static void stage_select_confirm_input(void)
{
    const uint32_t pad_slot = *recomp_memory_u32(recomp_runtime.registers.esp + 4u);
    const uint32_t entry = stage_entry(stage_row_entry(guest_byte(STAGE_CURSOR)));
    const uint8_t shown = guest_byte(entry + 1u);
    const bool white_storm = shown == STAGE_WHITE_STORM;
    const bool online = frontend_online_select_enabled();
    const uint8_t pad = guest_byte(STAGE_PAD_SLOTS + pad_slot * 8u);
    const uint32_t pressed = *recomp_memory_u32(STAGE_PAD_PRESSED + pad * STAGE_PAD_STRIDE);
    /* X stays the game's own storm pick; A and Start keep the Up/Down choice. */
    const bool white_storm_x = white_storm && (pressed & STAGE_PAD_X) != 0u;
    /* A second player's grid still runs after the first confirms; keep the chosen id. */
    const bool confirming = stage_confirming();
    stage_random_tour(shown == 0xffu && !confirming && !online && !tour_off);
    if (!white_storm || !confirming) {
        *recomp_memory_u32(WHITE_STORM_SNOWMAN_FORCE) = 0xffffffffu;
        if (!white_storm && !confirming)
            *recomp_memory(WHITE_STORM_ONLINE_ACTIVE_ADDRESS, 1u) = 0u;
    }
    /* Offline only, since both sides run each other's pad online: Shattered
       Glass moves on Up and Down, so Y steps the variant and X jumps to Random. */
    const bool shattered = select_style == RECOMP_STAGE_SELECT_SHATTERED && !online;
    if (shattered && !confirming && (pressed & STAGE_PAD_X) != 0u) {
        const uint8_t random_row = stage_random_row();
        if (guest_byte(STAGE_CURSOR) != random_row) {
            *recomp_memory(STAGE_CURSOR, 1u) = random_row;
            const uint32_t sfx = STAGE_CURSOR_SFX;
            kernel_call_lifted(sub_000FED70, &sfx, 1u);
        }
        notify_variant(false);
        kernel_return(0u, 0u);
        return;
    }
    const bool up = (pressed & (shattered ? STAGE_PAD_Y : STAGE_PAD_UP | STAGE_PAD_STICK_UP)) != 0u;
    const bool down = !shattered && (pressed & (STAGE_PAD_DOWN | STAGE_PAD_STICK_DOWN)) != 0u;
    if (!confirming && (up || down)) {
        unsigned count = 0u;
        const uint8_t *ids = stage_alt_ids(shown, &count);
        uint8_t id = shown;
        bool handled = true;
        if (entry == MIYAMA_ENTRY_ADDRESS) id = miyama_step_stage(shown, up ? 1u : 3u);
        else if (ids != NULL) id = stage_group_step(ids, count, shown, up ? 1u : count - 1u);
        else if (white_storm) white_storm_step(up ? 1u : 3u);
        else handled = false;
        if (handled) {
            if (ids != NULL) {
                uint8_t *alt = recomp_memory(entry, STAGE_ENTRY_SIZE);
                alt[1] = alt[2] = alt[3] = id;
            } else if (entry == MIYAMA_ENTRY_ADDRESS) {
                uint8_t *miyama = recomp_memory(entry, STAGE_ENTRY_SIZE);
                miyama[1] = miyama[2] = miyama[3] = id;
            }
            const uint32_t sfx = STAGE_CURSOR_SFX;
            const uint32_t commit[4] = {1u, id, STAGE_LOAD_SLOT_DATA, 0xffffffffu};
            kernel_call_lifted(sub_000FED70, &sfx, 1u);
            kernel_call_lifted(sub_0012F360, commit, 4u);
            if (white_storm) white_storm_apply(false);
            if (online && kernel_call_lifted(sub_00298F70, NULL, 0u) != 0xffffffffu) {
                uint32_t stage_word = id;
                if (white_storm) {
                    const uint8_t v = guest_byte(WHITE_STORM_VARIANT_ADDRESS);
                    if (v <= 3u) stage_word |= ((uint32_t)v << 8);
                }
                stage_broadcast_stage_id_word(stage_word);
            }
            notify_variant(false);
            kernel_return(0u, 0u);
            return;
        }
    }
    if (entry == MIYAMA_ENTRY_ADDRESS && (pressed & (shattered ? STAGE_PAD_X | STAGE_PAD_Y : STAGE_PAD_X)) != 0u) {
        notify_variant(false);
        kernel_return(0u, 0u);
        return;
    }
    const uint32_t confirmed = kernel_call_lifted(sub_001357F0, &pad_slot, 1u);
    /* Keep the kernel-page copy in sync when retail X-confirm picks Aerial
       Night (1) or Great Opera Calm (11), so HUD and spectator broadcast agree. */
    if (confirmed != 0u && (pressed & STAGE_PAD_X) != 0u) {
        if (entry == AERIAL_ENTRY_ADDRESS && shown == STAGE_AERIAL_DAY) {
            uint8_t *alt = recomp_memory(entry, STAGE_ENTRY_SIZE);
            alt[1] = alt[2] = alt[3] = STAGE_AERIAL_NIGHT;
        } else if (entry == OPERA_ENTRY_ADDRESS && shown == STAGE_OPERA_FIRE) {
            uint8_t *alt = recomp_memory(entry, STAGE_ENTRY_SIZE);
            alt[1] = alt[2] = alt[3] = STAGE_OPERA_CALM;
        }
    }
    /* The game's White Storm confirm sets the storm flag from A/Start or X; keep
       the row's Up/Down choice for A/Start, and make X's snowing pick the choice. */
    if (white_storm && white_storm_x && confirmed != 0u)
        *recomp_memory(WHITE_STORM_VARIANT_ADDRESS, 1u) = 1u;
    if (white_storm) {
        white_storm_apply(confirmed != 0u || confirming);
        if (online && (confirmed != 0u || confirming)) {
            *recomp_memory(WHITE_STORM_ONLINE_ACTIVE_ADDRESS, 1u) = 1u;
            if (white_storm_x && confirmed != 0u &&
                kernel_call_lifted(sub_00298F70, NULL, 0u) != 0xffffffffu)
                stage_broadcast_stage_id_word(STAGE_WHITE_STORM | (1u << 8));
        }
    }
    notify_variant(confirmed != 0u);
    const uint8_t committed = guest_byte(stage_entry(stage_row_entry(guest_byte(STAGE_CURSOR))) + 1u);
    if (confirmed != 0u && confirm_hook != NULL && committed != 0xffu) /* Random's row is no pick */
        confirm_hook(committed);
    kernel_return(0u, confirmed);
}

/* 0x1a3eb0 (stage 0 weather init): retail forces DAT_006fe9d8 = 0 whenever
   online_session_active() != 0. Apply the explicitly chosen online White Storm
   weather instead, while leaving Random/default online stages clear (no _rand). */
static void stage_white_storm_weather_init(void)
{
    sub_001A3EB0();
    const RecompRegisters saved = recomp_runtime.registers;
    const uint32_t flags = recomp_runtime.arithmetic_flags;
    const bool in_online = kernel_call_lifted(sub_0029F790, NULL, 0u) != 0u;
    recomp_runtime.registers = saved;
    recomp_runtime.arithmetic_flags = flags;
    if (!in_online || guest_byte(WHITE_STORM_ONLINE_ACTIVE_ADDRESS) == 0u) return;
    const uint8_t variant = guest_byte(WHITE_STORM_VARIANT_ADDRESS);
    *recomp_memory_u32(WHITE_STORM_LIVE) = (variant <= 3u && (variant & 1u) != 0u) ? 1u : 0u;
}

/* 0x1a9720 (stage 0 snowman init): retail forces DAT_00e28658 = 0 online and
   calls FUN_001a7420 (which does not read DAT_00e28658). Apply the explicitly
   chosen online snowman state after every init, including spectator/replay
   rewind calls from FUN_001a9f00 whose retail reset would clear it. */
static void stage_white_storm_snowman_init(void)
{
    sub_001A9720();
    const RecompRegisters saved = recomp_runtime.registers;
    const uint32_t flags = recomp_runtime.arithmetic_flags;
    const bool in_online = kernel_call_lifted(sub_0029F790, NULL, 0u) != 0u;
    recomp_runtime.registers = saved;
    recomp_runtime.arithmetic_flags = flags;
    if (!in_online || guest_byte(WHITE_STORM_ONLINE_ACTIVE_ADDRESS) == 0u) return;
    const uint8_t variant = guest_byte(WHITE_STORM_VARIANT_ADDRESS);
    *recomp_memory_u32(WHITE_STORM_SNOWMAN_MODE) = (variant <= 3u && (variant & 2u) != 0u) ? 1u : 0u;
}

/* Modes that pick stages without Stage Select read fixed lists: Time Attack
   fills one stage per opponent from the pool at 0x692ba4 (0xc7fd0, which
   swaps a pick in a stage group for a random member), and 0xc7c80 steps
   rematches through the 21 stages at 0x692bd0 or draws one of them at random
   (0xc4410, rand % EAX, from 0xc7e86 and 0xc447e). These add Miyama to each:
   to the pool, with its group narrowed to the four variants while the fill
   runs; after the 21st stage of the rotation; and as a 22nd random draw. The
   rotation and draw take the row's current variant. The state sits in the
   kernel page after the entry, so rollback restores it. */
enum {
    STAGE_GROUPS = 0x00693370u, /* per group: member list, member count */
    STAGE_PARTNERS = 0x00695978u,
    STAGE_PARTNER_COUNT = 70u,
    TIME_ATTACK_POOL = 0x00692ba4u,
    BATTLE_PLAYERS = 0x008783a8u,
    BATTLE_MODE = 0x0087cfa0u,
    OPPONENT_INDEX = 0x008783ecu,
    NEW_COURSE = 0x008a3924u,
    INITIAL_STAGE = 0x008a3a16u,
    TAG_INDEX = 0x0087d3ecu,
    TEAM_INDEX = 0x0087d48cu,
    ROTATION = 0x00692bd0u,
    ROTATION_INDEX = 0x008783b5u,
    ROTATION_COUNT = 21u,
    RANDOM_TEAM = 0x000c7ce7u,
    RANDOM_TAG = 0x000c7e01u,
    RANDOM_TAG_REMATCH = 0x000c44b0u,
    RANDOM_FROM_PICK = 0x000c7e8bu, /* return addresses of the draws from 0x692bd0 */
    RANDOM_FROM_REMATCH = 0x000c4483u, /* in 0xc4460, called only from 0xc7c80 (0xc7ef1) */
};
#define MODE_PENDING_ADDRESS (XBOX_KERNEL_DATA_BASE + 0xc18u)  /* Miyama follows the 21st stage */
#define MODE_DRAWN_ADDRESS (XBOX_KERNEL_DATA_BASE + 0xc19u)    /* full-list draw, one based */
#define TAG_CURSOR_ADDRESS (XBOX_KERNEL_DATA_BASE + 0xc1au)
#define TEAM_CURSOR_ADDRESS (XBOX_KERNEL_DATA_BASE + 0xc1bu)
#define MODE_GROUP_ADDRESS (XBOX_KERNEL_DATA_BASE + 0xc1cu)    /* the four variants */
#define MODE_POOL_ADDRESS (XBOX_KERNEL_DATA_BASE + 0xc20u)     /* the pool and Miyama */
#define MODE_POOL_SIZE 0x20u

extern void sub_000C4410(void);
extern void sub_000C60B0(void);
extern void sub_000C7C80(void);
extern void sub_000C7FD0(void);

static uint8_t miyama_current(void)
{
    const uint8_t id = guest_byte(MIYAMA_ENTRY_ADDRESS + 1u);
    return miyama_stage(id) ? id : MIYAMA_STAGE;
}

static uint32_t fill_course(uint32_t source, uint32_t count, uint32_t opponents)
{
    if (count > MODE_POOL_SIZE - 2u) count = MODE_POOL_SIZE - 2u;
    uint8_t *pool = recomp_memory(MODE_POOL_ADDRESS, MODE_POOL_SIZE);
    memcpy(pool, recomp_memory(source, count), count);
    pool[count] = MIYAMA_STAGE;
    pool[count + 1u] = 0xffu;
    memcpy(recomp_memory(MODE_GROUP_ADDRESS, 4u), MIYAMA_STAGES, 4u);
    uint8_t *group = recomp_memory(STAGE_GROUPS, 5u); /* Miyama's group comes first */
    uint8_t saved[5];
    memcpy(saved, group, 5u);
    const uint32_t list = MODE_GROUP_ADDRESS;
    memcpy(group, &list, 4u);
    group[4] = 4u;
    const uint32_t args[] = {MODE_POOL_ADDRESS, opponents};
    const uint32_t result = kernel_call_lifted(sub_000C7FD0, args, 2u);
    memcpy(group, saved, 5u);
    return result;
}

static void stage_fill_random_stages(void)
{
    if (kernel_arg(1u) != TIME_ATTACK_POOL) {
        sub_000C7FD0();
        return;
    }
    uint32_t count = 0u;
    while (count < MODE_POOL_SIZE - 2u && guest_byte(TIME_ATTACK_POOL + count) != 0xffu) ++count;
    kernel_return(0u, fill_course(TIME_ATTACK_POOL, count, kernel_arg(2u)));
}

/* 0xcced0 tail-jumps to 0xc7770 (Tag Time Attack) or 0xc7410 (Team).
   Each shuffles just five stages inline, with five bytes of stack flags.
   Refill their five bouts once, using the regular no-repeat picker. */
static void stage_setup_opponent(void)
{
    const uint8_t mode = guest_byte(BATTLE_MODE);
    const bool fill = (mode == 7u || (mode == 4u && guest_byte(STAGE_TAG_MATCH))) &&
        guest_byte(OPPONENT_INDEX) == 0u && guest_byte(NEW_COURSE) == 1u;
    recomp_christie_select_opponent();
    if (fill) {
        const RecompRegisters saved = recomp_runtime.registers;
        const uint32_t flags = recomp_runtime.arithmetic_flags;
        fill_course(ROTATION, ROTATION_COUNT, 5u);
        recomp_runtime.registers = saved;
        recomp_runtime.arithmetic_flags = flags;
    }
}

static uint8_t rotation_stage(uint8_t index)
{
    return index == ROTATION_COUNT ? miyama_current() : guest_byte(ROTATION + index);
}

static void stage_random_below(void)
{
    const uint32_t from = *recomp_memory_u32(recomp_runtime.registers.esp);
    const bool tag = from == RANDOM_TEAM || from == RANDOM_TAG || from == RANDOM_TAG_REMATCH;
    if ((!tag && from != RANDOM_FROM_PICK && from != RANDOM_FROM_REMATCH) ||
        recomp_runtime.registers.eax != (tag ? 5u : ROTATION_COUNT)) {
        sub_000C4410();
        return;
    }
    /* The caller still indexes its own (possibly five-entry) table.
       Return a safe index and substitute the actual stage at 0xc7c80. */
    recomp_runtime.registers.eax = ROTATION_COUNT + 1u;
    const uint32_t drawn = kernel_call_lifted(sub_000C4410, NULL, 0u);
    *recomp_memory(MODE_DRAWN_ADDRESS, 1u) = (uint8_t)(drawn + 1u);
    kernel_return(0u, 0u);
}

static void stage_reset_rotations(void)
{
    sub_000C60B0();
    *recomp_memory(MODE_PENDING_ADDRESS, 1u) = 0u;
    *recomp_memory(TAG_CURSOR_ADDRESS, 1u) = 0u;
    *recomp_memory(TEAM_CURSOR_ADDRESS, 1u) = 0u;
}

static uint8_t advance_rotation(uint32_t address)
{
    uint8_t *cursor = recomp_memory(address, 1u);
    const uint8_t index = *cursor;
    *cursor = (uint8_t)((index + 1u) % (ROTATION_COUNT + 1u));
    return rotation_stage(index);
}

static void stage_pick_next(void)
{
    uint8_t *pending = recomp_memory(MODE_PENDING_ADDRESS, 1u);
    uint8_t *drawn = recomp_memory(MODE_DRAWN_ADDRESS, 1u);
    uint8_t *index = recomp_memory(ROTATION_INDEX, 1u);
    /* Leave both native indices in 0..4 for the table reads at 0xc3b41.
       Only advance an expanded cursor if retail actually stepped its list. */
    const uint8_t tag = guest_byte(TAG_INDEX);
    const uint8_t team = guest_byte(TEAM_INDEX);
    const uint8_t before = *index;
    if (before != 0u) *pending = 0u; /* Miyama only follows the wrap to 0 */
    *drawn = 0u;
    uint32_t stage = kernel_call_lifted(sub_000C7C80, NULL, 0u) & 0xffu;
    if (*drawn != 0u) {
        stage = rotation_stage((uint8_t)(*drawn - 1u));
        *drawn = 0u;
    } else if (guest_byte(TAG_INDEX) != tag) {
        stage = advance_rotation(TAG_CURSOR_ADDRESS);
    } else if (guest_byte(TEAM_INDEX) != team) {
        stage = advance_rotation(TEAM_CURSOR_ADDRESS);
    } else if (*index != before) { /* the rotation stepped */
        if (*pending != 0u) {
            *pending = 0u;
            *index = before;
            stage = miyama_current();
        } else if (before == ROTATION_COUNT - 1u) {
            *pending = 1u;
        }
    } else {
        /* Retail Tag and Team fixed-stage rematches (0xc7c80 at 0xc7dda and
           0xc7cc0) omit the singles path's return of g_initial_stage
           (0x8a3a16), leaving a two-tier match on its lower partner stage. */
        const uint8_t mode = guest_byte(BATTLE_MODE);
        const uint8_t players = guest_byte(BATTLE_PLAYERS);
        const uint8_t initial = guest_byte(INITIAL_STAGE);
        if (mode != 0x0fu && mode != 0x10u && !(mode == 3u && players == 0u) &&
            initial < STAGE_PARTNER_COUNT && guest_byte(STAGE_PARTNERS + initial) == (uint8_t)stage) {
            stage = initial;
        }
    }
    kernel_return(0u, stage);
}

/* 0x0012a480 (thiscall ecx=strip_widget, cursor_ptr, pad_slot, cur_row, ret 12):
   Outside the classic layout, intercept ONLY the Stage Select strip widget
   (0xdf5ec8), using the game's own hold-repeat pad helpers. Shattered Glass
   moves 4 ways across the Voronoi crystal shards. Wide Hero keeps Left and
   Right but repeats 12 times a second from a quarter second in, where the game
   repeats 4 times a second from half a second. Online every layout keeps the
   game's input: both sides run each other's pad, so the cursor must not depend
   on a layout only one of them chose. Other menus keep it too. */
static void stage_select_grid_input(void)
{
    if (select_style == RECOMP_STAGE_SELECT_CLASSIC || frontend_online_select_enabled() ||
        recomp_runtime.registers.ecx != STAGE_STRIP_WIDGET) {
        sub_0012A480();
        return;
    }
    const uint32_t cursor_ptr = *recomp_memory_u32(recomp_runtime.registers.esp + 4u);
    const uint32_t pad_slot = *recomp_memory_u32(recomp_runtime.registers.esp + 8u);
    const uint32_t cur_row = *recomp_memory_u32(recomp_runtime.registers.esp + 12u);
    const uint32_t pad_entry = STAGE_PAD_SLOTS + pad_slot * 8u;
    const bool wide = select_style == RECOMP_STAGE_SELECT_WIDE_HERO;
    const uint32_t repeat_args[3] = {pad_entry, wide ? 5u : 7u, wide ? 10u : 14u};

    int dir = -1;
    if (!wide && kernel_call_lifted(sub_0011B3F0, repeat_args, 3u) != 0u) dir = RECOMP_STAGE_NAV_UP;
    else if (!wide && kernel_call_lifted(sub_0011B450, repeat_args, 3u) != 0u) dir = RECOMP_STAGE_NAV_DOWN;
    else if (kernel_call_lifted(sub_0011B4B0, repeat_args, 3u) != 0u) dir = RECOMP_STAGE_NAV_LEFT;
    else if (kernel_call_lifted(sub_0011B510, repeat_args, 3u) != 0u) dir = RECOMP_STAGE_NAV_RIGHT;

    if (dir >= 0) {
        uint8_t count = guest_byte(STAGE_ROW_COUNT);
        if (count > RECOMP_STAGE_SHARD_MAX) count = RECOMP_STAGE_SHARD_MAX;
        if (count > 0u) {
            uint8_t next;
            if (wide) {
                next = (uint8_t)((cur_row + (dir == RECOMP_STAGE_NAV_RIGHT ? 1u : count - 1u)) % count);
            } else {
                if (cached_voronoi.count != count)
                    recomp_stage_voronoi_build(count, &cached_voronoi);
                next = recomp_stage_voronoi_neighbor(
                    &cached_voronoi, (uint8_t)cur_row, (RecompStageNavDir)dir);
            }
            *recomp_memory(cursor_ptr, 1u) = next;
            kernel_return(3u, 1u);
            return;
        }
    }
    kernel_return(3u, 0u);
}

static uint8_t stage_variant_index(uint8_t entry_id, uint8_t stage_id, uint8_t *out_count)
{
    if (entry_id == MIYAMA_ENTRY) {
        *out_count = 4u;
        for (uint8_t i = 0u; i < 4u; ++i)
            if (MIYAMA_STAGES[i] == stage_id) return i;
        return 0u;
    }
    if (entry_id == AERIAL_ENTRY) {
        *out_count = 2u;
        return stage_id == STAGE_AERIAL_NIGHT ? 1u : 0u;
    }
    if (entry_id == OPERA_ENTRY) {
        *out_count = 2u;
        return stage_id == STAGE_OPERA_CALM ? 1u : 0u;
    }
    if (stage_id == STAGE_WHITE_STORM) {
        const uint8_t variant = guest_byte(WHITE_STORM_VARIANT_ADDRESS);
        *out_count = 4u;
        return variant > 3u ? 0u : variant;
    }
    *out_count = 1u;
    return 0u;
}

static int16_t stage_online_countdown_sec(bool online, bool online_team)
{
    if (!online || guest_byte(STAGE_ONLINE_TIMER_ON) == 0u) return -1;
    uint32_t fps = guest_byte(STAGE_FRAME_RATE);
    if (fps == 0u) fps = 60u;
    const uint32_t limit = fps * 20u;
    uint32_t elapsed = 0u;
    if (online_team && guest_byte(STAGE_ONLINE_TIMER_TEAM) == 0u) {
        elapsed = kernel_call_lifted(sub_00130CF0, NULL, 0u);
    } else if (kernel_call_lifted(sub_00298F70, NULL, 0u) != 0xffffffffu) {
        elapsed = kernel_call_lifted(sub_00293A40, NULL, 0u);
    } else {
        elapsed = *recomp_memory_u32(STAGE_ONLINE_TIMER_FALLBACK);
    }
    if (elapsed == 0u) return -1;
    const uint32_t rem = elapsed < limit ? (limit - elapsed) : 0u;
    return (int16_t)((rem + fps - 1u) / fps);
}

/* 0x0012c880 (cdecl state_ptr): Stage Select's 2D renderer. When a layout
   other than the game's is active and the local player is actively picking,
   suppress the retail horizontal strip/bar/name sprites and publish a
   rollback-safe snapshot for the Dear ImGui overlay instead. Online
   spectators/waiters fall through to the retail banner untouched. */
static void stage_select_draw_2d(void)
{
    if (select_style == RECOMP_STAGE_SELECT_CLASSIC) {
        sub_0012C880();
        return;
    }
    const uint32_t state_ptr = *recomp_memory_u32(recomp_runtime.registers.esp + 4u);
    const bool online = frontend_online_select_enabled();
    bool online_team = false;
    bool picking = true;
    if (online) {
        online_team = kernel_call_lifted(sub_00130CA0, NULL, 0u) != 0u;
        if (online_team) {
            picking = kernel_call_lifted(sub_00130CC0, NULL, 0u) != 0u;
        } else {
            picking = kernel_call_lifted(sub_00298F70, NULL, 0u) != 0xffffffffu;
        }
    }
    if (!picking) {
        recomp_overlay_stage_select_clear();
        sub_0012C880();
        return;
    }

    RecompOverlayStageSelect snap;
    memset(&snap, 0, sizeof snap);
    snap.visible = true;
    snap.style = (uint8_t)(online ? RECOMP_STAGE_SELECT_WIDE_HERO : select_style);
    snap.confirming = stage_confirming();
    snap.online = online;
    snap.game_mode = guest_byte(GAME_MODE);
    snap.tag_list = snap.game_mode == 8u || guest_byte(STAGE_TAG_MATCH) != 0u;
    snap.input_style = recomp_overlay_stage_select_input_style();
    snap.countdown_sec = stage_online_countdown_sec(online, online_team);
    /* The suppressed renderer raises this once its countdown reaches zero. */
    if (snap.countdown_sec == 0) *recomp_memory(STAGE_ONLINE_TIMER_EXPIRED, 1u) = 1u;

    uint8_t slot = guest_byte(state_ptr + 0x183u);
    if (online && !online_team && slot < 4u)
        slot = guest_byte(STAGE_ONLINE_PLAYER_MAP + slot);
    snap.player_slot = slot < 4u ? slot : 0u;

    uint8_t count = guest_byte(STAGE_ROW_COUNT);
    if (count > RECOMP_STAGE_SHARD_MAX) count = RECOMP_STAGE_SHARD_MAX;
    snap.count = count;
    const uint8_t cursor = guest_byte(state_ptr + 0x12cu);
    snap.cursor = cursor < count ? cursor : 0u;

    for (uint8_t row = 0u; row < count; ++row) {
        const uint8_t entry_id = guest_byte(STAGE_ROWS + row);
        const uint32_t entry_addr = stage_entry(entry_id);
        const uint8_t stage_id = guest_byte(entry_addr + 1u);
        uint8_t var_count = 1u;
        const uint8_t var_idx = stage_variant_index(entry_id, stage_id, &var_count);
        snap.entries[row].entry_id = entry_id;
        snap.entries[row].stage_id = stage_id;
        snap.entries[row].variant_index = var_idx;
        snap.entries[row].variant_count = var_count;
        snap.entries[row].is_tag_arena = (entry_id >= 16u && entry_id <= 20u);
    }

    /* Random's 0xff never loads: its card is the die, over the touring scene. */
    const uint8_t shown = count > 0u ? snap.entries[snap.cursor].stage_id : 0xffu;
    snap.preview_live = shown != 0xffu && guest_byte(STAGE_PREVIEW_PENDING) == 0xffu &&
        guest_byte(STAGE_PREVIEW_LOADED) == shown;

    recomp_overlay_stage_select_publish(&snap);
    kernel_return(0u, 0u);
}

/* The highlighted stage's name is a sprite, drawn at 0x12caad with its entry
   in EDI. A custom stage has no such sprite, so its name is drawn as text. */
static const char *custom_name;

static void draw_custom_name(void)
{
    if (custom_name == NULL) return;
    const RecompHudTextStyle style = {
        .label = 0xffffffffu, .align = RECOMP_HUD_TEXT_RIGHT,
        .anchor_x = RECOMP_HUD_TEXT_ANCHOR_RIGHT, .valign = RECOMP_HUD_TEXT_BOTTOM,
        .scale = 1.0f, .layer = 5u,
    };
    recomp_hud_text_draw(custom_name, 50, 315, RECOMP_HUD_TEXT_LABEL, &style);
    custom_name = NULL;
}

static void stage_name_sprite(void)
{
    const uint32_t entry = recomp_runtime.registers.edi;
    if (*recomp_memory_u32(recomp_runtime.registers.esp) == 0x0012caadu &&
        entry - CUSTOM_STAGE_ENTRY_BASE < CUSTOM_STAGE_MAX * STAGE_ENTRY_SIZE) {
        const char *name = recomp_custom_stage_name(guest_byte(entry + 1u));
        if (name != NULL && recomp_hud_text_add_draw(draw_custom_name)) {
            custom_name = name;
            kernel_return_caller_cleanup(0u);
            return;
        }
    }
    sub_00075A50();
}

RecompFunction recomp_stage_select_lookup_manual(uint32_t guest_address)
{
    switch (guest_address) {
    case 0x0012a480u: return stage_select_grid_input;
    case 0x0012c880u: return stage_select_draw_2d;
    case 0x00075a50u: return recomp_custom_stages_count() != 0u ? stage_name_sprite : NULL;
    case 0x0012f360u: return stage_preview_request;
    case 0x00135410u: return stage_select_row_entry;
    case 0x001354a0u: return stage_select_build_rows;
    case 0x00135510u: return stage_select_row_stage;
    case 0x00135580u: return stage_select_find_stage;
    case 0x001357a0u: return stage_select_open_grid;
    case 0x001357f0u: return stage_select_confirm_input;
    case 0x001a3eb0u: return stage_white_storm_weather_init;
    case 0x001a9720u: return stage_white_storm_snowman_init;
    case 0x00293f00u: return stage_select_broadcast_stage_id;
    case 0x000c4410u: return stage_random_below;
    case 0x000c60b0u: return stage_reset_rotations;
    case 0x000c7c80u: return stage_pick_next;
    case 0x000c7fd0u: return stage_fill_random_stages;
    case 0x000cced0u: return stage_setup_opponent;
    default: return NULL;
    }
}
