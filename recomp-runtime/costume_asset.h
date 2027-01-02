/* SPDX-License-Identifier: GPL-3.0-or-later */
/* DOAXBV swimsuit asset representation and DXC1 loader. Pure asset/format layer:
   no DOA2U guest RAM, D3D8 presenter, or UI dependencies. */
#ifndef DOA2U_RECOMP_COSTUME_ASSET_H
#define DOA2U_RECOMP_COSTUME_ASSET_H

#include "d3d_presenter.h"
#include "suit_chain.h"
#include "suit_joints.h"
#include "suit_legs.h"
#include "suit_recipe.h"
#include "suit_skirt.h"

#include <stdbool.h>
#include <stdint.h>

enum {
    RECOMP_COSTUME_DOAX_BONES = 32,
    RECOMP_COSTUME_MAX_WORLDS = 4,
};

typedef struct RecompCostumeTexture {
    RecompD3dTextureDesc desc;
    uint8_t *bytes, *palette;
    uint32_t byte_count, palette_count;
} RecompCostumeTexture;

typedef struct RecompCostumeFollowVertex {
    uint32_t vertex;
    float base_twist;
    float neck;
    float h[3];
    float hn[3];
} RecompCostumeFollowVertex;

typedef struct RecompCostumeWrapVertex {
    uint32_t vertex;
    uint32_t src[3];
    float weight[3];
} RecompCostumeWrapVertex;

typedef struct RecompCostumeBreastMorph {
    uint32_t vertex;
    float delta[6][3]; /* +X, -X, +Y, -Y, +Z, -Z in object rest space */
} RecompCostumeBreastMorph;

typedef struct RecompCostumePart {
    uint32_t stride, fvf, primitive, vertex_count, index_count, flags, world_count;
    int32_t texture;
    uint32_t bones[RECOMP_COSTUME_MAX_WORLDS];
    float offsets[RECOMP_COSTUME_MAX_WORLDS][16];
    uint8_t *vertices;
    uint16_t *indices;
    float *skinned; /* vertex_count * 8 floats: position, normal, uv */
    bool has_material;
    float material[17]; /* source D3DMATERIAL8: diffuse, ambient, specular, emissive, power */
    bool has_alpha_test, alpha_test;
    uint32_t alpha_func, alpha_ref;
    bool soft;
    float soft_params[4];
    float source_rotation[9];
    float anchor[3];
    bool hang;
    float *mask;
    uint32_t breast_morph_count;
    RecompCostumeBreastMorph *breast_morph;
    uint32_t file_index;
    RecompSuitJoint *joint;
    uint32_t hand_bone;
    float *fist, *flat;
    uint32_t leg_count, leg_foot, leg_on_shin;
    float leg_inverse[16];
    RecompSuitLegVertex *leg;
    bool leg_moved;
    float *follow_delta;
    bool follow_cached;
    bool follow_delta_dirty;
    uint32_t follow_count;
    RecompCostumeFollowVertex *follow_list;
    uint32_t wrap_count;
    RecompCostumeWrapVertex *wrap_list;
    bool one_sided; /* a skirt's outside or lining, which lie on each other: only its front shows */
} RecompCostumePart;

typedef struct RecompCostumeAssetSkirt {
    RecompSuitSkirtShape shape;
    uint32_t ref_count;
    RecompSuitSkirtVertex *ref;
} RecompCostumeAssetSkirt;

typedef struct RecompCostumeAssetChain {
    RecompSuitChainShape shape;
    uint32_t ref_count;
    RecompSuitChainVertex *ref;
    bool tied; /* at its other end too, by `rope` */
    RecompSuitRope rope;
    bool chest_morph;
    float chest_morph_x;
    float chest_morph_delta[6][3];
    bool rope_chest_morph;
    float rope_chest_morph_x;
    float rope_chest_morph_delta[6][3];
} RecompCostumeAssetChain;

typedef struct RecompCostumeClothPinMorph {
    uint32_t layer;
    uint32_t pin;
    float rest_local[3];
    float delta[6][3];
} RecompCostumeClothPinMorph;

