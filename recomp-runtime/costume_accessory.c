/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "costume_accessory.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { TEAMS = RECOMP_COSTUME_TEAMS, GIRLS = RECOMP_COSTUME_GIRLS, KINDS = RECOMP_ACCESSORY_KINDS };

static struct {
    bool configured;
    RecompSuitPack *pack;
    RecompSuitDisc *disc;
    uint32_t count;
    int8_t *girl;
    bool *failed;
    int16_t id[TEAMS][GIRLS][KINDS];
    int index[TEAMS][GIRLS][KINDS]; /* in the pack, -1 for none; only read where id is set */
    RecompCostumeCache cache[KINDS];
    RecompCostumeAsset *shown[KINDS][RECOMP_COSTUME_BANKS];
} state;

RecompSuitPack *recomp_accessory_open_pack(const RecompSuitDisc *disc)
{
    const char *path = getenv("RECOMP_DOAX2_ACCESSORIES"), *recipes = getenv("RECOMP_DOAXBV_ACCESSORIES");
    RecompSuitPack *pack = path && *path ? recomp_suit_pack_open(path) : NULL;
    if (!disc || !recipes || !*recipes) return pack;
    if (!pack) return recomp_suit_pack_open(recipes);
    (void)recomp_suit_pack_append(pack, recipes);
    return pack;
}

static int kind_of(uint32_t id)
{
    const uint32_t kind = (id - RECOMP_ACCESSORY_FIRST_ID) / RECOMP_ACCESSORY_KIND_IDS;
    return id >= RECOMP_ACCESSORY_FIRST_ID && kind < KINDS ? (int)kind : -1;
}

bool recomp_accessory_enabled(void)
{
    if (state.configured) return state.count != 0u;
    state.configured = true;
    const char *disc = getenv("RECOMP_DOAXBV_DISC");
    state.disc = disc && *disc ? recomp_suit_disc_open(disc) : NULL;
    state.pack = recomp_accessory_open_pack(state.disc);
    const uint32_t count = recomp_suit_pack_suit_count(state.pack);
    if (count == 0u) return false;
    state.girl = malloc(count);
    state.failed = calloc(count, sizeof *state.failed);
    if (!state.girl || !state.failed) return false;
    for (uint32_t i = 0; i < count; ++i) {
        const RecompSuitPackSuit *item = recomp_suit_pack_suit(state.pack, i);
        const char *name = recomp_suit_pack_girl(state.pack, item->girl)->name;
        state.girl[i] = -1;
        for (int g = 0; g < GIRLS && kind_of(item->suit) >= 0; ++g)
            if (strcmp(recomp_costume_girl_names[g], name) == 0) state.girl[i] = (int8_t)g;
    }
    /* The suits' cache has the first texture addresses. */
    for (unsigned k = 0; k < KINDS; ++k) state.cache[k].first_slot = (k + 1u) * RECOMP_COSTUME_CACHE_SLOTS;
    state.count = count;
    /* Test hook: RECOMP_COSTUME_START_ACCESSORIES=2000,2503 starts everyone in these IDs. */
    const char *start = getenv("RECOMP_COSTUME_START_ACCESSORIES");
    for (char *end; start && *start; start = *end == ',' ? end + 1 : end) {
        const long id = strtol(start, &end, 10);
        if (end == start) break;
        for (unsigned t = 0; id > 0 && id <= INT16_MAX && t < TEAMS; ++t)
            for (int g = 0; g < GIRLS; ++g) recomp_accessory_wear(t, g, kind_of((uint32_t)id), (int16_t)id);
    }
    return true;
}

const char *recomp_accessory_item(unsigned index, int *girl, int *kind, int16_t *id)
{
    if (!recomp_accessory_enabled() || index >= state.count) return NULL;
    const RecompSuitPackSuit *item = recomp_suit_pack_suit(state.pack, index);
    *girl = state.girl[index];
    *kind = kind_of(item->suit);
    *id = (int16_t)item->suit;
    return item->name;
}

const char *recomp_accessory_kind_name(int kind)
{
    static const char *const names[KINDS] = {"Headwear", "Glasses", "Wristwear", "Footwear"};
    return kind >= 0 && kind < KINDS ? names[kind] : "";
}

static bool valid(unsigned team, int girl, int kind)
{
    return team < TEAMS && girl >= 0 && girl < GIRLS && kind >= 0 && kind < KINDS;
}

int16_t recomp_accessory_worn(unsigned team, int girl, int kind)
{
    return valid(team, girl, kind) ? state.id[team][girl][kind] : 0;
}

void recomp_accessory_wear(unsigned team, int girl, int kind, int16_t id)
{
    if (!valid(team, girl, kind) || !recomp_accessory_enabled() || state.id[team][girl][kind] == id) return;
    if (id <= 0 || kind_of((uint32_t)id) != kind) id = 0;
    int index = -1;
    for (uint32_t i = 0; id != 0 && index < 0 && i < state.count; ++i)
        if (state.girl[i] == girl && recomp_suit_pack_suit(state.pack, i)->suit == (uint32_t)id) index = (int)i;
    state.id[team][girl][kind] = id;
    state.index[team][girl][kind] = index;
}

/* The kind's accessories, and which of them she wears: 0 none. */
static int position(unsigned team, int girl, int kind, int *total)
{
    int at = 0, n = 0;
    for (uint32_t i = 0; i < state.count; ++i) {
        const uint32_t id = recomp_suit_pack_suit(state.pack, i)->suit;
        if (state.girl[i] != girl || kind_of(id) != kind) continue;
        ++n;
        if (id == (uint32_t)state.id[team][girl][kind]) at = n;
    }
    *total = n;
    return at;
}

void recomp_accessory_step(unsigned team, int girl, int kind, int steps)
{
    if (!steps || !valid(team, girl, kind) || !recomp_accessory_enabled()) return;
    int total;
    const int at = position(team, girl, kind, &total);
    int left = ((at + steps) % (total + 1) + total + 1) % (total + 1);
    int16_t id = 0;
    for (uint32_t i = 0; left > 0 && i < state.count; ++i) {
        const uint32_t candidate = recomp_suit_pack_suit(state.pack, i)->suit;
        if (state.girl[i] == girl && kind_of(candidate) == kind && --left == 0) id = (int16_t)candidate;
    }
    recomp_accessory_wear(team, girl, kind, id);
}

void recomp_accessory_describe(unsigned team, int girl, int kind, char *line, size_t size)
{
    int total = 0;
    const int at = valid(team, girl, kind) ? position(team, girl, kind, &total) : 0;
    if (total == 0) snprintf(line, size, "P%u  no accessories for this fighter", team + 1u);
    else if (at == 0) snprintf(line, size, "P%u  none", team + 1u);
    else snprintf(line, size, "P%u  %d / %d", team + 1u, at, total);
}

void recomp_accessory_reset(void)
{
    memset(state.id, 0, sizeof state.id);
}

RecompCostumeAsset *recomp_accessory_asset(unsigned bank, int girl, int kind)
{
    const unsigned team = bank % TEAMS;
    if (bank >= RECOMP_COSTUME_BANKS || !valid(team, girl, kind)) return NULL;
    RecompCostumeAsset *asset = NULL;
    const int index = state.id[team][girl][kind] != 0 ? state.index[team][girl][kind] : -1;
    /* Unlike a suit it is small enough to read in the frame that first draws it. */
    if (index >= 0)
        asset = recomp_costume_cache_get(&state.cache[kind], state.pack, state.disc, index, state.failed,
            state.shown[kind], RECOMP_COSTUME_BANKS);
    state.shown[kind][bank] = asset;
    return asset;
}
