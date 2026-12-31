/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "custom_stage_effects.h"
#include "kernel_abi.h"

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
#define process_id() _getpid()
#else
#include <unistd.h>
#define make_dir(p) mkdir(p, 0777)
#define remove_dir(p) rmdir(p)
#define process_id() getpid()
#endif

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)
#define NEAR(a, b) (fabsf((float)(a) - (float)(b)) < 1e-4f)

void custom_stage_sounds_play_named(const char *name, const float pos[3]) { (void)name; (void)pos; }
static char carried[512]; /* the sounds of vehicles, one letter after "car_" each; a loop's once more each update */
static bool has_sounds;
bool custom_stage_sounds_carry(const char *name, unsigned carrier, const float pos[3], bool loop)
{
    (void)carrier; (void)pos;
    if (!loop && strlen(carried) + 1u < sizeof carried) strncat(carried, name + 4, 1u);
    return has_sounds;
}

RecompRuntime recomp_runtime;
uint8_t *recomp_fast_ram;
static bool skip_hidden_draw;
bool recomp_live_skip_hidden_draw(void) { return skip_hidden_draw; }

/* The guest RAM the effects touch. */
typedef struct Region { uint32_t base, size; uint8_t *data; } Region;
static Region regions[] = {
    {0x00000f00u, 0x200u, NULL},  /* stack */
    {0x00400000u, 0x1000u, NULL}, /* slot 0 work buffer */
    {0x0087d08cu, 40u, NULL},     /* slot buffers */
    {0x00e0d7b8u, 1u, NULL},      /* stage suspended */
    {0x0087ad6cu, 4u, NULL},      /* eye x */
    {0x0087ae20u, 4u, NULL},      /* eye y */
    {0x008783e8u, 4u, NULL},      /* eye z */
    {0x0087d214u, 4u, NULL},      /* target x */
    {0x00877c24u, 4u, NULL},      /* target y */
    {0x00877ef4u, 4u, NULL},      /* target z */
    {0x00879c00u, 4u, NULL},      /* near plane */
    {0x0087d228u, 4u, NULL},      /* half cos x */
    {0x0087d248u, 2u, NULL},      /* stances */
    {0x008793f0u, 0x400u, NULL},  /* the fighters' 32 world bone positions */
    {0x00df44a0u, 0x160u, NULL},  /* stage light descriptors */
    {0x00ea6080u, 0x40u, NULL},   /* current matrix */
    {0x00300000u, 0x100u, NULL},  /* model pointers */
    {0x00500000u, 0x400u, NULL},  /* a cloth's models, their buffers and vertices */
    {0x0087ae30u, 0x128u, NULL},  /* the fighters' state */
    {0x008a9740u, 0x1c0u, NULL},  /* the fighters' flight and landing targets */
    {0x008a61ccu, 40u, NULL},     /* the damage dealt */
    {0x00df3a90u, 2u, NULL},      /* hit kinds */
    {0x00df3de0u, 2u, NULL},      /* and their damage */
    {0x00875c10u, 1u, NULL},      /* spectator view mode */
    {0x00878394u, 1u, NULL},      /* battle phase */
    {0x008a3968u, 4u, NULL},      /* battle state */
    {0x0087ab48u, 1u, NULL},      /* game mode state current */
    {0x0087cfa0u, 1u, NULL},      /* battle game mode */
    {0x00877cb4u, 1u, NULL},      /* KO kind */
    {0x0087ae07u, 1u, NULL},      /* KO cause */
    {0x008a5768u, 4u, NULL},      /* the fight's random state */
    {0x0087d570u, 2u, NULL},      /* area and previous area */
    {0x0087d225u, 1u, NULL},      /* fall state */
    {0x00df3bc4u, 1u, NULL},      /* and whose */
    {0x006473dcu, 8u, NULL},      /* fall camera default script end */
    {0x00e0d690u, 0x28u, NULL},   /* g_stage_ground */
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

static void put_f32(uint32_t address, float value) { memcpy(recomp_memory(address, 4u), &value, 4u); }

/* Every guest call: its address, ECX, EDX and first stack argument. */
typedef struct Call { uint32_t address, ecx, edx, arg; } Call;
static Call calls[256];
static unsigned call_count;
static bool rebind_ground_enabled;
static float rebind_ground_base_y;
void recomp_dispatch_indirect_site(uint32_t guest_address, uint32_t saved_esp, const char *member, int line)
{
    (void)saved_esp;
    (void)member;
    (void)line;
    if (call_count < 256u) {
        Call *c = &calls[call_count++];
        c->address = guest_address;
        c->ecx = recomp_runtime.registers.ecx;
        c->edx = recomp_runtime.registers.edx;
        c->arg = *recomp_memory_u32(recomp_runtime.registers.esp + 4u);
    }
    if (guest_address == 0x0010ce00u || guest_address == 0x0010cce0u) { /* the move and its class: a reaction, or a jump */
        const uint32_t move = *recomp_memory_u32(recomp_runtime.registers.esp + 4u);
        const uint32_t state = 0x0087ae30u + 0x94u * *recomp_memory_u32(recomp_runtime.registers.esp + 8u);
        memcpy(recomp_memory(state + 0x32u, 2u), &move, 2u);
        *recomp_memory(state + 0x37u, 1u) = guest_address == 0x0010ce00u ? 9u : 1u;
    }
    if (guest_address == 0x00144f70u && rebind_ground_enabled) put_f32(0x00e0d690u + 8u, rebind_ground_base_y);
    if (guest_address == 0x002836c0u) recomp_runtime.registers.eax = 0xffff4000u;
}

static unsigned count_calls(uint32_t address)
{
    unsigned n = 0u;
    for (unsigned i = 0u; i < call_count; ++i) n += calls[i].address == address;
    return n;
}

static const Call *last_call(uint32_t address)
{
    for (unsigned i = call_count; i-- > 0u;)
        if (calls[i].address == address) return &calls[i];
    return NULL;
}

/* ---- A bundle on disk ---------------------------------------------------------------- */

static char root[256], mod_dir[300], stages_dir[320], stage_dir[360];

static void path_join(char *out, size_t size, const char *a, const char *b)
{
#ifdef _WIN32
    snprintf(out, size, "%s\\%s", a, b);
#else
    snprintf(out, size, "%s/%s", a, b);
#endif
}

static void write_file(const char *name, const void *data, size_t size)
{
    char path[512];
    path_join(path, sizeof path, stage_dir, name);
    FILE *file = fopen(path, "wb");
    CHECK(file != NULL);
    if (file == NULL) return;
    fwrite(data, 1u, size, file);
    fclose(file);
}

static void remove_file(const char *name)
{
    char path[512];
    path_join(path, sizeof path, stage_dir, name);
    remove(path);
}

static void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4u); }

/* One area: a 2x2 heightmap, two wall vertices and one wall. */
static void write_bundle(const char *effects)
{
    uint8_t bin[60] = {0};
    put32(bin, 4u);
    put32(bin + 4, 16u);
    put32(bin + 8, 24u);
    put32(bin + 12, 48u);
    put32(bin + 16, 56u);
    bin[52] = 0u;
    bin[54] = 1u;
    bin[58] = 0x20u;
    write_file("collision.bin", bin, sizeof bin);
    uint8_t xpr[32] = "XPR0"; /* one vertex buffer */
    put32(xpr + 4, sizeof xpr);
    put32(xpr + 8, 28u);
    put32(xpr + 12, 1u);
    put32(xpr + 24, 0xffffffffu);
    write_file("stage.xpr", xpr, sizeof xpr);
    char json[8192];
    snprintf(json, sizeof json,
        "{\"name\": \"fx\", \"lighting\": {\"ambient\": [0.2, 0.2, 0.2], \"lights\": [{\"type\": \"directional\"},"
        " {\"type\": \"point\", \"diffuse\": [0.6, 0.5, 0.4]}]},"
        " \"models\": [{\"model_index\": 1}],"
        " \"areas\": [{\"grid_w\": 2, \"grid_h\": 2, \"cell_size\": 1, \"height_scale\": 1, \"min_x\": 0, \"min_z\": 0,"
        " \"max_x\": 1, \"max_z\": 1, \"subarea_index\": 0, \"wall_count\": 1}],"
        " \"effects\": %s}",
        effects);
    write_file("stage.json", json, strlen(json));
}

static const char EFFECTS[] =
    "{\"fade\": {\"reach\": 7.5, \"rate\": 0.1, \"cut\": 0.8, \"near\": 0.1, \"pieces\": ["
    "  {\"model_index\": 1, \"min_alpha\": 0.5, \"sphere\": [0, 1, 5, 3],"
    "   \"vertices\": [[-2, -1, 5], [2, -1, 5], [2, 3, 5], [-2, 3, 5]], \"triangles\": [[0, 1, 2], [0, 2, 3]]}]},"
    " \"flipbooks\": [{\"frames\": [10, 11, 12], \"period\": 6, \"rot\": [60, 225, 0], \"rot_order\": \"xzy\","
    "  \"wobble\": [10, 15, 25], \"wobble_period\": [75, 90, 100],"
    "  \"instances\": [{\"pos\": [1, 2, 3], \"rot\": [0, 0, 0], \"scale\": [0.5, 1, 0.5], \"phase\": 2, \"fade_model\": 1}]}],"
    " \"light_pool\": [{\"type\": \"point\", \"diffuse\": [0.4, 0.3, 0.2], \"position\": [20, 7.7, -31.8]},"
    "  {\"type\": \"directional\", \"ambient\": [0.025, 0.025, 0.025], \"diffuse\": [0.05, 0.05, 0.05]}],"
    " \"light_rigs\": [{\"models\": [1], \"lights\": [1, 0, -1, 1], \"flash_lights\": [1, 0, -1, 1]}],"
    " \"storm\": {\"delay\": 2, \"cooldown\": 0, \"chance\": 1, \"duration\": 90, \"flash_frames\": 50,"
    "  \"flash_fade\": 15, \"flash_height\": 40, \"strikes\": [[6.3, 5.07, -6.27]], \"flash_light\": 0, \"dim_light\": 1},"
    " \"wind\": \"000000000100000000000000000000000000000000000000c3f5f83c000000000000000000000000000000000000000000000000\"}";

static unsigned load(CustomStage stages[CUSTOM_STAGE_MAX])
{
    static const uint8_t ids[CUSTOM_STAGE_MAX] = {66u, 67u, 68u, 69u, 70u, 4u, 6u, 22u};
    uint64_t digest = 0u;
    return custom_stage_scan_mods(root, stages, ids, &digest);
}

