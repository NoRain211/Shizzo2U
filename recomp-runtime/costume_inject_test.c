/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Unit tests for DOAXBV swimsuit hand and accessory handling in costume_inject.c. */
#include "costume_inject.h"

#include "costume_accessory.h"
#include "costume_asset.h"
#include "costume_menu.h"
#include "costume_pose.h"
#include "d3d8_adapter.h"
#include "d3d8_draw_adapter.h"
#include "runtime.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond) do { if (!(cond)) { \
    fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); return 1; } } while (0)

RecompRuntime recomp_runtime;
uint8_t *recomp_fast_ram;

enum {
    TEST_RAM_SIZE = 0x01000000u,
    ADDR_G_RENDER_MODEL = 0x00ea6694u,
    ADDR_SLOT_XPR_BASE = 0x0087cfd4u,
    ADDR_SLOT_OBJECTS = 0x00eb34a0u,
    ADDR_SLOT_DRAW_CTX = 0x00850738u,
    ADDR_SLOT_INFO = 0x00850848u,
    ADDR_SLOT_PHYSICS = 0x0080b7a8u,
    ADDR_TAG_ACTOR = 0x008a8c78u,
    ADDR_TAG_ACTOR_ALT = 0x008a8498u,
    ADDR_TAG_ACTOR_SLOT = 0x008a9730u,
    ADDR_GAME_TAG_MATCH = 0x0087d49du,
    ADDR_CUR_SLOT = 0x0085034cu,
    ADDR_CUR_FIGHTER = 0x008504f0u,
    ADDR_BONE_MATRICES = 0x00875c20u,
    ADDR_BATTLE_GAME_MODE = 0x0087cfa0u,
    ADDR_BATTLE_DEMO_SCENE = 0x0087d5a8u,
    ADDR_STORY_KEPT_SIDE = 0x008a3828u,
    ADDR_STORY_PLAYER_CHAR = 0x008a3829u,
    ADDR_STORY_PLAYER_COS = 0x008a382au,
    ADDR_MATCH_SIDE_HUMAN = 0x0087ae30u,
    ADDR_MATCH_SIDE_VISIBLE = 0x0087ae50u,
    ADDR_MATCH_SIDE_BANK = 0x0087ae51u,
    ADDR_MATCH_SIDE_LIFE = 0x0087ae54u,
    ADDR_MATCH_SIDE_RECENT = 0x0087ae5cu,
    ADDR_MATCH_SIDE_MOVE = 0x0087ae62u,
    ADDR_MATCH_SIDE_MOTION = 0x0087ae67u,
    ADDR_STAGE_GROUND = 0x00e0d690u,
    ADDR_STAGE_SPECIAL = 0x00e0d64cu,
    ADDR_BATTLE_STATE = 0x008a3968u,
    ADDR_TASKS_SUSPENDED = 0x008783c9u,
    MATCH_SIDE_STRIDE = 0x94u,
    SLOT0_XPR_ADDR = 0x00400000u,
    SLOT_XPR_SPACING = 0x00200000u,
    SLOT0_DL0_ADDR = 0x00410000u,
    ADDR_HAND_MORPH_TABLE = 0x00852f40u,
    HAND_MORPH_SLOT_STRIDE = 0xe0u,
    HAND_MORPH_CHANNEL_STRIDE = 0x70u,
    HAND_MORPH_CHANNEL_OFFSET = 0x0cu,
};

static uint8_t *guest_ram;
static uint32_t stub_swap_counter;
static RecompCostumeAsset *stub_asset;
static RecompCostumeAsset *stub_team_assets[2];
static bool use_team_assets;
static unsigned last_menu_bank = 99u;
static unsigned last_opacity_team = 99u;
static RecompD3d8DrawIntercept installed_intercept;

static struct {
    unsigned count;
    RecompD3dPresenterDrawCommand draws[32];
} submitted;

static struct {
    unsigned calls;
    bool keep_head;
    bool keep_native_hands;
    float bone0_tx;
    float fist[2];
    float flat[2];
    float set_shift[2][3];
    bool has_morph;
    uint32_t morph_count[2];
    uint64_t morph_key[2];
    float morph_rest[2][8][3];
    float morph_delta[2][8][3];
} pose_log;

static void set_env_var(const char *name, const char *value)
{
#ifdef _WIN32
    _putenv_s(name, value ? value : "");
#else
    if (value && value[0]) setenv(name, value, 1);
    else unsetenv(name);
#endif
}

/* Minimal guest-RAM hooks matching runtime.h. */
uint8_t *recomp_memory(uint32_t address, size_t width)
{
    if (address >= RECOMP_XBOX_PHYSICAL_ALIAS && address - RECOMP_XBOX_PHYSICAL_ALIAS < RECOMP_XBOX_RAM_SIZE)
        address -= RECOMP_XBOX_PHYSICAL_ALIAS;
    else if (address >= RECOMP_XBOX_CACHED_ALIAS && address - RECOMP_XBOX_CACHED_ALIAS < RECOMP_XBOX_RAM_SIZE)
        address -= RECOMP_XBOX_CACHED_ALIAS;
    if (!guest_ram || address >= TEST_RAM_SIZE || width > TEST_RAM_SIZE - address) abort();
    return guest_ram + address;
}

uint16_t *recomp_memory_u16_checked(uint32_t address)
{
    return (uint16_t *)recomp_memory(address, 2u);
}

uint32_t *recomp_memory_u32_checked(uint32_t address)
{
    return (uint32_t *)recomp_memory(address, 4u);
}

void recomp_guest_load(void *dst, uint32_t address, size_t size)
{
    memcpy(dst, recomp_memory(address, size), size);
}

/* D3D8 and costume_menu stubs. */
void recomp_d3d8_set_draw_intercept(RecompD3d8DrawIntercept hook) { installed_intercept = hook; }
uint32_t recomp_d3d8_swap_counter(void) { return stub_swap_counter; }

void recomp_d3d8_submit(const RecompD3dPresenterCommand *command)
{
    if (command->type == RECOMP_D3D_PRESENTER_COMMAND_DRAW && submitted.count < 32u)
        submitted.draws[submitted.count++] = command->data.draw;
}

bool recomp_costume_menu_enabled(void) { return true; }
bool recomp_costume_menu_keep_head(void) { return true; }
int recomp_costume_menu_opacity(unsigned team) { last_opacity_team = team; return 100; }
int recomp_costume_menu_girl(uint8_t ch)
{
    switch (ch) {
    case 0x01u: return 2;
    case 0x05u: return 3;
    case 0x07u: return 4;
    case 0x0cu: return 5;
    case 0x0du: return 6;
    case 0x0eu:
    case 0x15u: return 1;
    case 0x14u: return 0;
    default: return -1;
    }
}
void recomp_costume_menu_poll(uint32_t present) { (void)present; }

RecompCostumeAsset *recomp_costume_menu_fighter_asset(unsigned fighter, unsigned slot,
    uint8_t ch, int girl, bool is_head, uint32_t present)
{
    (void)slot; (void)ch; (void)girl; (void)is_head; (void)present;
    last_menu_bank = fighter;
    if (use_team_assets) return stub_team_assets[fighter % 2u];
    return stub_asset;
}

/* Pure pose stubs to observe the exact hand weights passed by costume_inject.c. */
void recomp_costume_mat_mul(const float a[16], const float b[16], float out[16])
{
    float r[16];
    for (unsigned i = 0; i < 4u; ++i)
        for (unsigned j = 0; j < 4u; ++j) {
            float s = 0.0f;
            for (unsigned k = 0; k < 4u; ++k) s += a[i * 4u + k] * b[k * 4u + j];
            r[i * 4u + j] = s;
        }
    memcpy(out, r, sizeof r);
}

bool recomp_costume_part_is_head(const RecompCostumePart *p) { return p->world_count == 1u && p->bones[0] == 1u; }
bool recomp_costume_part_is_skin(const RecompCostumePart *p) { return (p->flags & 16u) == 0u && !recomp_costume_part_is_head(p); }
bool recomp_costume_part_is_foot(const RecompCostumePart *p) { return (p->flags & 16u) == 0u && p->bones[0] == 3u; }
void recomp_costume_pose_reset(RecompCostumeFighterPose *pose) { memset(pose, 0, sizeof *pose); }
void recomp_costume_pose_free(RecompCostumeFighterPose *pose) { memset(pose, 0, sizeof *pose); }

void recomp_costume_pose_fighter(RecompCostumeFighterPose *pose, RecompCostumeAsset *a,
    const float game_bones[RECOMP_COSTUME_DOAX_BONES][16], uint32_t present,
    bool keep_head, bool keep_native_hands,
    const float hand_fist[2], const float hand_flat[2],
    const RecompCostumeHandMorph *hand_morph)
{
    (void)a; (void)present;
    ++pose_log.calls;
    pose_log.keep_head = keep_head;
    pose_log.keep_native_hands = keep_native_hands;
    pose_log.bone0_tx = game_bones ? game_bones[0][12] : 0.0f;
    pose_log.fist[0] = hand_fist ? hand_fist[0] : -1.0f;
    pose_log.fist[1] = hand_fist ? hand_fist[1] : -1.0f;
    pose_log.flat[0] = hand_flat ? hand_flat[0] : -1.0f;
    pose_log.flat[1] = hand_flat ? hand_flat[1] : -1.0f;
    pose_log.has_morph = hand_morph != NULL;
    memset(pose_log.morph_count, 0, sizeof pose_log.morph_count);
    memset(pose_log.morph_key, 0, sizeof pose_log.morph_key);
    memset(pose_log.morph_rest, 0, sizeof pose_log.morph_rest);
    memset(pose_log.morph_delta, 0, sizeof pose_log.morph_delta);
    if (hand_morph) {
        for (unsigned h = 0u; h < 2u; ++h) {
            pose_log.morph_count[h] = hand_morph[h].count;
            pose_log.morph_key[h] = hand_morph[h].source_key;
            const uint32_t n = hand_morph[h].count < 8u ? hand_morph[h].count : 8u;
            if (hand_morph[h].rest)
                memcpy(pose_log.morph_rest[h], hand_morph[h].rest, (size_t)n * 12u);
            if (hand_morph[h].delta)
                memcpy(pose_log.morph_delta[h], hand_morph[h].delta, (size_t)n * 12u);
        }
    }
    memcpy(pose->hand_shift, pose_log.set_shift, sizeof pose->hand_shift);
}

/* What the fighter of each menu bank wears. */
static RecompCostumeAsset *stub_accessories[4][RECOMP_ACCESSORY_KINDS];
static unsigned accessory_asks;
static struct { unsigned calls; float head_tx, head_ty, wrist_tx; } accessory_pose;
void (*recomp_d3d8_intercept_flush_hook)(void);
bool recomp_accessory_enabled(void) { return true; }
RecompCostumeAsset *recomp_accessory_asset(unsigned bank, int girl, int kind)
{
    (void)girl;
    ++accessory_asks;
    return bank < 4u ? stub_accessories[bank][kind] : NULL;
}
void recomp_costume_pose_accessory(RecompCostumeAsset *a, const float bank[RECOMP_COSTUME_DOAX_BONES][16])
{
    (void)a;
    ++accessory_pose.calls;
    accessory_pose.head_tx = bank[1][12];
    accessory_pose.head_ty = bank[1][13];
    accessory_pose.wrist_tx = bank[4][12];
}

static const float kIdentity[16] = {
    1, 0, 0, 0,
    0, 1, 0, 0,
    0, 0, 1, 0,
    0, 0, 0, 1,
};

static uint32_t slot_obj_addr(unsigned slot, unsigned obj)
{
    return SLOT0_XPR_ADDR + slot * SLOT_XPR_SPACING + 0x20000u + obj * 0x100u;
}

static uint32_t obj_addr(unsigned obj) { return slot_obj_addr(0u, obj); }

