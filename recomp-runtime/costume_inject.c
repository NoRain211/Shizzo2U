/* SPDX-License-Identifier: GPL-3.0-or-later */
/* DOA2U guest-RAM fighter classification and D3D8 draw intercept for DOAXBV
   swimsuits. Zero guest RAM writes (safe for rollback and SyncTest). */
#include "costume_inject.h"

#include "accessory_fall.h"
#include "costume_accessory.h"
#include "costume_asset.h"
#include "costume_menu.h"
#include "costume_pose.h"
#include "d3d8_adapter.h"
#include "d3d8_draw_adapter.h"
#include "d3d_draw_model.h"
#include "runtime.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* Verified DOA2U guest addresses (/DOA2.xbe). */
enum {
    FIGHTERS = RECOMP_COSTUME_FIGHTERS,
    TEAMS = RECOMP_COSTUME_TEAMS,
    DOA2U_BONES = RECOMP_COSTUME_DOAX_BONES,
    SLOT_OBJECTS = 128,
    MAX_PASSES = 6,

    ADDR_G_RENDER_MODEL = 0x00ea6694u, /* u32: active OBJ\0 pointer in model_draw / model_draw_flags */
    ADDR_SLOT_XPR_BASE = 0x0087cfd4u,  /* u32[4], stride 0x2c: each slot's 0x200000-byte XPR buffer */
    SLOT_XPR_STRIDE = 0x2cu,
    SLOT_XPR_SIZE = 0x200000u,
    ADDR_SLOT_OBJECTS = 0x00eb34a0u,   /* u32[4][128]: slot OBJ\0 pointers */
    ADDR_SLOT_DRAW_CTX = 0x00850738u,  /* stride 0x44: +0x08 draw_list[0], +0x14 draw_list[3], +0x28 bone_bank */
    SLOT_DRAW_CTX_STRIDE = 0x44u,
    ADDR_SLOT_INFO = 0x00850848u,      /* stride 0x10: +2 character_id, +3 costume_id */
    SLOT_INFO_STRIDE = 0x10u,
    ADDR_SLOT_PHYSICS = 0x0080b7a8u,   /* stride 0xf994: strands, cloth strands, accessories, ropes, grids */
    SLOT_PHYSICS_STRIDE = 0xf994u,
    ADDR_CUR_SLOT = 0x0085034cu,       /* u8: fighter_render_task active model slot */
    ADDR_CUR_FIGHTER = 0x008504f0u,    /* u8: fighter_render_task active fighter index */
    ADDR_TAG_ACTOR = 0x008a8c78u,      /* tag partner pose actor, active at +4, side at +5 */
    ADDR_TAG_ACTOR_ALT = 0x008a8498u,  /* alternate tag actor (select preview) */
    ADDR_TAG_ACTOR_SLOT = 0x008a9730u, /* u32: 0 uses ADDR_TAG_ACTOR, 1 the alternate */
    TAG_ACTOR_ACTIVE_OFFSET = 4u,
    TAG_ACTOR_SIDE_OFFSET = 5u,
    ADDR_GAME_TAG_MATCH = 0x0087d49du, /* u8: g_game_tag_match (nonzero in Tag Battle) */
    ADDR_BONE_MATRICES = 0x00875c20u,  /* 4 x 32 x 4x4 row-vector matrices (0x800 bytes/fighter) */
    BONE_BANK_STRIDE = 0x800u,
    ADDR_BATTLE_GAME_MODE = 0x0087cfa0u,   /* u8: 3 = Story */
    ADDR_BATTLE_DEMO_SCENE = 0x0087d5a8u,  /* u8: non-zero during in-engine story cutscenes */
    ADDR_STORY_KEPT_SIDE = 0x008a3828u,    /* u8: human side saved by battle_load_mode_settings */
    ADDR_STORY_PLAYER_CHAR = 0x008a3829u,  /* u8: story player character id */
    ADDR_STORY_PLAYER_COS = 0x008a382au,   /* u8: story player costume id */
    ADDR_MATCH_SIDE_HUMAN = 0x0087ae30u,   /* u8[2], stride 0x94: 1 when side is human */
    ADDR_MATCH_SIDE_VISIBLE = 0x0087ae50u, /* u8[2], stride 0x94: non-zero when side draws */
    ADDR_MATCH_SIDE_BANK = 0x0087ae51u,    /* u8[2], stride 0x94: active fighter model slot (0..3) */
    ADDR_MATCH_SIDE_LIFE = 0x0087ae54u,    /* i16[2], stride 0x94 */
    ADDR_MATCH_SIDE_RECENT = 0x0087ae5cu,  /* u16[2], stride 0x94: damage lately taken, which runs down between combos */
    ADDR_MATCH_SIDE_MOTION = 0x0087ae67u,  /* u8[2], stride 0x94: motion class */
    ADDR_MATCH_SIDE_MOVE = 0x0087ae62u,    /* u16[2], stride 0x94 */
    MOTION_HIT = 9u,                       /* knocked down by moves from MOVE_KNOCKED on, else hit standing */
    MOVE_KNOCKED = 0xeeu,                  /* see frame_data.c */
    MOTION_THROWN = 10u,
    MATCH_SIDE_STRIDE = 0x94u,
    ADDR_BATTLE_STATE = 0x008a3968u,       /* u32: 2 in a round, less before it, more after it */
    ADDR_TASKS_SUSPENDED = 0x008783c9u,    /* u8: non-zero while paused */
    ADDR_STAGE_GROUND = 0x00e0d690u,       /* the height grid 0x146920 reads: see game_stage_height.c */
    ADDR_STAGE_SPECIAL = 0x00e0d64cu,      /* u32: the cells whose 0xe000 tiles have no ground */
    ADDR_STAGE_SLOT = 0x008783a9u,         /* u8 index into the stage kinds below */
    ADDR_STAGE_KINDS = 0x0087cfa4u,        /* u8[2] */
    STAGE_KIND_TILED = 0x37u,              /* its grid is one tile of several */
    GAME_MODE_STORY = 3u,
    ADDR_HAND_MORPH_TABLE = 0x00852f40u,   /* 4 slots x 0xe0: two 0x70 hand morph blocks per slot */
    HAND_MORPH_SLOT_STRIDE = 0xe0u,
    HAND_MORPH_CHANNEL_STRIDE = 0x70u,
    HAND_MORPH_CHANNEL_OFFSET = 0x0cu,     /* morph_channel: +0 apv_set, +4 obj_ptr, +0x21 mirror */
    MAX_HAND_MORPH_VERTS = 8192u,
};

typedef struct SlotMap {
    uint32_t draw_list0, draw_list3;
    uint8_t character, costume;
    uint8_t phys_counts[8]; /* strand, cloth_strand, accessory, extra, rigid, rope, cloth_grid, fe_groups */
    uint64_t head_mask[2];
    uint64_t head_rigid_mask[2];
    uint64_t prop_mask[2];
    int16_t hand_obj[2];
    uint32_t obj_ptrs[SLOT_OBJECTS];
    bool obj_ptrs_loaded;
} SlotMap;

static struct {
    bool initialized;
    RecompCostumeAsset *last_asset[FIGHTERS];
    RecompCostumeFighterPose pose[FIGHTERS];
    uint32_t posed_present[FIGHTERS];
    uint32_t pass_present[FIGHTERS];
    uint32_t pass_count[FIGHTERS];
    uint64_t pass_keys[FIGHTERS][MAX_PASSES];
    bool have_lit[FIGHTERS];
    RecompD3dDirectionalLighting lit[FIGHTERS];
    float lit_material[FIGHTERS][17];
    RecompD3d8SceneLights scene_lights[FIGHTERS];
    float skin_material[FIGHTERS][17];
    uint32_t skin_indices[FIGHTERS], skin_present[FIGHTERS];
    uint8_t last_ch[FIGHTERS], last_costume[FIGHTERS];
    uint32_t slot_map_present[FIGHTERS];
    uint32_t last_lookup_present, last_model;
    int last_slot, last_obj;
    SlotMap slot_map[FIGHTERS];
} inject;

/* A pass's accessories, held until the fighter's own draws are done: lenses and
   veils blend over her face, and hats over her hair. */
static struct {
    bool waiting;
    unsigned fighter, slot, team;
    uint64_t key;
    RecompCostumeAsset *assets[RECOMP_ACCESSORY_KINDS];
    float bank[DOA2U_BONES][16];
    float view[16], projection[16], material[17];
    bool has_material;
    RecompD3dPresenterDrawCommand draw; /* its pointers are not read */
    RecompD3d8SceneLights lights;
} trailing;

