/* SPDX-License-Identifier: GPL-3.0-or-later */
/* DXC1 swimsuit asset loader and teardown. */
#include "costume_asset.h"

#include "d3d_draw_model.h"
#include "multi_cloth_internal.h"
#include "suit_refit.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct Image {
    uint8_t *p;
    size_t n, at;
} Image;

static bool read_all(Image *f, void *p, size_t n)
{
    if (f->at + n > f->n) return false;
    memcpy(p, f->p + f->at, n);
    f->at += n;
    return true;
}

/* Synthetic guest addresses, one range per cache slot, so cached assets do not
   collide in the presenter's texture cache. */
static uint32_t texture_address(unsigned slot, uint32_t texture)
{
    return 0xd0000000u + slot * 0x00800000u + texture * 0x00008000u;
}

static bool load_textures(Image *f, RecompCostumeAsset *a, uint32_t count, unsigned slot)
{
    a->texture_count = count;
    a->textures = calloc(count ? count : 1u, sizeof *a->textures);
    if (!a->textures) return false;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t t[9];
        RecompCostumeTexture *x = &a->textures[i];
        if (!read_all(f, t, sizeof t)) return false;
        x->desc.format_byte = t[0];
        x->desc.width = t[1];
        x->desc.height = t[2];
        x->desc.mip_levels = t[3];
        x->desc.bits_per_pixel = t[4];
        x->desc.linear = t[5] != 0u;
        x->desc.pitch = t[6];
        x->desc.data = texture_address(slot, i);
        x->byte_count = t[7];
        x->palette_count = t[8];
        x->bytes = malloc(t[7] ? t[7] : 1u);
        x->palette = t[8] ? malloc(t[8]) : NULL;
        if (!x->bytes || (t[8] && !x->palette) || !read_all(f, x->bytes, t[7]) ||
            (t[8] && !read_all(f, x->palette, t[8])))
            return false;
    }
    return true;
}

static bool load_parts(Image *f, RecompCostumeAsset *a, uint32_t version, uint32_t count)
{
    a->part_count = count;
    a->parts = calloc(count ? count : 1u, sizeof *a->parts);
    if (!a->parts) return false;
    for (uint32_t i = 0; i < count; ++i) {
        RecompCostumePart *p = &a->parts[i];
        p->file_index = i;
        uint32_t h[8];
        if (!read_all(f, h, sizeof h) || h[7] < 1u || h[7] > RECOMP_COSTUME_MAX_WORLDS) return false;
        p->stride = h[0];
        p->fvf = h[1];
        p->primitive = h[2];
        p->vertex_count = h[3];
        p->index_count = h[4];
        p->texture = (int32_t)h[5];
        p->flags = h[6];
        p->world_count = h[7];
        for (uint32_t w = 0; w < p->world_count; ++w)
            if (!read_all(f, &p->bones[w], 4) || !read_all(f, p->offsets[w], 64) ||
                p->bones[w] >= RECOMP_COSTUME_DOAX_BONES)
                return false;
        if (version >= 3u) {
            uint32_t present_flag = 0;
            if (!read_all(f, &present_flag, 4) || !read_all(f, p->material, sizeof p->material)) return false;
            p->has_material = present_flag != 0u;
        }
        if (version >= 5u) {
            uint32_t t[3];
            if (!read_all(f, t, sizeof t)) return false;
            p->has_alpha_test = true;
            p->alpha_test = t[0] != 0u;
            p->alpha_func = t[1];
            p->alpha_ref = t[2];
        }
        if (version >= 4u && (p->flags & 4u)) {
            p->soft = true;
            p->mask = malloc((size_t)p->vertex_count * sizeof(float) + 4u);
            if (!p->mask || !read_all(f, p->soft_params, sizeof p->soft_params)) return false;
            if (version >= 6u) {
                if (!read_all(f, p->source_rotation, sizeof p->source_rotation) ||
                    !read_all(f, p->anchor, sizeof p->anchor))
                    return false;
                p->hang = true;
            }
            if (!read_all(f, p->mask, (size_t)p->vertex_count * sizeof(float))) return false;
        }
        if (version >= 12u && (p->flags & 32u)) {
            float scale = 0.0f;
            uint32_t morph_count = 0u;
            if (!read_all(f, &scale, 4u) || !read_all(f, &morph_count, 4u) ||
                !(scale > 0.0f && scale <= 1.0f) || morph_count > p->vertex_count ||
                morph_count > (f->n - f->at) / 40u)
                return false;
            p->breast_morph_count = morph_count;
            if (morph_count) {
                p->breast_morph = malloc((size_t)morph_count * sizeof *p->breast_morph);
                if (!p->breast_morph) return false;
                const float inv = scale / 32767.0f;
                uint32_t prev = 0u;
                for (uint32_t m = 0u; m < morph_count; ++m) {
                    uint32_t vtx = 0u;
                    int16_t raw[18];
                    if (!read_all(f, &vtx, 4u) || !read_all(f, raw, sizeof raw) ||
                        vtx >= p->vertex_count || (m > 0u && vtx <= prev))
                        return false;
                    prev = vtx;
                    p->breast_morph[m].vertex = vtx;
                    for (unsigned t = 0u; t < 6u; ++t)
                        for (unsigned c = 0u; c < 3u; ++c)
                            p->breast_morph[m].delta[t][c] = (float)raw[t * 3u + c] * inv;
                }
            }
        }
        p->vertices = malloc((size_t)p->vertex_count * p->stride + 1u);
        p->indices = malloc((size_t)p->index_count * 2u + 2u);
        p->skinned = malloc((size_t)p->vertex_count * 32u + 32u);
        RecompD3dVertexLayout layout;
        if (!p->vertices || !p->indices || !p->skinned ||
            !read_all(f, p->vertices, (size_t)p->vertex_count * p->stride) ||
            !read_all(f, p->indices, (size_t)p->index_count * 2u) ||
            (p->texture >= 0 && (uint32_t)p->texture >= a->texture_count) ||
            !recomp_d3d_fvf_layout(p->fvf, &layout) || p->stride < layout.stride)
            return false;
        for (uint32_t k = 0; k < p->index_count; ++k)
            if (p->indices[k] >= p->vertex_count) return false;
    }
    return true;
}