static void setup_slot(unsigned slot, unsigned bone_bank, uint8_t ch, uint8_t costume,
    uint8_t head_obj, uint8_t body_obj, uint8_t rhand_obj, uint8_t lhand_obj)
{
    const uint32_t xpr = SLOT0_XPR_ADDR + slot * SLOT_XPR_SPACING;
    const uint32_t dl_addr = xpr + 0x10000u;
    const uint32_t bone_addr = ADDR_BONE_MATRICES + bone_bank * 0x800u;
    *recomp_memory_u32_checked(ADDR_SLOT_XPR_BASE + slot * 0x2cu) = xpr;
    *recomp_memory(ADDR_SLOT_INFO + slot * 0x10u + 2u, 1u) = ch;
    *recomp_memory(ADDR_SLOT_INFO + slot * 0x10u + 3u, 1u) = costume;
    *recomp_memory_u32_checked(ADDR_SLOT_DRAW_CTX + slot * 0x44u + 0x08u) = dl_addr;
    *recomp_memory_u32_checked(ADDR_SLOT_DRAW_CTX + slot * 0x44u + 0x28u) = bone_addr;

    /* Draw list 0: head (bone 1), torso (bone 0), right hand (bone 5), left hand (bone 11). */
    uint8_t *dl = recomp_memory(dl_addr, 16u);
    dl[0] = 1u; dl[1] = 1u;  dl[2] = head_obj;
    dl[3] = 1u; dl[4] = 0u;  dl[5] = body_obj;
    dl[6] = 1u; dl[7] = 5u;  dl[8] = rhand_obj;
    dl[9] = 1u; dl[10] = 11u; dl[11] = lhand_obj;
    dl[12] = 0u;

    for (unsigned i = 0; i < 64u; ++i)
        *recomp_memory_u32_checked(ADDR_SLOT_OBJECTS + (slot * 128u + i) * 4u) = slot_obj_addr(slot, i);

    for (unsigned b = 0; b < RECOMP_COSTUME_DOAX_BONES; ++b)
        memcpy(recomp_memory(bone_addr + b * 64u, 64u), kIdentity, sizeof kIdentity);
}

static void setup_slot0(uint8_t ch, uint8_t costume, uint8_t head_obj, uint8_t body_obj,
    uint8_t rhand_obj, uint8_t lhand_obj)
{
    memset(guest_ram, 0, TEST_RAM_SIZE);
    setup_slot(0u, 0u, ch, costume, head_obj, body_obj, rhand_obj, lhand_obj);
}

static RecompD3dPresenterDrawCommand make_draw(const float *verts, uint32_t vcount,
    const uint16_t *indices, uint32_t icount)
{
    RecompD3dPresenterDrawCommand d;
    memset(&d, 0, sizeof d);
    d.blend.color_write_mask = 15u;
    d.primitive_type = 4u;
    d.vertex_bytes = verts;
    d.vertex_count = vcount;
    d.vertex_stride = 12u;
    d.index_bytes = indices;
    d.index_count = icount;
    memcpy(d.projection, kIdentity, sizeof kIdentity);
    memcpy(d.view_projection, kIdentity, sizeof kIdentity);
    return d;
}

static bool approx(float a, float b) { return fabsf(a - b) < 1e-3f; }

static RecompCostumeAsset make_suit_asset(RecompCostumePart parts[2], float *dummy_fist,
    float *dummy_skinned, uint16_t *dummy_idx)
{
    RecompCostumeAsset asset;
    memset(&asset, 0, sizeof asset);
    memset(parts, 0, 2u * sizeof *parts);
    /* Part 0: swimsuit body piece. */
    parts[0].primitive = 4u;
    parts[0].vertex_count = 3u;
    parts[0].index_count = 3u;
    parts[0].texture = -1;
    parts[0].world_count = 1u;
    parts[0].bones[0] = 0u;
    parts[0].skinned = dummy_skinned;
    parts[0].indices = dummy_idx;
    /* Part 1: DOAXBV bare hand piece (p->fist != NULL). */
    parts[1].primitive = 4u;
    parts[1].vertex_count = 3u;
    parts[1].index_count = 3u;
    parts[1].texture = -1;
    parts[1].world_count = 1u;
    parts[1].bones[0] = 5u;
    parts[1].hand_bone = 5u;
    parts[1].fist = dummy_fist;
    parts[1].flat = dummy_fist;
    parts[1].skinned = dummy_skinned;
    parts[1].indices = dummy_idx;
    asset.part_count = 2u;
    asset.parts = parts;
    return asset;
}

static int test_bare_hands_multi_material_and_reset(void)
{
    set_env_var("RECOMP_COSTUME_NATIVE_HANDS", "0");
    recomp_costume_inject_install();
    CHECK(installed_intercept == recomp_costume_inject_draw);

    /* Hitomi COS. 1 (ch 0x15, costume 0): multi-material hand object (obj 8, 1005 verts). */
    setup_slot0(0x15u, 0u, 1u, 2u, 8u, 20u);

    RecompCostumePart parts[2];
    float dummy_fist[9] = {0};
    float dummy_skinned[24] = {0};
    uint16_t dummy_idx[3] = {0, 1, 2};
    RecompCostumeAsset asset = make_suit_asset(parts, dummy_fist, dummy_skinned, dummy_idx);
    stub_asset = &asset;

    /* Shared 1005-vertex hand buffer: m0 covers only the 1.53 cm cuff/thumb
       [0.0893, 0.1046]; m1 covers palm [0.0085, 0.0950]; m2 covers fingers. */
    float hand_verts[1005 * 3];
    memset(hand_verts, 0, sizeof hand_verts);
    hand_verts[0 * 3] = 0.0893f;
    hand_verts[1 * 3] = 0.1046f;
    hand_verts[2 * 3] = 0.0085f;
    hand_verts[3 * 3] = 0.0950f;
    hand_verts[4 * 3] = 0.1684f; /* relaxed fingertips -> full span 0.1599m */
    const uint16_t m0_idx[2] = {0u, 1u};
    const uint16_t m1_idx[2] = {2u, 3u};
    const uint16_t m2_idx[2] = {3u, 4u};

    const RecompD3dPresenterDrawCommand body_draw = make_draw(hand_verts, 3u, dummy_idx, 3u);
    RecompD3dPresenterDrawCommand m0_draw = make_draw(hand_verts, 1005u, m0_idx, 2u);
    m0_draw.fighter = RECOMP_D3D_FIGHTER_DRAW;
    const RecompD3dPresenterDrawCommand m1_draw = make_draw(hand_verts, 1005u, m1_idx, 2u);
    const RecompD3dPresenterDrawCommand m2_draw = make_draw(hand_verts, 1005u, m2_idx, 2u);

    /* Present 1: relaxed hand across 3 material draws sharing vertex_count=1005. */
    stub_swap_counter = 0u;
    submitted.count = 0u;
    memset(&pose_log, 0, sizeof pose_log);
    *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = obj_addr(8u);
    CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &m0_draw, NULL, NULL));
    CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &m1_draw, NULL, NULL));
    CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &m2_draw, NULL, NULL));
    /* DOAXBV bare hands (both part 0 body and part 1 fist hand) submitted; no native hand. */
    CHECK(submitted.count == 2u);
    /* The shadow map tells fighters from stage props by this mark. */
    CHECK(submitted.draws[0].fighter == RECOMP_D3D_FIGHTER_DRAW);
    CHECK(submitted.draws[0].interp_source.vertex_address == 0xd0000000u);
    CHECK(submitted.draws[1].interp_source.vertex_address == 0xd0000001u);

    /* Present 2: previous frame's unioned span (0.1599m) drives relaxed hand (~0.0015 fist, 0 flat),
       NOT permanently clenched fist=1.0 from m0 alone. Meanwhile curl fingers into fist (0.0910m). */
    hand_verts[1 * 3] = 0.0980f;
    hand_verts[4 * 3] = 0.0995f; /* fist fingertips: 0.0995 - 0.0085 = 0.0910m */
    stub_swap_counter = 1u;
    submitted.count = 0u;
    CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &m0_draw, NULL, NULL));
    CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &m1_draw, NULL, NULL));
    CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &m2_draw, NULL, NULL));
    CHECK(pose_log.calls == 2u);
    CHECK(!pose_log.keep_native_hands);
    CHECK(pose_log.fist[0] < 0.02f && approx(pose_log.flat[0], 0.0f));

    /* Present 3: fist measurement (0.0910m) drives fist=1.0; open flat (0.1760m) for next frame. */
    hand_verts[2 * 3] = 0.0016f;
    hand_verts[4 * 3] = 0.1776f; /* flat span = 0.1760m -> flat = (0.176 - 0.172) / 0.008 = 0.5 */
    stub_swap_counter = 2u;
    CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &m0_draw, NULL, NULL));
    CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &m1_draw, NULL, NULL));
    CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &m2_draw, NULL, NULL));
    CHECK(approx(pose_log.fist[0], 1.0f) && approx(pose_log.flat[0], 0.0f));

    /* Present 4: flat measurement (0.1760m) drives fist=0.0, flat=0.5. */
    stub_swap_counter = 3u;
    CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &m0_draw, NULL, NULL));
    CHECK(approx(pose_log.fist[0], 0.0f) && approx(pose_log.flat[0], 0.5f));

    /* Armored wrist cuffs extending past the wrist origin (e.g. kas00/aya02:
       [-0.0093, +0.1684] on bone 5 and [-0.1684, +0.0093] on bone 11) must not
       widen the measured fingertip reach into flat or stop a full fist. */
    {
        float cuff_l[4 * 3] = {
            -0.0093f, 0.0f, 0.0f,
            0.0905f, 0.0f, 0.0f,
            0.1684f, 0.0f, 0.0f,
            0.0f, 0.0f, 0.0f,
        };
        float cuff_r[4 * 3] = {
            0.0093f, 0.0f, 0.0f,
            -0.0905f, 0.0f, 0.0f,
            -0.1684f, 0.0f, 0.0f,
            0.0f, 0.0f, 0.0f,
        };
        const uint16_t relaxed_idx[2] = {0u, 2u};
        const uint16_t fist_idx[2] = {0u, 1u};
        const RecompD3dPresenterDrawCommand l_relaxed = make_draw(cuff_l, 4u, relaxed_idx, 2u);
        const RecompD3dPresenterDrawCommand r_relaxed = make_draw(cuff_r, 4u, relaxed_idx, 2u);
        const RecompD3dPresenterDrawCommand l_fist = make_draw(cuff_l, 4u, fist_idx, 2u);
        const RecompD3dPresenterDrawCommand r_fist = make_draw(cuff_r, 4u, fist_idx, 2u);
        stub_swap_counter = 10u;
        *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = obj_addr(8u);
        CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &l_relaxed, NULL, NULL));
        *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = obj_addr(20u);
        CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &r_relaxed, NULL, NULL));
        stub_swap_counter = 11u;
        *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = obj_addr(8u);
        CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &l_fist, NULL, NULL));
        *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = obj_addr(20u);
        CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &r_fist, NULL, NULL));
        stub_swap_counter = 12u;
        *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = obj_addr(2u);
        CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &body_draw, NULL, NULL));
        CHECK(approx(pose_log.fist[0], 0.0f) && approx(pose_log.flat[0], 0.0f));
        CHECK(approx(pose_log.fist[1], 0.0f) && approx(pose_log.flat[1], 0.0f));
        *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = obj_addr(8u);
        CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &l_relaxed, NULL, NULL));
        *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = obj_addr(20u);
        CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &r_relaxed, NULL, NULL));
        stub_swap_counter = 13u;
        *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = obj_addr(2u);
        CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &body_draw, NULL, NULL));
        CHECK(approx(pose_log.fist[0], 1.0f) && approx(pose_log.flat[0], 0.0f));
        CHECK(approx(pose_log.fist[1], 1.0f) && approx(pose_log.flat[1], 0.0f));
    }

    /* Switch slot to Hitomi COS. 2 (costume 1, different hand object indices 10 and 24):
       stale hand closure weights from COS. 1 must clear immediately, not leak into COS. 2. */
    setup_slot0(0x15u, 1u, 1u, 2u, 10u, 24u);
    stub_swap_counter = 4u;
    *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = obj_addr(2u);
    CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &body_draw, NULL, NULL));
    CHECK(approx(pose_log.fist[0], 0.0f) && approx(pose_log.flat[0], 0.0f));

    /* Switching back to a normal outfit (asset == NULL) restores every draw untouched:
       body, gloved hands, neckwear, and head all pass through (return false). */
    stub_asset = NULL;
    submitted.count = 0u;
    stub_swap_counter = 5u;

    const float neck_verts[3 * 3] = {0.0f, 0.0f, 0.0f, 0.02f, 0.01f, 0.0f, -0.02f, -0.01f, 0.0f};
    const RecompD3dPresenterDrawCommand neck_draw = make_draw(neck_verts, 3u, dummy_idx, 3u);

    *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = obj_addr(2u);
    CHECK(!recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &body_draw, NULL, NULL));
    *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = obj_addr(10u);
    CHECK(!recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &m0_draw, NULL, NULL));
    *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = obj_addr(1u);
    CHECK(!recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &neck_draw, NULL, NULL));
    CHECK(submitted.count == 0u);
    return 0;
}

