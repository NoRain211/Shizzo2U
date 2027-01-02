/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Unit tests for fighter_props.c (Helena Story locket + victory rose fallback). */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE /* mkdtemp */
#endif
#include "fighter_props.h"

#include "d3d8_adapter.h"
#include "runner_assets.h"
#include "xbox_memory_layout.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <direct.h>
#include <process.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

RecompRuntime recomp_runtime;
uint8_t *recomp_fast_ram;

enum {
    TEST_RAM_BYTES = 0x04000000u, /* retail 64 MiB including XBOX_RUNNER_ASSET_BASE */
    GUEST_FILE_PAIRS = 0x00693b54u,
    GUEST_FILE_TABLE = 0x0069f120u,
    GUEST_CHAR_STAT_INDEX = 0x006959c0u,
    GUEST_CHAR_PHYS_TABLE = 0x0064c75cu,
    GUEST_SLOT_INFO = 0x00850848u,
    GUEST_SLOT_OBJECTS = 0x00eb34a0u,
    GUEST_FIGHTER_BANKS = 0x00eb3ca0u,
    GUEST_STACK = 0x00200000u,
    HELENA_CHAR = 7u,
};

static uint8_t *g_ram;
static uint32_t g_arena_cursor;
static uint32_t g_arena_limit;
static unsigned g_invalidated_tex_calls;

/* Captured state during sub_000587F0 stub invocation. */
static struct {
    unsigned calls;
    uint32_t arg_slot;
    uint32_t arg_phys;
    uint32_t char_table_ptr;
} g_init_capture;

static int fail(const char *msg, int line)
{
    fprintf(stderr, "FAIL fighter_props_test.c:%d: %s\n", line, msg);
    return 1;
}

#define CHECK(cond) do { if (!(cond)) return fail(#cond, __LINE__); } while (0)

uint8_t *recomp_memory(uint32_t guest_address, size_t width)
{
    const uint32_t off = guest_address & (RECOMP_XBOX_RAM_SIZE - 1u);
    if (g_ram == NULL || off >= TEST_RAM_BYTES || width > TEST_RAM_BYTES - off) abort();
    return g_ram + off;
}

uint32_t *recomp_memory_u32_checked(uint32_t guest_address)
{
    return (uint32_t *)(void *)recomp_memory(guest_address, 4u);
}

void recomp_d3d8_invalidate_textures(uint32_t address, uint32_t size)
{
    (void)address;
    (void)size;
    ++g_invalidated_tex_calls;
}

static void reset_arena(uint32_t cap)
{
    memset(g_ram + XBOX_RUNNER_ASSET_BASE, 0, XBOX_RUNNER_ASSET_SIZE);
    g_arena_cursor = XBOX_RUNNER_ASSET_BASE;
    g_arena_limit = XBOX_RUNNER_ASSET_BASE + cap;
}

uint32_t recomp_runner_try_alloc(uint32_t size, uint32_t alignment)
{
    if (alignment == 0u || (alignment & (alignment - 1u)) != 0u) return 0u;
    const uint32_t start = (g_arena_cursor + alignment - 1u) & ~(alignment - 1u);
    if (size > g_arena_limit - XBOX_RUNNER_ASSET_BASE || start > g_arena_limit - size) return 0u;
    g_arena_cursor = start + size;
    return start;
}

void sub_000587F0(void)
{
    ++g_init_capture.calls;
    g_init_capture.arg_slot = *recomp_memory_u32(recomp_runtime.registers.esp + 4u);
    g_init_capture.arg_phys = *recomp_memory_u32(recomp_runtime.registers.esp + 8u);
    const uint8_t stat = *recomp_memory(GUEST_CHAR_STAT_INDEX + HELENA_CHAR, 1u);
    g_init_capture.char_table_ptr = *recomp_memory_u32(GUEST_CHAR_PHYS_TABLE + (uint32_t)stat * 4u);
    recomp_runtime.registers.esp += 4u; /* cdecl RET */
}

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void putf32(uint8_t *p, float v)
{
    memcpy(p, &v, sizeof v);
}

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void mt_xor_stream(uint8_t *buf, uint32_t length, uint32_t seed)
{
    enum { WORDS = 624u };
    uint32_t mt[WORDS];
    mt[0] = seed;
    for (uint32_t i = 1u; i < WORDS; ++i)
        mt[i] = 1812433253u * (mt[i - 1u] ^ (mt[i - 1u] >> 30)) + i;
    for (uint32_t w = 0u; w < length / 4u; ++w) {
        const uint32_t i = w % WORDS;
        const uint32_t y = (mt[i] & 0x80000000u) | (mt[(i + 1u) % WORDS] & 0x7fffffffu);
        uint32_t v = mt[i] = mt[(i + 397u) % WORDS] ^ (y >> 1) ^ ((y & 1u) != 0u ? 0x9908b0dfu : 0u);
        v ^= v >> 11;
        v ^= (v << 7) & 0x9d2c5680u;
        v ^= (v << 15) & 0xefc60000u;
        v ^= v >> 18;
        put32(buf + 4u * w, get32(buf + 4u * w) ^ (v + 0x31415926u));
    }
}

