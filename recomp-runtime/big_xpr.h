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
   block of its own and the header's offsets are turned to reach it. */
enum {
    RECOMP_BIG_XPR_SLOT_BYTES = 0x00200000u,
    RECOMP_BIG_XPR_MAX_LOADED = 8u,
    RECOMP_BIG_XPR_MAX_DATA = (RECOMP_XBOX_RAM_SIZE - XBOX_MOD_RAM_BASE) / RECOMP_BIG_XPR_MAX_LOADED,
};

void recomp_big_xpr_reset(void);
RecompFunction recomp_big_xpr_lookup_manual(uint32_t guest_address);

#ifdef __cplusplus
}
#endif

#endif
