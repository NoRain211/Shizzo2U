/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_JUKEBOX_H
#define DOA2U_RECOMP_JUKEBOX_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The Jukebox plays DOA2U's music from its disc, the albums
   tools/import_soundtrack.py imports from the player's own DOA3, DOA4, DOAXBV
   and Dimensions (<root>/jukebox/<album>/tracks.txt), and the player's own
   user_music/ files (USER album), and assigns any of them to the game's own
   music: each entry of the music table DOA2.xbe holds, which the game plays by
   file name from DOA2/bgm.afs. The mod loader serves bgm.afs with every entry
   in a slot big enough for any track (mod_loader.h), so an assignment is a new
   source for that slot from the track's next start. Assignments and rotation
   modes are kept in <root>/jukebox/assignments.txt.

   Its screen is a page of the game's own Options menu (pc_settings.c): a
   deck that shows and plays an album's tracks, over the music slots, which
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

/* The page's state, as rows the page chooses and confirms: the shown album,
   its highlighted track (confirm previews or stops it), the play mode, the
   music slot (confirm gives it the track), the slot's default (confirm puts
   its own music back), Import Disc (jukebox_import.h), Versus Music rotation,
   and Stage Music Random. */
enum {
    RECOMP_JUKEBOX_ALBUM, RECOMP_JUKEBOX_TRACK, RECOMP_JUKEBOX_MODE, RECOMP_JUKEBOX_SLOT,
    RECOMP_JUKEBOX_DEFAULT, RECOMP_JUKEBOX_IMPORT, RECOMP_JUKEBOX_VERSUS, RECOMP_JUKEBOX_STAGES,
    RECOMP_JUKEBOX_ROWS
};
void recomp_jukebox_page_opened(void);
void recomp_jukebox_page_closed(void);
unsigned recomp_jukebox_choices(unsigned row);
unsigned recomp_jukebox_choice(unsigned row);
void recomp_jukebox_choose(unsigned row, unsigned choice);
void recomp_jukebox_confirm(unsigned row);
/* A row's value in UTF-8: the album's tab, the mode's name, the import's state. */
const char *recomp_jukebox_value(unsigned row);

/* The music slots' names, and the shown album's tracks' (an empty album
   lists why it is empty). NULL past the end. */
const char *recomp_jukebox_slot_name(unsigned slot);
const char *recomp_jukebox_track_name(unsigned track);
/* What a slot plays: its assigned album and track (true), or its default
   track (false; album >= album count when a virtual slot has no default track
   imported). */
bool recomp_jukebox_slot_song(unsigned slot, unsigned *album, unsigned *track);
/* The song a slot was given, as "album - track"; NULL while it plays its own. */
const char *recomp_jukebox_slot_text(unsigned slot);
/* True while the shown album's track plays as a preview. */
bool recomp_jukebox_previewing(unsigned track);
/* What plays, as "album - track"; NULL while nothing does. */
const char *recomp_jukebox_playing(void);
/* An album's tab and how many tracks it has; NULL past the last album. */
const char *recomp_jukebox_album_name(unsigned album, unsigned *tracks);
/* What plays: the seconds of it heard, its length (to its loop's end when it
   loops) and the loops it has played. False while nothing plays. */
bool recomp_jukebox_progress(unsigned *seconds, unsigned *length, unsigned *loops);
/* What is heard as up to 16 levels of 0 to 1, low tones first; once a frame. */
void recomp_jukebox_levels(float *levels, unsigned bands);
/* The status line: the last action's note, or what the chosen slot plays. */
const char *recomp_jukebox_status(void);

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
