/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "custom_stage_thumbs.h"
#include "custom_stages.h"
#include "d3d8_adapter.h"
#include "d3d_texture_model.h"
#include "overlay_stage_select.h"
#include "runner_assets.h"
#include "stage_select_atlas.h"
#include "xbox_memory_layout.h"

#include <SDL3/SDL.h>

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

static uint8_t runner_ram[XBOX_RUNNER_ASSET_SIZE];
static uint8_t thumb_ram[XBOX_STAGE_THUMB_SIZE];
static uint8_t stack_ram[0x200];

static unsigned invalidation_count;
static uint32_t last_invalidation_addr, last_invalidation_size;
static int failures;

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL custom_stage_thumbs_test:%d: %s\n", __LINE__, #expr); \
        ++failures; \
    } \
} while (0)

uint8_t *recomp_memory(uint32_t address, size_t width)
{
    if (address >= 0x0f00u && address + width <= 0x0f00u + sizeof stack_ram)
        return &stack_ram[address - 0x0f00u];
    if (address >= XBOX_RUNNER_ASSET_BASE && address + width <= XBOX_RUNNER_ASSET_BASE + XBOX_RUNNER_ASSET_SIZE)
        return &runner_ram[address - XBOX_RUNNER_ASSET_BASE];
    if (address >= XBOX_STAGE_THUMB_BASE && address + width <= XBOX_STAGE_THUMB_BASE + XBOX_STAGE_THUMB_SIZE)
        return &thumb_ram[address - XBOX_STAGE_THUMB_BASE];
    abort();
}

uint32_t *recomp_memory_u32_checked(uint32_t address)
{
    return (uint32_t *)(void *)recomp_memory(address, 4u);
}

void recomp_stop(int exit_code, const char *format, ...)
{
    (void)exit_code;
    (void)format;
    abort();
}

void recomp_d3d8_invalidate_textures(uint32_t address, uint32_t size)
{
    ++invalidation_count;
    last_invalidation_addr = address;
    last_invalidation_size = size;
}

void sub_0006A3E0(void) { abort(); }
void sub_000212E0(void) { abort(); }
void sub_000AA970(void) { abort(); }
void sub_000AA9B0(void) { abort(); }

/* Stub custom_stages registry for focused thumbnail install tests. */
static struct {
    uint8_t id;
    const char *path_4x3;
    const char *path_16x9;
    uint32_t sprite_4x3;
    uint32_t sprite_16x9;
} stub_stages[4];
static unsigned stub_count;

unsigned recomp_custom_stages_count(void) { return stub_count; }
uint8_t recomp_custom_stage_id(unsigned index) { return index < stub_count ? stub_stages[index].id : 0xffu; }
const char *recomp_custom_stage_thumb_path(uint8_t stage_id, bool widescreen)
{
    for (unsigned i = 0u; i < stub_count; ++i)
        if (stub_stages[i].id == stage_id)
            return widescreen ? stub_stages[i].path_16x9 : stub_stages[i].path_4x3;
    return NULL;
}
const char *recomp_custom_stage_name(uint8_t stage_id) { return stage_id == 66u ? "Red" : NULL; }

/* The overlay menu's side of an install. */
static uint32_t menu_pixel[32];
static const char *menu_name[32];
void recomp_overlay_stage_select_set_name(uint8_t entry_id, const char *name) { menu_name[entry_id] = name; }
void recomp_stage_select_atlas_set_picture(uint8_t slot, const uint32_t *argb)
{
    menu_pixel[slot] = argb[RECOMP_STAGE_ATLAS_ICON_W * RECOMP_STAGE_ATLAS_ICON_H - 1];
}
void recomp_custom_stage_set_thumb_sprites(uint8_t stage_id, uint32_t normal, uint32_t wide)
{
    for (unsigned i = 0u; i < stub_count; ++i) {
        if (stub_stages[i].id == stage_id) {
            stub_stages[i].sprite_4x3 = normal;
            stub_stages[i].sprite_16x9 = wide;
            return;
        }
    }
}

static uint32_t call_runner(uint32_t addr, uint32_t arg1)
{
    RecompFunction fn = recomp_runner_assets_lookup_manual(addr);
    CHECK(fn != NULL);
    recomp_runtime.registers.esp = 0x1000u;
    *recomp_memory_u32(0x1004u) = arg1;
    fn();
    return recomp_runtime.registers.eax;
}

