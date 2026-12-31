/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "stage_material.h"
#include "custom_stages.h"
#include "custom_stage_bundle.h"
#include "custom_stage_screen.h"
#include "xbox_memory_layout.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#include <process.h>
#define make_dir(p) _mkdir(p)
#define remove_dir(p) _rmdir(p)
#else
#include <unistd.h>
#define make_dir(p) mkdir(p, 0777)
#define remove_dir(p) rmdir(p)
#endif

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

void recomp_audio_output_submit(uint32_t slot, const uint8_t *pcm, uint32_t bytes, uint32_t rate, uint32_t channels,
    uint32_t bits, int32_t volume) { (void)slot; (void)pcm; (void)bytes; (void)rate; (void)channels; (void)bits; (void)volume; }
void recomp_audio_output_reset_voice(uint32_t slot) { (void)slot; }
void recomp_dsound_buffer_mix_hint(int32_t *volume, float *wet, bool *muted) { (void)volume; (void)wet; (void)muted; }

RecompRuntime recomp_runtime;
uint8_t *recomp_fast_ram;

/* The guest RAM the hooks touch. */
typedef struct Region { uint32_t base, size; uint8_t *data; } Region;
static Region regions[] = {
    {0x00000f00u, 0x200u, NULL},  /* stack, the arguments at 0x1004 */
    {0x00003000u, 0x20u, NULL},   /* a StageAreaShift out */
    {0x00004000u, 0x100u, NULL},  /* a stage context */
    {0x00005000u, 0x20u, NULL},   /* a model */
    {0x00006000u, 0x160u, NULL},  /* four light descriptors */
    {0x003c1de0u, 4u, NULL},      /* the shadow scale */
    {0x006548f8u, 4u, NULL},      /* the shadow level */
    {0x006473dcu, 8u, NULL},      /* the end of the fall camera's default script */
    {0x00695978u, 0x47u, NULL},   /* g_stage_partner_ids */
    {0x00877c20u, 1u, NULL},      /* collision area */
    {0x00805f70u, 0x4090u, NULL}, /* the camera objects */
    {0x008783a9u, 1u, NULL},      /* g_stage_slot */
    {0x0087cfa4u, 2u, NULL},      /* g_stage_ids */
    {0x0087d08cu, 52u, NULL},     /* slot buffers and stage memory */
    {0x0087d570u, 2u, NULL},      /* fight area and the one before */
    {0x00878394u, 1u, NULL},      /* battle phase */
    {0x00df3bf0u, 2u, NULL},      /* who a danger wall hurts */
    {0x00df3c60u, 2u, NULL},      /* whose reaction has begun */
    {0x0087d225u, 1u, NULL},      /* fall state */
    {0x0087ab48u, 1u, NULL},      /* fog: scene */
    {0x0087ae30u, 0x128u, NULL},  /* the two fighters */
    {0x00df3bc4u, 1u, NULL},      /* which of them falls */
    {0x00df3a38u, 2u, NULL},      /* what throws them: aimed at a wall, */
    {0x00df3a90u, 2u, NULL},      /* how, */
    {0x00df3bc8u, 0x20u, NULL},   /* where on it, */
    {0x00df3e1cu, 8u, NULL},      /* at which type of wall */
    {0x006a8030u, 0x10u, NULL},   /* what a slam costs */
    {0x00df38c8u, 4u, NULL},      /* and a danger wall more */
    {0x008a56b0u, 1u, NULL},      /* fog: scene flag */
    {0x00df493cu, 1u, NULL},      /* fog: demo flag */
    {0x00ea64a0u, 0x20u, NULL},   /* g_fog */
    {0x008a3fecu, 8u, NULL},      /* slot loads */
    {0x00e0d640u, 0xe0u, NULL},   /* ground and wall tables */
    {0x00e0d7b8u, 1u, NULL},      /* stage suspended flag */
    {0x00877eb0u, 0x40u, NULL},   /* camera matrix */
    {0x00ea6080u, 0x40u, NULL},   /* current matrix */
    {0x00ea6834u, 4u, NULL},      /* the mark queued draws put on the ground */
    {0x00ea6888u, 0x98u, NULL},   /* xpr banks */
    {0x007ae308u, 0x160u, NULL},  /* bloom state for both slots */
    {0x00e60b50u, 0x100u, NULL},  /* mirror projection, texture, stencil, view */
    {0x00e65948u, 4u, NULL},      /* supersample mode */
    {0x00100000u, 0x1000u, NULL}, /* slot 0 .xpr buffer */
    {0x00200000u, 0x1000u, NULL}, /* slot 0 _dat.bin buffer */
    {0x00300000u, 0x40u, NULL},   /* the bank's model pointers */
    {0x00400000u, 0x40000u, NULL}, /* slot 0 effect work buffer */
    {0x00660000u, 0x2000u, NULL}, /* stage memory scratch and mirror queues */
    {XBOX_STAGE_DATA_BASE, 0x20u, NULL}, /* slot 0's vertices and textures */
    {XBOX_STAGE_DATA_BASE + XBOX_STAGE_DATA_SLOT_SIZE, 0x20u, NULL}, /* slot 1's */
};
enum { REGION_COUNT = sizeof regions / sizeof regions[0] };

uint8_t *recomp_memory(uint32_t address, size_t width)
{
    for (unsigned i = 0u; i < REGION_COUNT; ++i)
        if (address >= regions[i].base && address - regions[i].base + width <= regions[i].size)
            return regions[i].data + (address - regions[i].base);
    fprintf(stderr, "unmapped guest access 0x%08x (%u bytes)\n", (unsigned)address, (unsigned)width);
    abort();
}
uint32_t *recomp_memory_u32_checked(uint32_t address) { return (uint32_t *)(void *)recomp_memory(address, 4u); }

static uint32_t *u32(uint32_t address) { return recomp_memory_u32_checked(address); }
static uint8_t *u8(uint32_t address) { return recomp_memory(address, 1u); }
static float f32(uint32_t address)
{
    float value;
    memcpy(&value, recomp_memory(address, 4u), 4u);
    return value;
}
static void put_f32(uint32_t address, float value) { memcpy(recomp_memory(address, 4u), &value, 4u); }
static uint32_t arg(unsigned i) { return *u32(recomp_runtime.registers.esp + 4u * i); }
static void ret(uint32_t eax)
{
    recomp_runtime.registers.eax = eax;
    recomp_runtime.registers.esp += 4u;
}

/* The lifted originals: each counts its calls and returns a marker. */
static unsigned retail_calls[8];
static uint8_t camera_held;
void sub_00039390(void)
{
    camera_held = *recomp_memory(0x00806a01u, 1u);
    ret(0x9390u);
}
static uint32_t camera_walls, camera_seen;
void sub_0003C8D0(void) { camera_walls = *recomp_memory_u32_checked(0x00e0d65cu); camera_seen = arg(1u); ret(0xc8d0u); }
void sub_0004B4E0(void) { camera_walls = *recomp_memory_u32_checked(0x00e0d65cu); camera_seen = arg(1u); ret(0xb4e0u); }
void sub_000D42C0(void) { ++retail_calls[0]; ret(0x42c0u); }
void sub_00143B10(void) { ++retail_calls[1]; ret(0x3b10u); }
void sub_000C3DB0(void) { ret(0x3db0u); }
void sub_00144660(void) { ++retail_calls[2]; ret(0x4660u); }
void sub_001441B0(void) { ret(0x41b0u); }
void sub_0025EE10(void) { ++retail_calls[3]; ret(0xee10u); }
static unsigned glow_retail_calls;
void sub_0025EF80(void) { ++glow_retail_calls; ret(0xef80u); }
static bool skip_hidden_draw;
bool recomp_live_skip_hidden_draw(void) { return skip_hidden_draw; }
void sub_00100E50(void) { ++retail_calls[4]; ret(0x0e50u); }
static unsigned step_calls, body_fall_calls;
void sub_000E5B60(void) { ++step_calls; ret(0u); }
void sub_000E5AD0(void) { ++body_fall_calls; ret(0u); }
static unsigned boundary_calls, follow_calls, reaction, reaction_side;
void sub_00107550(void) /* the second fighter hits a danger wall */
{
    ++boundary_calls;
    *recomp_memory(0x00df3bf1u, 1u) = 1u;
    *recomp_memory(0x0087ae30u + 0x94u + 0x44u, 1u) = 4u;
    ret(0u);
}
void sub_00101440(void) { ret(0x100u + arg(2u)); }
void sub_0010CE00(void) { reaction = arg(1u); reaction_side = arg(2u); ret(0u); }
void sub_0014B010(void) { ++follow_calls; ret(0xb010u); }
void sub_00101D60(void) { ++retail_calls[5]; ret(0x1d60u); }
void sub_00106050(void) { ret(0x6050u); }
static uint32_t made_for_a_wall;
void sub_0010BBA0(void) { ret(made_for_a_wall); }
void sub_00100F50(void) { ret(0x0f50u); }
void sub_000E00D0(void) { ret(0x00d0u); }
void sub_000E4F50(void) { ret(0x4f50u); }
static unsigned danger_calls;
void sub_00101B80(void) { ++danger_calls; ret(0x1b80u); }
void sub_00101B10(void) { ret(0x1b10u); }
/* As the game does on a stage without an exploding floor: it drops a slam's event. */
void sub_00107B60(void)
{
    for (unsigned f = 0u; f < 2u; ++f)
        if (*recomp_memory(0x0087ae95u + 0x94u * f, 1u) != 2u) *recomp_memory(0x0087ae95u + 0x94u * f, 1u) = 0u;
    ret(0x7b60u);
}
static uint32_t sfx_kind, sfx_id;
void sub_000D46F0(void)
{
    ++retail_calls[6];
    sfx_kind = arg(1u);
    sfx_id = arg(2u);
    ret(0x1000u + (sfx_id & 0xffffu));
}
void sub_0014C430(void)
{
    ++retail_calls[7];
    *u32(0x006548f8u) = 0x1234u;
    ret(0u);
}
void sub_0026B300(void) { ret(0u); }
static unsigned light_calls, fog_calls, fog_commits;
static unsigned fighter_light_calls;
void sub_00116C30(void) { ++fighter_light_calls; ret(0x6c30u); }
void sub_00118570(void) { ++light_calls; ret(0x8570u); }
void sub_00118C90(void) { ++fog_calls; ret(0x8c90u); }
void sub_00286160(void) { ++fog_commits; ret(0u); }
static uint32_t unload_stage, unload_slot, unload_calls;
void sub_00149F90(void)
{
    ++unload_calls;
    unload_stage = arg(1u);
    unload_slot = arg(2u);
    ret(0u);
}
static uint32_t bank_address, bank_data, bank_ok = 1u, bank_magic;
void sub_0028A080(void)
{
    bank_address = arg(1u);
    bank_data = arg(2u);
    bank_magic = *u32(bank_data);
    *u32(bank_address + 0x34u) = 0x00300000u;
    *u32(bank_address + 0x3cu) = 2u;
    ret(bank_ok);
}

