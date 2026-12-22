/* SPDX-License-Identifier: GPL-3.0-or-later */
/* DOA2U guest-RAM fighter classification and D3D8 draw intercept for DOAXBV
   swimsuits. Zero guest RAM writes (safe for rollback and SyncTest). */
#include "costume_inject.h"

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
    ADDR_BONE_MATRICES = 0x00875c20u,  /* 4 x 32 x 4x4 row-vector matrices (0x800 bytes/fighter) */
    BONE_BANK_STRIDE = 0x800u,
    ADDR_BATTLE_GAME_MODE = 0x0087cfa0u,  /* u8: 3 = Story */
    ADDR_BATTLE_DEMO_SCENE = 0x0087d5a8u, /* u8: non-zero during in-engine story cutscenes */
    ADDR_STORY_PLAYER_CHAR = 0x008a3829u, /* u8: story player character id */
    ADDR_STORY_PLAYER_COS = 0x008a382au,  /* u8: story player costume id */
    ADDR_MATCH_SIDE_HUMAN = 0x0087ae30u,  /* u8[2], stride 0x94: 1 when side is human */
    MATCH_SIDE_STRIDE = 0x94u,
    GAME_MODE_STORY = 3u,
};

typedef struct SlotMap {
    uint32_t draw_list0, draw_list3;
    uint8_t character, costume;
    uint8_t phys_counts[5]; /* strand, cloth_strand, accessory, rope, cloth_grid */
    uint64_t head_mask[2];
    uint64_t head_rigid_mask[2];
    int16_t hand_obj[2];
    uint32_t obj_ptrs[SLOT_OBJECTS];
    bool obj_ptrs_loaded;
} SlotMap;

enum { HEAD_CACHE_SIZE = 64 };

typedef struct HeadCacheEntry {
    bool valid;
    uint8_t fighter;
    uint8_t slot;
    int16_t obj;
    uint32_t slot_gen;
    uint32_t vertex_count;
    uint32_t vertex_stride;
    const void *vertex_bytes;
    const void *index_bytes;
    uint32_t index_count;
    bool is_neckwear;
    bool has_hidden;
    bool is_hidden;
    uint32_t skin_gen;
    float material[17];
} HeadCacheEntry;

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
    uint32_t skin_indices[FIGHTERS], skin_present[FIGHTERS], skin_gen[FIGHTERS];
    uint8_t last_ch[FIGHTERS], last_costume[FIGHTERS];
    uint32_t slot_map_present[FIGHTERS], slot_gen[FIGHTERS];
    uint32_t last_lookup_present, last_model;
    int last_slot, last_obj;
    HeadCacheEntry head_cache[HEAD_CACHE_SIZE];
    SlotMap slot_map[FIGHTERS];
} inject;