/* Headwear and glasses that hits knock off, for each model slot. */
enum { FALLING = RECOMP_ACCESSORY_FACE + 1 };
static struct {
    uint32_t present;
    float head[3];
    uint16_t spent[FALLING]; /* recent damage from before it went on, or back on, which must not take it off */
    int16_t life[FALLING]; /* as the hit that took it off left it */
    const RecompCostumeAsset *asset[FALLING];
    RecompAccessoryFall item[FALLING];
} falls[FIGHTERS];

#define HAT_LIFT 0.03f /* metres nearer the camera, so hair just outside a hat stays under it */

/* Fallback hand-closure measurement and reusable live-morph scratch buffers
   for suits that draw DOAXBV's own hands. */
static struct {
    uint32_t present[FIGHTERS][2];
    bool seen[FIGHTERS][2];
    float lo[FIGHTERS][2], hi[FIGHTERS][2];
    float fist[FIGHTERS][2], flat[FIGHTERS][2];
    uint32_t morph_cap[2];
    float *morph_rest[2];
    float *morph_delta[2];
} hands;

static int native_hands_pref = -1;

static void reset_fighter_hands(unsigned fighter)
{
    for (unsigned h = 0; h < 2u; ++h) {
        hands.present[fighter][h] = 0u;
        hands.seen[fighter][h] = false;
        hands.lo[fighter][h] = 1e9f;
        hands.hi[fighter][h] = -1e9f;
        hands.fist[fighter][h] = 0.0f;
        hands.flat[fighter][h] = 0.0f;
    }
}

/* The first stock costume fits these fighters with gloves, hand armor or
   wrist bands around the hand bone. Carry over the suit's own bare hands so
   those stock pieces are not drawn over a swimsuit. Tina, Lei Fang and
   Christie have bare first-stock hands and keep DOA2U's live hands. */
static bool stock_hands_have_gear(uint8_t ch)
{
    switch (ch) {
    case 0x05u:           /* Kasumi */
    case 0x07u:           /* Helena */
    case 0x0du:           /* Ayane */
    case 0x0eu:           /* Hitomi (costume-install alias) */
    case 0x15u: return true; /* Hitomi */
    default: return false;
    }
}

static bool native_hands_enabled(uint8_t ch)
{
    if (native_hands_pref < 0) {
        const char *t = getenv("RECOMP_COSTUME_NATIVE_HANDS");
        native_hands_pref = !t || !*t ? 2 : strcmp(t, "0") == 0 ? 0 : 1;
    }
    if (native_hands_pref == 0) return false;
    if (native_hands_pref == 1) return true;
    return !stock_hands_have_gear(ch);
}

void recomp_costume_inject_reset_present_cache(void)
{
    trailing.waiting = false;
    inject.last_lookup_present = UINT32_MAX;
    for (unsigned f = 0u; f < FIGHTERS; ++f) {
        inject.posed_present[f] = UINT32_MAX;
        inject.pass_present[f] = UINT32_MAX;
        inject.pass_count[f] = 0u;
        inject.slot_map_present[f] = UINT32_MAX;
        reset_fighter_hands(f);
    }
}

void recomp_costume_inject_install(void)
{
    if (inject.initialized) {
        for (unsigned f = 0; f < FIGHTERS; ++f)
            recomp_costume_pose_free(&inject.pose[f]);
        for (unsigned h = 0u; h < 2u; ++h) {
            free(hands.morph_rest[h]);
            free(hands.morph_delta[h]);
        }
    }
    memset(&inject, 0, sizeof inject);
    memset(&hands, 0, sizeof hands);
    memset(falls, 0, sizeof falls);
    trailing.waiting = false;
    native_hands_pref = -1;
    inject.initialized = true;
    inject.last_lookup_present = UINT32_MAX;
    inject.last_slot = -1;
    inject.last_obj = -1;
    for (unsigned f = 0; f < FIGHTERS; ++f) {
        inject.posed_present[f] = UINT32_MAX;
        inject.pass_present[f] = UINT32_MAX;
        inject.slot_map_present[f] = UINT32_MAX;
        inject.slot_map[f].hand_obj[0] = inject.slot_map[f].hand_obj[1] = -1;
        reset_fighter_hands(f);
    }
    recomp_d3d8_set_draw_intercept(recomp_costume_menu_enabled() ? recomp_costume_inject_draw : NULL);
    recomp_d3d8_intercept_flush_hook = recomp_accessory_enabled() ? recomp_costume_inject_flush : NULL;
}

static bool neckwear(const RecompD3dPresenterDrawCommand *d)
{
    if (!d->vertex_bytes || !d->index_bytes || d->vertex_stride < 12 || !d->index_count || d->index_count > 3000)
        return false;
    const uint8_t *v = d->vertex_bytes;
    const uint16_t *idx = d->index_bytes;
    for (uint32_t i = 0; i < d->index_count; ++i) {
        if (idx[i] >= d->vertex_count) return false;
        float p[3];
        memcpy(p, v + (size_t)idx[i] * d->vertex_stride, sizeof p);
        if (p[1] > 0.05f || p[1] < -0.04f || p[0] * p[0] + p[2] * p[2] > 0.09f * 0.09f) return false;
    }
    return true;
}

static bool hidden_head_piece(const RecompD3dPresenterDrawCommand *d, const float *material, const float *face)
{
    if (!material || !d->has_texture || d->blend.blend_enable) return false;
    if (!d->vertex_bytes || !d->index_bytes || d->vertex_stride < 12) return false;
    bool same = true;
    for (unsigned c = 0; c < 8 && same; ++c) same = fabsf(material[c] - face[c]) < 1e-3f;
    const uint8_t *v = d->vertex_bytes;
    const uint16_t *idx = d->index_bytes;
    float low = INFINITY, high = -INFINITY;
    for (uint32_t i = 0; i < d->index_count; ++i) {
        if (idx[i] >= d->vertex_count) continue;
        float y;
        memcpy(&y, v + (size_t)idx[i] * d->vertex_stride + 4u, sizeof y);
        low = fminf(low, y);
        high = fmaxf(high, y);
    }
    /* Opaque non-face pieces below the jaw are collars or neckwear, unless
       they rise above the neck like Helena's hair bow. */
    return same ? high < 0.06f : low < -0.02f && high < 0.10f;
}

static float ratio(float value, float template_term, float part_term)
{
    return fabsf(template_term) > 1e-4f ? value / template_term * part_term : 0.0f;
}

static void relight(RecompD3dDirectionalLighting *l, const float *t,
    const RecompD3d8SceneLights *raw, const float *material)
{
    if (!l->enabled || !material) return;
    if (raw && raw->valid) {
        for (unsigned c = 0; c < 3; ++c) {
            l->ambient_emissive[c] = material[12 + c] + material[4 + c] * raw->scene_ambient[c];
            for (unsigned i = 0; i < l->count; ++i) {
                l->ambient[i][c] = raw->light_ambient[i][c] * material[4 + c];
                l->specular[i][c] = raw->specular_enabled ? raw->light_specular[i][c] * material[8 + c] : 0.0f;
            }
        }
        l->view[3] = raw->specular_enabled ? (material[16] > 0.0f ? material[16] : 1e-6f) : 0.0f;
    } else if (t) {
        for (unsigned c = 0; c < 3; ++c) {
            const float scene = fabsf(t[4 + c]) > 1e-4f ? (l->ambient_emissive[c] - t[12 + c]) / t[4 + c] : 0.0f;
            l->ambient_emissive[c] = material[12 + c] + material[4 + c] * scene;
            for (unsigned i = 0; i < l->count; ++i) {
                l->ambient[i][c] = ratio(l->ambient[i][c], t[4 + c], material[4 + c]);
                l->specular[i][c] = ratio(l->specular[i][c], t[8 + c], material[8 + c]);
            }
        }
        if (l->view[3] > 0.0f) l->view[3] = material[16] > 0.0f ? material[16] : 1e-6f;
    } else {
        return;
    }
    memcpy(l->material_diffuse, material, 4 * sizeof(float));
}

static const float identity[16] = {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};

/* The winding on screen of a suit part's back, which a mirror turns round. */
static RecompD3dCullMode back_faces(const float m[16])
{
    const float turn = m[0] * (m[5] * m[11] - m[7] * m[9]) - m[1] * (m[4] * m[11] - m[7] * m[8]) +
        m[3] * (m[4] * m[9] - m[5] * m[8]);
    return turn > 0.0f ? RECOMP_D3D_CULL_COUNTER_CLOCKWISE : turn < 0.0f ? RECOMP_D3D_CULL_CLOCKWISE : RECOMP_D3D_CULL_NONE;
}