/* The render calls go through dispatch: record each with ECX and arguments, and what model_draw sees. */
static uint32_t dispatched[64], dispatched_ecx[64], dispatched_arg0[64], dispatched_arg1[64], dispatch_count;
static RecompStageGlow filter_glow;
static unsigned filter_calls;
static float translated[3], drawn_matrix[16];
void recomp_dispatch_indirect_site(uint32_t guest_address, uint32_t saved_esp, const char *member, int line)
{
    (void)member;
    (void)line;
    const uint32_t pushed = saved_esp - recomp_runtime.registers.esp;
    if (dispatch_count < 64u) {
        dispatched[dispatch_count] = guest_address;
        dispatched_ecx[dispatch_count] = recomp_runtime.registers.ecx;
        dispatched_arg0[dispatch_count] = pushed >= 8u ? *u32(recomp_runtime.registers.esp + 4u) : 0u;
        dispatched_arg1[dispatch_count] = pushed >= 12u ? *u32(recomp_runtime.registers.esp + 8u) : 0u;
        ++dispatch_count;
    }
    if (guest_address == 0x00279d60u || guest_address == 0x0027a070u) *u32(0x00ea6834u) = 0u; /* as its render reset does */
    if (guest_address == 0x00283ea0u) { /* the camera: identity here */
        static const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        memcpy(recomp_memory(0x00ea6080u, 64u), identity, 64u);
    } else if (guest_address == 0x00283fc0u) {
        memcpy(translated, recomp_memory(recomp_runtime.registers.esp + 4u, 12u), 12u);
    } else if (guest_address == 0x00288aa0u) {
        memcpy(drawn_matrix, recomp_memory(0x00ea6080u, 64u), 64u);
    } else if (guest_address == 0x00275270u) {
        filter_glow = recomp_stage_glow;
        ++filter_calls;
    }
    ret(0u);
}

/* Calls a hook as the game would: the return address, then two cdecl arguments. */
static uint32_t call_return = 0x00123456u;
static uint32_t call(uint32_t address, uint32_t a, uint32_t b)
{
    RecompFunction function = recomp_custom_stages_lookup_manual(address);
    if (function == NULL) return 0xdeadu;
    recomp_runtime.registers.esp = 0x1000u;
    *u32(0x1000u) = call_return;
    *u32(0x1004u) = a;
    *u32(0x1008u) = b;
    function();
    return recomp_runtime.registers.esp == 0x1004u ? recomp_runtime.registers.eax : 0xbeefu;
}

/* ---- Bundles on disk ---------------------------------------------------------- */

static char created[128][512];
static unsigned created_count;

static void path_join(char *out, const char *a, const char *b)
{
#ifdef _WIN32
    snprintf(out, 512, "%s\\%s", a, b);
#else
    snprintf(out, 512, "%s/%s", a, b);
#endif
}

static void dir_at(const char *path)
{
    make_dir(path);
    snprintf(created[created_count++], 512, "%s", path);
}

static void file_at(const char *folder, const char *name, const void *data, size_t size)
{
    char path[512];
    path_join(path, folder, name);
    FILE *file = fopen(path, "wb");
    CHECK(file != NULL);
    if (file == NULL) return;
    fwrite(data, 1u, size, file);
    fclose(file);
    snprintf(created[created_count++], 512, "%s", path);
}

static void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4u); }

/* Two sub-areas, each a 2x2 heightmap, two vertices and one wall segment. */
enum { SUBAREA_SIZE = 52, COLLISION_SIZE = 8 + 2 * SUBAREA_SIZE };
static uint8_t collision[COLLISION_SIZE];
static void build_collision(void)
{
    for (unsigned i = 0u; i < 2u; ++i) {
        const uint32_t sub = 8u + i * SUBAREA_SIZE;
        put32(collision + i * 4u, sub);
        put32(collision + sub, 12u);      /* heightmap: 8 bytes */
        put32(collision + sub + 4u, 20u); /* vertices: 24 bytes */
        put32(collision + sub + 8u, 44u); /* one segment: v0 0, v1 1 */
        collision[sub + 12u] = (uint8_t)(0x10u + i);
        collision[sub + 46u] = 1u;
    }
}

static const char ARENA_JSON[] =
    "{\n"
    "  \"name\": \"Test Arena\", \"author\": \"tester\", \"tag_mode_allowed\": true,\n"
    "  \"thumbnail_stage_id\": 10, \"thumbnail_4x3\": \"thumb_4x3.png\", \"thumbnail_16x9\": \"thumb_16x9.png\",\n"
    "  \"sfx_bank_stage_id\": 5, \"reverb_preset\": 3, \"shadow_intensity\": 1.5,\n"
    "  \"effects\": {\"room\": {\"ceiling\": 2.5}},\n"
    "  \"future\": {\"nested\": [1, 2.5e1, {\"x\": null}], \"s\": \"a\\\"b\"},\n"
    "  \"lighting\": {\"ambient\": [0.25, 0.5, 0.75],\n"
    "    \"lights\": [{\"type\": \"directional\", \"diffuse\": [1, 0.5, 2], \"pitch\": 1024, \"yaw\": 65535},\n"
    "               {\"type\": \"point\", \"position\": [0, 7.5, -1], \"range\": 50, \"future\": 1}],\n"
    "    \"fog\": {\"color\": [0.5, 0.25, 1], \"near\": -20, \"far\": 300},\n"
    "    \"scenery\": {\"sky\": [0.1, 0.2, 0.3], \"ground\": [0.4, 0.5, 0.6],\n"
    "      \"lights\": [{\"type\": \"directional\", \"pitch\": 16384, \"diffuse\": [1, 1, 1]},\n"
    "                 {\"type\": \"point\", \"position\": [1, 2, 3], \"attenuation\": [1, 2, 3], \"range\": 9}],\n"
    "      \"fog\": {\"far\": 50, \"far_color\": [1, 0, 0], \"middle\": 30, \"middle_color\": [0, 1, 0],\n"
    "              \"near\": 10, \"amount\": 0.5}}},\n"
    "  \"models\": [\n"
    "    {\"model_index\": 1, \"pos\": [1, 2, 3], \"rot\": [0, 0, 0], \"scale\": [2, 2, 2]},\n"
    "    {\"model_index\": 7, \"pos\": [0, 0, 0]}\n"
    "  ],\n"
    "  \"areas\": [\n"
    "    {\"grid_w\": 2, \"grid_h\": 2, \"cell_size\": 4, \"height_scale\": 64, \"base_y\": -1,\n"
    "     \"min_x\": -4, \"min_z\": -4, \"max_x\": 4, \"max_z\": 4, \"subarea_index\": 0, \"wall_count\": 1,\n"
    "     \"danger_walls\": true, \"danger_slam\": true, \"danger_throws\": true, \"danger_floor\": 3.6},\n"
    "    {\"grid_w\": 2, \"grid_h\": 2, \"cell_size\": 8, \"height_scale\": 32, \"base_y\": -9.5,\n"
    "     \"min_x\": -8, \"min_z\": -6, \"max_x\": 8, \"max_z\": 6, \"subarea_index\": 1, \"wall_count\": 1,\n"
    "     \"allow_fall\": true, \"bounce_damage\": 20, \"bounce_z\": -17}\n"
    "  ],\n"
    "  \"transitions\": [\n"
    "    {\"from_area\": 1, \"dx\": 1.5, \"dy\": -2, \"dz\": 0.25, \"yaw\": 16384, \"swap_slot\": 0,\n"
    "     \"mode_override\": 2, \"skip_xform\": 1},\n"
    "    {\"from_area\": 5, \"land\": [-9, 3, -26, -23], \"posts\": [10, 16.5]}\n"
    "  ]\n"
    "}\n";
static const char BEACH_JSON[] =
    "{\"areas\": [{\"grid_w\": 2, \"grid_h\": 2, \"cell_size\": 1, \"height_scale\": 1,"
    " \"min_x\": 0, \"min_z\": 0, \"max_x\": 1, \"max_z\": 1, \"subarea_index\": 1, \"wall_count\": 1}]}";
/* The stage editors' lighting: ambient RGBA, a sun, a shadow and fog. */
static const char SUN_JSON[] =
    "{\"lighting\": {\"ambient\": [0.5, 0.5, 0.25, 1.0], \"sun_dir\": [2, 0, 0], \"sun_color\": [1, 0.75, 0.5],"
    " \"shadow\": 0.25},"
    " \"areas\": [{\"grid_w\": 2, \"grid_h\": 2, \"cell_size\": 1, \"height_scale\": 1,"
    " \"min_x\": 0, \"min_z\": 0, \"max_x\": 1, \"max_z\": 1, \"subarea_index\": 1, \"wall_count\": 1}]}";
