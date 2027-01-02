/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "sparring_record.h"
#include "input_host_win32.h"
#include "input_pulse_source.h"
#include "overlay_hud.h"
#include "sparring_dummy.h"

#include <stdio.h>
#include <string.h>

enum {
    BUTTON_BACK = 0x0020u,
    FPS = 60u,
    SAVED_FRAMES = 120u,
    BACK_TAP_FRAMES = 2u, /* long enough for the game's once-a-frame poll to see it */
};

typedef enum Mode { IDLE, RECORDING, PLAYING } Mode;
typedef enum BackState { BACK_UP, BACK_WITHHELD, BACK_USED, BACK_PASSED } BackState;

static uint8_t take[RECOMP_SPARRING_RECORD_FRAMES][RECOMP_SPARRING_RECORD_PAD];
static uint8_t take_side[RECOMP_SPARRING_RECORD_FRAMES];
static unsigned length, position, saved_frames;
static Mode mode;
static bool loop_playback, ready;
static bool record_key_held, play_key_held;

static struct {
    BackState back;
    unsigned tap_frames;
    bool held[2], swallowed[2]; /* White, Black */
} pads[RECOMP_INPUT_PORT_COUNT];

void recomp_sparring_record_set_loop(bool loop) { loop_playback = loop; }

static void stop_recording(void)
{
    mode = IDLE;
    saved_frames = length != 0u ? SAVED_FRAMES : 0u;
}

static void toggle_record(void)
{
    if (!ready) return;
    if (mode == RECORDING) {
        stop_recording();
        return;
    }
    mode = RECORDING;
    length = 0u;
}

static void toggle_play(void)
{
    if (!ready) return;
    if (mode == PLAYING) {
        mode = IDLE;
        return;
    }
    if (mode == RECORDING) stop_recording();
    if (length == 0u) return;
    mode = PLAYING;
    position = saved_frames = 0u;
}

/* Swaps left and right in a pad record, as input_update_pad_state (0xfa760) lays it out. */
static void mirror_pad(uint8_t *pad)
{
    for (unsigned at = 0x00u; at < 0x14u; at += 4u) { /* held, last held, pressed, released, repeat */
        uint32_t buttons;
        memcpy(&buttons, pad + at, sizeof buttons);
        /* Left and right: bits 2 and 3 for the d-pad, 18 and 19 for the stick. */
        buttons = (buttons & ~0x000c000cu) | (buttons & 0x00040004u) << 1 | (buttons & 0x00080008u) >> 1;
        memcpy(pad + at, &buttons, sizeof buttons);
    }
    for (unsigned at = 0x1cu; at < 0x28u; at += 4u) { /* x of both sticks and of the d-pad as a stick */
        int16_t x;
        memcpy(&x, pad + at, sizeof x);
        x = x == INT16_MIN ? INT16_MAX : (int16_t)-x;
        memcpy(pad + at, &x, sizeof x);
    }
}

bool recomp_sparring_record_step(uint8_t *player, uint8_t *dummy, uint8_t camera_side)
{
    if (mode == RECORDING) {
        take_side[length] = camera_side;
        memcpy(take[length++], player, RECOMP_SPARRING_RECORD_PAD);
        memcpy(dummy, player, RECOMP_SPARRING_RECORD_PAD);
        memset(player, 0, RECOMP_SPARRING_RECORD_PAD);
        if (length == RECOMP_SPARRING_RECORD_FRAMES) stop_recording();
        return true;
    }
    if (mode == PLAYING) {
        memcpy(dummy, take[position], RECOMP_SPARRING_RECORD_PAD);
        if (take_side[position++] != camera_side) mirror_pad(dummy);
        if (position == length) {
            position = 0u;
            if (!loop_playback) mode = IDLE;
        }
        return true;
    }
    return false;
}

