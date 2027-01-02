/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "overlay_hud.h"
#include "host_spinlock.h"
#include "host_time.h"

#include <stdio.h>
#include <string.h>

static RecompOverlayFrameData published_frame_data;
static double published_frame_data_ms;
static RecompOverlayNetplayStats published_netplay;
static RecompOverlayStageVariant published_stage_variant;
static RecompOverlayRandomHint published_random_hint;
static RecompOverlayHudNotice published_hud_notice;
static RecompOverlaySparringRecord published_sparring_record;
static RecompOverlayNotice published_notice;
static RecompOverlayToast published_toast;
static bool hud_hidden;
static RecompHostSpinlock hud_lock = RECOMP_HOST_SPINLOCK_INIT;

static double published_netplay_ms;
static double published_stage_variant_ms;
static double published_random_hint_ms;
static double published_hud_notice_ms;
static double published_sparring_record_ms;
static double published_notice_ms;
static double published_toast_ms;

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

static bool netplay_shown(const RecompOverlayNetplayStats *stats)
{
    return stats->visible || stats->banner != RECOMP_DESYNC_BANNER_OFF;
}

static bool netplay_fresh(double now_ms)
{
    return snapshot_fresh(netplay_shown(&published_netplay), published_netplay_ms, now_ms);
}

static bool stage_variant_fresh(double now_ms)
{
    return snapshot_fresh(published_stage_variant.visible, published_stage_variant_ms, now_ms);
}

static bool random_hint_fresh(double now_ms)
{
    return snapshot_fresh(published_random_hint.visible, published_random_hint_ms, now_ms);
}

static bool hud_notice_fresh(double now_ms)
{
    return snapshot_fresh(published_hud_notice.visible, published_hud_notice_ms, now_ms);
}

static bool sparring_record_fresh(double now_ms)
{
    return snapshot_fresh(published_sparring_record.visible, published_sparring_record_ms, now_ms);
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
        published_netplay_ms = netplay_shown(stats) ? now_ms : 0.0;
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

void recomp_overlay_hud_publish_hud_notice_at(const char *text, double now_ms)
{
    recomp_host_spinlock_lock(&hud_lock);
    published_hud_notice.visible = text != NULL;
    snprintf(published_hud_notice.text, sizeof published_hud_notice.text, "%s", text != NULL ? text : "");
    published_hud_notice_ms = text != NULL ? now_ms : 0.0;
    recomp_host_spinlock_unlock(&hud_lock);
}

void recomp_overlay_hud_publish_hud_notice(const char *text)
{
    recomp_overlay_hud_publish_hud_notice_at(text, recomp_host_monotonic_ms());
}

void recomp_overlay_hud_publish_sparring_record_at(const RecompOverlaySparringRecord *record, double now_ms)
{
    recomp_host_spinlock_lock(&hud_lock);
    if (record == NULL) {
        memset(&published_sparring_record, 0, sizeof published_sparring_record);
        published_sparring_record_ms = 0.0;
    } else {
        published_sparring_record = *record;
        published_sparring_record_ms = record->visible ? now_ms : 0.0;
    }
    recomp_host_spinlock_unlock(&hud_lock);
}

void recomp_overlay_hud_publish_sparring_record(const RecompOverlaySparringRecord *record)
{
    recomp_overlay_hud_publish_sparring_record_at(record, recomp_host_monotonic_ms());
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
        if (hud_notice_fresh(now_ms)) out->hud_notice = published_hud_notice;
        if (sparring_record_fresh(now_ms)) out->sparring_record = published_sparring_record;
    }
    recomp_host_spinlock_unlock(&hud_lock);
    return out->frame_data.visible || netplay_shown(&out->netplay) || out->stage_variant.visible ||
        out->random_hint.visible || out->hud_notice.visible || out->sparring_record.visible;
}

bool recomp_overlay_hud_take_all(RecompOverlayHudSnapshot *out)
{
    return recomp_overlay_hud_take_all_at(out, recomp_host_monotonic_ms());
}

void recomp_overlay_hud_publish_notice_at(const char *title, const char *detail, double now_ms)
{
    RecompOverlayNotice notice = {0};
    if (title != NULL) {
        notice.visible = true;
        snprintf(notice.title, sizeof notice.title, "%s", title);
        snprintf(notice.detail, sizeof notice.detail, "%s", detail != NULL ? detail : "");
    }
    recomp_host_spinlock_lock(&hud_lock);
    published_notice = notice;
    published_notice_ms = now_ms;
    recomp_host_spinlock_unlock(&hud_lock);
}

void recomp_overlay_hud_publish_notice(const char *title, const char *detail)
{
    recomp_overlay_hud_publish_notice_at(title, detail, recomp_host_monotonic_ms());
}

void recomp_overlay_hud_show_toast_at(const char *text, double now_ms)
{
    RecompOverlayToast toast = {.visible = true};
    snprintf(toast.text, sizeof toast.text, "%s", text);
    recomp_host_spinlock_lock(&hud_lock);
    published_toast = toast;
    published_toast_ms = now_ms;
    recomp_host_spinlock_unlock(&hud_lock);
}

void recomp_overlay_hud_show_toast(const char *text)
{
    recomp_overlay_hud_show_toast_at(text, recomp_host_monotonic_ms());
}

bool recomp_overlay_hud_take_messages_at(RecompOverlayMessages *out, double now_ms)
{
    memset(out, 0, sizeof *out);
    recomp_host_spinlock_lock(&hud_lock);
    if (snapshot_fresh(published_notice.visible, published_notice_ms, now_ms)) out->notice = published_notice;
    const double age = now_ms - published_toast_ms;
    if (published_toast.visible && age >= 0.0 &&
        age < (double)(RECOMP_OVERLAY_TOAST_HOLD_MS + RECOMP_OVERLAY_TOAST_FADE_MS)) {
        out->toast = published_toast;
        out->toast.alpha = age <= (double)RECOMP_OVERLAY_TOAST_HOLD_MS ? 1.0f
            : 1.0f - (float)((age - (double)RECOMP_OVERLAY_TOAST_HOLD_MS) / (double)RECOMP_OVERLAY_TOAST_FADE_MS);
    }
    recomp_host_spinlock_unlock(&hud_lock);
    return out->notice.visible || out->toast.visible;
}

bool recomp_overlay_hud_take_messages(RecompOverlayMessages *out)
{
    return recomp_overlay_hud_take_messages_at(out, recomp_host_monotonic_ms());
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
         random_hint_fresh(now_ms) || hud_notice_fresh(now_ms) || sparring_record_fresh(now_ms));
    recomp_host_spinlock_unlock(&hud_lock);
    return any;
}
