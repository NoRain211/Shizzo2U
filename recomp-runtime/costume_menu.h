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

#ifdef __cplusplus
extern "C" {
#endif

bool recomp_costume_menu_enabled(void);
/* Opens the player's suits, for this menu or a thread that needs its own
   handles: the DOAXBV recipes with their disc, then the DOAX2 pack. disc is
   NULL with only DOAX2 suits; false, with both NULL, when there are none. */
bool recomp_costume_menu_open_source(RecompSuitPack **pack, RecompSuitDisc **disc);
int recomp_costume_menu_girl(uint8_t character);
const char *recomp_costume_menu_item(unsigned index, int *girl, bool *favorite);
/* Stable (pack girl name, suit ID) for menu index `index`, or false if out of
   range. Workers that open their own pack handles resolve against this pair so
   catalog shifts (e.g. a disconnected DOAXBV disc) cannot draw the wrong suit. */
bool recomp_costume_menu_item_id(unsigned index, char girl_name[16], uint32_t *suit_id);
/* Original DOAXBV owner character (recomp_suit_origin) for pack entry `index`,
   or -1 when unknown. */
int recomp_costume_menu_item_origin(unsigned index);
/* Toggles a suit's favorite and saves it. Reverts and returns false when the
   favorites file cannot be written. */
bool recomp_costume_menu_star(int index);
/* Toggles a suit's favorite for the in-fight shortcuts, keeping the change
   for this session if saving fails. Returns whether it was saved. */
bool recomp_costume_menu_star_session(int index);
/* -1 selects stock, RECOMP_COSTUME_UNSET returns to the startup policy. A suit
   not built yet loads in the background and the fighter keeps what it wears
   until then. False when the suit is not this girl's or has failed to load. */
bool recomp_costume_menu_select(unsigned team, int girl, int index);
/* True once pack[index] has failed to build, which a background build can
   report after the select that asked for it. */
bool recomp_costume_menu_failed(int index);
void recomp_costume_menu_set_picker_active(unsigned team, bool active);
void recomp_costume_menu_reset_selection(void);
bool recomp_costume_menu_keep_head(void);
int recomp_costume_menu_opacity(unsigned team);

/* Online each player dresses only their own fighter: the one team the menu's
   keys edit, RECOMP_COSTUME_TEAMS for neither (a spectator), or -1 for both. */
void recomp_costume_menu_set_editable(int team);
/* What each girl on a team wears, by DOAXBV's own suit number, which both
   players' packs share: -1 stock, RECOMP_COSTUME_UNSET the startup policy. A
   suit this player's pack lacks is worn as stock. Neither loads a suit. */
void recomp_costume_menu_get_suits(unsigned team, int16_t suits[RECOMP_COSTUME_GIRLS]);
void recomp_costume_menu_wear_suits(unsigned team, const int16_t suits[RECOMP_COSTUME_GIRLS]);

/* Polls keyboard/gamepad suit controls, test hooks, and the overlay panel once
   per present. */
void recomp_costume_menu_poll(uint32_t present);

/* Records fighter f's observed girl for team tracking and returns the asset
   currently worn by fighter f (NULL for stock). */
RecompCostumeAsset *recomp_costume_menu_fighter_asset(unsigned f, unsigned slot,
    uint8_t ch, int girl, bool is_head, uint32_t present);

#ifdef __cplusplus
}
#endif

#endif