void recomp_sparring_record_filter_pad(uint32_t port, RecompInputGamepad *gamepad)
{
    if (port >= RECOMP_INPUT_PORT_COUNT) return;
    if (gamepad == NULL) {
        memset(&pads[port], 0, sizeof pads[port]);
        return;
    }
    BackState *back = &pads[port].back;
    if ((gamepad->buttons & BUTTON_BACK) == 0u) {
        if (*back == BACK_WITHHELD && ready) pads[port].tap_frames = BACK_TAP_FRAMES;
        *back = BACK_UP;
    } else if (*back == BACK_UP) {
        *back = ready ? BACK_WITHHELD : BACK_PASSED;
    }
    /* Start + Back + LT + RT is the soft reset. */
    if (*back != BACK_UP && (gamepad->buttons & RECOMP_INPUT_BUTTON_START) != 0u) *back = BACK_PASSED;

    static const unsigned ANALOG[2] = {RECOMP_INPUT_ANALOG_WHITE, RECOMP_INPUT_ANALOG_BLACK};
    for (unsigned i = 0u; i < 2u; ++i) {
        const bool down = gamepad->analog_buttons[ANALOG[i]] > RECOMP_INPUT_ANALOG_DOWN;
        if (down && !pads[port].held[i] && (*back == BACK_WITHHELD || *back == BACK_USED)) {
            *back = BACK_USED;
            pads[port].swallowed[i] = true;
            if (i == 0u) toggle_record();
            else toggle_play();
        }
        pads[port].held[i] = down;
        if (!down) pads[port].swallowed[i] = false;
        if (pads[port].swallowed[i]) gamepad->analog_buttons[ANALOG[i]] = 0u;
    }
    if (*back == BACK_WITHHELD || *back == BACK_USED) gamepad->buttons &= (uint16_t)~BUTTON_BACK;
    if (pads[port].tap_frames != 0u) gamepad->buttons |= BUTTON_BACK;
}

/* Alt+F9 and Alt+F2 belong to GPU overlays; a key bound to a game button stays the game's. */
static bool hotkey(RecompInputHostKey key)
{
    return ready && !recomp_input_host_key(RECOMP_INPUT_HOST_KEY_ALT) &&
        !recomp_input_host_key_bound(key) && recomp_input_host_key(key);
}

static void publish(void)
{
#define SECONDS(frames) (frames) / FPS, (frames) % FPS * 10u / FPS
    RecompOverlaySparringRecord pill = {.visible = true};
    if (mode == RECORDING) {
        pill.state = RECOMP_OVERLAY_SPARRING_RECORDING;
        snprintf(pill.label, sizeof pill.label, "REC %u.%us / %u.%us",
            SECONDS(length), SECONDS((unsigned)RECOMP_SPARRING_RECORD_FRAMES));
    } else if (mode == PLAYING) {
        pill.state = RECOMP_OVERLAY_SPARRING_PLAYING;
        snprintf(pill.label, sizeof pill.label, "PLAY %u.%us / %u.%us%s",
            SECONDS(position), SECONDS(length), loop_playback ? " [LOOP]" : "");
    } else if (saved_frames != 0u) {
        --saved_frames;
        pill.state = RECOMP_OVERLAY_SPARRING_SAVED;
        snprintf(pill.label, sizeof pill.label, "SAVED %u.%us", SECONDS(length));
    } else {
        pill.visible = false;
    }
#undef SECONDS
    recomp_overlay_hud_publish_sparring_record(&pill);
}

void recomp_sparring_record_frame(bool controls)
{
    const bool fight = recomp_sparring_dummy_fight();
    ready = fight && controls;
    if (!fight) {
        mode = IDLE;
        length = position = saved_frames = 0u;
    }
    for (unsigned port = 0u; port < RECOMP_INPUT_PORT_COUNT; ++port) {
        if (!ready) pads[port].tap_frames = 0u;
        else if (pads[port].tap_frames != 0u) --pads[port].tap_frames;
    }

    const bool record_key = hotkey(RECOMP_INPUT_HOST_KEY_F9), play_key = hotkey(RECOMP_INPUT_HOST_KEY_F2);
    if (record_key && !record_key_held) toggle_record();
    if (play_key && !play_key_held) toggle_play();
    record_key_held = record_key;
    play_key_held = play_key;
    publish();
}