static bool load_v7_sections(Image *f, RecompCostumeAsset *a, uint32_t version)
{
    uint32_t count = 0;
    if (!read_all(f, &count, 4) || count > a->part_count) return false;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t h3[3];
        RecompSuitJoint *j = calloc(1, sizeof *j);
        bool ok = j && read_all(f, h3, sizeof h3) && h3[0] < a->part_count &&
            h3[1] < RECOMP_COSTUME_DOAX_BONES && h3[2] < RECOMP_COSTUME_DOAX_BONES &&
            read_all(f, j->frame, sizeof j->frame) &&
            read_all(f, &j->stream_count, 4) && j->stream_count < 4096u;
        if (ok) {
            j->stream = malloc((size_t)j->stream_count * 32u + 4u);
            ok = j->stream && read_all(f, j->stream, (size_t)j->stream_count * 32u);
        }
        ok = ok && read_all(f, &j->word_count, 4) && j->word_count < 65536u;
        if (ok) {
            j->words = malloc((size_t)j->word_count * 4u + 4u);
            ok = j->words && read_all(f, j->words, (size_t)j->word_count * 4u);
        }
        if (!ok) {
            if (j) { recomp_suit_joint_free(j); free(j); }
            return false;
        }
        j->bone_a = h3[1];
        j->bone_b = h3[2];
        RecompCostumePart *p = &a->parts[h3[0]];
        if (p->joint) { recomp_suit_joint_free(p->joint); free(p->joint); }
        p->joint = j;
    }

    uint32_t hand_count = 0;
    if (read_all(f, &hand_count, 4)) {
        if (hand_count > a->part_count) return false;
        for (uint32_t i = 0; i < hand_count; ++i) {
            uint32_t h3[3];
            if (!read_all(f, h3, sizeof h3) || h3[0] >= a->part_count ||
                h3[2] != a->parts[h3[0]].vertex_count)
                return false;
            RecompCostumePart *p = &a->parts[h3[0]];
            free(p->fist);
            free(p->flat);
            p->hand_bone = h3[1];
            p->fist = malloc((size_t)h3[2] * 12u + 4u);
            p->flat = malloc((size_t)h3[2] * 12u + 4u);
            if (!p->fist || !p->flat || !read_all(f, p->fist, (size_t)h3[2] * 12u) ||
                !read_all(f, p->flat, (size_t)h3[2] * 12u))
                return false;
        }
    }

    for (unsigned k = 0; k < 2u; ++k) {
        uint32_t fitted = 0;
        if (!read_all(f, &fitted, 4)) break;
        if (!read_all(f, a->leg_rest[k], 64)) return false;
        a->leg_fitted[k] = fitted != 0u;
    }

    uint32_t leg_count = 0;
    if (read_all(f, &leg_count, 4)) {
        if (leg_count > a->part_count) return false;
        for (uint32_t i = 0; i < leg_count; ++i) {
            uint32_t h4[4];
            if (!read_all(f, h4, sizeof h4) || h4[0] >= a->part_count ||
                (h4[1] != 3u && h4[1] != 9u) || h4[3] > a->parts[h4[0]].vertex_count)
                return false;
            RecompCostumePart *p = &a->parts[h4[0]];
            free(p->leg);
            p->leg_foot = h4[1];
            p->leg_on_shin = h4[2];
            p->leg_count = h4[3];
            p->leg = malloc((size_t)h4[3] * sizeof *p->leg + 4u);
            if (!p->leg || !read_all(f, p->leg_inverse, 64) ||
                !read_all(f, p->leg, (size_t)h4[3] * sizeof *p->leg))
                return false;
            for (uint32_t k = 0; k < h4[3]; ++k)
                if (p->leg[k].vertex >= p->vertex_count) return false;
        }
    }

    if (version >= 8u && read_all(f, &a->skirt_count, 4)) {
        if (a->skirt_count > 16u) return false;
        a->skirts = calloc(a->skirt_count + 1u, sizeof *a->skirts);
        if (!a->skirts) return false;
        for (uint32_t i = 0; i < a->skirt_count; ++i) {
            RecompSuitSkirtShape *k = &a->skirts[i].shape;
            uint32_t h6[6];
            float f6[6];
            if (!read_all(f, h6, sizeof h6) || !read_all(f, f6, sizeof f6) ||
                h6[0] >= RECOMP_COSTUME_DOAX_BONES || !h6[4] || !h6[5] ||
                h6[4] > RECOMP_SUIT_SKIRT_MAX || h6[5] > RECOMP_SUIT_SKIRT_MAX)
                return false;
            k->bone = h6[0];
            k->ring_mode = h6[1];
            k->split = h6[2];
            k->flags = h6[3];
            k->cols = h6[4];
            k->rows = h6[5];
            k->gravity = f6[0];
            k->inertia = f6[1];
            k->damping = f6[2];
            k->decay = f6[3];
            k->bend = f6[4];
            k->max_step = f6[5];
            if (!read_all(f, k->spacing, (size_t)k->rows * 4u) ||
                !read_all(f, k->length, (size_t)k->cols * 4u) ||
                !read_all(f, k->root, (size_t)k->cols * 12u) ||
                !read_all(f, k->rest, (size_t)k->cols * 12u) ||
                !read_all(f, &k->collider_count, 4) || k->collider_count > RECOMP_SUIT_SKIRT_COLLIDERS ||
                !read_all(f, k->collider, (size_t)k->collider_count * sizeof k->collider[0]) ||
                !read_all(f, &a->skirts[i].ref_count, 4) || a->skirts[i].ref_count >= 65536u)
                return false;
            a->skirts[i].ref = malloc(((size_t)a->skirts[i].ref_count + 1u) * sizeof *a->skirts[i].ref);
            if (!a->skirts[i].ref ||
                !read_all(f, a->skirts[i].ref, (size_t)a->skirts[i].ref_count * sizeof *a->skirts[i].ref))
                return false;
            for (uint32_t r = 0; r < a->skirts[i].ref_count; ++r)
                if (a->skirts[i].ref[r].point >= k->cols * k->rows ||
                    a->skirts[i].ref[r].part >= a->part_count ||
                    a->skirts[i].ref[r].vertex >= a->parts[a->skirts[i].ref[r].part].vertex_count)
                    return false;
        }
    }

    if (version >= 9u && read_all(f, &a->chain_count, 4)) {
        if (a->chain_count > 64u) return false;
        a->chains = calloc(a->chain_count + 1u, sizeof *a->chains);
        if (!a->chains) return false;
        for (uint32_t i = 0; i < a->chain_count; ++i) {
            RecompCostumeAssetChain *k = &a->chains[i];
            if (!read_all(f, &k->shape, sizeof k->shape) || k->shape.bone >= RECOMP_COSTUME_DOAX_BONES ||
                !k->shape.nodes || k->shape.nodes > RECOMP_SUIT_CHAIN_NODES ||
                k->shape.collider_count > RECOMP_SUIT_CHAIN_COLLIDERS ||
                !read_all(f, &k->ref_count, 4) || k->ref_count >= 65536u)
                return false;
            k->ref = malloc(((size_t)k->ref_count + 1u) * sizeof *k->ref);
            if (!k->ref || !read_all(f, k->ref, (size_t)k->ref_count * sizeof *k->ref)) return false;
            for (uint32_t r = 0; r < k->ref_count; ++r)
                if (k->ref[r].node >= k->shape.nodes || k->ref[r].part >= a->part_count ||
                    k->ref[r].vertex >= a->parts[k->ref[r].part].vertex_count)
                    return false;
        }
    }

    uint32_t cloth_size = 0;
    if (version >= 10u && !read_all(f, &cloth_size, 4)) return false;
    if (cloth_size) {
        if (cloth_size > f->n - f->at) return false;
        a->cloth = calloc(1, sizeof *a->cloth);
        if (!a->cloth || !mc_load(a->cloth, f->p + f->at, cloth_size)) return false;
        f->at += cloth_size;
        a->cloth->fitted = true;
        for (uint32_t i = 0; i < a->cloth->layer_count; ++i)
            for (uint32_t w = 0; w < a->cloth->layers[i].write_count; ++w) {
                const McWrite *wr = &a->cloth->layers[i].writes[w];
                if (wr->obj >= a->part_count || (wr->vb_offset & 0x7fffffffu) / 32u >= a->parts[wr->obj].vertex_count)
                    return false;
            }
    }

    uint32_t rope_count = 0;
    if (version >= 11u && !read_all(f, &rope_count, 4)) return false;
    for (uint32_t i = 0; i < rope_count; ++i) {
        uint32_t chain;
        if (!read_all(f, &chain, 4) || chain >= a->chain_count || a->chains[chain].shape.nodes < 2u ||
            !read_all(f, &a->chains[chain].rope, sizeof a->chains[chain].rope) ||
            a->chains[chain].rope.bone >= RECOMP_COSTUME_DOAX_BONES)
            return false;
        a->chains[chain].tied = true;
    }
    return true;
}

