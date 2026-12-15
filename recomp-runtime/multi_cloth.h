/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Native DOA4 MULTI_CLOTH solver for offline add-on costumes.
   Loads a companion <costume>.mcl file beside a converted .cat when the game
   initialises a fighter's physics (0x587f0), then steps Verlet/PBD cloth
   sheets with DOA4 capsule/sphere/ellipsoid/OBB bone colliders and smooth
   normal recomputation at the end of fighter_render_task (0x5a740). */
#ifndef RECOMP_MULTI_CLOTH_H
#define RECOMP_MULTI_CLOTH_H

#include "runtime.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    RECOMP_MULTI_CLOTH_MAGIC = 0x304c434du, /* "MCL0" */
    RECOMP_MULTI_CLOTH_VERSION = 1u,
    RECOMP_MULTI_CLOTH_SLOTS = 4u,
    RECOMP_MULTI_CLOTH_MAX_LAYERS = 16u,
};

/* Records a costume .cat loaded into guest RAM so physics init (0x587f0) can
   resolve its sibling .mcl file. */
void recomp_multi_cloth_note_cat(uint32_t guest_address, uint32_t size, const char *cat_path);

/* Disables native multi-cloth during online sessions (rollback does not
   snapshot host-side multi-cloth buffers). */
void recomp_multi_cloth_set_online(bool online);

/* Releases all loaded multi-cloth state. */
void recomp_multi_cloth_reset(void);

/* Returns the manual hooks for 0x587f0 (physics init) and 0x5a740 (render task). */
RecompFunction recomp_multi_cloth_lookup_manual(uint32_t guest_address);

/* Direct helpers for unit tests. */
bool recomp_multi_cloth_load_bytes(unsigned slot, const uint8_t *data, size_t size);
void recomp_multi_cloth_step_slot(unsigned bone_slot, unsigned phys_slot, bool force_reset);

#ifdef __cplusplus
}
#endif

#endif