/* Builds a synthetic DOA2U XPR0 containing 5 objects (0=body dummy, 1=locket
   body, 2=locket lid, 3=locket chain, 4=rose) and 3 textures (0=unused,
   1=locket tex, 2=rose tex). */
static uint8_t *build_synthetic_xpr(size_t *out_size, bool scramble)
{
    enum {
        OBJS = 5u,
        TEXS = 3u,
        HDR_SIZE = 0x1000u,
        VB_VERTS = 4u,
        VB_BYTES = VB_VERTS * 32u,
        TEX_BYTES = 128u,
        DATA_SIZE = 0x800u,
        TOTAL_SIZE = HDR_SIZE + DATA_SIZE,
    };
    uint8_t *buf = (uint8_t *)calloc(1u, TOTAL_SIZE);
    if (buf == NULL) return NULL;

    put32(buf + 0u, 0x30525058u);
    put32(buf + 4u, TOTAL_SIZE);
    put32(buf + 8u, HDR_SIZE);

    uint32_t p = 12u;
    /* MDL user-data block (0x80000000) placed first, followed by VBs and textures. */
    const uint32_t mdl_size = 0x14u + OBJS * 4u;
    put32(buf + p, 0x80000000u);
    put32(buf + p + 4u, mdl_size);
    const uint32_t mdl_off = p + 8u;
    put32(buf + mdl_off + 4u, OBJS);
    p += 8u + mdl_size;

    uint32_t data_off = 0u;
    for (uint32_t i = 0u; i < OBJS; ++i) {
        put32(buf + p + 0u, 0x00800001u);
        put32(buf + p + 4u, data_off);
        put32(buf + p + 8u, 0u);
        /* Stamp recognizable vertex floats into each object's VB. */
        for (uint32_t v = 0u; v < VB_VERTS; ++v) {
            putf32(buf + HDR_SIZE + data_off + v * 32u + 0u, (float)(i * 10u + v));
            putf32(buf + HDR_SIZE + data_off + v * 32u + 4u, (float)(v + 1u));
            putf32(buf + HDR_SIZE + data_off + v * 32u + 8u, 0.25f);
        }
        data_off += VB_BYTES;
        p += 12u;
    }
    data_off = (data_off + 127u) & ~127u;
    for (uint32_t t = 0u; t < TEXS; ++t) {
        put32(buf + p + 0u, 0x00040001u);
        put32(buf + p + 4u, data_off);
        put32(buf + p + 8u, 0u);
        put32(buf + p + 12u, 0x03310c29u); /* 8x8 DXT1 1 mip */
        put32(buf + p + 16u, 0u);
        memset(buf + HDR_SIZE + data_off, (int)(0x40u + t * 0x11u), TEX_BYTES);
        data_off += TEX_BYTES;
        p += 20u;
    }
    put32(buf + p, 0xffffffffu);
    p = (p + 15u) & ~15u;

    static const uint32_t obj_tex[OBJS] = {0u, 1u, 1u, 1u, 2u};
    static const uint32_t obj_blk_flags[OBJS] = {0x80000000u, 0x80000001u, 0x80000000u, 0x80000000u, 0x80000000u};
    for (uint32_t i = 0u; i < OBJS; ++i) {
        const uint32_t ooff = p;
        put32(buf + mdl_off + 0x14u + i * 4u, ooff);
        memcpy(buf + ooff, "OBJ\0", 4u);
        put32(buf + ooff + 4u, 0u); /* blend_set = 0 */
        put32(buf + ooff + 8u, 1u); /* ngroups = 1 (2 entries) */

        const uint32_t blk_off = ooff + 0x40u;
        const uint32_t blk_size = 0x90u; /* 0x70 + 1 stage (0x10) + draw rec (0x10) */
        const uint32_t ib_off = blk_off + blk_size + 4u;

        /* Group 0 active */
        put32(buf + ooff + 0x20u, VB_VERTS);
        put32(buf + ooff + 0x24u, 0u);
        put32(buf + ooff + 0x28u, 3u);
        put32(buf + ooff + 0x2cu, ib_off);

        /* Material block */
        put32(buf + blk_off + 0x00u, obj_blk_flags[i]);
        put32(buf + blk_off + 0x04u, blk_size);
        put32(buf + blk_off + 0x64u, 1u); /* 1 texture stage */
        put32(buf + blk_off + 0x70u, obj_tex[i]);
        put32(buf + blk_off + blk_size, 0u); /* block terminator */

        /* 3 triangle indices */
        put16(buf + ib_off + 0u, 0u);
        put16(buf + ib_off + 2u, 1u);
        put16(buf + ib_off + 4u, 2u);
        p = (ib_off + 8u + 3u) & ~3u;
    }

    if (scramble) {
        const uint32_t seed = 0x12345678u;
        mt_xor_stream(buf + 0x0cu, TOTAL_SIZE - 0x0cu, seed);
        put32(buf, 0x30525058u ^ seed);
    }
    *out_size = TOTAL_SIZE;
    return buf;
}