/* Fallback hand-closure measurement used only when RECOMP_COSTUME_NATIVE_HANDS=0. */
static struct {
    uint32_t present[FIGHTERS][2];
    bool seen[FIGHTERS][2];
    float lo[FIGHTERS][2], hi[FIGHTERS][2];
    float fist[FIGHTERS][2], flat[FIGHTERS][2];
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

static bool native_hands_enabled(void)
{
    if (native_hands_pref < 0) {
        const char *t = getenv("RECOMP_COSTUME_NATIVE_HANDS");
        native_hands_pref = !(t && *t == '0');
    }
    return native_hands_pref != 0;
}

void recomp_costume_inject_install(void)
{
    if (inject.initialized) {
        for (unsigned f = 0; f < FIGHTERS; ++f)
            recomp_costume_pose_free(&inject.pose[f]);
    }
    memset(&inject, 0, sizeof inject);
    memset(&hands, 0, sizeof hands);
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
    return same ? high < 0.06f : low < -0.02f;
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

static void submit_fighter_pass(unsigned fighter, unsigned menu_team, RecompCostumeAsset *a,
    const float *template_material, const RecompD3d8SceneLights *scene_lights,
    const float view[16], const float projection[16],
    const RecompD3dPresenterDrawCommand *template_draw)
{
    float view_projection[16];
    recomp_costume_mat_mul(view, projection, view_projection);
    static const float identity[16] = {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    const bool keep_head = recomp_costume_menu_keep_head();
    const int opacity = keep_head ? recomp_costume_menu_opacity(menu_team % TEAMS) : 100;
    const bool keep_hands = keep_head && native_hands_enabled();
    /* Whitelist only the pass-level target, camera, depth, fog and lighting
       context so no combiner/reflection/filter state from the triggering
       DOA2U sub-mesh can leak into suit parts. */
    RecompD3dPresenterCommand base_command;
    memset(&base_command, 0, sizeof base_command);
    base_command.type = RECOMP_D3D_PRESENTER_COMMAND_DRAW;
    {
        RecompD3dPresenterDrawCommand *bd = &base_command.data.draw;
        bd->target = template_draw->target;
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
        memcpy(bd->transform, view_projection, sizeof view_projection);
        memcpy(bd->view_projection, view_projection, sizeof view_projection);
        bd->has_transform = true;
        bd->cull_mode = RECOMP_D3D_CULL_NONE;
        bd->has_interp_transforms = true;
        memcpy(bd->interp_view, view, sizeof bd->interp_view);
        memcpy(bd->interp_world[0], identity, sizeof identity);
        if (bd->directional.enabled) {
            memcpy(bd->directional.world_transforms[0], identity, sizeof identity);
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
        if (keep_head && recomp_costume_part_is_head(p)) continue;
        if (keep_hands && p->fist) continue;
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
        d->interp_source.vertex_address = 0xd0000000u | (fighter << 16) | (i & 0xffffu);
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
    const uint32_t phys = addr >= 0x80000000u ? addr - 0x80000000u : addr;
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
    const uint8_t pc[5] = {
        *recomp_memory(phys + 0x02u, 1u), *recomp_memory(phys + 0x03u, 1u),
        *recomp_memory(phys + 0x04u, 1u), *recomp_memory(phys + 0x09u, 1u),
        *recomp_memory(phys + 0x0au, 1u),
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
    mark_head_cloth(sm->head_mask, phys + 0x2b38u, pc[4], 8u);
    for (unsigned i = 0; i < (pc[2] < 8u ? pc[2] : 8u); ++i) {
        const uint32_t rec = phys + 0x2470u + i * 0x80u;
        if (*recomp_memory(rec + 2u, 1u) == 1u) mask_set(sm->head_mask, *recomp_memory_u16(rec + 0x0au));
    }
    for (unsigned i = 0; i < (pc[3] < 4u ? pc[3] : 4u); ++i) {
        const uint32_t rec = phys + 0x29f8u + i * 0xa0u;
        if (*recomp_memory(rec + 1u, 1u) != 1u && *recomp_memory(rec + 2u, 1u) != 1u) continue;
        const uint32_t hdr = *recomp_memory_u32(rec + 0x8cu);
        if (guest_addr_ok(hdr, 4u)) mask_set(sm->head_mask, *recomp_memory_u16(hdr + 2u) & 0x0fffu);
    }
    /* Never keep an object that the draw list binds to a non-head body bone. */
    sm->head_mask[0] &= ~body_mask[0];
    sm->head_mask[1] &= ~body_mask[1];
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
            const float x = hands.hi[fighter][hand_idx] - hands.lo[fighter][hand_idx];
            const float f = (0.160f - x) / (0.160f - 0.095f);
            const float fl = (x - 0.172f) / (0.180f - 0.172f);
            hands.fist[fighter][hand_idx] = f < 0.0f ? 0.0f : f > 1.0f ? 1.0f : f;
            hands.flat[fighter][hand_idx] = fl < 0.0f ? 0.0f : fl > 1.0f ? 1.0f : fl;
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

static unsigned fighter_for_slot(unsigned s, uint32_t bone_ptr)
{
    if (bone_ptr >= ADDR_BONE_MATRICES && bone_ptr < ADDR_BONE_MATRICES + FIGHTERS * BONE_BANK_STRIDE &&
        ((bone_ptr - ADDR_BONE_MATRICES) % BONE_BANK_STRIDE) == 0u) {
        return (bone_ptr - ADDR_BONE_MATRICES) / BONE_BANK_STRIDE;
    }
    if (*recomp_memory(ADDR_CUR_SLOT, 1u) == s && *recomp_memory(ADDR_CUR_FIGHTER, 1u) < FIGHTERS)
        return *recomp_memory(ADDR_CUR_FIGHTER, 1u);
    return s;
}

/* Story cutscenes place actors in script order rather than P1=0/P2=1 (for
   example Lei Fang's Bout 3 vs Gen Fu and Bout 4 vs Helena put Lei Fang in
   slot 1 and the opponent in slot 0). Route the story player to her human team
   and non-player cutscene actors to the opposing team so cutscenes keep the
   player's swimsuit without overwriting her team state. */
static unsigned menu_bank_for_draw(unsigned f, unsigned s, uint8_t ch, uint8_t costume)
{
    if (*recomp_memory(ADDR_BATTLE_GAME_MODE, 1u) != GAME_MODE_STORY ||
        *recomp_memory(ADDR_BATTLE_DEMO_SCENE, 1u) == 0u)
        return f;
    const uint8_t story_ch = *recomp_memory(ADDR_STORY_PLAYER_CHAR, 1u);
    const uint8_t story_cos = *recomp_memory(ADDR_STORY_PLAYER_COS, 1u);
    const unsigned human_team =
        (*recomp_memory(ADDR_MATCH_SIDE_HUMAN, 1u) == 0u &&
         *recomp_memory(ADDR_MATCH_SIDE_HUMAN + MATCH_SIDE_STRIDE, 1u) != 0u) ? 1u : 0u;
    bool is_player = ch == story_ch && costume == story_cos;
    if (is_player) {
        for (unsigned o = 0; o < s; ++o) {
            if (*recomp_memory_u32(ADDR_SLOT_XPR_BASE + o * SLOT_XPR_STRIDE) == 0u) continue;
            const uint8_t och = *recomp_memory(ADDR_SLOT_INFO + o * SLOT_INFO_STRIDE + 2u, 1u);
            const uint8_t ocos = *recomp_memory(ADDR_SLOT_INFO + o * SLOT_INFO_STRIDE + 3u, 1u);
            if (och == story_ch && ocos == story_cos) { is_player = false; break; }
        }
    }
    const unsigned team = is_player ? human_team : (human_team ^ 1u);
    return (f & ~1u) | team;
}

unsigned recomp_costume_inject_menu_bank(unsigned fighter)
{
    if (fighter >= FIGHTERS) return fighter;
    for (unsigned s = 0; s < FIGHTERS; ++s) {
        if (*recomp_memory_u32(ADDR_SLOT_XPR_BASE + s * SLOT_XPR_STRIDE) == 0u) continue;
        const uint32_t bone_ptr = *recomp_memory_u32(ADDR_SLOT_DRAW_CTX + s * SLOT_DRAW_CTX_STRIDE + 0x28u);
        if (fighter_for_slot(s, bone_ptr) != fighter) continue;
        const uint8_t ch = *recomp_memory(ADDR_SLOT_INFO + s * SLOT_INFO_STRIDE + 2u, 1u);
        const uint8_t costume = *recomp_memory(ADDR_SLOT_INFO + s * SLOT_INFO_STRIDE + 3u, 1u);
        return menu_bank_for_draw(fighter, s, ch, costume);
    }
    return fighter;
}

static HeadCacheEntry *lookup_head_cache(unsigned f, unsigned s, int obj, const RecompD3dPresenterDrawCommand *d)
{
    uint64_t h = (uint64_t)(uintptr_t)d->vertex_bytes ^ ((uint64_t)(uintptr_t)d->index_bytes * 0x9e3779b97f4a7c15ull);
    h ^= (uint64_t)d->index_count * 0xbf58476d1ce4e5b9ull;
    h ^= ((uint64_t)f << 24) | ((uint64_t)s << 16) | (uint64_t)(uint32_t)(obj & 0xffff);
    HeadCacheEntry *e = &inject.head_cache[(h ^ (h >> 32)) % HEAD_CACHE_SIZE];
    if (!e->valid || e->fighter != (uint8_t)f || e->slot != (uint8_t)s || e->obj != (int16_t)obj ||
        e->slot_gen != inject.slot_gen[s] ||
        e->vertex_bytes != d->vertex_bytes || e->index_bytes != d->index_bytes ||
        e->index_count != d->index_count || e->vertex_count != d->vertex_count ||
        e->vertex_stride != d->vertex_stride) {
        e->valid = true;
        e->fighter = (uint8_t)f;
        e->slot = (uint8_t)s;
        e->obj = (int16_t)obj;
        e->slot_gen = inject.slot_gen[s];
        e->vertex_count = d->vertex_count;
        e->vertex_stride = d->vertex_stride;
        e->vertex_bytes = d->vertex_bytes;
        e->index_bytes = d->index_bytes;
        e->index_count = d->index_count;
        e->is_neckwear = neckwear(d);
        e->has_hidden = false;
    }
    return e;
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
    if (template_draw->blend.color_write_mask == 0u) return false;

    const uint32_t model = *recomp_memory_u32(ADDR_G_RENDER_MODEL);
    if (model < 0x00010000u) return false;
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
    if (slot < 0) return false;

    const unsigned s = (unsigned)slot;
    const uint8_t ch = *recomp_memory(ADDR_SLOT_INFO + s * SLOT_INFO_STRIDE + 2u, 1u);
    const uint8_t costume = *recomp_memory(ADDR_SLOT_INFO + s * SLOT_INFO_STRIDE + 3u, 1u);
    const int girl = recomp_costume_menu_girl(ch);
    if (girl < 0) return false;

    const uint32_t ctx = ADDR_SLOT_DRAW_CTX + s * SLOT_DRAW_CTX_STRIDE;
    const uint32_t bone_ptr = *recomp_memory_u32(ctx + 0x28u);
    const unsigned f = fighter_for_slot(s, bone_ptr);
    const uint32_t bank_addr = guest_addr_ok(bone_ptr, DOA2U_BONES * 64u) ?
        bone_ptr : (ADDR_BONE_MATRICES + f * BONE_BANK_STRIDE);

    bool slot_changed = false;
    if (inject.slot_map_present[s] != present) {
        inject.slot_map_present[s] = present;
        slot_changed = update_slot_map(s, ch, costume);
        if (slot_changed) ++inject.slot_gen[s];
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
    const bool keep_native_hands = native_hands_enabled();
    if (!keep_native_hands && obj >= 0) {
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
        ++inject.skin_gen[f];
        inject.have_lit[f] = false;
        inject.scene_lights[f].valid = false;
    }
    if (!asset) return false;

    const bool keep_head = recomp_costume_menu_keep_head();
    if (keep_head && is_head_rigid) {
        HeadCacheEntry *he = lookup_head_cache(f, s, obj, template_draw);
        if (he->is_neckwear) return true;
        if (template_draw->directional.enabled && template_material &&
            !template_draw->blend.blend_enable && template_draw->has_texture) {
            const float *m = template_material;
            bool skin = true;
            for (unsigned c = 0; c < 3; ++c)
                skin = skin && m[c] > 0.8f && m[c] < 1.4f && m[4 + c] > 0.6f && m[4 + c] < 1.5f &&
                    m[12 + c] < 0.25f;
            if (present - inject.skin_present[f] > 120u) inject.skin_indices[f] = 0u;
            if (skin && template_draw->index_count >= inject.skin_indices[f]) {
                if (memcmp(inject.skin_material[f], m, sizeof inject.skin_material[f]) != 0)
                    ++inject.skin_gen[f];
                memcpy(inject.skin_material[f], m, sizeof inject.skin_material[f]);
                inject.skin_indices[f] = template_draw->index_count;
                inject.skin_present[f] = present;
            }
        }
        if (inject.skin_present[f] && present - inject.skin_present[f] <= 120u &&
            template_material && template_draw->has_texture && !template_draw->blend.blend_enable) {
            if (!he->has_hidden || he->skin_gen != inject.skin_gen[f] ||
                memcmp(he->material, template_material, sizeof he->material) != 0) {
                he->has_hidden = true;
                he->skin_gen = inject.skin_gen[f];
                memcpy(he->material, template_material, sizeof he->material);
                he->is_hidden = hidden_head_piece(template_draw, template_material, inject.skin_material[f]);
            }
            if (he->is_hidden) return true;
        }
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

    if (inject.posed_present[f] != present) {
        inject.posed_present[f] = present;
        float bones[DOA2U_BONES][16];
        recomp_guest_load(bones, bank_addr, sizeof bones);
        recomp_costume_pose_fighter(&inject.pose[f], asset, bones, present,
            keep_head, keep_native_hands, hands.fist[f], hands.flat[f]);
    }

    if (inject.pass_present[f] != present) {
        inject.pass_present[f] = present;
        inject.pass_count[f] = 0u;
    }
    const uint64_t pk = pass_key(template_draw, view);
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
        submit_fighter_pass(f, menu_bank % TEAMS, asset, template_material, pass_lights,
            view, projection, template_draw);
    }

    if (keep_head && keep_native_hands && obj >= 0 &&
        (obj == sm->hand_obj[0] || obj == sm->hand_obj[1])) {
        const unsigned h = obj == sm->hand_obj[1] ? 1u : 0u;
        submit_native_hand(original, world, inject.pose[f].hand_shift[h]);
    }
    return true;
}
