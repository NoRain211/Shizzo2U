/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_USER_MUSIC_H
#define DOA2U_RECOMP_USER_MUSIC_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    RECOMP_USER_MUSIC_RATE = 44100,
    RECOMP_USER_MUSIC_FRAME_BYTES = 4,
    /* Largest single read, and the largest Jukebox audio submission. */
    RECOMP_USER_MUSIC_MAX_READ = 160000,
    RECOMP_USER_MUSIC_MAX_TRACKS = 500,
    RECOMP_USER_MUSIC_NAME_UNITS = 32
};
typedef struct RecompUserMusicTrack {
    uint32_t id, duration_ms;
} RecompUserMusicTrack;
typedef struct RecompUserMusicDecoder RecompUserMusicDecoder;

/* Runtime thread only. Scan once at startup; folder is the user_music folder,
   created when missing. Originals are opened read-only. No encoded or decoded
   cache is written. Without Media Foundation (Windows N editions) the catalog
   stays empty. Close every decoder before recomp_user_music_shutdown. */
void recomp_user_music_initialize(const char *folder);
void recomp_user_music_shutdown(void);
uint32_t recomp_user_music_count(void);
const RecompUserMusicTrack *recomp_user_music_track(uint32_t index);
/* UTF-8 display name (filename stem) and filename, or NULL past the catalog. */
const char *recomp_user_music_name(uint32_t index);
const char *recomp_user_music_file(uint32_t index);
RecompUserMusicDecoder *recomp_user_music_open(uint32_t id);
void recomp_user_music_close(RecompUserMusicDecoder *decoder);
/* Fills bytes (a multiple of RECOMP_USER_MUSIC_FRAME_BYTES, at most
   RECOMP_USER_MUSIC_MAX_READ) with signed 16-bit stereo PCM at
   RECOMP_USER_MUSIC_RATE. A short count means end of song; -1 means a decode
   error, after which the decoder fails until rewound. */
int recomp_user_music_read(RecompUserMusicDecoder *decoder, void *pcm, uint32_t bytes);
/* Returns to the start of the song. 1 on success, 0 on failure. */
int recomp_user_music_rewind(RecompUserMusicDecoder *decoder);

#ifdef __cplusplus
}
#endif
#endif
