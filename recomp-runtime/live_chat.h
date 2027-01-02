/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_LIVE_CHAT_H
#define DOA2U_RECOMP_LIVE_CHAT_H

/* Twitch-style in-game and spectator text chat overlay state. Lives strictly
   in host memory (never touches guest RAM or rollback snapshots). */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    RECOMP_LIVE_CHAT_HISTORY = 24,
    RECOMP_LIVE_CHAT_TEXT_MAX = 180,
    RECOMP_LIVE_CHAT_TAG_MAX = 16,
    RECOMP_LIVE_CHAT_FADE_MS = 10000,
    RECOMP_LIVE_CHAT_HOLD_MS = 8000,
};

/* PC Settings > HUD > Text Chat: where the overlay draws, or Off (hidden, T ignored). */
typedef enum RecompLiveChatPlacement {
    RECOMP_LIVE_CHAT_LEFT = 0,    /* panel in the bottom-left corner */
    RECOMP_LIVE_CHAT_STRETCH = 1, /* panel across the bottom */
    RECOMP_LIVE_CHAT_FLOAT = 2,   /* shadowed text across the bottom, no panel */
    RECOMP_LIVE_CHAT_OFF = 3,
    RECOMP_LIVE_CHAT_PLACEMENTS = 4
} RecompLiveChatPlacement;

typedef struct RecompLiveChatMessage {
    uint64_t xuid; /* 0 for a local system notice */
    char gamertag[RECOMP_LIVE_CHAT_TAG_MAX];
    char text[RECOMP_LIVE_CHAT_TEXT_MAX + 1];
    uint64_t time_ms;
} RecompLiveChatMessage;

typedef struct RecompLiveChatSnapshot {
    bool active;
    bool watching_tv;
    bool hidden;
    bool typing;
    RecompLiveChatPlacement placement;
    uint64_t now_ms;
    char draft[RECOMP_LIVE_CHAT_TEXT_MAX + 1];
    uint32_t count;
    RecompLiveChatMessage messages[RECOMP_LIVE_CHAT_HISTORY];
} RecompLiveChatSnapshot;

typedef bool (*RecompLiveChatSender)(const uint8_t kid[8], const char *text);
/* The XUID of the player with this name in the session, for one who has not chatted. */
typedef bool (*RecompLiveChatRoster)(const char *name, uint64_t *xuid);

void recomp_live_chat_reset(void);
void recomp_live_chat_set_sender(RecompLiveChatSender sender);
void recomp_live_chat_set_roster(RecompLiveChatRoster roster); /* survives recomp_live_chat_reset, as the sender does */
/* Survives recomp_live_chat_reset; under Off the next tick closes an open input box. */
void recomp_live_chat_set_placement(unsigned placement);
/* Pass the joined or watched session id each frame, or NULL outside a session.
   Leaving or switching sessions clears history and draft. */
void recomp_live_chat_set_session(const uint8_t kid[8], bool watching_tv);
/* Appends a chat message received from the matchmaker (drops mismatched session
   or messages rejected by the client-side slur filter, and players muted here). */
void recomp_live_chat_receive(const uint8_t kid[8], uint64_t xuid, const char *gamertag,
    const char *text, uint64_t now_ms);
/* A local system notice, seen only here. False while the overlay does not draw
   (no session, hidden, or Text Chat off); the caller may try again. */
bool recomp_live_chat_notice(const char *text, uint64_t now_ms);
typedef enum RecompLiveChatSubmitResult {
    RECOMP_LIVE_CHAT_NOT_SENT = 0,
    RECOMP_LIVE_CHAT_SENT = 1,
    RECOMP_LIVE_CHAT_HANDLED_LOCAL = 2,
} RecompLiveChatSubmitResult;

/* Submits a local chat line; runs the slur filter first and shows a local
   notice when blocked. Returns true when handed to the sender. "/mute NAME"
   and "/unmute NAME" change this PC's mute list (live_mute.h) and are never
   sent; "/mute" alone lists it. */
bool recomp_live_chat_submit(const char *text, uint64_t now_ms);
/* Like recomp_live_chat_submit, but distinguishes a local command
   (RECOMP_LIVE_CHAT_HANDLED_LOCAL) from an unsent line so scripted callers
   do not retry completed mute commands. */
RecompLiveChatSubmitResult recomp_live_chat_submit_ex(const char *text, uint64_t now_ms);
/* Processes hotkeys (T to open chat input, F8 to toggle visibility) and drains
   typed characters while typing. */
void recomp_live_chat_tick(uint64_t now_ms, bool key_t_down, bool key_f8_down);
/* Thread-safe queries for the presenter's ImGui overlay pass. */
bool recomp_live_chat_should_draw(uint64_t now_ms);
bool recomp_live_chat_snapshot(RecompLiveChatSnapshot *out, uint64_t now_ms);

#ifdef __cplusplus
}
#endif

#endif
