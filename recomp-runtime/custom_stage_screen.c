/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "custom_stage_screen.h"
#include "custom_stage_effects.h"
#include "kernel_abi.h"
#include "live_session.h"
#include "stage_material.h"

#include <math.h>
#include <string.h>

enum {
    CAMERA_MATRIX = 0x00877eb0u,
    FIGHT_AREA = 0x0087d570u,          /* u8 */
    MATRIX_PUSH = 0x002840d0u,         /* fastcall: ECX a matrix to load, or 0 */
    MATRIX_POP = 0x00284140u,          /* fastcall: ECX the levels to pop */
    MATRIX_LOAD = 0x00283ea0u,         /* fastcall: ECX the matrix */
    RENDER_RESET = 0x00289680u,        /* cdecl (1): render_reset_d3d_state */
    RENDER_CACHE_RESET = 0x002895f0u,  /* forgets the bound material */
    RENDER_SET_FRAME_HOOK = 0x00286b40u, /* cdecl (index, function) */
    FRAME_HOOK_LAST = 5u,              /* runs after the scene's last list */
    FRAME_HOOK_GLOW = 0x0025ef80u,     /* what stages 7 and 43 set there */
    QUEUES_BEGIN = 0x00285ba0u,        /* cdecl (context): set the draw lists aside for new ones */
    QUEUES_FLUSH = 0x00285bb0u,        /* cdecl (context): draw those and bring the others back */
    GET_VIEWPORT = 0x00344360u,
    SET_VIEWPORT = 0x00344e10u,
    SET_STENCIL_ENABLE = 0x00347520u,
    STAGE_MEMORY = 0x0087d0bcu,        /* the 1.5 MB a stage keeps its render targets in */
    MIRROR_CREATE = 0x00279b60u,       /* cdecl (unused, size or 0): 512x256 at STAGE_MEMORY */
    MIRROR_CAMERA = 0x00279d60u,
    MIRROR_CAMERA_AT = 0x0027a070u,    /* cdecl (point, normal) */
    MIRROR_BEGIN = 0x0027a430u,
    MIRROR_END = 0x0027a690u,
    MIRROR_VIEW = 0x00e60c00u,
    MIRROR_PROJECTION = 0x00e60b50u,
    MIRROR_TEXTURE = 0x00e60bdcu,
    MIRROR_STENCIL = 0x00e60bf0u,      /* the stencil state MIRROR_CAMERA kept */
    QUEUE_STENCIL = 0x00ea6834u,       /* the mark of shadowed ground, which every queued draw keeps */
    SUPERSAMPLE_MODE = 0x00e65948u,
    BLOOM = 0x007ae308u,               /* per slot */
    BLOOM_STRIDE = 0xb0u,
    BLOOM_HALF = 0x40u,                /* its 240x80 and 120x80 texture headers */
    BLOOM_QUARTER = 0x54u,
    BLOOM_READY = 0x68u,               /* 0 without shaders */
    BLOOM_SHADERS_CREATE = 0x00273f80u, /* cdecl (slot) */
    BLOOM_SHADERS_FREE = 0x00273fa0u,   /* cdecl (slot) */
    BLOOM_CREATE = 0x00276180u,        /* cdecl (divisors, threshold, factor, memory, size out) */
    BLOOM_FILTER = 0x00275270u,        /* fastcall: ECX the slot's bloom */
    BLOOM_BLUR = 0x00274540u,          /* thiscall */
    BLOOM_COMPOSITE = 0x002761f0u,     /* thiscall (blend, mode) */
    /* STAGE_MEMORY after the mirror's color and depth. */
    BLOOM_OFFSET = 0x108000u,
    SCRATCH_OFFSET = 0x160000u,
    QUEUES_OFFSET = 0x161000u,
};

static uint32_t float_bits(float value)
{
    uint32_t bits;
    memcpy(&bits, &value, sizeof bits);
    return bits;
}

static void call_ecx(uint32_t address, uint32_t ecx, const uint32_t *arguments, unsigned count)
{
    recomp_runtime.registers.ecx = ecx;
    kernel_call_guest(address, arguments, count);
}

static void call_with(uint32_t address, uint32_t argument) { kernel_call_guest(address, &argument, 1u); }

void custom_stage_screen_load(const CustomStage *s, uint32_t slot)
{
    if (slot >= 2u || !s->glow.enabled) return;
    custom_stage_screen_unload(slot);
    call_with(BLOOM_SHADERS_CREATE, slot);
    *recomp_memory_u32(BLOOM + slot * BLOOM_STRIDE + BLOOM_READY) = 2u; /* as BLOOM_CREATE does */
}