static int test_native_hands_and_stock_restore(void)
{
    set_env_var("RECOMP_COSTUME_NATIVE_HANDS", "");
    recomp_costume_inject_install();
    CHECK(installed_intercept == recomp_costume_inject_draw);

    /* Tina COS. 1 (ch 0x01, costume 0): her first stock costume has bare
       hands, so she keeps DOA2U's live animated hands by default. */
    setup_slot0(0x01u, 0u, 1u, 2u, 8u, 9u);

    RecompCostumePart parts[2];
    float dummy_fist[9] = {0};
    float dummy_skinned[24] = {0};
    uint16_t dummy_idx[3] = {0, 1, 2};
    RecompCostumeAsset asset = make_suit_asset(parts, dummy_fist, dummy_skinned, dummy_idx);
    stub_asset = &asset;

    memset(&pose_log, 0, sizeof pose_log);
    pose_log.set_shift[0][0] = 0.015f;
    pose_log.set_shift[0][1] = -0.005f;
    pose_log.set_shift[0][2] = 0.020f;

    const float neck_verts[3 * 3] = {0.0f, 0.0f, 0.0f, 0.02f, 0.01f, 0.0f, -0.02f, -0.01f, 0.0f};
    const float head_verts[3 * 3] = {0.0f, 0.12f, 0.0f, 0.05f, 0.15f, 0.0f, -0.05f, 0.15f, 0.0f};
    const RecompD3dPresenterDrawCommand neck_draw = make_draw(neck_verts, 3u, dummy_idx, 3u);
    const RecompD3dPresenterDrawCommand head_draw = make_draw(head_verts, 3u, dummy_idx, 3u);
    const RecompD3dPresenterDrawCommand hand_draw = make_draw(head_verts, 3u, dummy_idx, 3u);

    stub_swap_counter = 10u;
    submitted.count = 0u;

    /* Neckwear on head bone is hidden while swimsuit is worn; face passes through. */
    *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = obj_addr(1u);
    CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &neck_draw, NULL, NULL));
    CHECK(!recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &head_draw, NULL, NULL));

    /* Native hand draw triggers DOAXBV body (skipping p->fist part 1) + seated native hand. */
    *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = obj_addr(8u);
    CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &hand_draw, NULL, NULL));
    CHECK(pose_log.keep_native_hands);
    CHECK(submitted.count == 2u);
    CHECK(submitted.draws[0].interp_source.vertex_address == 0xd0000000u);
    CHECK(approx(submitted.draws[1].transform[12], 0.015f));
    CHECK(approx(submitted.draws[1].transform[13], -0.005f));
    CHECK(approx(submitted.draws[1].transform[14], 0.020f));

    /* Returning to normal costume restores neckwear, body and original unshifted hands. */
    stub_asset = NULL;
    submitted.count = 0u;
    stub_swap_counter = 11u;
    *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = obj_addr(1u);
    CHECK(!recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &neck_draw, NULL, NULL));
    *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = obj_addr(8u);
    CHECK(!recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &hand_draw, NULL, NULL));
    CHECK(submitted.count == 0u);
    return 0;
}

static int check_default_hand_mode(uint8_t ch, bool expected_native, uint32_t present)
{
    RecompCostumePart parts[2];
    float dummy_fist[9] = {0};
    float dummy_skinned[24] = {0};
    uint16_t dummy_idx[3] = {0, 1, 2};
    RecompCostumeAsset asset = make_suit_asset(parts, dummy_fist, dummy_skinned, dummy_idx);
    const float verts[9] = {0.0f, 0.12f, 0.0f, 0.05f, 0.15f, 0.0f, -0.05f, 0.15f, 0.0f};
    const RecompD3dPresenterDrawCommand hand_draw = make_draw(verts, 3u, dummy_idx, 3u);

    setup_slot0(ch, 0u, 1u, 2u, 8u, 9u);
    stub_asset = &asset;
    stub_swap_counter = present;
    submitted.count = 0u;
    memset(&pose_log, 0, sizeof pose_log);
    *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = obj_addr(8u);
    CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &hand_draw, NULL, NULL));
    CHECK(pose_log.keep_native_hands == expected_native);
    CHECK(submitted.count == 2u);
    CHECK(submitted.draws[0].interp_source.vertex_address == 0xd0000000u);
    /* Suit hand parts are submitted instead of the stock DOA2U hand draw. */
    CHECK((submitted.draws[1].interp_source.vertex_address == 0xd0000001u) != expected_native);
    return 0;
}

static int test_default_hand_mode(void)
{
    set_env_var("RECOMP_COSTUME_NATIVE_HANDS", "");
    recomp_costume_inject_install();

    CHECK(check_default_hand_mode(0x01u, true, 40u) == 0);  /* Tina */
    CHECK(check_default_hand_mode(0x0cu, true, 41u) == 0);  /* Lei Fang */
    CHECK(check_default_hand_mode(0x14u, true, 42u) == 0);  /* Christie */
    CHECK(check_default_hand_mode(0x05u, false, 43u) == 0); /* Kasumi */
    CHECK(check_default_hand_mode(0x07u, false, 44u) == 0); /* Helena */
    CHECK(check_default_hand_mode(0x0du, false, 45u) == 0); /* Ayane */
    CHECK(check_default_hand_mode(0x0eu, false, 46u) == 0); /* Hitomi alias */
    CHECK(check_default_hand_mode(0x15u, false, 47u) == 0); /* Hitomi */

    /* Environment overrides still force either hand source for every girl. */
    set_env_var("RECOMP_COSTUME_NATIVE_HANDS", "0");
    recomp_costume_inject_install();
    CHECK(check_default_hand_mode(0x01u, false, 48u) == 0);
    set_env_var("RECOMP_COSTUME_NATIVE_HANDS", "1");
    recomp_costume_inject_install();
    CHECK(check_default_hand_mode(0x05u, true, 49u) == 0);
    return 0;
}

static int test_hidden_head_piece_keeps_bow_hides_collar(void)
{
    set_env_var("RECOMP_COSTUME_NATIVE_HANDS", "");
    recomp_costume_inject_install();

    setup_slot0(0x07u, 0u, 1u, 2u, 8u, 9u); /* Helena COS. 1 */
    RecompCostumePart parts[2];
    float dummy_fist[9] = {0};
    float dummy_skinned[24] = {0};
    uint16_t dummy_idx[3] = {0, 1, 2};
    RecompCostumeAsset asset = make_suit_asset(parts, dummy_fist, dummy_skinned, dummy_idx);
    stub_asset = &asset;
    stub_swap_counter = 50u;
    submitted.count = 0u;

    const float face_verts[3 * 3] = {
        0.0f, 0.14f, 0.0f, 0.05f, 0.16f, 0.0f, -0.05f, 0.16f, 0.0f,
    };
    RecompD3dPresenterDrawCommand face_draw = make_draw(face_verts, 3u, dummy_idx, 3u);
    face_draw.has_texture = true;
    face_draw.directional.enabled = true;
    const float face_mat[17] = {
        1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f,
        0.15f, 0.1f, 0.1f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 10.0f,
    };
    *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = obj_addr(1u);
    CHECK(!recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &face_draw, face_mat, NULL));

    /* Helena's bow shares the head mesh but reaches high above the jaw; its
       color override must not make it look like neckwear. */
    const float bow_verts[4 * 3] = {
        0.15f, -0.055f, -0.125f, -0.15f, -0.055f, -0.125f,
        0.14f, 0.151f, -0.120f, -0.14f, 0.151f, -0.120f,
    };
    const uint16_t quad_idx[6] = {0u, 1u, 2u, 1u, 3u, 2u};
    RecompD3dPresenterDrawCommand bow_draw = make_draw(bow_verts, 4u, quad_idx, 6u);
    bow_draw.has_texture = true;
    const float bow_mat[17] = {
        2.0f, 0.0f, 0.0f, 1.0f, 2.0f, 1.0f, 0.0f, 1.0f,
        4.1f, 1.0f, 1.3f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 10.0f,
    };
    CHECK(!recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &bow_draw, bow_mat, NULL));
    CHECK(submitted.count == 0u);

    /* A low collar with a different material is hidden. */
    const float collar_verts[4 * 3] = {
        0.12f, -0.05f, 0.0f, -0.12f, -0.05f, 0.0f,
        0.10f, 0.02f, 0.0f, -0.10f, 0.02f, 0.0f,
    };
    RecompD3dPresenterDrawCommand collar_draw = make_draw(collar_verts, 4u, quad_idx, 6u);
    collar_draw.has_texture = true;
    const float collar_mat[17] = {
        0.8f, 0.5f, 0.25f, 1.0f, 0.6f, 0.4f, 0.2f, 1.0f,
        0.8f, 0.5f, 0.25f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 10.0f,
    };
    CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &collar_draw, collar_mat, NULL));

    /* Face-material neck skin wholly below the jaw is hidden too. */
    const float neck_verts[3 * 3] = {
        0.12f, 0.0f, 0.0f, 0.10f, 0.04f, 0.0f, 0.14f, 0.04f, 0.0f,
    };
    RecompD3dPresenterDrawCommand neck_draw = make_draw(neck_verts, 3u, dummy_idx, 3u);
    neck_draw.has_texture = true;
    neck_draw.directional.enabled = true;
    CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &neck_draw, face_mat, NULL));
    return 0;
}

