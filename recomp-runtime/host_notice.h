/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_HOST_NOTICE_H
#define DOA2U_RECOMP_HOST_NOTICE_H

/* One short line over the picture for a few seconds, in a session or not: a
   newer release, or a player on another build. Lives strictly in host memory
   (never touches guest RAM or rollback snapshots). */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    RECOMP_HOST_NOTICE_TEXT = 192,
    RECOMP_HOST_NOTICE_HOLD_MS = 8000,
    RECOMP_HOST_NOTICE_FADE_MS = 1000,
};

void recomp_host_notice_show(const char *text, uint64_t now_ms);
/* A release someone else reports. Shown when it is newer than RECOMP_VERSION
   (tools/run_game.py) and than one reported before; ignored without that
   variable, as in a source checkout or with the update check off. */
void recomp_host_notice_update(const char *version, uint64_t now_ms);
/* The player entered DOA ONLINE: shows a known update again. */
void recomp_host_notice_online(uint64_t now_ms);
/* Once per presented frame: looks each second, for the first minute, for the
   version run_game.py's background check writes to RECOMP_UPDATE_NOTICE. */
void recomp_host_notice_frame(uint64_t now_ms);
/* The line and its opacity (0-1) now; false when nothing shows. Any thread. */
bool recomp_host_notice_current(char *text, size_t size, float *alpha, uint64_t now_ms);

#ifdef __cplusplus
}
#endif

#endif