/* A vertex skirts and cloth stay outside of: where it is posed, and the next one in its grid cell. */
typedef struct RecompCostumeBodyVertex { float at[3]; int32_t next; uint32_t part, vertex; } RecompCostumeBodyVertex;

/* A vertex of a skirt or cloth and how near the body it may come, in metres. Those of one `point`
   follow each other and move together, such as a skirt's and its lining's. */
typedef struct RecompCostumeClothVertex { uint32_t point, part, vertex; float clearance; } RecompCostumeClothVertex;

typedef struct RecompCostumeAsset {
    uint32_t relative_count;
    uint32_t relative_bone[16], relative_parent[16];
    float relative[16][16];
    uint32_t hierarchy_count;
    uint32_t hierarchy_bone[32], hierarchy_parent[32];
    float hierarchy_offset[32][3];
    RecompCostumeTexture *textures;
    uint32_t texture_count;
    RecompCostumePart *parts;
    uint32_t part_count;
    bool leg_fitted[2];
    float leg_rest[2][16];
    float head_up, head_forward;
    float chest_to_head[16];
    int chest_to_head_state;
    bool cloth_bound, chest_matched, chest_morph_matched;
    uint32_t serial, skirt_count;
    RecompCostumeAssetSkirt *skirts;
    uint32_t chain_count;
    RecompCostumeAssetChain *chains;
    uint32_t cloth_pin_morph_count;
    RecompCostumeClothPinMorph *cloth_pin_morph;
    bool body_bound;
    uint32_t body_count, draped_count;
    RecompCostumeBodyVertex *body;
    RecompCostumeClothVertex *draped;
    struct McSlot *cloth; /* multi_cloth_internal.h: its writes name parts; NULL for none */
} RecompCostumeAsset;

#ifdef __cplusplus
extern "C" {
#endif

/* Builds a suit recipe from pack[pack_index] against disc and parses its DXC1
   image into out (zero-initialized by the caller). slot assigns synthetic
   texture addresses so cached assets do not collide in the presenter cache. */
bool recomp_costume_asset_load(RecompSuitPack *pack, uint32_t pack_index,
    unsigned slot, RecompSuitDisc *disc, RecompCostumeAsset *out);

void recomp_costume_asset_free(RecompCostumeAsset *asset);

enum { RECOMP_COSTUME_CACHE_SLOTS = 12 };

typedef struct RecompCostumeCache {
    struct {
        int index;
        const RecompSuitPack *pack;
        const RecompSuitDisc *disc;
        RecompCostumeAsset *asset;
        uint64_t used;
    } slots[RECOMP_COSTUME_CACHE_SLOTS];
    uint64_t clock;
    uint32_t serial;
    unsigned first_slot; /* its first texture address range; caches must not share one */
} RecompCostumeCache;

/* The cached asset for pack[index], or NULL; never builds. */
RecompCostumeAsset *recomp_costume_cache_find(RecompCostumeCache *cache,
    const RecompSuitPack *pack, const RecompSuitDisc *disc, int index);

/* Takes ownership of a built pack[index] asset, possibly one built on another
   thread, evicting as recomp_costume_cache_get does. Frees it and returns NULL
   when every slot is worn. */
RecompCostumeAsset *recomp_costume_cache_put(RecompCostumeCache *cache,
    const RecompSuitPack *pack, const RecompSuitDisc *disc, int index, RecompCostumeAsset *asset,
    RecompCostumeAsset *const *worn, unsigned worn_count);

/* Returns a cached or freshly built asset for pack[index], evicting the least
   recently used slot not currently worn by any fighter in worn[worn_count]. */
RecompCostumeAsset *recomp_costume_cache_get(RecompCostumeCache *cache,
    RecompSuitPack *pack, RecompSuitDisc *disc, int index, bool *failed,
    RecompCostumeAsset *const *worn, unsigned worn_count);

#ifdef __cplusplus
}
#endif

#endif