/* Builds a synthetic DOA2U stock Helena CAT with kind=8 (objs 1,2,3),
   kind=1 bone=0x80 (2 links, bind={0xfffe,3}), and kind=3/0xfe rose (obj 4). */
static uint8_t *build_synthetic_cat(size_t *out_size, bool scramble)
{
    enum { SIZE = 0x400u, SEC_B = 0x20u };
    uint8_t *cat = (uint8_t *)calloc(1u, SIZE);
    if (cat == NULL) return NULL;
    put32(cat + 0u, 0x20u);
    put32(cat + 4u, 0x14u);
    put32(cat + 8u, SEC_B);
    put32(cat + 12u, SIZE - 0x14u);
    put32(cat + 16u, SIZE - 0x14u);

    /* Section B directory at SEC_B: 4 entries + 0xff terminator = 40 bytes. */
    const uint32_t kind8_rel = 0x30u;
    const uint32_t chain_rel = 0x80u;
    const uint32_t rose0_rel = 0xf0u;
    const uint32_t rose1_rel = 0x110u;
    const uint32_t col_rel = 0x130u;
    const uint32_t bind_rel = 0x170u;
    const uint32_t pts_rel = 0x180u;
    const uint32_t refs_rel = 0x1d0u;

    uint32_t d = SEC_B;
    put32(cat + d, 3u);    put32(cat + d + 4u, rose0_rel); d += 8u;
    put32(cat + d, 0xfeu); put32(cat + d + 4u, rose1_rel); d += 8u;
    put32(cat + d, 8u);    put32(cat + d + 4u, kind8_rel); d += 8u;
    put32(cat + d, 1u);    put32(cat + d + 4u, chain_rel); d += 8u;
    put32(cat + d, 0xffu); put32(cat + d + 4u, 0u);

    /* kind=8 record (0x44 bytes) */
    uint8_t *k8 = cat + SEC_B + kind8_rel;
    k8[0] = 5u; /* left hand bone */
    put16(k8 + 0x02u, 1u); /* locket body */
    putf32(k8 + 0x04u, 0.06f);
    put16(k8 + 0x1au, 2u); /* locket lid */
    put16(k8 + 0x2cu, 0xa71du);
    put16(k8 + 0x32u, 3u); /* locket chain */

    /* kind=1 bone=0x80 strand (0x64 bytes, 2 links) */
    uint8_t *ch = cat + SEC_B + chain_rel;
    ch[0] = 2u;    /* nlinks */
    ch[1] = 0x80u; /* alt matrix */
    ch[3] = 1u;
    put32(ch + 0x48u, col_rel);
    put32(ch + 0x4cu, bind_rel);
    put32(ch + 0x50u, pts_rel);
    put32(ch + 0x54u, refs_rel);

    /* 1 collider (28 bytes) + terminator (byte[1] == 0xff) */
    uint8_t *col = cat + SEC_B + col_rel;
    col[0] = 5u; col[1] = 1u;
    col[28] = 0xffu; col[29] = 0xffu;

    /* Binding {0xfffe, 3} */
    put16(cat + SEC_B + bind_rel, 0xfffeu);
    put16(cat + SEC_B + bind_rel + 2u, 3u);

    /* Points: link 0 has 1 point + 999 sep; link 1 has 1 point + 999 sep */
    uint8_t *pts = cat + SEC_B + pts_rel;
    putf32(pts + 0u, 0.1f);
    putf32(pts + 16u, 999.0f);
    putf32(pts + 32u, 0.2f);
    putf32(pts + 48u, 999.0f);

    /* Refs: vertex 0 (offset 0) and vertex 1 (offset 32) */
    put32(cat + SEC_B + refs_rel + 0u, 0u);
    put32(cat + SEC_B + refs_rel + 4u, 32u);

    /* Rose kind=3 (mode 0, bone 11) + 0xfe (mode 1, bone 11), obj 4 */
    uint8_t *r0 = cat + SEC_B + rose0_rel;
    put16(r0 + 0u, 4u); r0[2] = 0u; r0[3] = 11u;
    uint8_t *r1 = cat + SEC_B + rose1_rel;
    put16(r1 + 0u, 4u); r1[2] = 1u; r1[3] = 11u;

    if (scramble) {
        const uint32_t seed = 0x0badc0deu;
        mt_xor_stream(cat + 0x14u, SIZE - 0x14u, seed);
        put32(cat, 0x20u ^ seed);
    }
    *out_size = SIZE;
    return cat;
}

