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
/* The host path of one of her costume files by its game file ID; false for
   any other file, or while she is off. */
bool recomp_christie_costume_file(uint16_t file_id, char *path, size_t size);
/* Her costume for the active Time Attack Tag or Tag Battle ladder, kept
   outside the game's 15-slot stat-indexed table (0x8a388c). */
bool recomp_christie_tag_costume(uint8_t character, uint8_t *costume);
/* Run select_cancel_confirmation (0x11ff70) for a record, keeping a cancelled
   Random pick off Christie's replacement slot. Returns true when a cancelled
   Random pick was restored so callers do not treat the restored fighter as the
   cancelled selection. */
bool recomp_christie_cancel_confirmation(uint32_t record, RecompFunction original);
/* Runs battle_select_next_opponent (0xcced0) with her among Time Attack's and
   Tag Battle's opponents. It tail-jumps to each mode's picker, past the manual
   lookup, and stage_select.c binds it, so that calls this. */
void recomp_christie_select_opponent(void);
/* A hash of her installed files, 0 without them: she is playable online only
   when both players' match (live_costumes.h). */
uint64_t recomp_christie_digest(void);
/* The path of one of her outfits' CATs; false when she has no such outfit. */
bool recomp_christie_cat(unsigned costume, char *path, size_t size);
/* On or off between matches, with the game's tables: a Live match has her only
   when both players do. Rewrites her costume tables, so the caller publishes
   extra_costumes' again. */
void recomp_christie_set_matched(bool on);
/* Called with the select mode as each Character Select grid is about to be built. */
typedef void (*RecompSelectGridHook)(uint32_t mode);
void recomp_christie_set_grid_hook(RecompSelectGridHook hook);
/* Her life-bar faces as runner sprites and her knock-back rows in runner
   memory: at each boot, after recomp_runner_assets_reset. */
void recomp_christie_install_assets(void);
/* Runner memory for her one-entry multi-angle KO replay list (ko_replay.c),
   u16 move and 0xffff; 0 while she is off. */
uint32_t recomp_christie_ko_replay_list(void);
/* Fired from select_state_choose_character (0x123760) while a local player is
   on the fighter grid in a mode whose stock grid includes Random. */
typedef void (*RecompSelectRandomHintHook)(bool visible);
void recomp_christie_set_random_hint_hook(RecompSelectRandomHintHook hook);
RecompFunction recomp_christie_lookup_manual(uint32_t guest_address);

#ifdef __cplusplus
}
#endif

#endif
