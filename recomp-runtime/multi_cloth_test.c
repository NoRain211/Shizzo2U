/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "live_session.h"
#include "multi_cloth_internal.h"

enum { MC_CHAIN_MAX_NODES_FOR_TEST = 1024u };

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <process.h>
#define test_pid() ((unsigned long)_getpid())
#else
#include <unistd.h>
#define test_pid() ((unsigned long)getpid())
#endif

static uint8_t g_ram[16u * 1024u * 1024u];
RecompRuntime recomp_runtime;
uint8_t *recomp_fast_ram;

/* Stubs for the lifted functions referenced by multi_cloth.c. */
static unsigned stub_base_render_calls;
/* netplay_session.cpp: a session that skips hidden draws, and whether this frame is one. */
static bool session_skips, frame_hidden;
bool recomp_live_skips_hidden_draws(void) { return session_skips; }
bool recomp_live_skip_hidden_draw(void) { return session_skips && frame_hidden; }
void sub_000587F0(void) { recomp_runtime.registers.esp += 4u; }
void sub_0005A740(void) { recomp_runtime.registers.esp += 4u; }
static void stub_base_render_task(void) { ++stub_base_render_calls; recomp_runtime.registers.esp += 4u; }

uint8_t *recomp_memory(uint32_t guest_address, size_t size)
{
    const uint32_t addr = guest_address & 0x0fffffffu;
    if ((size_t)addr + size > sizeof g_ram) {
        fprintf(stderr, "out-of-range guest read %08x (%zu)\n", guest_address, size);
        abort();
    }
    return g_ram + addr;
}

uint32_t *recomp_memory_u32_checked(uint32_t guest_address)
{
    return (uint32_t *)(void *)recomp_memory(guest_address, 4u);
}

static void put_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
}

static void put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static void put_f32(uint8_t *p, float v)
{
    uint32_t bits = 0u;
    memcpy(&bits, &v, sizeof bits);
    put_u32(p, bits);
}

static void set_identity_bones(unsigned bone_slot)
{
    const uint32_t fwd_base = 0x00875c20u + (bone_slot << 11);
    const uint32_t inv_base = 0x0087afa0u + (bone_slot << 11);
    float id[16] = {
        1, 0, 0, 0,
        0, 1, 0, 0,
        0, 0, 1, 0,
        0, 0, 0, 1,
    };
    for (unsigned b = 0u; b < 32u; ++b) {
        memcpy(recomp_memory(fwd_base + (b << 6), sizeof id), id, sizeof id);
        memcpy(recomp_memory(inv_base + (b << 6), sizeof id), id, sizeof id);
    }
}

static void set_bone_translation(unsigned bone_slot, unsigned bone, float tx, float ty, float tz)
{
    const uint32_t fwd = 0x00875c20u + (bone_slot << 11) + (bone << 6);
    const uint32_t inv = 0x0087afa0u + (bone_slot << 11) + (bone << 6);
    float *mf = (float *)recomp_memory(fwd, 64u);
    float *mi = (float *)recomp_memory(inv, 64u);
    mf[12] = tx; mf[13] = ty; mf[14] = tz;
    mi[12] = -tx; mi[13] = -ty; mi[14] = -tz;
}

static void setup_vb(unsigned phys_slot, unsigned obj_idx, uint32_t obj_addr, uint32_t vb_handle, uint32_t vb_data, uint32_t vertex_count)
{
    *recomp_memory_u32(0x00eb34a0u + (phys_slot << 9) + obj_idx * 4u) = obj_addr;
    *recomp_memory_u32(obj_addr + 0x20u) = vertex_count;
    *recomp_memory_u32(obj_addr + 0x24u) = vb_handle;
    *recomp_memory_u32(vb_handle + 4u) = vb_data;
}

static int check(int cond, const char *label)
{
    if (!cond) {
        fprintf(stderr, "FAIL: %s\n", label);
        return 0;
    }
    return 1;
}

/* Builds a 3-node triangle sheet (1 pinned top node, 2 free bottom nodes) with one collider. */
static size_t build_test_mcl(uint8_t *buf, uint8_t col_type, const float p0[3], const float p1[3],
    const float p2[3], float radius)
{
    uint8_t *w = buf;
    put_u32(w, RECOMP_MULTI_CLOTH_MAGIC); w += 4;
    put_u32(w, RECOMP_MULTI_CLOTH_VERSION); w += 4;
    put_u32(w, 1u); w += 4;
    put_u32(w, 0u); w += 4;

    /* Layer header (56 bytes). */
    w[0] = 1u; /* target_bone = head */
    w[1] = 1u; /* substeps */
    put_u16(w + 2, 0u);
    put_u32(w + 4, 3u);  /* nodes */
    put_u32(w + 8, 1u);  /* pins */
    put_u32(w + 12, 3u); /* edges */
    put_u32(w + 16, 2u); /* thread_links */
    put_u32(w + 20, 1u); /* tris */
    put_u32(w + 24, 3u); /* writes */
    put_u32(w + 28, col_type ? 1u : 0u);
    put_f32(w + 32, -0.005f); /* gravity */
    put_f32(w + 36, 0.90f);   /* damping */
    put_f32(w + 40, 0.95f);   /* stiff_struct */
    put_f32(w + 44, 0.50f);   /* stiff_shear */
    put_f32(w + 48, 0.25f);   /* stiff_bend */
    put_f32(w + 52, 0.0f);    /* wind */
    w += 56;

    /* 3 nodes: (0, 0.5, 0) pinned; (-0.1, 0.4, 0) and (0.1, 0.4, 0) free. */
    const float rest[3][3] = {{0.0f, 0.5f, 0.0f}, {-0.1f, 0.4f, 0.0f}, {0.1f, 0.4f, 0.0f}};
    for (unsigned i = 0u; i < 3u; ++i) {
        put_f32(w + 0, rest[i][0]);
        put_f32(w + 4, rest[i][1]);
        put_f32(w + 8, rest[i][2]);
        put_u32(w + 12, i == 0u ? 0u : 1u);
        w += 16;
    }
    /* 1 pin: node 0 on bone 1. */
    put_u16(w + 0, 0u); put_u16(w + 2, 1u);
    put_f32(w + 4, 0.0f); put_f32(w + 8, 0.5f); put_f32(w + 12, 0.0f);
    w += 16;

    /* 3 structural edges. */
    const float side_len = sqrtf(0.1f * 0.1f + 0.1f * 0.1f);
    put_u16(w + 0, 0u); put_u16(w + 2, 1u); put_u16(w + 4, 1u); put_u16(w + 6, 0u); put_f32(w + 8, side_len); w += 12;
    put_u16(w + 0, 0u); put_u16(w + 2, 2u); put_u16(w + 4, 1u); put_u16(w + 6, 0u); put_f32(w + 8, side_len); w += 12;
    put_u16(w + 0, 1u); put_u16(w + 2, 2u); put_u16(w + 4, 1u); put_u16(w + 6, 0u); put_f32(w + 8, 0.2f); w += 12;

    /* 2 thread links: 0->1 and 0->2. */
    put_u16(w + 0, 0u); put_u16(w + 2, 1u); put_f32(w + 4, side_len); w += 8;
    put_u16(w + 0, 0u); put_u16(w + 2, 2u); put_f32(w + 4, side_len); w += 8;

    /* 1 triangle (0, 1, 2) -> normal along +Z. */
    put_u16(w + 0, 0u); put_u16(w + 2, 1u); put_u16(w + 4, 2u); put_u16(w + 6, 0u); w += 8;

    /* 3 writes into obj 5 at offsets 0, 32, 64. */
    for (uint16_t i = 0u; i < 3u; ++i) {
        put_u16(w + 0, 5u); put_u16(w + 2, i); put_u32(w + 4, (uint32_t)i * 32u); w += 8;
    }

    if (col_type) {
        w[0] = col_type; w[1] = 1u; w[2] = 0u; w[3] = 0u;
        for (unsigned k = 0u; k < 3u; ++k) put_f32(w + 4 + k * 4, p0[k]);
        for (unsigned k = 0u; k < 3u; ++k) put_f32(w + 16 + k * 4, p1[k]);
        for (unsigned k = 0u; k < 3u; ++k) put_f32(w + 28 + k * 4, p2[k]);
        put_f32(w + 40, radius);
        w += 44;
    }
    return (size_t)(w - buf);
}

typedef struct ChainFixture {
    float stiff;
    float max_angle;
    int collider; /* 1 = capsule under the chain, thicker toward +Z */
    unsigned links;
} ChainFixture;

/* Version-2 chain: a static root on bone 1 at (0,1,0) with a dynamic chain
   along +X, and one object of four vertices on bone 1: one for each of the
   first three nodes and one halfway between the dynamic ones of these. */
