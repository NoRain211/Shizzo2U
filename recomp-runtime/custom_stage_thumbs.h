/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_CUSTOM_STAGE_THUMBS_H
#define DOA2U_RECOMP_CUSTOM_STAGE_THUMBS_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Stage Select thumbnails for custom stages (docs/stages.md, section 2.1).
   Each custom stage that names thumbnail_4x3 and/or thumbnail_16x9 in stage.json
   gets a pair of 128x64 swizzled A8R8G8B8 runner sprites (90x64 visible rect,
   masked with DOA2U's rounded corners) stored in XBOX_STAGE_THUMB_BASE.
   Stages without custom pictures keep their thumbnail_stage_id fallback. */

enum {
    RECOMP_STAGE_THUMB_WIDTH = 90u,
    RECOMP_STAGE_THUMB_HEIGHT = 64u,
    RECOMP_STAGE_THUMB_TEX_LOG_W = 7u, /* 128 */
    RECOMP_STAGE_THUMB_TEX_LOG_H = 6u, /* 64 */
    RECOMP_STAGE_THUMB_TEX_W = 1u << RECOMP_STAGE_THUMB_TEX_LOG_W,
    RECOMP_STAGE_THUMB_TEX_H = 1u << RECOMP_STAGE_THUMB_TEX_LOG_H,
    RECOMP_STAGE_THUMB_TEX_BYTES = RECOMP_STAGE_THUMB_TEX_W * RECOMP_STAGE_THUMB_TEX_H * 4u,
};

/* Loads custom stage PNG thumbnails into XBOX_STAGE_THUMB_BASE and registers
   their runner sprite ids on each stage. Call at boot after
   recomp_runner_assets_reset() and recomp_custom_stages_install(). */
void recomp_custom_stage_thumbs_install(void);

/* Resamples a row-major square-pixel ARGB8888 image into a 128x64 Stage Select
   texture buffer (90x64 picture at top-left, center-cropped to 90:64 for 4:3
   or 120:64 for 16:9 anamorphic squeeze, with DOA2U's rounded-corner alpha). */
void recomp_custom_stage_thumb_build(const uint32_t *src, uint32_t src_w, uint32_t src_h,
    bool widescreen, uint32_t out_tex[RECOMP_STAGE_THUMB_TEX_W * RECOMP_STAGE_THUMB_TEX_H]);

/* Decodes a PNG file into freshly malloc()'d row-major ARGB8888 pixels. */
bool recomp_custom_stage_thumb_read_png(const char *path, uint32_t **out_pixels,
    uint32_t *out_width, uint32_t *out_height);

#ifdef __cplusplus
}
#endif

#endif