static const char GLOW_MIRROR_JSON[] =
    "{\"lighting\": {\"glow\": {\"threshold\": [0.8, 0.6, 0.4], \"gain\": [1.25, 0, 0.5], \"radius\": 3.5}},"
    " \"effects\": {\"flipbooks\": ["
    "   {\"frames\": [1], \"period\": 1, \"scene\": false, \"instances\": [{\"pos\": [0, 0, 0]}]},"
    "   {\"frames\": [0], \"period\": 1, \"mirror\": false, \"instances\": [{\"pos\": [0, 0, 0]}]}], \"mirror_y\": -17.5},"
    " \"areas\": [{\"grid_w\": 2, \"grid_h\": 2, \"cell_size\": 1, \"height_scale\": 1,"
    " \"min_x\": 0, \"min_z\": 0, \"max_x\": 1, \"max_z\": 1, \"subarea_index\": 1, \"wall_count\": 1}]}";
static const char SWAY_JSON[] =
    "{\"lighting\": {\"scenery\": {\"lights\": [{\"type\": \"directional\", \"pitch\": 0, \"yaw\": 0, \"diffuse\": [1, 1, 1]}],"
    " \"light_sway\": [{\"period\": 4, \"yaw\": 16384, \"pitch\": 0}]}},"
    " \"areas\": [{\"grid_w\": 2, \"grid_h\": 2, \"cell_size\": 1, \"height_scale\": 1,"
    " \"min_x\": 0, \"min_z\": 0, \"max_x\": 1, \"max_z\": 1, \"subarea_index\": 1, \"wall_count\": 1}]}";
/* A wall that leads into the second area. */
static const char THROUGH_JSON[] =
    "{\"areas\": [{\"grid_w\": 2, \"grid_h\": 2, \"cell_size\": 1, \"height_scale\": 1,"
    " \"min_x\": 0, \"min_z\": 0, \"max_x\": 1, \"max_z\": 1, \"subarea_index\": 0, \"wall_count\": 1,"
    " \"danger_walls\": true, \"danger_through\": true},"
    " {\"grid_w\": 2, \"grid_h\": 2, \"cell_size\": 1, \"height_scale\": 1,"
    " \"min_x\": 0, \"min_z\": 0, \"max_x\": 1, \"max_z\": 1, \"subarea_index\": 1, \"wall_count\": 1}],"
    " \"area_models\": [[0], [1]],"
    " \"transitions\": [{\"from_area\": 1, \"land\": [1, 3, -9, -8], \"follow\": [0.5, 1.5, -7, -6]}]}";
static const char BAD_GLOW_JSON[] =
    "{\"lighting\": {\"glow\": {\"radius\": 0}},"
    " \"areas\": [{\"grid_w\": 2, \"grid_h\": 2, \"cell_size\": 1, \"height_scale\": 1,"
    " \"min_x\": 0, \"min_z\": 0, \"max_x\": 1, \"max_z\": 1, \"subarea_index\": 1, \"wall_count\": 1}]}";
static const char BAD_WALLS_JSON[] =
    "{\"areas\": [{\"grid_w\": 2, \"grid_h\": 2, \"cell_size\": 1, \"height_scale\": 1,"
    " \"min_x\": 0, \"min_z\": 0, \"max_x\": 1, \"max_z\": 1, \"wall_count\": 50}]}";
static const char BAD_THUMB_JSON[] =
    "{\"thumbnail_4x3\": \"../escape.png\","
    " \"areas\": [{\"grid_w\": 2, \"grid_h\": 2, \"cell_size\": 1, \"height_scale\": 1,"
    " \"min_x\": 0, \"min_z\": 0, \"max_x\": 1, \"max_z\": 1, \"subarea_index\": 1, \"wall_count\": 1}]}";
static const char TRUNCATED_JSON[] = "{\"areas\": [";
/* Its motions lie past the end of collision.bin. */
static const char VAULT_JSON[] =
    "{\"effects\": {\"vault\": {\"rails\": [[-1, 1, -5, 5]], \"motions\": [[5, 64, 64, 64, 64]]}},"
    " \"areas\": [{\"grid_w\": 2, \"grid_h\": 2, \"cell_size\": 1, \"height_scale\": 1,"
    " \"min_x\": 0, \"min_z\": 0, \"max_x\": 1, \"max_z\": 1, \"subarea_index\": 1, \"wall_count\": 1}]}";
/* One rail along z, and motions that a longer collision.bin has room for. */
static const char ROAD_JSON[] =
    "{\"effects\": {\"vault\": {\"rails\": [[-1, 1, -5, 5]], \"motions\": [[5, 512, 768, 512, 768]]}},"
    " \"areas\": [{\"grid_w\": 2, \"grid_h\": 2, \"cell_size\": 1, \"height_scale\": 1,"
    " \"min_x\": 0, \"min_z\": 0, \"max_x\": 1, \"max_z\": 1, \"subarea_index\": 1, \"wall_count\": 1}]}";

enum { XPR_HEADER = 28u };

static void bundle(const char *stages, const char *slug, const char *json, bool with_collision)
{
    char folder[512];
    /* One vertex buffer, its data 4 bytes into the 8-byte data section. */
    uint8_t xpr[XPR_HEADER + 8u] = {0};
    put32(xpr, 0x30525058u);
    put32(xpr + 4u, sizeof xpr);
    put32(xpr + 8u, XPR_HEADER);
    put32(xpr + 12u, 1u);
    put32(xpr + 16u, 4u);
    put32(xpr + 24u, 0xffffffffu);
    put32(xpr + XPR_HEADER + 4u, 0xc0ffee00u);
    if (strcmp(slug, "headless") == 0) put32(xpr + 8u, 0u);
    if (strcmp(slug, "cut") == 0) put32(xpr + 4u, sizeof xpr + 1u);
    if (strcmp(slug, "stray") == 0) put32(xpr + 16u, 8u); /* past the data */
    if (strcmp(slug, "endless") == 0) put32(xpr + 24u, 0u); /* no end mark */
    path_join(folder, stages, slug);
    dir_at(folder);
    file_at(folder, "stage.json", json, strlen(json));
    file_at(folder, "stage.xpr", xpr, sizeof xpr);
    if (with_collision) file_at(folder, "collision.bin", collision, sizeof collision);
}

/* zeta comes first through order.txt, then alpha and many by name; .hidden and
   _off are off; only arena of alpha's is whole; many's seventh finds every
   id taken. */
static void build_mods(const char *root, char *mods)
{
    char folder[512], stages[512];
    dir_at(root);
    path_join(mods, root, "mods");
    dir_at(mods);
    file_at(mods, "order.txt", "zeta\r\n", 6u);
    const char *names[4] = {"alpha", "zeta", "many", ".hidden"};
    for (unsigned i = 0u; i < 4u; ++i) {
        path_join(folder, mods, names[i]);
        dir_at(folder);
        path_join(stages, folder, "stages");
        dir_at(stages);
        if (i == 0u) {
            bundle(stages, "arena", ARENA_JSON, true);
            bundle(stages, "badglow", BAD_GLOW_JSON, true);
            bundle(stages, "badthumb", BAD_THUMB_JSON, true);
            bundle(stages, "badwalls", BAD_WALLS_JSON, true);
            bundle(stages, "broken", BEACH_JSON, false);
            bundle(stages, "headless", BEACH_JSON, true);
            bundle(stages, "cut", BEACH_JSON, true);
            bundle(stages, "stray", BEACH_JSON, true);
            bundle(stages, "endless", BEACH_JSON, true);
            bundle(stages, "truncated", TRUNCATED_JSON, true);
            bundle(stages, "vault", VAULT_JSON, true);
            bundle(stages, "_off", BEACH_JSON, true);
        } else if (i == 1u) {
            bundle(stages, "beach", BEACH_JSON, true);
        } else if (i == 2u) {
            for (unsigned s = 0u; s < 7u; ++s) {
                char slug[8];
                snprintf(slug, sizeof slug, "s%u", s);
                bundle(stages, slug, s == 0u ? SUN_JSON : s == 1u ? GLOW_MIRROR_JSON : s == 2u ? SWAY_JSON :
                    s == 3u ? THROUGH_JSON : s == 4u ? ROAD_JSON : BEACH_JSON, s != 4u);
                if (s != 4u) continue;
                static uint8_t road[1024];
                memcpy(road, collision, sizeof collision);
                memset(road + 768u, 0xff, 16u); /* the script ends */
                path_join(folder, stages, slug);
                file_at(folder, "collision.bin", road, sizeof road);
            }
        } else {
            bundle(stages, "hidden", BEACH_JSON, true);
        }
    }
}

static void remove_created(void)
{
    while (created_count > 0u) {
        const char *path = created[--created_count];
        if (remove(path) != 0) remove_dir(path); /* Windows' remove takes only files */
    }
}

/* ---- Tests ------------------------------------------------------------------------ */

static void test_nothing_installed(void)
{
    CHECK(recomp_custom_stages_lookup_manual(0x00135410u) == NULL);
    CHECK(recomp_custom_stages_count() == 0u && recomp_custom_stages_digest() == 0u);
    CHECK(!recomp_custom_stage_is_custom(66u) && recomp_custom_stage_name(66u) == NULL);
    CHECK(call(0x00101d60u, 66u, 1u) == 0x1d60u && retail_calls[5] == 1u);
    CHECK(call(0x00101b80u, 66u, 0u) == 0x1b80u && danger_calls == 1u);
    CHECK(call(0x0025ee10u, 0x4000u, 0u) == 0xee10u && retail_calls[3] == 1u);
}

