/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "overlay_hud.h"
#include "host_spinlock.h"
#include "host_time.h"

#include <string.h>

static RecompOverlayFrameData published_frame_data;
static double published_frame_data_ms;
static RecompOverlayNetplayStats published_netplay;
static RecompOverlayStageVariant published_stage_variant;
static RecompOverlayRandomHint published_random_hint;
static bool hud_hidden;
static RecompHostSpinlock hud_lock = RECOMP_HOST_SPINLOCK_INIT;

static double published_netplay_ms;
static double published_stage_variant_ms;
static double published_random_hint_ms;

static bool snapshot_fresh(bool visible, double published_ms, double now_ms)
{
    if (!visible) return false;
    if (published_ms <= 0.0 || now_ms <= 0.0) return true;
    const double age = now_ms - published_ms;
    return age >= 0.0 && age <= (double)RECOMP_OVERLAY_HUD_STALE_MS;
}

static bool frame_data_fresh(double now_ms)
{
    return snapshot_fresh(published_frame_data.visible, published_frame_data_ms, now_ms);
}

static bool netplay_fresh(double now_ms)
{
    return snapshot_fresh(published_netplay.visible, published_netplay_ms, now_ms);
}

static bool stage_variant_fresh(double now_ms)
{
    return snapshot_fresh(published_stage_variant.visible, published_stage_variant_ms, now_ms);
}

static bool random_hint_fresh(double now_ms)
{
    return snapshot_fresh(published_random_hint.visible, published_random_hint_ms, now_ms);
}

void recomp_overlay_hud_publish_frame_data_at(const RecompOverlayFrameData *data, double now_ms)
{
    recomp_host_spinlock_lock(&hud_lock);
    if (data == NULL) {
        memset(&published_frame_data, 0, sizeof published_frame_data);
        published_frame_data_ms = 0.0;
    } else {
        published_frame_data = *data;
        published_frame_data_ms = data->visible ? now_ms : 0.0;
    }
    recomp_host_spinlock_unlock(&hud_lock);
}

void recomp_overlay_hud_publish_frame_data(const RecompOverlayFrameData *data)
{
    recomp_overlay_hud_publish_frame_data_at(data, recomp_host_monotonic_ms());
}

void recomp_overlay_hud_publish_netplay_at(const RecompOverlayNetplayStats *stats, double now_ms)
{
    recomp_host_spinlock_lock(&hud_lock);
    if (stats == NULL) {
        memset(&published_netplay, 0, sizeof published_netplay);
        published_netplay_ms = 0.0;
    } else {
        published_netplay = *stats;
        published_netplay_ms = stats->visible ? now_ms : 0.0;
    }
    recomp_host_spinlock_unlock(&hud_lock);
}

void recomp_overlay_hud_publish_netplay(const RecompOverlayNetplayStats *stats)
{
    recomp_overlay_hud_publish_netplay_at(stats, recomp_host_monotonic_ms());
}

void recomp_overlay_hud_publish_stage_variant_at(const RecompOverlayStageVariant *variant, double now_ms)
{
    recomp_host_spinlock_lock(&hud_lock);
    if (variant == NULL) {
        memset(&published_stage_variant, 0, sizeof published_stage_variant);
        published_stage_variant_ms = 0.0;
    } else {
        published_stage_variant = *variant;
        published_stage_variant_ms = variant->visible ? now_ms : 0.0;
    }
    recomp_host_spinlock_unlock(&hud_lock);
}

void recomp_overlay_hud_publish_stage_variant(const RecompOverlayStageVariant *variant)
{
    recomp_overlay_hud_publish_stage_variant_at(variant, recomp_host_monotonic_ms());
}

void recomp_overlay_hud_publish_random_hint_at(const RecompOverlayRandomHint *hint, double now_ms)
{
    recomp_host_spinlock_lock(&hud_lock);
    if (hint == NULL) {
        memset(&published_random_hint, 0, sizeof published_random_hint);
        published_random_hint_ms = 0.0;
    } else {
        published_random_hint = *hint;
        published_random_hint_ms = hint->visible ? now_ms : 0.0;
    }
    recomp_host_spinlock_unlock(&hud_lock);
}

void recomp_overlay_hud_publish_random_hint(const RecompOverlayRandomHint *hint)
{
    recomp_overlay_hud_publish_random_hint_at(hint, recomp_host_monotonic_ms());
}

bool recomp_overlay_hud_take_all_at(RecompOverlayHudSnapshot *out, double now_ms)
{
    if (out == NULL) return false;
    memset(out, 0, sizeof *out);
    recomp_host_spinlock_lock(&hud_lock);
    if (!hud_hidden) {
        if (frame_data_fresh(now_ms)) out->frame_data = published_frame_data;
        if (netplay_fresh(now_ms)) out->netplay = published_netplay;
        if (stage_variant_fresh(now_ms)) out->stage_variant = published_stage_variant;
        if (random_hint_fresh(now_ms)) out->random_hint = published_random_hint;
    }
    recomp_host_spinlock_unlock(&hud_lock);
    return out->frame_data.visible || out->netplay.visible || out->stage_variant.visible ||
        out->random_hint.visible;
}

bool recomp_overlay_hud_take_all(RecompOverlayHudSnapshot *out)
{
    return recomp_overlay_hud_take_all_at(out, recomp_host_monotonic_ms());
}

void recomp_overlay_hud_set_hidden(bool hidden)
{
    recomp_host_spinlock_lock(&hud_lock);
    hud_hidden = hidden;
    recomp_host_spinlock_unlock(&hud_lock);
}

bool recomp_overlay_hud_hidden(void)
{
    recomp_host_spinlock_lock(&hud_lock);
    const bool h = hud_hidden;
    recomp_host_spinlock_unlock(&hud_lock);
    return h;
}

bool recomp_overlay_hud_frame_data_visible(void)
{
    const double now_ms = recomp_host_monotonic_ms();
    recomp_host_spinlock_lock(&hud_lock);
    const bool vis = !hud_hidden && frame_data_fresh(now_ms);
    recomp_host_spinlock_unlock(&hud_lock);
    return vis;
}

bool recomp_overlay_hud_any_visible(void)
{
    const double now_ms = recomp_host_monotonic_ms();
    recomp_host_spinlock_lock(&hud_lock);
    const bool any = !hud_hidden &&
        (frame_data_fresh(now_ms) || netplay_fresh(now_ms) || stage_variant_fresh(now_ms) ||
         random_hint_fresh(now_ms));
    recomp_host_spinlock_unlock(&hud_lock);
    return any;
}