static void setup_slot_guest(unsigned slot, uint8_t character, uint32_t obj_count)
{
    *recomp_memory(GUEST_SLOT_INFO + slot * 0x10u + 2u, 1u) = character;
    *recomp_memory_u32(GUEST_FIGHTER_BANKS + slot * 0x4cu + 0x3cu) = obj_count;
    memset(recomp_memory(GUEST_SLOT_OBJECTS + slot * 128u * 4u, 128u * 4u), 0, 128u * 4u);
    for (uint32_t i = 0u; i < obj_count; ++i) {
        *recomp_memory_u32(GUEST_SLOT_OBJECTS + slot * 128u * 4u + i * 4u) = 0x00400000u + i * 0x100u;
    }
}

static void invoke_physics_init(uint32_t slot, uint32_t phys_table)
{
    memset(&g_init_capture, 0, sizeof g_init_capture);
    recomp_runtime.registers.esp = GUEST_STACK;
    *recomp_memory_u32(GUEST_STACK + 0u) = 0xdeadbeefu;
    *recomp_memory_u32(GUEST_STACK + 4u) = slot;
    *recomp_memory_u32(GUEST_STACK + 8u) = phys_table;
    RecompFunction fn = recomp_fighter_props_lookup_manual(0x000587f0u);
    fn();
}

