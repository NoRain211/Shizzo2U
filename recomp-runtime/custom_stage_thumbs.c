/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "custom_stage_thumbs.h"
#include "custom_stages.h"
#include "overlay_stage_select.h"
#include "runner_assets.h"
#include "stage_select_atlas.h"
#include "xbox_memory_layout.h"

#include <SDL3/SDL.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    CUSTOM_STAGE_THUMB_MAX_STAGES = 8u,
    PNG_MAX_SIDE = 4096u,
    PNG_MAX_PIXELS = 4096u * 4096u,
};

/* Exact 4x4 rounded-corner alpha mask measured from DOA2U spStgsel.xpr
   (identical across all 4:3, 16:9 and Random 90x64 thumbnails). */
static const uint8_t CORNER_ALPHA[4][4] = {
    {  0u,  70u, 146u, 206u},
    { 70u, 206u, 255u, 255u},
    {146u, 255u, 255u, 255u},
    {206u, 255u, 255u, 255u},
};

static uint32_t read_be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | (uint32_t)p[3];
}

static uint8_t clamp_u8(double v)
{
    if (v <= 0.0) return 0u;
    if (v >= 255.0) return 255u;
    return (uint8_t)(v + 0.5);
}

static uint32_t sample_bilinear(const uint32_t *src, uint32_t w, uint32_t h, double fx, double fy)
{
    if (fx < 0.0) fx = 0.0;
    if (fy < 0.0) fy = 0.0;
    if (fx > (double)(w - 1u)) fx = (double)(w - 1u);
    if (fy > (double)(h - 1u)) fy = (double)(h - 1u);
    const uint32_t x0 = (uint32_t)fx, y0 = (uint32_t)fy;
    const uint32_t x1 = x0 + 1u < w ? x0 + 1u : x0;
    const uint32_t y1 = y0 + 1u < h ? y0 + 1u : y0;
    const double tx = fx - (double)x0, ty = fy - (double)y0;
    const double weights[4] = {(1.0 - tx) * (1.0 - ty), tx * (1.0 - ty), (1.0 - tx) * ty, tx * ty};
    const uint32_t px[4] = {src[y0 * w + x0], src[y0 * w + x1], src[y1 * w + x0], src[y1 * w + x1]};
    double r = 0.0, g = 0.0, b = 0.0, a = 0.0, wa = 0.0;
    for (unsigned k = 0u; k < 4u; ++k) {
        const double pa = (double)((px[k] >> 24) & 255u);
        const double w_rgb = weights[k] * pa;
        a += weights[k] * pa;
        wa += w_rgb;
        r += w_rgb * (double)((px[k] >> 16) & 255u);
        g += w_rgb * (double)((px[k] >> 8) & 255u);
        b += w_rgb * (double)(px[k] & 255u);
    }
    const uint8_t oa = clamp_u8(a);
    if (wa <= 0.0) return 0u;
    return (uint32_t)oa << 24 | (uint32_t)clamp_u8(r / wa) << 16 |
           (uint32_t)clamp_u8(g / wa) << 8 | (uint32_t)clamp_u8(b / wa);
}

static uint32_t sample_box(const uint32_t *src, uint32_t w, uint32_t h,
    double x0, double y0, double x1, double y1)
{
    if (x1 - x0 < 1.0 || y1 - y0 < 1.0)
        return sample_bilinear(src, w, h, 0.5 * (x0 + x1) - 0.5, 0.5 * (y0 + y1) - 0.5);
    const uint32_t ix0 = x0 > 0.0 ? (uint32_t)floor(x0) : 0u;
    const uint32_t iy0 = y0 > 0.0 ? (uint32_t)floor(y0) : 0u;
    uint32_t ix1 = (uint32_t)ceil(x1);
    uint32_t iy1 = (uint32_t)ceil(y1);
    if (ix1 > w) ix1 = w;
    if (iy1 > h) iy1 = h;
    double r = 0.0, g = 0.0, b = 0.0, a = 0.0, area = 0.0, wa = 0.0;
    for (uint32_t y = iy0; y < iy1; ++y) {
        const double oy = fmin((double)(y + 1u), y1) - fmax((double)y, y0);
        if (oy <= 0.0) continue;
        for (uint32_t x = ix0; x < ix1; ++x) {
            const double ox = fmin((double)(x + 1u), x1) - fmax((double)x, x0);
            if (ox <= 0.0) continue;
            const double weight = ox * oy;
            const uint32_t p = src[y * w + x];
            const double pa = (double)((p >> 24) & 255u);
            const double w_rgb = weight * pa;
            area += weight;
            a += weight * pa;
            wa += w_rgb;
            r += w_rgb * (double)((p >> 16) & 255u);
            g += w_rgb * (double)((p >> 8) & 255u);
            b += w_rgb * (double)(p & 255u);
        }
    }
    if (area <= 0.0 || wa <= 0.0) return 0u;
    return (uint32_t)clamp_u8(a / area) << 24 | (uint32_t)clamp_u8(r / wa) << 16 |
           (uint32_t)clamp_u8(g / wa) << 8 | (uint32_t)clamp_u8(b / wa);
}