static void test_discovery(const char *mods)
{
    CHECK(recomp_custom_stages_install(mods) == 8u);
    CHECK(recomp_custom_stage_id(0u) == 66u && strcmp(recomp_custom_stage_name(66u), "beach") == 0);
    CHECK(recomp_custom_stage_id(1u) == 67u && strcmp(recomp_custom_stage_name(67u), "Test Arena") == 0);
    static const uint8_t ids[8] = {66u, 67u, 68u, 69u, 70u, 4u, 6u, 22u};
    for (unsigned i = 0u; i < 8u; ++i) CHECK(recomp_custom_stage_id(i) == ids[i] && recomp_custom_stage_is_custom(ids[i]));
    CHECK(recomp_custom_stage_id(8u) == 0xffu);
    CHECK(recomp_custom_stage_thumbnail(67u) == 10u && recomp_custom_stage_thumbnail(68u) == 18u &&
        recomp_custom_stage_thumbnail(1u) == 0xffu);
    CHECK(recomp_custom_stage_thumb_path(67u, false) != NULL &&
        strstr(recomp_custom_stage_thumb_path(67u, false), "thumb_4x3.png") != NULL &&
        recomp_custom_stage_thumb_path(67u, true) != NULL &&
        strstr(recomp_custom_stage_thumb_path(67u, true), "thumb_16x9.png") != NULL &&
        recomp_custom_stage_thumb_path(66u, false) == NULL &&
        recomp_custom_stage_thumb_path(18u, false) == NULL);
    uint32_t sn = 0u, sw = 0u;
    CHECK(!recomp_custom_stage_thumb_sprites(67u, &sn, &sw));
    recomp_custom_stage_set_thumb_sprites(67u, 0x01f00044u, 0x01f00045u);
    CHECK(recomp_custom_stage_thumb_sprites(67u, &sn, &sw) && sn == 0x01f00044u && sw == 0x01f00045u);
    CHECK(!recomp_custom_stage_thumb_sprites(66u, &sn, &sw));
    CHECK(strcmp(recomp_custom_stage_name(68u), "s0") == 0 && strcmp(recomp_custom_stage_name(22u), "s5") == 0);
    CHECK(!recomp_custom_stage_is_custom(18u) && !recomp_custom_stage_is_custom(0u));
    CHECK(recomp_custom_stage_tag_allowed(67u) && !recomp_custom_stage_tag_allowed(66u) &&
        !recomp_custom_stage_tag_allowed(18u));
}

static void test_digest(const char *mods)
{
    const uint64_t first = recomp_custom_stages_digest();
    CHECK(first != 0u);
    CHECK(recomp_custom_stages_install(mods) == 8u && recomp_custom_stages_digest() == first);
    char path[512], folder[512];
    path_join(folder, mods, "zeta");
    path_join(path, folder, "stages");
    path_join(folder, path, "beach");
    path_join(path, folder, "stage.json");
    FILE *file = fopen(path, "ab"); /* trailing whitespace: still valid, other bytes */
    CHECK(file != NULL);
    if (file != NULL) {
        fputs("\n", file);
        fclose(file);
    }
    CHECK(recomp_custom_stages_install(mods) == 8u && recomp_custom_stages_digest() != first);
}

static void test_slot_load(void)
{
    *u32(0x0087d08cu) = 0x00200000u; /* slot 0: _dat.bin, then .xpr */
    *u32(0x0087d090u) = 0x00100000u;
    uint8_t *load = u8(0x008a3fecu);
    /* A retail stage takes the game's own path. */
    load[0] = 0u; load[2] = 18u; load[3] = 0xffu;
    CHECK(call(0x000d42c0u, 0u, 0u) == 0x42c0u && retail_calls[0] == 1u);
    load[0] = 0xffu; load[2] = 67u;
    CHECK(call(0x000d42c0u, 0u, 0u) == 0x42c0u && retail_calls[0] == 2u); /* already loaded */
    load[0] = 1u; load[3] = 30u;
    CHECK(call(0x000d42c0u, 0u, 0u) == 0u);
    CHECK(retail_calls[0] == 2u && unload_calls == 1u && unload_stage == 30u && unload_slot == 0u);
    CHECK(load[0] == 0xffu && load[2] == 67u && load[3] == 67u && *u8(0x0087cfa4u) == 67u);
    CHECK(bank_address == 0x00ea6888u && bank_data == 0x00100000u && bank_magic == 0x30525058u);
    CHECK(memcmp(recomp_memory(0x00200000u, sizeof collision), collision, sizeof collision) == 0);
    /* The game adds file + header size to each offset: that must reach the slot's own data block. */
    CHECK(*u32(0x00100010u) + 0x00100000u + XPR_HEADER == XBOX_STAGE_DATA_BASE + 4u);
    CHECK(*u32(XBOX_STAGE_DATA_BASE + 4u) == 0xc0ffee00u);
    *u32(0x0087d0a0u) = 0x00200000u;
    *u32(0x0087d0a4u) = 0x00100000u;
    *u32(0x0087d0a8u) = 0x00400000u;
    load[4] = 0u; load[6] = 67u; load[7] = 0xffu;
    CHECK(call(0x000d42c0u, 1u, 0u) == 0u);
    CHECK(*u32(0x00100010u) + 0x00100000u + XPR_HEADER == XBOX_STAGE_DATA_BASE + XBOX_STAGE_DATA_SLOT_SIZE + 4u);
    CHECK(*u32(XBOX_STAGE_DATA_BASE + XBOX_STAGE_DATA_SLOT_SIZE + 4u) == 0xc0ffee00u);
    /* An empty slot unloads nothing. */
    load[0] = 0u; load[3] = 0xffu;
    CHECK(call(0x000d42c0u, 0u, 0u) == 0u && unload_calls == 1u && load[3] == 67u);
}

static unsigned sfx_fallback_calls;
static void dummy_sfx_fallback(void)
{
    ++sfx_fallback_calls;
    recomp_runtime.registers.eax = 0xfeedbeefu;
    recomp_runtime.registers.esp += 4u;
}

static void test_sfx(void)
{
    CHECK(call(0x000d46f0u, 1u, 67u) == 0x1005u && sfx_kind == 1u && sfx_id == 5u);
    CHECK(call(0x000d46f0u, 1u, 66u) == 0x1012u && sfx_id == 18u); /* the default bank */
    CHECK(call(0x000d46f0u, 1u, 18u) == 0x1012u && sfx_id == 18u);
    CHECK(call(0x000d46f0u, 0u, 67u) == 0x1043u && sfx_kind == 0u && sfx_id == 67u);
    CHECK(retail_calls[6] == 4u);
    /* Chained fallback runs for non-stage and retail-stage requests, never for custom stage requests. */
    sfx_fallback_calls = 0u;
    recomp_runtime.registers.esp = 0x1000u;
    *u32(0x1000u) = 0xdeadbeefu;
    *u32(0x1004u) = 2u;
    *u32(0x1008u) = 20u;
    recomp_custom_stages_sfx_bank_with_fallback(dummy_sfx_fallback);
    CHECK(sfx_fallback_calls == 1u && recomp_runtime.registers.eax == 0xfeedbeefu);
    recomp_runtime.registers.esp = 0x1000u;
    *u32(0x1000u) = 0xdeadbeefu;
    *u32(0x1004u) = 1u;
    *u32(0x1008u) = 67u;
    recomp_custom_stages_sfx_bank_with_fallback(dummy_sfx_fallback);
    CHECK(sfx_fallback_calls == 1u && recomp_runtime.registers.eax == 0x1005u && sfx_id == 5u);
}

static void test_collision(void)
{
    *u8(0x008783a9u) = 0u;
    *u32(0x00e0d708u) = 0x00200000u;
    *u8(0x0087d570u) = 5u;
    CHECK(call(0x00144660u, 0u, 0u) == 0u && *u8(0x00877c20u) == 1u); /* clamped to the last area */
    *u8(0x0087d570u) = 0u;
    CHECK(call(0x00144660u, 0u, 0u) == 0u && *u8(0x00877c20u) == 0u);
    *u8(0x00877c20u) = 1u;
    CHECK(call(0x00143b10u, 0u, 0u) == 0u);
    const uint32_t sub = 0x00200000u + 8u + SUBAREA_SIZE;
    CHECK(f32(0x00e0d690u) == 8.0f && f32(0x00e0d694u) == 32.0f && f32(0x00e0d698u) == -9.5f);
    CHECK(f32(0x00e0d69cu) == -8.0f && f32(0x00e0d6a0u) == -6.0f && f32(0x00e0d6a4u) == 8.0f &&
        f32(0x00e0d6a8u) == 6.0f);
    CHECK(*u32(0x00e0d6acu) == 2u && *u32(0x00e0d6b0u) == 2u);
    CHECK(*u32(0x00e0d6b4u) == sub + 12u && *u32(0x00e0d6e8u) == sub + 12u && *u8(sub + 12u) == 0x11u);
    CHECK(*u32(0x00e0d658u) == sub && *u32(0x00e0d65cu) == 1u);
    CHECK(*u32(0x00e0d660u) == sub + 20u && *u32(0x00e0d664u) == sub + 44u);
    *u32(0x00e0d64cu) = 7u;
    *u8(0x00877c20u) = 0u;
    CHECK(call(0x00143b10u, 0u, 0u) == 0u && *u32(0x00e0d64cu) == 0u && *u32(0x00e0d658u) == 0x00200008u &&
        f32(0x00e0d690u) == 4.0f);
    CHECK(retail_calls[1] == 0u && retail_calls[2] == 0u);
}