static void test_parse(CustomStage *stages)
{
    write_bundle("{\"flipbooks\": [{\"frames\": [1], \"period\": 2, \"spin\": [0, 1.5, 0],"
        " \"instances\": [{\"pos\": [1, 0, 2], \"rot\": [0, 90, 0]}]}]}");
    CHECK(load(stages) == 1u);
    CHECK(NEAR(stages[0].effects.flipbooks[0].spin[1], 1.5f) && stages[0].effects.flipbooks[0].blend_into == -1);
    CHECK(NEAR(stages[0].effects.flipbooks[0].instances[0].rot[1], 90.0f));
    write_bundle("{\"flipbooks\": [{\"frames\": [1, 2], \"blend_into\": 3, \"clear\": 3.5}]}");
    CHECK(load(stages) == 1u && stages[0].effects.flipbooks[0].blend_into == 3);
    CHECK(NEAR(stages[0].effects.flipbooks[0].clear, 3.5f));

    write_bundle(EFFECTS);
    CHECK(load(stages) == 1u);
    const CustomEffects *e = &stages[0].effects;
    CHECK(e->fade_count == 1u && e->fades[0].model_index == 1u && NEAR(e->fades[0].min_alpha, 0.5f));
    CHECK(e->fades[0].vertex_count == 4u && e->fades[0].triangle_count == 2u);
    CHECK(e->flipbook_count == 1u && e->flipbooks[0].frame_count == 3u && e->flipbooks[0].period == 6u);
    CHECK(strcmp(e->flipbooks[0].rot_order, "xzy") == 0);
    CHECK(e->flipbooks[0].instances[0].fade == 0 && e->flipbooks[0].instances[0].phase == 2u);
    CHECK(NEAR(e->flipbooks[0].spin[1], 0.0f) && NEAR(e->flipbooks[0].instances[0].rot[1], 0.0f));
    CHECK(e->light_pool_count == 2u && e->rig_count == 1u && e->rigs[0].has_flash);
    CHECK(e->rigs[0].lights[0] == 1 && e->rigs[0].lights[2] == -1);
    float ambient;
    memcpy(&ambient, &e->light_pool[1][1], 4u);
    CHECK(NEAR(ambient, 0.025f));
    CHECK(e->storm.enabled && e->storm.strike_count == 1u && e->storm.flash_peak == 60u);
    CHECK(e->has_wind && e->wind[4] == 1u && e->wind[24] == 0xc3u);

    /* Refusals: a fade model no piece holds, a rig past the pool, bad wind. */
    write_bundle("{\"flipbooks\": [{\"frames\": [1], \"period\": 2, \"instances\": [{\"fade_model\": 9}]}]}");
    CHECK(load(stages) == 0u);
    write_bundle("{\"light_rigs\": [{\"models\": [1], \"lights\": [0, -1, -1, -1]}]}");
    CHECK(load(stages) == 0u);
    write_bundle("{\"wind\": \"00\"}");
    CHECK(load(stages) == 0u);
    write_bundle("{\"fade\": {\"pieces\": [{\"model_index\": 1, \"vertices\": [[0, 0, 0]], \"triangles\": [[0, 1, 2]]}]}}");
    CHECK(load(stages) == 0u);
    /* Arcs and particles parse cleanly from stage.json. */
    write_bundle(
        "{\"arcs\": {\"orb_model\": 8, \"thin_models\": [9, 10, 11, 12], \"thick_models\": [13, 14, 15, 16],"
        "  \"sphere_scale\": 2, \"ambient_lifetime\": 30, \"bolt_top_y\": 56,"
        "  \"gaps\": [{\"pins\": [[0,2.6,0],[0,2.3,0],[0,2.0,0],[2,2.6,0],[2,2.3,0],[2,2.0,0]], \"fade_models\": [1]}],"
        "  \"pylons\": [{\"pos\": [6.3, 5.07, -6.27], \"gap_index\": 0}]},"
        " \"electrocution\": {\"arcs\": 8, \"life\": 30, \"glow_scale\": 2.5, \"bones\": [0, 5, 11]},"
        " \"wall_burst\": {\"flash_model\": 7, \"arc_models\": [8, 9], \"shard_models\": [10, 11, 12], \"shards\": 96},"
        " \"particles\": {\"frame_models\": [94,95,96,97,98,99,100,101,102,103,104,105,106,107,108,109],"
        "  \"cloud_model\": 110, \"speck_models\": [111, 112], \"scale_factor\": 0.8,"
        "  \"presets\": [{\"times\": [3, 5, 60], \"velocities\": [[0.01,0.02,0.03],[0.04,0.05,0.06],[0.07,0.08,0.09]],"
        "   \"scales\": [[0.3,0.2],[0.5,0.4],[0.7,0.6],[0.9,0.8],[1.1,1.0]], \"alpha\": 0.5, \"alpha_mul\": 0.98,"
        "   \"t_grow\": 8, \"t_fade\": 85, \"life\": 90}],"
        "  \"ambient\": {\"t_min\": [1,5,35], \"t_max\": [2,6,50], \"v_min\": [[0.08,0.001,0.01],[0.1,0.001,0.01],[0.08,0.001,0.03]],"
        "   \"v_max\": [[0.1,0.002,0.02],[0.11,0.002,0.05],[0.09,0.002,0.04]], \"s_min\": [[0.1,0.1],[1,0.4],[2,0.5],[3,2],[5,2.7]],"
        "   \"s_max\": [[0.2,0.2],[2,0.5],[3,0.9],[5,2.5],[8,3.7]], \"alpha\": [0.045, 0.1], \"alpha_mul\": [1.005, 1.015],"
        "   \"t_grow\": [1, 3], \"t_fade\": [120, 125], \"life\": [140, 145], \"spawn_radius\": 15, \"spawn_rate\": 25,"
        "   \"spawn_offset\": [-3.5, 0.1, -1.5]}, \"shore\": [[-9, -20, -30], [9, -21, -31]]}}");
    CHECK(load(stages) == 1u && stages[0].effects.particles.shore_count == 2u && stages[0].effects.particles.shore[1][2] == -31.0f);
    CHECK(stages[0].effects.arcs.enabled && stages[0].effects.arcs.orb_model == 8 &&
        stages[0].effects.arcs.gap_count == 1u && stages[0].effects.arcs.pylon_count == 1u &&
        stages[0].effects.arcs.gaps[0].fade_model_count == 1u && stages[0].effects.arcs.gaps[0].fade_models[0] == 1u);
    const CustomElectrocution *shock = &stages[0].effects.electrocution;
    CHECK(shock->enabled && shock->arcs == 8u && shock->life == 30 && NEAR(shock->glow_scale, 2.5f) &&
        shock->segments == 6u && NEAR(shock->width, 0.275f) && shock->bone_count == 3u && shock->bones[2] == 11u);
    const CustomWallBurst *burst = &stages[0].effects.wall_burst;
    CHECK(burst->enabled && burst->flash_model == 7u && burst->arc_count == 2u && burst->arc_models[1] == 9u &&
        burst->shard_model_count == 3u && burst->shard_models[2] == 12u && burst->shards == 96u);
    CHECK(stages[0].effects.particles.enabled && stages[0].effects.particles.cloud_model == 110 &&
        stages[0].effects.particles.presets[0].enabled && stages[0].effects.particles.presets[0].life == 90 &&
        stages[0].effects.particles.ambient.enabled && stages[0].effects.particles.ambient.spawn_rate == 25);

    write_bundle("{\"particles\": {\"shore\": [[9, -20, -30], [-9, -21, -31]]}}"); /* not in the order of x */
    CHECK(load(stages) == 0u);

    /* Electrocution draws toward the arcs' gaps, so it needs them. */
    write_bundle("{\"electrocution\": {}}");
    CHECK(load(stages) == 0u);

    /* Props and per-instance flipbook rot parse cleanly; missing fade_model is refused. */
    write_bundle(
        "{\"fade\": {\"pieces\": [{\"model_index\": 1, \"sphere\": [0,0,0,1], \"vertices\": [[0,0,0],[1,0,0],[0,1,0]], \"triangles\": [[0,1,2]]}]},"
        " \"flipbooks\": [{\"frames\": [10], \"period\": 1, \"rot\": [0, 10, 0], \"instances\": [{\"rot\": [0, 35, 0]}]}],"
        " \"props\": [{\"kind\": \"swing\", \"axis\": \"x\", \"models\": [2, 3], \"pos\": [1, 2, 3], \"rot\": [0, 70, 0],"
        "  \"trigger_pos\": [1, 0, 3], \"trigger_radius\": 1.8, \"ambient_amp\": 1.5, \"ambient_period\": 240,"
        "  \"impulse\": 6, \"stiffness\": 0.03, \"damping\": 0.985, \"max_angle\": 30, \"fade_model\": 1},"
        "  {\"kind\": \"break\", \"models\": [4], \"pos\": [3, 0, 2], \"fall_angle\": 88, \"fall_accel\": 0.8, \"fall_slide\": [0, 0, 0.5],"
        "   \"walls\": [12, 4, 16], \"trigger_half\": 0.75, \"fall_drop\": 0.1}]}");
    CHECK(load(stages) == 1u);
    CHECK(stages[0].effects.props.count == 2u && stages[0].effects.props.items[0].fade == 0 &&
        stages[0].effects.props.items[0].model_count == 2u && stages[0].effects.props.items[1].kind == CUSTOM_PROP_BREAK);
    float basis[9];
    custom_effects_flipbook_basis(&stages[0].effects.flipbooks[0], &stages[0].effects.flipbooks[0].instances[0], 0u, basis);
    CHECK(NEAR(basis[0], cosf(45.0f * 3.14159265358979f / 180.0f)));
    write_bundle("{\"props\": [{\"kind\": \"swing\", \"models\": [2], \"fade_model\": 99}]}");
    CHECK(load(stages) == 0u);
    /* A shatter prop needs walls to be hit, and its shards are rows of 18 numbers. */
    write_bundle("{\"props\": [{\"kind\": \"break\", \"models\": [1]},"
        " {\"kind\": \"shatter\", \"models\": [2, 3], \"broken_models\": [4], \"walls\": [5, 2, 18, 40], \"trigger_radius\": 0.9,"
        "  \"wall_stays\": true, \"shard_life\": 150, \"land_sound\": \"bottle\","
        "  \"shards\": \"BgAABAAIAAwAAAAAAAD/fwAAAAAAAAAAAAAAAAAAyAAAAAAA"
        "BwAAEAAUABgAAAAAAAD/fwAAzQwAAAAAAAAAAAAAyAADAAEA\"}]}");
    CHECK(load(stages) == 1u);
    const CustomProps *props = &stages[0].effects.props;
    CHECK(props->items[1].kind == CUSTOM_PROP_SHATTER && props->items[1].wall_total == 40u && props->items[1].wall_stays &&
        props->items[1].broken_count == 1u && props->items[1].shard_count == 2u && props->items[1].shard_life == 150u);
    CHECK(props->shard_count == 2u && props->shards[1].model == 7u && props->shards[1].pos[2] == 6.0f &&
        NEAR(props->shards[1].launch[1], 0.05f) && props->shards[1].stays && props->shards[1].breaks && props->shards[1].parent == 1u);
    CHECK(strcmp(props->items[1].land_sound, "bottle") == 0);
    write_bundle("{\"props\": [{\"kind\": \"shatter\", \"models\": [2]}]}");
    CHECK(load(stages) == 0u);
    write_bundle("{\"props\": [{\"kind\": \"shatter\", \"models\": [2], \"walls\": [5, 2, 18], \"trigger_radius\": 1, \"shards\": \"AAAA\"}]}");
    CHECK(load(stages) == 0u);
    /* Clips must fit the skeletons that play them, and the keys that they have. */
    write_bundle("{\"props\": [{\"kind\": \"swing\", \"models\": [2]}], \"actors\": {"
        "\"rigs\": [{\"models\": [3], \"parents\": [-1], \"binds\": [[0, 1, 0]]}],"
        "\"clips\": [{\"frames\": 2, \"step\": 4, \"bones\": 1, \"keys\": \"AAAAIAAAAAAAAAAA/38AAAAgAAAAAAAAAAD/fw==\"}],"
        "\"reactions\": [[0, 50]], \"vendors\": [{\"rig\": 0, \"prop\": 0, \"pos\": [1, 2, 3], \"idle\": [0, 9], \"still\": [0, 9]}],"
        "\"flocks\": [{\"count\": 50, \"center\": [1, 2]}]}, \"loose\": {\"coconut_model\": 5, \"palm_walls_of\": 9,"
        "\"balloons\": [{\"walls\": [1, 2, 3], \"fall_areas\": [2, 5], \"items\": [[4, 1, 2, 3, 0.5]]}],"
        "\"palms\": [{\"foot\": [1, 2, 3], \"top\": [1, 9, 3], \"walls\": [4, 4]}]}}");
    CHECK(load(stages) == 1u);
    CHECK(stages[0].effects.actors.key_values == 14u && stages[0].effects.actors.keys[1] == 8192 &&
        stages[0].effects.actors.keys[13] == 32767 && stages[0].effects.actors.flocks[0].count == 50u);
    CHECK(stages[0].effects.loose.groups[0].fall_areas == 0x24u && stages[0].effects.loose.balloons[0].length == 0.5f &&
        stages[0].effects.loose.trees[0].top[1] == 9.0f && stages[0].effects.loose.trees[0].wall_first == 4u);
#define ACTORS_WITH(more) "{\"actors\": {\"rigs\": [{\"models\": [3], \"parents\": [-1], \"binds\": [[0, 1, 0]]}]," \
        "\"clips\": [{\"frames\": 2, \"step\": 4, \"bones\": 1, \"keys\": \"AAAAIAAAAAAAAAAA/38AAAAgAAAAAAAAAAD/fw==\"}]," more "}}"
    write_bundle(ACTORS_WITH("\"crowds\": [{\"rig\": 0, \"clips\": [0, 0], \"clear\": 3.5, \"orbit\": [2, 180], \"spin\": -0.5,"
        "\"members\": [[1, 2, 3, 90, 7, -1]]}], \"hoppers\": [{\"rig\": 0, \"clip\": 0, \"perches\": [{\"pos\": [1, 2, 3], \"yaw\": 5,"
        "\"time\": 100, \"steps\": [[80, 89, 0, 21, 8, 1, 2, 3, 4, 1]]}, {\"pos\": [4, 5, 6]}]}]"));
    CHECK(load(stages) == 1u);
    const CustomCrowd *crowd = &stages[0].effects.actors.crowds[0];
    CHECK(crowd->clip_count == 2u && crowd->clear == 3.5f && crowd->orbit[1] == 180.0f && crowd->spin == -0.5f &&
        crowd->members[0].yaw == 90.0f && crowd->members[0].phase == 7u && crowd->members[0].fade == -1);
    const CustomHopper *hopper = &stages[0].effects.actors.hoppers[0];
    const CustomHopStep *step = &hopper->perches[0].steps[0];
    CHECK(hopper->perches[1].pos[2] == 6.0f && hopper->perches[0].time == 100u && step->to == 89u && step->clip == 0 &&
        step->start == 21u && step->blend == 8u && step->move[2] == 3.0f && step->turn == 4.0f && step->own);
    write_bundle(ACTORS_WITH("\"crowds\": [{\"clips\": [1], \"members\": []}]")); /* no such clip */
    CHECK(load(stages) == 0u);
    write_bundle(ACTORS_WITH("\"crowds\": [{\"clips\": [0], \"members\": [[1, 2, 3, 90, 7, 9]]}]")); /* not a fade piece */
    CHECK(load(stages) == 0u);
    write_bundle(ACTORS_WITH("\"hoppers\": [{\"clip\": 0, \"perches\": [{}]}]"));
    CHECK(load(stages) == 0u);
    write_bundle("{\"actors\": {\"vendors\": [{\"rig\": 0}]}}");
    CHECK(load(stages) == 0u);
    write_bundle("{\"flipbooks\": [{\"frames\": [1], \"period\": 2, \"spin\": [0, 1.5, 0],"
        " \"instances\": [{\"pos\": [1, 0, 2], \"rot\": [0, 90, 0]}]}]}");
    CHECK(load(stages) == 1u);
    CHECK(NEAR(stages[0].effects.flipbooks[0].spin[1], 1.5f));
    CHECK(NEAR(stages[0].effects.flipbooks[0].instances[0].rot[1], 90.0f));

    write_bundle(EFFECTS);
    CHECK(load(stages) == 1u);
}