/* Center-crops square-pixel art to an aspect and resamples it, so nothing stretches. */
static void resample(const uint32_t *src, uint32_t src_w, uint32_t src_h, double target_aspect,
    uint32_t *out, uint32_t w, uint32_t h, uint32_t pitch)
{
    const double src_aspect = (double)src_w / (double)src_h;
    double crop_w = (double)src_w, crop_h = (double)src_h;
    if (src_aspect > target_aspect) crop_w = (double)src_h * target_aspect;
    else if (src_aspect < target_aspect) crop_h = (double)src_w / target_aspect;
    const double crop_x0 = 0.5 * ((double)src_w - crop_w);
    const double crop_y0 = 0.5 * ((double)src_h - crop_h);
    for (uint32_t dy = 0u; dy < h; ++dy) {
        const double sy0 = crop_y0 + crop_h * (double)dy / (double)h;
        const double sy1 = crop_y0 + crop_h * (double)(dy + 1u) / (double)h;
        for (uint32_t dx = 0u; dx < w; ++dx) {
            const double sx0 = crop_x0 + crop_w * (double)dx / (double)w;
            const double sx1 = crop_x0 + crop_w * (double)(dx + 1u) / (double)w;
            out[dy * pitch + dx] = sample_box(src, src_w, src_h, sx0, sy0, sx1, sy1);
        }
    }
}

void recomp_custom_stage_thumb_build(const uint32_t *src, uint32_t src_w, uint32_t src_h,
    bool widescreen, uint32_t out_tex[RECOMP_STAGE_THUMB_TEX_W * RECOMP_STAGE_THUMB_TEX_H])
{
    memset(out_tex, 0, RECOMP_STAGE_THUMB_TEX_BYTES);
    if (src == NULL || src_w == 0u || src_h == 0u) return;
    /* DOA2U draws every thumbnail as a 90x64 virtual-pixel quad, stretched 4/3x
       horizontally in 16:9 (120x64 on screen). */
    resample(src, src_w, src_h, widescreen
        ? (double)(RECOMP_STAGE_THUMB_WIDTH * 4u) / (double)(RECOMP_STAGE_THUMB_HEIGHT * 3u)
        : (double)RECOMP_STAGE_THUMB_WIDTH / (double)RECOMP_STAGE_THUMB_HEIGHT,
        out_tex, RECOMP_STAGE_THUMB_WIDTH, RECOMP_STAGE_THUMB_HEIGHT, RECOMP_STAGE_THUMB_TEX_W);
    for (uint32_t cy = 0u; cy < 4u; ++cy)
        for (uint32_t cx = 0u; cx < 4u; ++cx)
            for (unsigned corner = 0u; corner < 4u; ++corner) {
                const uint32_t x = (corner & 1u) != 0u ? RECOMP_STAGE_THUMB_WIDTH - 1u - cx : cx;
                const uint32_t y = (corner & 2u) != 0u ? RECOMP_STAGE_THUMB_HEIGHT - 1u - cy : cy;
                uint32_t *p = &out_tex[y * RECOMP_STAGE_THUMB_TEX_W + x];
                *p = (*p & 0x00ffffffu) | ((*p >> 24) * CORNER_ALPHA[cy][cx] + 127u) / 255u << 24;
            }
}