static int test_tag_partner_actor_side_mapping(void)
{
    set_env_var("RECOMP_COSTUME_NATIVE_HANDS", "");
    recomp_costume_inject_install();

    RecompCostumePart parts[2];
    float dummy_fist[9] = {0};
    float dummy_skinned[24] = {0};
    uint16_t dummy_idx[3] = {0, 1, 2};
    RecompCostumeAsset suit = make_suit_asset(parts, dummy_fist, dummy_skinned, dummy_idx);
    const float verts[9] = {0};
    const RecompD3dPresenterDrawCommand body_draw = make_draw(verts, 3u, dummy_idx, 3u);

    /* Four Tag Battle fighters: P1/P3 on team 0 (slots 0/2), P2/P4 on team 1 (slots 1/3). */
    memset(guest_ram, 0, TEST_RAM_SIZE);
    setup_slot(0u, 0u, 0x05u, 0u, 1u, 2u, 8u, 9u); /* P1 Kasumi */
    setup_slot(1u, 1u, 0x07u, 0u, 1u, 2u, 8u, 9u); /* P2 Helena */
    setup_slot(2u, 2u, 0x14u, 0u, 1u, 2u, 8u, 9u); /* P3 Christie */
    setup_slot(3u, 3u, 0x0du, 0u, 1u, 2u, 8u, 9u); /* P4 Ayane */

    use_team_assets = true;
    stub_team_assets[0] = NULL;
    stub_team_assets[1] = &suit;

    /* Tag intro/outro draws the partner pose actor as fighter index 2 even
       for side 1 (P4): bone bank 2 with the active actor record naming side 1.
       It must resolve to fight/menu bank 3 (team 1) and draw P4's suit,
       not bank 2 (team 0, where Ayane is unset and stock wins). */
    *recomp_memory(ADDR_GAME_TAG_MATCH, 1u) = 1u;
    *recomp_memory(ADDR_TAG_ACTOR + 4u, 1u) = 1u;
    *recomp_memory(ADDR_TAG_ACTOR + 5u, 1u) = 1u;
    *recomp_memory(ADDR_CUR_SLOT, 1u) = 3u;
    *recomp_memory(ADDR_CUR_FIGHTER, 1u) = 2u;
    *recomp_memory_u32_checked(ADDR_SLOT_DRAW_CTX + 3u * 0x44u + 0x28u) =
        ADDR_BONE_MATRICES + 2u * 0x800u;
    *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = slot_obj_addr(3u, 2u);
    stub_swap_counter = 40u;
    submitted.count = 0u;
    last_menu_bank = 99u;
    CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &body_draw, NULL, NULL));
    CHECK(last_menu_bank == 3u);
    /* Ayane defaults to bare suit hands: body + suit hands = 2 draws. */
    CHECK(submitted.count == 2u);
    /* Free Camera aims at physical bone bank 2 and must browse menu bank 3. */
    CHECK(recomp_costume_inject_menu_bank(2u) == 3u);

    /* Fallback matrix lookup when bone_ptr is invalid still reads physical
       bank 2 rather than remapped bank 3 while selecting menu bank 3. */
    {
        float marker2 = 22.0f, marker3 = 33.0f;
        memcpy(recomp_memory(ADDR_BONE_MATRICES + 2u * 0x800u + 12u * 4u, 4u), &marker2, 4u);
        memcpy(recomp_memory(ADDR_BONE_MATRICES + 3u * 0x800u + 12u * 4u, 4u), &marker3, 4u);
        *recomp_memory_u32_checked(ADDR_SLOT_DRAW_CTX + 3u * 0x44u + 0x28u) = 0u;
        stub_swap_counter = 44u;
        pose_log.bone0_tx = 0.0f;
        last_menu_bank = 99u;
        CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &body_draw, NULL, NULL));
        CHECK(last_menu_bank == 3u);
        CHECK(pose_log.bone0_tx == 22.0f);
        *recomp_memory_u32_checked(ADDR_SLOT_DRAW_CTX + 3u * 0x44u + 0x28u) =
            ADDR_BONE_MATRICES + 2u * 0x800u;
    }

    /* Inactive tag actor (cleared +4) with stale side 1 does not remap bank 2. */
    *recomp_memory(ADDR_TAG_ACTOR + 4u, 1u) = 0u;
    *recomp_memory(ADDR_TAG_ACTOR + 5u, 1u) = 1u;
    CHECK(recomp_costume_inject_menu_bank(2u) == 2u);

    /* Singles match (g_game_tag_match == 0) must not remap bank 2 even if a
       stage optional actor (e.g. stages 24/57) leaves g_tag_actor active on side 1. */
    *recomp_memory(ADDR_GAME_TAG_MATCH, 1u) = 0u;
    *recomp_memory(ADDR_TAG_ACTOR + 4u, 1u) = 1u;
    *recomp_memory(ADDR_TAG_ACTOR + 5u, 1u) = 1u;
    CHECK(recomp_costume_inject_menu_bank(2u) == 2u);
    *recomp_memory(ADDR_GAME_TAG_MATCH, 1u) = 1u;

    /* Side-0 partner (P3) on the same bone bank 2 stays on bank 2. */
    stub_team_assets[0] = &suit;
    *recomp_memory(ADDR_TAG_ACTOR + 4u, 1u) = 1u;
    *recomp_memory(ADDR_TAG_ACTOR + 5u, 1u) = 0u;
    *recomp_memory(ADDR_CUR_SLOT, 1u) = 2u;
    *recomp_memory(ADDR_CUR_FIGHTER, 1u) = 2u;
    *recomp_memory_u32_checked(ADDR_SLOT_DRAW_CTX + 2u * 0x44u + 0x28u) =
        ADDR_BONE_MATRICES + 2u * 0x800u;
    *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = slot_obj_addr(2u, 2u);
    stub_swap_counter = 41u;
    submitted.count = 0u;
    last_menu_bank = 99u;
    CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &body_draw, NULL, NULL));
    CHECK(last_menu_bank == 2u);
    /* Christie keeps native hands: body only = 1 draw. */
    CHECK(submitted.count == 1u);
    CHECK(recomp_costume_inject_menu_bank(2u) == 2u);

    /* The alternate tag actor selected by TAG_ACTOR_SLOT reports side 1 too. */
    *recomp_memory_u32_checked(ADDR_TAG_ACTOR_SLOT) = 1u;
    *recomp_memory(ADDR_TAG_ACTOR_ALT + 4u, 1u) = 1u;
    *recomp_memory(ADDR_TAG_ACTOR_ALT + 5u, 1u) = 1u;
    *recomp_memory(ADDR_CUR_SLOT, 1u) = 3u;
    *recomp_memory(ADDR_CUR_FIGHTER, 1u) = 2u;
    *recomp_memory_u32_checked(ADDR_SLOT_DRAW_CTX + 3u * 0x44u + 0x28u) =
        ADDR_BONE_MATRICES + 2u * 0x800u;
    *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = slot_obj_addr(3u, 2u);
    stub_swap_counter = 42u;
    submitted.count = 0u;
    last_menu_bank = 99u;
    CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &body_draw, NULL, NULL));
    CHECK(last_menu_bank == 3u);
    CHECK(submitted.count == 2u);
    CHECK(recomp_costume_inject_menu_bank(2u) == 3u);

    /* Normal active side-1 P2 draws (bone bank 1) are untouched. */
    *recomp_memory_u32_checked(ADDR_TAG_ACTOR_SLOT) = 0u;
    *recomp_memory(ADDR_CUR_SLOT, 1u) = 1u;
    *recomp_memory(ADDR_CUR_FIGHTER, 1u) = 1u;
    *recomp_memory_u32_checked(ADDR_SLOT_DRAW_CTX + 1u * 0x44u + 0x28u) =
        ADDR_BONE_MATRICES + 1u * 0x800u;
    *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = slot_obj_addr(1u, 2u);
    stub_swap_counter = 43u;
    submitted.count = 0u;
    last_menu_bank = 99u;
    CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &body_draw, NULL, NULL));
    CHECK(last_menu_bank == 1u);
    /* Helena defaults to bare suit hands: body + suit hands = 2 draws. */
    CHECK(submitted.count == 2u);

    use_team_assets = false;
    stub_team_assets[0] = stub_team_assets[1] = NULL;
    return 0;
}

static int test_story_cutscene_slot_mapping(void)
{
    set_env_var("RECOMP_COSTUME_NATIVE_HANDS", "");
    recomp_costume_inject_install();

    RecompCostumePart parts[2];
    float dummy_fist[9] = {0};
    float dummy_skinned[24] = {0};
    uint16_t dummy_idx[3] = {0, 1, 2};
    RecompCostumeAsset suit = make_suit_asset(parts, dummy_fist, dummy_skinned, dummy_idx);
    const float verts[9] = {0};
    const RecompD3dPresenterDrawCommand body_draw = make_draw(verts, 3u, dummy_idx, 3u);

    /* Story Bout 4 pre-scene 61 (Leifang vs Helena): script puts opponent
       Helena in slot 0 and story player Leifang in slot 1. P1 (team 0) owns
       the swimsuit; team 1 is stock. */
    memset(guest_ram, 0, TEST_RAM_SIZE);
    setup_slot(0u, 0u, 0x07u, 0u, 1u, 2u, 8u, 9u);  /* Helena (opponent) */
    setup_slot(1u, 1u, 0x0cu, 20u, 1u, 2u, 8u, 9u); /* Leifang (story player, straight hair) */
    *recomp_memory(ADDR_BATTLE_GAME_MODE, 1u) = 3u;
    *recomp_memory(ADDR_BATTLE_DEMO_SCENE, 1u) = 1u;
    *recomp_memory(ADDR_STORY_PLAYER_CHAR, 1u) = 0x0cu;
    *recomp_memory(ADDR_STORY_PLAYER_COS, 1u) = 20u;
    *recomp_memory(ADDR_MATCH_SIDE_HUMAN, 1u) = 1u;
    CHECK(recomp_costume_inject_menu_bank(0u) == 1u); /* Helena: opponent team */
    CHECK(recomp_costume_inject_menu_bank(1u) == 0u); /* Leifang: human team */

    use_team_assets = true;
    stub_team_assets[0] = &suit;
    stub_team_assets[1] = NULL;
    stub_swap_counter = 20u;
    submitted.count = 0u;

    /* Opponent Helena in slot 0 must route to CPU team 1 (stock), not P1 team 0. */
    *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = slot_obj_addr(0u, 2u);
    CHECK(!recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &body_draw, NULL, NULL));
    CHECK(last_menu_bank == 1u);
    CHECK(submitted.count == 0u);

    /* Story player Leifang in slot 1 must route to P1 team 0 and wear her suit. */
    *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = slot_obj_addr(1u, 2u);
    CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &body_draw, NULL, NULL));
    CHECK(last_menu_bank == 0u);
    CHECK(last_opacity_team == 0u);
    CHECK(submitted.count == 1u);

    /* P2-human Story mode (side 0 CPU, side 1 human): player in slot 0 maps to team 1. */
    memset(guest_ram, 0, TEST_RAM_SIZE);
    setup_slot(0u, 0u, 0x0cu, 0u, 1u, 2u, 8u, 9u);
    setup_slot(1u, 1u, 0x07u, 0u, 1u, 2u, 8u, 9u);
    *recomp_memory(ADDR_BATTLE_GAME_MODE, 1u) = 3u;
    *recomp_memory(ADDR_BATTLE_DEMO_SCENE, 1u) = 1u;
    *recomp_memory(ADDR_STORY_PLAYER_CHAR, 1u) = 0x0cu;
    *recomp_memory(ADDR_STORY_PLAYER_COS, 1u) = 0u;
    *recomp_memory(ADDR_MATCH_SIDE_HUMAN, 1u) = 0u;
    *recomp_memory(ADDR_MATCH_SIDE_HUMAN + MATCH_SIDE_STRIDE, 1u) = 1u;
    CHECK(recomp_costume_inject_menu_bank(0u) == 1u); /* Leifang: P2 human team */
    CHECK(recomp_costume_inject_menu_bank(1u) == 0u); /* Helena: opposing team */
    stub_team_assets[0] = NULL;
    stub_team_assets[1] = &suit;
    stub_swap_counter = 21u;
    submitted.count = 0u;

    *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = slot_obj_addr(0u, 2u);
    CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &body_draw, NULL, NULL));
    CHECK(last_menu_bank == 1u);
    CHECK(last_opacity_team == 1u);
    *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = slot_obj_addr(1u, 2u);
    CHECK(!recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &body_draw, NULL, NULL));
    CHECK(last_menu_bank == 0u);

    /* Mirror cutscene (Kasumi vs Kasumi Alpha): slot 0 matches (char, cos) and
       maps to team 0; slot 1 clone (even if same costume) maps to team 1. */
    memset(guest_ram, 0, TEST_RAM_SIZE);
    setup_slot(0u, 0u, 0x05u, 2u, 1u, 2u, 8u, 9u);
    setup_slot(1u, 1u, 0x05u, 2u, 1u, 2u, 8u, 9u);
    *recomp_memory(ADDR_BATTLE_GAME_MODE, 1u) = 3u;
    *recomp_memory(ADDR_BATTLE_DEMO_SCENE, 1u) = 1u;
    *recomp_memory(ADDR_STORY_PLAYER_CHAR, 1u) = 0x05u;
    *recomp_memory(ADDR_STORY_PLAYER_COS, 1u) = 2u;
    *recomp_memory(ADDR_MATCH_SIDE_HUMAN, 1u) = 1u;
    CHECK(recomp_costume_inject_menu_bank(0u) == 0u);
    CHECK(recomp_costume_inject_menu_bank(1u) == 1u);
    stub_team_assets[0] = &suit;
    stub_team_assets[1] = NULL;
    stub_swap_counter = 22u;
    submitted.count = 0u;

    *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = slot_obj_addr(0u, 2u);
    CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &body_draw, NULL, NULL));
    CHECK(last_menu_bank == 0u);
    *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = slot_obj_addr(1u, 2u);
    CHECK(!recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &body_draw, NULL, NULL));
    CHECK(last_menu_bank == 1u);

    /* Outside Story demo scenes (gameplay demo=0 or Versus mode=5), bank f stays untouched. */
    *recomp_memory(ADDR_BATTLE_DEMO_SCENE, 1u) = 0u;
    CHECK(recomp_costume_inject_menu_bank(0u) == 0u);
    CHECK(recomp_costume_inject_menu_bank(1u) == 1u);
    stub_swap_counter = 23u;
    *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = slot_obj_addr(1u, 2u);
    CHECK(!recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &body_draw, NULL, NULL));
    CHECK(last_menu_bank == 1u);

    use_team_assets = false;
    stub_team_assets[0] = stub_team_assets[1] = NULL;
    return 0;
}

