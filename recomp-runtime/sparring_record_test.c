/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "sparring_record.h"
#include "input_host_win32.h"
#include "kernel_abi.h"
#include "overlay_hud.h"
#include "sparring_dummy.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    STICK_BITS = 0x0001f4c0u,
    POPUP_UPDATE = 0x00011710u,
    BATTLE_MODE = 0x0087cfa0u,
    HUMAN = 0x0087ae30u,
    SIDE_STRIDE = 0x94u,
    FRONTEND_SELECTED_MODE = 0x00df57b4u,
    SIDE_IN_USE = 0x008a56d4u,
    PAD_SIDE = 0x008a56f4u,
    PLAYER_PAD_INDEX = 0x008a56dcu,
    PLAYER_PADS = 0x0087d260u,
    CONNECTED_PADS = 0x00a94a68u,
    PADS = 0x00a94a70u,
    PAD_SIZE = 0x30u,
    CAMERA_SIDE = 0x0087d49fu,
    START = 0x10u,
    BACK = 0x20u,
    BLACK = 4u,
    WHITE = 5u,
    NOT_LENT = 0u, /* what the dummy reads when the CPU has it */
};

RecompRuntime recomp_runtime;
uint8_t *recomp_fast_ram;

uint8_t *recomp_memory(uint32_t address, size_t width)
{
    if (address + width > RECOMP_XBOX_RAM_SIZE) abort();
    return recomp_fast_ram + address;
}

uint32_t *recomp_memory_u32_checked(uint32_t address)
{
    return (uint32_t *)(void *)recomp_memory(address, 4u);
}

static uint8_t *b(uint32_t address) { return recomp_memory(address, 1u); }

static bool in_fight, active_fight, keys[RECOMP_INPUT_HOST_KEY_COUNT], bound[RECOMP_INPUT_HOST_KEY_COUNT];
static unsigned failures, player;
static uint8_t seen_player, seen_dummy; /* what the fight's input pass read */
static uint8_t seen_record[PAD_SIZE];   /* the dummy's, in full */
static bool mixed_records;              /* records that are not one repeated byte */

bool recomp_vs_cpu_active(void) { return false; }
bool recomp_game_in_fight(void) { return in_fight; }
bool recomp_game_in_active_fight(void) { return active_fight; }
bool recomp_input_host_key(RecompInputHostKey key) { return keys[key]; }
bool recomp_input_host_key_bound(RecompInputHostKey key) { return bound[key]; }

static void expect(const char *name, bool ok)
{
    if (!ok) {
        fprintf(stderr, "FAIL %s\n", name);
        ++failures;
    }
}

static uint8_t whole_record(unsigned side)
{
    const uint8_t *record = b(PLAYER_PADS + side * PAD_SIZE);
    if (!mixed_records) for (unsigned i = 1u; i < PAD_SIZE; ++i) expect("whole record", record[i] == record[0]);
    return record[0];
}

void sub_0001F4C0(void)
{
    if (kernel_arg(1u) == 3u) {
        const unsigned dummy = 1u - player;
        const bool lent = *b(HUMAN + dummy * SIDE_STRIDE) == 1u;
        seen_player = whole_record(player);
        seen_dummy = lent ? whole_record(dummy) : NOT_LENT;
        memcpy(seen_record, b(PLAYER_PADS + dummy * PAD_SIZE), PAD_SIZE);
    }
    kernel_return_caller_cleanup(0u);
}

void sub_00011710(void) { kernel_return_caller_cleanup(0u); }

static void sparring(unsigned side)
{
    player = side;
    in_fight = active_fight = true;
    *b(BATTLE_MODE) = 9u;
    *recomp_memory_u32(FRONTEND_SELECTED_MODE) = 6u;
    *recomp_memory_u32(CONNECTED_PADS) = 1u;
    memset(b(PAD_SIDE), 0xff, 4u);
    *b(PAD_SIDE) = (uint8_t)side;
    *b(PLAYER_PAD_INDEX + side) = 0u;
    *b(PLAYER_PAD_INDEX + 1u - side) = 0xffu;
    *b(SIDE_IN_USE + side) = *b(HUMAN + side * SIDE_STRIDE) = 1u;
    *b(SIDE_IN_USE + 1u - side) = *b(HUMAN + (1u - side) * SIDE_STRIDE) = 0u;
}