/* Draws opaque parts before alpha-blended parts and updates skirt/chain part indices. */
static void sort_parts_and_remap(RecompCostumeAsset *a)
{
    for (uint32_t i = 0; i < a->part_count; ++i)
        for (uint32_t j = i + 1; j < a->part_count; ++j)
            if ((a->parts[i].flags & 1u) > (a->parts[j].flags & 1u)) {
                RecompCostumePart t = a->parts[i];
                a->parts[i] = a->parts[j];
                a->parts[j] = t;
            }
    uint32_t *remap = malloc((size_t)(a->part_count ? a->part_count : 1u) * sizeof *remap);
    if (!remap) return;
    for (uint32_t k = 0; k < a->part_count; ++k) remap[a->parts[k].file_index] = k;
    for (uint32_t i = 0; i < a->skirt_count; ++i)
        for (uint32_t r = 0; r < a->skirts[i].ref_count; ++r)
            a->skirts[i].ref[r].part = remap[a->skirts[i].ref[r].part];
    for (uint32_t i = 0; i < a->chain_count; ++i)
        for (uint32_t r = 0; r < a->chains[i].ref_count; ++r)
            a->chains[i].ref[r].part = remap[a->chains[i].ref[r].part];
    for (uint32_t i = 0; a->cloth && i < a->cloth->layer_count; ++i)
        for (uint32_t w = 0; w < a->cloth->layers[i].write_count; ++w)
            a->cloth->layers[i].writes[w].obj = (uint16_t)remap[a->cloth->layers[i].writes[w].obj];
    free(remap);
}

