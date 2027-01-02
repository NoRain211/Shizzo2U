/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "live_chat.h"
#include "input_keyboard_win32.h"
#include "live_mute.h"

#include <stdio.h>
#include <string.h>

static int failures;

static void check(const char *name, bool ok)
{
    if (!ok) {
        fprintf(stderr, "FAIL live_chat: %s\n", name);
        ++failures;
    }
}

static uint8_t sent_kid[8];
static char sent_text[RECOMP_LIVE_CHAT_TEXT_MAX + 1];
static unsigned sent_count;

static bool fake_sender(const uint8_t kid[8], const char *text)
{
    memcpy(sent_kid, kid, 8u);
    strncpy(sent_text, text, sizeof sent_text - 1u);
    sent_text[sizeof sent_text - 1u] = '\0';
    ++sent_count;
    return true;
}

/* The snapshot copies chat.typing before its draw-status return, so read the field alone. */
static bool chat_typing(void)
{
    RecompLiveChatSnapshot snap;
    (void)recomp_live_chat_snapshot(&snap, 0u);
    return snap.typing;
}

static const char mute_file[] = "muted-players.txt"; /* in the storage folder ".", the test's own */

static void write_mutes(const char *text)
{
    FILE *file = fopen(mute_file, "wb");
    if (file == NULL) return;
    fputs(text, file);
    fclose(file);
}

static bool mutes_are(const char *text)
{
    char saved[256] = "";
    FILE *file = fopen(mute_file, "rb");
    if (file == NULL) return false;
    saved[fread(saved, 1, sizeof saved - 1u, file)] = '\0';
    fclose(file);
    return strcmp(saved, text) == 0;
}

static bool roster(const char *name, uint64_t *xuid)
{
    if (!recomp_live_mute_same_name(name, "leifang")) return false;
    *xuid = 0x51u;
    return true;
}

/* The newest line shown, a notice or a message. */
static bool last_line_is(const char *text, uint64_t now_ms)
{
    RecompLiveChatSnapshot snap;
    return recomp_live_chat_snapshot(&snap, now_ms) && strcmp(snap.messages[snap.count - 1u].text, text) == 0;
}

/* /mute and /unmute stay on this PC, silence by XUID and outlive a restart. */
static void check_mutes(const uint8_t kid[8])
{
    const uint64_t now = 50000u;
    const unsigned sent = sent_count;
    remove(mute_file);
    recomp_live_mute_load(".");
    recomp_live_chat_reset();
    recomp_live_chat_set_roster(roster);
    recomp_live_chat_set_session(kid, false);
    recomp_live_chat_receive(kid, 0x9000000000050ull, "Bass", "hi", now);
    check("a bare /mute explains itself",
        recomp_live_chat_submit_ex("/mute", now) == RECOMP_LIVE_CHAT_HANDLED_LOCAL &&
        last_line_is("Type /mute NAME to hide a player's chat and voice, /unmute NAME to undo it.", now));
    check("a chatter is muted by name and reported handled locally",
        recomp_live_chat_submit_ex("/MUTE  bass", now) == RECOMP_LIVE_CHAT_HANDLED_LOCAL &&
        recomp_live_mute_has(0x9000000000050ull) &&
        last_line_is("Muted chat and voice from bass.", now) && mutes_are("0009000000000050 bass\n"));
    recomp_live_chat_receive(kid, 0x9000000000050ull, "NewName", "still here", now);
    recomp_live_chat_receive(kid, 0x52u, "Bass", "someone else", now);
    check("the muted player's text is dropped under any name, not another's", last_line_is("someone else", now));
    check("a silent player is muted from the session's list",
        recomp_live_chat_submit_ex("/mute LeiFang", now) == RECOMP_LIVE_CHAT_HANDLED_LOCAL &&
        recomp_live_mute_has(0x51u));
    check("an unknown name mutes nobody",
        recomp_live_chat_submit_ex("/mute nobody", now) == RECOMP_LIVE_CHAT_HANDLED_LOCAL &&
        last_line_is("No player named nobody here.", now) &&
        mutes_are("0009000000000050 bass\n0000000000000051 LeiFang\n"));
    check("a bare /mute lists who is muted",
        recomp_live_chat_submit_ex("/mute", now) == RECOMP_LIVE_CHAT_HANDLED_LOCAL &&
        last_line_is("Muted: bass, LeiFang", now));

    recomp_live_mute_load(NULL);
    check("no storage, nobody muted", !recomp_live_mute_has(0x51u));
    recomp_live_mute_load(".");
    check("the list outlives a restart", recomp_live_mute_has(0x51u) && recomp_live_mute_has(0x9000000000050ull));
    check("unmuting reports handled locally",
        recomp_live_chat_submit_ex("/unmute BASS", now) == RECOMP_LIVE_CHAT_HANDLED_LOCAL);
    recomp_live_chat_receive(kid, 0x9000000000050ull, "Bass", "back", now);
    check("unmuting brings the text back", last_line_is("back", now) && mutes_are("0000000000000051 LeiFang\n"));
    check("unmuting twice says so",
        recomp_live_chat_submit_ex("/unmute bass", now) == RECOMP_LIVE_CHAT_HANDLED_LOCAL &&
        last_line_is("bass is not muted.", now));
    check("no mute command was sent", sent_count == sent);
    check("other slash lines are still chat",
        recomp_live_chat_submit_ex("/muted lol", now) == RECOMP_LIVE_CHAT_SENT && sent_count == sent + 1u);
    check("empty submit is not sent", recomp_live_chat_submit_ex("   ", now) == RECOMP_LIVE_CHAT_NOT_SENT);

    write_mutes("junk\r\n00000000000000aa Ayane\r\nzzzzzzzzzzzzzzzz Bad\n0000000000000000 Zero\n");
    recomp_live_mute_load(".");
    uint64_t xuid = 0u;
    check("damaged lines are skipped", recomp_live_mute_find("ayane", &xuid) && xuid == 0xaau &&
        !recomp_live_mute_find("Bad", &xuid) && !recomp_live_mute_has(0u));
    recomp_live_mute_load("no-such-folder");
    recomp_live_chat_receive(kid, 0x53u, "Zack", "yo", now);
    (void)recomp_live_chat_submit("/mute Zack", now);
    check("a mute that cannot be saved still works and says so", recomp_live_mute_has(0x53u) &&
        last_line_is("Muted chat and voice from Zack until the game closes; the list could not be saved.", now));
    remove(mute_file);
    recomp_live_mute_load(NULL);
}

