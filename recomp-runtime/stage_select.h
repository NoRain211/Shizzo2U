/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_STAGE_SELECT_H
#define DOA2U_RECOMP_STAGE_SELECT_H

#include "overlay_stage_select.h"
#include "runtime.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Stage Select's row builders and lookups with Tengu's stage added (issue
   #117), or NULL for other addresses. */
RecompFunction recomp_stage_select_lookup_manual(uint32_t guest_address);
/* The row the current list gives a stage id, or 0xff when it is not listed.
   Mirrors stage_select_build_rows before it writes the rows. */
uint8_t recomp_stage_select_row_for_stage(uint8_t stage);
/* Before the grid opens on a remembered stage: a Miyama, Aerial Gardens or
   Great Opera variant is what its row shows, which stage_select_build_rows
   keeps (offline, for the alt rows). */
void recomp_stage_select_show_stage(uint8_t stage);
/* Called when Stage Select opens (0x1357a0) with the default Random row;
   returns the row to open on instead. */
typedef uint8_t (*RecompStageOpenHook)(uint8_t default_row);
void recomp_stage_select_set_open_hook(RecompStageOpenHook hook);
/* Called with the stage id a confirmed row commits (not for Random's 0xff). */
typedef void (*RecompStageConfirmHook)(uint8_t stage);
void recomp_stage_select_set_confirm_hook(RecompStageConfirmHook hook);
/* Picks the Stage Select layout; the game's own strip until this is called. */
void recomp_stage_select_set_style(RecompStageSelectStyle style);
/* Online, loopback and synctest runs: no Random tour, which keeps its place in host memory. */
void recomp_stage_select_set_online(bool online);

typedef enum RecompStageVariantKind {
    RECOMP_STAGE_VARIANT_NONE = 0,
    RECOMP_STAGE_VARIANT_WHITE_STORM = 1,
    RECOMP_STAGE_VARIANT_AERIAL_GARDENS = 2,
    RECOMP_STAGE_VARIANT_GREAT_OPERA = 3,
    RECOMP_STAGE_VARIANT_MIYAMA = 4,
} RecompStageVariantKind;

typedef struct RecompStageVariantState {
    RecompStageVariantKind kind;
    uint8_t index;    /* 0..count-1 */
    uint8_t count;    /* 2 or 4 when kind != NONE */
    uint8_t stage_id; /* effective stage id for the focused row */
    bool online;
    bool confirming;  /* stage already confirmed; variant stepping locked */
} RecompStageVariantState;

/* Read-only snapshot of the currently focused Stage Select row's supported
   variant state. Returns false for Random, single-variant rows, or offline-only
   variants while online. Never mutates guest memory. */
bool recomp_stage_select_current_variant(RecompStageVariantState *out);

/* Called from stage_select_confirm_input (0x1357f0) with the focused row's
   active variant state (or NULL when inapplicable), and with NULL when
   stage_select_open_grid (0x1357a0) opens a fresh grid. */
typedef void (*RecompStageVariantHook)(const RecompStageVariantState *state);
void recomp_stage_select_set_variant_hook(RecompStageVariantHook hook);

#ifdef __cplusplus
}
#endif

#endif
