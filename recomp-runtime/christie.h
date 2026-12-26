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
bool recomp_christie_enabled(void);
/* Her costume for the active Time Attack Tag or Tag Battle ladder, kept
   outside the game's 15-slot stat-indexed table (0x8a388c). */
bool recomp_christie_tag_costume(uint8_t character, uint8_t *costume);
/* Run select_cancel_confirmation (0x11ff70) for a record, keeping a cancelled
   Random pick off Christie's replacement slot. Returns true when a cancelled
   Random pick was restored so callers do not treat the restored fighter as the
   cancelled selection. */
bool recomp_christie_cancel_confirmation(uint32_t record, RecompFunction original);
/* A hash of her installed files, 0 without them: netplay pairs only games
   with the same import. */
uint64_t recomp_christie_digest(void);
/* Her life-bar faces as runner sprites and her knock-back rows in runner
   memory: at each boot, after recomp_runner_assets_reset. */
void recomp_christie_install_assets(void);
/* Fired from select_state_choose_character (0x123760) while a local player is
   on the fighter grid in a mode whose stock grid includes Random. */
typedef void (*RecompSelectRandomHintHook)(bool visible);
void recomp_christie_set_random_hint_hook(RecompSelectRandomHintHook hook);
RecompFunction recomp_christie_lookup_manual(uint32_t guest_address);

#ifdef __cplusplus
}
#endif

#endif