static void test_transitions(void)
{
    *u8(0x0087d570u) = 1u;
    memset(recomp_memory(0x3000u, 0x20u), 0xcc, 0x20u);
    CHECK(call(0x00100e50u, 0x3000u, 0u) == 2u);
    /* Both the first and the last camera forget the stage, so that the fall camera starts anew. */
    CHECK(*u8(0x00806aa4u) == 0xffu && *u8(0x00806aa4u + 4u * 0xce0u) == 0xffu);
    CHECK(*u8(0x006473dcu) == 2u && f32(0x006473e0u) == -1000.0f); /* and goes on, as the area lets a fall pass */
    CHECK(f32(0x3000u) == 1.5f && f32(0x3004u) == -2.0f && f32(0x3008u) == 0.25f);
    CHECK(*u8(0x300cu) == 0x00u && *u8(0x300du) == 0x40u && *u8(0x300eu) == 0u && *u8(0x300fu) == 2u &&
        *u8(0x3010u) == 1u && *u8(0x3011u) == 0u && *u8(0x3013u) == 0u && *u8(0x3014u) == 0xccu);
    /* A fall from outside the landing place is moved into it: here the second fighter's. */
    const float at[3] = {-18.0f, -9.0f, -24.0f};
    *u8(0x0087d570u) = 5u;
    *u8(0x00df3bc4u) = 1u;
    memcpy(recomp_memory(0x0087aec8u, sizeof at), at, sizeof at);
    CHECK(call(0x00100e50u, 0x3000u, 0u) == 0u && f32(0x3000u) == -9.0f && f32(0x3004u) == 0.0f && f32(0x3008u) == 0.0f);
    *u8(0x0087d570u) = 0u;
    CHECK(call(0x00100e50u, 0x3000u, 0u) == 0xffu);
    CHECK(*u8(0x006473dcu) == 0u && f32(0x006473e0u) == 0.0f);
    /* A stage without a shore keeps the game's own step sounds. */
    call(0x000e5b60u, 0u, 1u);
    call(0x000e5ad0u, 0u, 2u);
    CHECK(step_calls == 1u && body_fall_calls == 1u);
    CHECK(call(0x00101d60u, 67u, 1u) == 1u && call(0x00101d60u, 67u, 0u) == 0u && call(0x00101d60u, 67u, 9u) == 0u);
    CHECK(call(0x00101d60u, 0x12u, 2u) == 0x1d60u);
    /* Live walls in the areas that say so: the fighter is slammed, not sent over the wall, but thrown as at a
       danger wall. Retail ids keep theirs. */
    CHECK(call(0x00101b10u, 67u, 0u) == 1u && call(0x00101b10u, 67u, 1u) == 0u && call(0x00101b10u, 67u, 9u) == 0u);
    CHECK(call(0x00101b10u, 0x0cu, 0u) == 0x1b10u);
    CHECK(call(0x00101b80u, 67u, 0u) == 0u && call(0x00101b80u, 67u, 1u) == 0u && call(0x00101b80u, 67u, 9u) == 0u);
    call_return = 0x0010608eu;
    CHECK(call(0x00101b80u, 67u, 0u) == 1u && call(0x00101b80u, 67u, 1u) == 0u);
    call_return = 0x00123456u;
    CHECK(call(0x00101b80u, 66u, 0u) == 0u && call(0x00101b80u, 0x0cu, 0u) == 0x1b80u && danger_calls == 2u);
    CHECK(retail_calls[4] == 0u && retail_calls[5] == 2u);
    /* A stage without a vault keeps the game's walls and moves. */
    CHECK(call(0x00101440u, 0u, 0u) == 0x100u && call(0x00100f50u, 0u, 0u) == 0x0f50u);
    CHECK(call(0x00106050u, 0u, 0u) == 0x6050u);
    CHECK(call(0x000e00d0u, 0u, 0u) == 0x00d0u && call(0x000e4f50u, 0u, 0u) == 0x4f50u);
}

/* Fighter f with a motion event at (x, 0), knocked (kind) at a wall that the game took for an ordinary one. */
static void put_slam(unsigned f, uint8_t event, float x, uint8_t kind, uint32_t wall)
{
    *u8(0x0087ae95u + 0x94u * f) = event;
    put_f32(0x0087ae34u + 0x94u * f, x);
    put_f32(0x0087ae3cu + 0x94u * f, 0.0f);
    *u8(0x0087ae74u + 0x94u * f) = 1u;
    *u8(0x00df3a38u + f) = 1u;
    *u8(0x00df3a90u + f) = kind;
    *u32(0x00df3e1cu + 4u * f) = wall;
}

static void test_danger_floor(void)
{
    *u8(0x0087d570u) = 0u;
    put_slam(0u, 1u, 3.5f, 2u, 0x14u);
    put_slam(1u, 4u, -3.7f, 2u, 0x12u);
    call(0x00107b60u, 0u, 0u);
    CHECK(*u8(0x0087ae95u) == 1u && *u8(0x0087af29u) == 0u); /* only within the circle */
    CHECK(*u8(0x0087ae74u) == 4u && *u8(0x0087af08u) == 1u); /* only at the danger wall */
    CHECK(f32(0x006a8034u) == 4.0f && f32(0x006a803cu) == 10.0f);
    put_slam(0u, 2u, 0.0f, 1u, 0x14u);
    call(0x00107b60u, 0u, 0u);
    CHECK(*u8(0x0087ae95u) == 2u && *u8(0x0087ae74u) == 1u); /* a throw's own slam into the wall; not knocked at it */
    /* An area without them, as a retail stage, costs what it always did. */
    *u8(0x0087d570u) = 1u;
    put_slam(0u, 1u, 0.0f, 2u, 0x14u);
    call(0x00107b60u, 0u, 0u);
    CHECK(*u8(0x0087ae95u) == 0u && *u8(0x0087ae74u) == 1u && f32(0x006a8034u) == 8.0f && f32(0x006a803cu) == 20.0f);
    CHECK(*u32(0x006a8030u) == 0x3ea3e425u);
    memset(recomp_memory(0x0087ae30u, 0x128u), 0, 0x128u);
    *u8(0x0087d570u) = 0u;
}

/* A hard hit on the wall takes the fighter through it, and the other one after them. */
static void test_through_the_wall(void)
{
    enum { THROUGH = 4u };
    CHECK(call(0x00107550u, 0x3000u, 0u) == 0u && boundary_calls == 1u && reaction == 0u); /* any other stage's bounces */
    const uint8_t id = *u8(0x0087cfa4u);
    *u8(0x0087cfa4u) = THROUGH;
    *u8(0x0087d570u) = *u8(0x00df3bf1u) = 0u;
    *u32(0x3000u) = 0xffu;
    CHECK(call(0x00107550u, 0x3000u, 0u) == 0u && boundary_calls == 2u);
    CHECK(reaction == 0x101u && reaction_side == 1u && *u32(0x3000u) == 1u);
    CHECK(*u8(0x0087ae30u + 0x94u + 0x54u) == 1u && *u8(0x00df3c61u) == 1u && *u8(0x00df3c60u) == 0u);
    /* Once, not while the flag stands. */
    reaction = 0u;
    call(0x00107550u, 0x3000u, 0u);
    CHECK(reaction == 0u);
    *u8(0x0087ae30u + 0x94u + 0x44u) = *u8(0x0087ae30u + 0x94u + 0x54u) = *u8(0x00df3bf1u) = *u8(0x00df3c61u) = 0u;
    /* The area changes as the fall begins, but only its start asks so. A decided round has no fall to give. */
    CHECK(call(0x00101d60u, THROUGH, 0u) == 0u);
    call_return = 0x0010838du;
    CHECK(call(0x00101d60u, THROUGH, 0u) == 1u && call(0x00101d60u, THROUGH, 1u) == 0u);
    call_return = 0x00123456u;
    CHECK(call(0x00101b80u, THROUGH, 0u) == 1u);
    *u8(0x00878394u) = 5u;
    CHECK(call(0x00101b80u, THROUGH, 0u) == 0u);
    *u8(0x00878394u) = 0u;

    const float at[3] = {9.0f, 0.0f, -6.5f};
    memcpy(recomp_memory(0x0087ae34u + 0x94u, sizeof at), at, sizeof at);
    CHECK(call(0x0014b010u, 0x3000u, 1u) == 0xb010u && follow_calls == 1u); /* no way leads into area 0 */
    *u8(0x0087d570u) = 1u;
    CHECK(call(0x0014b010u, 0x3000u, 1u) == 1u && follow_calls == 1u && f32(0x3000u) == 1.5f && f32(0x3008u) == -6.5f);
    *u8(0x0087d571u) = 1u; /* a round that starts there */
    CHECK(call(0x0014b010u, 0x3000u, 1u) == 0xb010u && follow_calls == 2u);
    memset(recomp_memory(0x0087ae34u + 0x94u, sizeof at), 0, sizeof at);
    *u8(0x0087d570u) = *u8(0x0087d571u) = 0u;
    *u8(0x0087cfa4u) = id;
}

/* Each area draws its own models: the other's have no entry in the table that the drawing gets. */
static void test_area_models(void)
{
    const uint8_t id = *u8(0x0087cfa4u);
    *u8(0x0087cfa4u) = 4u;
    *u32(0x00300000u) = *u32(0x00300004u) = 0x00005000u;
    for (uint8_t area = 0u; area < 2u; ++area) {
        *u8(0x0087d570u) = area;
        call(0x0025ee10u, 0x4000u, 0u);
        CHECK(*u32(0x0043e000u + 4u * area) == 0x00005000u && *u32(0x0043e000u + 4u * (area ^ 1u)) == 0u);
    }
    CHECK(*u32(0x00300000u) == 0x00005000u);
    *u8(0x0087d570u) = 0u;
    *u32(0x00300000u) = 0u;
    *u8(0x0087cfa4u) = id;
}

static void test_shadow(void)
{
    put_f32(0x003c1de0u, 255.0f);
    CHECK(call(0x0014c430u, 0u, 0u) == 0u && retail_calls[7] == 1u && *u32(0x006548f8u) == 0u); /* 1.5 clamps to 1 */
}