static size_t build_chain_mcl(uint8_t *buf, ChainFixture f)
{
    uint8_t *w = buf;
    put_u32(w, RECOMP_MULTI_CLOTH_MAGIC); w += 4;
    put_u32(w, RECOMP_MULTI_CLOTH_CHAIN_VERSION); w += 4;
    put_u32(w, 1u); w += 4;
    put_u32(w, 0u); w += 4;
    put_u32(w, f.links + 1u); put_u32(w + 4, 0u); put_u32(w + 8, f.collider ? 1u : 0u); put_u32(w + 12, 1u);
    put_f32(w + 16, -0.002f); put_f32(w + 20, 0.9f); put_f32(w + 24, 0.5f); put_u32(w + 28, 0u);
    w += 32;
    for (unsigned i = 0u; i <= f.links; ++i) {
        put_u16(w, i == 0u ? 0xffffu : (uint16_t)(i - 1u));
        w[2] = 1u;
        w[3] = i == 0u ? 0u : 1u;
        put_f32(w + 4, 0.1f * (float)i); put_f32(w + 8, 1.0f); put_f32(w + 12, 0.0f);
        put_f32(w + 16, i == 0u ? 0.0f : 0.1f * (float)i); put_f32(w + 20, i == 0u ? 1.0f : 0.0f); put_f32(w + 24, 0.0f);
        put_f32(w + 28, f.stiff); put_f32(w + 32, f.max_angle); put_f32(w + 36, 0.0f);
        put_u32(w + 40, 1u);
        w += 44;
    }
    if (f.collider) {
        memset(w, 0, 4u);
        w[0] = 1u;
        put_f32(w + 4, 0.2f); put_f32(w + 8, 0.92f); put_f32(w + 12, -0.5f);
        put_f32(w + 16, 0.2f); put_f32(w + 20, 0.92f); put_f32(w + 24, 0.5f);
        put_f32(w + 28, 0.03f); put_f32(w + 32, 0.07f);
        memset(w + 36, 0, 12u); /* the bone's joint in the rest pose */
        w += 48;
    }
    put_u16(w, 5u); w[2] = 1u; w[3] = 0u; put_u32(w + 4, 4u); w += 8;
    for (unsigned i = 0u; i < 4u; ++i) {
        const float x = i < 3u ? 0.1f * (float)i : 0.15f;
        put_f32(w, x); put_f32(w + 4, 1.0f); put_f32(w + 8, 0.0f);
        put_f32(w + 12, 0.0f); put_f32(w + 16, 0.0f); put_f32(w + 20, 1.0f);
        put_u16(w + 24, (uint16_t)(i < 3u ? i : 1u)); put_u16(w + 26, 2u); put_u16(w + 28, 0u); put_u16(w + 30, 0u);
        w[32] = i < 3u ? 255u : 128u; w[33] = i < 3u ? 0u : 127u; w[34] = 0u; w[35] = 0u;
        w += 36;
    }
    return (size_t)(w - buf);
}

static uint32_t scene_seed;
static float scene_random(void) /* -1..1 */
{
    scene_seed = scene_seed * 1664525u + 1013904223u;
    return (float)(scene_seed >> 8) / 8388608.0f - 1.0f;
}

/* Turns and moves bones 0-7 around the cloth; the inverse is exact but for rounding. */
static void pose_bones(float nan_bone)
{
    for (unsigned b = 0u; b < 8u; ++b) {
        const float yaw = scene_random() * 3.0f, pitch = scene_random();
        const float c = cosf(yaw), s = sinf(yaw), d = cosf(pitch), e = sinf(pitch);
        const float t[3] = { scene_random() * 0.2f, 1.0f + scene_random() * 0.2f, scene_random() * 0.2f };
        float fwd[16] = { c, 0, -s, 0, s * e, d, c * e, 0, s * d, -e, c * d, 0, t[0], t[1], t[2], 1 };
        float inv[16] = { 0 };
        for (unsigned i = 0u; i < 3u; ++i) {
            for (unsigned k = 0u; k < 3u; ++k) inv[i * 4u + k] = fwd[k * 4u + i];
        }
        for (unsigned k = 0u; k < 3u; ++k) {
            inv[12u + k] = -(t[0] * inv[k] + t[1] * inv[4u + k] + t[2] * inv[8u + k]);
        }
        inv[15] = 1.0f;
        /* A bone that also scales, and one that is broken: neither may be culled wrongly. */
        for (unsigned i = 0u; b == 5u && i < 15u; ++i) {
            if (i < 12u) fwd[i] *= 2.0f;
            inv[i] *= 0.5f;
        }
        if (b == 6u) inv[13] += nan_bone;
        memcpy(recomp_memory(0x00875c20u + b * 64u, sizeof fwd), fwd, sizeof fwd);
        memcpy(recomp_memory(0x0087afa0u + b * 64u, sizeof inv), inv, sizeof inv);
    }
}

/* A sheet of 12x12 nodes among 40 colliders of every type, on bones that
   change and come back in file order. */
static size_t build_scene(uint8_t *buf, uint8_t target_bone)
{
    enum { SIDE = 12u, NODES = SIDE * SIDE, EDGES = 2u * SIDE * (SIDE - 1u), COLS = 40u };
    static const uint8_t types[4] = { MC_COLLIDER_CAPSULE, MC_COLLIDER_SPHERE, MC_COLLIDER_ELLIPSOID, MC_COLLIDER_OBB };
    uint8_t *w = buf;
    put_u32(w, RECOMP_MULTI_CLOTH_MAGIC); put_u32(w + 4, RECOMP_MULTI_CLOTH_VERSION);
    put_u32(w + 8, 1u); put_u32(w + 12, 0u); w += 16;
    memset(w, 0, 56u);
    w[0] = target_bone;
    put_u32(w + 4, NODES); put_u32(w + 12, EDGES); put_u32(w + 28, COLS);
    put_f32(w + 32, -0.004f); put_f32(w + 36, 0.88f);
    put_f32(w + 40, 0.9f); put_f32(w + 44, 0.5f); put_f32(w + 48, 0.2f);
    w += 56;
    for (unsigned i = 0u; i < NODES; ++i, w += 16) {
        put_f32(w, ((float)(i % SIDE) - 5.5f) * 0.04f); put_f32(w + 4, -(float)(i / SIDE) * 0.04f);
        put_f32(w + 8, 0.1f); put_u32(w + 12, i >= SIDE);
    }
    for (unsigned i = 0u; i < NODES; ++i) {
        const unsigned to[2] = { i % SIDE + 1u < SIDE ? i + 1u : 0u, i + SIDE < NODES ? i + SIDE : 0u };
        for (unsigned k = 0u; k < 2u; ++k) {
            if (to[k] == 0u) continue;
            put_u16(w, (uint16_t)i); put_u16(w + 2, (uint16_t)to[k]); put_u32(w + 4, 1u);
            put_f32(w + 8, 0.04f); w += 12;
        }
    }
    for (unsigned i = 0u; i < COLS; ++i, w += 44) {
        w[0] = types[i % 4u]; w[1] = (uint8_t)((i / 3u) % 8u); w[2] = w[3] = 0u;
        const bool capsule = types[i % 4u] == MC_COLLIDER_CAPSULE;
        for (unsigned k = 0u; k < 3u; ++k) {
            put_f32(w + 4 + k * 4, scene_random() * 0.15f);
            put_f32(w + 16 + k * 4, capsule ? scene_random() * 0.2f : 0.06f + scene_random() * 0.04f);
            put_f32(w + 28 + k * 4, 0.06f + scene_random() * 0.04f);
        }
        put_f32(w + 40, 0.06f + scene_random() * 0.03f);
    }
    return (size_t)(w - buf);
}

/* Culled and full collision must give the same bits, frame after frame. */
static bool culling_is_exact(void)
{
    static uint8_t scene[16384];
    static float culled[60][432], full[60][432];
    for (unsigned variant = 0u; variant < 6u; ++variant) {
        for (unsigned pass = 0u; pass < 2u; ++pass) {
            scene_seed = 7u + variant;
            if (!recomp_multi_cloth_load_bytes(0u, scene, build_scene(scene, (uint8_t)(variant % 3u)))) return false;
            mc_disable_culling_for_test(pass == 1u);
            for (unsigned f = 0u; f < 60u; ++f) {
                if (f % 3u == 0u) pose_bones(variant == 1u && f >= 30u ? NAN : 0.0f);
                recomp_multi_cloth_step_slot(0u, 0u, f == 0u);
                memcpy(pass == 0u ? culled[f] : full[f], mc_slots[0].layers[0].pos, sizeof culled[f]);
            }
        }
        mc_disable_culling_for_test(false);
        if (memcmp(culled, full, sizeof culled) != 0) return false;
    }
    return true;
}