void custom_stage_screen_unload(uint32_t slot)
{
    if (slot >= 2u) return;
    recomp_stage_glow.masked = false;
    uint32_t *ready = recomp_memory_u32(BLOOM + slot * BLOOM_STRIDE + BLOOM_READY);
    if (*ready != 0u) {
        call_with(BLOOM_SHADERS_FREE, slot);
        *ready = 0u;
    }
}

/* Where a world position falls in the mirror image: its texture coordinates times w, and w. */
static void publish_mirror(void)
{
    float view[16], projection[16], clip[4][4];
    memcpy(view, recomp_memory(MIRROR_VIEW, sizeof view), sizeof view);
    memcpy(projection, recomp_memory(MIRROR_PROJECTION, sizeof projection), sizeof projection);
    for (unsigned row = 0u; row < 4u; ++row)
        for (unsigned lane = 0u; lane < 4u; ++lane) {
            clip[row][lane] = 0.0f;
            for (unsigned k = 0u; k < 4u; ++k) clip[row][lane] += view[row * 4u + k] * projection[k * 4u + lane];
        }
    RecompStageScenery *out = &recomp_stage_scenery;
    for (unsigned row = 0u; row < 4u; ++row) {
        out->mirror_at[0][row] = 0.5f * (clip[row][3] + clip[row][0]);
        out->mirror_at[1][row] = 0.5f * (clip[row][3] - clip[row][1]);
        out->mirror_at[2][row] = clip[row][3];
    }
    out->mirror = MIRROR_TEXTURE;
}

/* As stage 3 draws its fighters under its floor (0x1af520). */
static void draw_mirror(const CustomStage *s, uint32_t slot, uint32_t table, uint32_t count, uint32_t memory)
{
    const uint32_t viewport = memory + SCRATCH_OFFSET, stencil = *recomp_memory_u32(QUEUE_STENCIL);
    static const uint32_t whole[2] = {0u, 0u};
    kernel_call_guest(MIRROR_CREATE, whole, 2u);
    call_ecx(MATRIX_PUSH, 0u, NULL, 0u);
    call_ecx(MATRIX_LOAD, CAMERA_MATRIX, NULL, 0u);
    kernel_call_guest(RENDER_CACHE_RESET, NULL, 0u);
    const uint8_t index = *recomp_memory(FIGHT_AREA, 1u);
    const CustomArea *area = index < s->area_count && s->areas[index].has_mirror_y ? &s->areas[index] : NULL;
    if (s->effects.has_mirror_y || area != NULL) {
        const float plane[8] = {0.0f, (area != NULL ? area->mirror_y : s->effects.mirror_y) + 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f}; /* placements are drawn 1.0 higher */
        const uint32_t at[2] = {viewport + 0x20u, viewport + 0x30u};
        memcpy(recomp_memory(at[0], sizeof plane), plane, sizeof plane);
        kernel_call_guest(MIRROR_CAMERA_AT, at, 2u);
    } else {
        kernel_call_guest(MIRROR_CAMERA, NULL, 0u);
    }
    call_with(GET_VIEWPORT, viewport);
    kernel_call_guest(MIRROR_BEGIN, NULL, 0u);
    kernel_call_guest(RENDER_CACHE_RESET, NULL, 0u);
    call_with(QUEUES_BEGIN, memory + QUEUES_OFFSET);
    custom_stage_effects_draw_mirrored(s, slot, table, count);
    call_with(QUEUES_FLUSH, memory + QUEUES_OFFSET);
    kernel_call_guest(RENDER_CACHE_RESET, NULL, 0u);
    call_with(SET_VIEWPORT, viewport);
    kernel_call_guest(MIRROR_END, NULL, 0u);
    call_with(SET_STENCIL_ENABLE, *recomp_memory_u32(MIRROR_STENCIL));
    *recomp_memory_u32(QUEUE_STENCIL) = stencil; /* MIRROR_CAMERA clears it: no shadow would show */
    call_ecx(MATRIX_POP, 1u, NULL, 0u);
    publish_mirror();
}

void custom_stage_screen_update(const CustomStage *s, uint32_t slot, uint32_t model_table, uint32_t model_count)
{
    if (recomp_live_skip_hidden_draw()) return;
    if (s->effects.mirrors)
        draw_mirror(s, slot, model_table, model_count, *recomp_memory_u32(STAGE_MEMORY));
    if (s->glow.enabled) {
        recomp_stage_glow.masked = true;
        static const uint32_t hook[2] = {FRAME_HOOK_LAST, FRAME_HOOK_GLOW};
        kernel_call_guest(RENDER_SET_FRAME_HOOK, hook, 2u);
    }
}