static void test_lighting(void)
{
    uint8_t *desc = recomp_memory(0x6000u, 0x160u);
    memset(desc, 0xcc, 0x160u);
    CHECK(call(0x00118570u, 0x6000u, 67u) == 0u && light_calls == 0u);
    CHECK(*u32(0x6000u) == 1u && *u32(0x6004u) == 0xccccccccu && *u32(0x6014u) == 0xccccccccu);
    CHECK(f32(0x6008u) == 0.25f && f32(0x600cu) == 0.5f && f32(0x6010u) == 0.75f);
    CHECK(f32(0x6018u) == 1.0f && f32(0x601cu) == 0.5f && f32(0x6020u) == 2.0f);
    CHECK(*u32(0x6024u) == 1024u && *u32(0x6028u) == 65535u);
    CHECK(f32(0x6038u) == 1.0f && f32(0x6044u) == 100.0f && f32(0x6054u) == 0.3f); /* defaults */
    CHECK(*u32(0x6058u) == 2u && f32(0x6058u + 0x30u) == 7.5f && f32(0x6058u + 0x34u) == -1.0f &&
        f32(0x6058u + 0x44u) == 50.0f);
    CHECK(*u32(0x60b0u) == 0u && *u32(0x6108u) == 0u); /* lights 2 and 3 off */
    /* A sun along +X: pitch 0, yaw -0x4000; light 0 only. */
    memset(desc, 0xcc, 0x160u);
    CHECK(call(0x00118570u, 0x6000u, 68u) == 0u && *u32(0x6000u) == 1u && *u32(0x6024u) == 0u &&
        *u32(0x6028u) == 0xc000u);
    CHECK(f32(0x6008u) == 0.5f && f32(0x6010u) == 0.25f && f32(0x6018u) == 1.0f && f32(0x601cu) == 0.75f &&
        f32(0x6020u) == 0.5f && f32(0x6044u) == 100.0f && *u32(0x6058u) == 0u);
    CHECK(call(0x00118570u, 0x6000u, 66u) == 0x8570u && call(0x00118570u, 0x6000u, 18u) == 0x8570u &&
        light_calls == 2u);
    /* Slot 0 holds the arena (67). */
    CHECK(call(0x00118c90u, 0u, 0u) == 0u && fog_calls == 0u && fog_commits == 1u);
    CHECK(*u32(0x00ea64a0u) == 3u && f32(0x00ea64a4u) == 255.0f && f32(0x00ea64a8u) == 127.5f &&
        f32(0x00ea64acu) == 63.75f && f32(0x00ea64b0u) == 255.0f && f32(0x00ea64b4u) == -20.0f &&
        f32(0x00ea64b8u) == 300.0f && f32(0x00ea64bcu) == 0.0f);
    *u8(0x00df493cu) = 1u;
    CHECK(call(0x00118c90u, 0u, 0u) == 0x8c90u && fog_calls == 1u);
    *u8(0x00df493cu) = 0u;
    *u8(0x0087ab48u) = 6u;
    *u8(0x008a56b0u) = 1u;
    CHECK(call(0x00118c90u, 0u, 0u) == 0x8c90u && fog_calls == 2u && fog_commits == 1u);
    *u8(0x0087ab48u) = 0u;
}

/* The arena, in slot 0, is a room: the game's cameras know of no walls there, and what they ask for is fitted between
   its walls and under its ceiling, drawn at 3.5. */
static void test_room_camera(void)
{
    static const uint32_t CAMERA = 0x00805f70u, WALLS = 0x00e0d65cu;
    static const float ASKED[7] = {9.0f, 6.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f}, square[8][3] = {
        {-2, 0, -2}, {2, 0, -2}, {2, 0, -2}, {2, 0, 2}, {2, 0, 2}, {-2, 0, 2}, {-2, 0, 2}, {-2, 0, -2}};
    const uint32_t kept[3] = {*u32(WALLS), *u32(WALLS + 4u), *u32(WALLS + 8u)};
    *u32(WALLS) = 4u;
    *u32(WALLS + 4u) = 0x00410000u;
    *u32(WALLS + 8u) = 0x00410100u;
    memcpy(recomp_memory(0x00410000u, sizeof square), square, sizeof square);
    for (uint32_t i = 0u; i < 4u; ++i) {
        const uint8_t wall[8] = {(uint8_t)(2u * i), 0u, (uint8_t)(2u * i + 1u), 0u, 0u, 0u, 0x13u, 0u};
        memcpy(recomp_memory(0x00410100u + 8u * i, 8u), wall, sizeof wall);
    }
    memset(recomp_memory(0x0087ae34u, 12u), 0, 12u);
    recomp_runtime.registers.edi = CAMERA;
    *u8(CAMERA + 0xa91u) = 1u;
    memcpy(recomp_memory(CAMERA + 0xa8u, sizeof ASKED), ASKED, sizeof ASKED);
    put_f32(CAMERA + 0xd8u, 0.5f);
    CHECK(call(0x00039390u, 0u, 0u) == 0u && camera_held == 0u && *u8(CAMERA + 0xa91u) == 1u);
    const float x = f32(CAMERA + 0xa8u), z = f32(CAMERA + 0xb0u);
    CHECK(fabsf(x) < 2.0f && fabsf(z) < 2.0f && hypotf(x, z) > 1.5f && f32(CAMERA + 0xacu) <= 3.5f);
    CHECK(f32(CAMERA + 0xd8u) > 0.5f);
    call(0x0003c8d0u, CAMERA, 0u);
    CHECK(camera_walls == 0u && camera_seen == CAMERA && *u32(WALLS) == 4u);
    call(0x0004b4e0u, CAMERA, 0u);
    CHECK(camera_walls == 0u && camera_seen == CAMERA && *u32(WALLS) == 4u);
    /* Any other stage keeps the game's own. */
    const uint8_t id = *u8(0x0087cfa4u);
    *u8(0x0087cfa4u) = 18u;
    put_f32(CAMERA + 0xacu, 4.0f);
    CHECK(call(0x00039390u, 0u, 0u) == 0x9390u && camera_held == 1u && f32(CAMERA + 0xacu) == 4.0f);
    CHECK(call(0x0003c8d0u, CAMERA, 0u) == 0xc8d0u && camera_walls == 4u);
    *u8(0x0087cfa4u) = id;
    for (uint32_t i = 0u; i < 3u; ++i) *u32(WALLS + 4u * i) = kept[i];
}

static void test_render(void)
{
    *u8(0x4000u + 0x84u) = 0u;
    *u32(0x00300000u) = 0u;
    *u32(0x00300004u) = 0x00005000u;
    /* The camera's matrix: moved by 10 in x. */
    static const float camera[16] = {1,0,0,0, 0,1,0,0, 0,0,1,0, 10,0,0,1};
    memcpy(recomp_memory(0x00877eb0u, sizeof camera), camera, sizeof camera);
    dispatch_count = 0u;
    CHECK(call(0x0025ee10u, 0x4000u, 0u) == 0u && retail_calls[3] == 1u);
    /* The fighters' own light table: the manifest's lights where the scenery has others. */
    CHECK(call(0x00116c30u, 0x6000u, 0u) == 0u && fighter_light_calls == 0u && f32(0x6008u) == 0.25f &&
        f32(0x6020u) == 2.0f);
    /* The scenery's light, in the space the models draw in and 1.0 up with them. */
    const RecompStageScenery *lit = &recomp_stage_scenery;
    CHECK(lit->valid && lit->fog && lit->light_count == 2u && lit->sky[1] == 0.2f && lit->ground[2] == 0.6f);
    CHECK(!lit->lights[0].point && fabsf(lit->lights[0].at[1] - 1.0f) < 1e-5f);
    CHECK(lit->lights[1].point && lit->lights[1].at[0] == 11.0f && lit->lights[1].at[1] == 3.0f &&
        lit->lights[1].attenuation[2] == 3.0f && lit->lights[1].range == 9.0f);
    CHECK(lit->fog_far[0] == 1.0f && lit->fog_far[3] == 50.0f && lit->fog_middle[1] == 1.0f &&
        lit->fog_middle[3] == 30.0f && lit->fog_near == 10.0f && lit->fog_amount == 0.5f);
    /* Model 1 draws; model 7 is past the bank's two. */
    static const uint32_t order[5] = {0x002840d0u, 0x00283ea0u, 0x00283fc0u, 0x00288aa0u, 0x00284140u};
    static const uint32_t ecx[5] = {0u, 0x00877eb0u, 0u, 0x00005000u, 1u};
    CHECK(dispatch_count == 5u);
    for (unsigned i = 0u; i < 5u && i < dispatch_count; ++i)
        CHECK(dispatched[i] == order[i] && (i == 2u || dispatched_ecx[i] == ecx[i]));
    CHECK(translated[0] == 1.0f && translated[1] == 3.0f && translated[2] == 3.0f);
    CHECK(drawn_matrix[0] == 2.0f && drawn_matrix[5] == 2.0f && drawn_matrix[10] == 2.0f &&
        drawn_matrix[1] == 0.0f && drawn_matrix[15] == 1.0f);
}

/* A load that fails leaves the unused id's retail behavior. */
static void test_failed_load(void)
{
    uint8_t *load = u8(0x008a3fecu);
    bank_ok = 0u;
    load[0] = 0u; load[2] = 67u;
    CHECK(call(0x000d42c0u, 0u, 0u) == 0u && load[0] == 0xffu && *u8(0x0087cfa4u) == 67u);
    CHECK(call(0x0025ee10u, 0x4000u, 0u) == 0xee10u && call(0x00143b10u, 0u, 0u) == 0x3b10u);
    bank_ok = 1u;
    load[0] = 0u;
    CHECK(call(0x000d42c0u, 0u, 0u) == 0u);
    dispatch_count = 0u;
    CHECK(call(0x0025ee10u, 0x4000u, 0u) == 0u && dispatch_count == 5u);
    /* A retail stage in the active slot runs the game's own code. */
    *u8(0x0087cfa4u) = 18u;
    CHECK(call(0x00143b10u, 0u, 0u) == 0x3b10u && call(0x00144660u, 0u, 0u) == 0x4660u &&
        call(0x00100e50u, 0x3000u, 0u) == 0x0e50u && call(0x0014c430u, 0u, 0u) == 0u &&
        *u32(0x006548f8u) == 0x1234u);
}

