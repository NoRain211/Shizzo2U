/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Runtime fallback for stock cutscene and victory hand props missing from
   imported or custom costumes. Currently restores Helena's Story cutscene
   pocket locket (kind 8 + bone-0x80 chain strand) and victory/intro rose
   (kind 3 + 0xfe on bone 11) from the player's own DOA2U disc at boot. */
#ifndef DOA2U_RECOMP_FIGHTER_PROPS_H
#define DOA2U_RECOMP_FIGHTER_PROPS_H

#include "runtime.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Releases host copies and clears loaded guest prop addresses. */
void recomp_fighter_props_reset(void);

/* Extracts stock Helena hand props from disc_root (resolved through DOA2.xbe's
   FILE_PAIRS and FILE_TABLE in guest memory) into runner asset memory. */
bool recomp_fighter_props_install(const char *disc_root);

/* Direct buffer loader for unit tests (accepts scrambled or plaintext XPR0/CAT). */
bool recomp_fighter_props_load_from_buffers(
    const uint8_t *xpr_data, size_t xpr_size,
    const uint8_t *cat_data, size_t cat_size);

/* True once stock Helena prop assets are resident in runner memory. */
bool recomp_fighter_props_loaded(void);

/* Returns the manual hook for fighter_physics_table_load (0x587f0). */
RecompFunction recomp_fighter_props_lookup_manual(uint32_t guest_address);

#ifdef __cplusplus
}
#endif

#endif
