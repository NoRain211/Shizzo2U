/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Native DOA4 MULTI_CLOTH solver for add-on costumes (offline and online).
   Loads a companion <costume>.mcl file beside a converted .cat when the game
   initialises a fighter's physics (0x587f0), then steps Verlet/PBD cloth
   sheets with DOA4 capsule/sphere/ellipsoid/OBB bone colliders and smooth
   normal recomputation at the end of fighter_render_task (0x5a740).
   Version 2 files instead hold bone-chain layers (DOA5 hair and skirts):
   Verlet chain links with angle limits and capsule colliders, which skin
   their objects' vertices with up to four node weights each. */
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
    RECOMP_MULTI_CLOTH_CHAIN_VERSION = 2u, /* bone-chain layers with skinned objects */
    RECOMP_MULTI_CLOTH_SLOTS = 4u,
    RECOMP_MULTI_CLOTH_MAX_LAYERS = 16u,
};

/* Records a costume .cat loaded into guest RAM so physics init (0x587f0) can
   resolve its sibling .mcl file. */
void recomp_multi_cloth_note_cat(uint32_t guest_address, uint32_t size, const char *cat_path);

/* Releases all loaded multi-cloth state. */
void recomp_multi_cloth_reset(void);

/* Runs fighter physics init (0x587f0) through an optional base hook (such as
   fighter_props's cutscene-prop fallback) and then loads any sibling .mcl. */
void recomp_multi_cloth_physics_init_with_base(RecompFunction base);

/* Runs the fighter render task (0x5a740) through an optional base hook (such as
   live_fight's hidden-frame skip-draw wrapper) and then steps loaded multi-cloth,
   except on hidden rerun frames that skip draws (recomp_live_skip_hidden_draw). */
void recomp_multi_cloth_render_task_with_base(RecompFunction base);

/* Marks the next render task as a hidden rollback rerun: chain layers then
   step their state but leave the vertex buffers to the next drawn frame. */
void recomp_multi_cloth_set_hidden_frame(bool hidden);

/* Returns the manual hooks for 0x587f0 (physics init) and 0x5a740 (render task). */
RecompFunction recomp_multi_cloth_lookup_manual(uint32_t guest_address);

/* Rollback / SyncTest snapshot interface for host-side cloth physics buffers.
   State blocks must be zero-initialized before their first save; saving into a
   previously saved block frees the blob it held, and release must precede
   freeing a saved block. While recomp_live_skips_hidden_draws(), a save keeps
   only the costume generations and any reset still to apply. */
size_t recomp_multi_cloth_state_size(void);
/* `state` must be zero-initialized on first call or previously populated by
   recomp_multi_cloth_state_save(). */
void recomp_multi_cloth_state_save(void *state);
void recomp_multi_cloth_state_restore(const void *state);
bool recomp_multi_cloth_state_equal(const void *left, const void *right, size_t size);
bool recomp_multi_cloth_state_restorable(const void *state, size_t size);
void recomp_multi_cloth_state_release(void *state);

/* Direct helpers for unit tests. */
bool recomp_multi_cloth_load_bytes(unsigned slot, const uint8_t *data, size_t size);
void recomp_multi_cloth_step_slot(unsigned bone_slot, unsigned phys_slot, bool force_reset);

#ifdef __cplusplus
}
#endif

#endif