/* One game frame: the fight's input pass with this record from the player, then the Swap. */
static void frame_record(const uint8_t *input)
{
    uint8_t *mine = b(PLAYER_PADS + player * PAD_SIZE), *theirs = b(PLAYER_PADS + (1u - player) * PAD_SIZE);
    memcpy(mine, input, PAD_SIZE);
    memset(theirs, 0xeeu, PAD_SIZE);
    for (uint32_t slot = 0u; slot < 4u; ++slot)
        kernel_call_lifted(recomp_sparring_dummy_lookup_manual(STICK_BITS), &slot, 1u);
    kernel_call_lifted(recomp_sparring_dummy_lookup_manual(POPUP_UPDATE), NULL, 0u);
    expect("guest records restored", memcmp(mine, input, PAD_SIZE) == 0 &&
        theirs[0] == 0xeeu && theirs[PAD_SIZE - 1u] == 0xeeu &&
        *b(HUMAN + (1u - player) * SIDE_STRIDE) == 0u && *b(PLAYER_PAD_INDEX + 1u - player) == 0xffu);
    recomp_sparring_record_frame(active_fight);
}

static void frame(uint8_t input)
{
    uint8_t record[PAD_SIZE];
    memset(record, input, sizeof record);
    frame_record(record);
}

static void tap(RecompInputHostKey key)
{
    keys[key] = true;
    recomp_sparring_record_frame(active_fight);
    recomp_sparring_record_frame(active_fight); /* held: one press */
    keys[key] = false;
    recomp_sparring_record_frame(active_fight);
}
#define RECORD() tap(RECOMP_INPUT_HOST_KEY_F9)
#define PLAY() tap(RECOMP_INPUT_HOST_KEY_F2)

static bool pill(const char *label)
{
    RecompOverlayHudSnapshot hud;
    const bool shown = recomp_overlay_hud_take_all(&hud) && hud.sparring_record.visible;
    return label == NULL ? !shown : shown && strcmp(hud.sparring_record.label, label) == 0;
}

static void record_and_play(void)
{
    frame(9u);
    expect("idle: the player plays, the CPU has the dummy", seen_player == 9u && seen_dummy == NOT_LENT && pill(NULL));
    PLAY();
    frame(9u);
    expect("nothing to play", seen_dummy == NOT_LENT && pill(NULL));

    RECORD();
    for (uint8_t i = 1u; i <= 90u; ++i) {
        frame(i);
        expect("recording moves the dummy and stills the player", seen_player == 0u && seen_dummy == i);
    }
    expect("recording pill", pill("REC 1.5s / 10.0s"));
    RECORD();
    expect("saved pill", pill("SAVED 1.5s"));
    frame(9u);
    expect("control returns", seen_player == 9u && seen_dummy == NOT_LENT);
    for (unsigned i = 0u; i < 120u; ++i) frame(9u);
    expect("saved pill goes away", pill(NULL));

    PLAY();
    for (uint8_t i = 1u; i <= 90u; ++i) {
        frame(200u);
        expect("playback: exact frames, the player plays", seen_player == 200u && seen_dummy == i);
        if (i == 60u) expect("playing pill", pill("PLAY 1.0s / 1.5s"));
    }
    frame(200u);
    expect("once ends", seen_dummy == NOT_LENT && pill(NULL));

    recomp_sparring_record_set_loop(true);
    PLAY();
    for (unsigned i = 0u; i < 200u; ++i) {
        frame(200u);
        expect("loop wraps", seen_dummy == i % 90u + 1u);
    }
    expect("loop pill", pill("PLAY 0.3s / 1.5s [LOOP]"));
    PLAY();
    frame(200u);
    expect("play stops playback", seen_dummy == NOT_LENT);
    recomp_sparring_record_set_loop(false);

    /* Play while recording saves the take and plays it at once. */
    RECORD();
    frame(7u);
    PLAY();
    frame(9u);
    expect("record straight into play", seen_player == 9u && seen_dummy == 7u);
    frame(9u);
    expect("no saved pill after playback", pill(NULL));
    RECORD();
    RECORD();
    PLAY();
    frame(9u);
    expect("an empty take does not play", seen_dummy == NOT_LENT && pill(NULL));
}

static void frame_cap(void)
{
    RECORD();
    for (unsigned i = 0u; i < 600u; ++i) frame((uint8_t)(i % 200u + 1u));
    expect("stops at 600 frames", pill("SAVED 10.0s"));
    frame(9u);
    expect("the player is back after the cap", seen_player == 9u && seen_dummy == NOT_LENT);
    PLAY();
    for (unsigned i = 0u; i < 600u; ++i) {
        frame(9u);
        expect("plays all 600", seen_dummy == i % 200u + 1u);
    }
    frame(9u);
    expect("600 frames end", seen_dummy == NOT_LENT);
}