void custom_glow_taps(float sigma, float weights[CUSTOM_GLOW_TAPS], float offsets[CUSTOM_GLOW_TAPS])
{
    float sum = 0.0f;
    const float denom = sigma > 0.0f ? 2.0f * sigma * sigma : 0.0f;
    for (int i = 0; i < CUSTOM_GLOW_TAPS; ++i) {
        offsets[i] = (float)(2 * i - (CUSTOM_GLOW_TAPS - 1));
        /* Shift by the closest tap's offset^2 (1) so tiny sigmas never underflow sum to 0. */
        const float d2 = offsets[i] * offsets[i] - 1.0f;
        weights[i] = d2 == 0.0f ? 1.0f : denom > 0.0f ? expf(-d2 / denom) : 0.0f;
        sum += weights[i];
    }
    for (int i = 0; i < CUSTOM_GLOW_TAPS; ++i) weights[i] /= sum;
}

/* One direction of the blur, from a sixth-size image to the corner of another. */
static void blur(uint32_t bloom, uint32_t to, uint32_t from, const CustomGlow *glow, bool down, uint32_t scratch)
{
    float weights[CUSTOM_GLOW_TAPS], offsets[CUSTOM_GLOW_TAPS], taps[CUSTOM_GLOW_TAPS][3];
    custom_glow_taps(glow->radius, weights, offsets);
    for (unsigned i = 0u; i < CUSTOM_GLOW_TAPS; ++i) {
        taps[i][0] = weights[i];
        taps[i][1] = down ? 0.0f : offsets[i];
        taps[i][2] = down ? offsets[i] : 0.0f;
    }
    memcpy(recomp_memory(scratch, sizeof taps), taps, sizeof taps);
    /* The smaller image's size, in sixteenths of a pixel. */
    const uint32_t size = *recomp_memory_u32(bloom + BLOOM_QUARTER + 16u), rect = scratch + sizeof taps;
    const uint32_t area[4] = {0u, 0u, ((size & 0xfffu) + 1u) * 16u, (((size >> 12u) & 0xfffu) + 1u) * 16u};
    memcpy(recomp_memory(rect, sizeof area), area, sizeof area);
    const uint32_t arguments[9] = {to, from, CUSTOM_GLOW_TAPS, scratch, 1u, 1u, 0u, 0u, rect};
    call_ecx(BLOOM_BLUR, bloom, arguments, 9u);
}

void custom_stage_glow(const CustomStage *s, uint32_t slot)
{
    recomp_stage_glow.masked = false;
    if (recomp_live_skip_hidden_draw() || slot >= 2u) return;
    const uint32_t bloom = BLOOM + slot * BLOOM_STRIDE;
    if (*recomp_memory_u32(bloom + BLOOM_READY) == 0u) return;
    const uint32_t memory = *recomp_memory_u32(STAGE_MEMORY), scratch = memory + SCRATCH_OFFSET;
    const uint32_t mode = *recomp_memory_u32(SUPERSAMPLE_MODE);
    /* 240x160 and halves, whatever the back buffer's size. */
    const uint32_t params[6] = {mode != 0u ? 6u : 3u, mode == 2u ? 6u : 3u, 0u, float_bits(1.0f),
        memory + BLOOM_OFFSET, 0u};
    call_with(RENDER_RESET, 1u);
    kernel_call_guest(RENDER_CACHE_RESET, NULL, 0u);
    memcpy(recomp_memory(scratch, sizeof params), params, sizeof params);
    call_with(BLOOM_CREATE, scratch);
    memcpy(recomp_stage_glow.threshold, s->glow.threshold, sizeof recomp_stage_glow.threshold);
    memcpy(recomp_stage_glow.gain, s->glow.gain, sizeof recomp_stage_glow.gain);
    recomp_stage_glow.enabled = recomp_stage_glow.masked = true;
    call_ecx(BLOOM_FILTER, bloom, NULL, 0u);
    blur(bloom, bloom + BLOOM_HALF, bloom + BLOOM_QUARTER, &s->glow, false, scratch);
    blur(bloom, bloom + BLOOM_QUARTER, bloom + BLOOM_HALF, &s->glow, true, scratch);
    static const uint32_t composite[2] = {1u, 0u};
    call_ecx(BLOOM_COMPOSITE, bloom, composite, 2u);
    recomp_stage_glow.enabled = recomp_stage_glow.masked = false;
    call_with(RENDER_RESET, 1u);
    kernel_call_guest(RENDER_CACHE_RESET, NULL, 0u);
}
