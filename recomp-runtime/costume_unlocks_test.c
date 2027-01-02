/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "costume_unlocks.h"
#include "extra_costumes.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <direct.h>
#define test_mkdir(path) _mkdir(path)
#define test_rmdir(path) _rmdir(path)
#else
#include <sys/stat.h>
#include <unistd.h>
#define test_mkdir(path) mkdir(path, 0777)
#define test_rmdir(path) rmdir(path)
#endif

enum {
    STACK = 0x1000u, NAME = 0x2000u, DATA = 0x3000u, KASUMI = 5u, EIN = 3u, CHRISTIE = 20u,
    MODE = 0x0087cfa0u, STORY_CHARACTER = 0x008a3829u, NOTICES = 0x008a61b0u, NOTICE_COUNT = 0x008a61c0u,
};

RecompRuntime recomp_runtime;
uint8_t *recomp_fast_ram;
const char *recomp_disc_root_path = "costume_unlocks_test.tmp";
static uint8_t ram[0x900000];
static unsigned lines, base_calls, stock_step = 1u;
static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); ++failures; } } while (0)

uint8_t *recomp_memory(uint32_t at, size_t size)
{
    if (at >= sizeof ram || size > sizeof ram - at) abort();
    return ram + at;
}
uint32_t *recomp_memory_u32_checked(uint32_t at) { return (uint32_t *)(void *)recomp_memory(at, 4u); }
unsigned recomp_extra_costumes_added_lines(unsigned character) { (void)character; return lines; }
unsigned recomp_extra_costumes_next_stock(unsigned character, unsigned unlocked)
{
    return unlocked < ram[0x6e0f08u + character] ? unlocked + stock_step : unlocked;
}

static void ret(uint32_t value) { recomp_runtime.registers.esp += 4u; recomp_runtime.registers.eax = value; }
static uint8_t *stock(unsigned character) { return &ram[DATA + 0x2ed8u + ram[0x6959c0u + character]]; }
void sub_00023BE0(void) { ret(NAME); }
void sub_000DC090(void)
{
    const uint8_t character = *recomp_memory(recomp_runtime.registers.esp + 4u, 1u);
    if (*stock(character) < ram[0x6e0f08u + character]) {
        ++*stock(character);
        const unsigned at = NOTICES + ram[NOTICE_COUNT]++ * 2u;
        ram[at] = 0u;
        ram[at + 1u] = character;
    }
    ret(1u);
}
static void base(void) { ++base_calls; ret(0u); }

static void award(uint32_t cleared)
{
    recomp_runtime.registers.esp = STACK;
    *recomp_memory_u32_checked(STACK + 4u) = cleared;
    recomp_costume_unlocks_award(base);
    CHECK(recomp_runtime.registers.esp == STACK + 4u);
}
static unsigned open_lines(unsigned character)
{
    recomp_runtime.registers.esp = STACK;
    return recomp_costume_unlocks_added_open(character, lines);
}
static void use_profile(const char *name)
{
    memset(ram + NAME, 0, 30u);
    memcpy(ram + NAME, name, strlen(name));
}
static void file_of(char *out, size_t size)
{
    uint64_t hash = UINT64_C(14695981039346656037);
    for (unsigned i = 0u; i < 30u; ++i) hash = (hash ^ ram[NAME + i]) * UINT64_C(1099511628211);
    snprintf(out, size, "%s/.recomp-storage/costume-unlocks-v1-%016llx", recomp_disc_root_path, (unsigned long long)hash);
}
static unsigned added_hook(unsigned total) { (void)total; return 1u; }

