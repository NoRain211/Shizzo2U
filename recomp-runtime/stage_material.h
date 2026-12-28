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
    STAGE_MATERIAL_PROJECTOR = 32u, /* draws additive projected spotlights from recomp_stage_scenery */
    STAGE_MATERIAL_RAIN = 64u, /* DOA4 rain curtain: tex0 alpha mask, tex1 scrolling mist, tex2 scrolling streaks */
    /* DOA4's sea: the mirror image or, without MIRROR, a picture of the sky, bent by RIPPLE normals. Its scroll
       is the period of the waves that run in to the shore. The material's colors hold the shader's numbers. */
    STAGE_MATERIAL_SEA = 128u,
    /* DOA4's wet sand: its one layer multiplies the first texture and, by its alpha, adds some of the mirror image. */
    STAGE_MATERIAL_WET = 0x1000u,
    STAGE_MATERIAL_FOAM = 0x2000u, /* an ANIM0 sequence that fades out from its 76th image on */
    /* Secondary scenery rig index (1..15, 0 = primary scenery). Works for deferred alpha blocks too. */
    STAGE_MATERIAL_RIG_SHIFT = 8u,
    STAGE_MATERIAL_RIG_MASK = 0xfu,
    /* Above them, signed int16 updates in which the texture runs once along U, or 0. */
    STAGE_MATERIAL_SCROLL_SHIFT = 16u,
    /* Every later record's: what the texture is, a layer's DOA4 blend mode
       plus one, whether it is read with the second UV set, and optional signed
       int16 U-scroll (for LAYER) or 8-bit step/phase (for ANIM0/ANIM1). */
    STAGE_TEXTURE_ROLE = 0xfu,
    STAGE_TEXTURE_LAYER = 1u,
    STAGE_TEXTURE_MASK = 2u,
    STAGE_TEXTURE_ENVIRONMENT = 3u,
    STAGE_TEXTURE_NORMALS = 4u,
    STAGE_TEXTURE_RIPPLE = 5u, /* one of the images in turn that bend a mirror's; each lasts two updates, or three on the sea */
    /* The surface's opacity, for a floor over a mirror image. Its UV set is in place of the normals: the floor faces up. */
    STAGE_TEXTURE_OPACITY = 6u,
    STAGE_TEXTURE_ANIM0 = 7u, /* animated texture sequence replacing slot 0 */
    STAGE_TEXTURE_ANIM1 = 8u, /* animated texture sequence bound into layer slot 1 */
    STAGE_TEXTURE_MODE_SHIFT = 4u,
    STAGE_TEXTURE_SECOND_UV = 0x100u,
    STAGE_TEXTURE_SCROLL_SHIFT = 16u,
    STAGE_TEXTURE_ANIM_STEP_SHIFT = 16u,
    STAGE_TEXTURE_ANIM_PHASE_SHIFT = 24u,
    STAGE_SCENERY_RIG_MAX = 4u,
    STAGE_PROJECTOR_MAX = 2u,
};

typedef struct RecompStageLight {
    bool point;
    float color[3];
    float at[3]; /* the world direction to the light, or its world position */
    float attenuation[3], range;
} RecompStageLight;

/* Secondary ambient-only scenery rig (e.g. pulsing neon/emissive groups). */
typedef struct RecompStageSceneryRig {
    bool valid;
    float sky[3], ground[3];
} RecompStageSceneryRig;

/* One additive spotlight projected onto STAGE_MATERIAL_PROJECTOR surfaces. */
typedef struct RecompStageProjector {
    bool enabled;
    uint32_t tex_index;
    float at[3][4]; /* world position to (u*w, v*w, w) */
    float color[4];
} RecompStageProjector;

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
    RecompStageSceneryRig rigs[STAGE_SCENERY_RIG_MAX];
    RecompStageProjector projectors[STAGE_PROJECTOR_MAX];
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