static bool save_solid_png(const char *path, int w, int h, uint32_t argb)
{
    uint32_t *buf = malloc((size_t)w * (size_t)h * sizeof *buf);
    if (buf == NULL) return false;
    for (int i = 0; i < w * h; ++i) buf[i] = argb;
    SDL_Surface *surf = SDL_CreateSurfaceFrom(w, h, SDL_PIXELFORMAT_ARGB8888, buf, w * 4);
    const bool ok = surf != NULL && SDL_SavePNG(surf, path);
    if (surf != NULL) SDL_DestroySurface(surf);
    free(buf);
    return ok;
}

static void test_build_and_mask(void)
{
    uint32_t src[RECOMP_STAGE_THUMB_WIDTH * RECOMP_STAGE_THUMB_HEIGHT];
    for (size_t i = 0u; i < sizeof src / sizeof *src; ++i) src[i] = 0xffff2040u;
    uint32_t tex[RECOMP_STAGE_THUMB_TEX_W * RECOMP_STAGE_THUMB_TEX_H];
    recomp_custom_stage_thumb_build(src, RECOMP_STAGE_THUMB_WIDTH, RECOMP_STAGE_THUMB_HEIGHT, false, tex);

    /* Interior keeps exact color; all 4 corners match DOA2U spStgsel.xpr alpha mask. */
    CHECK(tex[10u * RECOMP_STAGE_THUMB_TEX_W + 10u] == 0xffff2040u);
    CHECK(tex[0u * RECOMP_STAGE_THUMB_TEX_W + 0u] == 0x00ff2040u);
    CHECK((tex[0u * RECOMP_STAGE_THUMB_TEX_W + 1u] >> 24) == 70u);
    CHECK((tex[0u * RECOMP_STAGE_THUMB_TEX_W + 2u] >> 24) == 146u);
    CHECK((tex[0u * RECOMP_STAGE_THUMB_TEX_W + 3u] >> 24) == 206u);
    CHECK((tex[0u * RECOMP_STAGE_THUMB_TEX_W + 4u] >> 24) == 255u);
    CHECK((tex[1u * RECOMP_STAGE_THUMB_TEX_W + 0u] >> 24) == 70u);
    CHECK((tex[1u * RECOMP_STAGE_THUMB_TEX_W + 1u] >> 24) == 206u);
    CHECK((tex[1u * RECOMP_STAGE_THUMB_TEX_W + 2u] >> 24) == 255u);
    CHECK((tex[2u * RECOMP_STAGE_THUMB_TEX_W + 0u] >> 24) == 146u);
    CHECK((tex[3u * RECOMP_STAGE_THUMB_TEX_W + 0u] >> 24) == 206u);
    CHECK(tex[0u * RECOMP_STAGE_THUMB_TEX_W + 89u] == 0x00ff2040u);
    CHECK(tex[63u * RECOMP_STAGE_THUMB_TEX_W + 0u] == 0x00ff2040u);
    CHECK(tex[63u * RECOMP_STAGE_THUMB_TEX_W + 89u] == 0x00ff2040u);
    CHECK((tex[63u * RECOMP_STAGE_THUMB_TEX_W + 88u] >> 24) == 70u);
    /* Right padding stays clear. */
    CHECK(tex[32u * RECOMP_STAGE_THUMB_TEX_W + 90u] == 0u);
    CHECK(tex[63u * RECOMP_STAGE_THUMB_TEX_W + 127u] == 0u);

    /* Center crop: a 180x96 image with 20px red/blue side bars and green center. */
    uint32_t wide[180u * 96u];
    for (unsigned y = 0u; y < 96u; ++y) {
        for (unsigned x = 0u; x < 180u; ++x) {
            wide[y * 180u + x] = x < 20u ? 0xffff0000u : (x >= 160u ? 0xff0000ffu : 0xff00ff00u);
        }
    }
    recomp_custom_stage_thumb_build(wide, 180u, 96u, false, tex);
    /* 4:3 crops 135x96 from x=22.5..157.5, so the red/blue side bars drop out. */
    CHECK(tex[32u * RECOMP_STAGE_THUMB_TEX_W + 0u] == 0xff00ff00u);
    CHECK(tex[32u * RECOMP_STAGE_THUMB_TEX_W + 89u] == 0xff00ff00u);
    recomp_custom_stage_thumb_build(wide, 180u, 96u, true, tex);
    /* 16:9 keeps the full 180x96 (1.875:1), so red is on the left and blue on the right. */
    CHECK(tex[32u * RECOMP_STAGE_THUMB_TEX_W + 2u] == 0xffff0000u);
    CHECK(tex[32u * RECOMP_STAGE_THUMB_TEX_W + 45u] == 0xff00ff00u);
    CHECK(tex[32u * RECOMP_STAGE_THUMB_TEX_W + 87u] == 0xff0000ffu);

    /* Small upscaled image works without out-of-bounds reads. */
    const uint32_t tiny[4] = {0xff102030u, 0xff102030u, 0xff102030u, 0xff102030u};
    recomp_custom_stage_thumb_build(tiny, 2u, 2u, false, tex);
    CHECK(tex[32u * RECOMP_STAGE_THUMB_TEX_W + 45u] == 0xff102030u);
}

