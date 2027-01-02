/* SPDX-License-Identifier: GPL-3.0-or-later */
/* DOAX2 and DOAXBV headwear, glasses, wristwear and footwear: the catalog, what each girl
   of each team wears, and the built meshes. No DOA2U guest RAM or UI. */
#ifndef DOA2U_RECOMP_COSTUME_ACCESSORY_H
#define DOA2U_RECOMP_COSTUME_ACCESSORY_H

#include "costume_asset.h"
#include "costume_teams.h"

#include <stdbool.h>
#include <stdint.h>

/* An accessory's ID names it to other players online: its kind, then its
   place on the disc (tools/import_doax2_swimsuits.py), or from 250 on its
   place among DOAXBV's of the kind (tools/doaxbv_accessories.py). */
enum {
    RECOMP_ACCESSORY_HEAD,
    RECOMP_ACCESSORY_FACE,
    RECOMP_ACCESSORY_WRIST,
    RECOMP_ACCESSORY_FEET,
    RECOMP_ACCESSORY_KINDS,
    RECOMP_ACCESSORY_FIRST_ID = 2000,
    RECOMP_ACCESSORY_KIND_IDS = 500,
};

#ifdef __cplusplus
extern "C" {
#endif

/* Opens the player's DOAX2 pack and, with a DOAXBV disc to build them from,
   DOAXBV's recipes, for this module or a thread that needs its own handle;
   NULL without either. */
RecompSuitPack *recomp_accessory_open_pack(const RecompSuitDisc *disc);
bool recomp_accessory_enabled(void);
/* Accessory `index` of the catalog, NULL past its end. */
const char *recomp_accessory_item(unsigned index, int *girl, int *kind, int16_t *id);
const char *recomp_accessory_kind_name(int kind);

/* 0 is none. An ID this player's pack lacks is kept but not drawn. */
int16_t recomp_accessory_worn(unsigned team, int girl, int kind);
void recomp_accessory_wear(unsigned team, int girl, int kind, int16_t id);
/* Steps through none and every accessory of the kind. */
void recomp_accessory_step(unsigned team, int girl, int kind, int steps);
void recomp_accessory_describe(unsigned team, int girl, int kind, char *line, size_t size);
void recomp_accessory_reset(void);

/* What the fighter in `bank` shows, built on first use; NULL for nothing. */
RecompCostumeAsset *recomp_accessory_asset(unsigned bank, int girl, int kind);

#ifdef __cplusplus
}
#endif

#endif
