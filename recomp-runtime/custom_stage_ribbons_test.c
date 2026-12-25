/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "custom_stage_ribbons.h"
#include "kernel_abi.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)
#define NEAR(a, b) (fabsf((float)(a) - (float)(b)) < 1e-4f)

RecompRuntime recomp_runtime;
uint8_t *recomp_fast_ram;

typedef struct Region { uint32_t base, size; uint8_t *data; } Region;
static Region regions[] = {
    {0x00000f00u, 0x200u, NULL},    /* stack */
    {0x00400000u, 0x10000u, NULL},  /* slot 0 work buffer */
    {0x0087d08cu, 40u, NULL},       /* slot buffers */
    {0x0087ad6cu, 4u, NULL},        /* eye x */
    {0x0087ae20u, 4u, NULL},        /* eye y */
    {0x008783e8u, 4u, NULL},        /* eye z */
    {0x00877ea4u, 4u, NULL},        /* camera yaw */
    {0x0087cfacu, 4u, NULL},        /* camera pitch */
    {0x00ea6080u, 0x40u, NULL},     /* current matrix */
    {0x00300000u, 0x100u, NULL},    /* model pointers */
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

typedef struct Call { uint32_t address, ecx, edx, arg0, arg1; } Call;
static Call calls[4096];
static unsigned call_count;

void recomp_dispatch_indirect_site(uint32_t guest_address, uint32_t saved_esp, const char *member, int line)
{
    (void)saved_esp;
    (void)member;
    (void)line;
    if (call_count < 4096u) {
        Call *c = &calls[call_count++];
        c->address = guest_address;
        c->ecx = recomp_runtime.registers.ecx;
        c->edx = recomp_runtime.registers.edx;
        c->arg0 = *recomp_memory_u32(recomp_runtime.registers.esp + 4u);
        c->arg1 = *recomp_memory_u32(recomp_runtime.registers.esp + 8u);
    }
}

static unsigned count_calls(uint32_t address)
{
    unsigned n = 0u;
    for (unsigned i = 0u; i < call_count; ++i) n += calls[i].address == address;
    return n;
}

static void test_lagrange_endpoints_and_midpoint(void)
{
    const float straight[4][3] = {
        {0.0f, 2.0f, 0.0f},
        {3.3f, 2.0f, 0.0f},
        {6.7f, 2.0f, 0.0f},
        {10.0f, 2.0f, 0.0f},
    };
    float out[3];
    custom_ribbons_lagrange_point(straight, 0.33f, 0.67f, 0.0f, out);
    CHECK(NEAR(out[0], 0.0f) && NEAR(out[1], 2.0f) && NEAR(out[2], 0.0f));
    custom_ribbons_lagrange_point(straight, 0.33f, 0.67f, 0.33f, out);
    CHECK(NEAR(out[0], 3.3f) && NEAR(out[1], 2.0f) && NEAR(out[2], 0.0f));
    custom_ribbons_lagrange_point(straight, 0.33f, 0.67f, 0.67f, out);
    CHECK(NEAR(out[0], 6.7f) && NEAR(out[1], 2.0f) && NEAR(out[2], 0.0f));
    custom_ribbons_lagrange_point(straight, 0.33f, 0.67f, 1.0f, out);
    CHECK(NEAR(out[0], 10.0f) && NEAR(out[1], 2.0f) && NEAR(out[2], 0.0f));

    /* Curved arch passes through all four control points. */
    const float arch[4][3] = {
        {0.0f, 0.0f, 0.0f},
        {1.0f, 2.0f, 0.0f},
        {2.0f, 2.0f, 0.0f},
        {3.0f, 0.0f, 0.0f},
    };
    custom_ribbons_lagrange_point(arch, 0.33f, 0.67f, 0.5f, out);
    CHECK(NEAR(out[0], 1.5f) && out[1] > 2.0f);
}

static void test_segment_basis_and_orb(void)
{
    const float p0[3] = {0.0f, 2.0f, 0.0f};
    const float p1[3] = {4.0f, 2.0f, 0.0f};
    const float eye[3] = {0.0f, 2.0f, 10.0f};
    float mid[3], basis[9];
    custom_ribbons_segment_basis(p0, p1, eye, 0.75f, mid, basis);
    CHECK(NEAR(mid[0], 2.0f) && NEAR(mid[1], 2.0f) && NEAR(mid[2], 0.0f));
    /* Row 0 = dir * 0.5 = (2, 0, 0). */
    CHECK(NEAR(basis[0], 2.0f) && NEAR(basis[1], 0.0f) && NEAR(basis[2], 0.0f));
    /* Row 1 = side perpendicular to dir and to_eye, length = width = 0.75. */
    const float side_len = sqrtf(basis[3] * basis[3] + basis[4] * basis[4] + basis[5] * basis[5]);
    CHECK(NEAR(side_len, 0.75f));
    CHECK(NEAR(basis[3], 0.0f) && NEAR(fabsf(basis[4]), 0.75f) && NEAR(basis[5], 0.0f));
    /* Row 2 = unit normal facing toward/away from eye along Z. */
    const float norm_len = sqrtf(basis[6] * basis[6] + basis[7] * basis[7] + basis[8] * basis[8]);
    CHECK(NEAR(norm_len, 1.0f) && NEAR(fabsf(basis[8]), 1.0f));

    /* Collinear segment toward eye still produces a finite basis. */
    const float eye_collinear[3] = {10.0f, 2.0f, 0.0f};
    custom_ribbons_segment_basis(p0, p1, eye_collinear, 0.5f, mid, basis);
    for (unsigned i = 0u; i < 9u; ++i) CHECK(isfinite(basis[i]));

    /* Endpoint orb pulls 0.2m toward eye and scales by (noise*0.125 + 0.25)*orb_scale. */
    float orb_pos[3], orb_scale = 0.0f;
    custom_ribbons_orb_transform(p0, eye, 0.0f, 2.0f, orb_pos, &orb_scale);
    CHECK(NEAR(orb_pos[0], 0.0f) && NEAR(orb_pos[1], 2.0f) && NEAR(orb_pos[2], 0.2f));
    CHECK(NEAR(orb_scale, 0.5f));
}

static void test_deterministic_spawning_and_fade(void)
{
    CustomArcs arcs;
    custom_ribbons_config_defaults(&arcs);
    arcs.enabled = true;
    arcs.orb_model = 8;
    for (unsigned i = 0u; i < 4u; ++i) {
        arcs.thin_models[i] = 9u + i;
        arcs.thick_models[i] = 13u + i;
    }
    arcs.gap_count = 2u;
    for (unsigned g = 0u; g < 2u; ++g) {
        for (unsigned r = 0u; r < 3u; ++r) {
            arcs.gaps[g].pins[r][0] = (float)g * 4.0f;
            arcs.gaps[g].pins[r][1] = 2.05f + 0.3f * (float)r;
            arcs.gaps[g].pins[r][2] = 0.0f;
            arcs.gaps[g].pins[r + 3u][0] = (float)g * 4.0f + 3.0f;
            arcs.gaps[g].pins[r + 3u][1] = 2.05f + 0.3f * (float)r;
            arcs.gaps[g].pins[r + 3u][2] = 0.0f;
        }
    }
    arcs.pylon_count = 1u;
    arcs.pylons[0].pos[0] = 3.0f;
    arcs.pylons[0].pos[1] = 5.07f;
    arcs.pylons[0].pos[2] = 0.0f;
    arcs.pylons[0].gap_index = 0;

    const float near_pts[1][3] = {{3.0f, 5.07f, 0.0f}};
    CustomRibbonState a, b;
    custom_ribbons_state_init(&a, 66u);
    custom_ribbons_state_init(&b, 66u);
    CHECK(memcmp(&a, &b, sizeof a) == 0);

    CustomRibbonStepContext ctx = {0};
    ctx.strike_left = -1;
    ctx.near_strikes = near_pts;
    ctx.near_strike_count = 1u;
    ctx.visible_gaps_mask = 0xffffffffu;

    /* Run 40 ambient frames; both states must match byte-for-byte and spawn sparks. */
    for (unsigned f = 0u; f < 40u; ++f) {
        custom_ribbons_step(&arcs, &a, &ctx);
        custom_ribbons_step(&arcs, &b, &ctx);
    }
    CHECK(memcmp(&a, &b, sizeof a) == 0);
    unsigned active_ambient = 0u;
    for (unsigned i = 0u; i < CUSTOM_ARC_FENCE_SLOTS; ++i) active_ambient += a.fence[i].life >= 0;
    CHECK(active_ambient > 0u);

    /* Trigger a near strike: fills fence surge + 4 pylon branches + 1 sky bolt. */
    ctx.strike_left = 90;
    custom_ribbons_step(&arcs, &a, &ctx);
    unsigned thick_fence = 0u, active_bolts = 0u;
    for (unsigned i = 0u; i < CUSTOM_ARC_FENCE_SLOTS; ++i)
        if (a.fence[i].life >= 0 && a.fence[i].thick == 1u) ++thick_fence;
    for (unsigned i = 0u; i < CUSTOM_ARC_BOLT_SLOTS; ++i)
        if (a.bolts[i].life >= 0) ++active_bolts;
    CHECK(thick_fence == CUSTOM_ARC_FENCE_SLOTS);
    CHECK(active_bolts == 5u);

    /* Slot alpha fades smoothly over the final quarter of lifetime. */
    CustomRibbonSlot s = {0};
    s.alpha = 1.0f;
    s.max_life = 40;
    s.life = 20;
    bool anim = false;
    CHECK(NEAR(custom_ribbons_slot_alpha(&s, &anim), 1.0f) && anim);
    s.life = 5;
    CHECK(NEAR(custom_ribbons_slot_alpha(&s, &anim), 0.5f) && !anim);
}

/* A shocked gap sparks twice there (DOA3 0x12fc30), taking the oldest slots when full. */
static void test_shock_sparks(void)
{
    CustomArcs arcs;
    custom_ribbons_config_defaults(&arcs);
    arcs.enabled = true;
    arcs.ambient_chance = 0u;
    arcs.gap_count = 3u;
    CustomRibbonState st;
    custom_ribbons_state_init(&st, 66u);
    CustomRibbonStepContext ctx = {0};
    ctx.strike_left = -1;
    ctx.shock_gaps = 1u << 2;
    custom_ribbons_step(&arcs, &st, &ctx);
    unsigned live = 0u, at_gap = 0u;
    for (unsigned i = 0u; i < CUSTOM_ARC_FENCE_SLOTS; ++i) {
        live += st.fence[i].life >= 0;
        at_gap += st.fence[i].life >= 0 && st.fence[i].gap_index == 2 && st.fence[i].thick == 0u;
    }
    CHECK(live == 2u && at_gap == 2u);

    for (unsigned i = 0u; i < CUSTOM_ARC_FENCE_SLOTS; ++i) {
        st.fence[i].life = (int16_t)(10 + i);
        st.fence[i].gap_index = 0;
    }
    ctx.shock_gaps = 1u << 1;
    custom_ribbons_step(&arcs, &st, &ctx);
    at_gap = 0u;
    for (unsigned i = 0u; i < CUSTOM_ARC_FENCE_SLOTS; ++i) at_gap += st.fence[i].gap_index == 1;
    CHECK(at_gap == 2u && st.fence[0].gap_index == 1 && st.fence[1].gap_index == 1);

    ctx.suspended = true;
    custom_ribbons_state_init(&st, 66u);
    custom_ribbons_step(&arcs, &st, &ctx);
    for (unsigned i = 0u; i < CUSTOM_ARC_FENCE_SLOTS; ++i) CHECK(st.fence[i].life < 0);
}

static void test_guest_draw_additive_and_fade_gating(void)
{
    for (unsigned i = 0u; i < REGION_COUNT; ++i) memset(regions[i].data, 0, regions[i].size);
    recomp_runtime.registers.esp = 0x00001000u;
    *recomp_memory_u32(0x0087d094u) = 0x00400000u;
    const float eye[3] = {0.0f, 3.0f, 12.0f};
    memcpy(recomp_memory(0x0087ad6cu, 4u), &eye[0], 4u);
    memcpy(recomp_memory(0x0087ae20u, 4u), &eye[1], 4u);
    memcpy(recomp_memory(0x008783e8u, 4u), &eye[2], 4u);
    /* Populate model pointers for indices 8..16. */
    for (uint32_t m = 8u; m <= 16u; ++m) *recomp_memory_u32(0x00300000u + m * 4u) = 0x00900000u + m * 0x100u;

    CustomArcs arcs;
    custom_ribbons_config_defaults(&arcs);
    arcs.enabled = true;
    arcs.orb_model = 8;
    for (unsigned i = 0u; i < 4u; ++i) {
        arcs.thin_models[i] = 9u + i;
        arcs.thick_models[i] = 13u + i;
    }
    arcs.gap_count = 1u;
    for (unsigned r = 0u; r < 3u; ++r) {
        arcs.gaps[0].pins[r][0] = -2.0f;
        arcs.gaps[0].pins[r][1] = 2.05f + 0.3f * (float)r;
        arcs.gaps[0].pins[r + 3u][0] = 2.0f;
        arcs.gaps[0].pins[r + 3u][1] = 2.05f + 0.3f * (float)r;
    }
    arcs.ambient_chance = 1u; /* spawn every frame */

    custom_stage_ribbons_reset(&arcs, 66u, 0u);

    CustomRibbonStepContext ctx = {0};
    ctx.strike_left = -1;
    ctx.visible_gaps_mask = 1u; /* gap 0 visible */
    call_count = 0u;
    custom_stage_ribbons_update_and_draw(&arcs, 66u, 0u, 0x00300000u, 20u, &ctx);

    /* Prepared 9 models (8..16), set additive blend then restored alpha blend,
       and drew 5 segments + 2 endpoint orbs = 7 nocull faded draws. */
    CHECK(count_calls(0x002864d0u) == 9u);
    CHECK(count_calls(0x002863e0u) == 9u);
    CHECK(count_calls(0x00289980u) == 2u);
    CHECK(count_calls(0x002890f0u) == 7u);

    /* Verify additive blend (0x302, 1) and restore (0x302, 0x303). */
    unsigned blend_seen = 0u;
    for (unsigned i = 0u; i < call_count; ++i) {
        if (calls[i].address != 0x00289980u) continue;
        if (blend_seen == 0u) CHECK(calls[i].arg0 == 0x302u && calls[i].arg1 == 1u);
        else CHECK(calls[i].arg0 == 0x302u && calls[i].arg1 == 0x303u);
        ++blend_seen;
    }
    CHECK(blend_seen == 2u);

    /* With gap 0 hidden by a faded wall, no draws should happen. */
    call_count = 0u;
    ctx.visible_gaps_mask = 0u;
    custom_stage_ribbons_update_and_draw(&arcs, 66u, 0u, 0x00300000u, 20u, &ctx);
    CHECK(count_calls(0x002890f0u) == 0u);
    CHECK(count_calls(0x002864d0u) == 0u); /* models prepared only once */
}

int main(void)
{
    for (unsigned i = 0u; i < REGION_COUNT; ++i) regions[i].data = calloc(1u, regions[i].size);
    test_lagrange_endpoints_and_midpoint();
    test_segment_basis_and_orb();
    test_deterministic_spawning_and_fade();
    test_shock_sparks();
    test_guest_draw_additive_and_fade_gating();
    for (unsigned i = 0u; i < REGION_COUNT; ++i) free(regions[i].data);
    if (failures != 0) fprintf(stderr, "%d failure(s)\n", failures);
    return failures != 0;
}
