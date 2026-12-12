/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_CHRISTIE_H
#define DOA2U_RECOMP_CHRISTIE_H

#include "runtime.h"

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Christie (character 0x14) as a sixteenth fighter with her own slot on
   Character Select (christie.c). Off until installed and enabled, and the
   game is then unchanged. */
/* The folder of her imported files; false, and she stays off, unless her
   bank and at least one costume are there. */
bool recomp_christie_install(const char *folder);
void recomp_christie_set_enabled(bool enabled);
/* Her life-bar faces as runner sprites: at each boot, after recomp_runner_assets_reset. */
void recomp_christie_install_faces(void);
RecompFunction recomp_christie_lookup_manual(uint32_t guest_address);

#ifdef __cplusplus
}
#endif

#endif