static int test_load_and_inject_missing_props(void)
{
    reset_arena(XBOX_RUNNER_ASSET_SIZE);
    g_invalidated_tex_calls = 0u;
    size_t xpr_sz = 0u, cat_sz = 0u;
    uint8_t *xpr = build_synthetic_xpr(&xpr_sz, true);
    uint8_t *cat = build_synthetic_cat(&cat_sz, true);
    CHECK(xpr != NULL && cat != NULL);
    CHECK(recomp_fighter_props_load_from_buffers(xpr, xpr_sz, cat, cat_sz));
    free(xpr);
    free(cat);
    CHECK(recomp_fighter_props_loaded());
    /* Only the 2 textures referenced by props (tex 1 and tex 2) are uploaded. */
    CHECK(g_invalidated_tex_calls == 2u);

    /* Helena slot 0 with 60 objects and a CAT physics table containing 1 hair strand (no locket/rose). */
    *recomp_memory(GUEST_CHAR_STAT_INDEX + HELENA_CHAR, 1u) = 7u;
    *recomp_memory_u32(GUEST_CHAR_PHYS_TABLE + 7u * 4u) = 0u;
    setup_slot_guest(0u, HELENA_CHAR, 60u);

    const uint32_t phys = 0x00500000u;
    const uint32_t hair_rec = 0x00500100u;
    *recomp_memory(hair_rec, 1u) = 4u; /* 4 links = 0x100 pool bytes */
    *recomp_memory_u32(phys + 0u) = 1u;
    *recomp_memory_u32(phys + 4u) = hair_rec;
    *recomp_memory_u32(phys + 8u) = 0xffu;
    *recomp_memory_u32(phys + 12u) = 0u;

    invoke_physics_init(0u, phys);
    CHECK(g_init_capture.calls == 1u);
    CHECK(g_init_capture.arg_slot == 0u && g_init_capture.arg_phys == phys);
    CHECK(g_init_capture.char_table_ptr != 0u);
    /* PTR_DAT_0064c75c[7] must be restored to 0 after sub_000587F0 returns. */
    CHECK(*recomp_memory_u32(GUEST_CHAR_PHYS_TABLE + 7u * 4u) == 0u);
    /* bank.obj_count stays at 60 so repeat loads remain idempotent. */
    CHECK(*recomp_memory_u32(GUEST_FIGHTER_BANKS + 0x3cu) == 60u);

    /* Verify 4 appended entries in g_init_capture.char_table_ptr: kind 8, kind 1, kind 3, kind 0xfe, 0xff. */
    const uint32_t dir = g_init_capture.char_table_ptr;
    CHECK(*recomp_memory_u32(dir + 0u) == 8u);
    CHECK(*recomp_memory_u32(dir + 8u) == 1u);
    CHECK(*recomp_memory_u32(dir + 16u) == 3u);
    CHECK(*recomp_memory_u32(dir + 24u) == 0xfeu);
    CHECK(*recomp_memory_u32(dir + 32u) == 0xffu);

    const uint32_t k8 = *recomp_memory_u32(dir + 4u);
    const uint32_t ch = *recomp_memory_u32(dir + 12u);
    const uint32_t r0 = *recomp_memory_u32(dir + 20u);
    const uint32_t r1 = *recomp_memory_u32(dir + 28u);
    CHECK(*recomp_memory_u16(k8 + 0x02u) == 60u);
    CHECK(*recomp_memory_u16(k8 + 0x1au) == 61u);
    CHECK(*recomp_memory_u16(k8 + 0x32u) == 62u);
    CHECK(*recomp_memory_u16(r0) == 63u && *recomp_memory_u16(r1) == 63u);

    /* Verify pre-relocated strand binding points at obj 62 with id -2 (0xfffe). */
    const uint32_t bind = *recomp_memory_u32(ch + 0x4cu);
    CHECK(*recomp_memory_u16(bind) == 0xfffeu && *recomp_memory_u16(bind + 2u) == 62u);

    /* Verify OBJ\0 headers and fighter bank flags fixup (type 1 -> 3 and ALWAYS_DRAW 0x40000000). */
    const uint32_t obj0 = *recomp_memory_u32(GUEST_SLOT_OBJECTS + 60u * 4u);
    const uint32_t obj1 = *recomp_memory_u32(GUEST_SLOT_OBJECTS + 61u * 4u);
    const uint32_t obj2_s0 = *recomp_memory_u32(GUEST_SLOT_OBJECTS + 62u * 4u);
    const uint32_t obj_rose = *recomp_memory_u32(GUEST_SLOT_OBJECTS + 63u * 4u);
    CHECK(obj0 != 0u && obj1 != 0u && obj2_s0 != 0u && obj_rose != 0u);
    CHECK(memcmp(recomp_memory(obj0, 4u), "OBJ\0", 4u) == 0);
    /* obj0 block started as 0x80000001 -> type 1 XOR 2 = 3, OR 0x40000000 -> 0xc0000003. */
    CHECK(*recomp_memory_u32(obj0 + 0x40u) == 0xc0000003u);
    /* Verify VB, IB and texture headers referenced by obj0. */
    const uint32_t vb_hdr = *recomp_memory_u32(obj0 + 0x24u);
    const uint32_t ib_hdr = *recomp_memory_u32(obj0 + 0x2cu);
    const uint32_t tex_hdr = *recomp_memory_u32(obj0 + 0x40u + 0x70u);
    CHECK((*recomp_memory_u32(vb_hdr) & 0x70000u) == 0u && (*recomp_memory_u32(vb_hdr) & 0xffffu) >= 1u);
    CHECK(*recomp_memory_u32(ib_hdr) == 0x00010001u);
    CHECK((*recomp_memory_u32(tex_hdr) & 0x70000u) == 0x40000u);
    CHECK((*recomp_memory_u32(tex_hdr + 4u) & 127u) == 0u); /* 128-byte texture alignment */

    /* Mirror match: slot 1 gets its own chain OBJ\0 and mutable chain VB, and
       reloading slot 0 resets any deformed chain vertices back to rest pose. */
    const uint32_t chain_vb0 = *recomp_memory_u32(*recomp_memory_u32(obj2_s0 + 0x24u) + 4u);
    putf32(recomp_memory(chain_vb0, 4u), 9999.0f);
    setup_slot_guest(1u, HELENA_CHAR, 70u);
    invoke_physics_init(1u, phys);
    const uint32_t obj2_s1 = *recomp_memory_u32(GUEST_SLOT_OBJECTS + 128u * 4u + 72u * 4u);
    CHECK(obj2_s1 != 0u && obj2_s1 != obj2_s0);
    const uint32_t chain_vb1 = *recomp_memory_u32(*recomp_memory_u32(obj2_s1 + 0x24u) + 4u);
    CHECK(chain_vb1 != chain_vb0);
    float v1_x = 0.0f;
    memcpy(&v1_x, recomp_memory(chain_vb1, 4u), sizeof v1_x);
    CHECK(fabsf(v1_x - 30.0f) < 1e-5f); /* untouched rest vertex of obj 3 */

    /* Reloading slot 0 resets chain_vb0 back to rest pose and stays idempotent at indices 60..63. */
    invoke_physics_init(0u, phys);
    float v0_x = 0.0f;
    memcpy(&v0_x, recomp_memory(chain_vb0, 4u), sizeof v0_x);
    CHECK(fabsf(v0_x - 30.0f) < 1e-5f);
    CHECK(*recomp_memory_u32(GUEST_SLOT_OBJECTS + 60u * 4u) == obj0);
    return 0;
}

