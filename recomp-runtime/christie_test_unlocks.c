/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "christie_unlocks.h"
#include "christie_internal.h"
#include "costume_unlocks.h"
#include "kernel_abi.h"

#include <stdio.h>

#ifdef _WIN32
#include <direct.h>
#define make_folder(path) _mkdir(path)
#define remove_folder(path) _rmdir(path)
#else
#include <sys/stat.h>
#include <unistd.h>
#define make_folder(path) mkdir(path, 0777)
#define remove_folder(path) rmdir(path)
#endif

extern int32_t last_esp_delta;
uint8_t *b(uint32_t address);
uint32_t *u(uint32_t address);
uint32_t call(uint32_t address, unsigned count, uint32_t a, uint32_t c, uint32_t d);
void expect(const char *name, bool ok);
extern uint32_t rand_seq;

enum {
    PROFILE_NAME = 0x8019f8, RANKS = 0x8a5730, RESULT = 0x8a5748,
    NOTICES = 0x8a61b0, NOTICE_COUNT = 0x8a61c0, NOTICE_DRAW = 0xdbe10,
};

static bool earn;
static RecompChristieAddedOpen added_hook;
static bool grouped;
static unsigned added_lines = 5u, stock_draws, formats, boxes;
static uint32_t format_text[2][3], box_text[2];

bool recomp_costume_unlocks_earn(void) { return earn; }
void recomp_costume_unlocks_set_christie_hook(RecompChristieAddedOpen hook) { added_hook = hook; }
unsigned recomp_extra_costumes_added_lines(unsigned character) { return character == CHRISTIE ? added_lines : 0u; }

/* Grouped, as with added costumes installed: 0, 1 + 2 and 3 + 4 are her outfits. */
unsigned recomp_extra_costumes_next_stock(unsigned character, unsigned unlocked)
{
    if (character != CHRISTIE || unlocked >= christie.costumes) return unlocked;
    return !grouped ? unlocked + 1u : unlocked <= 3u ? 5u : unlocked;
}

/* The message id stands for its text's address. */
void sub_0006A3E0(void) { recomp_runtime.registers.eax = kernel_arg(2u) == 0xffu ? kernel_arg(1u) : 0u; }
void sub_002B8FCB(void)
{
    for (unsigned i = 0u; i < 3u; ++i) format_text[formats & 1u][i] = kernel_arg(i + 1u);
    ++formats;
}
void sub_000A0920(void)
{
    ++boxes;
    box_text[0] = kernel_arg(3u);
    box_text[1] = kernel_arg(4u);
}
void sub_000DBE10(void) { ++stock_draws; recomp_runtime.registers.eax = 0u; }

static void clear(void) { call(0xc1440, 2, RANKS, RESULT, 0); }
static unsigned stock(void) { return call(0x11e410, 2, CHRISTIE, 0, 0); }
static bool is_open(unsigned s, unsigned a) { return stock() == s && added_hook(5u) == a; }