static int test_story_cutscene_double_buffered_stale_slots(void)
{
    set_env_var("RECOMP_COSTUME_NATIVE_HANDS", "");
    recomp_costume_inject_install();

    RecompCostumePart parts[2];
    float dummy_fist[9] = {0};
    float dummy_skinned[24] = {0};
    uint16_t dummy_idx[3] = {0, 1, 2};
    RecompCostumeAsset suit = make_suit_asset(parts, dummy_fist, dummy_skinned, dummy_idx);
    const float verts[9] = {0};
    const RecompD3dPresenterDrawCommand body_draw = make_draw(verts, 3u, dummy_idx, 3u);

    /* Real DOA2U Story cutscene double-buffering (e.g. Tina B1 sc 0x53:
       s0=Leifang, s1=Tina): previous fight left player Tina in inactive
       slot 0 with non-zero XPR base and stale bone_ptr; side 0 switched to
       slot 2 for opponent Leifang and side 1 loaded player Tina in slot 3. */
    memset(guest_ram, 0, TEST_RAM_SIZE);
    setup_slot(0u, 0u, 0x01u, 0u, 1u, 2u, 8u, 9u); /* stale inactive slot 0: Tina */
    setup_slot(1u, 1u, 0x00u, 0u, 1u, 2u, 8u, 9u); /* stale inactive slot 1: prev opp */
    setup_slot(2u, 0u, 0x0cu, 4u, 1u, 2u, 8u, 9u); /* active side 0: Leifang (opp) */
    setup_slot(3u, 1u, 0x01u, 0u, 1u, 2u, 8u, 9u); /* active side 1: Tina (player) */
    *recomp_memory(ADDR_BATTLE_GAME_MODE, 1u) = 3u;
    *recomp_memory(ADDR_BATTLE_DEMO_SCENE, 1u) = 1u;
    *recomp_memory(ADDR_STORY_PLAYER_CHAR, 1u) = 0x01u;
    *recomp_memory(ADDR_STORY_PLAYER_COS, 1u) = 0u;
    *recomp_memory(ADDR_MATCH_SIDE_HUMAN, 1u) = 1u;
    *recomp_memory(ADDR_MATCH_SIDE_VISIBLE, 1u) = 1u;
    *recomp_memory(ADDR_MATCH_SIDE_BANK, 1u) = 2u;
    *recomp_memory(ADDR_MATCH_SIDE_VISIBLE + MATCH_SIDE_STRIDE, 1u) = 1u;
    *recomp_memory(ADDR_MATCH_SIDE_BANK + MATCH_SIDE_STRIDE, 1u) = 3u;

    /* Free Camera lookup by physical fighter must read active banks (2 and 3),
       ignoring stale slot 0's leftover bone_ptr=bank 0. */
    CHECK(recomp_costume_inject_menu_bank(0u) == 1u); /* Leifang (opp) -> CPU team 1 */
    CHECK(recomp_costume_inject_menu_bank(1u) == 0u); /* Tina (player) -> P1 team 0 */

    use_team_assets = true;
    stub_team_assets[0] = &suit;
    stub_team_assets[1] = NULL;
    stub_swap_counter = 60u;
    submitted.count = 0u;

    /* Opponent Leifang in active slot 2 stays stock on CPU team 1. */
    *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = slot_obj_addr(2u, 2u);
    CHECK(!recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &body_draw, NULL, NULL));
    CHECK(last_menu_bank == 1u);
    CHECK(submitted.count == 0u);

    /* Player Tina in active slot 3 must not be shadowed by stale slot 0. */
    *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = slot_obj_addr(3u, 2u);
    CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &body_draw, NULL, NULL));
    CHECK(last_menu_bank == 0u);
    CHECK(last_opacity_team == 0u);
    CHECK(submitted.count == 1u);

    /* Player on active side 0 slot 2 while stale slot 1 holds the player from
       an earlier s1 cutscene (e.g. Kasumi B5 sc 0x4b after B4 sc 0x17). */
    memset(guest_ram, 0, TEST_RAM_SIZE);
    setup_slot(0u, 0u, 0x05u, 0u, 1u, 2u, 8u, 9u); /* stale slot 0: Kasumi */
    setup_slot(1u, 1u, 0x05u, 0u, 1u, 2u, 8u, 9u); /* stale slot 1: Kasumi */
    setup_slot(2u, 0u, 0x05u, 0u, 1u, 2u, 8u, 9u); /* active side 0: Kasumi */
    setup_slot(3u, 1u, 0x03u, 0u, 1u, 2u, 8u, 9u); /* active side 1: Ein */
    *recomp_memory(ADDR_BATTLE_GAME_MODE, 1u) = 3u;
    *recomp_memory(ADDR_BATTLE_DEMO_SCENE, 1u) = 1u;
    *recomp_memory(ADDR_STORY_PLAYER_CHAR, 1u) = 0x05u;
    *recomp_memory(ADDR_STORY_PLAYER_COS, 1u) = 0u;
    *recomp_memory(ADDR_MATCH_SIDE_HUMAN, 1u) = 1u;
    *recomp_memory(ADDR_MATCH_SIDE_VISIBLE, 1u) = 1u;
    *recomp_memory(ADDR_MATCH_SIDE_BANK, 1u) = 2u;
    *recomp_memory(ADDR_MATCH_SIDE_VISIBLE + MATCH_SIDE_STRIDE, 1u) = 1u;
    *recomp_memory(ADDR_MATCH_SIDE_BANK + MATCH_SIDE_STRIDE, 1u) = 3u;
    CHECK(recomp_costume_inject_menu_bank(0u) == 0u);
    stub_swap_counter = 61u;
    submitted.count = 0u;
    *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = slot_obj_addr(2u, 2u);
    CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &body_draw, NULL, NULL));
    CHECK(last_menu_bank == 0u);

    /* Active mirror cutscene (Kasumi vs Kasumi Alpha in slots 2/3, same cos)
       still routes active side 0 to player team and active side 1 to CPU team. */
    setup_slot(3u, 1u, 0x05u, 0u, 1u, 2u, 8u, 9u);
    CHECK(recomp_costume_inject_menu_bank(0u) == 0u);
    CHECK(recomp_costume_inject_menu_bank(1u) == 1u);
    stub_swap_counter = 62u;
    submitted.count = 0u;
    *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = slot_obj_addr(3u, 2u);
    CHECK(!recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &body_draw, NULL, NULL));
    CHECK(last_menu_bank == 1u);

    /* Cleared ADDR_MATCH_SIDE_HUMAN falls back to g_match_kept_side (0x8a3828). */
    *recomp_memory(ADDR_MATCH_SIDE_HUMAN, 1u) = 0u;
    *recomp_memory(ADDR_MATCH_SIDE_HUMAN + MATCH_SIDE_STRIDE, 1u) = 0u;
    *recomp_memory(ADDR_STORY_KEPT_SIDE, 1u) = 1u;
    CHECK(recomp_costume_inject_menu_bank(0u) == 1u);
    CHECK(recomp_costume_inject_menu_bank(1u) == 0u);

    use_team_assets = false;
    stub_team_assets[0] = stub_team_assets[1] = NULL;
    return 0;
}

static int test_story_menu_bank_lookup_by_bone_bank(void)
{
    recomp_costume_inject_install();

    /* Free camera aims at a fighter bone bank, not a slot index: put Leifang
       (story player) in slot 0 using bone bank 1 and Helena in slot 1 using
       bone bank 0. Routing must follow each slot's bone bank. */
    memset(guest_ram, 0, TEST_RAM_SIZE);
    setup_slot(0u, 1u, 0x0cu, 20u, 1u, 2u, 8u, 9u);
    setup_slot(1u, 0u, 0x07u, 0u, 1u, 2u, 8u, 9u);
    *recomp_memory(ADDR_BATTLE_GAME_MODE, 1u) = 3u;
    *recomp_memory(ADDR_BATTLE_DEMO_SCENE, 1u) = 1u;
    *recomp_memory(ADDR_STORY_PLAYER_CHAR, 1u) = 0x0cu;
    *recomp_memory(ADDR_STORY_PLAYER_COS, 1u) = 20u;
    *recomp_memory(ADDR_MATCH_SIDE_HUMAN, 1u) = 1u;
    CHECK(recomp_costume_inject_menu_bank(1u) == 0u);
    CHECK(recomp_costume_inject_menu_bank(0u) == 1u);
    CHECK(recomp_costume_inject_menu_bank(2u) == 2u);

    /* The same with both sides drawn: side 1's slot 1 does not draw bank 1. */
    *recomp_memory(ADDR_MATCH_SIDE_VISIBLE, 1u) = 1u;
    *recomp_memory(ADDR_MATCH_SIDE_BANK, 1u) = 0u;
    *recomp_memory(ADDR_MATCH_SIDE_VISIBLE + MATCH_SIDE_STRIDE, 1u) = 1u;
    *recomp_memory(ADDR_MATCH_SIDE_BANK + MATCH_SIDE_STRIDE, 1u) = 1u;
    CHECK(recomp_costume_inject_menu_bank(1u) == 0u);
    CHECK(recomp_costume_inject_menu_bank(0u) == 1u);

    /* A mirror scene: side 0 stays the player and the copy on bank 0 the CPU. */
    setup_slot(1u, 0u, 0x0cu, 20u, 1u, 2u, 8u, 9u);
    CHECK(recomp_costume_inject_menu_bank(1u) == 0u);
    CHECK(recomp_costume_inject_menu_bank(0u) == 1u);

    *recomp_memory(ADDR_BATTLE_DEMO_SCENE, 1u) = 0u;
    CHECK(recomp_costume_inject_menu_bank(1u) == 1u);
    CHECK(recomp_costume_inject_menu_bank(0u) == 0u);
    return 0;
}