static bool load_native_asset(RecompSuitPack *pack, uint32_t pack_index,
    unsigned slot, RecompSuitDisc *disc, RecompCostumeAsset *a)
{
    if (!pack || !a) return false;
    uint8_t *recipe = NULL, *built = NULL;
    size_t recipe_size = 0, built_size = 0;
    if (!recomp_suit_pack_recipe(pack, pack_index, &recipe, &recipe_size)) return false;
    if (recipe_size >= 4u && memcmp(recipe, "DXC1", 4) == 0) { /* already built (DOAX2) */
        built = recipe;
        built_size = recipe_size;
    } else {
        const bool built_ok = recomp_suit_recipe_build(recipe, recipe_size, disc, &built, &built_size);
        free(recipe);
        if (!built_ok) return false;
    }

    Image image = {built, built_size, 0u}, *f = &image;
    char magic[4];
    uint32_t head[4];
    bool ok = read_all(f, magic, 4) && memcmp(magic, "DXC1", 4) == 0 &&
        read_all(f, head, sizeof head) && head[0] >= 2u && head[0] <= 12u && head[1] <= 16u;
    if (ok) {
        a->relative_count = head[1];
        for (uint32_t i = 0; ok && i < head[1]; ++i)
            ok = read_all(f, &a->relative_bone[i], 4) && read_all(f, &a->relative_parent[i], 4) &&
                read_all(f, a->relative[i], 64) &&
                a->relative_bone[i] < RECOMP_COSTUME_DOAX_BONES &&
                a->relative_parent[i] < RECOMP_COSTUME_DOAX_BONES;
        ok = ok && read_all(f, &a->hierarchy_count, 4) && a->hierarchy_count <= 32u;
        for (uint32_t i = 0; ok && i < a->hierarchy_count; ++i)
            ok = read_all(f, &a->hierarchy_bone[i], 4) && read_all(f, &a->hierarchy_parent[i], 4) &&
                read_all(f, a->hierarchy_offset[i], 12) &&
                a->hierarchy_bone[i] < RECOMP_COSTUME_DOAX_BONES &&
                a->hierarchy_parent[i] < RECOMP_COSTUME_DOAX_BONES;
        ok = ok && load_textures(f, a, head[2], slot) && load_parts(f, a, head[0], head[3]);
    }
    if (ok && head[0] >= 7u) ok = load_v7_sections(f, a, head[0]);
    free(built);
    if (ok) sort_parts_and_remap(a);
    return ok && a->part_count > 0u;
}

