/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "stage_variant_hud.h"
#include "overlay_text.h"

#include <stdio.h>
#include <string.h>

enum {
    /* Grace frames before clearing after Stage Select stops calling 0x1357f0:
       absorbs a single skipped frame on cursor move while clearing within
       ~50 ms on exit. */
    STAGE_VARIANT_CLEAR_FRAMES = 3u,
};

static bool variant_hud_active;
static bool variant_hud_seen_frame;
static unsigned variant_hud_missed_frames;
static bool random_hint_active;
static bool random_hint_seen_frame;
static unsigned random_hint_missed_frames;

static void copy_field(char *dst, size_t size, const char *src)
{
    if (size == 0u) return;
    if (src == NULL) {
        dst[0] = '\0';
        return;
    }
    size_t len = strlen(src);
    if (len >= size) len = size - 1u;
    memcpy(dst, src, len);
    dst[len] = '\0';
}

static const char *keyboard_menu_binding_label(unsigned binding)
{
    const int key = recomp_input_host_bound(binding, false);
    if (key < 0) return NULL;
    return recomp_input_host_source_label(false, key);
}

static bool stage_variant_presentation(
    RecompStageVariantKind kind,
    uint8_t index,
    uint8_t *out_icon,
    char label[RECOMP_OVERLAY_STAGE_LABEL_SIZE])
{
    switch (kind) {
    case RECOMP_STAGE_VARIANT_WHITE_STORM:
        switch (index) {
        case 0u: *out_icon = RECOMP_STAGE_ICON_CLEAR; copy_field(label, RECOMP_OVERLAY_STAGE_LABEL_SIZE, "Clear"); return true;
        case 1u: *out_icon = RECOMP_STAGE_ICON_SNOW; copy_field(label, RECOMP_OVERLAY_STAGE_LABEL_SIZE, "Snowing"); return true;
        case 2u: *out_icon = RECOMP_STAGE_ICON_SNOWMAN; copy_field(label, RECOMP_OVERLAY_STAGE_LABEL_SIZE, "Snowman"); return true;
        case 3u: *out_icon = RECOMP_STAGE_ICON_SNOW_SNOWMAN; copy_field(label, RECOMP_OVERLAY_STAGE_LABEL_SIZE, "Snowing + Snowman"); return true;
        default: return false;
        }
    case RECOMP_STAGE_VARIANT_AERIAL_GARDENS:
        switch (index) {
        case 0u: *out_icon = RECOMP_STAGE_ICON_DAY; copy_field(label, RECOMP_OVERLAY_STAGE_LABEL_SIZE, "Day"); return true;
        case 1u: *out_icon = RECOMP_STAGE_ICON_NIGHT; copy_field(label, RECOMP_OVERLAY_STAGE_LABEL_SIZE, "Night"); return true;
        default: return false;
        }
    case RECOMP_STAGE_VARIANT_GREAT_OPERA:
        switch (index) {
        case 0u: *out_icon = RECOMP_STAGE_ICON_FIRE; copy_field(label, RECOMP_OVERLAY_STAGE_LABEL_SIZE, "On Fire"); return true;
        case 1u: *out_icon = RECOMP_STAGE_ICON_CALM; copy_field(label, RECOMP_OVERLAY_STAGE_LABEL_SIZE, "Calm"); return true;
        default: return false;
        }
    case RECOMP_STAGE_VARIANT_MIYAMA:
        if (index >= 4u) return false;
        *out_icon = RECOMP_STAGE_ICON_VARIANT;
        snprintf(label, RECOMP_OVERLAY_STAGE_LABEL_SIZE, "Variant %u", (unsigned)(index + 1u));
        return true;
    case RECOMP_STAGE_VARIANT_NONE:
    default:
        return false;
    }
}

bool recomp_stage_variant_hud_format(
    const RecompStageVariantState *state,
    const RecompStageVariantInputPrompt *prompt,
    RecompOverlayStageVariant *out)
{
    if (out == NULL) return false;
    memset(out, 0, sizeof *out);
    if (state == NULL || state->kind == RECOMP_STAGE_VARIANT_NONE ||
        state->count < 2u || state->count > RECOMP_OVERLAY_STAGE_MAX_STEPS ||
        state->index >= state->count)
        return false;

    uint8_t icon = RECOMP_STAGE_ICON_VARIANT;
    if (!stage_variant_presentation(state->kind, state->index, &icon, out->label)) {
        memset(out, 0, sizeof *out);
        return false;
    }

    out->visible = true;
    out->confirming = state->confirming;
    out->index = state->index;
    out->count = state->count;
    out->icon = icon;

    const RecompInputPromptMode mode = prompt != NULL ? prompt->mode : RECOMP_INPUT_PROMPT_XBOX;
    switch (mode) {
    case RECOMP_INPUT_PROMPT_KEYBOARD:
        out->input_style = RECOMP_OVERLAY_INPUT_KEYBOARD;
        break;
    case RECOMP_INPUT_PROMPT_PLAYSTATION:
        out->input_style = RECOMP_OVERLAY_INPUT_PLAYSTATION;
        break;
    case RECOMP_INPUT_PROMPT_XBOX:
    default:
        out->input_style = RECOMP_OVERLAY_INPUT_XBOX;
        break;
    }

    if (!state->confirming) {
        if (mode == RECOMP_INPUT_PROMPT_KEYBOARD) {
            const char *up = prompt != NULL ? prompt->kb_up : NULL;
            const char *down = prompt != NULL ? prompt->kb_down : NULL;
            const bool has_up = up != NULL && up[0] != '\0';
            const bool has_down = down != NULL && down[0] != '\0';
            if (has_up && has_down) {
                copy_field(out->key_up, sizeof out->key_up, up);
                copy_field(out->key_down, sizeof out->key_down, down);
            } else if (has_up) {
                copy_field(out->key_up, sizeof out->key_up, up);
            } else if (has_down) {
                copy_field(out->key_up, sizeof out->key_up, down);
            }
        } else {
            /* Outside fights controller bindings use the default 1:1 menu layout
               and both D-pad and Left Stick Up/Down step variants. */
            copy_field(out->key_up, sizeof out->key_up, "Up");
            copy_field(out->key_down, sizeof out->key_down, "Down");
        }
    }
    return true;
}