/* A pad record with the d-pad and both sticks at the given words and x values. */
static void directions(uint8_t *record, uint32_t held, uint32_t pressed, int16_t right_x, int16_t left_x)
{
    const int16_t up = 0x6000;
    memset(record, 0, PAD_SIZE);
    memcpy(record, &held, 4u);
    memcpy(record + 8u, &pressed, 4u);
    memcpy(record + 0x1cu, &right_x, 2u);
    memcpy(record + 0x20u, &left_x, 2u);
    memcpy(record + 0x22u, &up, 2u);
}

static void side_swap(void)
{
    /* Up, left and a button; then right, with the stick at its end. */
    uint8_t first[PAD_SIZE], second[PAD_SIZE], first_mirrored[PAD_SIZE], second_mirrored[PAD_SIZE];
    directions(first, 0x00058005u, 0x00040004u, 0x100, INT16_MIN);
    directions(first_mirrored, 0x00098009u, 0x00080008u, -0x100, INT16_MAX);
    directions(second, 0x00080008u, 0x00080000u, 0, 0x7000);
    directions(second_mirrored, 0x00040004u, 0x00040000u, 0, -0x7000);

    mixed_records = true;
    for (uint8_t recorded = 0u; recorded < 2u; ++recorded) {
        *b(CAMERA_SIDE) = recorded;
        RECORD();
        frame_record(first);
        expect("recording is never mirrored", memcmp(seen_record, first, PAD_SIZE) == 0);
        *b(CAMERA_SIDE) = 1u - recorded; /* the fighters cross during the take */
        frame_record(second);
        expect("nor after a cross", memcmp(seen_record, second, PAD_SIZE) == 0);
        RECORD();

        PLAY();
        *b(CAMERA_SIDE) = recorded;
        frame(0u);
        expect("same side: exact", memcmp(seen_record, first, PAD_SIZE) == 0);
        *b(CAMERA_SIDE) = 1u - recorded;
        frame(0u);
        expect("same cross: exact", memcmp(seen_record, second, PAD_SIZE) == 0);

        PLAY();
        frame(0u);
        expect("other side: mirrored", memcmp(seen_record, first_mirrored, PAD_SIZE) == 0);
        *b(CAMERA_SIDE) = recorded;
        frame(0u);
        expect("other cross: mirrored", memcmp(seen_record, second_mirrored, PAD_SIZE) == 0);

        PLAY(); /* only the recorded side changes, so mirroring starts mid-take */
        frame(0u);
        expect("before the cross: exact", memcmp(seen_record, first, PAD_SIZE) == 0);
        frame(0u);
        expect("after the cross: mirrored", memcmp(seen_record, second_mirrored, PAD_SIZE) == 0);
    }
    mixed_records = false;
    *b(CAMERA_SIDE) = 0u;
    RECORD();
    RECORD(); /* leaves an empty take */
}

static void gating(void)
{
    RECORD();
    frame(5u);
    active_fight = false;
    frame(6u);
    expect("a pause freezes the recording", seen_player == 6u && seen_dummy == NOT_LENT && pill("REC 0.0s / 10.0s"));
    RECORD();
    active_fight = true;
    frame(8u);
    expect("and its keys are off", seen_dummy == 8u);
    RECORD();
    PLAY();
    frame(9u);
    expect("the pause was not recorded", seen_dummy == 5u);

    /* Each way out drops playback and the take. */
    for (unsigned way = 0u; way < 3u; ++way) {
        RECORD();
        frame(5u), frame(6u);
        RECORD();
        PLAY();
        if (way == 0u) in_fight = active_fight = false;
        else if (way == 1u) *b(BATTLE_MODE) = 5u;
        else recomp_sparring_dummy_set_online(true);
        frame(9u);
        expect("left Sparring", seen_player == 9u && seen_dummy == NOT_LENT && pill(NULL));
        RECORD();
        frame(9u);
        expect("no recording outside offline Sparring", seen_player == 9u && seen_dummy == NOT_LENT && pill(NULL));
        recomp_sparring_dummy_set_online(false);
        sparring(player);
        PLAY();
        frame(9u);
        expect("the take is gone", seen_dummy == NOT_LENT && pill(NULL));
    }

    keys[RECOMP_INPUT_HOST_KEY_ALT] = true;
    RECORD();
    keys[RECOMP_INPUT_HOST_KEY_ALT] = false;
    expect("Alt+F9 ignored", pill(NULL));
    bound[RECOMP_INPUT_HOST_KEY_F9] = true;
    RECORD();
    bound[RECOMP_INPUT_HOST_KEY_F9] = false;
    expect("a bound F9 ignored", pill(NULL));
}