int main(void)
{
    static const uint8_t kid_a[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    static const uint8_t kid_b[8] = {9, 8, 7, 6, 5, 4, 3, 2};
    RecompLiveChatSnapshot snap;

    recomp_input_keyboard_reset();
    recomp_live_chat_reset();
    recomp_live_chat_set_sender(fake_sender);

    check("inactive draws nothing", !recomp_live_chat_should_draw(1000u));
    recomp_live_chat_set_session(kid_a, false);

    /* Open chat with T; opening 't' char must be flushed and not appear in draft. */
    recomp_input_keyboard_char('t');
    recomp_live_chat_tick(1000u, true, false);
    check("typing opened", recomp_input_keyboard_text_wanted() && recomp_live_chat_snapshot(&snap, 1000u) && snap.typing);
    check("opening t flushed", recomp_live_chat_snapshot(&snap, 1000u) && snap.draft[0] == '\0');

    /* Type message with backspace and submit with Enter. */
    recomp_live_chat_tick(1016u, false, false);
    const char *typed = "gg wpx\b!\r";
    for (const char *c = typed; *c != '\0'; ++c) recomp_input_keyboard_char((uint32_t)(unsigned char)*c);
    recomp_live_chat_tick(1032u, false, false);
    (void)recomp_live_chat_snapshot(&snap, 1032u);
    check("typing closed after enter", !recomp_input_keyboard_text_wanted() && !snap.typing);
    check("sent clean line", sent_count == 1u && memcmp(sent_kid, kid_a, 8u) == 0 && strcmp(sent_text, "gg wp!") == 0);

    /* Slur blocked client-side on submit with a local notice. */
    check("slur blocked on send", !recomp_live_chat_submit("go away n i g g e r", 1100u));
    check("blocked message not sent", sent_count == 1u);
    check("local notice shown", recomp_live_chat_snapshot(&snap, 1100u) && snap.count == 1u && snap.messages[0].xuid == 0u);

    /* Receive normal message and drop banned or mismatched-session messages. */
    recomp_live_chat_receive(kid_b, 42u, "Stranger", "wrong lobby", 1200u);
    recomp_live_chat_receive(kid_a, 42u, "BadGuy", "f a g g o t", 1200u);
    recomp_live_chat_receive(kid_a, 42u, "Hayabusa", "great hit, leroy!", 1250u);
    check("only valid message received",
        recomp_live_chat_snapshot(&snap, 1250u) && snap.count == 2u &&
        strcmp(snap.messages[1].gamertag, "Hayabusa") == 0 &&
        strcmp(snap.messages[1].text, "great hit, leroy!") == 0);

    /* Auto-fade after RECOMP_LIVE_CHAT_FADE_MS when not typing. */
    check("faded after window", !recomp_live_chat_should_draw(1250u + RECOMP_LIVE_CHAT_FADE_MS));

    /* The same notice again keeps the one line up. */
    check("notice shown", recomp_live_chat_notice("Costumes differ", 15000u) && recomp_live_chat_notice("Costumes differ", 19000u));
    check("notice refreshed, not repeated", recomp_live_chat_snapshot(&snap, 19000u) && snap.count == 1u &&
        strcmp(snap.messages[0].text, "Costumes differ") == 0 && recomp_live_chat_should_draw(28000u));

    /* The renderer draws the last few messages: a notice said again moves behind newer chat,
       and stays one message in a full, wrapped history too. */
    recomp_live_chat_set_session(kid_b, false);
    for (unsigned i = 0u; i < RECOMP_LIVE_CHAT_HISTORY + 5u; ++i) {
        char line[16];
        snprintf(line, sizeof line, "line %u", i);
        if (i == 10u) (void)recomp_live_chat_notice("Costumes differ", 19000u);
        recomp_live_chat_receive(kid_b, 43u, "Kasumi", line, 19000u);
    }
    check("notice moves to the end", recomp_live_chat_notice("Costumes differ", 19100u) &&
        recomp_live_chat_snapshot(&snap, 19100u) && snap.count == RECOMP_LIVE_CHAT_HISTORY &&
        strcmp(snap.messages[snap.count - 1u].text, "Costumes differ") == 0 &&
        strcmp(snap.messages[snap.count - 2u].text, "line 28") == 0 && strcmp(snap.messages[0].text, "line 6") == 0);
    recomp_live_chat_set_session(kid_a, false);

    /* F8 hides and unhides chat, including cancelling an open input box. */
    recomp_live_chat_receive(kid_a, 43u, "Kasumi", "rematch?", 20000u);
    check("visible before hide", recomp_live_chat_should_draw(20050u));
    recomp_live_chat_tick(20055u, true, false);
    check("typing opened before F8", recomp_input_keyboard_text_wanted() && recomp_live_chat_snapshot(&snap, 20055u) && snap.typing);
    recomp_live_chat_tick(20060u, false, true);
    (void)recomp_live_chat_snapshot(&snap, 20060u);
    check("F8 while typing cancels input and hides chat",
        !recomp_input_keyboard_text_wanted() && !snap.typing && snap.hidden && !recomp_live_chat_should_draw(20060u));
    recomp_live_chat_tick(20070u, false, false);
    recomp_live_chat_tick(20080u, false, true);
    check("shown after second F8", recomp_live_chat_should_draw(20080u));

    /* A notice nobody can see yet is kept, once, but says it was not shown. */
    recomp_live_chat_tick(20081u, false, false);
    recomp_live_chat_tick(20082u, false, true);
    check("hidden notice not shown", !recomp_live_chat_notice("Christie differs", 20083u));
    recomp_live_chat_receive(kid_a, 43u, "Kasumi", "ready?", 20084u);
    check("still hidden", !recomp_live_chat_notice("Christie differs", 40000u));
    recomp_live_chat_tick(40001u, false, false);
    recomp_live_chat_tick(40002u, false, true);
    check("notice up once chat is back", recomp_live_chat_notice("Christie differs", 40003u) &&
        recomp_live_chat_snapshot(&snap, 40003u) && snap.count == 1u && strcmp(snap.messages[0].text, "Christie differs") == 0);
    recomp_live_chat_tick(40004u, false, false);
    recomp_live_chat_set_placement(RECOMP_LIVE_CHAT_OFF);
    check("notice with Text Chat off not shown", !recomp_live_chat_notice("Christie differs", 40005u));
    recomp_live_chat_set_placement(RECOMP_LIVE_CHAT_LEFT);

    /* Switch to a TV channel, then tune away while typing. */
    recomp_live_chat_set_session(kid_b, true);
    check("session change clears history", !recomp_live_chat_should_draw(20100u));
    recomp_live_chat_tick(20101u, true, false);
    recomp_input_keyboard_char('g');
    recomp_live_chat_tick(20102u, false, false);
    check("TV chat draft", recomp_live_chat_snapshot(&snap, 20102u) && snap.watching_tv &&
        strcmp(snap.draft, "g") == 0);
    recomp_live_chat_set_session(NULL, false);
    check("leaving TV stops typing", !recomp_input_keyboard_text_wanted() && !chat_typing());
    recomp_live_chat_set_session(kid_a, true);
    recomp_live_chat_receive(kid_b, 42u, "Stranger", "late message", 20103u);
    check("old channel dropped", !recomp_live_chat_snapshot(&snap, 20103u) && snap.draft[0] == '\0');
    check("chat uses the watched session", recomp_live_chat_submit("gg", 20104u) &&
        sent_count == 2u && memcmp(sent_kid, kid_a, 8u) == 0);

    /* Posting with Enter or cancelling with Esc/F8 must swallow held keys from
       gamepad sampling until released, while preserving F8 hotkey polling. */
    uint8_t keys[RECOMP_INPUT_KEY_COUNT];
    recomp_input_keyboard_reset();
    recomp_live_chat_tick(20150u, false, false);
    recomp_live_chat_tick(20200u, true, false);
    check("reopened chat for swallow check", chat_typing() && recomp_input_keyboard_text_wanted());
    recomp_input_keyboard_event('S', true);
    recomp_input_keyboard_char('s');
    recomp_input_keyboard_event(0x0du, true);
    recomp_input_keyboard_char('\r');
    recomp_live_chat_tick(20216u, false, false);
    check("closed after post", !chat_typing() && !recomp_input_keyboard_text_wanted());
    recomp_input_keyboard_sample(keys);
    check("held Enter and S swallowed after post", !keys[0x0du] && !keys['S']);
    recomp_input_keyboard_event(0x0du, false);
    recomp_input_keyboard_event(0x0du, true);
    recomp_input_keyboard_sample(keys);
    check("fresh Enter works after release", keys[0x0du] == 1u && !keys['S']);
    recomp_input_keyboard_reset();

    recomp_live_chat_tick(20300u, true, false);
    recomp_input_keyboard_event(0x1bu, true);
    recomp_input_keyboard_char(0x1bu);
    recomp_live_chat_tick(20316u, false, false);
    recomp_input_keyboard_sample(keys);
    check("held Esc swallowed after cancel", !chat_typing() && !keys[0x1bu]);
    recomp_input_keyboard_reset();

    recomp_live_chat_tick(20400u, true, false);
    recomp_input_keyboard_event(0x77u, true);
    recomp_input_keyboard_sample(keys);
    check("F8 polled while typing", !keys[0x77u] && recomp_input_keyboard_poll_key(0x77u));
    recomp_live_chat_tick(20416u, false, recomp_input_keyboard_poll_key(0x77u));
    recomp_input_keyboard_sample(keys);
    check("held F8 swallowed for game but still polled for chat",
        !chat_typing() && !keys[0x77u] && recomp_input_keyboard_poll_key(0x77u));
    recomp_input_keyboard_reset();

    /* Text Chat placement: survives reset, reaches the snapshot; Off hides the
       overlay, ignores T and closes an open input box. */
    recomp_live_chat_set_placement(RECOMP_LIVE_CHAT_FLOAT);
    recomp_live_chat_reset();
    recomp_live_chat_set_session(kid_a, false);
    recomp_live_chat_receive(kid_a, 44u, "Ayane", "gg", 30000u);
    check("float placement kept across reset",
        recomp_live_chat_snapshot(&snap, 30000u) && snap.placement == RECOMP_LIVE_CHAT_FLOAT);
    recomp_live_chat_tick(30010u, true, false);
    check("typing opened before off", chat_typing() && recomp_input_keyboard_text_wanted());
    recomp_live_chat_set_placement(RECOMP_LIVE_CHAT_OFF);
    recomp_live_chat_tick(30020u, false, false);
    check("off closes typing and hides", !chat_typing() && !recomp_input_keyboard_text_wanted() &&
        !recomp_live_chat_should_draw(30020u) && !recomp_live_chat_snapshot(&snap, 30020u));
    recomp_live_chat_tick(30030u, true, false);
    check("off ignores T", !chat_typing() && !recomp_input_keyboard_text_wanted());
    recomp_live_chat_set_placement(99u);
    check("unknown placement is left", recomp_live_chat_snapshot(&snap, 30040u) &&
        snap.placement == RECOMP_LIVE_CHAT_LEFT);
    check_mutes(kid_a);

    if (failures != 0) return 1;
    puts("PASS live chat handles typing, hotkeys, filtering, fading, session transitions, and mutes");
    return 0;
}
