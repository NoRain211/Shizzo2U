/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_COSTUME_INJECT_H
#define DOA2U_RECOMP_COSTUME_INJECT_H

#include "d3d8_draw_adapter.h"
#include "d3d_presenter.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* DOAXBV swimsuits on DOA2U's shared female fighters (Kasumi, Tina, Helena,
   Lei Fang, Ayane, Hitomi). Each girl wears her DOAXBV body and swimsuit from
   the neck down while keeping her own DOA2U head, face, eyes, hair and hair
   physics. Suits are built on demand from the recipe pack (RECOMP_COSTUME_PACK)
   and the player's own DOAXBV disc (RECOMP_DOAXBV_DISC); no DOAXBV data ships.
   Rendering stays purely host-side so guest memory and rollback determinism are
   untouched. */

#ifdef __cplusplus
extern "C" {
#endif

/* Installs the draw intercept when both the recipe pack and DOAXBV disc are
   usable. Safe to call once at runner startup; purely host-side (no guest RAM
   writes), so it remains safe in rollback netplay and SyncTest. */
void recomp_costume_inject_install(void);
bool recomp_costume_inject_enabled(void);
/* Clears per-present pass caches after a rewind so a replayed or post-stop
   frame redraws the suit on the same swap_counter. */
void recomp_costume_inject_reset_present_cache(void);

/* Draw intercept registered with d3d8_draw_adapter.c. Returns true when the
   draw belongs to a replaced fighter's body and must be skipped. */
bool recomp_costume_inject_draw(uint32_t vertex_data, const float world[16],
    const float view[16], const float projection[16],
    const RecompD3dPresenterDrawCommand *template_draw,
    const float *template_material /* D3DMATERIAL8, 17 floats, or NULL */,
    const RecompD3d8SceneLights *scene_lights /* or NULL */);

/* Draws the last fighter pass's accessories; installed as
   recomp_d3d8_intercept_flush_hook. */
void recomp_costume_inject_flush(void);

/* Free camera / photo mode integration: resolve a fighter bank to its swimsuit
   menu bank (identical outside Story cutscenes; Story cutscenes can put the
   player in the opposing slot's team), browse that bank's suit (0-3), and
   describe or check whether a suit change is still pending. */
unsigned recomp_costume_inject_menu_bank(unsigned fighter);
void recomp_costume_inject_browse(unsigned bank, int steps);
bool recomp_costume_inject_describe(unsigned bank, char *line, size_t size);
bool recomp_costume_inject_pending(unsigned bank);
bool recomp_costume_inject_menu_open(void);

#ifdef __cplusplus
}
#endif

#endif
