/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "milestones.h"

#include "game_state.h"
#include "synctest.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum Milestone {
    MENU, FIGHT_START, ROUND_END, MATCH_END, SYNCTEST_FIGHT, MILESTONES,
} Milestone;

static const char *const names[MILESTONES] = {
    "menu", "fight_start", "round_end", "match_end", "synctest_fight",
};

/* A SyncTest loop matches every few frames: one line for each this many. */
enum { SYNCTEST_REPORT = 100u };

static struct {
    RecompGameProgress phase;     /* the last one that held */
    RecompGameProgress candidate;
    unsigned held;
    bool round_running;           /* so a pause starts no new round */
    bool round_over;              /* a round of this match has ended */
    const char *match_mode;       /* its mode, gone from guest RAM by match_end */
    unsigned count[MILESTONES];
    Milestone stop;
    unsigned stop_count;          /* 0: never stop */
} state;

bool recomp_milestones_stop_on(const char *spec)
{
    const char *colon = strchr(spec, ':');
    const size_t length = colon != NULL ? (size_t)(colon - spec) : strlen(spec);
    unsigned long count = 1u;
    if (colon != NULL) {
        char *end;
        if (colon[1] < '0' || colon[1] > '9') return false;
        count = strtoul(colon + 1, &end, 10);
        if (*end != '\0' || count == 0u || count > 1000000u) return false;
    }
    for (unsigned i = 0u; i < MILESTONES; ++i) {
        if (strlen(names[i]) != length || strncmp(names[i], spec, length) != 0) continue;
        state.stop = (Milestone)i;
        state.stop_count = (unsigned)count;
        return true;
    }
    return false;
}

void recomp_milestones_reset(void) { memset(&state, 0, sizeof state); }

static const char *reach(Milestone milestone, uint32_t swap)
{
    const unsigned count = ++state.count[milestone];
    const bool stop = state.stop_count == count && state.stop == milestone;
    if (milestone != SYNCTEST_FIGHT || stop || count % SYNCTEST_REPORT == 1u)
        fprintf(stderr, "[milestone] %s count=%u swap=%u mode=%s\n", names[milestone], count, swap,
            milestone == MATCH_END ? state.match_mode : recomp_game_mode_name());
    return stop ? names[milestone] : NULL;
}

const char *recomp_milestones_frame(uint32_t swap)
{
    if (recomp_synctest_replaying()) return NULL;
    const RecompGameProgress now = recomp_game_progress();
    if (now != state.candidate) {
        state.candidate = now;
        state.held = 0u;
    }
    if (now == state.phase || ++state.held < RECOMP_MILESTONE_HOLD) return NULL;
    state.phase = now;
    switch (now) {
    case RECOMP_GAME_PROGRESS_FIGHT:
        if (state.round_running) return NULL;
        state.round_running = true;
        return reach(FIGHT_START, swap);
    case RECOMP_GAME_PROGRESS_ROUND_OVER:
        if (!state.round_running) return NULL;
        state.round_running = false;
        state.round_over = true;
        state.match_mode = recomp_game_mode_name();
        return reach(ROUND_END, swap);
    case RECOMP_GAME_PROGRESS_MENU:
    case RECOMP_GAME_PROGRESS_BOOT: {
        const char *stop = NULL;
        if (state.round_over) stop = reach(MATCH_END, swap);
        state.round_over = state.round_running = false;
        if (stop == NULL && now == RECOMP_GAME_PROGRESS_MENU) stop = reach(MENU, swap);
        return stop;
    }
    case RECOMP_GAME_PROGRESS_BATTLE:
        return NULL;
    }
    return NULL;
}

const char *recomp_milestones_synctest_match(uint32_t swap)
{
    return state.phase == RECOMP_GAME_PROGRESS_FIGHT && recomp_game_progress() == RECOMP_GAME_PROGRESS_FIGHT
        ? reach(SYNCTEST_FIGHT, swap) : NULL;
}