/* Layer 0 is the suit; an accessory's is its kind + 1. */
static void submit_fighter_pass(unsigned fighter, unsigned menu_team, bool keep_native_hands,
    unsigned layer, const float world[16], RecompCostumeAsset *a, const float *template_material, const RecompD3d8SceneLights *scene_lights,
    const float view[16], const float projection[16],
    const RecompD3dPresenterDrawCommand *template_draw)
{
    float view_projection[16], transform[16];
    recomp_costume_mat_mul(view, projection, view_projection);
    recomp_costume_mat_mul(world, view_projection, transform);
    const bool keep_head = recomp_costume_menu_keep_head();
    const int opacity = keep_head ? recomp_costume_menu_opacity(menu_team % TEAMS) : 100;
    const bool keep_hands = keep_head && keep_native_hands;
    /* Whitelist only the pass-level target, camera, depth, fog and lighting
       context so no combiner/reflection/filter state from the triggering
       DOA2U sub-mesh can leak into suit parts. */
    RecompD3dPresenterCommand base_command;
    memset(&base_command, 0, sizeof base_command);
    base_command.type = RECOMP_D3D_PRESENTER_COMMAND_DRAW;
    {
        RecompD3dPresenterDrawCommand *bd = &base_command.data.draw;
        bd->target = template_draw->target;
        bd->fighter = template_draw->fighter;
        memcpy(bd->viewport, template_draw->viewport, sizeof bd->viewport);
        memcpy(bd->screen_space_offset, template_draw->screen_space_offset, sizeof bd->screen_space_offset);
        bd->has_scissor = template_draw->has_scissor;
        memcpy(bd->scissor, template_draw->scissor, sizeof bd->scissor);
        memcpy(bd->projection, template_draw->projection, sizeof bd->projection);
        bd->depth = template_draw->depth;
        bd->directional = template_draw->directional;
        bd->fog_mode = template_draw->fog_mode;
        bd->fog_color = template_draw->fog_color;
        bd->fog_start = template_draw->fog_start;
        bd->fog_end = template_draw->fog_end;
        bd->fog_density = template_draw->fog_density;
        memcpy(bd->fog_depth, template_draw->fog_depth, sizeof bd->fog_depth);
        bd->vertex_stride = 32;
        bd->fvf = 0x112u;
        memcpy(bd->transform, transform, sizeof transform);
        memcpy(bd->view_projection, view_projection, sizeof view_projection);
        bd->has_transform = true;
        bd->cull_mode = RECOMP_D3D_CULL_NONE;
        bd->has_interp_transforms = true;
        memcpy(bd->interp_view, view, sizeof bd->interp_view);
        memcpy(bd->interp_world[0], world, sizeof identity);
        if (bd->directional.enabled) {
            memcpy(bd->directional.world_transforms[0], world, sizeof identity);
            memcpy(bd->directional.normal_transforms[0], identity, sizeof identity);
        }
        /* Always use standard Texture * Diffuse stage-0 modulation so suit parts
           never inherit unlit/fullbright or alpha-stripped stage state. */
        bd->directional.stage_mode = true;
        bd->directional.stage[1] = 1.0f;
        bd->directional.stage[3] = 1.0f;
        bd->blend.color_write_mask = 15;
    }
    for (int pass = 0; pass < (opacity < 100 ? 2 : 1); ++pass)
    for (uint32_t i = 0; i < a->part_count; ++i) {
        RecompCostumePart *p = &a->parts[i];
        if (!p->vertex_count || !p->index_count) continue;
        if (keep_head && layer == 0u && recomp_costume_part_is_head(p)) continue;
        if (keep_hands && p->fist) continue;
        if (layer == 0u && inject.pose[fighter].heels && recomp_costume_part_is_foot(p)) continue;
        const bool cloth = (p->flags & 16u) != 0, faded = cloth && opacity < 100;
        if (faded != (pass == 1) || (faded && opacity <= 0)) continue;
        RecompD3dPresenterCommand command = base_command;
        RecompD3dPresenterDrawCommand *d = &command.data.draw;
        d->primitive_type = p->primitive;
        d->index_count = p->index_count;
        d->triangle_count = recomp_d3d_draw_triangle_count(p->primitive, p->index_count);
        d->vertex_count = p->vertex_count;
        d->vertex_bytes = p->skinned;
        d->index_bytes = p->indices;
        if (p->one_sided) d->cull_mode = back_faces(d->transform);
        d->interp_source.vertex_address = 0xd0000000u | (layer << 20) | (fighter << 16) | (i & 0xffffu);
        if (d->directional.enabled) {
            const bool is_skin = recomp_costume_part_is_skin(p);
            const float *pm = is_skin && inject.skin_indices[fighter] ? inject.skin_material[fighter] :
                p->has_material ? p->material : NULL;
            relight(&d->directional, template_material, scene_lights, pm);
        }
        d->has_texture = p->texture >= 0;
        d->directional.stage[0] = d->has_texture ? 1.0f : 0.0f;
        d->directional.stage[2] = d->has_texture ? 1.0f : 0.0f;
        if (d->has_texture) {
            const RecompCostumeTexture *t = &a->textures[p->texture];
            d->texture = t->desc;
            d->texture_bytes = t->bytes;
            d->texture_byte_count = t->byte_count;
            d->palette_bytes = t->palette;
            d->palette_byte_count = t->palette_count;
        }
        if ((p->flags & 1u) || faded) {
            d->blend.blend_enable = true;
            d->blend.src_factor = RECOMP_D3D_BLEND_SRC_ALPHA;
            d->blend.dst_factor = RECOMP_D3D_BLEND_INV_SRC_ALPHA;
            d->blend.op = RECOMP_D3D_BLEND_OP_ADD;
        }
        d->depth.depth_write_enable = (p->flags & 2u) != 0 && !faded;
        if (faded) {
            d->material_alpha_mode = RECOMP_D3D_MATERIAL_ALPHA_MODULATE_TEXTURE;
            d->material_alpha = (float)opacity / 100.0f;
        }
        if (p->has_alpha_test) {
            d->depth.alpha_test_enable = p->alpha_test;
            d->depth.alpha_func = (RecompD3dCompareFunc)p->alpha_func;
            d->depth.alpha_ref = p->alpha_ref;
        } else {
            d->depth.alpha_test_enable = false;
        }
        recomp_d3d8_submit(&command);
    }
}

/* Scales the world towards the camera: the same pixels, HAT_LIFT nearer at the head. */
static void lift_to_camera(const float view[16], const float head[16], float out[16])
{
    float eye[3], distance = 0.0f;
    for (unsigned r = 0u; r < 3u; ++r) {
        eye[r] = 0.0f;
        for (unsigned c = 0u; c < 3u; ++c) eye[r] -= view[12u + c] * view[r * 4u + c];
        distance += (head[12u + r] - eye[r]) * (head[12u + r] - eye[r]);
    }
    distance = sqrtf(distance);
    const float scale = distance > 10.0f * HAT_LIFT ? 1.0f - HAT_LIFT / distance : 0.9f;
    memcpy(out, identity, sizeof identity);
    for (unsigned r = 0u; r < 3u; ++r) {
        out[r * 5u] = scale;
        out[12u + r] = eye[r] * (1.0f - scale);
    }
}

static void move_falls(void);

void recomp_costume_inject_flush(void)
{
    if (!trailing.waiting) return;
    trailing.waiting = false;
    move_falls();
    for (unsigned k = 0u; k < RECOMP_ACCESSORY_KINDS; ++k) {
        RecompCostumeAsset *a = trailing.assets[k];
        if (!a) continue;
        const bool off = k < FALLING && falls[trailing.slot].item[k].off;
        float world[16];
        if (k == RECOMP_ACCESSORY_HEAD && !off) lift_to_camera(trailing.view, trailing.bank[1], world);
        else memcpy(world, identity, sizeof world);
        /* Now, as another fighter may wear the same mesh. */
        if (off) recomp_accessory_fall_pose(&falls[trailing.slot].item[k], a);
        else recomp_costume_pose_accessory(a, trailing.bank);
        submit_fighter_pass(trailing.fighter, trailing.team, false, k + 1u, world, a,
            trailing.has_material ? trailing.material : NULL, trailing.lights.valid ? &trailing.lights : NULL,
            trailing.view, trailing.projection, &trailing.draw);
    }
}