static void test_geometry(const CustomEffects *e)
{
    const float a[3] = {-1, 0, 0}, b[3] = {1, 0, 0}, c[3] = {0, 2, 0};
    const float p[3] = {0, 0.5f, -1}, q[3] = {0, 0.5f, 1}, beside[3] = {3, 0.5f, 1}, short_q[3] = {0, 0.5f, -0.5f};
    CHECK(custom_effects_segment_hits_triangle(p, q, a, b, c));
    CHECK(custom_effects_segment_hits_triangle(q, p, a, c, b)); /* either winding, either way */
    CHECK(!custom_effects_segment_hits_triangle(p, beside, a, b, c));
    CHECK(!custom_effects_segment_hits_triangle(p, short_q, a, b, c));
    CHECK(NEAR(custom_effects_point_triangle_distance(p, a, b, c), 1.0f));
    const float corner[3] = {-2, -1, 0};
    CHECK(NEAR(custom_effects_point_triangle_distance(corner, a, b, c), sqrtf(2.0f)));

    /* The test piece is a wall at z = 5 from x -2..2, y 0..4 once lifted. */
    const float eye[3] = {0, 2, 10};
    const float behind[1][3] = {{0, 1, 0}}, aside[1][3] = {{8, 1, 0}}, in_front[1][3] = {{0, 1, 8}};
    CHECK(custom_effects_piece_hides(e, &e->fades[0], eye, behind, 1u, 0.1f));
    CHECK(!custom_effects_piece_hides(e, &e->fades[0], eye, aside, 1u, 0.1f));
    CHECK(!custom_effects_piece_hides(e, &e->fades[0], eye, in_front, 1u, 0.1f));
    const float touching[3] = {0, 2, 5.05f};
    CHECK(custom_effects_piece_hides(e, &e->fades[0], touching, in_front, 1u, 0.1f));
}

static void test_flipbook(const CustomEffects *e)
{
    const CustomFlipbook *f = &e->flipbooks[0];
    const CustomFlipbookInstance *in = &f->instances[0];
    /* (phase + frames) % period * frame count / period, as DOA3's banners. */
    CHECK(custom_effects_flipbook_frame(f, in, 0u) == 11u);
    CHECK(custom_effects_flipbook_frame(f, in, 2u) == 12u);
    CHECK(custom_effects_flipbook_frame(f, in, 4u) == 10u);

    /* The order: scale, then Rx, Rz, Ry, at the wobbled angles. */
    float basis[9];
    const uint32_t frames = 7u;
    custom_effects_flipbook_basis(f, in, frames, basis);
    const float pi = 3.14159265358979f, step = (float)(in->phase + frames);
    const float x = (60.0f + 10.0f * sinf(2.0f * pi * step / 75.0f)) * pi / 180.0f;
    const float y = (225.0f + 15.0f * sinf(2.0f * pi * step / 90.0f)) * pi / 180.0f;
    const float z = (25.0f * sinf(2.0f * pi * step / 100.0f)) * pi / 180.0f;
    const float rx[9] = {1, 0, 0, 0, cosf(x), sinf(x), 0, -sinf(x), cosf(x)};
    const float rz[9] = {cosf(z), sinf(z), 0, -sinf(z), cosf(z), 0, 0, 0, 1};
    const float ry[9] = {cosf(y), 0, -sinf(y), 0, 1, 0, sinf(y), 0, cosf(y)};
    float m[9] = {0.5f, 0, 0, 0, 1, 0, 0, 0, 0.5f}, t[9];
    const float *order[3] = {rx, rz, ry};
    for (unsigned k = 0u; k < 3u; ++k) {
        for (unsigned r = 0u; r < 3u; ++r)
            for (unsigned c = 0u; c < 3u; ++c)
                t[r * 3u + c] = m[r * 3u] * order[k][c] + m[r * 3u + 1u] * order[k][3u + c] + m[r * 3u + 2u] * order[k][6u + c];
        memcpy(m, t, sizeof m);
    }
    for (unsigned i = 0u; i < 9u; ++i) CHECK(NEAR(basis[i], m[i]));

    /* Continuous spin: 90 degrees about Y after 900 updates at +0.1 deg/update. */
    CustomFlipbook spinner = {.frames = {5u}, .frame_count = 1u, .period = 1u, .spin = {0.0f, 0.1f, 0.0f}, .rot_order = "xyz"};
    CustomFlipbookInstance spin_in = {.scale = {1.0f, 1.0f, 1.0f}};
    custom_effects_flipbook_basis(&spinner, &spin_in, 900u, basis);
    CHECK(NEAR(basis[0], 0.0f) && NEAR(basis[2], -1.0f) && NEAR(basis[4], 1.0f) && NEAR(basis[6], 1.0f) && NEAR(basis[8], 0.0f));
    /* Per-instance rot and continuous spin combine with the flipbook's base rot. */
    CustomFlipbook spun = {0};
    strcpy(spun.rot_order, "xyz");
    spun.rot[1] = 10.0f;
    spun.spin[1] = 2.0f;
    CustomFlipbookInstance inst = {.rot = {0.0f, 35.0f, 0.0f}, .scale = {1.0f, 1.0f, 1.0f}};
    custom_effects_flipbook_basis(&spun, &inst, 22u, basis);
    const float rad = (10.0f + 35.0f + 44.0f) * pi / 180.0f;
    CHECK(NEAR(basis[0], cosf(rad)) && NEAR(basis[2], -sinf(rad)) && NEAR(basis[6], sinf(rad)) && NEAR(basis[8], cosf(rad)));
}

/* Three quarters of the way from pose 0 to pose 1; model 2 keeps its own UVs. */
static void test_blend(void)
{
    for (uint32_t m = 0u; m < 3u; ++m) {
        const uint32_t model = 0x00500000u + m * 0x40u, buffer = 0x00500100u + m * 16u, data = 0x00500200u + m * 0x40u;
        *recomp_memory_u32(model + 0x20u) = 2u;
        *recomp_memory_u32(model + 0x24u) = buffer;
        *recomp_memory_u32(buffer + 4u) = 0x80000000u | data;
        for (uint32_t k = 0u; k < 16u; ++k) put_f32(data + k * 4u, (float)(k + m * 100u));
    }
    CHECK(custom_effects_blend_models(0x00500000u, 0x00500040u, 0.75f, 0x00500080u));
    float out[16];
    memcpy(out, recomp_memory(0x00500280u, sizeof out), sizeof out);
    CHECK(NEAR(out[0], 75.0f) && NEAR(out[5], 80.0f) && NEAR(out[13], 88.0f));
    CHECK(NEAR(out[6], 206.0f) && NEAR(out[15], 215.0f));
    *recomp_memory_u32(0x00500060u) = 3u; /* a pose of another cloth */
    CHECK(!custom_effects_blend_models(0x00500000u, 0x00500040u, 0.5f, 0x00500080u));
}

static void set_camera(float x, float y, float z)
{
    put_f32(0x0087ad6cu, x);
    put_f32(0x0087ae20u, y);
    put_f32(0x008783e8u, z);
    put_f32(0x0087d214u, 0.0f);
    put_f32(0x00877c24u, 1.0f);
    put_f32(0x00877ef4u, 0.0f);
}