bool recomp_costume_asset_load(RecompSuitPack *pack, uint32_t pack_index,
    unsigned slot, RecompSuitDisc *disc, RecompCostumeAsset *a)
{
    if (!pack || !a) return false;
    uint32_t body_index = 0u, suit_index = 0u;
    if (recomp_suit_pack_refit_sources(pack, pack_index, &body_index, &suit_index)) {
        RecompCostumeAsset *body_src = calloc(1, sizeof *body_src);
        RecompCostumeAsset *suit_src = calloc(1, sizeof *suit_src);
        const bool ok = body_src && suit_src &&
            load_native_asset(pack, body_index, 0u, disc, body_src) &&
            load_native_asset(pack, suit_index, 0u, disc, suit_src) &&
            recomp_suit_refit_compose(body_src, suit_src, slot, a);
        recomp_costume_asset_free(body_src);
        recomp_costume_asset_free(suit_src);
        return ok;
    }
    return load_native_asset(pack, pack_index, slot, disc, a);
}

void recomp_costume_asset_free(RecompCostumeAsset *a)
{
    if (!a) return;
    if (a->textures) {
        for (uint32_t i = 0; i < a->texture_count; ++i) {
            free(a->textures[i].bytes);
            free(a->textures[i].palette);
        }
    }
    if (a->parts) {
        for (uint32_t i = 0; i < a->part_count; ++i) {
            RecompCostumePart *p = &a->parts[i];
            free(p->vertices);
            free(p->indices);
            free(p->skinned);
            free(p->mask);
            free(p->breast_morph);
            free(p->fist);
            free(p->flat);
            free(p->leg);
            free(p->follow_delta);
            free(p->follow_list);
            free(p->wrap_list);
            if (p->joint) { recomp_suit_joint_free(p->joint); free(p->joint); }
        }
    }
    if (a->skirts) {
        for (uint32_t i = 0; i < a->skirt_count; ++i) free(a->skirts[i].ref);
    }
    free(a->skirts);
    if (a->chains) {
        for (uint32_t i = 0; i < a->chain_count; ++i) free(a->chains[i].ref);
    }
    free(a->chains);
    free(a->cloth_pin_morph);
    if (a->cloth) mc_free(a->cloth);
    free(a->cloth);
    free(a->body);
    free(a->draped);
    free(a->textures);
    free(a->parts);
    free(a);
}