/* A draw no fighter with a menu entry owns. */
static bool pass_by(void)
{
    recomp_costume_inject_flush();
    return false;
}

static void submit_native_hand(const RecompD3dPresenterDrawCommand *original,
    const float world[16], const float shift_xyz[3])
{
    const float shift[16] = {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        shift_xyz[0], shift_xyz[1], shift_xyz[2], 1.0f,
    };
    float seated[16];
    recomp_costume_mat_mul(shift, world, seated);
    RecompD3dPresenterCommand cmd;
    memset(&cmd, 0, sizeof cmd);
    cmd.type = RECOMP_D3D_PRESENTER_COMMAND_DRAW;
    cmd.data.draw = *original;
    recomp_costume_mat_mul(seated, original->view_projection, cmd.data.draw.transform);
    if (cmd.data.draw.has_interp_transforms)
        memcpy(cmd.data.draw.interp_world[0], seated, sizeof seated);
    if (cmd.data.draw.directional.enabled)
        memcpy(cmd.data.draw.directional.world_transforms[0], seated, sizeof seated);
    recomp_d3d8_submit(&cmd);
}

static bool guest_addr_ok(uint32_t addr, uint32_t size)
{
    uint32_t phys;
    if (addr >= RECOMP_XBOX_PHYSICAL_ALIAS && addr - RECOMP_XBOX_PHYSICAL_ALIAS < RECOMP_XBOX_RAM_SIZE)
        phys = addr - RECOMP_XBOX_PHYSICAL_ALIAS;
    else if (addr >= RECOMP_XBOX_CACHED_ALIAS && addr - RECOMP_XBOX_CACHED_ALIAS < RECOMP_XBOX_RAM_SIZE)
        phys = addr - RECOMP_XBOX_CACHED_ALIAS;
    else
        phys = addr;
    return phys >= 0x00010000u && phys <= RECOMP_XBOX_RAM_SIZE && size <= RECOMP_XBOX_RAM_SIZE - phys;
}

static void mask_set(uint64_t mask[2], uint32_t obj)
{
    if (obj < 64u) mask[0] |= 1ull << obj;
    else if (obj < SLOT_OBJECTS) mask[1] |= 1ull << (obj - 64u);
}

static bool mask_has(const uint64_t mask[2], uint32_t obj)
{
    if (obj < 64u) return (mask[0] & (1ull << obj)) != 0ull;
    if (obj < SLOT_OBJECTS) return (mask[1] & (1ull << (obj - 64u))) != 0ull;
    return false;
}

static void scan_draw_list(uint32_t list_addr, SlotMap *sm, uint64_t body_mask[2], bool record_hands)
{
    if (!guest_addr_ok(list_addr, 4u)) return;
    uint32_t p = list_addr;
    for (unsigned guard = 0; guard < 512u && guest_addr_ok(p, 1u); ++guard) {
        const uint8_t op = *recomp_memory(p++, 1u);
        if (op == 0u) break;
        if (op == 1u) {
            for (;;) {
                if (!guest_addr_ok(p, 2u)) return;
                const uint8_t bone = *recomp_memory(p, 1u);
                const uint8_t obj = *recomp_memory(p + 1u, 1u);
                p += 2u;
                if (bone == 1u) {
                    mask_set(sm->head_mask, obj);
                    mask_set(sm->head_rigid_mask, obj);
                } else if (bone == 17u || bone == 21u) {
                    mask_set(sm->head_mask, obj);
                } else {
                    mask_set(body_mask, obj);
                    if (record_hands && bone == 5u && sm->hand_obj[0] < 0)
                        sm->hand_obj[0] = (int16_t)obj;
                    else if (record_hands && bone == 11u && sm->hand_obj[1] < 0)
                        sm->hand_obj[1] = (int16_t)obj;
                }
                if (!guest_addr_ok(p, 1u) || *recomp_memory(p, 1u) != 1u) break;
                ++p;
            }
        } else if (op == 2u) {
            for (;;) {
                if (!guest_addr_ok(p, 2u)) return;
                mask_set(body_mask, *recomp_memory(p + 1u, 1u));
                p += 2u;
                if (!guest_addr_ok(p, 1u) || *recomp_memory(p, 1u) != 2u) break;
                ++p;
            }
        } else {
            break;
        }
    }
}

static void mark_strand_id(uint64_t mask[2], uint32_t hdr)
{
    if (!guest_addr_ok(hdr, 4u)) return;
    const int16_t id0 = (int16_t)*recomp_memory_u16(hdr);
    if (id0 == -1 || id0 == -2) mask_set(mask, *recomp_memory_u16(hdr + 2u));
}

static void mark_head_cloth(uint64_t mask[2], uint32_t base, uint8_t count, unsigned cap)
{
    const unsigned n = count < cap ? count : cap;
    for (unsigned i = 0; i < n; ++i) {
        const uint32_t rec = base + i * 0x7cu;
        if (*recomp_memory(rec + 2u, 1u) == 1u) mask_set(mask, *recomp_memory(rec + 4u, 1u));
    }
}

static bool update_slot_map(unsigned s, uint8_t character, uint8_t costume)
{
    const uint32_t ctx = ADDR_SLOT_DRAW_CTX + s * SLOT_DRAW_CTX_STRIDE;
    const uint32_t dl0 = *recomp_memory_u32(ctx + 0x08u);
    const uint32_t dl3 = *recomp_memory_u32(ctx + 0x14u);
    const uint32_t phys = ADDR_SLOT_PHYSICS + s * SLOT_PHYSICS_STRIDE;
    const uint8_t pc[8] = {
        *recomp_memory(phys + 0x02u, 1u), *recomp_memory(phys + 0x03u, 1u),
        *recomp_memory(phys + 0x04u, 1u), *recomp_memory(phys + 0x05u, 1u),
        *recomp_memory(phys + 0x06u, 1u), *recomp_memory(phys + 0x09u, 1u),
        *recomp_memory(phys + 0x0au, 1u), *recomp_memory(phys + 0x0bu, 1u),
    };
    SlotMap *sm = &inject.slot_map[s];
    if (sm->draw_list0 == dl0 && sm->draw_list3 == dl3 && sm->character == character &&
        sm->costume == costume && memcmp(sm->phys_counts, pc, sizeof pc) == 0)
        return false;
    memset(sm, 0, sizeof *sm);
    sm->draw_list0 = dl0;
    sm->draw_list3 = dl3;
    sm->character = character;
    sm->costume = costume;
    memcpy(sm->phys_counts, pc, sizeof pc);
    sm->hand_obj[0] = sm->hand_obj[1] = -1;
    uint64_t body_mask[2] = {0ull, 0ull};
    scan_draw_list(dl0, sm, body_mask, true);
    if (dl3 != 0u && dl3 != dl0) scan_draw_list(dl3, sm, body_mask, false);

    /* Only standalone hair strands (id0 == -1/-2) enter head_mask; non-negative
       id0 values patch an existing body object in place (e.g. Christie's chest). */
    for (unsigned i = 0; i < (pc[0] < 64u ? pc[0] : 64u); ++i) {
        const uint32_t rec = phys + 0x10u + i * 0x68u;
        if (*recomp_memory(rec + 1u, 1u) != 1u) continue;
        mark_strand_id(sm->head_mask, *recomp_memory_u32(rec + 0x50u));
        const uint32_t alt = *recomp_memory_u32(rec + 0x64u);
        if (guest_addr_ok(alt, 4u)) mark_strand_id(sm->head_mask, *recomp_memory_u32(alt));
    }
    mark_head_cloth(sm->head_mask, phys + 0x2090u, pc[1], 16u);
    mark_head_cloth(sm->head_mask, phys + 0x2b38u, pc[6], 8u);
    for (unsigned i = 0; i < (pc[2] < 8u ? pc[2] : 8u); ++i) {
        const uint32_t rec = phys + 0x2470u + i * 0x80u;
        if (*recomp_memory(rec + 2u, 1u) == 1u) mask_set(sm->head_mask, *recomp_memory_u16(rec + 0x0au));
    }
    for (unsigned i = 0; i < (pc[5] < 4u ? pc[5] : 4u); ++i) {
        const uint32_t rec = phys + 0x29f8u + i * 0xa0u;
        if (*recomp_memory(rec + 1u, 1u) != 1u && *recomp_memory(rec + 2u, 1u) != 1u) continue;
        const uint32_t hdr = *recomp_memory_u32(rec + 0x8cu);
        if (guest_addr_ok(hdr, 4u)) mask_set(sm->head_mask, *recomp_memory_u16(hdr + 2u) & 0x0fffu);
    }
    /* Keep cutscene/victory hand props (Helena's kind-8 locket+chain and
       hidden-by-default hand kind-3/0xfe props like her rose) visible when a
       DOAXBV swimsuit replaces a stock costume. */
    for (unsigned i = 0; i < (pc[3] < 5u ? pc[3] : 5u); ++i) {
        const uint32_t rec = phys + 0x25f0u + i * 0x48u;
        if (*recomp_memory(rec, 1u) != 8u) continue;
        const uint32_t data = *recomp_memory_u32(rec + 0x10u);
        if (!guest_addr_ok(data, 0x34u)) continue;
        mask_set(sm->prop_mask, *recomp_memory_u16(data + 0x02u));
        mask_set(sm->prop_mask, *recomp_memory_u16(data + 0x1au));
        mask_set(sm->prop_mask, *recomp_memory_u16(data + 0x32u));
    }
    for (unsigned i = 0; i < (pc[7] < 16u ? pc[7] : 16u); ++i) {
        const uint32_t grp = phys + 0xf718u + i * 0x24u;
        if (*recomp_memory(grp, 1u) != 3u) continue;
        const uint32_t v0 = *recomp_memory_u32(grp + 4u);
        const uint32_t v1 = *recomp_memory_u32(grp + 8u);
        if (!guest_addr_ok(v0, 4u) || !guest_addr_ok(v1, 4u)) continue;
        const uint8_t b1 = *recomp_memory(v1 + 3u, 1u);
        if (*recomp_memory(v0 + 2u, 1u) == 0u && *recomp_memory(v1 + 2u, 1u) == 1u &&
            (b1 == 5u || b1 == 11u)) {
            mask_set(sm->prop_mask, *recomp_memory_u16(v1) & 0x0fffu);
        }
    }
    /* Never keep an object that the draw list binds to a non-head body bone. */
    sm->head_mask[0] &= ~body_mask[0];
    sm->head_mask[1] &= ~body_mask[1];
    sm->prop_mask[0] &= ~body_mask[0];
    sm->prop_mask[1] &= ~body_mask[1];
    recomp_guest_load(sm->obj_ptrs, ADDR_SLOT_OBJECTS + s * SLOT_OBJECTS * 4u, sizeof sm->obj_ptrs);
    sm->obj_ptrs_loaded = true;
    return true;
}

