/* SPDX-License-Identifier: GPL-3.0-or-later */
/* DOAXBV suit catalog, favorites persistence, pad/keyboard menu, and overlay.
   Pure selection/UI layer: no DOA2U guest RAM or D3D8 draw-command deps. */
#ifndef DOA2U_RECOMP_COSTUME_MENU_H
#define DOA2U_RECOMP_COSTUME_MENU_H

#include "costume_asset.h"
#include "costume_teams.h"

#include <stdbool.h>
#include <stdint.h>

enum { RECOMP_COSTUME_FIGHTERS = RECOMP_COSTUME_BANKS };

bool recomp_costume_menu_enabled(void);
bool recomp_costume_menu_keep_head(void);
int recomp_costume_menu_opacity(unsigned team);

/* Polls keyboard/gamepad suit controls, test hooks, and the overlay panel once
   per present. */
void recomp_costume_menu_poll(uint32_t present);

/* Records fighter f's observed girl for team tracking and returns the asset
   currently worn by fighter f (NULL for stock). */
RecompCostumeAsset *recomp_costume_menu_fighter_asset(unsigned f, unsigned slot,
    uint8_t ch, int girl, bool is_head, uint32_t present);

#endif
