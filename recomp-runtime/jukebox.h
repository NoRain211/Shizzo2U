/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_JUKEBOX_H
#define DOA2U_RECOMP_JUKEBOX_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The Jukebox plays DOA2U's music from its disc and the albums
   tools/import_soundtrack.py imports from the player's own DOA3, DOA4 and DOAXBV
   (<private>/jukebox/<album>/tracks.txt), and assigns any of them to the
   game's own music: each entry of the music table DOA2.xbe holds, which the
   game plays by file name from DOA2/bgm.afs. The mod loader serves bgm.afs
   with every entry in a slot big enough for any track (mod_loader.h), so an
   assignment is a new source for that slot from the track's next start.
   Assignments are kept in <private>/jukebox/assignments.txt.

   Its screen is a page of the game's own Options menu (pc_settings.c), which
   the main menu's JUKEBOX entry opens (menu_quit.c). All calls but the mod
   loader's start hook are on the game thread. */

/* Once, before the mod loader installs: reads the albums and returns the
   largest track, which every bgm.afs slot must hold. */
uint64_t recomp_jukebox_prepare(const char *disc_root, const char *private_dir);
/* Each boot, after the mod loader: applies the saved assignments. */
void recomp_jukebox_install(bool online);
/* Live logon disables archive replacements and previews. A host-side
   Online theme can keep playing over the game's unchanged music. */
void recomp_jukebox_set_online(bool online);

/* The main menu's entry asks for the page; the Options menu opens it at its
   next update and takes the request. */
void recomp_jukebox_request_page(void);
bool recomp_jukebox_take_request(void);

/* The page's rows: Album, Track, Play Mode, Music Slot, Slot Plays, Import
   Disc (jukebox_import.h), Versus Music, Stage Music. */
enum { RECOMP_JUKEBOX_ROWS = 8 };
void recomp_jukebox_page_opened(void);
void recomp_jukebox_page_closed(void);
const char *recomp_jukebox_label(unsigned row);
unsigned recomp_jukebox_choices(unsigned row);   /* left/right steps through these */
unsigned recomp_jukebox_choice(unsigned row);
void recomp_jukebox_choose(unsigned row, unsigned choice);
void recomp_jukebox_confirm(unsigned row);
/* What a slot plays: its assigned album and track (true), or its default
   track (false; album >= album count when a virtual slot has no default track
   imported). */
bool recomp_jukebox_slot_song(unsigned slot, unsigned *album, unsigned *track);
/* UTF-8, to show beside the row's label; and the help line for a row. */
const char *recomp_jukebox_value(unsigned row);
const char *recomp_jukebox_help(unsigned row);

/* Once a frame: feeds the output, and takes up an import that ended. */
void recomp_jukebox_pump(void);
/* Runner exit: stops playback and shuts down the user_music decoder. */
void recomp_jukebox_shutdown(void);

/* Read-only guest observers (program_manual.c) and rollback gate
   (netplay_session.cpp) for Versus/Online Versus music rotation and CPU
   opponent themes without a DOA2U bgm.afs slot. */
void recomp_jukebox_versus_select_bgm(uint8_t bgm_id);
void recomp_jukebox_cpu_opponent_select_bgm(uint8_t bgm_id, uint8_t character);
void recomp_jukebox_music_start(int32_t bgm_id, uint32_t dsb_handle);
void recomp_jukebox_set_rollback_replaying(bool replaying);

#ifdef __cplusplus
}
#endif

#endif
