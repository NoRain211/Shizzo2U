/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "christie_test_harness.h"
#include "live_xapi.h"
#include "kernel_abi.h"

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

extern void christie_records_init(void);
const char *recomp_disc_root_path;
enum { PROFILE = 0x400000, UI = 0x882a68, ROWS = 0x8840d0, MODE = 0x87cfa0 };
static uint32_t ticks, shown_value, shown_id, shown_first, shown_count, sent_picks, sent_wins;
static RecompCharacterCounts counters[16];

const RecompCharacterCounts *recomp_live_character_counts(uint32_t array, bool summed)
{
    (void)summed;
    return array == BUFFER ? counters : NULL;
}

void sub_00127690(void) {}
void sub_00020910(void) {}
void sub_00020920(void) {}
void sub_00021910(void) {}
void sub_00021960(void) {}
void sub_00022010(void) {}
void sub_00022430(void) {}
void sub_00023BE0(void) { recomp_runtime.registers.eax = 0x8019f8; }
void sub_000BD3E0(void) { recomp_runtime.registers.eax = ticks; }
void sub_00021490(void) { *b(kernel_arg(2)) = *b(kernel_arg(3)) = 15; }
void sub_000706A0(void) { recomp_runtime.registers.eax = 42; }
void sub_000BD000(void) { recomp_runtime.registers.eax = 42; }
void sub_00092C20(void) { recomp_runtime.registers.eax = 42; }
void sub_00099CC0(void) { recomp_runtime.registers.eax = 42; }
void sub_000924C0(void) { *u(UI + 4) = 15; }
void sub_00092B00(void)
{
    unsigned page = *b(UI + 2);
    unsigned n = page == 9 ? 105 : page == 3 || page == 7 ? 30 : 15;
    *u(UI + 0x1c8) = n;
    *u(UI + 0x1c4) = 0;
    memset(b(ROWS), 0, 105 * 16);
    for (unsigned i = 0; i < n; ++i) {
        *b(ROWS + 16 * i) = (uint8_t)i;
        if (page < 4) *u(ROWS + 16 * i + 8) = 2000 + i;
    }
}

static void shown(uint32_t addr)
{
    shown_value = *u(addr);
    shown_id = *b(addr + (*b(MODE) == 4 ? 36 : 38));
}
void sub_00094A50(void) { shown(PROFILE + 0x74 + (*b(UI + 2) == 2 ? 0x898 : 0)); }
void sub_00094CD0(void) { shown(PROFILE + 0x1688 + (*b(UI + 2) == 6 ? 0x898 : 0)); }
void sub_000C0A50(void) { shown(PROFILE + 0x74 + (kernel_arg(3) == 1 ? 0x190 : 0)); }
void sub_000C0F10(void) { shown(PROFILE + 0x1688 + 0x898); }
void sub_00297800(void) {}
void sub_00297830(void) {}
void sub_00297870(void)
{
    ++boards;
    if (kernel_arg(1) == 14) {
        ++*u(0xf1930c + 56);
        ++*u(0xf19348 + 56);
        expect("extended ids in writer", *b(BUFFER + 28) == 31 && *b(BUFFER + 58) == 32);
        sent_picks = *u(0xf19608 + 14 * 16);
        sent_wins = *u(0xf19608 + 29 * 16);
    }
}

void sub_00070F50(void) {}
void sub_0008DDF0(void)
{
    shown_first = *b(UI + 0x80e);
    shown_count = *b(UI + 0x810);
    const unsigned i = shown_first ? 5 : 0;
    uint32_t p = UI + 0x40 + (shown_first + 35 * i) * 4;
    shown_value = *u(p + (*b(UI + 0x814) == 7 ? 0 : 60));
    shown_id = *u(p + (*b(UI + 0x814) == 7 ? 60 : 0));
}

static void bonus(unsigned page)
{
    recomp_runtime.registers.ecx = UI;
    *b(UI + 2) = (uint8_t)page;
    call(0x924c0, 0, 0, 0, 0);
    call(0x92b00, 0, 0, 0, 0);
    if (page == 0 || page == 2) call(0x94a50, 0, 0, 0, 0);
    if (page == 4 || page == 6) call(0x94cd0, 0, 0, 0, 0);
}