static float state_alpha(void)
{
    float alpha;
    /* EffectState: 7 words, 4 bytes, the flicker, two vectors, then the alphas. */
    memcpy(&alpha, recomp_memory(0x00400000u + 4u * 7u + 4u + 4u + 24u, 4u), 4u);
    return alpha;
}

static void test_guest(const CustomStage *s)
{
    *recomp_memory_u32(0x0087d094u) = 0x00400000u; /* slot 0's work buffer */
    put_f32(0x00879c00u, 0.3f);
    put_f32(0x0087d228u, 1.0f);
    memset(recomp_memory(0x008793f0u, 0x20cu), 0, 0x20cu);
    put_f32(0x008793f0u + 4u, 1.0f);
    put_f32(0x008793f0u + 0x200u + 4u, 1.0f);
    custom_stage_effects_reset(s, 0u);

    /* The wall stands between the camera at z 10 and the fighters at 0. */
    set_camera(0.0f, 2.0f, 10.0f);
    *recomp_memory(0x00e0d7b8u, 1u) = 0u;
    call_count = 0u;
    custom_stage_effects_begin(s, 0u); /* the first update is a camera cut: snaps */
    CHECK(NEAR(state_alpha(), 0.5f));
    CHECK(count_calls(0x00116bc0u) == 0u); /* no strike before the delay */

    /* Drawn faded into the sorted list, under its rig, then the stage lights back. */
    call_count = 0u;
    custom_stage_effects_draw_model(s, 0u, 1u, 0x5000u);
    const Call *faded = last_call(0x00288e40u);
    CHECK(faded != NULL && faded->ecx == 0x5000u && faded->edx == 0x400u);
    if (faded != NULL) {
        float alpha;
        memcpy(&alpha, &faded->arg, 4u);
        CHECK(NEAR(alpha, 0.5f));
    }
    CHECK(count_calls(0x00285be0u) == 8u && count_calls(0x00285ec0u) == 2u);
    const Call *restore = last_call(0x00285be0u);
    CHECK(restore != NULL && restore->arg == 3u);

    /* A model with no effect is drawn plainly. */
    call_count = 0u;
    custom_stage_effects_draw_model(s, 0u, 7u, 0x6000u);
    CHECK(call_count == 1u && calls[0].address == 0x00288aa0u && calls[0].ecx == 0x6000u);

    /* The banner frame and its alpha follow the piece. */
    *recomp_memory_u32(0x00300000u + 11u * 4u) = 0x7000u;
    *recomp_memory_u32(0x00300000u + 12u * 4u) = 0x7100u;
    call_count = 0u;
    custom_stage_effects_end(s, 0u, 0x00300000u, 64u);
    faded = last_call(0x00288e40u);
    CHECK(faded != NULL && faded->ecx == 0x7000u); /* (2 + 1) % 6 * 3 / 6: frame 1, model 11 */

    /* Clear view: the piece comes back at the rate; suspended updates do not count. */
    set_camera(0.0f, 2.0f, 9.9f);
    put_f32(0x008793f0u, 30.0f);
    put_f32(0x008793f0u + 0x200u, 30.0f);
    call_count = 0u;
    custom_stage_effects_begin(s, 0u);
    CHECK(NEAR(state_alpha(), 0.6f));
    /* The first strike (chance 1, past the delay) lights the stage from above. */
    CHECK(count_calls(0x00116bc0u) == 1u);
    uint32_t pitch;
    memcpy(&pitch, recomp_memory(0x00df44a0u + 9u * 4u, 4u), 4u);
    CHECK(pitch == 0x4000u);
    const uint32_t frames = *recomp_memory_u32(0x00400000u + 8u);
    *recomp_memory(0x00e0d7b8u, 1u) = 1u;
    custom_stage_effects_begin(s, 0u);
    CHECK(*recomp_memory_u32(0x00400000u + 8u) == frames);

    /* Wind: the record goes to wind_gust_configure from the work buffer. */
    call_count = 0u;
    custom_stage_effects_wind(s, 0u);
    const Call *wind = last_call(0x0026b130u);
    CHECK(wind != NULL && wind->arg == 0x00400600u && *recomp_memory(0x00400604u, 1u) == 1u);
}

static void put16(uint32_t address, uint16_t value) { memcpy(recomp_memory(address, 2u), &value, 2u); }
static uint16_t get16(uint32_t address)
{
    uint16_t value;
    memcpy(&value, recomp_memory(address, 2u), 2u);
    return value;
}

static float get_f32(uint32_t address)
{
    float value;
    memcpy(&value, recomp_memory(address, 4u), 4u);
    return value;
}

static void test_vehicle_contact(void)
{
    const CustomVehicleType v = {.hit_low = {-1.0f, -1.0f, -4.0f}, .hit_high = {1.0f, 1.2f, 1.3f}, .hit_direct = 0.75f,
        .hit_damage = 30u};
    const float at[3] = {10.0f, 1.0f, 0.0f}, turn[9] = {0.0f, 0.0f, -1.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 0.0f}; /* drives along x */
    const float front[1][3] = {{11.2f, 1.5f, 0.2f}}, ahead[1][3] = {{11.4f, 1.5f, 0.0f}};
    const float side[2][3] = {{8.0f, 1.5f, 1.5f}, {8.0f, 1.5f, 0.9f}}, above[1][3] = {{10.0f, 2.3f, 0.0f}};
    CHECK(custom_effects_vehicle_contact(&v, at, turn, front, 1u) == CUSTOM_VEHICLE_FRONT);
    CHECK(custom_effects_vehicle_contact(&v, at, turn, ahead, 1u) == CUSTOM_VEHICLE_APART);
    CHECK(custom_effects_vehicle_contact(&v, at, turn, side, 2u) == CUSTOM_VEHICLE_SIDE);
    CHECK(custom_effects_vehicle_contact(&v, at, turn, side, 1u) == CUSTOM_VEHICLE_APART);
    CHECK(custom_effects_vehicle_contact(&v, at, turn, above, 1u) == CUSTOM_VEHICLE_APART);
    CustomVehicleType harmless = v;
    harmless.hit_damage = 0u;
    CHECK(custom_effects_vehicle_contact(&harmless, at, turn, front, 1u) == CUSTOM_VEHICLE_APART);
}

static CustomVehicleHit hit_of(CustomVehicleVictim a, CustomVehicleVictim b, unsigned side)
{
    const CustomVehicleVictim victims[2] = {a, b};
    CustomVehicleHit hits[2];
    custom_effects_vehicle_hits(victims, hits);
    return hits[side];
}

static void test_vehicle_hits(void)
{
    enum { FRONT = CUSTOM_VEHICLE_FRONT, SIDE = CUSTOM_VEHICLE_SIDE };
    const CustomVehicleVictim away = {.life = 100u};
#define ALONE(...) hit_of((CustomVehicleVictim){.life = 100u, __VA_ARGS__}, away, 0u)
    CHECK(ALONE(.motion = 0u) == CUSTOM_VEHICLE_MISS);
    CHECK(ALONE(.contact = FRONT) == CUSTOM_VEHICLE_LAUNCH);
    CHECK(ALONE(.contact = SIDE) == CUSTOM_VEHICLE_GLANCE);
    CHECK(ALONE(.contact = SIDE, .airborne = true) == CUSTOM_VEHICLE_LAUNCH);
    CHECK(ALONE(.contact = SIDE, .motion = 12u) == CUSTOM_VEHICLE_LAUNCH);
    /* A hold saves only in its live frames. */
    CHECK(ALONE(.contact = FRONT, .motion = 5u, .event = 1u) == CUSTOM_VEHICLE_RECOIL);
    CHECK(ALONE(.contact = FRONT, .motion = 5u, .event = 2u) == CUSTOM_VEHICLE_LAUNCH);
    /* Getting up is safe. Another motion of that class, as a taunt, is not. */
    CHECK(ALONE(.contact = FRONT, .motion = 13u, .move = 0x50u) == CUSTOM_VEHICLE_MISS);
    CHECK(ALONE(.contact = FRONT, .motion = 13u, .move = 0xe6u) == CUSTOM_VEHICLE_LAUNCH);
    /* A vehicle's own reaction is not hit again, one to a blow is. */
    CHECK(ALONE(.contact = FRONT, .motion = 9u, .struck = CUSTOM_VEHICLE_LAUNCH) == CUSTOM_VEHICLE_MISS);
    CHECK(ALONE(.contact = FRONT, .motion = 9u) == CUSTOM_VEHICLE_LAUNCH);
    CHECK(ALONE(.contact = FRONT, .motion = 1u, .struck = CUSTOM_VEHICLE_RECOIL) == CUSTOM_VEHICLE_MISS);
#undef ALONE
    const CustomVehicleVictim ko = {.contact = CUSTOM_VEHICLE_FRONT};
    CHECK(hit_of(ko, away, 0u) == CUSTOM_VEHICLE_MISS);
    /* Two in a throw are both hit, whichever the vehicle touches. */
    const CustomVehicleVictim thrower = {.life = 100u, .motion = 4u, .contact = CUSTOM_VEHICLE_SIDE};
    const CustomVehicleVictim thrown = {.life = 100u, .motion = 10u};
    CHECK(hit_of(thrower, thrown, 0u) == CUSTOM_VEHICLE_RECOIL && hit_of(thrower, thrown, 1u) == CUSTOM_VEHICLE_LAUNCH);
    CHECK(hit_of(thrown, thrower, 0u) == CUSTOM_VEHICLE_LAUNCH && hit_of(thrown, thrower, 1u) == CUSTOM_VEHICLE_RECOIL);
    CHECK(hit_of(thrown, away, 0u) == CUSTOM_VEHICLE_MISS);
}

/* Stands a fighter somewhere, every bone at the same point. */
static void stand(uint32_t side, float x, float z, uint8_t motion, uint16_t life)
{
    const uint32_t state = 0x0087ae30u + side * 0x94u;
    memset(recomp_memory(state, 0x94u), 0, 0x94u);
    put_f32(state + 4u, x);
    put_f32(state + 8u, 1.0f);
    put_f32(state + 12u, z);
    memcpy(recomp_memory(state + 0x24u, 2u), &life, 2u);
    *recomp_memory(state + 0x37u, 1u) = motion;
    for (uint32_t bone = 0u; bone < 32u; ++bone) {
        put_f32(0x008793f0u + side * 0x200u + bone * 16u, x);
        put_f32(0x008793f0u + side * 0x200u + bone * 16u + 4u, 1.5f);
        put_f32(0x008793f0u + side * 0x200u + bone * 16u + 8u, z);
    }
}

/* Ends the fight, and drives six updates into a new one. */
static void drive(const CustomStage *s, bool draw)
{
    *recomp_memory(0x0087ab48u, 1u) = 5u;
    *recomp_memory(0x0087cfa0u, 1u) = 5u;
    *recomp_memory_u32(0x008a3968u) = 1u;
    *recomp_memory(0x00878394u, 1u) = 1u;
    custom_stage_effects_begin(s, 0u);
    *recomp_memory_u32(0x008a3968u) = 2u;
    *recomp_memory(0x00878394u, 1u) = 2u;
    call_count = 0u;
    for (unsigned i = 0u; i < 6u; ++i) {
        custom_stage_effects_begin(s, 0u);
        if (draw) custom_stage_effects_end(s, 0u, 0x00300000u, 64u);
    }
}