static int test_relight_consistent_across_trigger_materials(void)
{
    set_env_var("RECOMP_COSTUME_NATIVE_HANDS", "");
    recomp_costume_inject_install();

    /* Two parts: part 0 is skin (flags=0), part 1 is cloth (flags=16, Bloody Mary material). */
    RecompCostumePart parts[2];
    float dummy_skinned[24] = {0};
    uint16_t dummy_idx[3] = {0, 1, 2};
    memset(parts, 0, sizeof parts);
    const float skin_default_mat[17] = {
        1.0f, 1.0f, 1.0f, 1.0f,
        1.0f, 1.0f, 1.0f, 1.0f,
        0.2f, 0.2f, 0.2f, 1.0f,
        0.0f, 0.0f, 0.0f, 1.0f,
        10.0f
    };
    const float cloth_mat[17] = {
        1.0f, 1.0f, 1.0f, 1.0f,
        1.0f, 1.0f, 1.0f, 1.0f,
        1.791f, 1.689f, 1.825f, 1.0f,
        0.0f, 0.0f, 0.0f, 1.0f,
        20.0f
    };
    for (unsigned i = 0; i < 2u; ++i) {
        parts[i].primitive = 4u;
        parts[i].vertex_count = 3u;
        parts[i].index_count = 3u;
        parts[i].texture = -1;
        parts[i].world_count = 1u;
        parts[i].bones[0] = 0u;
        parts[i].skinned = dummy_skinned;
        parts[i].indices = dummy_idx;
        parts[i].has_material = true;
    }
    memcpy(parts[0].material, skin_default_mat, sizeof skin_default_mat);
    parts[1].flags = 16u; /* cloth */
    memcpy(parts[1].material, cloth_mat, sizeof cloth_mat);

    RecompCostumeAsset asset;
    memset(&asset, 0, sizeof asset);
    asset.part_count = 2u;
    asset.parts = parts;
    stub_asset = &asset;

    /* Identical stage lighting (e.g. White Storm) for both fighters. */
    RecompD3d8SceneLights raw;
    memset(&raw, 0, sizeof raw);
    raw.valid = true;
    raw.specular_enabled = true;
    raw.scene_ambient[0] = 0.25f; raw.scene_ambient[1] = 0.30f; raw.scene_ambient[2] = 0.35f;
    raw.light_ambient[0][0] = 0.10f; raw.light_ambient[0][1] = 0.12f; raw.light_ambient[0][2] = 0.14f;
    raw.light_specular[0][0] = 0.20f; raw.light_specular[0][1] = 0.22f; raw.light_specular[0][2] = 0.30f;

    /* Helena COS. 1 triggering sub-mesh (pow=15) vs Leifang COS. 1 matte/high-pow sub-mesh
       (zero ambient & specular, pow=30). */
    const float helena_trigger[17] = {
        1.0f, 1.0f, 1.0f, 1.0f,
        0.8f, 0.8f, 0.8f, 1.0f,
        0.5f, 0.5f, 0.5f, 1.0f,
        0.0f, 0.0f, 0.0f, 1.0f,
        15.0f
    };
    const float leifang_matte_trigger[17] = {
        1.0f, 1.0f, 1.0f, 1.0f,
        0.0f, 0.0f, 0.0f, 1.0f,
        0.0f, 0.0f, 0.0f, 1.0f,
        0.0f, 0.0f, 0.0f, 1.0f,
        30.0f
    };
    const float leifang_head_skin[17] = {
        1.05f, 0.98f, 0.92f, 1.0f,
        0.95f, 0.90f, 0.85f, 1.0f,
        0.30f, 0.28f, 0.25f, 1.0f,
        0.05f, 0.04f, 0.03f, 1.0f,
        12.0f
    };

    const float verts[9] = {0};
    RecompD3dPresenterDrawCommand d_hel = make_draw(verts, 3u, dummy_idx, 3u);
    d_hel.directional.enabled = true;
    d_hel.directional.count = 1u;
    d_hel.directional.view[2] = 1.0f;
    d_hel.directional.view[3] = 15.0f;
    for (unsigned c = 0; c < 3u; ++c) {
        d_hel.directional.ambient_emissive[c] = helena_trigger[12 + c] + helena_trigger[4 + c] * raw.scene_ambient[c];
        d_hel.directional.ambient[0][c] = raw.light_ambient[0][c] * helena_trigger[4 + c];
        d_hel.directional.specular[0][c] = raw.light_specular[0][c] * helena_trigger[8 + c];
    }

    RecompD3dPresenterDrawCommand d_lei = make_draw(verts, 3u, dummy_idx, 3u);
    d_lei.directional.enabled = true;
    d_lei.directional.count = 1u;
    d_lei.directional.view[2] = 1.0f;
    d_lei.directional.view[3] = 30.0f; /* and ambient/specular are 0 because trigger is matte! */

    /* Head draw for Leifang so skin_material captures her head skin tone. */
    const float head_verts[9] = {0.0f, 0.12f, 0.0f, 0.05f, 0.15f, 0.0f, -0.05f, 0.15f, 0.0f};
    RecompD3dPresenterDrawCommand d_lei_head = make_draw(head_verts, 3u, dummy_idx, 3u);
    d_lei_head.has_texture = true;
    d_lei_head.directional.enabled = true;

    memset(guest_ram, 0, TEST_RAM_SIZE);
    setup_slot(0u, 0u, 0x07u, 0u, 1u, 2u, 8u, 9u); /* Helena */
    setup_slot(1u, 1u, 0x0cu, 0u, 1u, 2u, 8u, 9u); /* Leifang */
    stub_swap_counter = 30u;
    submitted.count = 0u;

    *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = slot_obj_addr(1u, 1u);
    CHECK(!recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &d_lei_head, leifang_head_skin, &raw));

    *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = slot_obj_addr(0u, 2u);
    CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &d_hel, helena_trigger, &raw));
    *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = slot_obj_addr(1u, 2u);
    CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &d_lei, leifang_matte_trigger, &raw));

    CHECK(submitted.count == 4u);
    const RecompD3dDirectionalLighting *hel_cloth = &submitted.draws[1].directional;
    const RecompD3dDirectionalLighting *lei_skin = &submitted.draws[2].directional;
    const RecompD3dDirectionalLighting *lei_cloth = &submitted.draws[3].directional;

    /* Cloth lighting (including specular power 20.0) must be identical on Helena and Leifang
       even though Helena's trigger had pow=15 and Leifang's was matte pow=30. */
    CHECK(approx(hel_cloth->view[3], 20.0f) && approx(lei_cloth->view[3], 20.0f));
    for (unsigned c = 0; c < 3u; ++c) {
        CHECK(approx(hel_cloth->ambient_emissive[c], raw.scene_ambient[c]));
        CHECK(approx(lei_cloth->ambient_emissive[c], raw.scene_ambient[c]));
        CHECK(approx(hel_cloth->ambient[0][c], raw.light_ambient[0][c]));
        CHECK(approx(lei_cloth->ambient[0][c], raw.light_ambient[0][c]));
        CHECK(approx(hel_cloth->specular[0][c], raw.light_specular[0][c] * cloth_mat[8 + c]));
        CHECK(approx(lei_cloth->specular[0][c], raw.light_specular[0][c] * cloth_mat[8 + c]));
    }
    /* Skin part preserves Leifang's captured head skin material (including pow=12.0). */
    CHECK(approx(lei_skin->view[3], 12.0f));
    CHECK(approx(lei_skin->material_diffuse[0], 1.05f) && approx(lei_skin->material_diffuse[2], 0.92f));

    /* Fallback path without scene_lights (NULL) still updates view[3] from suit material. */
    stub_swap_counter = 31u;
    submitted.count = 0u;
    *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = slot_obj_addr(0u, 2u);
    CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &d_hel, helena_trigger, NULL));
    CHECK(submitted.count == 2u);
    CHECK(approx(submitted.draws[1].directional.view[3], 20.0f));

    /* A lined skirt's layers are drawn from their front only, in a mirror too. */
    parts[1].one_sided = true;
    float perspective[16], mirror[16];
    memcpy(perspective, kIdentity, sizeof perspective);
    memcpy(mirror, kIdentity, sizeof mirror);
    perspective[11] = 1.0f;
    perspective[15] = 0.0f;
    mirror[0] = -1.0f;
    for (unsigned mirrored = 0u; mirrored < 2u; ++mirrored) {
        ++stub_swap_counter;
        submitted.count = 0u;
        CHECK(recomp_costume_inject_draw(0u, kIdentity, mirrored ? mirror : kIdentity, perspective, &d_hel, helena_trigger, NULL));
        CHECK(submitted.count == 2u && submitted.draws[0].cull_mode == RECOMP_D3D_CULL_NONE);
        CHECK(submitted.draws[1].cull_mode == (mirrored ? RECOMP_D3D_CULL_CLOCKWISE : RECOMP_D3D_CULL_COUNTER_CLOCKWISE));
    }

    stub_asset = NULL;
    return 0;
}

static int test_synctest_replay_redraws_same_present(void)
{
    set_env_var("RECOMP_COSTUME_NATIVE_HANDS", "");
    recomp_costume_inject_install();
    setup_slot0(0x05u, 0u, 1u, 2u, 24u, 37u);

    RecompCostumePart parts[2];
    float dummy_fist[9] = {0};
    float dummy_skinned[24] = {0};
    uint16_t dummy_idx[3] = {0, 1, 2};
    RecompCostumeAsset asset = make_suit_asset(parts, dummy_fist, dummy_skinned, dummy_idx);
    stub_asset = &asset;

    const float verts[9] = {0};
    const RecompD3dPresenterDrawCommand body_draw = make_draw(verts, 3u, dummy_idx, 3u);
    *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = obj_addr(2u);

    /* First run of frame 40 draws Kasumi's suit body and bare hands once; a second body draw in the same frame deduplicates. */
    stub_swap_counter = 40u;
    submitted.count = 0u;
    memset(&pose_log, 0, sizeof pose_log);
    CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &body_draw, NULL, NULL));
    CHECK(submitted.count == 2u && pose_log.calls == 1u);
    submitted.count = 0u;
    CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &body_draw, NULL, NULL));
    CHECK(submitted.count == 0u && pose_log.calls == 1u);

    /* Frames the rewind will abandon clench both hands. */
    const float fist_r[6] = {0.0f, 0.0f, 0.0f, 0.09f, 0.0f, 0.0f};
    const float fist_l[6] = {0.0f, 0.0f, 0.0f, -0.09f, 0.0f, 0.0f};
    const RecompD3dPresenterDrawCommand r_draw = make_draw(fist_r, 2u, dummy_idx, 2u);
    const RecompD3dPresenterDrawCommand l_draw = make_draw(fist_l, 2u, dummy_idx, 2u);
    for (stub_swap_counter = 41u; stub_swap_counter <= 42u; ++stub_swap_counter) {
        *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = obj_addr(24u);
        CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &r_draw, NULL, NULL));
        *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = obj_addr(37u);
        CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &l_draw, NULL, NULL));
    }
    *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = obj_addr(2u);
    CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &body_draw, NULL, NULL));
    CHECK(approx(pose_log.fist[0], 1.0f) && approx(pose_log.fist[1], 1.0f));

    /* SyncTest rewinds swap_counter to 40: resetting the present cache lets the
       replay draw the suit again, without the abandoned frames' hand closure. */
    stub_swap_counter = 40u;
    recomp_costume_inject_reset_present_cache();
    submitted.count = 0u;
    CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &body_draw, NULL, NULL));
    CHECK(submitted.count == 2u && pose_log.calls == 5u);
    CHECK(approx(pose_log.fist[0], 0.0f) && approx(pose_log.fist[1], 0.0f));

    stub_asset = NULL;
    return 0;
}

static int test_story_hand_props_passthrough(void)
{
    set_env_var("RECOMP_COSTUME_NATIVE_HANDS", "");
    recomp_costume_inject_install();
    setup_slot0(0x07u, 0u, 1u, 2u, 8u, 9u); /* Helena COS. 1 */

    /* Populate stock Helena kind=8 locket (objs 35, 36, 38) and kind=3/0xfe bone-11 rose (obj 31). */
    const uint32_t phys = ADDR_SLOT_PHYSICS;
    const uint32_t k8_data = 0x00500000u;
    const uint32_t r0_data = 0x00500100u;
    const uint32_t r1_data = 0x00500140u;
    *recomp_memory(phys + 0x05u, 1u) = 1u; /* 1 extra */
    *recomp_memory(phys + 0x25f0u, 1u) = 8u; /* kind 8 */
    *recomp_memory_u32_checked(phys + 0x25f0u + 0x10u) = k8_data;
    *recomp_memory_u16_checked(k8_data + 0x02u) = 35u;
    *recomp_memory_u16_checked(k8_data + 0x1au) = 36u;
    *recomp_memory_u16_checked(k8_data + 0x32u) = 38u;

    *recomp_memory(phys + 0x0bu, 1u) = 1u; /* 1 0xFE group */
    *recomp_memory(phys + 0xf718u, 1u) = 3u; /* kind 3 */
    *recomp_memory_u32_checked(phys + 0xf718u + 4u) = r0_data;
    *recomp_memory_u32_checked(phys + 0xf718u + 8u) = r1_data;
    *recomp_memory_u16_checked(r0_data) = 31u;
    *recomp_memory(r0_data + 2u, 1u) = 0u;
    *recomp_memory(r0_data + 3u, 1u) = 11u;
    *recomp_memory_u16_checked(r1_data) = 31u;
    *recomp_memory(r1_data + 2u, 1u) = 1u;
    *recomp_memory(r1_data + 3u, 1u) = 11u;

    const unsigned prop_objs[4] = {31u, 35u, 36u, 38u};
    for (unsigned i = 0u; i < 4u; ++i) {
        *recomp_memory_u32_checked(ADDR_SLOT_OBJECTS + prop_objs[i] * 4u) = obj_addr(prop_objs[i]);
    }

    RecompCostumePart parts[2];
    float dummy_fist[9] = {0};
    float dummy_skinned[24] = {0};
    uint16_t dummy_idx[3] = {0, 1, 2};
    RecompCostumeAsset asset = make_suit_asset(parts, dummy_fist, dummy_skinned, dummy_idx);
    stub_asset = &asset;
    stub_swap_counter = 60u;
    submitted.count = 0u;

    const float verts[9] = {0};
    const RecompD3dPresenterDrawCommand draw = make_draw(verts, 3u, dummy_idx, 3u);

    /* Every stock hand prop passes through unmodified (returns false, submits no suit draw). */
    for (unsigned i = 0u; i < 4u; ++i) {
        *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = obj_addr(prop_objs[i]);
        CHECK(!recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &draw, NULL, NULL));
    }
    CHECK(submitted.count == 0u);

    /* Body object still triggers normal swimsuit replacement. */
    *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = obj_addr(2u);
    CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &draw, NULL, NULL));
    CHECK(submitted.count == 2u);

    stub_asset = NULL;
    return 0;
}

static void setup_hand_morph_channel(unsigned slot, unsigned chan, uint32_t obj_ptr,
    bool mirror, uint32_t base_addr, uint32_t vb_addr, uint32_t vb_stride,
    const float (*rest)[3], const float (*live)[3], uint32_t count)
{
    const uint32_t set_addr = base_addr;
    const uint32_t table_addr = base_addr + 0x40u;
    const uint32_t plist_addr = base_addr + 0x80u;
    const uint32_t rest_addr = base_addr + 0x100u;
    const uint32_t ch = ADDR_HAND_MORPH_TABLE + slot * HAND_MORPH_SLOT_STRIDE +
        chan * HAND_MORPH_CHANNEL_STRIDE + HAND_MORPH_CHANNEL_OFFSET;

    *recomp_memory_u32_checked(ch + 0x00u) = set_addr;
    *recomp_memory_u32_checked(ch + 0x04u) = obj_ptr;
    *recomp_memory(ch + 0x21u, 1u) = mirror ? 1u : 0u;

    *recomp_memory_u32_checked(set_addr + 0x00u) = 14u;
    *recomp_memory_u32_checked(set_addr + 0x08u) = count;
    *recomp_memory_u32_checked(set_addr + 0x10u) = table_addr;
    *recomp_memory_u32_checked(set_addr + 0x14u) = plist_addr;
    *recomp_memory_u32_checked(table_addr) = rest_addr;

    for (uint32_t m = 0u; m < count; ++m) {
        const uint32_t dst = vb_addr + m * vb_stride;
        *recomp_memory_u32_checked(plist_addr + m * 4u) = dst;
        memcpy(recomp_memory(rest_addr + m * 12u, 12u), rest[m], 12u);
        memcpy(recomp_memory(dst, 12u), live[m], 12u);
    }
}