static int find_slot_object(unsigned s, SlotMap *sm, uint32_t model)
{
    for (unsigned attempt = 0; attempt < 2u; ++attempt) {
        if (!sm->obj_ptrs_loaded || attempt == 1u) {
            recomp_guest_load(sm->obj_ptrs, ADDR_SLOT_OBJECTS + s * SLOT_OBJECTS * 4u, sizeof sm->obj_ptrs);
            sm->obj_ptrs_loaded = true;
        }
        for (unsigned i = 0; i < SLOT_OBJECTS; ++i)
            if (sm->obj_ptrs[i] == model) return (int)i;
    }
    return -1;
}

static void measure_hand_obj(unsigned fighter, unsigned hand_idx, uint32_t present,
    const RecompD3dPresenterDrawCommand *draw)
{
    if (!draw->vertex_bytes || !draw->index_bytes || draw->vertex_count == 0u || draw->vertex_stride < 12u)
        return;
    if (hands.present[fighter][hand_idx] != present) {
        if (hands.seen[fighter][hand_idx] && hands.hi[fighter][hand_idx] > hands.lo[fighter][hand_idx]) {
            /* Ignore gauntlet/cuff geometry extending behind the wrist origin
               (negative X on bone 5, positive X on bone 11) so stock hand gear
               on costumes like kas00/aya02 does not bias bare-hand finger curl. */
            const float lo = hands.lo[fighter][hand_idx];
            const float hi = hands.hi[fighter][hand_idx];
            const float x = hand_idx == 0u ? (hi - fmaxf(lo, 0.0f)) : (fminf(hi, 0.0f) - lo);
            /* x <= 0 means only cuff geometry was drawn: no finger sample,
               so keep the last one rather than snap the hand open. */
            if (x > 0.0f) {
                const float f = (0.160f - x) / (0.160f - 0.095f);
                const float fl = (x - 0.172f) / (0.180f - 0.172f);
                hands.fist[fighter][hand_idx] = f < 0.0f ? 0.0f : f > 1.0f ? 1.0f : f;
                hands.flat[fighter][hand_idx] = fl < 0.0f ? 0.0f : fl > 1.0f ? 1.0f : fl;
            }
        }
        hands.present[fighter][hand_idx] = present;
        hands.seen[fighter][hand_idx] = false;
        hands.lo[fighter][hand_idx] = 1e9f;
        hands.hi[fighter][hand_idx] = -1e9f;
    }
    /* DOA2U splits palm, fingers and hand armor across multiple material draws
       sharing one vertex buffer; union every draw's local X bounds this frame
       so fingers are not dropped after the first material. */
    const uint16_t *index = draw->index_bytes;
    float lo = hands.lo[fighter][hand_idx];
    float hi = hands.hi[fighter][hand_idx];
    bool any = false;
    for (uint32_t i = 0; i < draw->index_count; ++i) {
        if (index[i] >= draw->vertex_count) continue;
        float x;
        memcpy(&x, (const uint8_t *)draw->vertex_bytes + (size_t)index[i] * draw->vertex_stride, 4);
        if (x < lo) lo = x;
        if (x > hi) hi = x;
        any = true;
    }
    if (any) {
        hands.lo[fighter][hand_idx] = lo;
        hands.hi[fighter][hand_idx] = hi;
        hands.seen[fighter][hand_idx] = true;
    }
}

/* Reads DOA2U's live apv hand morph cloud for model slot `s` and hand `hand_idx`
   (0 = bone 5, 1 = bone 11) from fighter_apv_section_bind's channel table at
   0x00852f40 + s * 0xe0. fighter_draw updates and applies these channels before
   fighter_mesh_draw_list runs, so the guest vertex buffer already holds the
   current frame's exact morphed hand vertices. Zero guest RAM writes. */
static bool read_live_hand_morph(unsigned s, const SlotMap *sm, unsigned hand_idx,
    RecompCostumeHandMorph *out)
{
    memset(out, 0, sizeof *out);
    if (s >= FIGHTERS || hand_idx >= 2u || sm->hand_obj[hand_idx] < 0 ||
        sm->hand_obj[hand_idx] >= SLOT_OBJECTS)
        return false;
    const uint32_t want_obj = sm->obj_ptrs[sm->hand_obj[hand_idx]];
    if (want_obj == 0u) return false;

    for (unsigned k = 0u; k < 2u; ++k) {
        const uint32_t ch = ADDR_HAND_MORPH_TABLE + s * HAND_MORPH_SLOT_STRIDE +
            k * HAND_MORPH_CHANNEL_STRIDE + HAND_MORPH_CHANNEL_OFFSET;
        const uint32_t apv_set = *recomp_memory_u32(ch + 0x00u);
        const uint32_t obj_ptr = *recomp_memory_u32(ch + 0x04u);
        if (apv_set == 0u || obj_ptr != want_obj) continue;
        if (!guest_addr_ok(apv_set, 28u)) return false;

        uint32_t set[7];
        recomp_guest_load(set, apv_set, sizeof set);
        const uint32_t nshapes = set[0], npos = set[2], table_ptr = set[4], plist_ptr = set[5];
        if (nshapes == 0u || nshapes > 256u || npos == 0u || npos > MAX_HAND_MORPH_VERTS ||
            !guest_addr_ok(table_ptr, 8u) || !guest_addr_ok(plist_ptr, npos * 4u))
            return false;
        uint32_t rest_ptr = 0u;
        recomp_guest_load(&rest_ptr, table_ptr, sizeof rest_ptr);
        if (!guest_addr_ok(rest_ptr, npos * 12u)) return false;
        const bool mirror = *recomp_memory(ch + 0x21u, 1u) != 0u;

        if (npos > hands.morph_cap[hand_idx]) {
            float *nr = malloc((size_t)npos * 3u * sizeof(float));
            float *nd = malloc((size_t)npos * 3u * sizeof(float));
            if (!nr || !nd) {
                free(nr);
                free(nd);
                return false;
            }
            free(hands.morph_rest[hand_idx]);
            free(hands.morph_delta[hand_idx]);
            hands.morph_rest[hand_idx] = nr;
            hands.morph_delta[hand_idx] = nd;
            hands.morph_cap[hand_idx] = npos;
        }
        float *rest = hands.morph_rest[hand_idx];
        float *delta = hands.morph_delta[hand_idx];
        recomp_guest_load(rest, rest_ptr, (size_t)npos * 12u);

        uint64_t hash = 14695981039346656037ull;
        hash = (hash ^ npos) * 1099511628211ull;
        hash = (hash ^ (uint64_t)mirror) * 1099511628211ull;
        for (uint32_t m = 0u; m < npos; ++m) {
            uint32_t dst = 0u;
            recomp_guest_load(&dst, plist_ptr + m * 4u, sizeof dst);
            if (!guest_addr_ok(dst, 12u)) return false;
            float live[3];
            recomp_guest_load(live, dst, sizeof live);
            float *r = rest + 3u * m;
            float *d = delta + 3u * m;
            if (mirror) r[0] = -r[0];
            for (unsigned c = 0u; c < 3u; ++c) {
                if (!isfinite(r[c]) || !isfinite(live[c])) return false;
                d[c] = live[c] - r[c];
                if (fabsf(d[c]) > 0.25f) return false;
                const float rc = r[c] == 0.0f ? 0.0f : r[c];
                uint32_t bits;
                memcpy(&bits, &rc, sizeof bits);
                hash = (hash ^ bits) * 1099511628211ull;
            }
        }
        out->count = npos;
        out->source_key = hash ? hash : 1ull;
        out->rest = rest;
        out->delta = delta;
        return true;
    }
    return false;
}