static void test_traffic(CustomStage *stages)
{
    test_vehicle_contact();
    test_vehicle_hits();

    write_bundle("{\"traffic\": {\"interval\": 5, \"chances\": [1], \"vehicles\": [{\"models\": [3], \"count\": 1,"
        " \"hit_low\": [-1, -1, -4], \"hit_high\": [1, 1.2, 1], \"hit_direct\": 0.75, \"hit_damage\": 30}],"
        " \"lanes\": [[{\"frames\": 10, \"from\": [0, 0, 0], \"to\": [0, 0, 10]},"
        " {\"frames\": 4, \"from\": [0, 0, 10], \"from_tangent\": [0, 0, 5], \"to\": [5, 0, 15], \"to_tangent\": [5, 0, 0]}]]}}");
    CHECK(load(stages) == 1u);
    const CustomStage *s = &stages[0];
    const CustomTraffic *t = &s->effects.traffic;
    CHECK(t->vehicle_count == 1u && t->lane_count == 1u && t->segment_counts[0] == 2u && t->types[0].hit_damage == 30u);
    CHECK(NEAR(t->types[0].hit_direct, 0.75f));

    /* A straight stretch runs at one speed. A curve starts and ends along its tangents. */
    float at[3], way[3];
    custom_effects_lane_point(&t->lanes[0][0], 3u, at, way);
    CHECK(NEAR(at[2], 3.0f) && NEAR(way[0], 0.0f) && way[2] > 0.0f);
    custom_effects_lane_point(&t->lanes[0][1], 0u, at, way);
    CHECK(NEAR(at[2], 10.0f) && NEAR(way[0], 0.0f) && way[2] > 0.0f);
    custom_effects_lane_point(&t->lanes[0][1], 4u, at, way);
    CHECK(NEAR(at[0], 5.0f) && NEAR(way[2], 0.0f) && way[0] > 0.0f);

    /* Side 0 stands in the road, side 1 beside it. The stub's yaw of the vehicle's way is 0x4000. */
    const uint32_t side0 = 0x0087ae30u, side1 = side0 + 0x94u;
    memset(recomp_memory(0x00400000u, 0x1000u), 0, 0x1000u);
    memset(recomp_memory(0x008a61ccu, 40u), 0, 40u);
    stand(0u, 0.25f, 3.5f, 0u, 30u);
    stand(1u, 2.0f, 3.5f, 0u, 240u);
    *recomp_memory_u32(0x00300000u + 12u) = 0x7000u;
    *recomp_memory(0x00e0d7b8u, 1u) = 0u;
    *recomp_memory(0x00877cb4u, 1u) = *recomp_memory(0x0087ae07u, 1u) = 0u;
    *recomp_memory(0x0087ab48u, 1u) = 5u;
    *recomp_memory(0x0087cfa0u, 1u) = 5u;
    *recomp_memory(0x00875c10u, 1u) = 0u;
    set_camera(10.0f, 2.0f, 10.0f);

    /* During a match intro (state 1), Story intro cutscene (state 1, phase 2), and the pre-fight
       boundary frame (state 2, phase 1), no vehicles spawn or drive through fighters. */
    *recomp_memory_u32(0x008a3968u) = 1u;
    *recomp_memory(0x00878394u, 1u) = 1u;
    call_count = 0u;
    for (unsigned i = 0u; i < 4u; ++i) {
        custom_stage_effects_begin(s, 0u);
        custom_stage_effects_end(s, 0u, 0x00300000u, 64u);
    }
    *recomp_memory(0x00878394u, 1u) = 2u; /* Story intro cutscene (FUN_000cd850) */
    for (unsigned i = 0u; i < 4u; ++i) {
        custom_stage_effects_begin(s, 0u);
        custom_stage_effects_end(s, 0u, 0x00300000u, 64u);
    }
    *recomp_memory_u32(0x008a3968u) = 2u;
    *recomp_memory(0x00878394u, 1u) = 1u; /* boundary frame before battle_state_update case 2 */
    custom_stage_effects_begin(s, 0u);
    custom_stage_effects_end(s, 0u, 0x00300000u, 64u);
    CHECK(count_calls(0x00288aa0u) == 0u && count_calls(0x0010ce00u) == 0u && get16(side0 + 0x26u) == 0u);

    /* In it, one hit in the back of a fighter with a yaw of 0: the launch straight up, the damage once, and the
       end of the round. Nothing need be drawn. */
    drive(s, false);
    CHECK(count_calls(0x00288aa0u) == 0u);
    CHECK(count_calls(0x0010ce00u) == 1u && last_call(0x0010ce00u)->arg == 0x0195u);
    CHECK(last_call(0x000fe450u)->arg == 0x5014u);
    CHECK(*recomp_memory_u32(side0 + 0x14u) == 0x4000u && *recomp_memory(side0 + 0x49u, 1u) == 1u);
    CHECK(*recomp_memory(side0 + 0x4au, 1u) == 2u && get_f32(0x008a9774u) == 0.0f && get_f32(0x008a98d0u) > 0.2f);
    CHECK(get16(side0 + 0x26u) == 30u && get16(side0 + 0x2au) == 30u && get16(0x008a61ccu + 20u) == 30u);
    CHECK(*recomp_memory(0x00df3a90u, 1u) == 5u && *recomp_memory(0x00df3de0u, 1u) == 0u);
    CHECK(get16(side1 + 0x26u) == 0u && *recomp_memory(side1 + 0x37u, 1u) == 0u);
    CHECK(*recomp_memory(0x00877cb4u, 1u) == 3u && *recomp_memory(0x0087ae07u, 1u) == 5u);

    /* The same six updates with drawing end the same. */
    uint8_t work[0x1000], sides[0x128], flight[0x1a0];
    memcpy(work, recomp_memory(0x00400000u, sizeof work), sizeof work);
    memcpy(sides, recomp_memory(side0, sizeof sides), sizeof sides);
    memcpy(flight, recomp_memory(0x008a9740u, sizeof flight), sizeof flight);
    memset(recomp_memory(0x00400000u, 0x1000u), 0, 0x1000u);
    stand(0u, 0.25f, 3.5f, 0u, 30u);
    stand(1u, 2.0f, 3.5f, 0u, 240u);
    drive(s, true);
    CHECK(count_calls(0x00288aa0u) == 6u);
    CHECK(memcmp(recomp_memory(side0, sizeof sides), sides, sizeof sides) == 0);
    CHECK(memcmp(recomp_memory(0x008a9740u, sizeof flight), flight, sizeof flight) == 0);
    CHECK(memcmp(recomp_memory(0x00400000u, sizeof work), work, sizeof work) == 0);

    /* Rollback rewind across a hit and hidden-draw rerun produce byte-identical state and skip draws. */
    memset(recomp_memory(0x00400000u, 0x1000u), 0, 0x1000u);
    memset(recomp_memory(0x008a61ccu, 40u), 0, 40u);
    *recomp_memory(0x00877cb4u, 1u) = *recomp_memory(0x0087ae07u, 1u) = 0u;
    *recomp_memory_u32(0x008a5768u) = 0x12345678u;
    stand(0u, 0.25f, 3.5f, 0u, 30u);
    stand(1u, 2.0f, 3.5f, 0u, 240u);
    *recomp_memory_u32(0x008a3968u) = 1u;
    *recomp_memory(0x00878394u, 1u) = 1u;
    custom_stage_effects_begin(s, 0u);
    *recomp_memory_u32(0x008a3968u) = 2u;
    *recomp_memory(0x00878394u, 1u) = 2u;
    for (unsigned i = 0u; i < 2u; ++i) {
        custom_stage_effects_begin(s, 0u);
        custom_stage_effects_end(s, 0u, 0x00300000u, 64u);
    }
    uint8_t snap_work[0x1000], snap_sides[0x128], snap_flight[0x1a0];
    memcpy(snap_work, recomp_memory(0x00400000u, sizeof snap_work), sizeof snap_work);
    memcpy(snap_sides, recomp_memory(side0, sizeof snap_sides), sizeof snap_sides);
    memcpy(snap_flight, recomp_memory(0x008a9740u, sizeof snap_flight), sizeof snap_flight);
    for (unsigned i = 0u; i < 4u; ++i) {
        custom_stage_effects_begin(s, 0u);
        custom_stage_effects_end(s, 0u, 0x00300000u, 64u);
    }
    uint8_t ref_work[0x1000], ref_sides[0x128], ref_flight[0x1a0];
    memcpy(ref_work, recomp_memory(0x00400000u, sizeof ref_work), sizeof ref_work);
    memcpy(ref_sides, recomp_memory(side0, sizeof ref_sides), sizeof ref_sides);
    memcpy(ref_flight, recomp_memory(0x008a9740u, sizeof ref_flight), sizeof ref_flight);
    /* Restore snapshot (as guest_snapshot.c rewinds [0, 64 MB)) and rerun hidden. */
    memcpy(recomp_memory(0x00400000u, sizeof snap_work), snap_work, sizeof snap_work);
    memcpy(recomp_memory(side0, sizeof snap_sides), snap_sides, sizeof snap_sides);
    memcpy(recomp_memory(0x008a9740u, sizeof snap_flight), snap_flight, sizeof snap_flight);
    skip_hidden_draw = true;
    call_count = 0u;
    for (unsigned i = 0u; i < 4u; ++i) {
        custom_stage_effects_begin(s, 0u);
        custom_stage_effects_end(s, 0u, 0x00300000u, 64u);
    }
    skip_hidden_draw = false;
    CHECK(count_calls(0x00288aa0u) == 0u && count_calls(0x0010ce00u) == 1u);
    CHECK(memcmp(recomp_memory(0x00400000u, sizeof ref_work), ref_work, sizeof ref_work) == 0);
    CHECK(memcmp(recomp_memory(side0, sizeof ref_sides), ref_sides, sizeof ref_sides) == 0);
    CHECK(memcmp(recomp_memory(0x008a9740u, sizeof ref_flight), ref_flight, sizeof ref_flight) == 0);

    /* Camera inside a car skips drawing that car without affecting TrafficState or fighter state. */
    memcpy(recomp_memory(0x00400000u, sizeof snap_work), snap_work, sizeof snap_work);
    memcpy(recomp_memory(side0, sizeof snap_sides), snap_sides, sizeof snap_sides);
    memcpy(recomp_memory(0x008a9740u, sizeof snap_flight), snap_flight, sizeof snap_flight);
    set_camera(0.0f, 1.5f, 2.0f); /* inside the car on frame 3 */
    call_count = 0u;
    for (unsigned i = 0u; i < 4u; ++i) {
        custom_stage_effects_begin(s, 0u);
        custom_stage_effects_end(s, 0u, 0x00300000u, 64u);
    }
    set_camera(10.0f, 2.0f, 10.0f);
    CHECK(count_calls(0x00288aa0u) < 4u);
    CHECK(memcmp(recomp_memory(0x00400000u, sizeof ref_work), ref_work, sizeof ref_work) == 0);
    CHECK(memcmp(recomp_memory(side0, sizeof ref_sides), ref_sides, sizeof ref_sides) == 0);
    CHECK(memcmp(recomp_memory(0x008a9740u, sizeof ref_flight), ref_flight, sizeof ref_flight) == 0);
    *recomp_memory_u32(0x008a5768u) = 0u;

    /* KO slow-motion (state 3, including the KO boundary frame while phase is still 2) and KO replay
       (state 4, normal mode): an active car finishes driving off without hitting fighters or spawning
       a replacement once it leaves the lane. */
    stand(0u, 0.25f, 3.5f, 0u, 240u);
    stand(1u, 2.0f, 3.5f, 0u, 240u);
    *recomp_memory_u32(0x008a3968u) = 1u;
    *recomp_memory(0x00878394u, 1u) = 1u;
    custom_stage_effects_begin(s, 0u);
    *recomp_memory_u32(0x008a3968u) = 2u;
    *recomp_memory(0x00878394u, 1u) = 2u;
    custom_stage_effects_begin(s, 0u); /* spawns car 0 at segment 0 frame 0 */
    *recomp_memory_u32(0x008a3968u) = 3u; /* KO frame: phase is still 2 for one frame */
    call_count = 0u;
    custom_stage_effects_begin(s, 0u);
    custom_stage_effects_end(s, 0u, 0x00300000u, 64u);
    *recomp_memory(0x00878394u, 1u) = 3u;
    for (unsigned i = 0u; i < 3u; ++i) {
        custom_stage_effects_begin(s, 0u);
        custom_stage_effects_end(s, 0u, 0x00300000u, 64u);
    }
    CHECK(count_calls(0x00288aa0u) == 4u && count_calls(0x0010ce00u) == 0u && get16(side0 + 0x26u) == 0u);
    /* Still coasting in KO replay (state 4, mode 5), then leaves the lane at frame 14 and does not respawn. */
    *recomp_memory_u32(0x008a3968u) = 4u;
    *recomp_memory(0x00878394u, 1u) = 4u;
    call_count = 0u;
    for (unsigned i = 0u; i < 16u; ++i) {
        custom_stage_effects_begin(s, 0u);
        custom_stage_effects_end(s, 0u, 0x00300000u, 64u);
    }
    CHECK(count_calls(0x00288aa0u) == 9u && count_calls(0x0010ce00u) == 0u && get16(side0 + 0x26u) == 0u);

    /* Mid-fight Tag partner swap (state 2, phase 3 -> phase 2): car coasts past without hitting and
       continues smoothly once the fight resumes instead of popping out. */
    stand(0u, 0.25f, 3.5f, 0u, 240u);
    stand(1u, 2.0f, 3.5f, 0u, 240u);
    *recomp_memory_u32(0x008a3968u) = 1u;
    *recomp_memory(0x00878394u, 1u) = 1u;
    custom_stage_effects_begin(s, 0u);
    *recomp_memory_u32(0x008a3968u) = 2u;
    *recomp_memory(0x00878394u, 1u) = 2u;
    custom_stage_effects_begin(s, 0u); /* car spawns at frame 0 */
    *recomp_memory(0x00878394u, 1u) = 3u; /* battle_tag_partner_enter */
    call_count = 0u;
    for (unsigned i = 0u; i < 4u; ++i) {
        custom_stage_effects_begin(s, 0u);
        custom_stage_effects_end(s, 0u, 0x00300000u, 64u);
    }
    CHECK(count_calls(0x00288aa0u) == 4u && count_calls(0x0010ce00u) == 0u && get16(side0 + 0x26u) == 0u);
    /* Resuming fight keeps the same car (frame 5, not reset to frame 0). */
    *recomp_memory(0x00878394u, 1u) = 2u;
    stand(0u, 2.0f, 3.5f, 0u, 240u);
    custom_stage_effects_begin(s, 0u); /* frame 5 */
    CHECK(*recomp_memory_u32(0x00400700u + 20u + 4u) == 5u);

    /* Saved replay playback (state 4, mode 0xf): spawns and drives without hitting fighters. */
    stand(0u, 0.25f, 3.5f, 0u, 240u);
    *recomp_memory_u32(0x008a3968u) = 4u;
    *recomp_memory(0x00878394u, 1u) = 4u;
    *recomp_memory(0x0087cfa0u, 1u) = 0xfu;
    call_count = 0u;
    for (unsigned i = 0u; i < 6u; ++i) {
        custom_stage_effects_begin(s, 0u);
        custom_stage_effects_end(s, 0u, 0x00300000u, 64u);
    }
    CHECK(count_calls(0x00288aa0u) == 6u && count_calls(0x0010ce00u) == 0u && get16(side0 + 0x26u) == 0u);
    *recomp_memory(0x0087cfa0u, 1u) = 5u;

    /* Winpose / transition wait / result screen (state 5, even while phase is still 4 during
       battle_round_transition_wait or 2 during Story ending cutscene FUN_000cdd80) clears any active
       car immediately (including on a suspended draw) and spawns nothing; post-match scene 6/7 too. */
    *recomp_memory_u32(0x008a3968u) = 2u;
    *recomp_memory(0x00878394u, 1u) = 2u;
    custom_stage_effects_begin(s, 0u); /* active car on the road */
    *recomp_memory_u32(0x008a3968u) = 5u;
    *recomp_memory(0x00878394u, 1u) = 4u; /* transition wait before battle_state_round_result sets phase 5 */
    *recomp_memory(0x00e0d7b8u, 1u) = 1u; /* suspended boundary frame */
    call_count = 0u;
    custom_stage_effects_begin(s, 0u);
    custom_stage_effects_end(s, 0u, 0x00300000u, 64u);
    CHECK(count_calls(0x00288aa0u) == 0u);
    *recomp_memory(0x00e0d7b8u, 1u) = 0u;
    for (unsigned i = 0u; i < 4u; ++i) {
        custom_stage_effects_begin(s, 0u);
        custom_stage_effects_end(s, 0u, 0x00300000u, 64u);
    }
    *recomp_memory(0x00878394u, 1u) = 2u; /* Story post-match cutscene (FUN_000cdd80) */
    for (unsigned i = 0u; i < 4u; ++i) {
        custom_stage_effects_begin(s, 0u);
        custom_stage_effects_end(s, 0u, 0x00300000u, 64u);
    }
    *recomp_memory(0x00878394u, 1u) = 5u; /* standard winpose/result */
    for (unsigned i = 0u; i < 4u; ++i) {
        custom_stage_effects_begin(s, 0u);
        custom_stage_effects_end(s, 0u, 0x00300000u, 64u);
    }
    CHECK(count_calls(0x00288aa0u) == 0u && count_calls(0x0010ce00u) == 0u);
    *recomp_memory_u32(0x008a3968u) = 2u;
    *recomp_memory(0x00878394u, 1u) = 2u;
    *recomp_memory(0x0087ab48u, 1u) = 6u; /* post-match result scene */
    call_count = 0u;
    for (unsigned i = 0u; i < 4u; ++i) {
        custom_stage_effects_begin(s, 0u);
        custom_stage_effects_end(s, 0u, 0x00300000u, 64u);
    }
    CHECK(count_calls(0x00288aa0u) == 0u);

    /* Stage Select preview (scene 4, phase 2): cars drive with no hits, and entering a match directly
       into state 2 / phase 2 (e.g. Sparring on a cached stage) still resets traffic and reseeds. */
    stand(0u, 0.25f, 3.5f, 0u, 30u);
    stand(1u, 2.0f, 3.5f, 0u, 240u);
    *recomp_memory(0x0087ab48u, 1u) = 4u;
    *recomp_memory_u32(0x008a3968u) = 2u;
    *recomp_memory(0x00878394u, 1u) = 2u;
    call_count = 0u;
    for (unsigned i = 0u; i < 6u; ++i) {
        custom_stage_effects_begin(s, 0u);
        custom_stage_effects_end(s, 0u, 0x00300000u, 64u);
    }
    CHECK(count_calls(0x00288aa0u) == 6u && count_calls(0x0010ce00u) == 0u && get16(side0 + 0x26u) == 0u);
    *recomp_memory(0x0087ab48u, 1u) = 5u;
    *recomp_memory_u32(0x008a3968u) = 2u;
    *recomp_memory(0x00878394u, 1u) = 2u;
    call_count = 0u;
    for (unsigned i = 0u; i < 6u; ++i) {
        custom_stage_effects_begin(s, 0u);
        custom_stage_effects_end(s, 0u, 0x00300000u, 64u);
    }
    CHECK(memcmp(recomp_memory(0x00400000u, sizeof work), work, sizeof work) == 0);
    CHECK(memcmp(recomp_memory(side0, sizeof sides), sides, sizeof sides) == 0);

    /* Online spectator (state 6) follows g_spectator_view_mode visually and never applies local hits. */
    stand(0u, 0.25f, 3.5f, 0u, 240u);
    stand(1u, 2.0f, 3.5f, 0u, 240u);
    *recomp_memory(0x0087ab48u, 1u) = 5u;
    *recomp_memory_u32(0x008a3968u) = 6u;
    *recomp_memory(0x00878394u, 1u) = 6u;
    *recomp_memory(0x00875c10u, 1u) = 1u; /* host intro */
    call_count = 0u;
    custom_stage_effects_begin(s, 0u);
    custom_stage_effects_end(s, 0u, 0x00300000u, 64u);
    CHECK(count_calls(0x00288aa0u) == 0u);
    *recomp_memory(0x00875c10u, 1u) = 2u; /* host fight */
    call_count = 0u;
    for (unsigned i = 0u; i < 6u; ++i) {
        custom_stage_effects_begin(s, 0u);
        custom_stage_effects_end(s, 0u, 0x00300000u, 64u);
    }
    CHECK(count_calls(0x00288aa0u) == 6u && count_calls(0x0010ce00u) == 0u && get16(side0 + 0x26u) == 0u);
    *recomp_memory(0x00875c10u, 1u) = 5u; /* host winpose */
    call_count = 0u;
    custom_stage_effects_begin(s, 0u);
    custom_stage_effects_end(s, 0u, 0x00300000u, 64u);
    CHECK(count_calls(0x00288aa0u) == 0u);
    *recomp_memory(0x00875c10u, 1u) = 0u;

    /* One who faces the vehicle is hit from the front, and lives on. */
    *recomp_memory(0x00877cb4u, 1u) = 0u;
    stand(0u, 0.25f, 3.5f, 0u, 31u);
    *recomp_memory_u32(side0 + 0x14u) = 0xc000u;
    drive(s, false);
    CHECK(last_call(0x0010ce00u)->arg == 0x0194u && *recomp_memory_u32(side0 + 0x14u) == 0xc000u);
    CHECK(*recomp_memory(side0 + 0x49u, 1u) == 0u && *recomp_memory(0x00877cb4u, 1u) == 0u);

    /* With the stage's own sounds the game's crash is not heard. */
    has_sounds = true;
    carried[0] = '\0';
    stand(0u, 0.25f, 3.5f, 0u, 240u);
    drive(s, false);
    CHECK(count_calls(0x000fe450u) == 0u && strchr(carried, 'h') != NULL);
    has_sounds = false;

    /* A blow of the opponent's ends a vehicle's hold on its victim: the next vehicle hits again. */
    *recomp_memory(side0 + 0x37u, 1u) = 9u;
    memcpy(recomp_memory(side0 + 0x32u, 2u), &(uint16_t){0x0195u}, 2u);
    call_count = 0u;
    for (unsigned i = 0u; i < 2u; ++i) custom_stage_effects_begin(s, 0u);
    CHECK(count_calls(0x0010ce00u) == 0u);
    memcpy(recomp_memory(side0 + 0x32u, 2u), &(uint16_t){0x01eeu}, 2u); /* it lands */
    memcpy(recomp_memory(side0 + 0x24u, 2u), &(uint16_t){210u}, 2u);
    memset(recomp_memory(side0 + 0x26u, 2u), 0, 2u);
    for (unsigned i = 0u; i < 2u; ++i) custom_stage_effects_begin(s, 0u);
    CHECK(count_calls(0x0010ce00u) == 0u);
    memcpy(recomp_memory(side0 + 0x24u, 2u), &(uint16_t){200u}, 2u);
    for (unsigned i = 0u; i < 14u; ++i) custom_stage_effects_begin(s, 0u);
    CHECK(count_calls(0x0010ce00u) != 0u);

    /* The vehicle parts two in a throw: the thrower jumps aside unhurt, and nothing the player asks for ends it. */
    stand(0u, 0.25f, 3.5f, 10u, 240u);
    stand(1u, 0.5f, 3.5f, 4u, 240u);
    drive(s, false);
    CHECK(count_calls(0x0010ce00u) == 1u && count_calls(0x0010cce0u) == 1u && last_call(0x0010cce0u)->arg == 0x0030u);
    CHECK(get16(side0 + 0x26u) == 30u && get16(side1 + 0x26u) == 0u);
    *recomp_memory(side1 + 0x46u, 1u) = 1u;
    memset(recomp_memory(side1 + 0x34u, 2u), 0, 2u);
    custom_stage_effects_begin(s, 0u);
    CHECK(get_f32(0x008a97ecu) > 0.03f && NEAR(get_f32(0x008a9778u), 0.0f) && get16(side1 + 0x34u) == 0xffffu);
    CHECK(count_calls(0x0010cce0u) == 1u);
    put_f32(0x008a97ecu, 0.0f);

    /* Beside the vehicle's middle a stagger, away from it. */
    stand(0u, 0.9f, 3.5f, 0u, 240u);
    stand(1u, 9.0f, 3.5f, 0u, 240u);
    drive(s, false);
    CHECK(last_call(0x0010ce00u)->arg == 0x004cu && *recomp_memory(side0 + 0x4au, 1u) == 0u);
    stand(0u, -0.9f, 3.5f, 0u, 240u);
    drive(s, false);
    CHECK(last_call(0x0010ce00u)->arg == 0x004du);
    *recomp_memory(0x0087d248u, 1u) = 0xffu; /* mirrored */
    stand(0u, -0.9f, 3.5f, 0u, 240u);
    drive(s, false);
    CHECK(last_call(0x0010ce00u)->arg == 0x004cu);
    *recomp_memory(0x0087d248u, 1u) = 1u;

    /* Two lanes 4 m apart, a metre an update: a vehicle takes the other one for a fighter in its own. */
    write_bundle("{\"traffic\": {\"interval\": 500, \"chances\": [1], \"vehicles\": [{\"models\": [3], \"count\": 1,"
        " \"hit_low\": [-1, -1, -3], \"hit_high\": [1, 1.2, 3], \"hit_direct\": 0.75, \"hit_damage\": 30}],"
        " \"swerve\": {\"ahead\": 30, \"aside\": 2, \"every\": 5, \"frames\": 40, \"advance\": 30},"
        " \"lanes\": [[{\"frames\": 200, \"from\": [-2, 0, 0], \"to\": [-2, 0, 200], \"swerve\": [20, 100, 1]}],"
        " [{\"frames\": 200, \"from\": [2, 0, 0], \"to\": [2, 0, 200], \"swerve\": [20, 100, 0]}]]}}");
    CHECK(load(stages) == 1u);
    const CustomLaneSegment turn = custom_effects_swerve(&s->effects.traffic, 1u, 0u, 50u);
    CHECK(NEAR(turn.from[0], -2.0f) && NEAR(turn.from[2], 50.0f) && NEAR(turn.to[0], 2.0f) && NEAR(turn.to[2], 80.0f));
    CHECK(turn.frames == 40u && NEAR(turn.from_tangent[2], 45.0f) && NEAR(turn.to_tangent[2], 45.0f));
    for (int lane = -1; lane <= 1; lane += 2) { /* one stands in each lane in turn; some start in the other */
        memset(recomp_memory(0x00400000u, 0x1000u), 0, 0x1000u);
        carried[0] = '\0';
        stand(0u, 2.0f * (float)lane, 90.0f, 0u, 240u);
        stand(1u, 50.0f, 90.0f, 0u, 240u);
        drive(s, false);
        call_count = 0u;
        for (unsigned i = 0u; i < 150u; ++i) custom_stage_effects_begin(s, 0u);
        CHECK(count_calls(0x0010ce00u) == 0u && strchr(carried, 'p') != NULL);
    }
    CHECK(strcmp(carried, "p") == 0 || strcmp(carried, "tp") == 0 || strcmp(carried, "thp") == 0 || strcmp(carried, "tph") == 0);

    write_bundle("{\"traffic\": {\"vehicles\": [{\"models\": [3]}], \"chances\": [1], \"swerve\": {\"every\": 5, \"frames\": 40,"
        " \"advance\": 30}, \"lanes\": [[{\"frames\": 50, \"from\": [0, 0, 0], \"to\": [0, 0, 9], \"swerve\": [1, 40, 7]}]]}}");
    CHECK(load(stages) == 0u); /* no such lane */

    write_bundle("{\"traffic\": {\"vehicles\": [{\"models\": [3]}], \"chances\": [1]}}"); /* no lanes */
    CHECK(load(stages) == 0u);
}