static void on_stage_variant(const RecompStageVariantState *state)
{
    if (state == NULL) {
        variant_hud_active = false;
        variant_hud_seen_frame = false;
        variant_hud_missed_frames = 0u;
        recomp_overlay_hud_publish_stage_variant(NULL);
        return;
    }

    RecompStageVariantInputPrompt prompt;
    prompt.mode = recomp_input_host_prompt_mode();
    prompt.kb_up = prompt.mode == RECOMP_INPUT_PROMPT_KEYBOARD
        ? keyboard_menu_binding_label(RECOMP_INPUT_BIND_UP) : NULL;
    prompt.kb_down = prompt.mode == RECOMP_INPUT_PROMPT_KEYBOARD
        ? keyboard_menu_binding_label(RECOMP_INPUT_BIND_DOWN) : NULL;

    RecompOverlayStageVariant snapshot;
    if (recomp_stage_variant_hud_format(state, &prompt, &snapshot)) {
        variant_hud_active = true;
        variant_hud_seen_frame = true;
        variant_hud_missed_frames = 0u;
        recomp_overlay_hud_publish_stage_variant(&snapshot);
    } else {
        variant_hud_active = false;
        variant_hud_seen_frame = false;
        variant_hud_missed_frames = 0u;
        recomp_overlay_hud_publish_stage_variant(NULL);
    }
}

bool recomp_select_random_hud_format(
    bool allowed,
    RecompInputPromptMode mode,
    const char *kb_key,
    RecompOverlayRandomHint *out)
{
    if (out == NULL) return false;
    memset(out, 0, sizeof *out);
    if (!allowed) return false;
    if (mode == RECOMP_INPUT_PROMPT_KEYBOARD) {
        if (kb_key == NULL || kb_key[0] == '\0') return false;
        out->input_style = RECOMP_OVERLAY_INPUT_KEYBOARD;
        copy_field(out->key, sizeof out->key, kb_key);
    } else if (mode == RECOMP_INPUT_PROMPT_PLAYSTATION) {
        out->input_style = RECOMP_OVERLAY_INPUT_PLAYSTATION;
        copy_field(out->key, sizeof out->key, "L2");
    } else {
        out->input_style = RECOMP_OVERLAY_INPUT_XBOX;
        copy_field(out->key, sizeof out->key, "LT");
    }
    out->visible = true;
    return true;
}

void recomp_stage_variant_hud_on_random_hint(bool visible)
{
    if (!visible) {
        random_hint_active = false;
        random_hint_seen_frame = false;
        random_hint_missed_frames = 0u;
        recomp_overlay_hud_publish_random_hint(NULL);
        return;
    }
    const RecompInputPromptMode mode = recomp_input_host_prompt_mode();
    const char *kb_key = mode == RECOMP_INPUT_PROMPT_KEYBOARD
        ? keyboard_menu_binding_label(RECOMP_INPUT_BIND_LTRIG) : NULL;
    RecompOverlayRandomHint snapshot;
    if (recomp_select_random_hud_format(true, mode, kb_key, &snapshot)) {
        random_hint_active = true;
        random_hint_seen_frame = true;
        random_hint_missed_frames = 0u;
        recomp_overlay_hud_publish_random_hint(&snapshot);
    } else {
        random_hint_active = false;
        random_hint_seen_frame = false;
        random_hint_missed_frames = 0u;
        recomp_overlay_hud_publish_random_hint(NULL);
    }
}

void recomp_stage_variant_hud_install(bool enabled)
{
    variant_hud_active = false;
    variant_hud_seen_frame = false;
    variant_hud_missed_frames = 0u;
    random_hint_active = false;
    random_hint_seen_frame = false;
    random_hint_missed_frames = 0u;
    recomp_stage_select_set_variant_hook(enabled ? on_stage_variant : NULL);
    recomp_overlay_hud_publish_stage_variant(NULL);
    recomp_overlay_hud_publish_random_hint(NULL);
}

void recomp_stage_variant_hud_on_frame(void)
{
    if (variant_hud_active) {
        if (variant_hud_seen_frame) {
            variant_hud_seen_frame = false;
            variant_hud_missed_frames = 0u;
        } else if (++variant_hud_missed_frames >= STAGE_VARIANT_CLEAR_FRAMES) {
            variant_hud_active = false;
            variant_hud_missed_frames = 0u;
            recomp_overlay_hud_publish_stage_variant(NULL);
        }
    }
    if (random_hint_active) {
        if (random_hint_seen_frame) {
            random_hint_seen_frame = false;
            random_hint_missed_frames = 0u;
        } else if (++random_hint_missed_frames >= STAGE_VARIANT_CLEAR_FRAMES) {
            random_hint_active = false;
            random_hint_missed_frames = 0u;
            recomp_overlay_hud_publish_random_hint(NULL);
        }
    }
}
