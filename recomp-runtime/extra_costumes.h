/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_EXTRA_COSTUMES_H
#define DOA2U_RECOMP_EXTRA_COSTUMES_H

#include "runtime.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Each distinct costumes/CC/NN.xpr + .cat outfit adds one group after character
   CC's unlocked groups. Both numbers are decimal; NN has two digits below 100
   and three above. */
void recomp_extra_costumes_install(void);
/* How many added lines this player has installed for a fighter, open or not. */
unsigned recomp_extra_costumes_added_lines(unsigned character);
/* The profile's stock count after one more outfit opens, recolors included.
   The same count when every outfit is open. A fighter without added costumes
   or replacements keeps the game's list, where each color is its own line. */
unsigned recomp_extra_costumes_next_stock(unsigned character, unsigned unlocked);

/* One installed outfit with its colors and hairstyles, as two players compare
   it: equal hash and shape is the same outfit, whatever its file name.
   DOA4's hairstyles only use the slots no outfit needs, so how many fit differs
   between players. Each is a RECOMP_COSTUME_HAIR of its own, listed after its
   outfit, and leaves the outfit the same with or without it. */
enum { RECOMP_COSTUME_STANDALONE = 0xffu, RECOMP_COSTUME_HAIR = 0xfeu,
    RECOMP_COSTUME_IDS = 25u * 160u /* the most a player can add */ };
typedef struct RecompCostumeUnit {
    uint64_t hash;     /* of its files' contents */
    uint32_t bones;    /* recomp_mod_cat_bones */
    uint16_t hairs;    /* each color's extra hairstyles, 2 bits each */
    uint8_t character;
    uint8_t group;     /* the stock line it joins, or RECOMP_COSTUME_STANDALONE or _HAIR */
    uint8_t variants;  /* its colors; for a hairstyle, which color of its outfit it is for, from 1 */
    uint8_t source;    /* RecompCostumeSource */
} RecompCostumeUnit;

/* What this player has installed. */
unsigned recomp_extra_costumes_units(const RecompCostumeUnit **units);
/* The joint blending (recomp_mod_cat_blends) of each costume in that list: every
   unit's colors in turn, each with its hairstyles. */
unsigned recomp_extra_costumes_blends(const uint32_t **blends);

/* A Live match: both machines run both menus, and hash the costume IDs, so
   both build the same list from both players' outfits, in the same order. An
   outfit only its owner can pick shows as the stock one where it is missing;
   one whose bones are not that stock one's needs both, and so does a
   RECOMP_COSTUME_HAIR, which comes after every outfit. christie: she is
   playable in the match. */
typedef struct RecompCostumeShare {
    const RecompCostumeUnit *units[2];
    unsigned count[2];
    int local;                /* 0 or 1, or -1 for a spectator */
    const uint32_t *blends;   /* a spectator's: the first player's recomp_extra_costumes_blends,
                                 RECOMP_COSTUME_IDS of them, or NULL */
    bool christie;
} RecompCostumeShare;
void recomp_extra_costumes_share(const RecompCostumeShare *share);
/* Back to this player's own list. */
void recomp_extra_costumes_unshare(bool christie);

/* A DOA TV viewer has no list to build from: the outfits a fight uses, each at
   its IDs (from RECOMP_EXTRA_COSTUME_FIRST + first). Who has them decides the
   joint blending of the one picked (id), so the fight's goes along. */
typedef struct RecompCostumePin {
    RecompCostumeUnit unit;
    uint8_t first, id;
    uint32_t blends;   /* recomp_mod_cat_blends, 0 where a stand-in drops it */
} RecompCostumePin;
bool recomp_extra_costumes_pin(unsigned character, unsigned id, RecompCostumePin *pin);
/* Whether this player can watch a fight that uses it: they have the outfit, or
   the stock one that shows instead has the same bones. */
bool recomp_extra_costumes_watchable(const RecompCostumeUnit *unit);
void recomp_extra_costumes_show_pins(const RecompCostumePin *pins, unsigned count, bool christie);
/* Resets transient Character Select variant state across online/offline transitions. */
void recomp_extra_costumes_set_online(bool online);
/* Remember Picks persists extra costumes by stem and stock outfits by raw ID,
   with legacy fallback for numeric extra IDs and pre-folding stock groups. */
enum { RECOMP_EXTRA_COSTUME_FIRST = 80u, RECOMP_EXTRA_COSTUME_SLOTS = 160u };
const char *recomp_extra_costume_stem(unsigned character, unsigned id);

#define RECOMP_EXTRA_COSTUMES_HAS_SOURCE_METADATA 1

typedef enum RecompCostumeSource {
    RECOMP_COSTUME_SOURCE_UNKNOWN = 0,
    RECOMP_COSTUME_SOURCE_DOA2U = 1,
    RECOMP_COSTUME_SOURCE_DOA3 = 2,
    RECOMP_COSTUME_SOURCE_DOA4 = 3,
    RECOMP_COSTUME_SOURCE_DOA1U = 4,
    RECOMP_COSTUME_SOURCE_DOA5 = 5,
    RECOMP_COSTUME_SOURCE_DOA1 = 6,   /* PlayStation */
    RECOMP_COSTUME_SOURCE_DOA2HC = 7, /* Hardcore, PlayStation 2 */
} RecompCostumeSource;

typedef struct RecompCostumeEntry {
    uint8_t group;
    uint8_t variant;
    uint8_t raw_id;
    RecompCostumeSource source;
    char label[32];
    bool shares_previous_tile; /* Browser only. Both variants still have their own IDs. */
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
/* How many hairstyles the variant has on side's current menu layout: DOA2U
   confirms the first with A and the others with X, Y and RB. */
unsigned recomp_extra_costumes_hairs(unsigned character, unsigned side, unsigned group, unsigned variant);
/* Pass as hair to preview the first hairstyle and leave confirmation to
   DOA2U's native confirm buttons (A/X/Y/RB). */
enum { RECOMP_EXTRA_COSTUME_HAIR_NATIVE = -1 };
/* Switches offline Character Select preview on state to (group, variant) in
   the given hairstyle. A non-negative hair locks confirmation to that
   hairstyle (including 0); RECOMP_EXTRA_COSTUME_HAIR_NATIVE leaves confirmation
   to native buttons. They index the live menu layout for state's character and
   side. Not bound to an earlier list entry: callers must re-resolve the
   intended outfit against current state before calling. When check_taken is
   true, rejects outfits already taken by the opposite side. */
bool recomp_extra_costumes_preview_entry(uint32_t menu, uint32_t state,
    unsigned group, unsigned variant, int hair, bool check_taken, bool play_sfx);
/* Locks or clears confirmation's hairstyle override for side without reloading
   the preview (RECOMP_EXTRA_COSTUME_HAIR_NATIVE clears it). */
void recomp_extra_costumes_set_hair_override(unsigned side, int hair);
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