static void test_rain(CustomStage stages[CUSTOM_STAGE_MAX])
{
    write_bundle("{\"rain\": {\"near_min\": 2, \"near_max\": 4, \"far_min\": 45, \"far_max\": 50, \"fade_step\": 0.2,"
        " \"lanes\": [{\"cylinder_model\": 4, \"sheet_model\": 5, \"cylinder_graze\": [0.9, 0.95],"
        " \"sheet_graze\": [0.4, 0.6], \"sheet_yaw\": 90,"
        " \"stations\": [[0, 2.5, -5], [0, 2.5, 5], [0, 2.5, 15], [0, 2.5, 25]]}],"
        " \"fixed\": [{\"model\": 4, \"pos\": [0, 7.5, 10], \"yaw\": 0, \"distance_fade\": false},"
        " {\"model\": 5, \"pos\": [0, 2.5, 10], \"yaw\": 90, \"graze\": [0, 0.5], \"distance_fade\": true}]}}");
    CHECK(load(stages) == 1u);
    const CustomStage *s = &stages[0];
    const CustomRain *r = &s->effects.rain;
    CHECK(r->enabled && r->lane_count == 1u && r->fixed_count == 2u && r->lanes[0].station_count == 4u);

    /* Camera at (0, 2, 0) looking +Z: station 1 (z=5) is rank 0, station 2 (z=15) rank 1,
       station 3 (z=25) rank 2, station 0 (z=-5, behind) rank 3. */
    float alphas[CUSTOM_RAIN_STATION_MAX] = {0.5f, 0.0f, 0.0f, 0.0f};
    const float eye[3] = {0.0f, 2.0f, 0.0f}, look[3] = {0.0f, 0.0f, 1.0f};
    custom_effects_rain_step_lane(r, &r->lanes[0], eye, look, alphas);
    CHECK(NEAR(alphas[1], 1.0f));  /* dist 5 >= near_max 4 -> rank0 = 1 */
    CHECK(NEAR(alphas[2], 0.2f));  /* rank 1 ramps +0.2 */
    CHECK(NEAR(alphas[3], 0.0f));  /* rank 2 = 1 - rank0 = 0 */
    CHECK(NEAR(alphas[0], 0.3f));  /* rank 3 ramps -0.2 */

    /* Looking along +Z (dot with cylinder +Z is 1.0, dot with yaw-90 sheet +X is 0.0). */
    const float p_ahead[3] = {0.0f, 2.5f, 10.0f};
    CHECK(NEAR(custom_effects_rain_alpha(r, p_ahead, 0.0f, r->lanes[0].cylinder_graze, eye, 1.0f), 1.0f));
    CHECK(NEAR(custom_effects_rain_alpha(r, p_ahead, 90.0f, r->lanes[0].sheet_graze, eye, 1.0f), 0.0f));
    /* Looking across +X (standard fight camera): sheet is full, cylinder fades out. */
    const float p_side[3] = {10.0f, 2.5f, 0.0f};
    CHECK(NEAR(custom_effects_rain_alpha(r, p_side, 90.0f, r->lanes[0].sheet_graze, eye, 1.0f), 1.0f));
    CHECK(NEAR(custom_effects_rain_alpha(r, p_side, 0.0f, r->lanes[0].cylinder_graze, eye, 1.0f), 0.0f));
    /* Distance ramp [2..4] and [45..50], culled beyond 50. */
    const float p_near[3] = {0.0f, 2.5f, 3.0f}, p_far[3] = {0.0f, 2.5f, 47.5f}, p_out[3] = {0.0f, 2.5f, 51.0f};
    CHECK(NEAR(custom_effects_rain_alpha(r, p_near, 0.0f, r->lanes[0].cylinder_graze, eye, 1.0f), 0.5f));
    CHECK(NEAR(custom_effects_rain_alpha(r, p_far, 0.0f, r->lanes[0].cylinder_graze, eye, 1.0f), 0.5f));
    CHECK(NEAR(custom_effects_rain_alpha(r, p_out, 0.0f, r->lanes[0].cylinder_graze, eye, 1.0f), 0.0f));

    /* Draw runs when visible and skips guest draw calls when rollback-hidden, while still stepping state. */
    memset(recomp_memory(0x00400000u, 0x1000u), 0, 0x1000u);
    *recomp_memory_u32(0x0087d094u) = 0x00400000u;
    *recomp_memory_u32(0x00300000u + 16u) = 0x7004u;
    *recomp_memory_u32(0x00300000u + 20u) = 0x7005u;
    *recomp_memory(0x00e0d7b8u, 1u) = 0u;
    put_f32(0x0087ad6cu, 0.0f); put_f32(0x0087ae20u, 2.0f); put_f32(0x008783e8u, 0.0f);
    put_f32(0x0087d214u, 0.0f); put_f32(0x00877c24u, 2.0f); put_f32(0x00877ef4u, 10.0f);
    skip_hidden_draw = true;
    call_count = 0u;
    custom_stage_effects_end(s, 0u, 0x00300000u, 64u);
    CHECK(call_count == 0u);
    skip_hidden_draw = false;
    call_count = 0u;
    custom_stage_effects_end(s, 0u, 0x00300000u, 64u);
    CHECK(count_calls(0x00288aa0u) + count_calls(0x00288e40u) >= 3u);
}