static void test_online(void)
{
    *b(MATCH_WINNER) = 0;
    *b(SIDE_CHARACTER) = CHRISTIE;
    *b(SIDE_CHARACTER + 0x94) = 0;
    *u(0xf19384) = 3;
    *u(0x7bf8f0) = BUFFER;
    *b(BUFFER + 28) = 14;
    *b(BUFFER + 58) = 29;
    *u(0xf1930c + 56) = 87;
    *u(0xf19348 + 56) = 8;
    counters[15] = (RecompCharacterCounts){11, 7};
    call(0x297830, 1, BUFFER, 0, 0);
    call(0x297870, 2, 0, 1, 0);
    expect("Christie win from loaded totals", sent_picks == 12 && sent_wins == 8 &&
        *u(0xf1930c + 56) == 87 && *u(0xf19348 + 56) == 8 && *b(BUFFER + 28) == 14 && *b(BUFFER + 58) == 29);
    *b(MATCH_WINNER) = 1;
    call(0x297870, 2, 0, 0, 0);
    expect("Christie loss", sent_picks == 13 && sent_wins == 8);
    call(0x297800, 0, 0, 0, 0);
    call(0x297870, 2, 0, 0, 0);
    expect("new account", sent_picks == 1 && sent_wins == 0);

    memset(b(UI), 0, 0xa00);
    recomp_runtime.registers.ecx = UI;
    *u(UI + 0x808) = 4;
    *b(UI + 0x812) = 1;
    *b(UI + 0x814) = 7;
    *b(UI + 0x810) = 10;
    for (unsigned i = 0; i < 15; ++i) counters[i] = (RecompCharacterCounts){1, 1};
    counters[15] = (RecompCharacterCounts){15, 3};
    call(0x70f50, 2, BUFFER, 0, 0);
    call(0x8ddf0, 0, 0, 0, 0);
    expect("popularity denominator", shown_id == 15 && shown_value == 50 && shown_count == 10);
    *b(UI + 0x814) = 8;
    *b(UI + 0x80e) = 5;
    call(0x70f50, 2, BUFFER, 0, 0);
    call(0x8ddf0, 0, 0, 0, 0);
    expect("win rate rank 16", shown_first == 10 && shown_count == 6 && shown_id == 15 &&
        shown_value == 20 && *b(UI + 0x80e) == 5 && *b(UI + 0x810) == 10);
}

static uint64_t test_profile_hash(const uint8_t key[30])
{
    uint64_t h = UINT64_C(14695981039346656037);
    for (unsigned i = 0; i < 30u; ++i) {
        h ^= key[i];
        h *= UINT64_C(1099511628211);
    }
    return h;
}

void test_unlocks(const char *folder);