static uint64_t pass_key(const RecompD3dPresenterDrawCommand *draw, const float view[16])
{
    uint64_t h = 14695981039346656037ull;
    const uint32_t tgt = draw->target.offscreen ? draw->target.color.data : 0u;
    h = (h ^ tgt) * 1099511628211ull;
    uint32_t words[16];
    memcpy(words, view, sizeof words);
    for (unsigned i = 0; i < 16u; ++i) h = (h ^ words[i]) * 1099511628211ull;
    return h;
}

/* Tag Battle intro/outro draws the partner pose actor as fighter index 2
   regardless of its side (fight_task_main 0x5c3e0 calls fighter_draw(2,0) at
   0x5c42b; tag_partner_pose_spawn 0x1102a0 stores side at g_tag_actor+5, while
   tag_actor_clear 0xee020 clears active +4 without clearing +5), so that draw's
   bone bank is 2 while the active actor record names side 1 for P2's partner
   (P4). Map it to bank 3 so P4 stays on team 1 instead of being routed to P1's
   partner bank (2). */
static unsigned tag_actor_bank(unsigned bank)
{
    if (bank == 2u && *recomp_memory(ADDR_GAME_TAG_MATCH, 1u) != 0u) {
        const uint32_t actor =
            *recomp_memory_u32(ADDR_TAG_ACTOR_SLOT) == 1u ? ADDR_TAG_ACTOR_ALT : ADDR_TAG_ACTOR;
        if (*recomp_memory(actor + TAG_ACTOR_ACTIVE_OFFSET, 1u) != 0u &&
            *recomp_memory(actor + TAG_ACTOR_SIDE_OFFSET, 1u) == 1u)
            return 3u;
    }
    return bank;
}

static unsigned physical_fighter_for_slot(unsigned s, uint32_t bone_ptr)
{
    if (bone_ptr >= ADDR_BONE_MATRICES && bone_ptr < ADDR_BONE_MATRICES + FIGHTERS * BONE_BANK_STRIDE &&
        ((bone_ptr - ADDR_BONE_MATRICES) % BONE_BANK_STRIDE) == 0u) {
        return (bone_ptr - ADDR_BONE_MATRICES) / BONE_BANK_STRIDE;
    }
    if (*recomp_memory(ADDR_CUR_SLOT, 1u) == s && *recomp_memory(ADDR_CUR_FIGHTER, 1u) < FIGHTERS)
        return *recomp_memory(ADDR_CUR_FIGHTER, 1u);
    return s;
}

static unsigned fighter_for_slot(unsigned s, uint32_t bone_ptr)
{
    return tag_actor_bank(physical_fighter_for_slot(s, bone_ptr));
}

static unsigned slot_bank(unsigned s)
{
    return fighter_for_slot(s, *recomp_memory_u32(ADDR_SLOT_DRAW_CTX + s * SLOT_DRAW_CTX_STRIDE + 0x28u));
}

static bool slot_matches_story_player(unsigned slot, uint8_t story_ch, uint8_t story_cos)
{
    if (slot >= FIGHTERS) return false;
    if (*recomp_memory_u32(ADDR_SLOT_XPR_BASE + slot * SLOT_XPR_STRIDE) == 0u) return false;
    const uint8_t och = *recomp_memory(ADDR_SLOT_INFO + slot * SLOT_INFO_STRIDE + 2u, 1u);
    const uint8_t ocos = *recomp_memory(ADDR_SLOT_INFO + slot * SLOT_INFO_STRIDE + 3u, 1u);
    return och == story_ch && ocos == story_cos;
}

/* Active model slot for side 0 or 1 from fighter_draw's own side table
   (0x87ae50 visible, 0x87ae51 bank), or -1 when hidden/unset. */
static int active_side_slot(unsigned side)
{
    if (side >= TEAMS) return -1;
    if (*recomp_memory(ADDR_MATCH_SIDE_VISIBLE + side * MATCH_SIDE_STRIDE, 1u) == 0u)
        return -1;
    const unsigned slot = *recomp_memory(ADDR_MATCH_SIDE_BANK + side * MATCH_SIDE_STRIDE, 1u);
    if (slot >= FIGHTERS ||
        *recomp_memory_u32(ADDR_SLOT_XPR_BASE + slot * SLOT_XPR_STRIDE) == 0u)
        return -1;
    return (int)slot;
}

/* The game's ground height (0x146920) without its registers and stack. */
static float stage_ground(float x, float z)
{
    struct { float cell, scale, base, min_x, min_z, max_x, max_z; uint32_t unused, stride, cells; } grid;
    recomp_guest_load(&grid, ADDR_STAGE_GROUND, sizeof grid);
    const uint8_t kind = *recomp_memory(ADDR_STAGE_KINDS + *recomp_memory(ADDR_STAGE_SLOT, 1u), 1u);
    if (grid.cells == 0u || kind == STAGE_KIND_TILED || !(grid.cell > 0.0f)) {
        /* Beneath the lower ankle of the two who fight. */
        float low = INFINITY;
        for (uint32_t b = 0u; b < 4u; ++b) {
            float y;
            recomp_guest_load(&y, ADDR_BONE_MATRICES + b % 2u * BONE_BANK_STRIDE + (b < 2u ? 3u : 9u) * 64u + 52u, sizeof y);
            low = fminf(low, y);
        }
        return low - 0.08f;
    }
    if (!(x >= grid.min_x && x <= grid.max_x && z >= grid.min_z && z <= grid.max_z)) return INFINITY;
    const uint32_t cell = (uint32_t)((x - grid.min_x) / grid.cell + 0.5f) * grid.stride +
        (uint32_t)((z - grid.min_z) / grid.cell + 0.5f);
    if (!guest_addr_ok(grid.cells + cell * 2u, 2u)) return INFINITY;
    const uint16_t height = *recomp_memory_u16(grid.cells + cell * 2u);
    /* 0xf000 is outside this part of the stage (0x145080). */
    if (height >> 12 == 0xfu || (height >> 12 == 0xeu && *recomp_memory_u32(ADDR_STAGE_SPECIAL) == grid.cells)) return INFINITY;
    return (float)(height & 0xfffu) / grid.scale + grid.base + 1.0f;
}

/* Knocks the hat and glasses off once enough damage comes with a knockdown or throw, as the game does
   its own costumes' items, and moves them. They are back on for the next round, and when the life
   that hit cost is back: Sparring refilled it, or a rewind online undid it.
   shortcut: her own draws call this, so in Tag Battle they vanish while she is tagged out; draw them
   apart from her if players mind. */