/* A body that falls onto a floor that bounces, after test_rain's stage. */
static void test_bounce(CustomStage *stages)
{
    CustomStage *s = &stages[0];
    const uint32_t side1 = 0x0087ae30u + 0x94u;
    s->area_count = 1u;
    s->areas[0].bounce_damage = 20u;
    stand(1u, 0.0f, 0.0f, 9u, 15u);
    put_f32(0x00e0d690u + 8u, -8.0f); /* the floor is at -7 */
    put_f32(side1 + 8u, -6.7f);
    put_f32(0x008a9778u, -0.1f); /* along -z */
    put_f32(0x008a98d4u, -0.2f);
    *recomp_memory(0x0087d225u, 1u) = *recomp_memory(0x00df3bc4u, 1u) = 1u;
    custom_stage_effects_end(s, 0u, 0x00300000u, 64u);
    CHECK(NEAR(get_f32(0x008a98d4u), -0.2f) && get16(side1 + 0x26u) == 0u);
    put_f32(side1 + 8u, -6.9f);
    call_count = 0u;
    custom_stage_effects_end(s, 0u, 0x00300000u, 64u);
    CHECK(get_f32(0x008a98d4u) > 0.0f && NEAR(get_f32(0x008a9778u), -0.064f) && NEAR(get_f32(0x008a97ecu), 0.0f));
    CHECK(get16(side1 + 0x26u) == 14u && count_calls(0x000fe450u) == 1u); /* never the last of its life */
    /* Once in a fall. */
    put_f32(0x008a98d4u, -0.2f);
    custom_stage_effects_end(s, 0u, 0x00300000u, 64u);
    CHECK(NEAR(get_f32(0x008a98d4u), -0.2f));
    *recomp_memory(0x0087d225u, 1u) = 0u;
    custom_stage_effects_end(s, 0u, 0x00300000u, 64u);
    *recomp_memory(0x0087d225u, 1u) = 1u;
    custom_stage_effects_end(s, 0u, 0x00300000u, 64u);
    CHECK(get_f32(0x008a98d4u) > 0.0f);

    /* Two-area awning-to-beach bounce: rebinds directly into the lower area and launches one continuous arc into
       its landing strip, even from an oblique incoming knockback and slow downward speed. */
    const uint32_t side0 = 0x0087ae30u;
    *recomp_memory(0x0087d225u, 1u) = 0u;
    custom_stage_effects_end(s, 0u, 0x00300000u, 64u);
    s->area_count = 5u;
    memset(s->areas, 0, sizeof s->areas);
    s->areas[3].allow_fall = true;
    s->areas[3].bounce_damage = 20u;
    s->areas[3].next_count = 1u;
    s->areas[3].next[0].to = 4u;
    s->areas[4].allow_fall = false;
    s->transition_count = 1u;
    memset(&s->transitions[0], 0, sizeof s->transitions[0]);
    s->transitions[0].from_area = 4u;
    s->transitions[0].land[0] = 9.5f;
    s->transitions[0].land[1] = 29.5f;
    s->transitions[0].land[2] = -26.2f;
    s->transitions[0].land[3] = -26.0f;
    rebind_ground_enabled = true;
    rebind_ground_base_y = -16.9f; /* beach floor at world y = -15.9 */

    stand(0u, 17.5f, -9.5f, 0u, 240u); /* attacker still on the street */
    put_f32(side0 + 8u, -3.8f);
    *recomp_memory(side0 + 0x54u, 1u) = 0u;
    put_f32(0x008a97e8u, 0.0f); put_f32(0x008a9774u, 0.0f); put_f32(0x008a98d0u, 0.0f);
    stand(1u, 17.5f, -12.0f, 9u, 240u); /* victim falling onto awning at y=-6.67 with oblique +X drift */
    put_f32(side1 + 8u, -6.665f);
    *recomp_memory(side1 + 0x54u, 1u) = 1u;
    put_f32(0x00e0d690u + 8u, -7.67f); /* awning floor at world y = -6.67 */
    put_f32(0x008a97ecu, 0.2f);        /* oblique +X */
    put_f32(0x008a9778u, -0.02f);
    put_f32(0x008a98d4u, -0.002f);     /* slow downward vy caught by gravity margin */
    put_f32(0x008a9838u, 0.006f);
    *recomp_memory(0x0087d570u, 1u) = 3u;
    *recomp_memory(0x0087d571u, 1u) = 0u;
    *recomp_memory(0x006473dcu, 1u) = 2u;
    put_f32(0x006473e0u, -1000.0f);
    *recomp_memory(0x0087d225u, 1u) = 1u;
    *recomp_memory(0x00df3bc4u, 1u) = 1u;
    call_count = 0u;
    custom_stage_effects_end(s, 0u, 0x00300000u, 64u);
    CHECK(*recomp_memory(0x0087d570u, 1u) == 4u && *recomp_memory(0x0087d571u, 1u) == 3u);
    CHECK(count_calls(0x00144f70u) == 1u && count_calls(0x000fe450u) == 1u);
    CHECK(*recomp_memory(0x006473dcu, 1u) == 0u && NEAR(get_f32(0x006473e0u), 0.0f));
    CHECK(NEAR(get_f32(0x008a9838u), 0.006f) && NEAR(get_f32(0x008a9868u), 0.006f));
    CHECK(get_f32(0x008a98d4u) > 0.1f && get_f32(0x008a9778u) < -0.1f);
    /* Attacker on street was untouched; victim landing target was updated inside land[]. */
    CHECK(NEAR(get_f32(0x008a98d0u), 0.0f) && NEAR(get_f32(0x008a9774u), 0.0f));
    CHECK(get_f32(0x008a98ecu) >= 9.5f && get_f32(0x008a98ecu) <= 29.5f);
    CHECK(NEAR(get_f32(0x008a98f0u), -15.9f) && NEAR(get_f32(0x008a98f4u), -26.0f));
    /* Step DOA2U's drag-free stage-fall integrator (0xf6a20): must land squarely at FLIGHT_LANDING. */
    float px = 17.5f, py = -6.665f, pz = -12.0f;
    float pvx = get_f32(0x008a97ecu), pvy = get_f32(0x008a98d4u), pvz = get_f32(0x008a9778u);
    for (unsigned step = 0u; step < 120u && py > -15.9f; ++step) {
        px += pvx; py += pvy; pz += pvz;
        pvy -= 0.006f;
    }
    CHECK(py <= -15.9f && fabsf(px - get_f32(0x008a98ecu)) < 0.25f && fabsf(pz - (-26.0f)) < 0.25f);

    /* When both fighters fall together onto the awning, both are aimed onto open beach sand. */
    *recomp_memory(0x0087d225u, 1u) = 0u;
    custom_stage_effects_end(s, 0u, 0x00300000u, 64u);
    stand(0u, 17.5f, -11.0f, 9u, 240u);
    put_f32(side0 + 8u, -6.6f);
    *recomp_memory(side0 + 0x54u, 1u) = 1u;
    stand(1u, 17.5f, -12.0f, 9u, 240u);
    put_f32(side1 + 8u, -6.7f);
    *recomp_memory(side1 + 0x54u, 1u) = 1u;
    put_f32(0x00e0d690u + 8u, -7.67f);
    put_f32(0x008a98d4u, -0.2f);
    *recomp_memory(0x0087d570u, 1u) = 3u;
    *recomp_memory(0x0087d225u, 1u) = 1u;
    custom_stage_effects_end(s, 0u, 0x00300000u, 64u);
    CHECK(get_f32(0x008a98d0u) > 0.1f && NEAR(get_f32(0x008a98e4u), -24.5f));

    /* With a bounce_z a body goes to that place first, once, and then to the sand beside a post. */
    *recomp_memory(0x0087d225u, 1u) = 0u;
    custom_stage_effects_end(s, 0u, 0x00300000u, 64u);
    s->areas[3].bounce_z = -17.0f;
    s->transitions[0].posts[0] = 16.5f;
    s->transitions[0].post_count = 1u;
    rebind_ground_enabled = false;
    *recomp_memory(side0 + 0x54u, 1u) = 0u;
    stand(1u, 17.0f, -12.9f, 9u, 240u);
    put_f32(side1 + 8u, -4.7f);
    put_f32(0x00e0d690u + 8u, -7.67f);
    put_f32(0x008a97ecu, 0.0f);
    put_f32(0x008a98d4u, -0.1f);
    *recomp_memory(0x0087d570u, 1u) = 3u;
    *recomp_memory(0x0087d225u, 1u) = 1u;
    custom_stage_effects_end(s, 0u, 0x00300000u, 64u);
    CHECK(*recomp_memory(0x0087d570u, 1u) == 3u && NEAR(get_f32(0x008a98d4u), 0.0f) && NEAR(get_f32(0x008a98f4u), -17.0f));
    py = -4.7f, pz = -12.9f, pvy = 0.0f;
    for (; py > -6.67f; pvy -= 0.006f) py += pvy, pz += get_f32(0x008a9778u);
    CHECK(fabsf(pz + 17.0f) < 0.25f);
    rebind_ground_enabled = true;
    put_f32(side1 + 8u, -6.6f);
    put_f32(side1 + 12u, -16.9f);
    put_f32(0x008a98d4u, -0.15f);
    custom_stage_effects_end(s, 0u, 0x00300000u, 64u);
    CHECK(*recomp_memory(0x0087d570u, 1u) == 4u && NEAR(get_f32(0x008a98ecu), 17.5f) && get_f32(0x008a98d4u) > 0.1f);
    rebind_ground_enabled = false;
}

