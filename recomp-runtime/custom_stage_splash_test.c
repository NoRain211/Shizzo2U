/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "custom_stage_props.h"
#include "custom_stage_splash.h"
#include "kernel_abi.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

enum { WORK = 0x00400000u, SIDES = 0x0087ae30u, BONES = 0x008783f0u, STAGE = 66u };

RecompRuntime recomp_runtime;
uint8_t *recomp_fast_ram;
static uint8_t guest_ram[0x01000000u];
static unsigned drawn;
static bool hidden;

uint8_t *recomp_memory(uint32_t address, size_t size)
{
    (void)size;
    return guest_ram + address;
}
uint32_t *recomp_memory_u32_checked(uint32_t address) { return (uint32_t *)(void *)(guest_ram + address); }
bool recomp_live_skip_hidden_draw(void) { return hidden; }
/* Sea to -z of -36, with the shore from there up. */
CustomGround custom_particles_ground(const CustomParticles *p, float x, float z, uint32_t frames)
{
    (void)p; (void)x; (void)frames;
    return z < -36.0f ? CUSTOM_GROUND_WATER : CUSTOM_GROUND_SAND;
}
bool custom_stage_in_view(const float at[3], float radius) { (void)at; (void)radius; return true; }
void custom_stage_draw_model_at(uint32_t model_table, uint32_t model_count, uint32_t index, const float pos[3],
    const float basis[9], float alpha)
{
    (void)model_table; (void)model_count; (void)index; (void)basis;
    if (pos[1] > -17.5f && alpha > 0.0f) ++drawn;
}

static int failures;
#define CHECK(expression) \
    do { \
        if (!(expression)) { \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expression); \
            ++failures; \
        } \
    } while (0)

static void put_bones(unsigned side, unsigned first, unsigned count, float y, float z)
{
    for (unsigned b = first; b < first + count; ++b) {
        float bone[8];
        const uint32_t at = BONES + (side * 32u + b) * 32u;
        memcpy(bone, guest_ram + at, sizeof bone);
        memcpy(bone + 4, bone, 16u);
        bone[0] = 1.0f; bone[1] = y + 1.0f; bone[2] = z;
        memcpy(guest_ram + at, bone, sizeof bone);
    }
}

static CustomSplashState run(const CustomParticles *p, unsigned updates, bool suspended)
{
    CustomSplashState st;
    for (; updates != 0u; --updates) custom_stage_splash_update_and_draw(p, STAGE, 0u, 0x00300000u, 9u, 0u, suspended);
    memcpy(&st, guest_ram + WORK + CUSTOM_SPLASH_WORK_OFFSET, sizeof st);
    return st;
}

static unsigned count(const CustomSplashState *st, CustomSplashKind kind)
{
    unsigned n = 0u;
    for (unsigned i = 0u; i < CUSTOM_SPLASH_MAX; ++i) n += st->splashes[i].kind == kind;
    return n;
}

/* Against DOA4's own emitter (0x826fe678), run in an interpreter: how many, how high and how large. */
static void test_drops(void)
{
    CustomSplash s = {.way = {0.0f, 0.0025f, 0.0f}, .strength = 1.0f, .seed = 77u, .kind = CUSTOM_SPLASH_STEP};
    CHECK(custom_splash_drop_count(&s) == 25u);
    s.age = 10u;
    unsigned models[4] = {0u};
    for (unsigned i = 0u; i < 25u; ++i) {
        CustomSplashDrop d;
        CHECK(custom_splash_drop(&s, i, &d) && d.model < 4u && hypotf(d.at[0], d.at[2]) < 0.2f);
        ++models[d.model];
        if (d.model == 0u) CHECK(d.at[1] > -0.12f && d.at[1] < 0.07f && fabsf(d.size[0] - 0.155f) < 0.03f && d.alpha > 0.47f);
        if (d.model == 2u) CHECK(d.at[1] > -0.05f && d.at[1] < 0.01f && fabsf(d.size[1] - 0.3f) < 0.04f && d.roll == 0.0f);
        if (d.model == 3u) CHECK(d.at[1] > -0.05f && d.at[1] < 0.2f && d.size[0] == 0.02f);
    }
    CHECK(models[0] == 16u && models[1] == 1u && models[2] == 3u && models[3] == 5u);
    CustomSplashDrop gone;
    CHECK(!custom_splash_drop(&s, 25u, &gone));
    s.age = CUSTOM_SPLASH_LIFE;
    for (unsigned i = 0u; i < 25u; ++i) CHECK(!custom_splash_drop(&s, i, &gone));
    s = (CustomSplash){.way = {0.003f, 0.004f, 0.0005f}, .strength = 0.8f, .kind = CUSTOM_SPLASH_DRIP};
    CHECK(custom_splash_drop_count(&s) == 14u);
    s = (CustomSplash){.way = {0.0f, 0.0075f, 0.0f}, .strength = 1.0f, .kind = CUSTOM_SPLASH_BODY};
    CHECK(custom_splash_drop_count(&s) == 50u);
}

