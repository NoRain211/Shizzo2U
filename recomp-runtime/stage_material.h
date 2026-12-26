/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_STAGE_MATERIAL_H
#define DOA2U_RECOMP_STAGE_MATERIAL_H

#include <stdbool.h>
#include <stdint.h>

/* Surfaces of a converted Dead or Alive 4 stage (docs/stages.md, section 4.1).
   The game binds such a block as a plain one-texture material; these pass the
   rest of it, and the scenery's light, around the game to the draw adapter. */

/* A block's lighting word (+0x68) carries this bit; the game reads bits 0 and 1. */
#define STAGE_MATERIAL_FLAG 0x10000u

/* The second dword of a block's texture records, which the game leaves alone.
   The first record's holds the block's own flags. */
enum {
    STAGE_MATERIAL_LIT = 1u,
    STAGE_MATERIAL_SPECULAR_IN_LIGHT = 2u,
    STAGE_MATERIAL_ADDITIVE = 4u,
    /* Above them, the updates in which the texture runs once along U, or 0. */
    STAGE_MATERIAL_SCROLL_SHIFT = 16u,
    /* Every later record's: what the texture is, a layer's DOA4 blend mode
       plus one, and whether it is read with the second UV set. */
    STAGE_TEXTURE_ROLE = 0xfu,
    STAGE_TEXTURE_LAYER = 1u,
    STAGE_TEXTURE_MASK = 2u,
    STAGE_TEXTURE_ENVIRONMENT = 3u,
    STAGE_TEXTURE_NORMALS = 4u,
    STAGE_TEXTURE_MODE_SHIFT = 4u,
    STAGE_TEXTURE_SECOND_UV = 0x100u,
};

typedef struct RecompStageLight {
    bool point;
    float color[3];
    float at[3]; /* the world direction to the light, or its world position */
    float attenuation[3], range;
} RecompStageLight;

/* The light of the stage being drawn, in the world space of its draws. */
typedef struct RecompStageScenery {
    bool valid, fog;
    float sky[3], ground[3], up[3];
    unsigned light_count;
    RecompStageLight lights[4];
    float fog_far[4], fog_middle[4]; /* color; distance */
    float fog_near, fog_amount;
    uint32_t frames; /* unsuspended updates of the stage */
} RecompStageScenery;

#ifdef __cplusplus
extern "C" {
#endif

/* Set at each stage update; the sorted list draws after it, in the same frame. */
extern RecompStageScenery recomp_stage_scenery;
/* The guest address of the stage material whose chunk is being drawn, or 0. */
extern uint32_t recomp_stage_material_drawn;

#ifdef __cplusplus
}
#endif

#endif
