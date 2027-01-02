/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "host_notice.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

static void check(const char *name, bool ok)
{
    if (ok) return;
    fprintf(stderr, "FAIL host_notice: %s\n", name);
    ++failures;
}

static void set_variable(const char *name, const char *value)
{
#ifdef _WIN32
    _putenv_s(name, value);
#else
    setenv(name, value, 1);
#endif
}

static bool showing(const char *part, uint64_t now_ms)
{
    char text[RECOMP_HOST_NOTICE_TEXT];
    return recomp_host_notice_current(text, sizeof text, NULL, now_ms) && strstr(text, part) != NULL;
}

int main(void)
{
    static const char path[] = "host_notice_test.txt";
    float alpha = 0.0f;
    remove(path);

    check("nothing at the start", !recomp_host_notice_current(NULL, 0u, NULL, 0u));
    recomp_host_notice_online(0u);
    check("no known update, nothing online", !recomp_host_notice_current(NULL, 0u, NULL, 0u));
    recomp_host_notice_update("9.0.0", 0u);
    check("no own version, no update", !recomp_host_notice_current(NULL, 0u, NULL, 0u));

    /* The background check's answer comes some seconds after the start. */
    set_variable("RECOMP_VERSION", "0.9.2-Alpha");
    set_variable("RECOMP_UPDATE_NOTICE", path);
    recomp_host_notice_frame(1000u);
    FILE *file = fopen(path, "w");
    check("notice file", file != NULL);
    if (file != NULL) {
        fputs("v0.9.10\n", file);
        fclose(file);
    }
    recomp_host_notice_frame(1500u);
    check("read once a second", !recomp_host_notice_current(NULL, 0u, NULL, 1500u));
    recomp_host_notice_frame(2000u);
    check("a newer release shows", showing("Update v0.9.10 is available", 2000u));
    check("a presenter clock just behind still shows it", showing("v0.9.10", 1999u));
    check("full while it holds", recomp_host_notice_current(NULL, 0u, &alpha, 10000u) && alpha == 1.0f);
    check("fades", recomp_host_notice_current(NULL, 0u, &alpha, 10500u) && alpha > 0.4f && alpha < 0.6f);
    check("ends", !recomp_host_notice_current(NULL, 0u, NULL, 11000u));
    recomp_host_notice_frame(12000u);
    check("the file is read once", !recomp_host_notice_current(NULL, 0u, NULL, 12000u));

    recomp_host_notice_update("0.9.10", 20000u);
    recomp_host_notice_update("0.9.1", 20000u);
    recomp_host_notice_update("junk", 20000u);
    check("the same, an older or no version shows nothing", !recomp_host_notice_current(NULL, 0u, NULL, 20000u));
    recomp_host_notice_online(30000u);
    check("entering DOA ONLINE shows it again", showing("v0.9.10", 30000u));
    recomp_host_notice_update("1.0", 40000u);
    check("a newer one replaces it", showing("v1.0.0", 40000u));
    recomp_host_notice_show("Another line", 41000u);
    check("a later line replaces it", showing("Another line", 41000u) && !showing("v1.0", 41000u));

    remove(path);
    return failures != 0;
}