/* A throw at a rail: one made for a wall goes over it, and a danger wall's extra is not taken twice. */
static void test_rail(void)
{
    uint8_t *load = u8(0x008a3fecu);
    load[0] = 0u; load[2] = 6u;
    CHECK(call(0x000d42c0u, 0u, 0u) == 0u && load[0] == 0xffu && *u8(0x0087cfa4u) == 6u);
    put_f32(0x00df3bd8u, 1.1f);
    put_f32(0x00df3be0u, 9.0f);
    made_for_a_wall = 0xabcd01u;
    CHECK(call(0x00106050u, 1u, 0u) == 0x6050u); /* past the rail's end: the game's own answer */
    put_f32(0x00df3be0u, 3.0f);
    CHECK(call(0x00106050u, 1u, 0u) == 1u);
    made_for_a_wall = 0xabcd00u;
    CHECK(call(0x00106050u, 1u, 0u) == 0u);
    uint16_t *extra = (uint16_t *)(void *)recomp_memory(0x00df38c8u, 4u);
    extra[1] = 4u;
    *u8(0x00df3a91u) = 4u;
    CHECK(call(0x00107550u, 0u, 0u) == 0u && extra[1] == 4u); /* not on its way over */
    *u32(0x100cu) = 1u;
    call_return = 0x001079b6u;
    CHECK(call(0x00101440u, 0u, 7u) == 0x10au);
    call_return = 0x00123456u;
    CHECK(call(0x00107550u, 0u, 0u) == 0u && extra[1] == 0u);
    extra[1] = 10u;
    *u32(0x100cu) = 1u;
    call_return = 0x001079b6u;
    CHECK(call(0x00101440u, 0u, 0u) == 0x10au);
    call_return = 0x00123456u;
    *u8(0x00df3a91u) = 2u; /* a launch */
    CHECK(call(0x00107550u, 0u, 0u) == 0u && extra[1] == 10u);
    *u8(0x0087cfa4u) = 18u;
}

static void test_glow_taps(void)
{
    static const float sigmas[3] = {4.0f, 0.01f, 0.0f};
    for (unsigned s = 0u; s < 3u; ++s) {
        float w[CUSTOM_GLOW_TAPS], o[CUSTOM_GLOW_TAPS];
        custom_glow_taps(sigmas[s], w, o);
        float sum = 0.0f;
        for (int i = 0; i < CUSTOM_GLOW_TAPS; ++i) {
            CHECK(isfinite(w[i]) && w[i] >= 0.0f);
            CHECK(fabsf(w[i] - w[CUSTOM_GLOW_TAPS - 1 - i]) < 1e-6f);
            CHECK(o[i] == -o[CUSTOM_GLOW_TAPS - 1 - i]);
            sum += w[i];
        }
        CHECK(fabsf(sum - 1.0f) < 1e-5f);
        if (s == 0u) CHECK(w[5] > w[0] && w[0] > 0.0f);
        else CHECK(fabsf(w[5] - 0.5f) < 1e-5f && fabsf(w[6] - 0.5f) < 1e-5f);
    }
}

