/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Small full-figure pictures of costumes for the Character Select browser,
   drawn on the CPU from the player's own model files by one background
   thread and kept in memory only. No GPU or UI dependencies. */
#ifndef DOA2U_RECOMP_COSTUME_PICTURE_H
#define DOA2U_RECOMP_COSTUME_PICTURE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    RECOMP_COSTUME_PICTURE_WIDTH = 128,
    RECOMP_COSTUME_PICTURE_HEIGHT = 256,
    RECOMP_COSTUME_PICTURE_BYTES = RECOMP_COSTUME_PICTURE_WIDTH * RECOMP_COSTUME_PICTURE_HEIGHT * 4,
    RECOMP_COSTUME_PICTURE_WANTED = 36, /* most pictures one side can ask for */
};

/* A key names one costume of one fighter; zero names nothing. Extra IDs are
   this player's own: an online match's shared list renumbers them, so its
   Character Select, which has no browser, must not ask for pictures by ID. */
static inline uint32_t recomp_costume_picture_suit_key(uint8_t character, unsigned pack_index)
{
    return 0x80000000u | (uint32_t)(character & 0x3fu) << 24 | (pack_index & 0xffffu);
}
static inline uint32_t recomp_costume_picture_accessory_key(uint8_t character, unsigned pack_index)
{
    return recomp_costume_picture_suit_key(character, pack_index) | 0x10000u;
}
static inline uint32_t recomp_costume_picture_costume_key(uint8_t character, uint8_t raw_id)
{
    return 0xc0000000u | (uint32_t)(character & 0x3fu) << 24 | raw_id;
}

/* Game thread, once a frame while side (0 or 1) browses: the pictures it
   wants, most wanted first. Replaces that side's earlier list, so pictures
   scrolled past are never drawn. A count of 0 stops the work. */
void recomp_costume_picture_want(unsigned side, const uint32_t *keys, unsigned count);

typedef enum RecompCostumePictureState {
    RECOMP_COSTUME_PICTURE_PENDING,
    RECOMP_COSTUME_PICTURE_READY,
    RECOMP_COSTUME_PICTURE_FAILED,
} RecompCostumePictureState;

/* Any thread. When READY, copies RECOMP_COSTUME_PICTURE_BYTES of top-down
   R8G8B8A8 with straight alpha and a transparent background to rgba. */
RecompCostumePictureState recomp_costume_picture_copy(uint32_t key, uint8_t *rgba);

/* Stops and joins the thread; safe when it never started. */
void recomp_costume_picture_shutdown(void);

#ifdef __cplusplus
}
#endif

#endif
