/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_EXTRA_COSTUMES_H
#define DOA2U_RECOMP_EXTRA_COSTUMES_H

#include "runtime.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Each complete costumes/CC/NN.xpr + .cat pair adds one group after character
   CC's unlocked groups. Both numbers are decimal. */
void recomp_extra_costumes_install(void);

/* One installed outfit with its colors and hairstyles, as two players compare
   it: equal hash and shape is the same outfit, whatever its file name. */
enum { RECOMP_COSTUME_STANDALONE = 0xffu };
typedef struct RecompCostumeUnit {
    uint64_t hash;     /* of its files' contents */
    uint32_t bones;    /* recomp_mod_cat_bones */
    uint16_t hairs;    /* each color's extra hairstyles, 2 bits each */
    uint8_t character;
    uint8_t group;     /* the stock line it joins, or RECOMP_COSTUME_STANDALONE */
    uint8_t variants;  /* its colors */
    uint8_t source;    /* RecompCostumeSource */
} RecompCostumeUnit;

/* What this player has installed. */
unsigned recomp_extra_costumes_units(const RecompCostumeUnit **units);

/* A Live match: both machines run both menus, and hash the costume IDs, so
   both build the same list from both players' outfits, in the same order. An
   outfit only its owner can pick shows as the stock one where it is missing;
   one with its own bones needs both. christie: she is playable in the match. */
typedef struct RecompCostumeShare {
    const RecompCostumeUnit *units[2];
    unsigned count[2];
    int local;                /* 0 or 1, or -1 for a spectator */
    bool christie;
    uint32_t christie_bones;  /* her first outfit's */
} RecompCostumeShare;
void recomp_extra_costumes_share(const RecompCostumeShare *share);
/* Back to this player's own list. */
void recomp_extra_costumes_unshare(bool christie);

/* A DOA TV viewer has no list to build from: the outfits a fight uses, each at
   its IDs (from RECOMP_EXTRA_COSTUME_FIRST + first). */
typedef struct RecompCostumePin {
    RecompCostumeUnit unit;
    uint8_t first;
} RecompCostumePin;
bool recomp_extra_costumes_pin(unsigned character, unsigned id, RecompCostumePin *pin);
void recomp_extra_costumes_show_pins(const RecompCostumePin *pins, unsigned count, bool christie);
/* Resets transient Character Select variant state across online/offline transitions. */
void recomp_extra_costumes_set_online(bool online);
/* Remember Picks persists extra costumes by stem and stock outfits by raw ID,
   with legacy fallback for numeric IDs 80..127 and pre-folding stock groups. */
enum { RECOMP_EXTRA_COSTUME_FIRST = 80u, RECOMP_EXTRA_COSTUME_SLOTS = 48u };
const char *recomp_extra_costume_stem(unsigned character, unsigned id);

#define RECOMP_EXTRA_COSTUMES_HAS_SOURCE_METADATA 1

typedef enum RecompCostumeSource {
    RECOMP_COSTUME_SOURCE_UNKNOWN = 0,
    RECOMP_COSTUME_SOURCE_DOA2U = 1,
    RECOMP_COSTUME_SOURCE_DOA3 = 2,
    RECOMP_COSTUME_SOURCE_DOA4 = 3,
} RecompCostumeSource;

typedef struct RecompCostumeEntry {
    uint8_t group;
    uint8_t variant;
    uint8_t raw_id;
    RecompCostumeSource source;
    char label[32];
} RecompCostumeEntry;

/* Enumerates unlocked stock and add-on outfits for (character, side) in menu
   order, with verified source metadata from importer manifests only (never
   guessed; pairs whose XPR and CAT resolve from different mods are UNKNOWN).
   Returns the total entry count (may exceed cap). Returned group/variant
   positions describe the current menu layout: callers must re-list or
   re-resolve after character, side, unlocked groups or installed mods change. */
unsigned recomp_extra_costumes_list_entries(unsigned character, unsigned side,
    RecompCostumeEntry *out, unsigned cap);
/* Returns the active color variant index tracked for side (0 when none). */
uint8_t recomp_extra_costumes_selected_variant(unsigned side);
/* Switches offline Character Select preview on state to (group, variant),
   which index the live menu layout for state's character and side. Not bound
   to an earlier list entry: callers must re-resolve the intended outfit
   against current state before calling. When check_taken is true, rejects
   outfits already taken by the opposite side. */
bool recomp_extra_costumes_preview_entry(uint32_t menu, uint32_t state,
    unsigned group, unsigned variant, bool check_taken, bool play_sfx);
/* All position and resolution calls take the original unlocked stock group
   count, before the menu folds rows or adds extra costumes. */
bool recomp_extra_costume_position(unsigned character, unsigned id, unsigned unlocked,
    uint8_t *group_out, uint8_t *col_out);
bool recomp_extra_costume_resolve_stem(unsigned character, const char *stem, unsigned unlocked,
    uint8_t *group_out, uint8_t *col_out);
/* Searches folded or native rows by raw ID. Returns 1 for a match, 0 for a
   locked or missing ID, and -1 only when no usable stock table exists. */
int recomp_extra_costume_resolve_stock(unsigned character, unsigned stock_id, unsigned unlocked,
    uint8_t *group_out, uint8_t *col_out);
/* Resolves an original unfolded stock (stock_group, col) to its raw ID.
   Returns 1 for a match, 0 when out of range on an active row, and -1 when
   the character has no active extra-costumes row. */
int recomp_extra_costume_stock_id(unsigned character, unsigned stock_group, unsigned col,
    uint8_t *id_out);
bool recomp_extra_costume_resolve_legacy_stock(unsigned character, unsigned orig_stock_group,
    unsigned unlocked, uint8_t *group_out, uint8_t *col_out);
RecompFunction recomp_extra_costumes_lookup_manual(uint32_t address);
/* Chained entry points used when another module (such as christie.c) also
   hooks file_queue_start_read (0xd6f60) or unlocked_costume_groups (0x11e410). */
void recomp_extra_costumes_start_read_with_fallback(RecompFunction fallback);
void recomp_extra_costumes_unlocked_groups_with_base(RecompFunction base);

#ifdef __cplusplus
}
#endif

#endif
