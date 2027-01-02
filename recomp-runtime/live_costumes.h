/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_LIVE_COSTUMES_H
#define DOA2U_RECOMP_LIVE_COSTUMES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Players with different costumes, or only one with Christie, in one Live
   room. Neither is in the netplay digest: runners tell each other what they
   have (never the files), and at Character Select both fighters build the same
   costume list from both players' outfits (recomp_extra_costumes_share).
   Christie is on the grid only when both have the same files for her, since
   she changes the fight. DOAXBV swimsuits go the same way: each player's runner
   says which one their fighter wears, and the others draw it from their own
   disc, or the costume under it. Everything runs on the game thread. */

/* After recomp_extra_costumes_install and recomp_christie_install_assets. */
void recomp_live_costumes_install(void);
void recomp_live_costumes_set_online(bool online);
/* Once a frame: asks new players what they have, tells this player what they
   are missing, and keeps a spectator's list the fighters'. */
void recomp_live_costumes_tick(uint64_t now_ms);

/* DOA TV relays a fight's header record to viewers who meet no fighter:
   picks are its (character, costume) pairs. The fighters' runner adds a note
   that names the extra outfits; the viewer's shows the ones it has. Show
   is NULL, or tells why this viewer cannot watch: the fight has a Christie, or
   an outfit with other bones than its stand-in's, that they do not. */
enum { RECOMP_LIVE_COSTUMES_NOTE = 160 };
size_t recomp_live_costumes_tv_note(const uint8_t *picks, unsigned fighters, uint8_t out[RECOMP_LIVE_COSTUMES_NOTE]);
const char *recomp_live_costumes_tv_show(const uint8_t *picks, unsigned fighters, const uint8_t *note, size_t size);

#ifdef __cplusplus
}
#endif

#endif
