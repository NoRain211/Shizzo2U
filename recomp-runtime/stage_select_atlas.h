/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_STAGE_SELECT_ATLAS_H
#define DOA2U_RECOMP_STAGE_SELECT_ATLAS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Runtime-decoded RGBA8 texture atlas of DOA2U's 23 stage select thumbnails
   (21 retail stages, Random at slot 21, and Miyama at slot 22). Decoded on
   demand from the user's game disc archive (no retail assets are stored in the
   repository) and 2x Catmull-Rom upscaled with clamped cell padding for crisp
   bilinear filtering inside arbitrary Voronoi crystal polygons. The cells after
   them hold the pictures of up to 8 custom stages, slots 23..30. */

enum {
    RECOMP_STAGE_ATLAS_SLOTS = 23,
    RECOMP_STAGE_ATLAS_CUSTOM_SLOTS = 8,
    RECOMP_STAGE_ATLAS_WIDTH = 1024,
    RECOMP_STAGE_ATLAS_HEIGHT = 1024,
    RECOMP_STAGE_ATLAS_COLS = 5,
    RECOMP_STAGE_ATLAS_CELL_W = 192,
    RECOMP_STAGE_ATLAS_CELL_H = 140,
    RECOMP_STAGE_ATLAS_PAD = 6,
    RECOMP_STAGE_ATLAS_ICON_W = 180,
    RECOMP_STAGE_ATLAS_ICON_H = 128,
};

typedef struct RecompStageAtlasUv {
    float u0, v0, u1, v1;
} RecompStageAtlasUv;

/* Sets the game disc root directory (called by runner.cpp at boot). Thread-safe. */
void recomp_stage_select_atlas_set_disc_root(const char *disc_root);

/* Decodes the stage select atlas from the configured disc root into a caller-
   provided RGBA8 buffer of size RECOMP_STAGE_ATLAS_WIDTH * RECOMP_STAGE_ATLAS_HEIGHT * 4.
   Returns true when all 23 stage icons were decoded cleanly. */
bool recomp_stage_select_atlas_build_rgba(uint8_t *rgba_out, size_t rgba_size);

/* Same as above, reading directly from an explicit AFS archive path (used by
   unit tests with synthetic XPR0/AFS archives). */
bool recomp_stage_select_atlas_build_from_afs(const char *afs_path, uint8_t *rgba_out, size_t rgba_size);

/* Gives a custom stage's slot its picture, ICON_W * ICON_H ARGB pixels, for the
   atlases built from then on. Thread-safe; call at boot. */
void recomp_stage_select_atlas_set_picture(uint8_t slot, const uint32_t *argb);

/* Returns the clamped UV rectangle inside the 1024x1024 atlas for stage entry
   index `slot` (0..20 retail stages, 21 Random, 22 Miyama, 23..30 custom ones;
   one without a picture gets Random's). */
RecompStageAtlasUv recomp_stage_select_atlas_uv(uint8_t slot);

#ifdef __cplusplus
}
#endif

#endif
