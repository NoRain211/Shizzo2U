/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_EXTRA_COSTUMES_H
#define DOA2U_RECOMP_EXTRA_COSTUMES_H

#include "runtime.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Each complete costumes/CC/NN.xpr + .cat pair adds one group after character
   CC's unlocked groups (both offline and online, matched via the mod digest).
   Both numbers are decimal. */
void recomp_extra_costumes_install(void);
/* Restores an installed character's guest costume tables after another module
   (christie.c) rewrites that character's stock rows. */
void recomp_extra_costumes_refresh_character(unsigned character);
/* Resets transient Character Select variant state across online/offline transitions. */
void recomp_extra_costumes_set_online(bool online);
/* Remember Picks persists extra costumes by stem and stock outfits by raw ID,
   with legacy fallback for numeric IDs 80..127 and pre-folding stock groups. */
enum { RECOMP_EXTRA_COSTUME_FIRST = 80u, RECOMP_EXTRA_COSTUME_SLOTS = 48u };
const char *recomp_extra_costume_stem(unsigned character, unsigned id);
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
bool recomp_extra_costume_resolve_legacy_stock(unsigned character, unsigned orig_stock_group,
    unsigned unlocked, uint8_t *group_out, uint8_t *col_out);
void recomp_extra_costumes_start_read_with_fallback(RecompFunction fallback);
RecompFunction recomp_extra_costumes_lookup_manual(uint32_t address);
/* Chained entry points used when another module (such as christie.c) also
   hooks file_queue_start_read (0xd6f60) or unlocked_costume_groups (0x11e410). */
void recomp_extra_costumes_start_read_with_fallback(RecompFunction fallback);
void recomp_extra_costumes_unlocked_groups_with_base(RecompFunction base);

#ifdef __cplusplus
}
#endif

#endif
