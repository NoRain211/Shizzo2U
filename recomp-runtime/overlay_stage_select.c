/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "overlay_stage_select.h"
#include "host_spinlock.h"
#include "host_time.h"

#include <stdio.h>
#include <string.h>

static RecompOverlayStageSelect published_state;
static double published_ms;
static unsigned missed_frames;
static uint8_t current_input_style = 1u; /* RECOMP_OVERLAY_INPUT_XBOX */
static char current_keys[4][16] = {"Z", "X", "A", "S"}; /* the default bindings */
static RecompHostSpinlock stage_lock = RECOMP_HOST_SPINLOCK_INIT;

static bool state_fresh(double now_ms)
{
    if (!published_state.visible || published_state.count == 0u) return false;
    if (published_ms <= 0.0 || now_ms <= 0.0) return true;
    const double age = now_ms - published_ms;
    return age >= 0.0 && age <= (double)RECOMP_OVERLAY_STAGE_SELECT_STALE_MS;
}

void recomp_overlay_stage_select_publish_at(const RecompOverlayStageSelect *state, double now_ms)
{
    recomp_host_spinlock_lock(&stage_lock);
    if (state == NULL || !state->visible || state->count == 0u) {
        memset(&published_state, 0, sizeof published_state);
        published_ms = 0.0;
    } else {
        published_state = *state;
        if (published_state.count > RECOMP_STAGE_SHARD_MAX)
            published_state.count = RECOMP_STAGE_SHARD_MAX;
        if (published_state.cursor >= published_state.count)
            published_state.cursor = 0u;
        memcpy(published_state.keys, current_keys, sizeof current_keys);
        published_ms = now_ms;
        missed_frames = 0u;
    }
    recomp_host_spinlock_unlock(&stage_lock);
}

void recomp_overlay_stage_select_publish(const RecompOverlayStageSelect *state)
{
    recomp_overlay_stage_select_publish_at(state, recomp_host_monotonic_ms());
}

void recomp_overlay_stage_select_clear(void)
{
    recomp_overlay_stage_select_publish_at(NULL, 0.0);
}

void recomp_overlay_stage_select_on_frame(void)
{
    recomp_host_spinlock_lock(&stage_lock);
    if (published_state.visible && ++missed_frames > RECOMP_OVERLAY_STAGE_SELECT_CLEAR_FRAMES)
        memset(&published_state, 0, sizeof published_state);
    recomp_host_spinlock_unlock(&stage_lock);
}

bool recomp_overlay_stage_select_take_at(RecompOverlayStageSelect *out, double now_ms)
{
    if (out == NULL) return false;
    memset(out, 0, sizeof *out);
    recomp_host_spinlock_lock(&stage_lock);
    const bool fresh = state_fresh(now_ms);
    if (fresh) *out = published_state;
    recomp_host_spinlock_unlock(&stage_lock);
    return fresh;
}

bool recomp_overlay_stage_select_take(RecompOverlayStageSelect *out)
{
    return recomp_overlay_stage_select_take_at(out, recomp_host_monotonic_ms());
}

bool recomp_overlay_stage_select_visible(void)
{
    const double now_ms = recomp_host_monotonic_ms();
    recomp_host_spinlock_lock(&stage_lock);
    const bool vis = state_fresh(now_ms);
    recomp_host_spinlock_unlock(&stage_lock);
    return vis;
}

bool recomp_overlay_stage_select_shows_scene(void)
{
    const double now_ms = recomp_host_monotonic_ms();
    recomp_host_spinlock_lock(&stage_lock);
    const bool shows = state_fresh(now_ms) && published_state.preview_live &&
        published_state.style == RECOMP_STAGE_SELECT_WIDE_HERO;
    recomp_host_spinlock_unlock(&stage_lock);
    return shows;
}

void recomp_overlay_stage_select_set_input_style(uint8_t input_style)
{
    recomp_host_spinlock_lock(&stage_lock);
    current_input_style = input_style;
    recomp_host_spinlock_unlock(&stage_lock);
}

void recomp_overlay_stage_select_set_keys(const char *const labels[4])
{
    recomp_host_spinlock_lock(&stage_lock);
    for (unsigned i = 0u; i < 4u; ++i)
        snprintf(current_keys[i], sizeof current_keys[i], "%s", labels[i] != NULL ? labels[i] : "");
    recomp_host_spinlock_unlock(&stage_lock);
}

static char custom_names[8][64]; /* set at boot, before anything draws */

void recomp_overlay_stage_select_set_name(uint8_t entry_id, const char *name)
{
    if (entry_id < 23u || entry_id >= 31u) return;
    char *out = custom_names[entry_id - 23u];
    snprintf(out, sizeof custom_names[0], "%s", name != NULL ? name : "");
    for (; *out != '\0'; ++out)
        if (*out >= 'a' && *out <= 'z') *out = (char)(*out - 'a' + 'A');
}

const char *recomp_overlay_stage_select_name(uint8_t entry_id)
{
    return entry_id < 23u || entry_id >= 31u || custom_names[entry_id - 23u][0] == '\0' ? NULL
        : custom_names[entry_id - 23u];
}

uint8_t recomp_overlay_stage_select_input_style(void)
{
    recomp_host_spinlock_lock(&stage_lock);
    const uint8_t s = current_input_style;
    recomp_host_spinlock_unlock(&stage_lock);
    return s;
}
