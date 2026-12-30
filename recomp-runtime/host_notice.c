/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "host_notice.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
static SRWLOCK notice_lock = SRWLOCK_INIT;
#else
#include <pthread.h>
static pthread_mutex_t notice_lock = PTHREAD_MUTEX_INITIALIZER;
#define AcquireSRWLockExclusive pthread_mutex_lock
#define ReleaseSRWLockExclusive pthread_mutex_unlock
#endif

enum { VERSION_PARTS = 4, POLL_MS = 1000, POLLS = 60 };

/* The game thread writes these and the presenter's thread reads them. */
static char shown[RECOMP_HOST_NOTICE_TEXT];
static uint64_t shown_ms;

/* The game thread's own. */
static unsigned update[VERSION_PARTS]; /* the newest release reported, zeros for none */
static unsigned polls;
static uint64_t polled_ms;

/* The numbers of a release tag such as v0.9.2-Alpha. */
static bool read_version(const char *text, unsigned out[VERSION_PARTS])
{
    memset(out, 0, VERSION_PARTS * sizeof out[0]);
    if (text == NULL) return false;
    text += strcspn(text, "0123456789");
    return sscanf(text, "%5u.%5u.%5u.%5u", &out[0], &out[1], &out[2], &out[3]) >= 2;
}

static bool newer(const unsigned a[VERSION_PARTS], const unsigned b[VERSION_PARTS])
{
    for (unsigned i = 0u; i < VERSION_PARTS; ++i)
        if (a[i] != b[i]) return a[i] > b[i];
    return false;
}

void recomp_host_notice_show(const char *text, uint64_t now_ms)
{
    AcquireSRWLockExclusive(&notice_lock);
    snprintf(shown, sizeof shown, "%s", text);
    shown_ms = now_ms;
    ReleaseSRWLockExclusive(&notice_lock);
}

void recomp_host_notice_online(uint64_t now_ms)
{
    if (update[0] == 0u && update[1] == 0u && update[2] == 0u && update[3] == 0u) return;
    char text[RECOMP_HOST_NOTICE_TEXT];
    int length = snprintf(text, sizeof text, "Update v%u.%u.%u", update[0], update[1], update[2]);
    if (update[3] != 0u) length += snprintf(text + length, sizeof text - (size_t)length, ".%u", update[3]);
    snprintf(text + length, sizeof text - (size_t)length,
        " is available. Open the Launcher to update; online play needs the same version.");
    recomp_host_notice_show(text, now_ms);
}

void recomp_host_notice_update(const char *version, uint64_t now_ms)
{
    unsigned found[VERSION_PARTS], own[VERSION_PARTS];
    if (!read_version(version, found) || !read_version(getenv("RECOMP_VERSION"), own)) return;
    if (!newer(found, own) || !newer(found, update)) return;
    memcpy(update, found, sizeof update);
    recomp_host_notice_online(now_ms);
}

void recomp_host_notice_frame(uint64_t now_ms)
{
    if (polls >= POLLS || (polls != 0u && now_ms - polled_ms < POLL_MS)) return;
    ++polls;
    polled_ms = now_ms;
    const char *path = getenv("RECOMP_UPDATE_NOTICE");
    FILE *file = path != NULL ? fopen(path, "r") : NULL;
    if (file == NULL) return;
    char version[32];
    if (fgets(version, sizeof version, file) != NULL) recomp_host_notice_update(version, now_ms);
    fclose(file);
    polls = POLLS; /* run_game.py writes it whole, once */
}

bool recomp_host_notice_current(char *text, size_t size, float *alpha, uint64_t now_ms)
{
    AcquireSRWLockExclusive(&notice_lock);
    /* The presenter may have read its clock just before the game thread showed the line. */
    const uint64_t age = now_ms > shown_ms ? now_ms - shown_ms : 0u;
    const bool on = shown[0] != '\0' && age < RECOMP_HOST_NOTICE_HOLD_MS + RECOMP_HOST_NOTICE_FADE_MS;
    if (on) {
        if (text != NULL) snprintf(text, size, "%s", shown);
        if (alpha != NULL)
            *alpha = age <= RECOMP_HOST_NOTICE_HOLD_MS ? 1.0f
                : 1.0f - (float)(age - RECOMP_HOST_NOTICE_HOLD_MS) / (float)RECOMP_HOST_NOTICE_FADE_MS;
    }
    ReleaseSRWLockExclusive(&notice_lock);
    return on;
}
