/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_LIVE_MUTE_H
#define DOA2U_RECOMP_LIVE_MUTE_H

/* The players this PC mutes, in <storage>/muted-players.txt: one
   "<16 hex digit XUID> <gamertag>" a line. The XUID is what mutes, so a new
   name does not get around it. Nothing goes to the matchmaker or the other
   player. live_chat.c drops their text and live_voice.c their voice. Call it
   on the runtime thread only. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Replaces the list with storage's; NULL or a missing file holds nobody. */
void recomp_live_mute_load(const char *storage);
bool recomp_live_mute_has(uint64_t xuid);
/* The muted player of this name, ignoring case. */
bool recomp_live_mute_find(const char *name, uint64_t *xuid);
/* Mutes or unmutes at once and saves the list. False when it was not saved, so
   the change ends with the game. A file that is there but cannot be read is
   never written over. */
bool recomp_live_mute_set(uint64_t xuid, const char *name, bool muted);
/* The muted names as "A, B, C", cut to size. */
void recomp_live_mute_names(char *out, size_t size);
bool recomp_live_mute_same_name(const char *a, const char *b);

#ifdef __cplusplus
}
#endif

#endif