static void second_controller(void)
{
    *recomp_memory_u32(CONNECTED_PADS) = 3u;
    memset(b(PADS + PAD_SIZE), 77, PAD_SIZE);
    recomp_sparring_dummy_set_enabled(true);
    frame(9u);
    expect("2P has the dummy", seen_dummy == 77u);
    RECORD();
    frame(4u);
    expect("a recording outranks 2P", seen_player == 0u && seen_dummy == 4u);
    RECORD();
    PLAY();
    frame(9u);
    expect("playback outranks 2P", seen_dummy == 4u);
    frame(9u);
    expect("2P again after playback", seen_dummy == 77u);
    recomp_sparring_dummy_set_enabled(false);
}

/* A pad sample as the game gets it. */
static RecompInputGamepad sample(uint16_t buttons, bool white, bool black)
{
    RecompInputGamepad pad = {.buttons = buttons};
    pad.analog_buttons[WHITE] = white ? 0xffu : 0u;
    pad.analog_buttons[BLACK] = black ? 0xffu : 0u;
    recomp_sparring_record_filter_pad(0u, &pad);
    return pad;
}

static void pad_shortcuts(void)
{
    for (unsigned i = 0u; i < 120u; ++i) frame(9u); /* the last SAVED pill */
    expect("White alone is the game's", sample(0u, true, false).analog_buttons[WHITE] == 0xffu);
    expect("Back after White is no shortcut", sample(BACK, true, false).analog_buttons[WHITE] == 0xffu && pill(NULL));
    sample(0u, false, false);
    frame(9u), frame(9u);

    expect("a held Back waits", sample(BACK, false, false).buttons == 0u);
    expect("Back + White is withheld", sample(BACK, true, false).analog_buttons[WHITE] == 0u);
    frame(3u);
    expect("Back + White records", seen_dummy == 3u);
    sample(BACK, true, false);
    frame(3u);
    expect("a held White records once", seen_dummy == 3u);
    const RecompInputGamepad after = sample(0u, true, false);
    expect("White stays withheld until let go", after.analog_buttons[WHITE] == 0u);
    expect("a used Back never resets positions", after.buttons == 0u && sample(0u, false, false).buttons == 0u);
    sample(BACK, false, false);
    expect("Back + Black is withheld", sample(BACK, false, true).analog_buttons[BLACK] == 0u);
    frame(9u);
    expect("Back + Black plays", seen_player == 9u && seen_dummy == 3u);
    sample(0u, false, false);
    frame(9u), frame(9u), frame(9u);

    /* Back on its own is Sparring's position reset. */
    expect("no Back while held", sample(BACK, false, false).buttons == 0u);
    expect("a tapped Back arrives when let go", sample(0u, false, false).buttons == BACK);
    frame(9u);
    expect("and lasts to the next poll", sample(0u, false, false).buttons == BACK);
    frame(9u);
    expect("then ends", sample(0u, false, false).buttons == 0u);

    sample(BACK, false, false);
    expect("Start + Back is the soft reset's", sample(START | BACK, false, false).buttons == (START | BACK));
    expect("and no tap follows", sample(0u, false, false).buttons == 0u);

    sample(BACK, false, false);
    recomp_sparring_record_filter_pad(0u, NULL); /* the quit prompt took the hold */
    expect("a prompt's Back never resets positions", sample(0u, false, false).buttons == 0u);

    sample(BACK, false, false);
    expect("a tapped Back starts its pulse", sample(0u, false, false).buttons == BACK);
    active_fight = false;
    frame(9u);
    expect("pause cancels a pending Back tap", sample(0u, false, false).buttons == 0u);
    expect("menus get Back at once", sample(BACK, true, false).buttons == BACK);
    sample(0u, false, false);
    active_fight = true;
    frame(9u);
    expect("and record nothing", seen_player == 9u && seen_dummy == NOT_LENT);
}

int main(void)
{
    recomp_fast_ram = calloc(1u, RECOMP_XBOX_RAM_SIZE);
    if (recomp_fast_ram == NULL) return 1;
    recomp_runtime.registers.esp = 0x00f00000u;
    for (unsigned side = 0u; side < 2u; ++side) {
        sparring(side);
        record_and_play();
        side_swap();
    }
    frame_cap();
    gating();
    second_controller();
    pad_shortcuts();
    free(recomp_fast_ram);
    return failures != 0u;
}
