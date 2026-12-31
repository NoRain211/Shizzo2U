/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef RECOMP_CUSTOM_STAGE_SPLASH_H
#define RECOMP_CUSTOM_STAGE_SPLASH_H

/* What a fighter throws up from DOA4's sea (0x826ff788, 0x826fe678): a foot or a knee that goes under splashes, a foot
   that comes out splashes and drips for five updates, and the head, hips and hands of a launched body splash twice as
   wide. Only where a bone went through the surface is kept, in guest RAM, so rollback rewinds it; the drops follow from
   that and from how long ago it was. The models are CustomParticles' splash_models. */

#include "custom_stage_particles.h"

#include <stdbool.h>
#include <stdint.h>

enum {
    CUSTOM_SPLASH_WORK_OFFSET = 0xb000u, /* between the dust and the shock */
    CUSTOM_SPLASH_MAX = 64,              /* the oldest makes room */
    CUSTOM_SPLASH_LIFE = 80,             /* updates */
    CUSTOM_SPLASH_BONES = 15,
};

typedef enum CustomSplashKind { CUSTOM_SPLASH_NONE = 0, CUSTOM_SPLASH_STEP, CUSTOM_SPLASH_DRIP, CUSTOM_SPLASH_BODY } CustomSplashKind;

typedef struct CustomSplash {
    float at[3], way[3]; /* in the stage's space; the bone's movement in an update */
    float strength;
    uint32_t seed;
    uint16_t age;
    uint8_t kind, pad; /* CUSTOM_SPLASH_* */
} CustomSplash;

typedef struct CustomSplashState {
    uint32_t magic, stage_id, seed, next;
    uint16_t under[2]; /* a bit for each bone below the surface */
    uint8_t valid, drip[2][2], pad[3];
    CustomSplash splashes[CUSTOM_SPLASH_MAX];
} CustomSplashState;

typedef struct CustomSplashDrop {
    float at[3], size[2], roll, alpha;
    unsigned model; /* of splash_models */
} CustomSplashDrop;

void custom_stage_splash_reset(const CustomParticles *p, uint8_t stage_id, uint32_t slot);
void custom_stage_splash_update_and_draw(const CustomParticles *p, uint8_t stage_id, uint32_t slot, uint32_t model_table,
    uint32_t model_count, uint32_t frames, bool suspended);

/* ---- Pure helpers ---------------------------------------------------------- */

unsigned custom_splash_drop_count(const CustomSplash *s);
/* Drop i of a splash at its age. False once it is gone. */
bool custom_splash_drop(const CustomSplash *s, unsigned i, CustomSplashDrop *out);

#endif
