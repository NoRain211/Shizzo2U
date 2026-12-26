/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "overlay_text.h"
#include "host_spinlock.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static void copy_text(char *destination, size_t size, const char *source)
{
    if (source == NULL) source = "";
    size_t length = strlen(source);
    if (length >= size) length = size - 1u;
    memcpy(destination, source, length);
    destination[length] = '\0';
}

void recomp_overlay_clear(RecompOverlayText *text)
{
    if (text != NULL) memset(text, 0, sizeof *text);
}

void recomp_overlay_set_title(RecompOverlayText *text, const char *title)
{
    if (text != NULL) copy_text(text->title, sizeof text->title, title);
}

bool recomp_overlay_add_line(RecompOverlayText *text, const char *format, ...)
{
    va_list arguments;

    if (text == NULL || format == NULL || text->count >= RECOMP_OVERLAY_LINES) return false;
    va_start(arguments, format);
    vsnprintf(text->line[text->count], sizeof text->line[text->count], format, arguments);
    va_end(arguments);
    ++text->count;
    return true;
}

void recomp_overlay_set_hint(RecompOverlayText *text, const char *hint)
{
    if (text != NULL) copy_text(text->hint, sizeof text->hint, hint);
}

bool recomp_overlay_add_control(RecompOverlayText *text, unsigned row,
    const char *key, char joiner, const char *key2, const char *label)
{
    if (text == NULL || text->camera.control_count >= RECOMP_OVERLAY_CONTROLS) return false;
    RecompOverlayControl *c = &text->camera.controls[text->camera.control_count++];
    copy_text(c->key, sizeof c->key, key);
    copy_text(c->key2, sizeof c->key2, key2);
    c->joiner = key2 != NULL && key2[0] != '\0' ? joiner : '\0';
    c->row = row;
    copy_text(c->label, sizeof c->label, label);
    return true;
}

bool recomp_overlay_empty(const RecompOverlayText *text)
{
    return text == NULL ||
        (text->title[0] == '\0' && text->count == 0u && text->hint[0] == '\0' && !text->camera.active &&
            !text->suits[0].visible && !text->suits[1].visible);
}

static RecompOverlayText published[RECOMP_OVERLAY_SOURCES];
static unsigned published_mask;
static RecompHostSpinlock published_lock = RECOMP_HOST_SPINLOCK_INIT;
static RecompOverlayPictureSource picture_source;

void recomp_overlay_publish(RecompOverlaySource source, const RecompOverlayText *text)
{
    if (text == NULL || (unsigned)source >= RECOMP_OVERLAY_SOURCES) return;
    const bool empty = recomp_overlay_empty(text);
    const unsigned bit = 1u << (unsigned)source;
    recomp_host_spinlock_lock(&published_lock);
    if (empty) {
        published_mask &= ~bit;
    } else {
        published[source] = *text;
        published_mask |= bit;
    }
    recomp_host_spinlock_unlock(&published_lock);
}

void recomp_overlay_take(RecompOverlayText *text)
{
    if (text == NULL) return;
    recomp_host_spinlock_lock(&published_lock);
    const unsigned mask = published_mask;
    if (mask != 0u) {
        for (unsigned i = 0u; i < RECOMP_OVERLAY_SOURCES; ++i) {
            if ((mask & (1u << i)) == 0u) continue;
            *text = published[i];
            recomp_host_spinlock_unlock(&published_lock);
            return;
        }
    }
    recomp_host_spinlock_unlock(&published_lock);
    text->title[0] = '\0';
    text->count = 0u;
    text->hint[0] = '\0';
    text->camera.active = false;
    text->camera.control_count = 0u;
    text->suits[0].visible = false;
    text->suits[1].visible = false;
}

void recomp_overlay_set_picture_source(RecompOverlayPictureSource source)
{
    recomp_host_spinlock_lock(&published_lock);
    picture_source = source;
    recomp_host_spinlock_unlock(&published_lock);
}

bool recomp_overlay_picture(uint32_t picture, uint8_t *rgba)
{
    recomp_host_spinlock_lock(&published_lock);
    const RecompOverlayPictureSource source = picture_source;
    recomp_host_spinlock_unlock(&published_lock);
    return picture != 0u && source != NULL && source(picture, rgba);
}
