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
    STAGE_MATERIAL_UNFOGGED = 8u,
    STAGE_MATERIAL_MIRROR = 16u, /* shows the stage's mirror image instead of its first texture */
    /* Above them, the updates in which the texture runs once along U, or 0. */
    STAGE_MATERIAL_SCROLL_SHIFT = 16u,
    /* Every later record's: what the texture is, a layer's DOA4 blend mode
       plus one, and whether it is read with the second UV set. */
    STAGE_TEXTURE_ROLE = 0xfu,
    STAGE_TEXTURE_LAYER = 1u,
    STAGE_TEXTURE_MASK = 2u,
    STAGE_TEXTURE_ENVIRONMENT = 3u,
    STAGE_TEXTURE_NORMALS = 4u,
    STAGE_TEXTURE_RIPPLE = 5u, /* one of the images in turn that bend a mirror's; each lasts two updates */
    /* The surface's opacity, for a floor over a mirror image. Its UV set is in place of the normals: the floor faces up. */
    STAGE_TEXTURE_OPACITY = 6u,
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
    uint32_t mirror; /* the mirror image's texture header, or 0 */
    float mirror_at[3][4]; /* world position to its texture coordinates and their divisor */
} RecompStageScenery;

/* What the game's bright pass keeps while enabled: channels at or over the threshold, times gain.
   While masked, the back buffer's alpha says which pixels may glow: a stage surface writes 1,
   anything else 0, so a fighter neither glows nor lets a sign behind it through. */
typedef struct RecompStageGlow {
    bool enabled, masked;
    float threshold[3], gain[3];
} RecompStageGlow;

#ifdef __cplusplus
extern "C" {
#endif

/* Set at each stage update; the sorted list draws after it, in the same frame. */
extern RecompStageScenery recomp_stage_scenery;
extern RecompStageGlow recomp_stage_glow;
/* The guest address of the stage material whose chunk is being drawn, or 0. */
extern uint32_t recomp_stage_material_drawn;

#ifdef __cplusplus
}
#endif

#endif