/* A body that rolls down a slope stays on it, after test_bounce's stage. */
static void test_lane(CustomStage *stages)
{
    CustomStage *s = &stages[0];
    const uint32_t at = 0x0087ae30u + 0x94u + 4u;
    *recomp_memory(0x0087d225u, 1u) = 0u;
    custom_stage_effects_end(s, 0u, 0x00300000u, 64u);
    s->area_count = 1u;
    memset(s->areas, 0, sizeof s->areas);
    const float lane[4] = {1.0f, 0.0f, -2.0f, 2.0f};
    memcpy(s->areas[0].lane, lane, sizeof lane);
    *recomp_memory(0x0087d570u, 1u) = 0u;
    *recomp_memory(0x00df3bc4u, 1u) = 1u;
    put_f32(at, 2.25f);
    custom_stage_effects_end(s, 0u, 0x00300000u, 64u);
    CHECK(NEAR(get_f32(at), 2.25f)); /* nobody falls */
    *recomp_memory(0x0087d225u, 1u) = 1u;
    custom_stage_effects_end(s, 0u, 0x00300000u, 64u);
    CHECK(NEAR(get_f32(at), 2.15f));
    for (unsigned i = 0u; i < 3u; ++i) custom_stage_effects_end(s, 0u, 0x00300000u, 64u);
    CHECK(NEAR(get_f32(at), 2.0f));
    put_f32(at, -2.05f);
    custom_stage_effects_end(s, 0u, 0x00300000u, 64u);
    CHECK(NEAR(get_f32(at), -2.0f));
}

int main(void)
{
    for (unsigned i = 0u; i < REGION_COUNT; ++i) regions[i].data = calloc(1u, regions[i].size);
    recomp_runtime.registers.esp = 0x1000u;
    snprintf(root, sizeof root, "fx_test_%d", (int)process_id());
    path_join(mod_dir, sizeof mod_dir, root, "m");
    path_join(stages_dir, sizeof stages_dir, mod_dir, "stages");
    path_join(stage_dir, sizeof stage_dir, stages_dir, "s");
    make_dir(root);
    make_dir(mod_dir);
    make_dir(stages_dir);
    make_dir(stage_dir);

    static CustomStage stages[CUSTOM_STAGE_MAX];
    test_parse(stages);
    test_geometry(&stages[0].effects);
    test_flipbook(&stages[0].effects);
    test_blend();
    test_guest(&stages[0]);
    free(stages[0].collision);
    stages[0].collision = NULL;
    test_traffic(stages);
    test_rain(stages);
    test_bounce(stages);
    test_lane(stages);
    for (unsigned i = 0u; i < CUSTOM_STAGE_MAX; ++i) free(stages[i].collision);

    remove_file("stage.json");
    remove_file("stage.xpr");
    remove_file("collision.bin");
    remove_dir(stage_dir);
    remove_dir(stages_dir);
    remove_dir(mod_dir);
    remove_dir(root);
    if (failures != 0) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    puts("custom stage effects: ok");
    return 0;
}