static void move_falls(void)
{
    static const uint16_t holds[FALLING] = {30u, 45u}; /* damage, of a life of 300 */
    const uint32_t present = inject.pass_present[trailing.fighter];
    const float *head = trailing.bank[1];
    if (*recomp_memory(ADDR_TASKS_SUSPENDED, 1u) != 0u) return;
    /* Once a frame; a rewind's repeats of shown frames do not move them again. */
    const int32_t since = (int32_t)(present - falls[trailing.slot].present);
    if (since <= 0) return;
    falls[trailing.slot].present = present;
    const uint32_t round = *recomp_memory_u32(ADDR_BATTLE_STATE);
    bool knocked = false;
    uint16_t recent = 0u;
    int16_t life = INT16_MIN;
    for (unsigned side = 0u; side < TEAMS; ++side) {
        if (active_side_slot(side) != (int)trailing.slot) continue;
        life = (int16_t)*recomp_memory_u16(ADDR_MATCH_SIDE_LIFE + side * MATCH_SIDE_STRIDE);
        recent = *recomp_memory_u16(ADDR_MATCH_SIDE_RECENT + side * MATCH_SIDE_STRIDE);
        const uint8_t motion = *recomp_memory(ADDR_MATCH_SIDE_MOTION + side * MATCH_SIDE_STRIDE, 1u);
        const uint16_t move = *recomp_memory_u16(ADDR_MATCH_SIDE_MOVE + side * MATCH_SIDE_STRIDE);
        knocked = round >= 2u && (motion == MOTION_THROWN || (motion == MOTION_HIT && move >= MOVE_KNOCKED));
    }
    for (unsigned k = 0u; k < FALLING; ++k) {
        RecompAccessoryFall *f = &falls[trailing.slot].item[k];
        RecompCostumeAsset *a = trailing.assets[k];
        if (!a) continue;
        uint16_t *spent = &falls[trailing.slot].spent[k];
        if (f->off && life > falls[trailing.slot].life[k]) {
            f->off = false;
            *spent = recent;
        }
        if (round < 2u) {
            f->off = false;
            *spent = 0u;
        }
        if (recent < *spent) *spent = recent;
        if (!f->off && knocked && recent >= holds[k] && recent > *spent) {
            float speed[3];
            for (unsigned c = 0u; c < 3u; ++c) speed[c] = since == 1 ? head[12u + c] - falls[trailing.slot].head[c] : 0.0f;
            const float floor = stage_ground(head[12], head[14]);
            falls[trailing.slot].life[k] = life;
            recomp_accessory_fall_start(f, a, head, speed, floor < head[13] ? floor : head[13] - 1.0f);
        }
        if (f->off) recomp_accessory_fall_step(f, a, stage_ground);
    }
    memcpy(falls[trailing.slot].head, head + 12, sizeof falls[trailing.slot].head);
}

static unsigned story_human_team(void)
{
    const uint8_t h0 = *recomp_memory(ADDR_MATCH_SIDE_HUMAN, 1u);
    const uint8_t h1 = *recomp_memory(ADDR_MATCH_SIDE_HUMAN + MATCH_SIDE_STRIDE, 1u);
    if (h0 != 0u || h1 != 0u) return (h0 == 0u && h1 != 0u) ? 1u : 0u;
    return *recomp_memory(ADDR_STORY_KEPT_SIDE, 1u) & 1u;
}

/* Story cutscenes place actors in script order rather than P1=0/P2=1 (for
   example Lei Fang's Bout 3 vs Gen Fu and Bout 4 vs Helena put Lei Fang in
   slot 1 and the opponent in slot 0). Route the story player to her human team
   and non-player cutscene actors to the opposing team so cutscenes keep the
   player's swimsuit without overwriting her team state. DOA2U double-buffers
   sides across slots 0/2 and 1/3 without clearing inactive slots' XPR pointers
   or SLOT_INFO (and preloads the upcoming fight into the inactive slot mid-
   cutscene via 0xc92c0), so mirror tie-breaking must inspect only active
   cutscene sides rather than every non-zero XPR slot below s. */
static unsigned menu_bank_for_draw(unsigned f, unsigned s, uint8_t ch, uint8_t costume)
{
    if (*recomp_memory(ADDR_BATTLE_GAME_MODE, 1u) != GAME_MODE_STORY ||
        *recomp_memory(ADDR_BATTLE_DEMO_SCENE, 1u) == 0u)
        return f;
    const uint8_t story_ch = *recomp_memory(ADDR_STORY_PLAYER_CHAR, 1u);
    const uint8_t story_cos = *recomp_memory(ADDR_STORY_PLAYER_COS, 1u);
    const unsigned human_team = story_human_team();
    bool is_player = ch == story_ch && costume == story_cos;
    if (is_player) {
        const int active0 = active_side_slot(0u);
        const int active1 = active_side_slot(1u);
        if (active0 >= 0 || active1 >= 0) {
            /* Side 0 is the player in a mirror scene, whichever bank it draws. */
            if (active0 >= 0 && (unsigned)active0 != s && slot_bank((unsigned)active0) != f &&
                slot_matches_story_player((unsigned)active0, story_ch, story_cos))
                is_player = false;
        } else {
            for (unsigned o = 0u; o < FIGHTERS; ++o) {
                if (o == s || !slot_matches_story_player(o, story_ch, story_cos)) continue;
                if (slot_bank(o) < f) { is_player = false; break; }
            }
        }
    }
    const unsigned team = is_player ? human_team : (human_team ^ 1u);
    return (f & ~1u) | team;
}

unsigned recomp_costume_inject_menu_bank(unsigned fighter)
{
    if (fighter >= FIGHTERS) return fighter;
    const unsigned resolved = tag_actor_bank(fighter);
    const int active = active_side_slot(resolved);
    /* Only if that side draws the bone bank asked for; else find the slot that does. */
    if (active >= 0 && slot_bank((unsigned)active) == resolved) {
        const unsigned s = (unsigned)active;
        const uint8_t ch = *recomp_memory(ADDR_SLOT_INFO + s * SLOT_INFO_STRIDE + 2u, 1u);
        const uint8_t costume = *recomp_memory(ADDR_SLOT_INFO + s * SLOT_INFO_STRIDE + 3u, 1u);
        return menu_bank_for_draw(resolved, s, ch, costume);
    }
    for (unsigned s = 0; s < FIGHTERS; ++s) {
        if (*recomp_memory_u32(ADDR_SLOT_XPR_BASE + s * SLOT_XPR_STRIDE) == 0u) continue;
        const uint32_t bone_ptr = *recomp_memory_u32(ADDR_SLOT_DRAW_CTX + s * SLOT_DRAW_CTX_STRIDE + 0x28u);
        if (fighter_for_slot(s, bone_ptr) != resolved) continue;
        const uint8_t ch = *recomp_memory(ADDR_SLOT_INFO + s * SLOT_INFO_STRIDE + 2u, 1u);
        const uint8_t costume = *recomp_memory(ADDR_SLOT_INFO + s * SLOT_INFO_STRIDE + 3u, 1u);
        return menu_bank_for_draw(resolved, s, ch, costume);
    }
    return resolved;
}