bool recomp_custom_stage_thumb_read_png(const char *path, uint32_t **out_pixels,
    uint32_t *out_width, uint32_t *out_height)
{
    if (path == NULL || path[0] == '\0' || out_pixels == NULL || out_width == NULL || out_height == NULL)
        return false;
    *out_pixels = NULL;
    *out_width = 0u;
    *out_height = 0u;
    /* Validate PNG signature and IHDR dimensions before SDL_LoadPNG allocates. */
    FILE *file = fopen(path, "rb");
    if (file == NULL) {
        fprintf(stderr, "recomp stages: %s: missing thumbnail\n", path);
        return false;
    }
    uint8_t header[24];
    const size_t got = fread(header, 1u, sizeof header, file);
    fclose(file);
    static const char png_sig[8] = "\x89PNG\r\n\x1a\n";
    if (got != sizeof header || memcmp(header, png_sig, 8u) != 0 ||
        read_be32(header + 8u) != 13u || memcmp(header + 12u, "IHDR", 4u) != 0) {
        fprintf(stderr, "recomp stages: %s: not a valid PNG\n", path);
        return false;
    }
    const uint32_t ihdr_w = read_be32(header + 16u), ihdr_h = read_be32(header + 20u);
    if (ihdr_w == 0u || ihdr_h == 0u || ihdr_w > PNG_MAX_SIDE || ihdr_h > PNG_MAX_SIDE ||
        (uint64_t)ihdr_w * ihdr_h > PNG_MAX_PIXELS) {
        fprintf(stderr, "recomp stages: %s: %ux%u exceeds thumbnail limit (%ux%u)\n",
            path, ihdr_w, ihdr_h, (unsigned)PNG_MAX_SIDE, (unsigned)PNG_MAX_SIDE);
        return false;
    }
    SDL_Surface *loaded = SDL_LoadPNG(path);
    if (loaded == NULL) {
        fprintf(stderr, "recomp stages: %s: %s\n", path, SDL_GetError());
        return false;
    }
    const uint32_t w = loaded->w > 0 ? (uint32_t)loaded->w : 0u;
    const uint32_t h = loaded->h > 0 ? (uint32_t)loaded->h : 0u;
    if (w == 0u || h == 0u || w > PNG_MAX_SIDE || h > PNG_MAX_SIDE || (uint64_t)w * h > PNG_MAX_PIXELS) {
        SDL_DestroySurface(loaded);
        return false;
    }
    SDL_Surface *argb = loaded;
    if (loaded->format != SDL_PIXELFORMAT_ARGB8888) {
        argb = SDL_ConvertSurface(loaded, SDL_PIXELFORMAT_ARGB8888);
        SDL_DestroySurface(loaded);
        if (argb == NULL) {
            fprintf(stderr, "recomp stages: %s: %s\n", path, SDL_GetError());
            return false;
        }
    }
    uint32_t *pixels = malloc((size_t)w * h * sizeof *pixels);
    if (pixels == NULL) {
        SDL_DestroySurface(argb);
        return false;
    }
    for (uint32_t y = 0u; y < h; ++y)
        memcpy(pixels + (size_t)y * w, (const uint8_t *)argb->pixels + (size_t)y * (size_t)argb->pitch,
            (size_t)w * sizeof *pixels);
    SDL_DestroySurface(argb);
    *out_pixels = pixels;
    *out_width = w;
    *out_height = h;
    return true;
}