static int test_empty_and_null_tables_and_skip_cases(void)
{
    /* Empty table (*phys == 0xff): hook temporarily passes arg2=0 so 0x587f0 enters PTR_DAT_0064c75c. */
    setup_slot_guest(0u, HELENA_CHAR, 50u);
    const uint32_t empty_phys = 0x00510000u;
    *recomp_memory_u32(empty_phys) = 0xffu;
    invoke_physics_init(0u, empty_phys);
    CHECK(g_init_capture.arg_phys == 0u);
    CHECK(g_init_capture.char_table_ptr != 0u);
    /* Caller stack argument restored to empty_phys after return. */
    CHECK(*recomp_memory_u32(GUEST_STACK + 8u) == empty_phys);

    /* NULL table also injects cleanly. */
    invoke_physics_init(0u, 0u);
    CHECK(g_init_capture.arg_phys == 0u && g_init_capture.char_table_ptr != 0u);

    /* Non-Helena character is untouched. */
    setup_slot_guest(0u, 5u /* Kasumi */, 50u);
    invoke_physics_init(0u, empty_phys);
    CHECK(g_init_capture.arg_phys == empty_phys && g_init_capture.char_table_ptr == 0u);

    /* Stock Helena CAT already having kind=8 AND bone-11 kind=3/0xfe rose gets no duplicate injection. */
    setup_slot_guest(0u, HELENA_CHAR, 60u);
    const uint32_t stock_phys = 0x00520000u;
    const uint32_t k8_rec = 0x00520100u;
    const uint32_t r0_rec = 0x00520200u;
    const uint32_t r1_rec = 0x00520240u;
    *recomp_memory(r0_rec + 2u, 1u) = 0u; *recomp_memory(r0_rec + 3u, 1u) = 11u;
    *recomp_memory(r1_rec + 2u, 1u) = 1u; *recomp_memory(r1_rec + 3u, 1u) = 11u;
    *recomp_memory_u32(stock_phys + 0u) = 8u;     *recomp_memory_u32(stock_phys + 4u) = k8_rec;
    *recomp_memory_u32(stock_phys + 8u) = 3u;     *recomp_memory_u32(stock_phys + 12u) = r0_rec;
    *recomp_memory_u32(stock_phys + 16u) = 0xfeu; *recomp_memory_u32(stock_phys + 20u) = r1_rec;
    *recomp_memory_u32(stock_phys + 24u) = 0xffu; *recomp_memory_u32(stock_phys + 28u) = 0u;
    invoke_physics_init(0u, stock_phys);
    CHECK(g_init_capture.char_table_ptr == 0u);

    /* Visible bone-11 wrist bangle (mode=1 in variant 0) must NOT suppress rose injection. */
    *recomp_memory(r0_rec + 2u, 1u) = 1u;
    invoke_physics_init(0u, stock_phys);
    CHECK(g_init_capture.char_table_ptr != 0u);
    CHECK(*recomp_memory_u32(g_init_capture.char_table_ptr + 0u) == 3u);
    CHECK(*recomp_memory_u32(g_init_capture.char_table_ptr + 8u) == 0xfeu);
    CHECK(*recomp_memory_u32(g_init_capture.char_table_ptr + 16u) == 0xffu);
    return 0;
}