static void test_png_and_install(void)
{
    char dir[512], p_red[560], p_blue[560], p_green[560], p_bomb[560], p_missing[560];
#ifdef _WIN32
    snprintf(dir, sizeof dir, "%s\\custom_stage_thumbs_test_%d", getenv("TEMP") ? getenv("TEMP") : ".", _getpid());
    (void)_mkdir(dir);
#else
    snprintf(dir, sizeof dir, "/tmp/custom_stage_thumbs_test_%ld", (long)getpid());
    (void)mkdir(dir, 0700);
#endif
    snprintf(p_red, sizeof p_red, "%s/red.png", dir);
    snprintf(p_blue, sizeof p_blue, "%s/blue.png", dir);
    snprintf(p_green, sizeof p_green, "%s/green.png", dir);
    snprintf(p_bomb, sizeof p_bomb, "%s/bomb.png", dir);
    snprintf(p_missing, sizeof p_missing, "%s/missing.png", dir);

    CHECK(save_solid_png(p_red, 135, 96, 0xffe01020u));
    CHECK(save_solid_png(p_blue, 180, 96, 0xff1030f0u));
    CHECK(save_solid_png(p_green, 180, 96, 0xff20d040u));

    /* Oversized PNG IHDR is rejected before SDL_LoadPNG allocates. */
    {
        uint8_t bomb[24] = {0};
        memcpy(bomb, "\x89PNG\r\n\x1a\n", 8u);
        bomb[11] = 13u;
        memcpy(bomb + 12u, "IHDR", 4u);
        bomb[16] = 0x20u; /* width = 8192 > 4096 */
        bomb[20] = 0x20u; /* height = 8192 */
        FILE *f = fopen(p_bomb, "wb");
        CHECK(f != NULL && fwrite(bomb, 1u, sizeof bomb, f) == sizeof bomb);
        if (f != NULL) fclose(f);
        uint32_t *px = NULL, w = 0u, h = 0u;
        SDL_ClearError();
        CHECK(!recomp_custom_stage_thumb_read_png(p_bomb, &px, &w, &h) && px == NULL && SDL_GetError()[0] == '\0');
    }

    /* Valid PNG decodes into expected ARGB8888 values. */
    {
        uint32_t *px = NULL, w = 0u, h = 0u;
        CHECK(recomp_custom_stage_thumb_read_png(p_red, &px, &w, &h) && w == 135u && h == 96u &&
            px != NULL && px[0] == 0xffe01020u);
        free(px);
    }

    /* Install 4 stages: both files, single file, none, and missing file. */
    recomp_runner_assets_reset();
    memset(thumb_ram, 0, sizeof thumb_ram);
    memset(stub_stages, 0, sizeof stub_stages);
    stub_count = 4u;
    stub_stages[0].id = 66u; stub_stages[0].path_4x3 = p_red; stub_stages[0].path_16x9 = p_blue;
    stub_stages[1].id = 67u; stub_stages[1].path_4x3 = p_green; stub_stages[1].path_16x9 = NULL;
    stub_stages[2].id = 68u;
    stub_stages[3].id = 69u; stub_stages[3].path_4x3 = p_missing;
    invalidation_count = 0u;

    recomp_custom_stage_thumbs_install();

    CHECK(stub_stages[0].sprite_4x3 == recomp_runner_sprite_id(RECOMP_RUNNER_SPRITE_STAGE_THUMB));
    CHECK(stub_stages[0].sprite_16x9 == recomp_runner_sprite_id(RECOMP_RUNNER_SPRITE_STAGE_THUMB + 1u));
    CHECK(stub_stages[1].sprite_4x3 == recomp_runner_sprite_id(RECOMP_RUNNER_SPRITE_STAGE_THUMB + 2u));
    CHECK(stub_stages[1].sprite_16x9 == recomp_runner_sprite_id(RECOMP_RUNNER_SPRITE_STAGE_THUMB + 3u));
    CHECK(stub_stages[2].sprite_4x3 == 0u && stub_stages[2].sprite_16x9 == 0u);
    CHECK(stub_stages[3].sprite_4x3 == 0u && stub_stages[3].sprite_16x9 == 0u);
    CHECK(invalidation_count == 4u);
    CHECK(menu_pixel[23] == 0xffe01020u && menu_pixel[24] != 0u && menu_pixel[25] == 0u && menu_pixel[26] == 0u);
    CHECK(menu_name[23] != NULL && strcmp(menu_name[23], "Red") == 0);

    /* Verify runner_assets lookup and D3D texture description on XBOX_STAGE_THUMB_BASE. */
    const uint32_t rect0 = call_runner(0x000aa970u, stub_stages[0].sprite_4x3);
    const uint32_t entry0 = call_runner(0x000aa9b0u, stub_stages[0].sprite_4x3);
    CHECK(rect0 != 0u && entry0 == rect0 + 12u);
    CHECK(*recomp_memory_u16(rect0 + 4u) == RECOMP_STAGE_THUMB_WIDTH &&
        *recomp_memory_u16(rect0 + 6u) == RECOMP_STAGE_THUMB_HEIGHT);
    const uint32_t tex0 = *recomp_memory_u32(entry0);
    const uint32_t pal0 = *recomp_memory_u32(entry0 + 4u);
    const uint32_t data0 = *recomp_memory_u32(tex0 + 4u);
    const uint32_t fmt0 = *recomp_memory_u32(tex0 + 12u);
    CHECK(pal0 == 0u && data0 == XBOX_STAGE_THUMB_BASE);
    CHECK(xbox_stage_remaining(data0) == XBOX_STAGE_THUMB_SIZE);
    CHECK(xbox_texture_remaining(data0) == XBOX_STAGE_THUMB_SIZE);
    RecompD3dTextureDesc desc;
    uint32_t cpu_addr = 0u;
    CHECK(recomp_d3d_texture_describe(fmt0, 0u, data0, 32u, &desc) &&
        desc.data == XBOX_STAGE_THUMB_BASE && desc.width == 128u && desc.height == 64u &&
        desc.format_byte == RECOMP_D3D_TEXTURE_FORMAT_A8R8G8B8);
    CHECK(recomp_d3d_texture_resolve_cpu_address(desc.data, &cpu_addr) && cpu_addr == XBOX_STAGE_THUMB_BASE);

    /* Unswizzle and verify interior color and corner alpha of 4:3 (red) and 16:9 (blue). */
    uint32_t unswizzled[RECOMP_STAGE_THUMB_TEX_W * RECOMP_STAGE_THUMB_TEX_H];
    CHECK(recomp_d3d_texture_unswizzle(recomp_memory(data0, RECOMP_STAGE_THUMB_TEX_BYTES), (uint8_t *)unswizzled,
        RECOMP_STAGE_THUMB_TEX_W, RECOMP_STAGE_THUMB_TEX_H, 4u));
    CHECK(unswizzled[32u * RECOMP_STAGE_THUMB_TEX_W + 45u] == 0xffe01020u);
    CHECK(unswizzled[0] == 0x00e01020u);

    const uint32_t entry1 = call_runner(0x000aa9b0u, stub_stages[0].sprite_16x9);
    const uint32_t data1 = *recomp_memory_u32(*recomp_memory_u32(entry1) + 4u);
    CHECK(data1 == XBOX_STAGE_THUMB_BASE + RECOMP_STAGE_THUMB_TEX_BYTES);
    CHECK(recomp_d3d_texture_unswizzle(recomp_memory(data1, RECOMP_STAGE_THUMB_TEX_BYTES), (uint8_t *)unswizzled,
        RECOMP_STAGE_THUMB_TEX_W, RECOMP_STAGE_THUMB_TEX_H, 4u));
    CHECK(unswizzled[32u * RECOMP_STAGE_THUMB_TEX_W + 45u] == 0xff1030f0u);

    remove(p_red);
    remove(p_blue);
    remove(p_green);
    remove(p_bomb);
#ifdef _WIN32
    _rmdir(dir);
#else
    rmdir(dir);
#endif
}

int main(void)
{
    test_build_and_mask();
    test_png_and_install();
    if (failures != 0) fprintf(stderr, "%d custom stage thumb check(s) failed\n", failures);
    return failures != 0;
}