void test_unlocks(const char *folder)
{
    static const uint8_t order[8][2] = {{3, 0}, {3, 1}, {4, 1}, {4, 2}, {5, 2}, {5, 3}, {5, 4}, {5, 5}};
    char storage[256], file_a[300], file_b[300], file_c[300], records[300];
    const uint8_t key_a[30] = {'A'}, key_b[30] = {'B'}, key_c[30] = {'C'};
    snprintf(storage, sizeof storage, "%s/.recomp-storage", folder);
#define FILE_FOR(out, kind, key) snprintf(out, sizeof out, "%s/christie-" kind "-v1-%016llx", storage, \
        (unsigned long long)christie_profile_hash(key))
    FILE_FOR(file_a, "unlocks", key_a);
    FILE_FOR(file_b, "unlocks", key_b);
    FILE_FOR(file_c, "unlocks", key_c);
    make_folder(storage);
    remove(file_a);
    remove(file_b);
    remove(file_c);
    remove_folder(file_c);

    const unsigned installed = christie.costumes;
    christie.costumes = 5u;
    recomp_disc_root_path = folder;
    recomp_christie_set_enabled(true);
    *u(GAME_DATA) = 0x400000;
    *b(PROFILE_NAME) = 'A';
    *b(PLAYER_SIDE) = *b(TAG_MATCH) = 0;
    *b(PICKS) = *b(SIDE_CHARACTER) = CHRISTIE;
    *b(BATTLE_MODE) = 4;
    *u(NOTICE_COUNT) = 0;
    christie_records_init();

    clear();
    expect("unless earned, all her stock costumes are open", stock() == 5u && *u(NOTICE_COUNT) == 0u);
    earn = true;
    expect("a new profile starts with two costumes", is_open(2, 0));
    recomp_christie_unlocks_set_online(true);
    clear();
    expect("online opens all her stock costumes", stock() == 5u);
    recomp_christie_unlocks_set_online(false);
    expect("an online clear earns nothing", is_open(2, 0) && *u(NOTICE_COUNT) == 0u);

    /* Tag Battle's random pairs: the second draw, 4, is a locked costume, and the player wears 0. */
    *b(BATTLE_MODE) = 7;
    *b(SIDE_SETUP) = *b(OPPONENT_LIST_PENDING) = *b(TAG_RANDOM_PAIRS) = 1;
    *b(OPPONENT_INDEX) = *b(TAG_COSTUMES) = 0;
    rand_seq = 3u;
    recomp_christie_select_opponent();
    uint8_t cpu_costume = 0xffu;
    expect("a random pair wears only what is open",
        recomp_christie_tag_costume(CHRISTIE, &cpu_costume) && cpu_costume == 1u);
    *b(BATTLE_MODE) = 4;
    *b(SIDE_SETUP) = *b(TAG_RANDOM_PAIRS) = 0;

    for (unsigned i = 0u; i < 8u; ++i) {
        clear();
        expect("each clear opens one costume, in turn", is_open(order[i][0], order[i][1]) &&
            *u(NOTICE_COUNT) == i + 1u && *b(NOTICES + 2u * i) == 0u && *b(NOTICES + 2u * i + 1u) == CHRISTIE);
    }
    *u(NOTICE_COUNT) = 0;
    clear();
    expect("a ninth clear changes nothing", is_open(5, 5) && *u(NOTICE_COUNT) == 0u);
    christie_records_init();
    expect("progress survives a restart", is_open(5, 5));

    *b(PROFILE_NAME) = 'B';
    expect("another profile has its own progress", is_open(2, 0));
    *b(TAG_MATCH) = 1;
    *b(PICKS + 1) = HELENA;
    clear();
    *b(TAG_MATCH) = 0;
    *b(BATTLE_MODE) = 6;
    clear();
    *b(BATTLE_MODE) = 3;
    clear();
    *b(BATTLE_MODE) = 4;
    *b(PICKS) = HELENA;
    clear();
    *b(PICKS) = CHRISTIE;
    expect("tag, other modes and other fighters earn nothing", is_open(2, 0) && *u(NOTICE_COUNT) == 0u);
    earn = false;
    clear();
    expect("turned off, all are open", stock() == 5u);
    earn = true;
    expect("and that clear earned nothing", is_open(2, 0) && *u(NOTICE_COUNT) == 0u);
    clear();
    christie.costumes = 2u;
    expect("never more than are installed", stock() == 2u);
    clear();
    christie.costumes = 5u;
    expect("without a stock one left the added ones continue", is_open(3, 1));
    added_lines = 0u;
    clear();
    clear();
    clear();
    expect("without added ones the stock ones continue", is_open(5, 1));
    added_lines = 5u;
    *b(PROFILE_NAME) = 'A';
    expect("the first profile keeps its own", is_open(5, 5));

    grouped = true;
    static const uint8_t outfits[6][2] = {{5, 0}, {5, 1}, {5, 2}, {5, 3}, {5, 4}, {5, 5}};
    for (unsigned earned = 0u; earned < 2u; ++earned) {
        const uint8_t saved[8] = {1, 0, 0, 0, (uint8_t)earned, 0, 0, 0};
        FILE *out = fopen(file_a, "wb");
        if (out != NULL) { fwrite(saved, 1u, sizeof saved, out); fclose(out); }
        christie_records_init();
        *u(NOTICE_COUNT) = 0;
        for (unsigned i = 0u; i < 6u; ++i) {
            clear();
            expect("each clear opens one outfit", is_open(outfits[i][0], outfits[i][1]) && *u(NOTICE_COUNT) == i + 1u);
        }
        clear();
        expect("six open them all", is_open(5, 5) && *u(NOTICE_COUNT) == 6u);
    }
    const uint8_t whole[8] = {1, 0, 0, 0, 2, 0, 0, 0};
    FILE *older = fopen(file_a, "wb");
    if (older != NULL) { fwrite(whole, 1u, sizeof whole, older); fclose(older); }
    christie_records_init();
    clear();
    expect("a recolor already free earns no clear", is_open(4, 1));
    grouped = false;

    static const uint8_t damaged[][9] = {
        {2, 0, 0, 0, 1, 1, 0, 0}, {1, 0, 0, 0, 200, 1, 0, 0}, {1, 0, 0, 0, 1, 200, 0, 0},
        {1, 0, 0, 0, 1, 1, 2, 0}, {1, 0, 0, 0, 1, 1, 0, 0, 0}, {1, 0, 0},
    };
    static const uint8_t sizes[] = {8, 8, 8, 8, 9, 3};
    for (unsigned i = 0u; i < sizeof sizes; ++i) {
        FILE *out = fopen(file_a, "wb");
        if (out != NULL) { fwrite(damaged[i], 1u, sizes[i], out); fclose(out); }
        christie_records_init();
        expect("a damaged file starts over", is_open(2, 0));
    }
    clear();
    christie_records_init();
    expect("and is replaced by the next clear", is_open(3, 0));

    make_folder(file_c);
    *b(PROFILE_NAME) = 'C';
    clear();
    expect("an unreadable file is left alone", is_open(3, 0) && remove_folder(file_c) == 0);

    *u(NOTICE_COUNT) = 2;
    *b(NOTICES) = 0;
    *b(NOTICES + 1) = CHRISTIE;
    *b(NOTICES + 2) = 0;
    *b(NOTICES + 3) = HELENA;
    formats = boxes = 0u;
    expect("her notice", (call(NOTICE_DRAW, 1, 0, 0, 0) & 0xffu) == 1u && last_esp_delta == 4 &&
        formats == 2u && boxes == 1u && stock_draws == 0u && format_text[0][1] == 0x45u &&
        format_text[0][2] == CHRISTIE_NAME && format_text[1][1] == 0x43e2e8u && format_text[1][2] == 0x16cu &&
        box_text[0] == format_text[0][0] && box_text[1] == format_text[1][0]);
    call(NOTICE_DRAW, 1, 1, 0, 0);
    call(NOTICE_DRAW, 1, 2, 0, 0);
    *b(NOTICES) = 1;
    call(NOTICE_DRAW, 1, 0, 0, 0);
    expect("other notices stay the game's", stock_draws == 3u && boxes == 1u);

    for (unsigned i = 0u; i < 3u; ++i) {
        const uint8_t *const keys[3] = {key_a, key_b, key_c};
        FILE_FOR(records, "records", keys[i]);
        remove(records);
    }
    remove(file_a);
    remove(file_b);
    remove(file_c);
    remove_folder(storage);
    earn = false;
    christie.costumes = installed;
    recomp_disc_root_path = NULL;
}
