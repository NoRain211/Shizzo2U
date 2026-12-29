/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_OVERLAY_STAGE_SELECT_H
#define DOA2U_RECOMP_OVERLAY_STAGE_SELECT_H

#include "stage_select_voronoi.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Rollback-safe Stage Select UI snapshot published by stage_select.c on the
   game thread and rendered by the presenter's Dear ImGui overlay. Clears after
   RECOMP_OVERLAY_STAGE_SELECT_CLEAR_FRAMES game frames without a publish, or
   RECOMP_OVERLAY_STAGE_SELECT_STALE_MS when the game presents nothing, so
   leaving Stage Select never leaves stale HUD pixels behind. */

enum {
    RECOMP_OVERLAY_STAGE_SELECT_STALE_MS = 250,
    RECOMP_OVERLAY_STAGE_SELECT_CLEAR_FRAMES = 3,
};

typedef enum RecompStageSelectStyle {
    RECOMP_STAGE_SELECT_CLASSIC = 0,   /* the game's own strip */
    RECOMP_STAGE_SELECT_WIDE_HERO = 1, /* wide live card over a filmstrip of every stage */
    RECOMP_STAGE_SELECT_SHATTERED = 2, /* Voronoi crystal shards */
} RecompStageSelectStyle;

typedef struct RecompOverlayStageEntry {
    uint8_t entry_id;      /* 0..20 retail, 21 (0x15) Random, 22 (0x16) Miyama, 23..30 custom */
    uint8_t stage_id;      /* active guest stage id (reflects variant) */
    uint8_t variant_index; /* 0..variant_count-1 */
    uint8_t variant_count; /* >1 when selectable variants exist */
    bool is_tag_arena;     /* entries 16..20 */
} RecompOverlayStageEntry;

typedef struct RecompOverlayStageSelect {
    bool visible;
    bool confirming;
    bool online;
    bool tag_list;
    bool preview_live;     /* the 3D scene behind the menu is the cursor row's stage */
    uint8_t style;         /* RecompStageSelectStyle */
    uint8_t cursor;        /* active row index into entries[0..count-1] */
    uint8_t player_slot;   /* 0=P1 cyan, 1=P2 crimson, 2=P3 emerald, 3=P4 amber */
    uint8_t input_style;   /* RecompOverlayInputStyle (Keyboard / Xbox / PlayStation) */
    uint8_t game_mode;     /* guest 0x878392 */
    uint8_t count;         /* 1..RECOMP_STAGE_SHARD_MAX */
    char keys[4][16];      /* keyboard labels for A, B, X and Y; publishing fills them */
    int16_t countdown_sec; /* >=0 when online countdown is active, else -1 */
    RecompOverlayStageEntry entries[RECOMP_STAGE_SHARD_MAX];
} RecompOverlayStageSelect;

void recomp_overlay_stage_select_publish(const RecompOverlayStageSelect *state);
void recomp_overlay_stage_select_publish_at(const RecompOverlayStageSelect *state, double now_ms);
void recomp_overlay_stage_select_clear(void);
/* Call once per frame the game presents. */
void recomp_overlay_stage_select_on_frame(void);

bool recomp_overlay_stage_select_take(RecompOverlayStageSelect *out);
bool recomp_overlay_stage_select_take_at(RecompOverlayStageSelect *out, double now_ms);
bool recomp_overlay_stage_select_visible(void);
/* The menu is up and its card shows the scene, so the presenter must supply the picture. */
bool recomp_overlay_stage_select_shows_scene(void);

/* Sets the controller prompt style (RecompOverlayInputStyle) shown on Stage Select. */
void recomp_overlay_stage_select_set_input_style(uint8_t input_style);
uint8_t recomp_overlay_stage_select_input_style(void);
/* The name shown for a custom stage's entry (23..30), in capitals as the others. Call at boot. */
void recomp_overlay_stage_select_set_name(uint8_t entry_id, const char *name);
const char *recomp_overlay_stage_select_name(uint8_t entry_id); /* NULL without one */
/* The keys that press A, B, X and Y on this screen, for the keyboard prompts. */
void recomp_overlay_stage_select_set_keys(const char *const labels[4]);

#ifdef __cplusplus
}
#endif

#endif