static int test_capacity_guards(void)
{
    /* Only 1 free object slot (127/128): locket needs 3 so skipped, rose fits at slot 127. */
    setup_slot_guest(0u, HELENA_CHAR, 127u);
    invoke_physics_init(0u, 0u);
    CHECK(g_init_capture.char_table_ptr != 0u);
    CHECK(*recomp_memory_u32(g_init_capture.char_table_ptr + 0u) == 3u);
    CHECK(*recomp_memory_u32(g_init_capture.char_table_ptr + 8u) == 0xfeu);
    CHECK(*recomp_memory_u32(g_init_capture.char_table_ptr + 16u) == 0xffu);
    CHECK(*recomp_memory_u32(GUEST_SLOT_OBJECTS + 127u * 4u) != 0u);

    /* 128/128 objects full: nothing injected. */
    setup_slot_guest(0u, HELENA_CHAR, 128u);
    invoke_physics_init(0u, 0u);
    CHECK(g_init_capture.char_table_ptr == 0u);

    /* Pool nearly full (0xc7c0 / 0xc800): locket kind=8 + rose still inject, chain strand (0x80 B) skipped. */
    setup_slot_guest(0u, HELENA_CHAR, 60u);
    const uint32_t tight_phys = 0x00530000u;
    const uint32_t big_strand = 0x00530800u;
    *recomp_memory(big_strand, 1u) = 16u; /* 0x400 bytes per strand; 49 * 0x400 = 0xc400 */
    const uint32_t rem_strand = 0x00530840u;
    *recomp_memory(rem_strand, 1u) = 15u; /* 0x3c0 bytes -> total 0xc7c0, leaving 0x40 < 0x80 */
    uint32_t p = tight_phys;
    for (unsigned i = 0u; i < 49u; ++i, p += 8u) {
        *recomp_memory_u32(p) = 1u;
        *recomp_memory_u32(p + 4u) = big_strand;
    }
    *recomp_memory_u32(p) = 1u; *recomp_memory_u32(p + 4u) = rem_strand; p += 8u;
    *recomp_memory_u32(p) = 0xffu; *recomp_memory_u32(p + 4u) = 0u;
    invoke_physics_init(0u, tight_phys);
    CHECK(g_init_capture.char_table_ptr != 0u);
    CHECK(*recomp_memory_u32(g_init_capture.char_table_ptr + 0u) == 8u);
    CHECK(*recomp_memory_u32(g_init_capture.char_table_ptr + 8u) == 3u);
    CHECK(*recomp_memory_u32(g_init_capture.char_table_ptr + 16u) == 0xfeu);
    CHECK(*recomp_memory_u32(g_init_capture.char_table_ptr + 24u) == 0xffu);

    /* 5 extras already present: locket skipped, rose still injected. */
    const uint32_t full_extra = 0x00540000u;
    for (unsigned i = 0u; i < 5u; ++i) {
        *recomp_memory_u32(full_extra + i * 8u) = 10u;
        *recomp_memory_u32(full_extra + i * 8u + 4u) = 0x00540200u;
    }
    *recomp_memory_u32(full_extra + 5u * 8u) = 0xffu;
    invoke_physics_init(0u, full_extra);
    CHECK(g_init_capture.char_table_ptr != 0u);
    CHECK(*recomp_memory_u32(g_init_capture.char_table_ptr + 0u) == 3u);

    /* Runner arena full degrades gracefully without crashing. */
    reset_arena(128u);
    size_t xpr_sz = 0u, cat_sz = 0u;
    uint8_t *xpr = build_synthetic_xpr(&xpr_sz, false);
    uint8_t *cat = build_synthetic_cat(&cat_sz, false);
    CHECK(!recomp_fighter_props_load_from_buffers(xpr, xpr_sz, cat, cat_sz));
    CHECK(!recomp_fighter_props_loaded());
    free(xpr);
    free(cat);
    return 0;
}

/* A header that ends 4 bytes into a material block: the loader must skip the
   props, not read past the file (AddressSanitizer reports the read). */