void test_records(const char *folder)
{
    char storage[256], file[300], file_a[300], file_b[300], file_c[300];
    uint8_t key_a[30] = {'A'}, key_b[30] = {'B'}, key_c[30] = {'C'};
    snprintf(storage, sizeof storage, "%s/.recomp-storage", folder);
    snprintf(file, sizeof file, "%s/christie-records-v1", storage);
    snprintf(file_a, sizeof file_a, "%s/christie-records-v1-%016llx", storage,
        (unsigned long long)test_profile_hash(key_a));
    snprintf(file_b, sizeof file_b, "%s/christie-records-v1-%016llx", storage,
        (unsigned long long)test_profile_hash(key_b));
    snprintf(file_c, sizeof file_c, "%s/christie-records-v1-%016llx", storage,
        (unsigned long long)test_profile_hash(key_c));
    make_folder(storage);
    remove(file);
    remove(file_a);
    remove(file_b);
    remove_folder(file_c);
    remove(file_c);
    recomp_disc_root_path = folder;
    christie_records_init();
    recomp_christie_set_enabled(true);
    *b(VIDEO_MODE_FLAGS) = 0;
    const uint32_t face = recomp_runner_sprite_id(RECOMP_RUNNER_SPRITE_CHRISTIE_RECORD_FACE);
    expect("results and rankings", call(0xbd000, 1, CHRISTIE, 0, 0) == face && last_esp_delta == 4 &&
        call(0x92c20, 1, 15, 0, 0) == face && last_esp_delta == 8 && call(0x99cc0, 1, 15, 0, 0) == face && last_esp_delta == 8 &&
        call(0x706a0, 2, 1, 15, 0) == face && last_esp_delta == 12 && call(0x706a0, 2, 0, 15, 0) == 42);
    *b(VIDEO_MODE_FLAGS) = 1;
    expect("alternate face", call(0xbd000, 1, CHRISTIE, 0, 0) == face + 1);
    for (unsigned i = 105; i <= 121; ++i) {
        call(0x21490, 3, i, BUFFER, BUFFER + 1);
        expect("pair/sentinel", *b(BUFFER) == (i == 105 || i == 121 ? 15 : i - 106) && *b(BUFFER + 1) == 15);
    }

    *u(0x87cfa8) = PROFILE;
    memset(b(PROFILE), 0, 0x3000);
    for (unsigned i = 0; i < 110; ++i) *u(PROFILE + 0x74 + i * 40) = 2000;
    uint8_t snapshot[0x3000];
    memcpy(snapshot, b(PROFILE), sizeof snapshot);
    *b(0x8019f8) = 'A';
    *b(PLAYER_SIDE) = *b(TAG_MATCH) = 0;
    *b(PICKS) = *b(SIDE_CHARACTER) = CHRISTIE;
    *b(MODE) = 4;
    ticks = 900;
    call(0xc48c0, 1, 0, 0, 0);
    expect("TA rank", call(0xc1440, 2, RANKS, RESULT, 0) == 1 && *u(RANKS) == 0 && *u(RANKS + 4) == 15);
    call(0x2b4a70, 0, 0, 0, 0);
    expect("Live single", *u(0xf27394) == 15);
    bonus(0);
    expect("TA overall", shown_value == ticks && shown_id == 15);
    bonus(1);
    expect("TA by fighter", *b(ROWS) == 15 && *b(*u(ROWS + 4)) == 'A' && *b(UI + 4) == 16);
    ticks = 3000;
    call(0xc1440, 2, RANKS, RESULT, 0);
    expect("personal only", *u(RESULT) == 1 && *u(RANKS + 4) == 0x10f);
    *u(STACK) = 0x10f;
    call(0xc0a50, 3, 4, 0, 1);
    expect("personal results restored", shown_value == 900 && shown_id == 15 && *u(STACK) == 0x10f);
    *b(TAG_MATCH) = 1;
    *b(STAT_INDEX + HELENA) = 7;
    *b(PICKS + 1) = *b(0x87ae0d) = HELENA;
    *b(0x87ae0c) = CHRISTIE;
    ticks = 800;
    call(0xc4900, 1, 0, 0, 0);
    call(0xc1440, 2, RANKS, RESULT, 0);
    call(0x2b4a70, 0, 0, 0, 0);
    bonus(2);
    expect("TA tag", shown_value == ticks && shown_id == 113 && *u(0xf27394) == 113);
    bonus(3);
    expect("best per pair", *b(ROWS) == 113 && *u(ROWS + 8) == ticks);
    *b(MODE) = 6;
    *b(PICKS) = HELENA;
    *b(PICKS + 1) = CHRISTIE;
    *b(0x8783ec) = 10;
    *u(0x878308) = 12500;
    call(0xc1440, 2, RANKS, RESULT, 0);
    call(0x2b4a70, 0, 0, 0, 0);
    bonus(6);
    expect("Survival Helena leads", shown_id == 113 && shown_value == 12500 && *u(0xf27394) == 113);
    call(0xc0f10, 3, 6, 0, 2);
    expect("Survival results", shown_id == 113 && shown_value == 12500);
    bonus(7);
    expect("Survival by pair", *b(ROWS) == 113 && *b(ROWS + 12) == 10);
    *b(PICKS) = CHRISTIE;
    *b(TAG_MATCH) = 0;
    call(0xc1440, 2, RANKS, RESULT, 0);
    *b(0x8783ec) = 11;
    call(0xc1440, 2, RANKS, RESULT, 0);
    christie_records_init();
    *b(SIDE_CHARACTER - 1) = 1;
    *u(STACK) = 0;
    call(0x127690, 3, BUFFER, BUFFER + 40, 0);
    expect("select shows her records", *u(BUFFER) == 12500 && *u(BUFFER + 40) == 900);
    *b(TAG_MATCH) = 1;
    *b(PICKS) = HELENA;
    call(0x127690, 3, BUFFER, BUFFER + 40, 7);
    expect("select merges partner records", *b(BUFFER + 38) == 113 && *b(BUFFER + 76) == 113);
    *b(TAG_MATCH) = 0;
    bonus(4);
    expect("Survival persisted", shown_id == 15 && shown_value == 12500);
    bonus(5);
    expect("Survival tie break", *b(ROWS + 12) == 11);
    bonus(8);
    expect("picks", *b(ROWS) == 15 && *u(UI + 0x1c4) == 1);
    bonus(9);
    expect("pair picks", *b(ROWS) == 113 && *u(UI + 0x1c4) == 1);
    expect("profile untouched", !memcmp(snapshot, b(PROFILE), sizeof snapshot));
    call(0x21960, 0, 0, 0, 0);
    bonus(5);
    expect("init is not reset", *u(ROWS + 8) == 12500);
    *u(recomp_runtime.registers.esp -= 4u) = 0x11db1f;
    recomp_christie_lookup_manual(0x21960)();
    recomp_runtime.registers.esp += 4u;
    christie_records_init();
    bonus(5);
    expect("clear single", *u(ROWS + 8) == 0);
    bonus(7);
    expect("tag survives single reset", *u(ROWS + 8) == 12500);
    /* Non-pick tie & tag partner personal highlight shift. */
    *b(TAG_MATCH) = 1;
    *b(MODE) = 4;
    *b(PICKS) = HELENA;
    *b(PICKS + 1) = KASUMI;
    *u(PROFILE + 0x74 + 0x898) = 800; /* tied with Christie+Helena overall (800) */
    *u(PROFILE + 0x74 + 0x898 + (10u + 7u * 3u) * 40u) = 800; /* tied with Helena personal (800) */
    *u(RANKS + 4u * 2u) = 0u;
    *u(RANKS + 4u * 4u) = 7u | (0u << 8);
    *u(RANKS + 4u * 5u) = 0xffu;
    call(0xc1440, 2, RANKS, RESULT, 0);
    expect("tie shifts overall and partner personal",
        *u(RANKS + 4u * 2u) == 1u && *u(RANKS + 4u * 4u) == (7u | (1u << 8)));
    *u(PROFILE + 0x74 + 0x898) = 2000;
    *u(PROFILE + 0x74 + 0x898 + (10u + 7u * 3u) * 40u) = 2000;

    /* Separate profiles keep separate sidecars; clearing B leaves A intact. */
    *b(0x8019f8) = 'B';
    bonus(7);
    expect("profile B starts empty", *u(ROWS + 8) == 0);
    *u(recomp_runtime.registers.esp -= 4u) = 0x11db32;
    recomp_christie_lookup_manual(0x22430)();
    recomp_runtime.registers.esp += 4u;
    *b(0x8019f8) = 'A';
    bonus(7);
    expect("profile A survives B clear", *u(ROWS + 8) == 12500);

    /* Unreadable sidecar (directory blocking fopen) must not be overwritten. */
    make_folder(file_c);
    *b(0x8019f8) = 'C';
    *b(TAG_MATCH) = 0;
    *b(PICKS) = CHRISTIE;
    *b(MODE) = 4;
    ticks = 700;
    call(0xc1440, 2, RANKS, RESULT, 0);
    expect("failed open keeps path untouched", remove_folder(file_c) == 0);
    *b(0x8019f8) = 'A';

    FILE *out = fopen(file_a, "wb");
    if (out) { fputs("bad", out); fclose(out); }
    christie_records_init();
    bonus(7);
    expect("truncated file ignored", *u(ROWS + 8) == 0);
    remove(file);
    remove(file_a);
    remove(file_b);
    remove_folder(storage);
    recomp_disc_root_path = NULL;
    test_unlocks(folder);
    test_online();
}