static void render_frame(bool hidden)
{
    frame_hidden = hidden;
    recomp_runtime.registers.esp = 0x00100000u;
    *recomp_memory_u32(0x00100004u) = 0u;
    *recomp_memory_u32(0x00100008u) = 0u;
    recomp_multi_cloth_render_task_with_base(stub_base_render_task);
}
int main(void)
{
    int ok = 1;
    uint8_t mcl[1024];
    const float z3[3] = {0.0f, 0.0f, 0.0f};
    const uint32_t vb_data = 0x00100000u;

    /* 1. Reject bad magic (on a full-size fixture), out-of-range write obj/vb_offset, and bad floats. */
    {
        size_t bad_sz = build_test_mcl(mcl, 0u, z3, z3, z3, 0.0f);
        memcpy(mcl, "BAD!", 4u);
        ok &= check(!recomp_multi_cloth_load_bytes(0u, mcl, bad_sz), "reject bad magic on complete header");

        bad_sz = build_test_mcl(mcl, 0u, z3, z3, z3, 0.0f);
        put_u16(mcl + bad_sz - 24u, 128u);
        ok &= check(!recomp_multi_cloth_load_bytes(0u, mcl, bad_sz), "reject out-of-range write obj");

        bad_sz = build_test_mcl(mcl, 0u, z3, z3, z3, 0.0f);
        put_u32(mcl + bad_sz - 20u, RECOMP_XBOX_RAM_SIZE);
        ok &= check(!recomp_multi_cloth_load_bytes(0u, mcl, bad_sz), "reject out-of-range vb_offset");

        bad_sz = build_test_mcl(mcl, 0u, z3, z3, z3, 0.0f);
        put_u32(mcl + 16u + 32u, 0x7fc00000u); /* NaN gravity */
        ok &= check(!recomp_multi_cloth_load_bytes(0u, mcl, bad_sz), "reject NaN header float");

        bad_sz = build_test_mcl(mcl, 0u, z3, z3, z3, 0.0f);
        put_f32(mcl + 16u + 32u, -1e30f); /* absurd gravity that would overflow settle */
        ok &= check(!recomp_multi_cloth_load_bytes(0u, mcl, bad_sz), "reject out-of-range gravity");
    }

    /* 2. Load, initialize, follow bone translation, preserve edge lengths, write smooth +Z normal. */
    memset(g_ram, 0, sizeof g_ram);
    set_identity_bones(0u);
    set_bone_translation(0u, 1u, 0.0f, 1.0f, 0.0f);
    setup_vb(0u, 5u, 0x00110000u, 0x00110100u, vb_data, 4u);
    size_t sz = build_test_mcl(mcl, 0u, z3, z3, z3, 0.0f);
    ok &= check(recomp_multi_cloth_load_bytes(0u, mcl, sz), "load valid mcl");

    recomp_multi_cloth_step_slot(0u, 0u, true);
    float *v0 = (float *)recomp_memory(vb_data + 0u, 24u);
    float *v1 = (float *)recomp_memory(vb_data + 32u, 24u);
    ok &= check(fabsf(v0[0]) < 1e-5f && fabsf(v0[1] - 0.5f) < 1e-5f, "pin stays at rest local pos");
    ok &= check(fabsf(v0[5] - 1.0f) < 1e-4f, "normal points +Z");

    /* Move head sideways slightly and step 15 frames: cloth lags then settles without stretching. */
    set_bone_translation(0u, 1u, 0.05f, 1.0f, 0.0f);
    for (int f = 0; f < 15; ++f) recomp_multi_cloth_step_slot(0u, 0u, false);
    const float dx = v1[0] - v0[0], dy = v1[1] - v0[1], dz = v1[2] - v0[2];
    const float edge_len = sqrtf(dx * dx + dy * dy + dz * dz);
    const float want = sqrtf(0.02f);
    ok &= check(fabsf(edge_len - want) < 0.01f, "structural edge length preserved");
    ok &= check(fabsf(v0[0]) < 1e-5f && fabsf(v0[1] - 0.5f) < 1e-5f, "pin tracks moving bone");

    /* Lifting both feet during a knockdown must not push hair above its pin. */
    set_bone_translation(0u, 1u, 0.0f, 0.12f, 0.0f);
    set_bone_translation(0u, 0u, 0.0f, 0.14f, 0.0f);
    set_bone_translation(0u, 2u, 0.0f, 0.14f, 0.0f);
    set_bone_translation(0u, 3u, 0.0f, 0.8f, 0.0f);
    set_bone_translation(0u, 9u, 0.0f, 0.8f, 0.0f);
    recomp_multi_cloth_step_slot(0u, 0u, true);
    recomp_multi_cloth_step_slot(0u, 0u, false);
    ok &= check(v1[1] < v0[1], "raised feet do not lift the hair collision plane");
    set_identity_bones(0u);
    set_bone_translation(0u, 1u, 0.05f, 1.0f, 0.0f);

    /* 3. Sphere collider pushes node 1 & 2 out in Z without launching them away. */
    const float sp_c[3] = {0.0f, 0.4f, -0.05f};
    sz = build_test_mcl(mcl, 2u, sp_c, z3, z3, 0.15f);
    ok &= check(recomp_multi_cloth_load_bytes(0u, mcl, sz), "load sphere collider mcl");
    recomp_multi_cloth_step_slot(0u, 0u, true);
    const float z_after_reset = v1[2];
    recomp_multi_cloth_step_slot(0u, 0u, false);
    const float sdx = v1[0] - sp_c[0], sdy = v1[1] - sp_c[1], sdz = v1[2] - sp_c[2];
    ok &= check(sqrtf(sdx * sdx + sdy * sdy + sdz * sdz) >= 0.145f, "sphere pushes node outside radius");
    ok &= check(fabsf(v1[2] - z_after_reset) < 0.02f, "collider pushout does not bounce node away");

    /* 4. Ellipsoid collider pushes node out. */
    const float el_c[3] = {0.0f, 0.4f, -0.02f}, el_r[3] = {0.15f, 0.15f, 0.10f};
    sz = build_test_mcl(mcl, 4u, el_c, el_r, z3, 0.0f);
    ok &= check(recomp_multi_cloth_load_bytes(0u, mcl, sz), "load ellipsoid collider mcl");
    recomp_multi_cloth_step_slot(0u, 0u, true);
    recomp_multi_cloth_step_slot(0u, 0u, false);
    const float ux = (v1[0] - el_c[0]) / el_r[0], uy = (v1[1] - el_c[1]) / el_r[1], uz = (v1[2] - el_c[2]) / el_r[2];
    ok &= check(sqrtf(ux * ux + uy * uy + uz * uz) >= 0.95f, "ellipsoid pushes node outside surface");

    /* 5. OBB collider pushes node out (both Y-axis and X-axis orientations). */
    const float ob_c[3] = {0.0f, 0.4f, 0.0f}, ob_y[3] = {0.0f, 1.0f, 0.0f}, ob_h[3] = {0.15f, 0.15f, 0.05f};
    sz = build_test_mcl(mcl, 8u, ob_c, ob_y, ob_h, 0.0f);
    ok &= check(recomp_multi_cloth_load_bytes(0u, mcl, sz), "load obb collider mcl");
    recomp_multi_cloth_step_slot(0u, 0u, true);
    recomp_multi_cloth_step_slot(0u, 0u, false);
    ok &= check(fabsf(v1[2]) >= 0.045f || fabsf(v1[0]) >= 0.145f, "obb pushes node outside box");

    /* X-axis OBB: p1=(1,0,0), hx=0.12 along X, hy=0.04 along Y, hz=0.05 along Z.
       Node 1 at (-0.1, 0.4, 0) is inside X (-0.12..0.12), Y (0.36..0.44), Z (-0.05..0.05) -> pushed out. */
    const float ob_x[3] = {1.0f, 0.0f, 0.0f}, ob_hx[3] = {0.12f, 0.04f, 0.05f};
    sz = build_test_mcl(mcl, 8u, ob_c, ob_x, ob_hx, 0.0f);
    ok &= check(recomp_multi_cloth_load_bytes(0u, mcl, sz), "load x-axis obb collider mcl");
    recomp_multi_cloth_step_slot(0u, 0u, true);
    recomp_multi_cloth_step_slot(0u, 0u, false);
    ok &= check(fabsf(v1[0]) >= 0.115f || fabsf(v1[1] - 0.4f) >= 0.035f || fabsf(v1[2]) >= 0.045f,
        "x-axis obb respects hx along X");

    /* 6. Cross-strip cohesion keeps two disconnected hair strips from splitting wide apart. */
    {
        uint8_t strip_mcl[2048];
        uint8_t *w = strip_mcl;
        put_u32(w, RECOMP_MULTI_CLOTH_MAGIC); w += 4;
        put_u32(w, RECOMP_MULTI_CLOTH_VERSION); w += 4;
        put_u32(w, 1u); w += 4;
        put_u32(w, 0u); w += 4;
        w[0] = 1u; w[1] = 1u; put_u16(w + 2, 0u);
        put_u32(w + 4, 4u);  /* 2 disconnected 2-node strips: (0->1) at x=-0.005, (2->3) at x=+0.005 */
        put_u32(w + 8, 2u);  /* 2 pins: nodes 0 and 2 */
        put_u32(w + 12, 2u); /* 2 structural edges: 0-1 and 2-3 (no cross edge in file) */
        put_u32(w + 16, 2u); /* 2 thread links */
        put_u32(w + 20, 0u);
        put_u32(w + 24, 4u);
        put_u32(w + 28, 1u); /* sphere pushing only strip 0 (+X side untouched) */
        put_f32(w + 32, -0.003f); put_f32(w + 36, 0.88f);
        put_f32(w + 40, 0.95f); put_f32(w + 44, 0.50f); put_f32(w + 48, 0.20f); put_f32(w + 52, 0.0f);
        w += 56;
        const float pts[4][3] = {
            {-0.005f, 0.5f, 0.0f}, {-0.005f, 0.3f, 0.0f},
            { 0.005f, 0.5f, 0.0f}, { 0.005f, 0.3f, 0.0f},
        };
        for (unsigned i = 0u; i < 4u; ++i) {
            put_f32(w + 0, pts[i][0]); put_f32(w + 4, pts[i][1]); put_f32(w + 8, pts[i][2]);
            put_u32(w + 12, (i == 0u || i == 2u) ? 0u : 1u);
            w += 16;
        }
        put_u16(w + 0, 0u); put_u16(w + 2, 1u); put_f32(w + 4, -0.005f); put_f32(w + 8, 0.5f); put_f32(w + 12, 0.0f); w += 16;
        put_u16(w + 0, 2u); put_u16(w + 2, 1u); put_f32(w + 4,  0.005f); put_f32(w + 8, 0.5f); put_f32(w + 12, 0.0f); w += 16;
        put_u16(w + 0, 0u); put_u16(w + 2, 1u); put_u16(w + 4, 1u); put_u16(w + 6, 0u); put_f32(w + 8, 0.2f); w += 12;
        put_u16(w + 0, 2u); put_u16(w + 2, 3u); put_u16(w + 4, 1u); put_u16(w + 6, 0u); put_f32(w + 8, 0.2f); w += 12;
        put_u16(w + 0, 0u); put_u16(w + 2, 1u); put_f32(w + 4, 0.2f); w += 8;
        put_u16(w + 0, 2u); put_u16(w + 2, 3u); put_f32(w + 4, 0.2f); w += 8;
        for (uint16_t i = 0u; i < 4u; ++i) {
            put_u16(w + 0, 5u); put_u16(w + 2, i); put_u32(w + 4, (uint32_t)i * 32u); w += 8;
        }
        /* Sphere at (-0.06, 0.3, -0.04) r=0.09 pushes strip 0 (+Z/-X) while strip 1 starts outside. */
        w[0] = 2u; w[1] = 1u; w[2] = 0u; w[3] = 0u;
        put_f32(w + 4, -0.06f); put_f32(w + 8, 0.3f); put_f32(w + 12, -0.04f);
        for (unsigned k = 0u; k < 6u; ++k) put_f32(w + 16 + k * 4, 0.0f);
        put_f32(w + 40, 0.09f);
        w += 44;
        ok &= check(recomp_multi_cloth_load_bytes(0u, strip_mcl, (size_t)(w - strip_mcl)), "load two-strip hair mcl");
        recomp_multi_cloth_step_slot(0u, 0u, true);
        for (int f = 0; f < 10; ++f) recomp_multi_cloth_step_slot(0u, 0u, false);
        float *s1 = (float *)recomp_memory(vb_data + 32u, 24u);
        float *s3 = (float *)recomp_memory(vb_data + 96u, 24u);
        const float gap = sqrtf((s3[0] - s1[0]) * (s3[0] - s1[0]) +
            (s3[1] - s1[1]) * (s3[1] - s1[1]) + (s3[2] - s1[2]) * (s3[2] - s1[2]));
        ok &= check(gap < 0.03f, "cross-strip cohesion keeps adjacent hair strips together");
    }

    /* 7. Test both the center seam and longer layers on the same side of the head. */
    for (unsigned side = 0; side < 2; ++side) {
        const float offset = side ? 0.06f : 0.0f;
        const float length = side ? 0.25f : 0.1f;
        uint8_t cl_mcl[1024];
        uint8_t *w = cl_mcl;
        put_u32(w, RECOMP_MULTI_CLOTH_MAGIC); w += 4;
        put_u32(w, RECOMP_MULTI_CLOTH_VERSION); w += 4;
        put_u32(w, 2u); w += 4; /* 2 bone-1 hair layers */
        put_u32(w, 0u); w += 4;
        for (unsigned li = 0u; li < 2u; ++li) {
            const float x = offset + (li == 0u ? -0.004f : 0.004f);
            w[0] = 1u; w[1] = 1u; put_u16(w + 2, 0u);
            put_u32(w + 4, 2u);
            put_u32(w + 8, 1u);
            put_u32(w + 12, 1u);
            put_u32(w + 16, 1u);
            put_u32(w + 20, 0u);
            put_u32(w + 24, 2u);
            put_u32(w + 28, li == 0u ? 1u : 0u); /* sphere pushes only layer 0 */
            put_f32(w + 32, -0.003f); put_f32(w + 36, 0.88f);
            put_f32(w + 40, 0.95f); put_f32(w + 44, 0.50f); put_f32(w + 48, 0.20f); put_f32(w + 52, 0.0f);
            w += 56;
            put_f32(w + 0, x); put_f32(w + 4, 0.4f + length); put_f32(w + 8, 0.0f); put_u32(w + 12, 0u); w += 16;
            put_f32(w + 0, x); put_f32(w + 4, 0.4f); put_f32(w + 8, 0.0f); put_u32(w + 12, 1u); w += 16;
            put_u16(w + 0, 0u); put_u16(w + 2, 1u); put_f32(w + 4, x); put_f32(w + 8, 0.4f + length); put_f32(w + 12, 0.0f); w += 16;
            put_u16(w + 0, 0u); put_u16(w + 2, 1u); put_u16(w + 4, 1u); put_u16(w + 6, 0u); put_f32(w + 8, length); w += 12;
            put_u16(w + 0, 0u); put_u16(w + 2, 1u); put_f32(w + 4, length); w += 8;
            put_u16(w + 0, 5u); put_u16(w + 2, 0u); put_u32(w + 4, (li * 2u + 0u) * 32u); w += 8;
            put_u16(w + 0, 5u); put_u16(w + 2, 1u); put_u32(w + 4, (li * 2u + 1u) * 32u); w += 8;
            if (li == 0u) {
                w[0] = 2u; w[1] = 1u; w[2] = 0u; w[3] = 0u;
                put_f32(w + 4, offset + 0.03f); put_f32(w + 8, 0.4f); put_f32(w + 12, 0.0f);
                for (unsigned k = 0u; k < 6u; ++k) put_f32(w + 16 + k * 4, 0.0f);
                put_f32(w + 40, 0.06f); /* pushes layer 0 free node to x=offset-0.03 */
                w += 44;
            }
        }
        ok &= check(recomp_multi_cloth_load_bytes(0u, cl_mcl, (size_t)(w - cl_mcl)), "load 2-layer hair mcl");
        recomp_multi_cloth_step_slot(0u, 0u, true);
        for (int f = 0; f < 10; ++f) recomp_multi_cloth_step_slot(0u, 0u, false);
        float *l0 = (float *)recomp_memory(vb_data + 32u, 24u);
        float *l1 = (float *)recomp_memory(vb_data + 96u, 24u);
        ok &= check(l1[0] < offset - 0.002f && fabsf(l1[0] - l0[0]) < 0.025f, "cross-layer stitching pulls partner hair layer");
    }

    /* 8. note_cat + physics_init_hook (0x587f0) loads companion .mcl, clears overlaps, and respects VB extent. */
    {
        char cat_path[1024], mcl_path[1024];
        const char *tmp = getenv("TEMP");
        if (tmp == NULL || tmp[0] == '\0') tmp = getenv("TMP");
#ifdef _WIN32
        if (tmp == NULL || tmp[0] == '\0') tmp = ".";
#else
        if (tmp == NULL || tmp[0] == '\0') tmp = "/tmp";
#endif
        const unsigned long pid = test_pid();
        const int n_cat = snprintf(cat_path, sizeof cat_path, "%s/recomp_mc_hook_test_%lu.CAT", tmp, pid);
        const int n_mcl = snprintf(mcl_path, sizeof mcl_path, "%s/recomp_mc_hook_test_%lu.mcl", tmp, pid);
        ok &= check(n_cat > 0 && (size_t)n_cat < sizeof cat_path && n_mcl > 0 && (size_t)n_mcl < sizeof mcl_path,
            "temp fixture paths fit without truncation");
        size_t fsz = build_test_mcl(mcl, 0u, z3, z3, z3, 0.0f);
        FILE *f = fopen(mcl_path, "wb");
        ok &= check(f != NULL && fwrite(mcl, 1u, fsz, f) == fsz, "write temp mcl");
        if (f != NULL) fclose(f);

        recomp_multi_cloth_reset();
        recomp_multi_cloth_note_cat(0x00200000u, 0x1000u, "ignored.xpr");
        recomp_multi_cloth_note_cat(0xffffff00u, 0x0200u, cat_path); /* uint32 wrap rejected */
        recomp_multi_cloth_note_cat(0x00200000u, 0x1000u, cat_path);
        /* An overlapping non-CAT read at +0x0800 invalidates the earlier CAT record. */
        recomp_multi_cloth_note_cat(0x00200800u, 0x1000u, "overwrite.xpr");
        const uint32_t stack = 0x00020000u;
        recomp_runtime.registers.esp = stack;
        put_u32(g_ram + stack + 4u, 0u);
        put_u32(g_ram + stack + 8u, 0x00200100u);
        recomp_multi_cloth_lookup_manual(0x000587f0u)();
        memset(g_ram + vb_data, 0, 96u);
        recomp_runtime.registers.esp = stack;
        put_u32(g_ram + stack + 4u, 0u);
        put_u32(g_ram + stack + 8u, 0u);
        recomp_multi_cloth_lookup_manual(0x0005a740u)();
        float *v0 = (float *)recomp_memory(vb_data, 24u);
        ok &= check(fabsf(v0[1]) < 1e-6f, "overlapping read invalidates earlier CAT record");

        recomp_multi_cloth_note_cat(0x00200000u, 0x1000u, cat_path);
        recomp_runtime.registers.esp = stack;
        put_u32(g_ram + stack + 4u, 0u);          /* slot 0 */
        put_u32(g_ram + stack + 8u, 0x00200100u); /* phys_table inside noted .cat range */
        recomp_multi_cloth_lookup_manual(0x000587f0u)();

        /* Limit VB to 1 vertex (32 bytes): vertex 0 writes, vertex 1 at +32 must NOT overwrite canary. */
        setup_vb(0u, 5u, 0x00110000u, 0x00110100u, vb_data, 1u);
        memset(g_ram + vb_data, 0, 96u);
        const uint32_t canary = 0x5a5a5a5au;
        put_u32(g_ram + vb_data + 32u, canary);
        recomp_runtime.registers.esp = stack;
        put_u32(g_ram + stack + 4u, 0u);
        put_u32(g_ram + stack + 8u, 0u);
        recomp_multi_cloth_lookup_manual(0x0005a740u)();
        ok &= check(fabsf(v0[1] - 0.5f) < 1e-4f, "note_cat + 0x587f0/0x5a740 loads and steps sidecar mcl");
        ok &= check(*recomp_memory_u32(vb_data + 32u) == canary, "out-of-VB-extent write skipped");
        setup_vb(0u, 5u, 0x00110000u, 0x00110100u, vb_data, 4u);

        /* Clearing the noted .cat causes the next physics_init to unload the slot. */
        recomp_multi_cloth_note_cat(0x00200000u, 0u, NULL);
        recomp_runtime.registers.esp = stack;
        put_u32(g_ram + stack + 4u, 0u);
        put_u32(g_ram + stack + 8u, 0x00200100u);
        recomp_multi_cloth_lookup_manual(0x000587f0u)();
        memset(g_ram + vb_data, 0, 24u);
        recomp_runtime.registers.esp = stack;
        put_u32(g_ram + stack + 4u, 0u);
        put_u32(g_ram + stack + 8u, 0u);
        recomp_multi_cloth_lookup_manual(0x0005a740u)();
        ok &= check(fabsf(v0[1]) < 1e-6f, "clearing note_cat unloads sidecar on next physics init");
        remove(mcl_path);
    }

    /* 9. Online render chaining + rollback snapshot save/restore/equal/restorable determinism. */
    {
        recomp_multi_cloth_reset();
        const size_t st_size = recomp_multi_cloth_state_size();
        void *st0 = calloc(1u, st_size);
        void *st1 = calloc(1u, st_size);
        void *st2 = calloc(1u, st_size);
        ok &= check(st0 != NULL && st1 != NULL && st2 != NULL, "alloc rollback snapshot buffers");
        if (st0 != NULL && st1 != NULL && st2 != NULL) {
            /* Empty-slot snapshot allocates nothing and restores cleanly. */
            recomp_multi_cloth_state_save(st0);
            recomp_multi_cloth_state_save(st1);
            ok &= check(recomp_multi_cloth_state_restorable(st0, st_size), "empty state restorable");
            ok &= check(recomp_multi_cloth_state_equal(st0, st1, st_size), "empty states equal");
            recomp_multi_cloth_state_restore(st0);
            recomp_multi_cloth_state_release(st0);
            recomp_multi_cloth_state_release(st1);

            /* Load a slot, save BEFORE the first step (initialized == false), step so
               initialized becomes true, then restore and verify initialized rewound to false. */
            size_t fsz = build_test_mcl(mcl, 0u, z3, z3, z3, 0.0f);
            ok &= check(recomp_multi_cloth_load_bytes(0u, mcl, fsz), "load slot for rollback test");
            set_identity_bones(0u);
            recomp_multi_cloth_state_save(st0);
            recomp_multi_cloth_step_slot(0u, 0u, false);
            recomp_multi_cloth_state_save(st1);
            ok &= check(!recomp_multi_cloth_state_equal(st0, st1, st_size), "first step sets initialized");
            recomp_multi_cloth_state_restore(st0);
            recomp_multi_cloth_state_save(st2);
            ok &= check(recomp_multi_cloth_state_equal(st0, st2, st_size), "restore clears initialized flag");
            /* Stepping with force_reset=false after restoring uninitialized must give a forced reset's pose.
               Node 1 hangs free; node 0 is pinned and never moves. */
            recomp_multi_cloth_step_slot(0u, 0u, false);
            const float restored_y = ((float *)recomp_memory(vb_data, 64u))[9];
            recomp_multi_cloth_step_slot(0u, 0u, true);
            ok &= check(restored_y == ((float *)recomp_memory(vb_data, 64u))[9],
                "uninitialized restore resets to rest pose on next step");

            /* Chained render_task_with_base runs base hook AND steps multi-cloth. */
            stub_base_render_calls = 0u;
            memset(g_ram + vb_data, 0, 96u);
            const uint32_t stack = 0x00020000u;
            recomp_runtime.registers.esp = stack;
            put_u32(g_ram + stack + 4u, 0u);
            put_u32(g_ram + stack + 8u, 0u);
            recomp_multi_cloth_render_task_with_base(stub_base_render_task);
            ok &= check(stub_base_render_calls == 1u && fabsf(((float *)recomp_memory(vb_data, 24u))[1] - 0.5f) < 1e-4f,
                "render_task_with_base chains base hook and steps cloth");

            recomp_multi_cloth_state_save(st0);
            for (int f = 0; f < 5; ++f) recomp_multi_cloth_step_slot(0u, 0u, false);
            recomp_multi_cloth_state_save(st1);
            uint8_t vb_ref[64];
            memcpy(vb_ref, recomp_memory(vb_data, 64u), sizeof vb_ref);
            ok &= check(!recomp_multi_cloth_state_equal(st0, st1, st_size), "advancing cloth changes snapshot state");

            /* Rewind to st0 and replay the same 5 frames: must match st1 and vb_ref bit-for-bit. */
            ok &= check(recomp_multi_cloth_state_restorable(st0, st_size), "active state restorable before reload");
            recomp_multi_cloth_state_restore(st0);
            for (int f = 0; f < 5; ++f) recomp_multi_cloth_step_slot(0u, 0u, false);
            recomp_multi_cloth_state_save(st2);
            ok &= check(recomp_multi_cloth_state_equal(st1, st2, st_size), "replayed cloth state equals original bit-for-bit");
            ok &= check(memcmp(vb_ref, recomp_memory(vb_data, 64u), sizeof vb_ref) == 0,
                "replayed cloth VB output equals original bit-for-bit");

            /* Reloading a slot or noting a new .cat invalidates earlier snapshots' restorable check. */
            ok &= check(recomp_multi_cloth_load_bytes(0u, mcl, fsz), "reload slot bumps generation");
            ok &= check(!recomp_multi_cloth_state_restorable(st0, st_size), "slot reload invalidates old snapshot");
            recomp_multi_cloth_state_release(st0);
            recomp_multi_cloth_state_save(st0);
            ok &= check(recomp_multi_cloth_state_restorable(st0, st_size), "fresh snapshot restorable after reload");
            recomp_multi_cloth_note_cat(0x00210000u, 0x1000u, NULL);
            recomp_multi_cloth_note_cat(0x00210000u, 0u, NULL);
            recomp_multi_cloth_note_cat(0x00210000u, 0x1000u, "stock.xpr");
            ok &= check(recomp_multi_cloth_state_restorable(st0, st_size), "unrelated reads preserve snapshot");
            recomp_multi_cloth_note_cat(0x00210000u, 0x1000u, "extra.cat");
            ok &= check(!recomp_multi_cloth_state_restorable(st0, st_size), "adding cat invalidates snapshot");
            recomp_multi_cloth_state_save(st0);
            ok &= check(recomp_multi_cloth_state_restorable(st0, st_size), "repeated save replaces snapshot");
            recomp_multi_cloth_state_save(st0);
            ok &= check(recomp_multi_cloth_state_restorable(st0, st_size), "repeated save into same block stays restorable");
            recomp_multi_cloth_note_cat(0x00210800u, 0u, NULL);
            ok &= check(!recomp_multi_cloth_state_restorable(st0, st_size), "clearing cat invalidates snapshot");

            recomp_multi_cloth_state_release(st0);
            recomp_multi_cloth_state_release(st1);
            recomp_multi_cloth_state_release(st2);
        }
        free(st0); free(st1); free(st2);

        /* Negative sphere/capsule radii must be rejected on load. */
        size_t neg_s = build_test_mcl(mcl, 2u, z3, z3, z3, -0.15f);
        ok &= check(!recomp_multi_cloth_load_bytes(0u, mcl, neg_s), "reject negative sphere radius");
        size_t neg_c = build_test_mcl(mcl, 1u, z3, z3, z3, -0.05f);
        ok &= check(!recomp_multi_cloth_load_bytes(0u, mcl, neg_c), "reject negative capsule radius");
    }

    /* 10. Order-independent crown guidance on a 35-edge tip-to-root chain (35 mm < 85 mm radius),
           and aggregate collider work cap rejects adversarial node*collider counts. */
    {
        set_identity_bones(0u);
        uint8_t chain_buf[8192];
        float tip_y[3] = { 0.0f, 0.0f, 0.0f }; /* 0=reversed 1mm, 1=forward 1mm, 2=reversed 10mm (outside crown) */
        const float edge_lens[3] = { 0.0005f, 0.0005f, 0.002f };
        for (int mode = 0; mode < 3; ++mode) {
            size_t pos = 0u;
            put_u32(chain_buf + pos, 0x304c434du); pos += 4u;
            put_u32(chain_buf + pos, 1u); pos += 4u;
            put_u32(chain_buf + pos, 1u); pos += 4u;
            put_u32(chain_buf + pos, 0u); pos += 4u;
            const uint32_t nn = 36u, ne = 35u;
            const float elen = edge_lens[mode];
            chain_buf[pos + 0u] = 0u; /* non-hair (30 mm crown radius, allows st_struct = 0 to isolate crown guidance) */
            chain_buf[pos + 1u] = 2u; chain_buf[pos + 2u] = 0u; chain_buf[pos + 3u] = 0u;
            put_u32(chain_buf + pos + 4u, nn);
            put_u32(chain_buf + pos + 8u, 1u);  /* pin_count */
            put_u32(chain_buf + pos + 12u, ne); /* edge_count */
            put_u32(chain_buf + pos + 16u, 0u);
            put_u32(chain_buf + pos + 20u, 0u);
            put_u32(chain_buf + pos + 24u, 1u); /* write_count (tip node) */
            put_u32(chain_buf + pos + 28u, 0u);
            put_f32(chain_buf + pos + 32u, -0.02f); /* downward gravity */
            put_f32(chain_buf + pos + 36u, 0.9f);
            put_f32(chain_buf + pos + 40u, 0.0f);
            put_f32(chain_buf + pos + 44u, 0.0f);
            put_f32(chain_buf + pos + 48u, 0.0f);
            put_f32(chain_buf + pos + 52u, 0.0f);
            pos += 56u;
            for (uint32_t i = 0u; i < nn; ++i) {
                put_f32(chain_buf + pos + 0u, (float)i * elen);
                put_f32(chain_buf + pos + 4u, 0.5f);
                put_f32(chain_buf + pos + 8u, 0.0f);
                put_u32(chain_buf + pos + 12u, i == 0u ? 0u : 1u);
                pos += 16u;
            }
            put_u16(chain_buf + pos + 0u, 0u); put_u16(chain_buf + pos + 2u, 1u);
            put_f32(chain_buf + pos + 4u, 0.0f); put_f32(chain_buf + pos + 8u, 0.5f); put_f32(chain_buf + pos + 12u, 0.0f);
            pos += 16u;
            for (uint32_t step = 0u; step < ne; ++step) {
                const uint32_t i = (mode == 1) ? (step + 1u) : (ne - step);
                put_u16(chain_buf + pos + 0u, (uint16_t)(i - 1u));
                put_u16(chain_buf + pos + 2u, (uint16_t)i);
                put_u16(chain_buf + pos + 4u, 1u);
                put_u16(chain_buf + pos + 6u, 0u);
                put_f32(chain_buf + pos + 8u, elen);
                pos += 12u;
            }
            put_u16(chain_buf + pos + 0u, 5u);
            put_u16(chain_buf + pos + 2u, (uint16_t)(nn - 1u));
            put_u32(chain_buf + pos + 4u, 0u);
            pos += 8u;

            ok &= check(recomp_multi_cloth_load_bytes(0u, chain_buf, pos), "load 35-edge hair chain");
            recomp_multi_cloth_step_slot(0u, 0u, true);
            recomp_multi_cloth_step_slot(0u, 0u, false);
            tip_y[mode] = ((const float *)recomp_memory(vb_data, 24u))[1];
        }
        ok &= check(fabsf(tip_y[0] - tip_y[1]) < 1e-6f, "35-edge crown guidance is edge-order independent");
        ok &= check(tip_y[0] > tip_y[2] + 1e-4f, "35-edge tip-to-root chain receives crown guidance");

        /* Aggregate collider work cap: 1 layer of 1500*100 = 150,000 loads,
           while 2 layers totaling 300,000 > 250,000 are rejected. */
        const uint32_t layer_n = 1500u, layer_c = 100u;
        const size_t one_layer_sz = 56u + (size_t)layer_n * 16u + (size_t)layer_c * 44u;
        uint8_t *cap_buf = (uint8_t *)calloc(1u, 16u + 2u * one_layer_sz);
        ok &= check(cap_buf != NULL, "alloc collider cap fixture");
        if (cap_buf != NULL) {
            size_t cp = 0u;
            put_u32(cap_buf + cp, 0x304c434du); cp += 4u;
            put_u32(cap_buf + cp, 1u); cp += 4u;
            put_u32(cap_buf + cp, 1u); cp += 4u;
            put_u32(cap_buf + cp, 0u); cp += 4u;
            for (unsigned li = 0u; li < 2u; ++li) {
                cap_buf[cp + 0u] = 1u;
                put_u32(cap_buf + cp + 4u, layer_n);
                put_u32(cap_buf + cp + 28u, layer_c);
                cp += 56u;
                for (uint32_t i = 0u; i < layer_n; ++i, cp += 16u) put_u32(cap_buf + cp + 12u, 1u);
                for (uint32_t i = 0u; i < layer_c; ++i, cp += 44u) { cap_buf[cp] = 2u; cap_buf[cp + 1u] = 1u; }
            }
            ok &= check(recomp_multi_cloth_load_bytes(0u, cap_buf, 16u + one_layer_sz),
                "single 150k collider layer fits aggregate slot budget");
            put_u32(cap_buf + 8u, 2u);
            ok &= check(!recomp_multi_cloth_load_bytes(0u, cap_buf, 16u + 2u * one_layer_sz),
                "two 150k collider layers exceed 250k aggregate slot budget");
            free(cap_buf);
        }

        /* Misaligned vb_offset (not on 32-byte vertex record boundary) rejected at load.
           build_test_mcl layout: 16 hdr + 56 layer + 3*16 nodes + 16 pin + 3*12 edges + 2*8 links + 8 tri = 196;
           write 0's vb_offset sits at +4 (byte 200). */
        const size_t write0_vb_offset = 16u + 56u + 3u * 16u + 16u + 3u * 12u + 2u * 8u + 8u + 4u;
        size_t mis_sz = build_test_mcl(mcl, 0u, z3, z3, z3, 0.0f);
        ok &= check(recomp_multi_cloth_load_bytes(0u, mcl, mis_sz),
            "control fixture loads before vb_offset patch");
        put_u32(mcl + write0_vb_offset, 32u);
        ok &= check(recomp_multi_cloth_load_bytes(0u, mcl, mis_sz),
            "aligned vb_offset=32 accepted");
        put_u32(mcl + write0_vb_offset, 4u);
        ok &= check(!recomp_multi_cloth_load_bytes(0u, mcl, mis_sz),
            "misaligned vb_offset=4 rejected");

        /* Aggregate structural edge budget: 2 layers x 40,000 edges = 80,000 > 65,536 rejected. */
        const uint32_t en = 40000u;
        const size_t el_sz = 56u + 2u * 16u + (size_t)en * 12u;
        uint8_t *edge_buf = (uint8_t *)calloc(1u, 16u + 2u * el_sz);
        ok &= check(edge_buf != NULL, "alloc edge cap fixture");
        if (edge_buf != NULL) {
            size_t ep = 0u;
            put_u32(edge_buf + ep, 0x304c434du); ep += 4u;
            put_u32(edge_buf + ep, 1u); ep += 4u;
            put_u32(edge_buf + ep, 2u); ep += 4u;
            put_u32(edge_buf + ep, 0u); ep += 4u;
            for (unsigned li = 0u; li < 2u; ++li) {
                edge_buf[ep + 0u] = 2u;
                put_u32(edge_buf + ep + 4u, 2u);
                put_u32(edge_buf + ep + 12u, en);
                ep += 56u;
                put_u32(edge_buf + ep + 12u, 0u); ep += 16u;
                put_u32(edge_buf + ep + 12u, 1u); ep += 16u;
                for (uint32_t e = 0u; e < en; ++e, ep += 12u) {
                    put_u16(edge_buf + ep + 0u, 0u);
                    put_u16(edge_buf + ep + 2u, 1u);
                    put_f32(edge_buf + ep + 8u, 0.1f);
                }
            }
            ok &= check(!recomp_multi_cloth_load_bytes(0u, edge_buf, 16u + 2u * el_sz),
                "80k aggregate edges exceed 65536 slot budget");
            free(edge_buf);
        }

        /* Two connected hair layers fit on their own. Optional links must not
           reject them when either the pair scan or the edge budget runs out. */
        for (unsigned trial = 0u; trial < 2u; ++trial) {
            const uint32_t nodes = trial == 0u ? 2048u : 2u;
            const uint32_t edges = trial == 0u ? nodes - 1u : 32768u;
            const size_t layer_size = 56u + nodes * 16u + edges * 12u;
            const size_t size = 16u + 2u * layer_size;
            uint8_t *hair = (uint8_t *)calloc(1u, size);
            ok &= check(hair != NULL, "alloc hair link fixture");
            if (hair == NULL) continue;
            put_u32(hair, RECOMP_MULTI_CLOTH_MAGIC);
            put_u32(hair + 4u, RECOMP_MULTI_CLOTH_VERSION);
            put_u32(hair + 8u, 2u);
            for (unsigned li = 0u; li < 2u; ++li) {
                uint8_t *layer = hair + 16u + li * layer_size;
                layer[0] = 1u;
                put_u32(layer + 4u, nodes);
                put_u32(layer + 12u, edges);
                for (uint32_t i = 1u; i < nodes; ++i) put_u32(layer + 56u + i * 16u + 12u, 1u);
                uint8_t *edge = layer + 56u + nodes * 16u;
                for (uint32_t i = 0u; i < edges; ++i, edge += 12u) {
                    put_u16(edge + 2u, (uint16_t)(1u + i % (nodes - 1u)));
                    put_f32(edge + 8u, 0.2f);
                }
            }
            ok &= check(recomp_multi_cloth_load_bytes(0u, hair, size),
                trial == 0u ? "hair survives link scan limit" : "hair survives link edge limit");
            free(hair);
        }

        /* Strip-cohesion search exceeding 4M pair checks fails load instead of silently dropping links. */
        const uint32_t cn = 2048u;
        const size_t coh_sz = 16u + 56u + (size_t)cn * 16u;
        uint8_t *coh_buf = (uint8_t *)calloc(1u, coh_sz);
        ok &= check(coh_buf != NULL, "alloc cohesion cap fixture");
        if (coh_buf != NULL) {
            put_u32(coh_buf + 0u, 0x304c434du);
            put_u32(coh_buf + 4u, 1u);
            put_u32(coh_buf + 8u, 1u);
            coh_buf[16u + 0u] = 1u; /* bone 1 hair layer with 2048 free disconnected components */
            put_u32(coh_buf + 16u + 4u, cn);
            for (uint32_t i = 0u; i < cn; ++i) put_u32(coh_buf + 72u + (size_t)i * 16u + 12u, 1u);
            ok &= check(!recomp_multi_cloth_load_bytes(0u, coh_buf, coh_sz),
                "cohesion search budget exhaustion fails load cleanly");
            free(coh_buf);
        }
    }

    /* 11. Pelvis skirt (target_bone == 2) collider margin and outward anti-tunneling. */
    {
        set_identity_bones(0u);
        uint8_t sk_mcl[1024];
        uint8_t *w = sk_mcl;
        put_u32(w, RECOMP_MULTI_CLOTH_MAGIC); w += 4;
        put_u32(w, RECOMP_MULTI_CLOTH_VERSION); w += 4;
        put_u32(w, 1u); w += 4;
        put_u32(w, 0u); w += 4;
        w[0] = 2u; w[1] = 2u; put_u16(w + 2, 0u);
        put_u32(w + 4, 2u);  /* pin 0 at waist (0, 0.10, 0.09), free 1 at front hem (0, -0.25, 0.115) */
        put_u32(w + 8, 1u);  /* pin_count */
        put_u32(w + 12, 1u); /* edge_count */
        put_u32(w + 16, 1u); /* thread_link_count */
        put_u32(w + 20, 0u);
        put_u32(w + 24, 2u); /* write_count */
        put_u32(w + 28, 1u); /* 1 thigh ellipsoid on bone 6 */
        put_f32(w + 32, -0.004f); put_f32(w + 36, 0.88f);
        put_f32(w + 40, 0.95f); put_f32(w + 44, 0.50f); put_f32(w + 48, 0.20f); put_f32(w + 52, 0.0f);
        w += 56;
        put_f32(w + 0, 0.0f); put_f32(w + 4, 0.10f); put_f32(w + 8, 0.09f); put_u32(w + 12, 0u); w += 16;
        put_f32(w + 0, 0.0f); put_f32(w + 4, -0.25f); put_f32(w + 8, 0.115f); put_u32(w + 12, 1u); w += 16;
        put_u16(w + 0, 0u); put_u16(w + 2, 2u); put_f32(w + 4, 0.0f); put_f32(w + 8, 0.10f); put_f32(w + 12, 0.09f); w += 16;
        put_u16(w + 0, 0u); put_u16(w + 2, 1u); put_u16(w + 4, 1u); put_u16(w + 6, 0u); put_f32(w + 8, 0.351f); w += 12;
        put_u16(w + 0, 0u); put_u16(w + 2, 1u); put_f32(w + 4, 0.351f); w += 8;
        put_u16(w + 0, 5u); put_u16(w + 2, 0u); put_u32(w + 4, 0u); w += 8;
        put_u16(w + 0, 5u); put_u16(w + 2, 1u); put_u32(w + 4, 32u); w += 8;
        /* Bone-6 thigh ellipsoid centered at (0, -0.25, 0.01) with radii (0.09, 0.16, 0.10). */
        w[0] = 4u; w[1] = 6u; w[2] = 0u; w[3] = 0u;
        put_f32(w + 4, 0.0f); put_f32(w + 8, -0.25f); put_f32(w + 12, 0.01f);
        put_f32(w + 16, 0.09f); put_f32(w + 20, 0.16f); put_f32(w + 24, 0.10f);
        put_f32(w + 28, 0.0f); put_f32(w + 32, 0.0f); put_f32(w + 36, 0.0f);
        put_f32(w + 40, 0.0f);
        w += 44;

        ok &= check(recomp_multi_cloth_load_bytes(0u, sk_mcl, (size_t)(w - sk_mcl)), "load pelvis skirt mcl");
        recomp_multi_cloth_step_slot(0u, 0u, true);
        float *sv1 = (float *)recomp_memory(vb_data + 32u, 24u);
        /* Effective Z surface = 0.01 + 0.10 + 0.012 margin = 0.122. */
        ok &= check(sv1[2] >= 0.120f, "pelvis skirt applies leg collider thickness margin");

        /* Jump bone 6 forward by +0.16m in one frame so the front skirt node falls behind the thigh center (z_local < 0):
           outward anti-tunneling must eject it in front of the thigh (+Z) instead of trapping it behind (-Z). */
        float *b6_fwd = (float *)recomp_memory(0x00875c20u + 6u * 64u, 64u);
        float *b6_inv = (float *)recomp_memory(0x0087afa0u + 6u * 64u, 64u);
        b6_fwd[14] = 0.16f;
        b6_inv[14] = -0.16f;
        recomp_multi_cloth_step_slot(0u, 0u, false);
        ok &= check(sv1[2] > 0.25f, "front skirt node pops in front of fast-advancing thigh collider");
    }

    /* 12. Invalid guest object/VB pointers are skipped instead of wrapping or aborting. */
    {
        recomp_multi_cloth_reset();
        set_identity_bones(0u);
        set_bone_translation(0u, 1u, 0.0f, 1.0f, 0.0f);
        const uint32_t obj_addr = 0x00110000u;
        const uint32_t vb_handle_addr = 0x00110100u;
        size_t fsz = build_test_mcl(mcl, 0u, z3, z3, z3, 0.0f);
        ok &= check(recomp_multi_cloth_load_bytes(0u, mcl, fsz), "load fixture for guest pointer checks");
        uint8_t canary[96];
        memset(canary, 0xa5, sizeof canary);

        const struct { uint32_t ptr; const char *label; } bad_obj_ptrs[] = {
            { 0xfffffff0u, "wrapped obj_ptr skipped" },
            { 0x90000000u, "non-RAM-window obj_ptr skipped" },
            { 0x00110001u, "misaligned obj_ptr skipped" },
            { RECOMP_XBOX_PHYSICAL_ALIAS + RECOMP_XBOX_RAM_SIZE - 8u, "overflowing obj_ptr skipped" },
        };
        for (unsigned i = 0u; i < sizeof bad_obj_ptrs / sizeof bad_obj_ptrs[0]; ++i) {
            setup_vb(0u, 5u, obj_addr, vb_handle_addr, vb_data, 4u);
            /* Readable stale fields the bad pointers would reach through 32-bit wrapping or the test alias mask. */
            put_u32(recomp_memory(0x10u, 4u), 1u);
            put_u32(recomp_memory(0x14u, 4u), vb_handle_addr);
            put_u32(recomp_memory(0x20u, 4u), 1u);
            put_u32(recomp_memory(0x24u, 4u), vb_handle_addr);
            put_u32(recomp_memory(obj_addr + 0x21u, 4u), 1u);
            put_u32(recomp_memory(obj_addr + 0x25u, 4u), vb_handle_addr);
            *recomp_memory_u32(0x00eb34a0u + 5u * 4u) = bad_obj_ptrs[i].ptr;
            memcpy(recomp_memory(vb_data, sizeof canary), canary, sizeof canary);
            recomp_multi_cloth_step_slot(0u, 0u, true);
            ok &= check(memcmp(canary, recomp_memory(vb_data, sizeof canary), sizeof canary) == 0,
                bad_obj_ptrs[i].label);
        }

        const struct { uint32_t handle; const char *label; } bad_vb_handles[] = {
            { 0xfffffffcU, "wrapped vb_handle skipped" },
            { 0x90000000U, "non-RAM-window vb_handle skipped" },
            { 0x00110101u, "misaligned vb_handle skipped" },
            { RECOMP_XBOX_PHYSICAL_ALIAS + RECOMP_XBOX_RAM_SIZE - 4u, "overflowing vb_handle skipped" },
        };
        for (unsigned i = 0u; i < sizeof bad_vb_handles / sizeof bad_vb_handles[0]; ++i) {
            setup_vb(0u, 5u, obj_addr, vb_handle_addr, vb_data, 4u);
            *recomp_memory_u32(obj_addr + 0x24u) = bad_vb_handles[i].handle;
            put_u32(recomp_memory(0x00u, 4u), vb_data);
            put_u32(recomp_memory(0x04u, 4u), vb_data);
            put_u32(recomp_memory(vb_handle_addr + 5u, 4u), vb_data);
            memcpy(recomp_memory(vb_data, sizeof canary), canary, sizeof canary);
            recomp_multi_cloth_step_slot(0u, 0u, true);
            ok &= check(memcmp(canary, recomp_memory(vb_data, sizeof canary), sizeof canary) == 0,
                bad_vb_handles[i].label);
        }

        setup_vb(0u, 5u, obj_addr, vb_handle_addr, vb_data, 4u);
        memset(recomp_memory(vb_data, sizeof canary), 0, sizeof canary);
        recomp_multi_cloth_step_slot(0u, 0u, true);
        const float *valid_out = (const float *)recomp_memory(vb_data, 24u);
        ok &= check(fabsf(valid_out[1] - 0.5f) < 1e-4f, "valid guest pointers still write cloth");

        /* An odd number of 16-bit indices leaves the next OBJ halfword-aligned. */
        const uint32_t packed_obj = RECOMP_XBOX_CACHED_ALIAS + obj_addr + 2u;
        *recomp_memory_u32(0x00eb34a0u + 5u * 4u) = packed_obj;
        put_u32(recomp_memory(packed_obj + 0x20u, 4u), 4u);
        put_u32(recomp_memory(packed_obj + 0x24u, 4u), vb_handle_addr);
        memset(recomp_memory(vb_data, sizeof canary), 0, sizeof canary);
        recomp_multi_cloth_step_slot(0u, 0u, true);
        ok &= check(fabsf(valid_out[1] - 0.5f) < 1e-4f, "packed OBJ still receives cloth writes");
    }

    /* 13. Collision culling changes no bit. */
    ok &= check(culling_is_exact(), "culled collision matches the full tests bit for bit");

    /* 14. A session that skips hidden draws steps cloth on shown frames only,
           leaves it alone on a rewind, and keeps a hidden frame's reset. */
    {
        recomp_multi_cloth_reset();
        set_identity_bones(0u);
        set_bone_translation(0u, 1u, 0.0f, 1.0f, 0.0f);
        ok &= check(recomp_multi_cloth_load_bytes(0u, mcl, build_test_mcl(mcl, 0u, z3, z3, z3, 0.0f)), "load rollback mcl");
        uint8_t *const flag = recomp_memory(0x0080b7a8u, 1u);
        const McLayer *const l = &mc_slots[0].layers[0];
        float shown[9], rest[9];
        void *saved = calloc(1u, recomp_multi_cloth_state_size()), *later = calloc(1u, recomp_multi_cloth_state_size());
        if (saved == NULL || later == NULL) return 1;
        session_skips = true;
        *flag = 0u;
        render_frame(false);
        memcpy(rest, l->pos, sizeof rest);
        recomp_multi_cloth_state_save(saved);
        set_bone_translation(0u, 1u, 0.05f, 1.0f, 0.0f);
        render_frame(false);
        memcpy(shown, l->pos, sizeof shown);
        ok &= check(memcmp(shown, rest, sizeof shown) != 0, "a shown frame steps the cloth");
        ok &= check(recomp_multi_cloth_state_restorable(saved, recomp_multi_cloth_state_size()), "rewind allowed");
        recomp_multi_cloth_state_restore(saved);
        ok &= check(memcmp(shown, l->pos, sizeof shown) == 0, "a rewind leaves the cloth where it was shown");
        const unsigned base_calls = stub_base_render_calls;
        *flag = 0xffu;
        render_frame(true);
        *flag = 0u; /* the base task clears it */
        recomp_multi_cloth_state_save(later);
        render_frame(true);
        ok &= check(stub_base_render_calls == base_calls + 2u, "hidden frames still run the base task");
        ok &= check(memcmp(shown, l->pos, sizeof shown) == 0, "hidden frames do not step the cloth");
        /* Rewound to before the reset: the rerun decides whether it happens again. */
        recomp_multi_cloth_state_restore(saved);
        render_frame(true);
        set_bone_translation(0u, 1u, 0.10f, 1.0f, 0.0f);
        render_frame(false);
        ok &= check(memcmp(l->pos, l->prev, sizeof shown) != 0, "an undone reset is dropped");
        /* Rewound to after it: it still waits for the next shown frame. */
        recomp_multi_cloth_state_restore(later);
        render_frame(true);
        render_frame(false);
        ok &= check(memcmp(l->pos, l->prev, sizeof shown) == 0, "a hidden reset reaches the next shown frame");
        set_bone_translation(0u, 1u, 0.15f, 1.0f, 0.0f);
        render_frame(false);
        ok &= check(memcmp(l->pos, l->prev, sizeof shown) != 0, "and only that one");
        ok &= check(recomp_multi_cloth_load_bytes(0u, mcl, build_test_mcl(mcl, 0u, z3, z3, z3, 0.0f)), "reload costume");
        ok &= check(!recomp_multi_cloth_state_restorable(saved, recomp_multi_cloth_state_size()),
            "a rewind across a costume load is still refused");
        /* SyncTest and a plain Loopback step, save and restore every frame. */
        session_skips = false;
        render_frame(false);
        recomp_multi_cloth_state_save(saved);
        memcpy(shown, l->pos, sizeof shown);
        set_bone_translation(0u, 1u, 0.20f, 1.0f, 0.0f);
        render_frame(true);
        ok &= check(memcmp(shown, l->pos, sizeof shown) != 0, "a replayed frame steps the cloth outside such a session");
        recomp_multi_cloth_state_restore(saved);
        ok &= check(memcmp(shown, l->pos, sizeof shown) == 0, "and a rewind restores it");
        recomp_multi_cloth_state_release(saved);
        recomp_multi_cloth_state_release(later);
        free(saved);
        free(later);
    }

    /* Version-2 bone chains: hang under gravity, keep link lengths, honour
       the bend cone, collide, skin blended vertices and replay bit-for-bit. */
    {
        uint8_t chain[1024];
        const uint32_t cvb = 0x00120000u;
        memset(g_ram, 0, sizeof g_ram);
        set_identity_bones(0u);
        setup_vb(0u, 5u, 0x00110000u, 0x00110100u, cvb, 4u);
        const float *cv = (const float *)recomp_memory(cvb, 128u);

        size_t csz = build_chain_mcl(chain, (ChainFixture){ 0.0f, 3.0f, 0, 2u });
        ok &= check(recomp_multi_cloth_load_bytes(0u, chain, csz), "load chain mcl");
        recomp_multi_cloth_step_slot(0u, 0u, true);
        const float l1 = hypotf(cv[8] - cv[0], cv[9] - cv[1]);
        const float l2 = hypotf(cv[16] - cv[8], cv[17] - cv[9]);
        ok &= check(fabsf(cv[1] - 1.0f) < 1e-5f && fabsf(cv[0]) < 1e-5f, "static chain root follows its bone");
        ok &= check(cv[17] < 0.9f, "free chain hangs under gravity");
        ok &= check(fabsf(l1 - 0.1f) < 1e-3f && fabsf(l2 - 0.1f) < 1e-3f, "chain keeps its link lengths");
        ok &= check(fabsf(cv[24] - 0.5f * (cv[8] + cv[16])) < 1e-3f && fabsf(cv[25] - 0.5f * (cv[9] + cv[17])) < 2e-3f,
            "blended vertex skins between its two nodes");
        ok &= check(fabsf(cv[3]) + fabsf(cv[4]) < 1e-4f && fabsf(cv[5] - 1.0f) < 1e-4f, "chain normal stays unit +Z");

        csz = build_chain_mcl(chain, (ChainFixture){ 1.0f, 3.0f, 0, 2u });
        ok &= check(recomp_multi_cloth_load_bytes(0u, chain, csz), "load stiff chain mcl");
        recomp_multi_cloth_step_slot(0u, 0u, true);
        ok &= check(fabsf(cv[17] - 1.0f) < 0.01f, "full shape stiffness holds the rest pose");

        csz = build_chain_mcl(chain, (ChainFixture){ 0.0f, 0.3f, 0, 2u });
        ok &= check(recomp_multi_cloth_load_bytes(0u, chain, csz), "load cone-limited chain mcl");
        recomp_multi_cloth_step_slot(0u, 0u, true);
        /* A link eases back to its cone, so gravity holds it a little outside. */
        ok &= check(cv[9] >= 1.0f - 0.1f * sinf(0.45f) && cv[17] >= 1.0f - 0.1f * sinf(0.45f) - 0.1f * sinf(0.9f),
            "bend cone limits each link");

        csz = build_chain_mcl(chain, (ChainFixture){ 0.0f, 3.0f, 1, 2u });
        ok &= check(recomp_multi_cloth_load_bytes(0u, chain, csz), "load collider chain mcl");
        recomp_multi_cloth_step_slot(0u, 0u, true);
        ok &= check(hypotf(cv[16] - 0.2f, cv[17] - 0.92f) >= 0.05f - 2e-3f, "capsule pushes the chain tip out");
        /* A tip resting 0.08 from the axis of a 0.10 capsule is not pushed out of it, and does not sink deeper. */
        for (unsigned loose = 0u; loose < 2u; ++loose) {
            csz = build_chain_mcl(chain, (ChainFixture){ loose ? 0.0f : 1.0f, 3.0f, 1, 2u });
            put_f32(chain + 16u + 32u + 2u * 44u + 36u, 0.01f);
            put_f32(chain + 16u + 32u + 3u * 44u + 28u, 0.1f);
            put_f32(chain + 16u + 32u + 3u * 44u + 32u, 0.1f);
            ok &= check(recomp_multi_cloth_load_bytes(0u, chain, csz), "load tight chain mcl");
            recomp_multi_cloth_step_slot(0u, 0u, true);
            const float gap = hypotf(cv[16] - 0.2f, cv[17] - 0.92f);
            ok &= check(gap >= 0.078f && (loose || gap <= 0.082f), "a tight node keeps its rest distance");
        }
        /* A wobble at the root dies out on its way down a long chain. */
        csz = build_chain_mcl(chain, (ChainFixture){ 0.42f, 0.47f, 0, 16u });
        put_f32(chain + csz - 2u * 36u, 1.6f); /* the third vertex shows the tip */
        put_u16(chain + csz - 2u * 36u + 24u, 16u);
        ok &= check(recomp_multi_cloth_load_bytes(0u, chain, csz), "load long chain mcl");
        recomp_multi_cloth_step_slot(0u, 0u, true);
        float tip[3] = { 0.0f, 0.0f, 0.0f }, shake = 0.0f;
        for (int f = 0; f < 150; ++f) {
            set_bone_translation(0u, 1u, 0.0f, f < 10 && f % 2 == 0 ? 0.01f : 0.0f, 0.0f);
            recomp_multi_cloth_step_slot(0u, 0u, false);
            if (f >= 140) shake = fmaxf(shake, hypotf(cv[16] - tip[0], cv[17] - tip[1]));
            memcpy(tip, cv + 16, sizeof tip);
        }
        ok &= check(shake < 1e-3f, "a long chain comes to rest");
        set_identity_bones(0u);
        csz = build_chain_mcl(chain, (ChainFixture){ 1.0f, 3.0f, 1, 2u });
        ok &= check(recomp_multi_cloth_load_bytes(0u, chain, csz), "load chain mcl for bad copies");
        recomp_multi_cloth_step_slot(0u, 0u, true);
        memset(recomp_memory(cvb, 128u), 0, 128u);
        recomp_multi_cloth_set_hidden_frame(true);
        recomp_multi_cloth_step_slot(0u, 0u, false);
        recomp_multi_cloth_set_hidden_frame(false);
        ok &= check(cv[17] == 0.0f && cv[1] == 0.0f, "hidden rollback frame leaves chain vertices alone");

        ok &= check(!recomp_multi_cloth_load_bytes(0u, chain, csz - 1u), "reject truncated chain");
        uint8_t bad[512];
        memcpy(bad, chain, csz);
        bad[csz] = 0u;
        ok &= check(!recomp_multi_cloth_load_bytes(0u, bad, csz + 1u), "reject trailing chain bytes");
        memcpy(bad, chain, csz);
        put_u16(bad + 16u + 32u + 44u, 1u); /* node 1 is its own parent */
        ok &= check(!recomp_multi_cloth_load_bytes(0u, bad, csz), "reject chain parent after child");
        memcpy(bad, chain, csz);
        put_u16(bad + csz - 36u + 26u, 3u); /* weighted influence past the node table */
        ok &= check(!recomp_multi_cloth_load_bytes(0u, bad, csz), "reject chain vertex node index");
        memcpy(bad, chain, csz);
        put_u32(bad + 16u + 16u, 0x7fc00000u);
        ok &= check(!recomp_multi_cloth_load_bytes(0u, bad, csz), "reject NaN chain gravity");
        memcpy(bad, chain, csz);
        put_u32(bad + 16u, MC_CHAIN_MAX_NODES_FOR_TEST + 1u);
        ok &= check(!recomp_multi_cloth_load_bytes(0u, bad, csz), "reject oversized chain node count");
        memcpy(bad, chain, csz);
        put_u16(bad + csz - 4u * 36u - 8u, 128u);
        ok &= check(!recomp_multi_cloth_load_bytes(0u, bad, csz), "reject chain object past the table");

        /* Rollback: rewind and replay a moving bone. */
        const size_t st_size = recomp_multi_cloth_state_size();
        void *st0 = calloc(1u, st_size), *st1 = calloc(1u, st_size), *st2 = calloc(1u, st_size);
        ok &= check(st0 != NULL && st1 != NULL && st2 != NULL, "alloc chain snapshots");
        if (st0 != NULL && st1 != NULL && st2 != NULL) {
            csz = build_chain_mcl(chain, (ChainFixture){ 0.1f, 1.2f, 1, 2u });
            ok &= check(recomp_multi_cloth_load_bytes(0u, chain, csz), "load chain for rollback");
            set_identity_bones(0u);
            recomp_multi_cloth_step_slot(0u, 0u, true);
            recomp_multi_cloth_state_save(st0);
            for (int f = 0; f < 6; ++f) {
                set_bone_translation(0u, 1u, 0.03f * (float)f, 0.0f, 0.0f);
                recomp_multi_cloth_step_slot(0u, 0u, false);
            }
            recomp_multi_cloth_state_save(st1);
            uint8_t ref[128];
            memcpy(ref, cv, sizeof ref);
            ok &= check(!recomp_multi_cloth_state_equal(st0, st1, st_size), "moving chain changes snapshot");
            recomp_multi_cloth_state_restore(st0);
            for (int f = 0; f < 6; ++f) {
                set_bone_translation(0u, 1u, 0.03f * (float)f, 0.0f, 0.0f);
                recomp_multi_cloth_step_slot(0u, 0u, false);
            }
            recomp_multi_cloth_state_save(st2);
            ok &= check(recomp_multi_cloth_state_equal(st1, st2, st_size), "replayed chain state equals original");
            ok &= check(memcmp(ref, cv, sizeof ref) == 0, "replayed chain skinning equals original");
            recomp_multi_cloth_state_release(st0);
            recomp_multi_cloth_state_release(st1);
            recomp_multi_cloth_state_release(st2);
        }
        free(st0); free(st1); free(st2);
    }

    recomp_multi_cloth_reset();
    if (!ok) return 1;
    printf("multi_cloth_test: PASS\n");
    return 0;
}