static int test_truncated_material_block(void)
{
    enum { SIZE = 112u, MDL = 20u, OBJ = 44u };
    reset_arena(XBOX_RUNNER_ASSET_SIZE);
    size_t cat_sz = 0u;
    uint8_t *cat = build_synthetic_cat(&cat_sz, false);
    uint8_t *xpr = (uint8_t *)calloc(1u, SIZE);
    CHECK(xpr != NULL && cat != NULL);
    put16(cat + 0x20u + 0xf0u, 0u); /* the rose is the only object */
    put16(cat + 0x20u + 0x110u, 0u);
    put32(xpr, 0x30525058u);
    put32(xpr + 4u, SIZE);
    put32(xpr + 8u, SIZE);
    put32(xpr + 12u, 0x80000000u);
    put32(xpr + 16u, 0x18u);
    put32(xpr + MDL + 4u, 1u);
    put32(xpr + MDL + 0x14u, OBJ);
    memcpy(xpr + OBJ, "OBJ\0", 4u);
    put32(xpr + OBJ + 8u, 1u);
    put32(xpr + OBJ + 0x40u, 1u);
    CHECK(!recomp_fighter_props_load_from_buffers(xpr, SIZE, cat, cat_sz));
    free(xpr);
    free(cat);
    return 0;
}

static int test_disc_afs_install(void)
{
    reset_arena(XBOX_RUNNER_ASSET_SIZE);
    size_t xpr_sz = 0u, cat_sz = 0u;
    uint8_t *xpr = build_synthetic_xpr(&xpr_sz, true);
    uint8_t *cat = build_synthetic_cat(&cat_sz, true);
    CHECK(xpr != NULL && cat != NULL);

    /* Write a minimal 2-entry AFS archive to a temp disc folder. */
    char root[256], doa2[280], afs_path[320];
#ifdef _WIN32
    snprintf(root, sizeof root, "fighter_props_tmp_%d", _getpid());
    CHECK(_mkdir(root) == 0);
    snprintf(doa2, sizeof doa2, "%s\\DOA2", root);
    CHECK(_mkdir(doa2) == 0);
    snprintf(afs_path, sizeof afs_path, "%s\\datahdd2.afs", doa2);
#else
    snprintf(root, sizeof root, "/tmp/fighter_props_XXXXXX");
    CHECK(mkdtemp(root) != NULL);
    snprintf(doa2, sizeof doa2, "%s/DOA2", root);
    CHECK(mkdir(doa2, 0700) == 0);
    snprintf(afs_path, sizeof afs_path, "%s/datahdd2.afs", doa2);
#endif
    FILE *f = fopen(afs_path, "wb");
    CHECK(f != NULL);
    const uint32_t off0 = 0x800u;
    const uint32_t off1 = (off0 + (uint32_t)xpr_sz + 0x7ffu) & ~0x7ffu;
    const uint32_t total = off1 + (uint32_t)cat_sz;
    uint8_t *afs = (uint8_t *)calloc(1u, total);
    CHECK(afs != NULL);
    memcpy(afs, "AFS\0", 4u);
    put32(afs + 4u, 2u);
    put32(afs + 8u, off0);  put32(afs + 12u, (uint32_t)xpr_sz);
    put32(afs + 16u, off1); put32(afs + 20u, (uint32_t)cat_sz);
    memcpy(afs + off0, xpr, xpr_sz);
    memcpy(afs + off1, cat, cat_sz);
    CHECK(fwrite(afs, 1u, total, f) == total);
    fclose(f);
    free(afs);
    free(xpr);
    free(cat);

    /* Wire FILE_PAIRS[7] -> {xpr_fid=10, cat_fid=11} -> partition 2, indices 0 and 1. */
    const uint32_t row_addr = 0x00600000u;
    *recomp_memory_u32(GUEST_FILE_PAIRS + HELENA_CHAR * 8u) = row_addr;
    *recomp_memory_u32(row_addr) = 10u | (11u << 16);
    *recomp_memory_u32(GUEST_FILE_TABLE + 10u * 4u) = 2u | (0u << 16);
    *recomp_memory_u32(GUEST_FILE_TABLE + 11u * 4u) = 2u | (1u << 16);

    const bool ok = recomp_fighter_props_install(root);
    remove(afs_path);
#ifdef _WIN32
    _rmdir(doa2);
    _rmdir(root);
#else
    rmdir(doa2);
    rmdir(root);
#endif
    CHECK(ok && recomp_fighter_props_loaded());
    return 0;
}

int main(void)
{
    g_ram = (uint8_t *)calloc(1u, TEST_RAM_BYTES);
    CHECK(g_ram != NULL);
    recomp_fast_ram = NULL; /* force checked recomp_memory path */
    int rc = test_load_and_inject_missing_props();
    if (rc == 0) rc = test_empty_and_null_tables_and_skip_cases();
    if (rc == 0) rc = test_capacity_guards();
    if (rc == 0) rc = test_truncated_material_block();
    if (rc == 0) rc = test_disc_afs_install();
    recomp_fighter_props_reset();
    free(g_ram);
    return rc;
}