static void test_screen(const char *mods)
{
    static const uint8_t ids[CUSTOM_STAGE_MAX] = {66u, 67u, 68u, 69u, 70u, 4u, 6u, 22u};
    static CustomStage stock_mirror;
    CustomStage *parsed = calloc(CUSTOM_STAGE_MAX, sizeof *parsed);
    CHECK(parsed != NULL);
    if (parsed != NULL) {
        uint64_t parsed_digest = 0u;
        const unsigned count = custom_stage_scan_mods(mods, parsed, ids, &parsed_digest);
        CHECK(count == 8u && parsed[3].id == 69u);
        CHECK(fabsf(parsed[3].glow.threshold[0] - 0.8f) < 1e-6f &&
            fabsf(parsed[3].glow.threshold[1] - 0.6f) < 1e-6f &&
            fabsf(parsed[3].glow.threshold[2] - 0.4f) < 1e-6f &&
            parsed[3].glow.enabled && parsed[3].glow.gain[0] == 1.25f && parsed[3].glow.gain[2] == 0.5f && parsed[3].glow.radius == 3.5f);
        CHECK(parsed[3].effects.flipbook_count == 2u && parsed[3].effects.mirrors);
        CHECK(parsed[3].effects.flipbooks[0].hidden && !parsed[3].effects.flipbooks[0].unmirrored);
        CHECK(!parsed[3].effects.flipbooks[1].hidden && parsed[3].effects.flipbooks[1].unmirrored);
        CHECK(parsed[3].effects.has_mirror_y && parsed[3].effects.mirror_y == -17.5f);
        stock_mirror.effects.mirrors = parsed[3].effects.mirrors;
        for (unsigned i = 0u; i < count; ++i) free(parsed[i].collision);
        free(parsed);
    }

    *u32(0x0087d08cu) = 0x00200000u;
    *u32(0x0087d090u) = 0x00100000u;
    *u32(0x0087d094u) = 0x00400000u;
    *u32(0x0087d0bcu) = 0x00500000u;
    uint8_t *load = u8(0x008a3fecu);
    load[0] = 0u; load[2] = 69u; load[3] = 0xffu;
    dispatch_count = 0u;
    CHECK(call(0x000d42c0u, 0u, 0u) == 0u);
    CHECK(dispatch_count == 1u && dispatched[0] == 0x00273f80u && dispatched_arg0[0] == 0u);
    CHECK(*u32(0x007ae308u + 0x68u) == 2u);

    static const float identity[16] = {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    memcpy(recomp_memory(0x00e60b50u, sizeof identity), identity, sizeof identity);
    memcpy(recomp_memory(0x00e60c00u, sizeof identity), identity, sizeof identity);
    *u32(0x00e60bf0u) = 7u;
    *u32(0x00ea6834u) = 8u;
    *u8(0x008783a9u) = 0u;
    *u8(0x4000u + 0x84u) = 0u;
    *u32(0x00300000u) = 0x00005000u;
    *u32(0x00300004u) = 0x00005010u;
    dispatch_count = 0u;
    CHECK(call(0x0025ee10u, 0x4000u, 0u) == 0u);
    static const uint32_t expected_update[26] = {
        0x00279b60u, 0x002840d0u, 0x00283ea0u, 0x002895f0u, 0x0027a070u,
        0x00344360u, 0x0027a430u, 0x002895f0u, 0x00285ba0u,
        0x002840d0u, 0x00283ea0u, 0x00283fc0u, 0x00288aa0u, 0x00284140u,
        0x00285bb0u, 0x002895f0u, 0x00344e10u, 0x0027a690u, 0x00347520u,
        0x00284140u, 0x00286b40u,
        0x002840d0u, 0x00283ea0u, 0x00283fc0u, 0x00288aa0u, 0x00284140u,
    };
    CHECK(dispatch_count == 26u);
    for (unsigned i = 0u; i < 26u && i < dispatch_count; ++i) CHECK(dispatched[i] == expected_update[i]);
    CHECK(dispatched_ecx[12] == 0x00005010u && dispatched_ecx[24] == 0x00005000u);
    CHECK(dispatched_arg0[18] == 7u && dispatched_arg0[20] == 5u && dispatched_arg1[20] == 0x0025ef80u);
    CHECK(recomp_stage_scenery.mirror == 0x00e60bdcu && recomp_stage_glow.masked);
    CHECK(f32(dispatched_arg0[4] + 4u) == -16.5f && f32(dispatched_arg1[4] + 4u) == 1.0f && f32(dispatched_arg1[4]) == 0.0f);
    CHECK(*u32(0x00ea6834u) == 8u); /* the ground still takes shadows */

    /* Without mirror_y the game's own plane is used. */
    dispatch_count = 0u;
    custom_stage_screen_update(&stock_mirror, 0u, 0u, 0u);
    CHECK(dispatched[4] == 0x00279d60u && *u32(0x00ea6834u) == 8u);
    /* An area can have a mirror of its own. */
    stock_mirror.area_count = 2u;
    stock_mirror.areas[1].has_mirror_y = true;
    stock_mirror.areas[1].mirror_y = -10.5f;
    const uint8_t fight_area = *u8(0x0087d570u);
    *u8(0x0087d570u) = 1u;
    dispatch_count = 0u;
    custom_stage_screen_update(&stock_mirror, 0u, 0u, 0u);
    CHECK(dispatched[4] == 0x0027a070u && f32(dispatched_arg0[4] + 4u) == -9.5f);
    *u8(0x0087d570u) = fight_area;

    dispatch_count = 0u;
    filter_calls = 0u;
    glow_retail_calls = 0u;
    CHECK(call(0x0025ef80u, 0u, 0u) == 0u);
    static const uint32_t expected_glow[9] = {
        0x00289680u, 0x002895f0u, 0x00276180u, 0x00275270u, 0x00274540u,
        0x00274540u, 0x002761f0u, 0x00289680u, 0x002895f0u,
    };
    CHECK(dispatch_count == 9u && glow_retail_calls == 0u && filter_calls == 1u);
    for (unsigned i = 0u; i < 9u && i < dispatch_count; ++i) CHECK(dispatched[i] == expected_glow[i]);
    CHECK(filter_glow.enabled && filter_glow.masked && filter_glow.gain[0] == 1.25f && filter_glow.gain[1] == 0.0f && fabsf(filter_glow.threshold[0] - 0.8f) < 1e-6f &&
        fabsf(filter_glow.threshold[2] - 0.4f) < 1e-6f && !recomp_stage_glow.enabled && !recomp_stage_glow.masked);

    /* Hidden frames (rollback re-simulation) skip both the mirror pass and glow. */
    skip_hidden_draw = true;
    dispatch_count = 0u;
    CHECK(call(0x0025ee10u, 0x4000u, 0u) == 0u);
    CHECK(dispatch_count == 5u && dispatched[3] == 0x00288aa0u && dispatched_ecx[3] == 0x00005000u);
    CHECK(recomp_stage_scenery.mirror == 0u);
    dispatch_count = 0u;
    filter_calls = 0u;
    CHECK(call(0x0025ef80u, 0u, 0u) == 0u && dispatch_count == 0u && filter_calls == 0u);
    skip_hidden_draw = false;

    /* Unloading frees the custom stage's bloom shaders once; retail stages fall through. */
    const unsigned prev_unload = unload_calls;
    dispatch_count = 0u;
    CHECK(call(0x00149f90u, 69u, 0u) == 0u);
    CHECK(dispatch_count == 1u && dispatched[0] == 0x00273fa0u && dispatched_arg0[0] == 0u);
    CHECK(*u32(0x007ae308u + 0x68u) == 0u && unload_calls == prev_unload);
    dispatch_count = 0u;
    CHECK(call(0x00149f90u, 69u, 0u) == 0u && dispatch_count == 0u);
    CHECK(call(0x00149f90u, 18u, 0u) == 0u && unload_calls == prev_unload + 1u);

    *u8(0x0087cfa4u) = 18u;
    glow_retail_calls = 0u;
    CHECK(call(0x0025ef80u, 0u, 0u) == 0xef80u && glow_retail_calls == 1u);

    /* Scenery directional light_sway oscillates with the unsuspended update count. */
    static const float eye_id[16] = {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    memcpy(recomp_memory(0x00877eb0u, sizeof eye_id), eye_id, sizeof eye_id);
    load[0] = 0u; load[2] = 70u; load[3] = 0xffu;
    CHECK(call(0x000d42c0u, 0u, 0u) == 0u);
    *u8(0x00e0d7b8u) = 0u;
    CHECK(call(0x0025ee10u, 0x4000u, 0u) == 0u); /* frame 1: sin(pi/2) = +1 -> yaw +16384 -> +X */
    CHECK(recomp_stage_scenery.frames == 1u && fabsf(recomp_stage_scenery.lights[0].at[0] - 1.0f) < 1e-4f);
    CHECK(call(0x0025ee10u, 0x4000u, 0u) == 0u); /* frame 2: sin(pi) = 0 -> yaw 0 -> +Z */
    CHECK(recomp_stage_scenery.frames == 2u && fabsf(recomp_stage_scenery.lights[0].at[2] - 1.0f) < 1e-4f);
}

static uint32_t bits(float value)
{
    uint32_t v;
    memcpy(&v, &value, 4u);
    return v;
}

/* A street over a shore, and a street whose shore is not there. */
static void test_partners(const char *root)
{
    static const char STREET[] =
        "{\"partner\": \"%s\", \"starts\": [{}, {\"x\": 3, \"z\": -4.5, \"yaw\": 49152, \"distance\": 1.5}], \"areas\": [{\"grid_w\": 2, \"grid_h\": 2, \"cell_size\": 1, \"height_scale\": 1,"
        " \"min_x\": 0, \"min_z\": 0, \"max_x\": 1, \"max_z\": 1, \"subarea_index\": 1, \"wall_count\": 1,"
        " \"next\": [{\"to\": 3, \"min_x\": 4}, {\"to\": 2, \"max_z\": -13}, {\"to\": 1}]},"
        " {\"grid_w\": 2, \"grid_h\": 2, \"cell_size\": 1, \"height_scale\": 1,"
        " \"min_x\": 0, \"min_z\": 0, \"max_x\": 1, \"max_z\": 1, \"subarea_index\": 1, \"wall_count\": 1,"
        " \"allow_fall\": true}]}";
    static const char SHORE[] =
        "{\"lower\": true, \"areas\": [{\"grid_w\": 2, \"grid_h\": 2, \"cell_size\": 1, \"height_scale\": 1,"
        " \"min_x\": 0, \"min_z\": 0, \"max_x\": 1, \"max_z\": 1, \"subarea_index\": 1, \"wall_count\": 1}]}";
    char mods[512], folder[512], stages[512], street[sizeof STREET + 8u];
    path_join(mods, root, "partners");
    dir_at(mods);
    path_join(folder, mods, "tiers");
    dir_at(folder);
    path_join(stages, folder, "stages");
    dir_at(stages);
    collision[8u + SUBAREA_SIZE + 50u] = 0x16u; /* the wall is a drop edge */
    snprintf(street, sizeof street, STREET, "shore");
    bundle(stages, "a-street", street, true);
    snprintf(street, sizeof street, STREET, "gone");
    bundle(stages, "b-street", street, true);
    bundle(stages, "shore", SHORE, true);
    memset(recomp_memory(0x00695978u, 0x47u), 0xff, 0x47u);
    CHECK(recomp_custom_stages_install(mods) == 3u);
    recomp_custom_stages_write_partners();
    CHECK(*u8(0x00695978u + 66u) == 68u && *u8(0x00695978u + 67u) == 0xffu && *u8(0x00695978u + 68u) == 0xfeu &&
        *u8(0x00695978u) == 0xffu);
    CHECK(recomp_custom_stage_id(0u) == 66u && recomp_custom_stage_id(1u) == 67u && recomp_custom_stage_id(2u) == 0xffu &&
        recomp_custom_stage_is_custom(68u));

    *u8(0x008783a9u) = 0u;
    *u8(0x0087d570u) = 0u;
    uint8_t *load = u8(0x008a3fecu);
    for (uint8_t id = 66u; id <= 68u; ++id) {
        load[0] = 0u; load[2] = id; load[3] = 0xffu;
        CHECK(call(0x000d42c0u, 0u, 0u) == 0u);
        CHECK(*u8(0x00200000u + 8u + SUBAREA_SIZE + 50u) == (id == 67u ? 0x12u : 0x16u));
        CHECK(call(0x001441b0u, bits(16.0f), bits(-20.0f)) == (id == 68u ? 0u : 3u)); /* no fall leaves the shore */
        CHECK(call(0x001441b0u, bits(1.0f), bits(-20.0f)) == (id == 68u ? 0u : 2u));
        CHECK(call(0x001441b0u, bits(1.0f), bits(-9.0f)) == (id == 68u ? 0u : 1u));
    }
    *u8(0x0087cfa4u) = 1u;
    CHECK(call(0x001441b0u, 0u, 0u) == 0x41b0u);

    /* Paired pass-through areas clear DL for ledge_fall_follow_check (0x102816) so the follower waits for the
       lower stage/area instead of jumping early toward the pass-through floor. */
    recomp_runtime.registers.edx = 0x12340042u;
    call_return = 0x00102816u;
    CHECK(call(0x00101d60u, 66u, 1u) == 1u && recomp_runtime.registers.edx == 0x12340000u);
    recomp_runtime.registers.edx = 0x12340042u;
    CHECK(call(0x00101d60u, 66u, 0u) == 0u && recomp_runtime.registers.edx == 0x12340042u); /* non-pass-through */
    CHECK(call(0x00101d60u, 67u, 1u) == 1u && recomp_runtime.registers.edx == 0x12340042u); /* unpaired */
    call_return = 0x00123456u;
    CHECK(call(0x00101d60u, 66u, 1u) == 1u && recomp_runtime.registers.edx == 0x12340042u); /* other caller */

    /* Fights start where the stage says. */
    CHECK(call(0x000c3db0u, 68u, 0u) == 0x3db0u && call(0x000c3db0u, 1u, 0u) == 0x3db0u);
    load[0] = 0u; load[2] = 66u;
    CHECK(call(0x000d42c0u, 0u, 0u) == 0u);
    const uint32_t set = call(0x000c3db0u, 66u, 0u);
    CHECK(set == ((0x00200000u + COLLISION_SIZE + 15u) & ~15u) && *u8(set) == 66u && *u8(set + 1u) == 0xffu && *u8(set + 2u) == 2u);
    const uint32_t start = *u32(set + 4u);
    CHECK(f32(start) == 0.0f && f32(start + 12u) == 2.0f && f32(start + 16u) == 3.0f && f32(start + 20u) == -4.5f &&
        *u32(start + 24u) == 0xc000u && f32(start + 28u) == 1.5f);
}

int main(void)
{
    for (unsigned i = 0u; i < REGION_COUNT; ++i) regions[i].data = calloc(regions[i].size, 1u);
    build_collision();
    char root[512], mods[512];
#ifdef _WIN32
    snprintf(root, sizeof root, "%s\\custom_stages_test_%d", getenv("TEMP") ? getenv("TEMP") : ".", _getpid());
#else
    snprintf(root, sizeof root, "/tmp/custom_stages_test_%ld", (long)getpid());
#endif
    build_mods(root, mods);
    *u32(0x0087d094u) = 0x00400000u;
    test_nothing_installed();
    test_discovery(mods);
    test_digest(mods);
    test_slot_load();
    test_sfx();
    test_collision();
    test_transitions();
    test_danger_floor();
    test_through_the_wall();
    test_shadow();
    test_lighting();
    test_room_camera();
    test_area_models();
    test_render();
    test_failed_load();
    test_rail();
    test_glow_taps();
    test_screen(mods);
    test_partners(root);
    recomp_custom_stages_shutdown();
    CHECK(recomp_custom_stages_count() == 0u && recomp_custom_stages_digest() == 0u);
    CHECK(call(0x00101d60u, 67u, 1u) == 0x1d60u);
    CHECK(call(0x00101b80u, 67u, 0u) == 0x1b80u);
    remove_created();
    for (unsigned i = 0u; i < REGION_COUNT; ++i) free(regions[i].data);
    if (failures != 0) fprintf(stderr, "%d custom stage check(s) failed\n", failures);
    return failures != 0;
}