static int test_live_hand_morph_channels_and_fallback(void)
{
    set_env_var("RECOMP_COSTUME_NATIVE_HANDS", "");
    recomp_costume_inject_install();

    RecompCostumePart parts[2];
    float dummy_fist[9] = {0};
    float dummy_skinned[24] = {0};
    uint16_t dummy_idx[3] = {0, 1, 2};
    RecompCostumeAsset asset = make_suit_asset(parts, dummy_fist, dummy_skinned, dummy_idx);
    stub_asset = &asset;
    const float body_verts[9] = {0};
    const RecompD3dPresenterDrawCommand body_draw = make_draw(body_verts, 3u, dummy_idx, 3u);

    /* Ayane COS. 1 (ch 0x0d): bone 5 hand = obj 8, bone 11 hand = obj 20.
       DOA2U binds channel 0 unmirrored (bone 11, -X) and channel 1 mirrored (bone 5, +X). */
    setup_slot0(0x0du, 0u, 1u, 2u, 8u, 20u);
    const float rest_neg_x[4][3] = {
        {-0.155f,  0.020f,  0.005f}, /* index */
        {-0.165f,  0.005f,  0.005f}, /* middle */
        {-0.155f, -0.010f,  0.005f}, /* ring */
        {-0.135f, -0.025f,  0.005f}, /* pinky */
    };
    /* Bone 11 (left hand, -X): Ayane's two-finger ninjutsu pose. */
    const float live_l[4][3] = {
        {-0.162f,  0.018f,  0.006f},
        {-0.174f,  0.004f,  0.006f},
        {-0.102f, -0.014f,  0.032f},
        {-0.085f, -0.028f,  0.030f},
    };
    /* Bone 5 (right hand, +X mirrored): curled fist. */
    const float live_r[4][3] = {
        { 0.095f,  0.018f,  0.030f},
        { 0.092f,  0.004f,  0.032f},
        { 0.088f, -0.012f,  0.030f},
        { 0.082f, -0.026f,  0.026f},
    };
    const uint32_t l_base = 0x00520000u, l_vb = 0x80530000u; /* cached-alias VB */
    const uint32_t r_base = 0x00540000u, r_vb = 0xf0550000u; /* physical-alias VB */
    setup_hand_morph_channel(0u, 0u, obj_addr(20u), false, l_base, l_vb, 32u, rest_neg_x, live_l, 4u);
    setup_hand_morph_channel(0u, 1u, obj_addr(8u), true, r_base, r_vb, 32u, rest_neg_x, live_r, 4u);

    /* Frame 1: triggered by the body draw, live hand morphs arrive with zero 1-frame lag. */
    stub_swap_counter = 70u;
    submitted.count = 0u;
    memset(&pose_log, 0, sizeof pose_log);
    *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = obj_addr(2u);
    CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &body_draw, NULL, NULL));
    CHECK(!pose_log.keep_native_hands);
    CHECK(pose_log.has_morph);
    CHECK(pose_log.morph_count[0] == 4u && pose_log.morph_count[1] == 4u);
    CHECK(pose_log.morph_key[0] != 0ull && pose_log.morph_key[1] != 0ull);
    CHECK(pose_log.morph_key[0] != pose_log.morph_key[1]);
    /* Bone 11 (hand 1, unmirrored): exact rest & two-finger delta. */
    for (unsigned m = 0u; m < 4u; ++m) {
        for (unsigned c = 0u; c < 3u; ++c) {
            CHECK(approx(pose_log.morph_rest[1][m][c], rest_neg_x[m][c]));
            CHECK(approx(pose_log.morph_delta[1][m][c], live_l[m][c] - rest_neg_x[m][c]));
        }
    }
    /* Bone 5 (hand 0, mirrored): X negated in rest, delta = live - mirrored_rest. */
    for (unsigned m = 0u; m < 4u; ++m) {
        const float rx = -rest_neg_x[m][0];
        CHECK(approx(pose_log.morph_rest[0][m][0], rx));
        CHECK(approx(pose_log.morph_delta[0][m][0], live_r[m][0] - rx));
        CHECK(approx(pose_log.morph_delta[0][m][1], live_r[m][1] - rest_neg_x[m][1]));
        CHECK(approx(pose_log.morph_delta[0][m][2], live_r[m][2] - rest_neg_x[m][2]));
    }

    /* Frame 2: live animation updates VB positions while rest stays unchanged -> same source_key. */
    const uint64_t key_l = pose_log.morph_key[1];
    const float live_l_next[3] = {-0.140f, 0.015f, 0.012f};
    memcpy(recomp_memory(l_vb, 12u), live_l_next, 12u);
    stub_swap_counter = 71u;
    CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &body_draw, NULL, NULL));
    CHECK(pose_log.has_morph && pose_log.morph_key[1] == key_l);
    CHECK(approx(pose_log.morph_delta[1][0][0], live_l_next[0] - rest_neg_x[0][0]));

    /* Frame 3: rest pose changes at the same address -> source_key invalidates. */
    const float shifted_rest[3] = {-0.156f, 0.020f, 0.005f};
    memcpy(recomp_memory(l_base + 0x100u, 12u), shifted_rest, 12u);
    stub_swap_counter = 72u;
    CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &body_draw, NULL, NULL));
    CHECK(pose_log.has_morph && pose_log.morph_key[1] != key_l);

    /* Partial fallback: un-relocated plist (< 0x10000) drops hand 0 while keeping hand 1 live. */
    *recomp_memory_u32_checked(r_base + 0x80u) = 0x0020u;
    stub_swap_counter = 73u;
    CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &body_draw, NULL, NULL));
    CHECK(pose_log.has_morph);
    CHECK(pose_log.morph_count[0] == 0u && pose_log.morph_count[1] == 4u);

    /* Full fallback: out-of-range delta (> 0.25 m) drops hand 1 too -> NULL hand_morph. */
    const float bad_live[3] = {-1.25f, 0.0f, 0.0f};
    memcpy(recomp_memory(l_vb, 12u), bad_live, 12u);
    stub_swap_counter = 74u;
    CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &body_draw, NULL, NULL));
    CHECK(!pose_log.has_morph);

    /* Tag Battle partner actor (slot 3 using bone bank 2) must read slot 3's
       hand morph table, not bank 2's. */
    memset(guest_ram, 0, TEST_RAM_SIZE);
    setup_slot(2u, 2u, 0x05u, 0u, 1u, 2u, 8u, 20u);
    setup_slot(3u, 2u, 0x0du, 0u, 1u, 2u, 8u, 20u);
    *recomp_memory(ADDR_GAME_TAG_MATCH, 1u) = 1u;
    *recomp_memory(ADDR_TAG_ACTOR + 4u, 1u) = 1u;
    *recomp_memory(ADDR_TAG_ACTOR + 5u, 1u) = 1u;
    *recomp_memory(ADDR_CUR_SLOT, 1u) = 3u;
    *recomp_memory(ADDR_CUR_FIGHTER, 1u) = 2u;
    setup_hand_morph_channel(3u, 0u, slot_obj_addr(3u, 20u), false, l_base, l_vb, 32u, rest_neg_x, live_l, 4u);
    stub_swap_counter = 75u;
    *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = slot_obj_addr(3u, 2u);
    CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &body_draw, NULL, NULL));
    CHECK(pose_log.has_morph && pose_log.morph_count[1] == 4u && pose_log.morph_count[0] == 0u);
    CHECK(approx(pose_log.morph_delta[1][2][0], live_l[2][0] - rest_neg_x[2][0]));

    /* Native-hand fighter (Tina, ch 0x01) skips live hand morph reading. */
    setup_slot0(0x01u, 0u, 1u, 2u, 8u, 20u);
    setup_hand_morph_channel(0u, 0u, obj_addr(20u), false, l_base, l_vb, 32u, rest_neg_x, live_l, 4u);
    stub_swap_counter = 76u;
    *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = obj_addr(2u);
    CHECK(recomp_costume_inject_draw(0u, kIdentity, kIdentity, kIdentity, &body_draw, NULL, NULL));
    CHECK(pose_log.keep_native_hands && !pose_log.has_morph);

    stub_asset = NULL;
    return 0;
}

static int test_accessories_follow_the_fighters_own_draws(void)
{
    set_env_var("RECOMP_COSTUME_NATIVE_HANDS", "");
    recomp_costume_inject_install();
    CHECK(recomp_d3d8_intercept_flush_hook == recomp_costume_inject_flush);
    setup_slot0(0x05u, 0u, 1u, 2u, 8u, 20u);
    const float head_x = 0.5f;
    memcpy(recomp_memory(ADDR_BONE_MATRICES + 64u + 48u, 4u), &head_x, 4u);

    /* The mesh rides the head bone, which must not hide it as a suit's head is. */
    RecompCostumePart suit_parts[2], part;
    float dummy_fist[9] = {0}, dummy_skinned[24] = {0};
    uint16_t dummy_idx[3] = {0, 1, 2};
    RecompCostumeAsset suit = make_suit_asset(suit_parts, dummy_fist, dummy_skinned, dummy_idx);
    memset(&part, 0, sizeof part);
    part.primitive = 4u;
    part.vertex_count = part.index_count = 3u;
    part.texture = -1;
    part.world_count = 1u;
    part.bones[0] = 1u;
    part.skinned = dummy_skinned;
    part.indices = dummy_idx;
    RecompCostumeAsset item;
    memset(&item, 0, sizeof item);
    item.part_count = 1u;
    item.parts = &part;
    memset(stub_accessories, 0, sizeof stub_accessories);
    for (unsigned k = 0u; k < RECOMP_ACCESSORY_KINDS; ++k) stub_accessories[0][k] = &item;
    stub_asset = NULL;
    uint8_t *before = malloc(TEST_RAM_SIZE);
    CHECK(before != NULL);

    const float verts[9] = {0};
    const RecompD3dPresenterDrawCommand draw = make_draw(verts, 3u, dummy_idx, 3u);
    float view[16];
    memcpy(view, kIdentity, sizeof view);
    view[14] = -2.0f; /* the camera at z = 2 */
#define DRAW(object) (*recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = obj_addr(object), \
        recomp_costume_inject_draw(0u, kIdentity, view, kIdentity, &draw, NULL, NULL))

    /* Over a stock costume: its own draws stay, and the hat and glasses come after them, once. */
    stub_swap_counter = 200u;
    submitted.count = 0u;
    memset(&accessory_pose, 0, sizeof accessory_pose);
    CHECK(!DRAW(2u) && !DRAW(1u) && !DRAW(8u) && submitted.count == 0u);
    memcpy(before, guest_ram, TEST_RAM_SIZE);
    recomp_costume_inject_flush();
    CHECK(memcmp(before, guest_ram, TEST_RAM_SIZE) == 0);
    CHECK(submitted.count == 2u && accessory_pose.calls == 2u && accessory_pose.head_tx == 0.5f);
    CHECK(submitted.draws[0].interp_source.vertex_address == 0xd0100000u);
    CHECK(submitted.draws[1].interp_source.vertex_address == 0xd0200000u);
    recomp_costume_inject_flush();
    CHECK(submitted.count == 2u);
    /* The hat is scaled towards the camera, so it moves nearer and keeps its pixels. */
    const float *hat = submitted.draws[0].interp_world[0];
    CHECK(hat[0] < 0.99f && hat[0] > 0.98f && approx(hat[14], 2.0f * (1.0f - hat[0])) && approx(hat[12], 0.0f));
    CHECK(memcmp(submitted.draws[1].interp_world[0], kIdentity, sizeof kIdentity) == 0);

    /* With a suit all four, after the suit; a draw no fighter owns lets them out. */
    stub_asset = &suit;
    stub_swap_counter = 201u;
    submitted.count = 0u;
    (void)DRAW(2u);
    const unsigned worn = submitted.count;
    CHECK(worn > 0u && (submitted.draws[worn - 1u].interp_source.vertex_address & 0x00f00000u) == 0u);
    *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = 0u;
    CHECK(!recomp_costume_inject_draw(0u, kIdentity, view, kIdentity, &draw, NULL, NULL));
    CHECK(submitted.count == worn + 4u);
    CHECK(submitted.draws[worn + 3u].interp_source.vertex_address == 0xd0400000u);

    /* SyncTest draws the same present again and gets the same draws. */
    recomp_costume_inject_reset_present_cache();
    submitted.count = 0u;
    (void)DRAW(2u);
    recomp_costume_inject_flush();
    CHECK(submitted.count == worn + 4u);
    /* A replay dropped halfway leaves nothing for the next one. */
    recomp_costume_inject_reset_present_cache();
    (void)DRAW(2u);
    recomp_costume_inject_reset_present_cache();
    submitted.count = 0u;
    recomp_costume_inject_flush();
    CHECK(submitted.count == 0u);

    /* Heels bring feet, which take the place of the suit's; flat shoes do not. */
    RecompCostumePart shoe[2] = {part, part};
    shoe[0].flags = 16u;
    shoe[0].bones[0] = shoe[1].bones[0] = 3u;
    RecompCostumeAsset shoes = item;
    shoes.parts = shoe;
    stub_accessories[0][RECOMP_ACCESSORY_FEET] = &shoes;
    suit_parts[0].bones[0] = 3u;
    for (unsigned count = 1u; count <= 2u; ++count) {
        shoes.part_count = count;
        ++stub_swap_counter;
        submitted.count = 0u;
        (void)DRAW(2u);
        CHECK(submitted.count == worn + 1u - count);
        recomp_costume_inject_flush();
        CHECK(submitted.count == worn + 4u);
    }
    stub_accessories[0][RECOMP_ACCESSORY_FEET] = &item;
    suit_parts[0].bones[0] = 0u;

    /* The other fighter's first draw ends this one's. */
    setup_slot(1u, 1u, 0x07u, 0u, 1u, 2u, 8u, 9u);
    stub_asset = NULL;
    stub_swap_counter = 210u;
    submitted.count = 0u;
    CHECK(!DRAW(2u) && submitted.count == 0u);
    *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = slot_obj_addr(1u, 2u);
    CHECK(!recomp_costume_inject_draw(0u, kIdentity, view, kIdentity, &draw, NULL, NULL));
    CHECK(submitted.count == 2u);
    recomp_costume_inject_flush();
    CHECK(submitted.count == 2u);
