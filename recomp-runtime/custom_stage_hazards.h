/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_CUSTOM_STAGE_HAZARDS_H
#define DOA2U_RECOMP_CUSTOM_STAGE_HAZARDS_H

#include "custom_stage_ribbons.h"

#include <stdbool.h>
#include <stdint.h>

/* Electric arcs on a fighter thrown into a danger wall (docs/stages.md,
   section 2.6; DOA3 pancratium_electrocution_update 0x12fc30,
   pancratium_electrocution_orb_update 0x12cce0 and
   pancratium_electrocution_orb_draw 0x12cd70).

   DOA2U marks a danger-wall hit itself: 0x103e30 sets a fighter's wall state
   (0x87ae74, stride 0x94) to 4 for wall types 0x14, 0x15 and 0x26, and keeps
   it there only on a stage whose danger walls punish (0x101b80, which
   custom_stages.c answers from each area's "danger_walls"). While it is 4 the
   arcs run from the fighter's bones to the pins of the nearest "arcs" gap; a
   glow orb sits on the fighter. Their state lives in the slot's work buffer,
   so a rollback rewinds it. */

enum {
    CUSTOM_SHOCK_BONE_MAX = 32,
    CUSTOM_SHOCK_ARC_MAX = 16,
    CUSTOM_SHOCK_FIGHTERS = 2,
    CUSTOM_SHOCK_WORK_OFFSET = 0xe000u,
    CUSTOM_SHOCK_WORK_SIZE = 0x6000u,
    CUSTOM_SHOCK_DANGER_STATE = 4,
};

typedef struct CustomElectrocution {
    bool enabled;
    uint8_t arcs;      /* live arcs per shocked fighter (DOA3 10) */
    uint8_t segments;  /* per arc (DOA3 6) */
    int16_t life;      /* updates an arc and the glow last (DOA3 60 * 0.75) */
    float width, jitter, orb_scale;
    float glow_scale;  /* the orb on the fighter; 0 draws none */
    uint8_t glow_bone;
    /* Bones (g_fighter_camera_focus 0x8793f0 entries) an arc may start at:
       DOA3 0x39e0a8's first of each pair. */
    uint8_t bones[CUSTOM_SHOCK_BONE_MAX];
    unsigned bone_count;
} CustomElectrocution;

typedef struct CustomShockArc {
    int16_t life, max_life; /* life < 0: free */
    uint16_t noise_idx;
    uint8_t anim_frame, bone, gap, pin, pad[2];
    float rise[2];          /* Y lift of the two inner Lagrange points */
} CustomShockArc;

typedef struct CustomShockFighter {
    int16_t glow_life, glow_max;
    uint32_t glow_noise;
    CustomShockArc arcs[CUSTOM_SHOCK_ARC_MAX];
} CustomShockFighter;

typedef struct CustomShockState {
    uint32_t magic, stage_id, rng;
    uint8_t last_wall_state[CUSTOM_SHOCK_FIGHTERS], pad[2]; /* for the trace */
    CustomShockFighter fighters[CUSTOM_SHOCK_FIGHTERS];
} CustomShockState;

void custom_electrocution_defaults(CustomElectrocution *e);

/* At a slot load. */
void custom_stage_hazards_reset(const CustomElectrocution *e, uint8_t stage_id, uint32_t slot);
/* Before the stage's arcs: step (unless suspended) and draw additively.
   Returns the gaps a fighter was shocked at this update, for their sparks
   (CustomRibbonStepContext.shock_gaps). RECOMP_STAGE_EFFECTS_TRACE=1 logs
   each change of a fighter's wall state with what decides a danger hit. */
uint32_t custom_stage_hazards_update_and_draw(const CustomElectrocution *e, const CustomArcs *arcs, uint8_t stage_id,
    uint32_t slot, uint32_t model_table, uint32_t model_count, bool suspended);

/* ---- Pure parts, for tests -------------------------------------------------- */

void custom_hazards_state_init(CustomShockState *st, uint8_t stage_id);
/* The gap whose pins' centre lies nearest p (DOA3 0x12fc30 searches 10). */
unsigned custom_hazards_nearest_gap(const CustomArcs *arcs, const float p[3]);
/* One update: age every arc and glow, then for each fighter whose wall state
   is the danger state, refill its free arcs toward the gap nearest its glow
   bone. bones[f] holds fighter f's CUSTOM_SHOCK_BONE_MAX bone positions.
   Returns the gaps (bit g: gap g) a fighter was shocked at. */
uint32_t custom_hazards_step(const CustomElectrocution *e, const CustomArcs *arcs, CustomShockState *st,
    const uint8_t wall_state[CUSTOM_SHOCK_FIGHTERS], float bones[CUSTOM_SHOCK_FIGHTERS][CUSTOM_SHOCK_BONE_MAX][3]);
/* An arc's Lagrange controls from its bone to its pin (DOA3
   pancratium_fence_arcs_draw 0x131a00: inner points at 0.33 and 0.67, lifted). */
void custom_hazards_arc_points(const CustomShockArc *a, const float body[3], const float pin[3], float p[4][3]);

#endif