static bool asset_in_use(const RecompCostumeAsset *a, RecompCostumeAsset *const *worn, unsigned count)
{
    for (unsigned i = 0; i < count; ++i)
        if (worn[i] == a) return true;
    return false;
}

RecompCostumeAsset *recomp_costume_cache_find(RecompCostumeCache *cache,
    const RecompSuitPack *pack, const RecompSuitDisc *disc, int index)
{
    for (int k = 0; k < RECOMP_COSTUME_CACHE_SLOTS; ++k)
        if (cache->slots[k].asset && cache->slots[k].index == index &&
            cache->slots[k].pack == pack && cache->slots[k].disc == disc) {
            cache->slots[k].used = ++cache->clock;
            return cache->slots[k].asset;
        }
    return NULL;
}

RecompCostumeAsset *recomp_costume_cache_put(RecompCostumeCache *cache,
    const RecompSuitPack *pack, const RecompSuitDisc *disc, int index, RecompCostumeAsset *a,
    RecompCostumeAsset *const *worn, unsigned worn_count)
{
    int slot = -1;
    for (int k = 0; k < RECOMP_COSTUME_CACHE_SLOTS; ++k) {
        if (cache->slots[k].asset && asset_in_use(cache->slots[k].asset, worn, worn_count)) continue;
        if (slot < 0 || !cache->slots[k].asset ||
            (cache->slots[slot].asset && cache->slots[k].used < cache->slots[slot].used))
            slot = k;
        if (!cache->slots[k].asset) break;
    }
    if (slot < 0) {
        recomp_costume_asset_free(a);
        return NULL;
    }
    a->serial = ++cache->serial;
    for (uint32_t i = 0; i < a->texture_count; ++i)
        a->textures[i].desc.data = texture_address(cache->first_slot + (unsigned)slot, i);
    const RecompSuitPackSuit *su = recomp_suit_pack_suit(pack, (uint32_t)index);
    const RecompSuitPackGirl *gi = recomp_suit_pack_girl(pack, su->girl);
    a->head_up = gi->head_up / 100.0f;
    a->head_forward = gi->head_forward / 100.0f;
    recomp_costume_asset_free(cache->slots[slot].asset);
    cache->slots[slot].asset = a;
    cache->slots[slot].index = index;
    cache->slots[slot].pack = pack;
    cache->slots[slot].disc = disc;
    cache->slots[slot].used = ++cache->clock;
    return a;
}

RecompCostumeAsset *recomp_costume_cache_get(RecompCostumeCache *cache,
    RecompSuitPack *pack, RecompSuitDisc *disc, int index, bool *failed,
    RecompCostumeAsset *const *worn, unsigned worn_count)
{
    if (!cache || !pack || index < 0 || (uint32_t)index >= recomp_suit_pack_suit_count(pack) ||
        (failed && failed[index]))
        return NULL;
    RecompCostumeAsset *a = recomp_costume_cache_find(cache, pack, disc, index);
    if (a) return a;
    a = calloc(1, sizeof *a);
    if (!a) return NULL;
    if (!recomp_costume_asset_load(pack, (uint32_t)index, 0u, disc, a)) {
        fprintf(stderr, "recomp costume inject: failed to load %s\n",
            recomp_suit_pack_suit(pack, (uint32_t)index)->name);
        recomp_costume_asset_free(a);
        if (failed) failed[index] = true;
        return NULL;
    }
    return recomp_costume_cache_put(cache, pack, disc, index, a, worn, worn_count);
}
