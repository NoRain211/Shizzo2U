/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_CUSTOM_STAGES_H
#define DOA2U_RECOMP_CUSTOM_STAGES_H

#include "runtime.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Custom stages (docs/stages.md, section 2). Each folder

     mods/<mod>/stages/<slug>/stage.json      manifest
     mods/<mod>/stages/<slug>/stage.xpr       unencrypted XPR0: header up to 6 MB, data up to 48 MB
     mods/<mod>/stages/<slug>/collision.bin   sub-area offset table and blocks,
                                              at most 512 KB

   takes one of the eight retail stage ids that have no files (66..70, 4, 6,
   22), in mod order (mods/order.txt, then by name) and then by folder name.
   Folders whose name starts with '.' or '_' are off. Every id stays below the
   game's 0x47 table bound, so tables nothing hooks still read in bounds. */

/* Reads the bundles under mods_root and logs what it finds; returns how many
   took an id. Replaces what an earlier install found. */
unsigned recomp_custom_stages_install(const char *mods_root);
void recomp_custom_stages_shutdown(void);
unsigned recomp_custom_stages_count(void);
bool recomp_custom_stage_is_custom(uint8_t stage_id);
/* The stage id of the index'th custom stage, or 0xff past the last and for a lower stage, which only a fall reaches. */
uint8_t recomp_custom_stage_id(unsigned index);
/* Once the game's image is in guest memory: tell it which stage lies below which. */
void recomp_custom_stages_write_partners(void);
/* The manifest's name, or NULL for a retail stage id. */
const char *recomp_custom_stage_name(uint8_t stage_id);
bool recomp_custom_stage_tag_allowed(uint8_t stage_id);
/* The retail stage whose Stage Select picture it shows, or 0xff for a retail id. */
uint8_t recomp_custom_stage_thumbnail(uint8_t stage_id);
/* Host path to a custom Stage Select PNG named in stage.json, or NULL. */
const char *recomp_custom_stage_thumb_path(uint8_t stage_id, bool widescreen);
/* Installed runner sprite ids for a custom stage's 4:3 and 16:9 Stage Select
   pictures; false when the stage falls back to thumbnail_stage_id. */
bool recomp_custom_stage_thumb_sprites(uint8_t stage_id, uint32_t *normal, uint32_t *wide);
void recomp_custom_stage_set_thumb_sprites(uint8_t stage_id, uint32_t normal, uint32_t wide);
/* Once a presented frame: feeds the sounds of the stage on screen. */
void recomp_custom_stages_frame(void);
/* A digest of every bundle's id and files (0 with none), for netplay pairing. */
uint64_t recomp_custom_stages_digest(void);
/* The stage loader, collision, render, transition, SFX, shadow, light and fog
   hooks, or NULL for other addresses. Retail stage ids, and every id while
   nothing is installed, run the lifted function unchanged. */
RecompFunction recomp_custom_stages_lookup_manual(uint32_t guest_address);
/* 0xd46f0 (bank_file) with an explicit fallback when the request is not for an
   installed custom stage, so callers can chain another 0xd46f0 hook (such as
   christie.c) without shadowing it. */
void recomp_custom_stages_sfx_bank_with_fallback(RecompFunction fallback);

#ifdef __cplusplus
}
#endif

#endif
