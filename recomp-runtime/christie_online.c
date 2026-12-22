/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "christie_internal.h"
#include "live_xapi.h"

extern void sub_00070F50(void);
extern void sub_0008DDF0(void);
extern void sub_00297800(void);
extern void sub_00297830(void);
extern void sub_00297870(void);
extern void sub_002B4A70(void);

enum {
    CAPTURED_ID = 0xf27394u, COUNTER_STATE = 0xf19384u,
    PICKS_BASE = 0xf1930cu, WINS_BASE = 0xf19348u,
    STAT_IDS = 0x7bf8f0u, WRITE_ENTRIES = 0xf19600u,
    RANK_GROUP = 0x808u, FIRST = 0x80eu, HEIGHT = 0x810u, MODE = 0x812u, CATEGORY = 0x814u,
};

static void capture_record(void)
{
    const bool her = christie_player_picked();
    sub_002B4A70();
    if (!her) return;
    /* Only the captured id leaves the game. The stock pair encoder also
       indexes 105-element profile tables and must keep rejecting stat 15. */
    if (!*recomp_memory(TAG_MATCH, 1u)) {
        *recomp_memory_u32(CAPTURED_ID) = NO_RECORD;
        return;
    }
    const uint32_t team = PICKS + PICK_SIDE * (*recomp_memory(PLAYER_SIDE, 1u) & 1u);
    const uint8_t other = *recomp_memory(team + (*recomp_memory(team, 1u) == CHRISTIE), 1u);
    const unsigned partner = other <= BAYMAN ? *recomp_memory(STAT_INDEX + other, 1u) : NO_RECORD;
    if (other != CHRISTIE && partner < NO_RECORD) *recomp_memory_u32(CAPTURED_ID) = FIRST_PAIR + partner;
}

static RecompCharacterCounts own;

static void empty_profile(void)
{
    own = (RecompCharacterCounts){0};
    sub_00297800();
}

static void load_profile(void)
{
    const RecompCharacterCounts *row = recomp_live_character_counts(kernel_arg(1), false);
    own = row ? row[NO_RECORD] : (RecompCharacterCounts){0};
    sub_00297830();
}

static void write_character(void)
{
    /* 0xd09f0 passes whether the local player won. Looking only at the
       aliased stat argument cannot distinguish Zack from Christie. */
    const unsigned winner = *recomp_memory(MATCH_WINNER, 1u);
    const bool won = (kernel_arg(2) & 0xffu) != 0;
    const uint32_t side = winner ^ !won;
    if (!christie.enabled || winner > 1 || *recomp_memory(SIDE_CHARACTER + side * SIDE_SIZE, 1u) != CHRISTIE) {
        sub_00297870();
        return;
    }
    const uint32_t state = *recomp_memory_u32(COUNTER_STATE);
    const uint32_t ids = *recomp_memory_u32(STAT_IDS);
    if ((state != 2 && state != 3) || !ids || christie_get_u16(ids + 28u) != 14 ||
        christie_get_u16(ids + 58u) != 29) {
        kernel_return_caller_cleanup(0u);
        return;
    }
    /* The native writer updates one of 15 counters and queues the same
       32-entry row twice (global and regional). Borrow the last pair for
       this call. It leaves values for ids >30 alone. The service merges by
       id, so omitted Hitomi counters remain intact, even on older servers. */
    enum { SLOT = 14, WIN_SLOT = SLOT + 15 };
    const uint32_t picks = *recomp_memory_u32(PICKS_BASE + 4u * SLOT);
    const uint32_t wins = *recomp_memory_u32(WINS_BASE + 4u * SLOT);
    if (own.picks < INT32_MAX) ++own.picks;
    if (won && own.wins < INT32_MAX) ++own.wins;
    christie_put_u16(ids + 2u * SLOT, 31);
    christie_put_u16(ids + 2u * WIN_SLOT, 32);
    *recomp_memory_u32(WRITE_ENTRIES + SLOT * 16u + 8u) = own.picks;
    *recomp_memory_u32(WRITE_ENTRIES + WIN_SLOT * 16u + 8u) = own.wins;
    *recomp_memory_u32(recomp_runtime.registers.esp + 4u) = SLOT;
    sub_00297870();
    christie_put_u16(ids + 2u * SLOT, SLOT);
    christie_put_u16(ids + 2u * WIN_SLOT, WIN_SLOT);
    *recomp_memory_u32(PICKS_BASE + 4u * SLOT) = picks;
    *recomp_memory_u32(WINS_BASE + 4u * SLOT) = wins;
}