static void test_fighters(void)
{
    CustomParticles p = {.splash_count = 4u, .splash_models = {1, 2, 3, 4}, .water_y = -17.5f};
    *recomp_memory_u32(0x0087d094u) = WORK;
    const float eye[3] = {0.0f, -16.0f, -30.0f};
    memcpy(guest_ram + 0x0087ad6cu, &eye[0], 4u);
    memcpy(guest_ram + 0x0087ae20u, &eye[1], 4u);
    memcpy(guest_ram + 0x008783e8u, &eye[2], 4u);
    guest_ram[SIDES + 0x20u] = 1u;
    put_bones(0u, 0u, CUSTOM_SPLASH_BONES, -16.5f, -42.0f);
    put_bones(1u, 0u, CUSTOM_SPLASH_BONES, -17.7f, -42.0f); /* nobody: the second side is not in play */
    custom_stage_splash_reset(&p, STAGE, 0u);
    CustomSplashState st = run(&p, 2u, false);
    CHECK(count(&st, CUSTOM_SPLASH_STEP) == 0u && drawn == 0u);

    /* A foot goes under: one splash, which rises above the surface. Standing there makes no more. */
    put_bones(0u, 3u, 1u, -17.8f, -42.0f);
    st = run(&p, 3u, false);
    CHECK(count(&st, CUSTOM_SPLASH_STEP) == 1u && fabsf(st.splashes[0].at[1] + 17.5f) < 1e-5f && st.splashes[0].way[1] > 0.0f);
    CHECK(drawn != 0u);
    /* Paused, or drawn for nobody, it does not go on, or does not draw. */
    drawn = 0u;
    hidden = true;
    const CustomSplashState still = run(&p, 2u, true);
    CHECK(memcmp(&still, &st, sizeof st) == 0 && drawn == 0u);
    hidden = false;

    /* It comes out: a splash, then four updates of ever fewer drops. */
    put_bones(0u, 3u, 1u, -17.2f, -42.0f);
    st = run(&p, 8u, false);
    CHECK(count(&st, CUSTOM_SPLASH_STEP) == 2u && count(&st, CUSTOM_SPLASH_DRIP) == 4u);
    st = run(&p, CUSTOM_SPLASH_LIFE, false);
    CHECK(count(&st, CUSTOM_SPLASH_NONE) == CUSTOM_SPLASH_MAX);

    /* The hips and head splash only when the fighter falls in, and nothing does on the sand. */
    put_bones(0u, 0u, 1u, -17.8f, -42.0f);
    st = run(&p, 1u, false);
    CHECK(count(&st, CUSTOM_SPLASH_BODY) == 0u);
    put_bones(0u, 0u, 1u, -17.0f, -42.0f);
    st = run(&p, 1u, false);
    guest_ram[SIDES + 0x4au] = 3u;
    put_bones(0u, 0u, 1u, -17.8f, -42.0f);
    st = run(&p, 1u, false);
    CHECK(count(&st, CUSTOM_SPLASH_BODY) == 1u && count(&st, CUSTOM_SPLASH_STEP) == 0u);
    put_bones(0u, 0u, CUSTOM_SPLASH_BONES, -16.5f, -30.0f);
    st = run(&p, 1u, false);
    put_bones(0u, 0u, CUSTOM_SPLASH_BONES, -17.9f, -30.0f);
    st = run(&p, 1u, false);
    CHECK(count(&st, CUSTOM_SPLASH_BODY) == 1u && count(&st, CUSTOM_SPLASH_STEP) == 0u);
}

int main(void)
{
    test_drops();
    test_fighters();
    if (failures != 0) fprintf(stderr, "%d failure(s)\n", failures);
    return failures != 0;
}