#undef DRAW
    free(before);
    memset(stub_accessories, 0, sizeof stub_accessories);
    return 0;
}

/* A knockdown with enough damage takes the hat off; a rewind, a new round or a new hat puts it on. */
static int test_hits_knock_the_hat_off(void)
{
    recomp_costume_inject_install();
    setup_slot0(0x05u, 0u, 1u, 2u, 8u, 20u);
    *recomp_memory(ADDR_MATCH_SIDE_VISIBLE, 1u) = 1u;
    *recomp_memory(ADDR_MATCH_SIDE_BANK, 1u) = 0u;
    memcpy(recomp_memory(ADDR_BONE_MATRICES + 64u, 64u), kIdentity, sizeof kIdentity);
    float skinned[24] = {0.1f, 0.0f, 0.0f, 0, 0, 0, 0, 0, -0.1f, 0.0f, 0.1f};
    uint16_t idx[3] = {0, 1, 2};
    RecompCostumePart part;
    memset(&part, 0, sizeof part);
    part.primitive = 4u;
    part.vertex_count = part.index_count = 3u;
    part.texture = -1;
    part.skinned = skinned;
    part.indices = idx;
    RecompCostumeAsset hat;
    memset(&hat, 0, sizeof hat);
    hat.part_count = 1u;
    hat.parts = &part;
    RecompCostumeAsset other = hat;
    memset(stub_accessories, 0, sizeof stub_accessories);
    stub_accessories[0][RECOMP_ACCESSORY_HEAD] = &hat;
    stub_asset = NULL;
    const float verts[9] = {0};
    const RecompD3dPresenterDrawCommand draw = make_draw(verts, 3u, idx, 3u);
    float view[16];
    memcpy(view, kIdentity, sizeof view);
    view[14] = -2.0f;
    uint8_t *before = malloc(TEST_RAM_SIZE);
    CHECK(before != NULL);
    stub_swap_counter = 300u;
    unsigned undrawn = 0u;
    /* Worn, it is drawn nearer the camera; off, where it is. */
#define HAT_OFF(state, life, recent, motion) (*recomp_memory_u32_checked(ADDR_BATTLE_STATE) = (state), \
        *recomp_memory(ADDR_MATCH_SIDE_LIFE, 1u) = (life), *recomp_memory(ADDR_MATCH_SIDE_RECENT, 1u) = (recent), \
        *recomp_memory(ADDR_MATCH_SIDE_MOTION, 1u) = (motion), ++stub_swap_counter, submitted.count = 0u, \
        *recomp_memory_u32_checked(ADDR_G_RENDER_MODEL) = obj_addr(2u), \
        (void)recomp_costume_inject_draw(0u, kIdentity, view, kIdentity, &draw, NULL, NULL), \
        memcpy(before, guest_ram, TEST_RAM_SIZE), recomp_costume_inject_flush(), \
        undrawn += submitted.count != 1u, \
        memcmp(submitted.draws[0].interp_world[0], kIdentity, sizeof kIdentity) == 0)
    CHECK(!HAT_OFF(2u, 250u, 0u, 0u));
    CHECK(!HAT_OFF(2u, 200u, 50u, 8u)); /* hit, but on her feet */
    *recomp_memory(ADDR_MATCH_SIDE_MOVE, 1u) = 0xedu;
    CHECK(!HAT_OFF(2u, 200u, 50u, 9u));
    *recomp_memory(ADDR_MATCH_SIDE_MOVE, 1u) = 0xeeu;
    CHECK(!HAT_OFF(2u, 180u, 20u, 9u));
    CHECK(HAT_OFF(2u, 150u, 50u, 9u));
    CHECK(submitted.count == 1u && memcmp(before, guest_ram, TEST_RAM_SIZE) == 0);
    const float fell = accessory_pose.head_ty;
    CHECK(HAT_OFF(2u, 150u, 0u, 0u) && accessory_pose.head_ty != fell);
    const float held = accessory_pose.head_ty;
    *recomp_memory(ADDR_TASKS_SUSPENDED, 1u) = 1u;
    CHECK(HAT_OFF(2u, 150u, 0u, 0u) && accessory_pose.head_ty == held);
    *recomp_memory(ADDR_TASKS_SUSPENDED, 1u) = 0u;
    stub_swap_counter -= 2u; /* SyncTest draws a present again */
    CHECK(HAT_OFF(2u, 150u, 0u, 0u) && accessory_pose.head_ty == held);
    CHECK(HAT_OFF(3u, 100u, 60u, 9u)); /* knocked out */
    CHECK(HAT_OFF(2u, 150u, 0u, 0u)); /* a rewind took only the last hit back */
    CHECK(!HAT_OFF(2u, 180u, 0u, 0u)); /* and then the one that knocked it off */
    CHECK(HAT_OFF(2u, 150u, 40u, 10u)); /* thrown */
    CHECK(!HAT_OFF(2u, 250u, 40u, 10u) && !HAT_OFF(2u, 250u, 37u, 10u)); /* refilled during the throw */
    CHECK(HAT_OFF(2u, 200u, 60u, 10u)); /* and hit again */
    CHECK(!HAT_OFF(1u, 150u, 40u, 9u)); /* the next round */
    CHECK(HAT_OFF(2u, 150u, 40u, 9u));
    *recomp_memory(ADDR_TASKS_SUSPENDED, 1u) = 1u;
    stub_accessories[0][RECOMP_ACCESSORY_HEAD] = &other;
    CHECK(!HAT_OFF(2u, 150u, 0u, 0u));
    *recomp_memory(ADDR_TASKS_SUSPENDED, 1u) = 0u;
    CHECK(!HAT_OFF(2u, 150u, 40u, 9u)); /* the hit that took the last one */
    CHECK(!HAT_OFF(2u, 150u, 0u, 0u));
    *recomp_memory(ADDR_MATCH_SIDE_MOVE, 1u) = 0xedu;
    CHECK(!HAT_OFF(2u, 150u, 40u, 9u));
    *recomp_memory(ADDR_MATCH_SIDE_MOVE, 1u) = 0xeeu; /* the same hit, once it brings her down */
    CHECK(HAT_OFF(2u, 150u, 40u, 9u));
    stub_accessories[0][RECOMP_ACCESSORY_HEAD] = NULL; /* taken off and put on again */
    (void)HAT_OFF(2u, 150u, 0u, 0u);
    stub_accessories[0][RECOMP_ACCESSORY_HEAD] = &other;
    CHECK(!HAT_OFF(2u, 150u, 0u, 0u));

    /* On a stage of one height 0.5 m down, flagged cells are ground and those outside it are not:
       there it falls 1 m. The mesh lies far below, so that it lands at once. */
    for (unsigned v = 0u; v < 3u; ++v) skinned[8u * v + 1u] = -10.0f;
    float level = 0.0f;
    const uint32_t cells = 0x00100000u;
    const float grid[7] = {1.0f, 1.0f, -6.5f, -4.0f, -4.0f, 4.0f, 4.0f};
    memcpy(recomp_memory(ADDR_STAGE_GROUND, sizeof grid), grid, sizeof grid);
    *recomp_memory_u32_checked(ADDR_STAGE_GROUND + 0x20u) = 9u;
    *recomp_memory_u32_checked(ADDR_STAGE_GROUND + 0x24u) = cells;
    static const struct { uint16_t cell; bool special; float ground; } heights[] = {
        {0x0005u, false, -0.5f}, {0x1005u, false, -0.5f}, {0xe005u, false, -0.5f}, {0xe005u, true, -1.0f}, {0xf005u, false, -1.0f}};
    for (unsigned i = 0u; i < sizeof heights / sizeof heights[0]; ++i) {
        for (uint32_t c = 0u; c < 81u; ++c) {
            *recomp_memory(cells + 2u * c, 1u) = (uint8_t)heights[i].cell;
            *recomp_memory(cells + 2u * c + 1u, 1u) = (uint8_t)(heights[i].cell >> 8);
        }
        *recomp_memory_u32_checked(ADDR_STAGE_SPECIAL) = heights[i].special ? cells : 0u;
        CHECK(!HAT_OFF(1u, 150u, 0u, 0u) && HAT_OFF(2u, 150u, 40u, 9u));
        if (i == 0u) level = accessory_pose.head_ty - heights[i].ground;
        CHECK(approx(accessory_pose.head_ty - level, heights[i].ground));
    }
    CHECK(undrawn == 1u); /* only while she had none */
#undef HAT_OFF
    free(before);
    memset(stub_accessories, 0, sizeof stub_accessories);
    return 0;
}

int main(void)
{
    guest_ram = calloc(1u, TEST_RAM_SIZE);
    CHECK(guest_ram != NULL);
    if (test_bare_hands_multi_material_and_reset() != 0) { free(guest_ram); return 1; }
    if (test_native_hands_and_stock_restore() != 0) { free(guest_ram); return 1; }
    if (test_default_hand_mode() != 0) { free(guest_ram); return 1; }
    if (test_hidden_head_piece_keeps_bow_hides_collar() != 0) { free(guest_ram); return 1; }
    if (test_tag_partner_actor_side_mapping() != 0) { free(guest_ram); return 1; }
    if (test_story_cutscene_slot_mapping() != 0) { free(guest_ram); return 1; }
    if (test_story_cutscene_double_buffered_stale_slots() != 0) { free(guest_ram); return 1; }
    if (test_story_menu_bank_lookup_by_bone_bank() != 0) { free(guest_ram); return 1; }
    if (test_relight_consistent_across_trigger_materials() != 0) { free(guest_ram); return 1; }
    if (test_synctest_replay_redraws_same_present() != 0) { free(guest_ram); return 1; }
    if (test_story_hand_props_passthrough() != 0) { free(guest_ram); return 1; }
    if (test_live_hand_morph_channels_and_fallback() != 0) { free(guest_ram); return 1; }
    if (test_accessories_follow_the_fighters_own_draws() != 0) { free(guest_ram); return 1; }
    if (test_hits_knock_the_hat_off() != 0) { free(guest_ram); return 1; }
    free(guest_ram);
    return 0;
}
