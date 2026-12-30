/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_BIG_XPR_H
#define DOA2U_RECOMP_BIG_XPR_H

#include "runtime.h"
#include "xbox_memory_layout.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A mod's fighter model (.xpr) may be larger than the 2 MiB slot the game
   reads each one into. mod_loader.c serves such a file as its header alone
   (resources, objects, materials, indices), which still fits; when the game
   loads the file, its data section (vertices, textures) is read into a guest
   block of its own and the header's offsets are turned to reach it. The table
   of blocks is part of the rewind state, and guest RAM snapshots cover the
   blocks themselves up to recomp_big_xpr_ram_end(). */
enum {
    RECOMP_BIG_XPR_SLOT_BYTES = 0x00200000u,
    RECOMP_BIG_XPR_MAX_LOADED = 8u,
    RECOMP_BIG_XPR_MAX_DATA = (RECOMP_XBOX_RAM_SIZE - XBOX_MOD_RAM_BASE) / RECOMP_BIG_XPR_MAX_LOADED,
};

void recomp_big_xpr_reset(void);
/* The guest RAM offset past every block a model was ever placed in; the
   retail 64 MB until the first. Nothing has written the RAM from there on. */
size_t recomp_big_xpr_ram_end(void);
RecompFunction recomp_big_xpr_lookup_manual(uint32_t guest_address);

/* The table's state in the rewind table (synctest_modules.c), beside kernel
   memory and the heap: where each block is registered, its sizes and the mod
   file it holds, with the read notes. */
size_t recomp_big_xpr_state_size(void);
void recomp_big_xpr_state_save(void *state);
void recomp_big_xpr_state_restore(const void *state);

#ifdef __cplusplus
}
#endif

#endif