int main(void)
{
    char a_file[256], b_file[256];
    test_mkdir(recomp_disc_root_path);
    test_mkdir("costume_unlocks_test.tmp/.recomp-storage");
    *recomp_memory_u32_checked(0x0087cfa8u) = DATA;
    ram[0x6959c0u + KASUMI] = 0u; ram[0x6959c0u + EIN] = 1u;
    ram[0x6e0f08u + KASUMI] = 4u; ram[0x6e0f08u + EIN] = 3u;
    *stock(KASUMI) = *stock(EIN) = 2u;
    use_profile("A"); file_of(a_file, sizeof a_file);
    use_profile("B"); file_of(b_file, sizeof b_file);
    use_profile("A");
    remove(a_file); remove(b_file);
    recomp_costume_unlocks_reset();
    recomp_costume_unlocks_set_earn(true);

    /* Added runs out first: stock, added, stock. Then nothing is left. */
    lines = 1u;
    ram[MODE] = 3u;
    ram[STORY_CHARACTER] = KASUMI;
    CHECK(open_lines(KASUMI) == 0u);
    award(1u);
    CHECK(*stock(KASUMI) == 3u && open_lines(KASUMI) == 0u && ram[NOTICE_COUNT] == 1u);
    award(1u);
    CHECK(*stock(KASUMI) == 3u && open_lines(KASUMI) == 1u);
    CHECK(ram[NOTICE_COUNT] == 2u && ram[NOTICES + 2u] == 0u && ram[NOTICES + 3u] == KASUMI);
    award(1u);
    CHECK(*stock(KASUMI) == 4u && open_lines(KASUMI) == 1u);
    award(1u);
    CHECK(*stock(KASUMI) == 4u && open_lines(KASUMI) == 1u && ram[NOTICE_COUNT] == 3u && base_calls == 0u);

    /* Stock runs out first, in Time Attack: stock, added, added, added. */
    lines = 3u;
    ram[MODE] = 4u;
    ram[0x0087cfb0u] = 0u; /* side 0 is not the player */
    ram[0x0087ae31u] = KASUMI;
    ram[0x0087ae31u + 0x94u] = EIN;
    for (unsigned clear = 0u; clear < 4u; ++clear) {
        const unsigned before = *stock(EIN) + open_lines(EIN);
        award(1u);
        CHECK(*stock(EIN) + open_lines(EIN) == before + 1u);
    }
    CHECK(*stock(EIN) == 3u && open_lines(EIN) == 3u && base_calls == 0u);

    /* Turned off, all are open, clears are the game's, and the count is kept. */
    lines = 9u;
    recomp_costume_unlocks_set_earn(false);
    CHECK(!recomp_costume_unlocks_earn() && open_lines(EIN) == 9u);
    award(1u);
    CHECK(base_calls == 1u && *stock(EIN) == 3u);
    base_calls = 0u;
    recomp_costume_unlocks_set_earn(true);
    CHECK(recomp_costume_unlocks_earn() && open_lines(EIN) == 3u);

    /* An outfit with a recolor raises the stock count by both, in one clear. */
    *stock(EIN) = 1u;
    stock_step = 2u;
    lines = 3u; /* all open */
    award(1u);
    CHECK(*stock(EIN) == 3u && open_lines(EIN) == 3u);
    lines = 9u;

    /* Not a clear, Tag, Survival and Christie are the game's. */
    award(0u);
    ram[0x0087d49du] = 1u; award(1u); ram[0x0087d49du] = 0u;
    ram[MODE] = 6u; award(1u); ram[MODE] = 4u;
    ram[0x0087ae31u + 0x94u] = CHRISTIE; award(1u); ram[0x0087ae31u + 0x94u] = EIN;
    CHECK(base_calls == 4u && *stock(EIN) == 3u && open_lines(EIN) == 3u);
    CHECK(open_lines(CHRISTIE) == 9u);
    recomp_costume_unlocks_set_christie_hook(added_hook);
    CHECK(open_lines(CHRISTIE) == 1u);
    recomp_costume_unlocks_set_christie_hook(NULL);

    /* A full notice queue still counts. */
    ram[NOTICE_COUNT] = 8u;
    award(1u);
    CHECK(open_lines(EIN) == 4u && ram[NOTICE_COUNT] == 8u);

    /* Each profile has its own, and it survives a restart. */
    use_profile("B");
    CHECK(open_lines(EIN) == 0u && open_lines(KASUMI) == 0u);
    use_profile("A");
    CHECK(open_lines(EIN) == 4u && open_lines(KASUMI) == 1u);
    recomp_costume_unlocks_reset();
    CHECK(open_lines(EIN) == 4u && open_lines(KASUMI) == 1u);

    /* A damaged file means none, and the next clear replaces it. */
    FILE *out = fopen(a_file, "wb");
    CHECK(out != NULL);
    if (out != NULL) { fputs("damaged", out); fclose(out); }
    recomp_costume_unlocks_reset();
    CHECK(open_lines(EIN) == 0u);
    award(1u);
    recomp_costume_unlocks_reset();
    CHECK(open_lines(EIN) == 1u);

    /* Without a profile, nothing is written. */
    use_profile("");
    CHECK(open_lines(EIN) == 0u);
    award(1u);
    CHECK(open_lines(EIN) == 1u);
    use_profile("B");
    CHECK(open_lines(EIN) == 0u);
    FILE *none = fopen(b_file, "rb");
    CHECK(none == NULL);
    if (none != NULL) fclose(none);

    remove(a_file); remove(b_file);
    test_rmdir("costume_unlocks_test.tmp/.recomp-storage");
    test_rmdir(recomp_disc_root_path);
    if (failures == 0) puts("costume unlocks passed");
    return failures != 0;
}