void recomp_custom_stage_thumbs_install(void)
{
    const unsigned count = recomp_custom_stages_count();
    if (count == 0u) return;
    _Static_assert(CUSTOM_STAGE_THUMB_MAX_STAGES * 2u * RECOMP_STAGE_THUMB_TEX_BYTES <= XBOX_STAGE_THUMB_SIZE,
        "custom stage thumbnails exceed XBOX_STAGE_THUMB_SIZE");
    _Static_assert(RECOMP_RUNNER_SPRITE_STAGE_THUMB + CUSTOM_STAGE_THUMB_MAX_STAGES * 2u <= RECOMP_RUNNER_SPRITE_SLOTS,
        "custom stage thumbnails exceed RECOMP_RUNNER_SPRITE_SLOTS");

    static uint32_t tex_buf[RECOMP_STAGE_THUMB_TEX_W * RECOMP_STAGE_THUMB_TEX_H];
    for (unsigned i = 0u; i < count && i < CUSTOM_STAGE_THUMB_MAX_STAGES; ++i) {
        const uint8_t id = recomp_custom_stage_id(i);
        if (id == 0xffu) continue;
        const uint8_t entry = (uint8_t)(RECOMP_STAGE_ATLAS_SLOTS + i); /* as stage_select.c numbers them */
        recomp_overlay_stage_select_set_name(entry, recomp_custom_stage_name(id));
        const char *path_4x3 = recomp_custom_stage_thumb_path(id, false);
        const char *path_16x9 = recomp_custom_stage_thumb_path(id, true);
        if (path_4x3 == NULL && path_16x9 == NULL) continue;

        uint32_t *px_4x3 = NULL, w4 = 0u, h4 = 0u;
        uint32_t *px_16x9 = NULL, w16 = 0u, h16 = 0u;
        const bool ok_4x3 = path_4x3 != NULL && recomp_custom_stage_thumb_read_png(path_4x3, &px_4x3, &w4, &h4);
        const bool ok_16x9 = path_16x9 != NULL &&
            (path_4x3 != NULL && strcmp(path_4x3, path_16x9) == 0
                ? ok_4x3
                : recomp_custom_stage_thumb_read_png(path_16x9, &px_16x9, &w16, &h16));
        if (!ok_4x3 && !ok_16x9) {
            free(px_4x3);
            free(px_16x9);
            continue;
        }
        /* If only one picture loaded, derive the other mode by cropping it. */
        const uint32_t *src_4 = ok_4x3 ? px_4x3 : px_16x9;
        const uint32_t sw_4 = ok_4x3 ? w4 : w16, sh_4 = ok_4x3 ? h4 : h16;
        const uint32_t *src_16 = px_16x9 != NULL ? px_16x9 : src_4;
        const uint32_t sw_16 = px_16x9 != NULL ? w16 : sw_4, sh_16 = px_16x9 != NULL ? h16 : sh_4;

        const unsigned slot_4 = RECOMP_RUNNER_SPRITE_STAGE_THUMB + i * 2u;
        const unsigned slot_16 = slot_4 + 1u;
        const uint32_t addr_4 = XBOX_STAGE_THUMB_BASE + (i * 2u) * RECOMP_STAGE_THUMB_TEX_BYTES;
        const uint32_t addr_16 = addr_4 + RECOMP_STAGE_THUMB_TEX_BYTES;

        recomp_custom_stage_thumb_build(src_4, sw_4, sh_4, false, tex_buf);
        recomp_runner_sprite_argb_at(slot_4, RECOMP_STAGE_THUMB_TEX_LOG_W, RECOMP_STAGE_THUMB_TEX_LOG_H,
            addr_4, tex_buf);
        recomp_runner_sprite_size(slot_4, (int)RECOMP_STAGE_THUMB_WIDTH, (int)RECOMP_STAGE_THUMB_HEIGHT);

        recomp_custom_stage_thumb_build(src_16, sw_16, sh_16, true, tex_buf);
        recomp_runner_sprite_argb_at(slot_16, RECOMP_STAGE_THUMB_TEX_LOG_W, RECOMP_STAGE_THUMB_TEX_LOG_H,
            addr_16, tex_buf);
        recomp_runner_sprite_size(slot_16, (int)RECOMP_STAGE_THUMB_WIDTH, (int)RECOMP_STAGE_THUMB_HEIGHT);

        static uint32_t icon[RECOMP_STAGE_ATLAS_ICON_W * RECOMP_STAGE_ATLAS_ICON_H];
        resample(src_4, sw_4, sh_4, (double)RECOMP_STAGE_ATLAS_ICON_W / (double)RECOMP_STAGE_ATLAS_ICON_H,
            icon, RECOMP_STAGE_ATLAS_ICON_W, RECOMP_STAGE_ATLAS_ICON_H, RECOMP_STAGE_ATLAS_ICON_W);
        recomp_stage_select_atlas_set_picture(entry, icon);

        recomp_custom_stage_set_thumb_sprites(id, recomp_runner_sprite_id(slot_4), recomp_runner_sprite_id(slot_16));
        free(px_4x3);
        free(px_16x9);
    }
}