typedef struct { unsigned stat, percent; } Standing;
static Standing standings[16];
static uint32_t ranking_ui;
static unsigned category;

static void feed_ranking(void)
{
    const uint32_t ui = recomp_runtime.registers.ecx;
    const uint32_t array = kernel_arg(1), row = kernel_arg(2);
    sub_00070F50();
    if (row != 0) return;
    ranking_ui = 0;
    if (!christie.enabled || christie_get_u16(ui + MODE) != 1) return;
    category = christie_get_u16(ui + CATEGORY);
    if (category != 7 && category != 8) return;
    const RecompCharacterCounts *counts = recomp_live_character_counts(array, true);
    if (!counts) return;
    ranking_ui = ui;
    uint64_t total = 0;
    for (unsigned i = 0; i < 16; ++i) total += counts[i].picks;
    for (unsigned i = 0; i < 16; ++i) {
        const uint64_t numerator = category == 7 ? counts[i].picks : counts[i].wins;
        const uint64_t denominator = category == 7 ? total : counts[i].picks;
        unsigned percent = denominator ? (unsigned)((100u * numerator + denominator / 2u) / denominator) : 0u;
        if (percent > 100) percent = 100;
        unsigned pos = i;
        while (pos > 0 && (category == 7 ? counts[standings[pos - 1].stat].picks < counts[i].picks
                                        : standings[pos - 1].percent < percent)) {
            standings[pos] = standings[pos - 1];
            --pos;
        }
        standings[pos] = (Standing){i, percent};
    }
}

static void draw_ranking(void)
{
    const uint32_t ui = recomp_runtime.registers.ecx;
    if (!christie.enabled || !ranking_ui || ui != ranking_ui || *recomp_memory_u32(ui + RANK_GROUP) != 4 ||
        christie_get_u16(ui + MODE) != 1 || christie_get_u16(ui + CATEGORY) != category ||
        *recomp_memory(ui + 0x9ccu, 1u) != 0) {
        sub_0008DDF0();
        return;
    }
    /* The original pages overlap (0..9 and 5..14). Feed the native draw
       loop six rows on page two. Never enlarge either 15-element array. */
    const uint16_t start = christie_get_u16(ui + FIRST), height = christie_get_u16(ui + HEIGHT);
    const unsigned first = start ? 10 : 0;
    const unsigned limit = start ? 6u : 10u;
    const unsigned count = height < limit ? height : limit;
    uint32_t old[10][2];
    christie_put_u16(ui + FIRST, (uint16_t)first);
    christie_put_u16(ui + HEIGHT, (uint16_t)count);
    for (unsigned i = 0; i < count; ++i) {
        const uint32_t p = ui + 0x40u + i * 0x8cu + first * 4u;
        old[i][0] = *recomp_memory_u32(p);
        old[i][1] = *recomp_memory_u32(p + 60u);
        const Standing rank = standings[first + i];
        *recomp_memory_u32(p) = category == 7 ? rank.percent : rank.stat;
        *recomp_memory_u32(p + 60u) = category == 7 ? rank.stat : rank.percent;
    }
    sub_0008DDF0();
    for (unsigned i = 0; i < count; ++i) {
        const uint32_t p = ui + 0x40u + i * 0x8cu + first * 4u;
        *recomp_memory_u32(p) = old[i][0];
        *recomp_memory_u32(p + 60u) = old[i][1];
    }
    christie_put_u16(ui + FIRST, start);
    christie_put_u16(ui + HEIGHT, height);
}

RecompFunction christie_lookup_online(uint32_t address)
{
    switch (address) {
    case LIVE_RECORD: return capture_record;
    case LIVE_BOARD: return write_character;
    case 0x297800: return empty_profile;
    case 0x297830: return load_profile;
    case 0x70f50: return feed_ranking;
    case 0x8ddf0: return draw_ranking;
    default: return NULL;
    }
}