bool recomp_costume_inject_draw(uint32_t vertex_data, const float world[16],
    const float view[16], const float projection[16],
    const RecompD3dPresenterDrawCommand *template_draw,
    const float *template_material,
    const RecompD3d8SceneLights *scene_lights)
{
    (void)vertex_data;
    if (!recomp_costume_menu_enabled()) return false;
    const uint32_t present = recomp_d3d8_swap_counter() + 1u;
    recomp_costume_menu_poll(present);
    if (template_draw->blend.color_write_mask == 0u) return pass_by();

    const uint32_t model = *recomp_memory_u32(ADDR_G_RENDER_MODEL);
    if (model < 0x00010000u) return pass_by();
    int slot = -1;
    int obj = -1;
    bool have_cached_obj = false;
    if (inject.last_lookup_present == present && inject.last_model == model) {
        slot = inject.last_slot;
        obj = inject.last_obj;
        have_cached_obj = true;
    } else {
        for (unsigned s = 0; s < FIGHTERS; ++s) {
            const uint32_t xpr = *recomp_memory_u32(ADDR_SLOT_XPR_BASE + s * SLOT_XPR_STRIDE);
            if (xpr != 0u && model >= xpr && model - xpr < SLOT_XPR_SIZE) { slot = (int)s; break; }
        }
        inject.last_lookup_present = present;
        inject.last_model = model;
        inject.last_slot = slot;
        inject.last_obj = -1;
    }
    if (slot < 0) return pass_by();

    const unsigned s = (unsigned)slot;
    const uint8_t ch = *recomp_memory(ADDR_SLOT_INFO + s * SLOT_INFO_STRIDE + 2u, 1u);
    const uint8_t costume = *recomp_memory(ADDR_SLOT_INFO + s * SLOT_INFO_STRIDE + 3u, 1u);
    const int girl = recomp_costume_menu_girl(ch);
    if (girl < 0) return pass_by();

    const uint32_t ctx = ADDR_SLOT_DRAW_CTX + s * SLOT_DRAW_CTX_STRIDE;
    const uint32_t bone_ptr = *recomp_memory_u32(ctx + 0x28u);
    const unsigned phys = physical_fighter_for_slot(s, bone_ptr);
    const unsigned f = tag_actor_bank(phys);
    const uint32_t bank_addr = guest_addr_ok(bone_ptr, DOA2U_BONES * 64u) ?
        bone_ptr : (ADDR_BONE_MATRICES + phys * BONE_BANK_STRIDE);

    const uint64_t pk = pass_key(template_draw, view);
    if (trailing.waiting && (trailing.fighter != f || trailing.key != pk)) recomp_costume_inject_flush();

    bool slot_changed = false;
    if (inject.slot_map_present[s] != present) {
        inject.slot_map_present[s] = present;
        slot_changed = update_slot_map(s, ch, costume);
    }
    if (slot_changed || inject.last_ch[f] != ch || inject.last_costume[f] != costume) {
        reset_fighter_hands(f);
        inject.last_ch[f] = ch;
        inject.last_costume[f] = costume;
    }
    SlotMap *sm = &inject.slot_map[s];
    if (!have_cached_obj) {
        obj = find_slot_object(s, sm, model);
        inject.last_obj = obj;
    }
    const bool is_head = obj >= 0 && mask_has(sm->head_mask, (uint32_t)obj);
    const bool is_head_rigid = obj >= 0 && mask_has(sm->head_rigid_mask, (uint32_t)obj);
    if (obj >= 0 && mask_has(sm->prop_mask, (uint32_t)obj)) return false;
    const bool keep_head = recomp_costume_menu_keep_head();
    const bool keep_native_hands = native_hands_enabled(ch);
    const bool use_native_hands = keep_head && keep_native_hands;
    if (!use_native_hands && obj >= 0) {
        if (obj == sm->hand_obj[0]) measure_hand_obj(f, 0u, present, template_draw);
        if (obj == sm->hand_obj[1]) measure_hand_obj(f, 1u, present, template_draw);
    }

    const unsigned menu_bank = menu_bank_for_draw(f, s, ch, costume);
    RecompCostumeAsset *asset = recomp_costume_menu_fighter_asset(menu_bank, s, ch, girl, is_head, present);
    if (asset != inject.last_asset[f]) {
        inject.last_asset[f] = asset;
        recomp_costume_pose_reset(&inject.pose[f]);
        inject.skin_indices[f] = 0u;
        inject.skin_present[f] = 0u;
        inject.have_lit[f] = false;
        inject.scene_lights[f].valid = false;
    }
    /* Glasses and hats go with every costume. Wristwear and footwear are made
       for a suit's bare arms and feet, and would cut through gloves and boots. */
    RecompCostumeAsset *accessories[RECOMP_ACCESSORY_KINDS];
    bool accessorized = false;
    for (int k = 0; k < RECOMP_ACCESSORY_KINDS; ++k) {
        const bool fits = keep_head && (asset || k == RECOMP_ACCESSORY_HEAD || k == RECOMP_ACCESSORY_FACE);
        accessories[k] = fits ? recomp_accessory_asset(menu_bank, girl, k) : NULL;
        accessorized |= accessories[k] != NULL;
        if (k < FALLING && accessories[k] != falls[s].asset[k]) {
            falls[s].asset[k] = accessories[k];
            falls[s].item[k].off = false;
            falls[s].spent[k] = UINT16_MAX; /* all there is when it next moves */
        }
    }
    if (!asset && (!accessorized || is_head || is_head_rigid)) return false;

    if (keep_head && is_head_rigid) {
        if (neckwear(template_draw)) return true;
        if (template_draw->directional.enabled && template_material &&
            !template_draw->blend.blend_enable && template_draw->has_texture) {
            const float *m = template_material;
            bool skin = true;
            for (unsigned c = 0; c < 3; ++c)
                skin = skin && m[c] > 0.8f && m[c] < 1.4f && m[4 + c] > 0.6f && m[4 + c] < 1.5f &&
                    m[12 + c] < 0.25f;
            if (present - inject.skin_present[f] > 120u) inject.skin_indices[f] = 0u;
            if (skin && template_draw->index_count >= inject.skin_indices[f]) {
                memcpy(inject.skin_material[f], m, sizeof inject.skin_material[f]);
                inject.skin_indices[f] = template_draw->index_count;
                inject.skin_present[f] = present;
            }
        }
        if (inject.skin_present[f] && present - inject.skin_present[f] <= 120u &&
            hidden_head_piece(template_draw, template_material, inject.skin_material[f]))
            return true;
        return false;
    }
    if (keep_head && is_head) return false;

    const RecompD3dPresenterDrawCommand *original = template_draw;
    if (template_draw->directional.enabled && (template_material || (scene_lights && scene_lights->valid))) {
        inject.lit[f] = template_draw->directional;
        if (template_material) memcpy(inject.lit_material[f], template_material, sizeof inject.lit_material[f]);
        else memset(inject.lit_material[f], 0, sizeof inject.lit_material[f]);
        if (scene_lights && scene_lights->valid) inject.scene_lights[f] = *scene_lights;
        else inject.scene_lights[f].valid = false;
        inject.have_lit[f] = true;
    }

    if (asset && inject.posed_present[f] != present) {
        inject.posed_present[f] = present;
        float bones[DOA2U_BONES][16];
        recomp_guest_load(bones, bank_addr, sizeof bones);
        RecompCostumeHandMorph hand_morph[2];
        memset(hand_morph, 0, sizeof hand_morph);
        bool have_morph = false;
        if (!use_native_hands) {
            have_morph |= read_live_hand_morph(s, sm, 0u, &hand_morph[0]);
            have_morph |= read_live_hand_morph(s, sm, 1u, &hand_morph[1]);
        }
        const RecompCostumeAsset *shoes = accessories[RECOMP_ACCESSORY_FEET];
        inject.pose[f].heels = false;
        for (uint32_t i = 0; shoes && i < shoes->part_count; ++i)
            inject.pose[f].heels |= recomp_costume_part_is_foot(&shoes->parts[i]);
        recomp_costume_pose_fighter(&inject.pose[f], asset, bones, present,
            keep_head, keep_native_hands, hands.fist[f], hands.flat[f],
            have_morph ? hand_morph : NULL);
    }

    if (inject.pass_present[f] != present) {
        inject.pass_present[f] = present;
        inject.pass_count[f] = 0u;
    }
    bool seen = false;
    for (uint32_t i = 0; i < inject.pass_count[f]; ++i)
        if (inject.pass_keys[f][i] == pk) { seen = true; break; }
    if (!seen && inject.pass_count[f] < MAX_PASSES) {
        inject.pass_keys[f][inject.pass_count[f]++] = pk;
        RecompD3dPresenterDrawCommand lit_template;
        const RecompD3d8SceneLights *pass_lights = scene_lights;
        if (!template_draw->directional.enabled && inject.have_lit[f]) {
            lit_template = *template_draw;
            lit_template.directional = inject.lit[f];
            template_draw = &lit_template;
            template_material = inject.lit_material[f];
            pass_lights = inject.scene_lights[f].valid ? &inject.scene_lights[f] : NULL;
        }
        if (asset)
            submit_fighter_pass(f, menu_bank % TEAMS, keep_native_hands, 0u, identity, asset, template_material,
                pass_lights, view, projection, template_draw);
        if (accessorized) {
            trailing.waiting = true;
            trailing.fighter = f;
            trailing.slot = s;
            trailing.team = menu_bank % TEAMS;
            trailing.key = pk;
            memcpy(trailing.assets, accessories, sizeof trailing.assets);
            if (asset) memcpy(trailing.bank, inject.pose[f].bank, sizeof trailing.bank);
            recomp_guest_load(trailing.bank[1], bank_addr + 64u, 64u); /* the head is DOA2U's own */
            memcpy(trailing.view, view, sizeof trailing.view);
            memcpy(trailing.projection, projection, sizeof trailing.projection);
            trailing.has_material = template_material != NULL;
            if (template_material) memcpy(trailing.material, template_material, sizeof trailing.material);
            trailing.draw = *template_draw;
            if (pass_lights) trailing.lights = *pass_lights;
            else trailing.lights.valid = false;
        }
    }
    if (!asset) return false;

    if (keep_head && keep_native_hands && obj >= 0 &&
        (obj == sm->hand_obj[0] || obj == sm->hand_obj[1])) {
        const unsigned h = obj == sm->hand_obj[1] ? 1u : 0u;
        submit_native_hand(original, world, inject.pose[f].hand_shift[h]);
    }
    return true;
}
