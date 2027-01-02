/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "costume_unlocks.h"
#include "extra_costumes.h"
#include "big_xpr.h"
#include "christie.h"
#include "kernel_abi.h"
#include "mod_loader.h"
#include "runner_assets.h"
#include "stop_report.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <direct.h>
#define test_mkdir(p) _mkdir(p)
#define test_rmdir(p) _rmdir(p)
#else
#include <sys/stat.h>
#include <unistd.h>
#define test_mkdir(p) mkdir(p, 0755)
#define test_rmdir(p) rmdir(p)
#endif

/* Synthetic fighter: 20 groups, an alternate in the first group, a gap
   in the file IDs, two valid additions (one ordinary, one oversized XPR),
   a half-installed addition, and a corrupt .cat rejected by validation. */
enum {
    STACK = 0x100u, IDS = 0x200u, WIDTHS = 0x300u, PAIRS = 0x400u, VALUES = 0x500u,
    BUFFER = 0x1000u, CHARACTER = 5u, ORDER = 0x6959dcu,
    COUNT_AT = 0x6e0ee8u + CHARACTER, GROUPS_AT = 0x6e0f08u + CHARACTER,
    IDS_AT = 0x6e0f28u + CHARACTER * 4u, WIDTHS_AT = 0x6e0fa0u + CHARACTER * 4u,
    PAIRS_AT = 0x693b54u + CHARACTER * 8u, VALUES_AT = 0x6b2870u + CHARACTER * 4u,
};

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); ++failures; } } while (0)
RecompRuntime recomp_runtime;
uint8_t *recomp_fast_ram;
static uint8_t ram[0xe00000];
static uint32_t cursor = 0x2000u, unlocked = 20u, unlocked_side1 = 0u;
static bool mods = true, zack_child_mod = false;
static bool earn;
static unsigned added_open = UINT32_MAX;
bool recomp_costume_unlocks_earn(void) { return earn; }
unsigned recomp_costume_unlocks_added_open(unsigned character, unsigned total)
{
    (void)character;
    return added_open < total ? added_open : total;
}
static const char *test_paths[5];
static uint8_t pad_held_override;
static bool stub_left, stub_right, stub_online, stub_online_apply, stub_confirm, stub_close, stub_up_down;
static unsigned stub_sfx_calls, stub_resolve_calls, stub_online_resolve_calls, stub_set_calls;
static unsigned stub_load_calls, stub_online_load_calls, stub_bcast_calls;
static uint32_t stub_last_dir_pad, stub_last_resolve_col, stub_last_set_costume, stub_confirmed_col, stub_confirm_preview_col;
static uint8_t stub_bcast_args[4];
static uint32_t stub_p0_side, stub_local_slot = 1u;
static uint32_t stub_pick_slot;
static bool stub_pad_has_side[4];
static unsigned stub_native_taken_calls, stub_native_match_calls;
static uint32_t stub_noted_addr;
static const char *stub_noted_path;

uint8_t *recomp_memory(uint32_t at, size_t size)
{
    if (at >= sizeof ram || size > sizeof ram - at) abort();
    return ram + at;
}
static const char *last_noted_cat_path;
static uint32_t last_noted_cat_size;
void recomp_multi_cloth_note_cat(uint32_t guest_address, uint32_t size, const char *cat_path)
{
    (void)guest_address;
    last_noted_cat_size = size;
    last_noted_cat_path = cat_path;
}
uint32_t *recomp_memory_u32_checked(uint32_t at) { return (uint32_t *)(void *)recomp_memory(at, 4u); }
uint32_t recomp_runner_alloc(uint32_t size, uint32_t alignment)
{
    uint32_t at = (cursor + alignment - 1u) & ~(alignment - 1u);
    cursor = at + size;
    return at;
}
void recomp_stop(int code, const char *format, ...) { fprintf(stderr, "%s\n", format); exit(code); }
void sub_0005C240(void) /* a stock CAT that blends both joints */
{
    *recomp_memory_u32(0x00850710u + 4u * kernel_arg(1u)) = 0x0101u;
    kernel_return_caller_cleanup(0u);
}
void sub_000C5490(void) { ++stub_native_match_calls; kernel_return_caller_cleanup(0u); }
void sub_000D8F00(void)
{
    const uint32_t slot = kernel_arg(1u);
    kernel_return_caller_cleanup(slot < 4u && stub_pad_has_side[slot] ? 1u : 0u);
}
void sub_00121300(void) { ++stub_native_taken_calls; kernel_return_caller_cleanup(1u); }
void sub_0011E410(void)
{
    const uint32_t side = kernel_arg(2u) & 0xffu;
    kernel_return_caller_cleanup(side == 1u && unlocked_side1 != 0u ? unlocked_side1 : unlocked);
}
void sub_0011E490(void) { kernel_return_caller_cleanup(42u); }
void sub_0011E540(void) { kernel_return_caller_cleanup(9u); }
void sub_0011E570(void) { stub_confirm_preview_col = kernel_arg(3u) & 0xffu; kernel_return_caller_cleanup(80u + stub_confirm_preview_col); }
static uint8_t select_col_seen_width;
void sub_001235E0(void)
{
    const uint8_t c = (uint8_t)recomp_runtime.registers.ecx;
    const uint32_t wptr = *recomp_memory_u32(0x6e0fa0u + (uint32_t)c * 4u);
    uint8_t g = (uint8_t)recomp_runtime.registers.eax;
    if (g > 0x14u) g = 0x14u;
    select_col_seen_width = *recomp_memory(wptr + g, 1u);
    uint32_t col = 0u;
    if (pad_held_override != 0u && select_col_seen_width > pad_held_override) col = pad_held_override;
    kernel_return_caller_cleanup(col);
}
void sub_00134550(void) { kernel_return_caller_cleanup(stub_online ? 1u : 0u); }
void sub_001333E0(void) { kernel_return_caller_cleanup(stub_online_apply ? 1u : 0u); }
void sub_0011EB50(void) { kernel_return_caller_cleanup(0u); }
void sub_00299FA0(void) { kernel_return_caller_cleanup(stub_p0_side); }
void sub_00298F70(void) { kernel_return_caller_cleanup(stub_local_slot); }
void sub_00293E50(void)
{
    stub_bcast_args[0] = (uint8_t)kernel_arg(1u);
    stub_bcast_args[1] = (uint8_t)kernel_arg(2u);
    stub_bcast_args[2] = (uint8_t)kernel_arg(3u);
    stub_bcast_args[3] = (uint8_t)kernel_arg(4u);
    ++stub_bcast_calls;
    kernel_return_caller_cleanup(0u);
}
void sub_0011B4B0(void) { stub_last_dir_pad = kernel_arg(1u); kernel_return_caller_cleanup(stub_left ? 1u : 0u); }
void sub_0011B510(void) { stub_last_dir_pad = kernel_arg(1u); kernel_return_caller_cleanup(stub_right ? 1u : 0u); }
void sub_0011EFF0(void) { kernel_return_caller_cleanup(stub_pick_slot); }
void sub_000FED70(void) { ++stub_sfx_calls; kernel_return_caller_cleanup(0u); }
static void apply_selection_stub(bool online_path)
{
    const uint32_t state = kernel_arg(1u);
    const uint32_t col = kernel_arg(2u);
    const uint8_t c = *recomp_memory(state + 0x12u, 1u);
    const int8_t slot = (int8_t)*recomp_memory(state + 0x14u, 1u);
    const uint8_t g = *recomp_memory((uint32_t)((int32_t)state + slot), 1u);
    const uint8_t *widths = recomp_memory(*recomp_memory_u32(0x6e0fa0u + (uint32_t)c * 4u), g + 1u);
    unsigned base = 0u;
    for (unsigned i = 0u; i < g; ++i) base += widths[i];
    const uint8_t id = *recomp_memory(*recomp_memory_u32(0x6e0f28u + (uint32_t)c * 4u) + base + col, 1u);
    *recomp_memory(state + 0x13u, 1u) = id;
    stub_last_resolve_col = col;
    if (online_path) ++stub_online_resolve_calls;
    else ++stub_resolve_calls;
    kernel_return_caller_cleanup((c == 0xffu || c == 0xfeu) ? 0u : 1u);
}
void sub_001214B0(void) { apply_selection_stub(false); }
void sub_00121540(void) { apply_selection_stub(true); }
void sub_0012E890(void)
{
    stub_last_set_costume = kernel_arg(3u);
    ++stub_set_calls;
    kernel_return_caller_cleanup(0u);
}
void sub_0011F1C0(void) { ++stub_load_calls; kernel_return_caller_cleanup(0u); }
void sub_0011F200(void) { ++stub_online_load_calls; kernel_return_caller_cleanup(0u); }
void sub_00123E90(void)
{
    const uint32_t state = kernel_arg(2u);
    if (stub_up_down) {
        const int8_t slot = (int8_t)*recomp_memory(state + 0x14u, 1u);
        uint8_t *gp = recomp_memory((uint32_t)((int32_t)state + slot), 1u);
        *gp = (uint8_t)(*gp + 1u);
        *recomp_memory(state + 0x13u, 1u) = 0u;
    }
    if (stub_close) {
        *recomp_memory_u32(state + 0x38u) = 0u;
    }
    if (stub_confirm) {
        const int8_t slot = (int8_t)*recomp_memory(state + 0x14u, 1u);
        const uint8_t g = *recomp_memory((uint32_t)((int32_t)state + slot), 1u);
        const uint8_t c = *recomp_memory(state + 0x12u, 1u);
        const uint32_t saved_esp = recomp_runtime.registers.esp;
        recomp_runtime.registers.esp -= 4u;
        *recomp_memory_u32(recomp_runtime.registers.esp) = 0u;
        recomp_runtime.registers.ecx = c;
        recomp_runtime.registers.eax = g;
        recomp_extra_costumes_lookup_manual(0x1235e0u)();
        stub_confirmed_col = recomp_runtime.registers.eax & 0xffu;
        recomp_runtime.registers.esp = saved_esp;
        /* Simulate sub_00122FA0's confirm-pose preview call sub_0011E570(char, group, 0, side). */
        const uint32_t resolve_args[4] = { c, g, 0u, 0u };
        stub_confirm_preview_col = 0xffu;
        kernel_call_lifted(recomp_extra_costumes_lookup_manual(0x11e570u), resolve_args, 4u);
    }
    kernel_return_caller_cleanup(1u);
}
void sub_000D6F60(void) { kernel_return_caller_cleanup(2u); }
void recomp_mod_note_xpr_read(uint32_t address, const char *path)
{
    stub_noted_addr = address;
    stub_noted_path = path;
}

static bool christie_mods = false;
static bool christie_team_mods = false;
static bool many_mods = false; /* Christie: slots 00..127, plus _1 colors from slot 100 */
static unsigned christie_base_count = 5u;
static bool manifest_mods = false;
static bool duplicate_mod = false;
static const char *manifest_paths[8];
static struct { char stem[12], path[2][48]; } hair_mods[RECOMP_EXTRA_COSTUME_SLOTS + 32u]; /* Kasumi's only mods while there are any */
static unsigned hair_mod_count;
static void stub_christie_unlocked(void)
{
    if ((uint8_t)kernel_arg(1u) == 20u) kernel_return_caller_cleanup(christie_base_count);
    else sub_0011E410();
}
static void stub_fallback_read(void) { kernel_return_caller_cleanup(7u); }

const char *recomp_mod_replacement(const char *key)
{
    if (!mods) return NULL;
    for (unsigned i = 0u; i < hair_mod_count && strncmp(key, "costumes/05/", 12u) == 0; ++i) {
        const size_t length = strlen(hair_mods[i].stem);
        if (strncmp(key + 12u, hair_mods[i].stem, length) == 0 && key[12u + length] == '.')
            return hair_mods[i].path[key[13u + length] == 'c'];
    }
    if (hair_mod_count != 0u) return NULL;
    if (manifest_mods) {
        if (duplicate_mod) {
            if (strcmp(key, "costumes/05/04.xpr") == 0) return manifest_paths[0];
            if (strcmp(key, "costumes/05/04.cat") == 0) return manifest_paths[1];
            if (strcmp(key, "costumes/05/05.xpr") == 0) return manifest_paths[0];
            if (strcmp(key, "costumes/05/05.cat") == 0) return manifest_paths[3];
            if (strcmp(key, "costumes/05/06.xpr") == 0) return manifest_paths[0];
            if (strcmp(key, "costumes/05/06.cat") == 0) return manifest_paths[1];
            if (strcmp(key, "costumes/05/06.mcl") == 0) return "cloth.mcl";
            if (strcmp(key, "costumes/05/07.xpr") == 0) return manifest_paths[0];
            if (strcmp(key, "costumes/05/07.cat") == 0) return manifest_paths[1];
            if (strcmp(key, "costumes/05/07h1.xpr") == 0) return manifest_paths[2];
            if (strcmp(key, "costumes/05/07h1.cat") == 0) return manifest_paths[3];
        }
        if (strcmp(key, "costumes/05/00.xpr") == 0) return manifest_paths[0];
        if (strcmp(key, "costumes/05/00.cat") == 0) return manifest_paths[1];
        if (strcmp(key, "costumes/05/01.xpr") == 0) return manifest_paths[2];
        if (strcmp(key, "costumes/05/01.cat") == 0) return manifest_paths[3];
        if (strcmp(key, "costumes/05/02.xpr") == 0) return manifest_paths[4];
        if (strcmp(key, "costumes/05/02.cat") == 0) return manifest_paths[5];
        if (strcmp(key, "costumes/05/03.xpr") == 0) return manifest_paths[6];
        if (strcmp(key, "costumes/05/03.cat") == 0) return manifest_paths[7];
        return NULL;
    }
    if (christie_mods) {
        if (strcmp(key, "costumes/20/00.xpr") == 0) return test_paths[2];
        if (strcmp(key, "costumes/20/00.cat") == 0) return test_paths[3];
        if (strcmp(key, "costumes/20/01.xpr") == 0) return test_paths[0];
        if (strcmp(key, "costumes/20/01.cat") == 0) return test_paths[1];
    }
    if (many_mods && strncmp(key, "costumes/20/", 12u) == 0) {
        char *end = NULL;
        const unsigned long slot = strtoul(key + 12, &end, 10);
        const bool canonical = end - (key + 12) == (slot < 100u ? 2 : 3) && slot < 128u;
        if (canonical && slot >= 100u && strncmp(end, "_1", 2u) == 0) end += 2;
        if (canonical && strcmp(end, ".xpr") == 0) return test_paths[0];
        if (canonical && strcmp(end, ".cat") == 0) return test_paths[1];
        return NULL;
    }
    if (christie_team_mods && strncmp(key, "costumes/20/", 12u) == 0) {
        const char *name = key + 12u;
        if (strcmp(name, "00.xpr") == 0 || strcmp(name, "01.xpr") == 0 ||
            strcmp(name, "02.xpr") == 0 || strcmp(name, "03.xpr") == 0 ||
            strcmp(name, "04.xpr") == 0 || strcmp(name, "04_1.xpr") == 0) return test_paths[0];
        if (strcmp(name, "00.cat") == 0 || strcmp(name, "01.cat") == 0 ||
            strcmp(name, "02.cat") == 0 || strcmp(name, "03.cat") == 0 ||
            strcmp(name, "04.cat") == 0 || strcmp(name, "04_1.cat") == 0) return test_paths[1];
        return NULL;
    }
    if (strcmp(key, "costumes/00/r02.xpr") == 0) return test_paths[2]; /* stock replacement for Zack raw ID 2 */
    if (strcmp(key, "costumes/00/r02.cat") == 0) return test_paths[3];
    if (zack_child_mod && strcmp(key, "costumes/00/s05_0.xpr") == 0) return test_paths[0]; /* locked merge-child of Zack group 1 */
    if (zack_child_mod && strcmp(key, "costumes/00/s05_0.cat") == 0) return test_paths[1];
    if (strcmp(key, "costumes/00/s07_0.xpr") == 0) return test_paths[0]; /* stock-attached variant on Zack Cos. 8 */
    if (strcmp(key, "costumes/00/s07_0.cat") == 0) return test_paths[1];
    if (strcmp(key, "costumes/00/s07_0h1.xpr") == 0) return test_paths[0]; /* hairstyle 1 of s07_0 */
    if (strcmp(key, "costumes/00/s07_0h1.cat") == 0) return test_paths[1];
    if (zack_child_mod && strcmp(key, "costumes/00/s07_1.xpr") == 0) return test_paths[0]; /* second color on Zack Cos. 8 */
    if (zack_child_mod && strcmp(key, "costumes/00/s07_1.cat") == 0) return test_paths[1];
    if (strncmp(key, "costumes/05/", 12u) != 0) return NULL;
    if (strcmp(key + 12, "00.xpr") == 0) return test_paths[0];
    if (strcmp(key + 12, "00.cat") == 0) return test_paths[1];
    if (strcmp(key + 12, "00h1.xpr") == 0) return test_paths[0]; /* hairstyle 1 of slot 00 */
    if (strcmp(key + 12, "00h1.cat") == 0) return test_paths[1];
    if (strcmp(key + 12, "00h2.xpr") == 0) return test_paths[0]; /* hairstyle 2 of slot 00 */
    if (strcmp(key + 12, "00h2.cat") == 0) return test_paths[1];
    if (strcmp(key + 12, "01.xpr") == 0) return test_paths[0]; /* incomplete: no .cat */
    if (strcmp(key + 12, "02.xpr") == 0) return test_paths[0];
    if (strcmp(key + 12, "02.cat") == 0) return test_paths[4]; /* invalid magic */
    if (strcmp(key + 12, "03.xpr") == 0) return test_paths[2]; /* oversized XPR, color 0 */
    if (strcmp(key + 12, "03.cat") == 0) return test_paths[3];
    if (strcmp(key + 12, "03_1.xpr") == 0) return test_paths[0]; /* color 1 */
    if (strcmp(key + 12, "03_1.cat") == 0) return test_paths[1];
    if (strcmp(key + 12, "03_2.xpr") == 0) return test_paths[0]; /* color 2 */
    if (strcmp(key + 12, "03_2.cat") == 0) return test_paths[1];
    if (strcmp(key + 12, "03_3.xpr") == 0) return test_paths[0]; /* color 3 */
    if (strcmp(key + 12, "03_3.cat") == 0) return test_paths[1];
    if (strcmp(key + 12, "03_4.xpr") == 0) return test_paths[0]; /* color 4 (5 colors total) */
    if (strcmp(key + 12, "03_4.cat") == 0) return test_paths[1];
    return NULL;
}

uint64_t recomp_mod_replacement_hash(const char *key)
{
    /* The Team Battle fixture reuses two files for six distinct costumes. */
    const char *path = recomp_mod_replacement(key);
    if (!path) return 0u;
    if (christie_team_mods || many_mods) path = key;
    uint64_t hash = 7u;
    for (; *path != '\0'; ++path) hash = hash * 31u + (uint8_t)*path;
    return hash;
}
/* Zack's replaced Cos. 3 (r02) has bones of its own, as Christie's outfits do, the last two others. */
uint32_t recomp_mod_cat_bones(const char *path)
{
    if (strncmp(path, "christie", 8u) == 0) return path[8] < '3' ? 60u : 61u;
    return path == test_paths[3] ? 5u : 0u;
}
uint32_t recomp_mod_cat_blends(const char *path) { return path != NULL ? 0x0202u : 0u; }
bool recomp_christie_cat(unsigned costume, char *path, size_t size)
{
    return costume < 5u && snprintf(path, size, "christie%u", costume) < (int)size;
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static void write_file(const char *path, const uint8_t *head, uint32_t head_len, uint32_t total_len, uint8_t fill)
{
    FILE *f = fopen(path, "wb");
    if (f == NULL) abort();
    CHECK(fwrite(head, 1u, head_len, f) == head_len);
    uint8_t pad[1024];
    memset(pad, fill, sizeof pad);
    uint32_t left = total_len - head_len;
    while (left > 0u) {
        const uint32_t n = left < sizeof pad ? left : (uint32_t)sizeof pad;
        CHECK(fwrite(pad, 1u, n, f) == n);
        left -= n;
    }
    fclose(f);
}

#define WORD(at) (*recomp_memory_u32(at))
static uint32_t call(uint32_t address, uint32_t arg1, uint32_t arg2, uint32_t arg3)
{
    recomp_runtime.registers.esp = STACK;
    WORD(STACK + 4u) = arg1;
    WORD(STACK + 8u) = arg2;
    WORD(STACK + 12u) = arg3;
    RecompFunction fn = recomp_extra_costumes_lookup_manual(address);
    if (!fn) abort();
    fn();
    CHECK(recomp_runtime.registers.esp == STACK + 4u);
    return recomp_runtime.registers.eax;
}

static bool taken(uint32_t state, unsigned side, unsigned group)
{
    ram[state + 0x18u] = (uint8_t)side;
    recomp_runtime.registers.edi = state;
    stub_native_taken_calls = 0u;
    const bool skipped = call(0x121300u, group, 0u, 0u) == 1u;
    return skipped && stub_native_taken_calls == 0u; /* skipped for want of the outfit */
}

/* Whether an outfit only the other player has is in the list. */
static bool offered(unsigned character, uint8_t group, uint32_t bones)
{
    const RecompCostumeUnit unit = {.hash = 21u, .character = (uint8_t)character, .group = group, .variants = 1u, .bones = bones};
    recomp_extra_costumes_share(&(RecompCostumeShare){.units = {NULL, &unit}, .count = {0u, 1u}, .christie = character == 20u});
    RecompCostumePin pin;
    return recomp_extra_costumes_pin(character, RECOMP_EXTRA_COSTUME_FIRST, &pin) && pin.unit.hash == 21u;
}

/* Two players with different outfits: the same list on both machines, each
   side picking only its own player's, and stock files for what is missing.
   Kasumi here has 00 (3 hairstyles) and 03 (5 colors). */
static void test_share(void)
{
    enum { STATE = 0x700u, KEEP = 0x8a3facu, BANK = 0x8a3f92u, LIST = 64u };
    const uint32_t own_ids = WORD(IDS_AT);
    char own_stems[RECOMP_EXTRA_COSTUME_SLOTS][20] = {{0}};
    for (unsigned i = 0u; i < RECOMP_EXTRA_COSTUME_SLOTS; ++i) {
        const char *stem = recomp_extra_costume_stem(CHARACTER, RECOMP_EXTRA_COSTUME_FIRST + i);
        if (stem != NULL) snprintf(own_stems[i], sizeof own_stems[i], "%s", stem);
    }
    const RecompCostumeUnit *mine;
    const unsigned count = recomp_extra_costumes_units(&mine);
    CHECK(count == 3u);
    const RecompCostumeUnit *shared = NULL;
    for (unsigned i = 0u; i < count; ++i)
        if (mine[i].character == CHARACTER && mine[i].variants == 5u) shared = &mine[i];
    CHECK(shared != NULL && shared->group == RECOMP_COSTUME_STANDALONE && shared->hairs == 0u);
    if (shared == NULL) return;
    const RecompCostumeUnit theirs[] = {
        *shared,
        {.hash = 11u, .character = CHARACTER, .group = RECOMP_COSTUME_STANDALONE, .variants = 1u},
        {.hash = 12u, .character = CHARACTER, .group = 2u, .variants = 1u, .hairs = 1u},   /* 2 hairstyles on Cos. 3 */
        {.hash = 13u, .character = CHARACTER, .group = RECOMP_COSTUME_STANDALONE, .variants = 1u, .bones = 5u},
        {.hash = 14u, .character = 20u, .group = RECOMP_COSTUME_STANDALONE, .variants = 1u},
        {.hash = 15u, .character = 99u, .group = RECOMP_COSTUME_STANDALONE, .variants = 1u},
        {.hash = 16u, .character = CHARACTER, .group = 21u, .variants = 1u},               /* no such line */
        {.hash = 17u, .character = CHARACTER, .group = RECOMP_COSTUME_STANDALONE, .variants = 200u},
    };
    enum { THEIRS = sizeof theirs / sizeof theirs[0] };
    uint8_t ids[2][LIST];
    unlocked = 20u;
    memset(ram + 0x00df5898u, 0xff, 14u);
    ram[0x00df5d00u] = CHARACTER; ram[0x00df5d04u] = 83u;   /* the last pick: 03's first color */
    ram[KEEP] = 0xffu; ram[KEEP + 2u] = CHARACTER; ram[KEEP + 3u] = 83u;
    ram[KEEP + 5u] = CHARACTER; ram[KEEP + 6u] = 20u;
    ram[BANK] = 0u; ram[BANK + 2u] = CHARACTER; ram[BANK + 3u] = 83u; /* a load under way */
    for (int local = 0; local < 2; ++local) {
        /* This machine, then the other's view of the same two lists. */
        const RecompCostumeShare share = {.units = {mine, theirs}, .count = {count, THEIRS}, .local = local};
        recomp_extra_costumes_share(&share);
        /* 20 stock lines, then 00, 03 and the other player's own line. */
        CHECK(call(0x11e410u, CHARACTER, 0u, 0u) == 23u && ram[COUNT_AT] == 21u + 8u + 3u);
        memcpy(ids[local], ram + WORD(IDS_AT), LIST);
        CHECK(ram[WORD(WIDTHS_AT) + 2u] == 3u && ram[WORD(WIDTHS_AT) + 22u] == 1u);
        const uint8_t line = 22u;
        stub_p0_side = 0u; stub_local_slot = 1u; /* this player on side 0 */
        ram[STATE + 0x12u] = CHARACTER;
        CHECK(taken(STATE, local == 0 ? 0u : 1u, line) && !taken(STATE, local == 0 ? 1u : 0u, line));
        CHECK(taken(STATE, local == 0 ? 1u : 0u, 20u) && !taken(STATE, local == 0 ? 0u : 1u, 20u)); /* 00 */
        CHECK(!taken(STATE, 0u, 21u) && !taken(STATE, 1u, 21u)); /* 03, which both have */
        /* Their outfits have no file here: a new line shows the first stock one, a stock line its own. */
        const uint32_t pairs = WORD(PAIRS_AT);
        uint8_t group = 0u, col = 0u;
        CHECK(recomp_extra_costume_position(CHARACTER, ram[WORD(IDS_AT) + 4u], 20u, &group, &col) && group == 2u);
        const uint8_t alone = ram[WORD(IDS_AT) + ram[COUNT_AT] - 1u], joined = ram[WORD(IDS_AT) + 4u];
        CHECK(alone >= 80u && WORD(pairs + alone * 4u) == WORD(PAIRS + ram[IDS] * 4u));
        CHECK(joined >= 80u && WORD(pairs + joined * 4u) == WORD(PAIRS + ram[IDS + 3u] * 4u));
        CHECK(WORD(pairs + 127u * 4u) == WORD(PAIRS + ram[IDS] * 4u)); /* an ID nobody has */
        /* Its stand-in's joints match the outfit's own on the other machine; others keep theirs. */
        const uint8_t both = ram[0x00df5d04u];
        (void)call(0x5c240u, 1u, CHARACTER, alone);
        CHECK(WORD(0x00850714u) == 0u);
        (void)call(0x5c240u, 1u, CHARACTER, both);
        CHECK(both >= 80u && WORD(0x00850714u) == 0x0101u);
        (void)call(0x5c240u, 1u, CHARACTER, 3u);
        CHECK(WORD(0x00850714u) == 0x0101u);
    }
    CHECK(memcmp(ids[0], ids[1], LIST) == 0);
    /* 03 kept its files, and the pick, but a loaded model by its old ID is forgotten if the ID moved. */
    uint8_t group = 0u, col = 0u;
    const uint8_t pick = ram[0x00df5d04u];
    CHECK(recomp_extra_costume_position(CHARACTER, pick, 20u, &group, &col) && group == 21u && col == 0u);
    CHECK(ram[KEEP + 3u] == (pick == 83u ? 83u : 0xfeu) && ram[KEEP + 6u] == 20u && ram[BANK + 3u] == 83u);
    /* A DOA TV viewer: only the named outfit, at the fighters' ID. */
    RecompCostumePin pin;
    CHECK(recomp_extra_costumes_pin(CHARACTER, pick, &pin) && pin.unit.hash == shared->hash);
    CHECK(!recomp_extra_costumes_pin(CHARACTER, 3u, &pin));
    CHECK(recomp_extra_costumes_pin(CHARACTER, pick, &pin) && pin.id == pick && pin.blends == 0x0202u);
    const uint32_t shared_pair = WORD(WORD(PAIRS_AT) + pick * 4u);
    pin.first = 40u;
    pin.id = 120u;
    RecompCostumePin pins[3] = {pin, {.unit = {.character = CHARACTER, .group = 2u, .variants = 1u}, .first = 47u, .id = 127u}, pin};
    pins[2].id = 122u; /* the other fighter in the same outfit's third color */
    pins[2].blends = 0x0303u;
    recomp_extra_costumes_show_pins(pins, 3u, false);
    /* The fight's joint blending, though this viewer's own files ask for another. */
    (void)call(0x5c240u, 1u, CHARACTER, 120u);
    CHECK(WORD(0x00850714u) == 0x0202u);
    (void)call(0x5c240u, 1u, CHARACTER, 122u);
    CHECK(WORD(0x00850714u) == 0x0303u);
    ram[KEEP + 2u] = CHARACTER; ram[KEEP + 3u] = 120u;
    pins[0].blends = 0u; /* one fighter lacked it, so both dropped it */
    recomp_extra_costumes_show_pins(pins, 3u, false);
    CHECK(ram[KEEP + 3u] == 0xfeu); /* the model loaded with the old blending */
    (void)call(0x5c240u, 1u, CHARACTER, 120u);
    CHECK(WORD(0x00850714u) == 0u);
    pins[1].id = 126u; /* not one of its IDs */
    recomp_extra_costumes_show_pins(pins + 1, 1u, false);
    CHECK(call(0x11e490u, CHARACTER, 127u, 0x90u) != 2u);
    pins[1].id = 127u;
    recomp_extra_costumes_show_pins(pins, 3u, false);
    CHECK(WORD(WORD(PAIRS_AT) + (80u + 40u) * 4u) == shared_pair);
    CHECK(call(0x11e490u, CHARACTER, 127u, 0x90u) == 2u && call(0x11e490u, CHARACTER, 120u, 0x90u) == 20u);
    /* A spectator in the room without an outfit both fighters have: their joint blending on its
       stand-in, and its own files' where it has them. */
    const uint32_t *own_blends;
    CHECK(recomp_extra_costumes_blends(&own_blends) == 10u && own_blends[0] == 0x0202u && own_blends[9] == 0x0202u);
    const uint32_t blends[RECOMP_COSTUME_IDS] = {[0] = 0x0404u, [5] = 0x0303u, [6] = 0x0505u}; /* 03's five, then theirs[1], theirs[2] */
    RecompCostumeShare watched = {.units = {theirs, theirs}, .count = {THEIRS, THEIRS}, .local = -1, .blends = blends};
    recomp_extra_costumes_share(&watched);
    CHECK(recomp_extra_costumes_pin(CHARACTER, 85u, &pin) && pin.unit.hash == 11u && pin.blends == 0x0303u);
    (void)call(0x5c240u, 1u, CHARACTER, 85u);
    CHECK(WORD(0x00850714u) == 0x0303u);
    (void)call(0x5c240u, 1u, CHARACTER, 86u);
    CHECK(WORD(0x00850714u) == 0x0505u);
    (void)call(0x5c240u, 1u, CHARACTER, 80u);
    CHECK(WORD(0x00850714u) == 0x0101u);
    ram[KEEP + 2u] = CHARACTER; ram[KEEP + 3u] = 85u;
    watched.blends = NULL; /* not here yet */
    recomp_extra_costumes_share(&watched);
    CHECK(ram[KEEP + 3u] == 0xfeu);
    (void)call(0x5c240u, 1u, CHARACTER, 85u);
    CHECK(WORD(0x00850714u) == 0u);
    /* An outfit only one of them has goes without for all three. */
    watched.blends = blends;
    watched.count[1] = 1u;
    recomp_extra_costumes_share(&watched);
    (void)call(0x5c240u, 1u, CHARACTER, 85u);
    CHECK(WORD(0x00850714u) == 0u);
    /* An outfit the other player lacks needs its stand-in's bones: a replaced stock outfit's
       are the replacement's (r02 on Cos. 3), and the first outfit stands in for a new line. */
    CHECK(offered(0u, 2u, 5u) && !offered(0u, 2u, 0u));
    CHECK(offered(0u, 3u, 0u) && !offered(0u, 3u, 5u));
    CHECK(offered(0u, RECOMP_COSTUME_STANDALONE, 0u) && !offered(0u, RECOMP_COSTUME_STANDALONE, 5u));
    /* One both fighters have, but not this spectator, is in their list whatever its bones; the
       fight is watchable only when the stand-in has the same. */
    watched.count[1] = THEIRS;
    recomp_extra_costumes_share(&watched);
    CHECK(recomp_extra_costumes_pin(CHARACTER, 88u, &pin) && pin.unit.hash == 13u);
    CHECK(!recomp_extra_costumes_watchable(&pin.unit) && recomp_extra_costumes_watchable(&theirs[1]));
    CHECK(!recomp_extra_costumes_watchable(&theirs[5]) && !recomp_extra_costumes_watchable(&theirs[6]));
    RecompCostumeUnit owned = *shared;
    owned.bones = 5u;
    CHECK(recomp_extra_costumes_watchable(&owned)); /* this player has the files */
    /* Nothing shared: the game's own lists. */
    recomp_extra_costumes_share(&(RecompCostumeShare){.local = -1});
    CHECK(WORD(IDS_AT) == IDS && WORD(WIDTHS_AT) == WIDTHS && ram[COUNT_AT] == 21u);
    CHECK(ram[0x00df5d04u] < 80u);
    recomp_extra_costumes_unshare(false);
    CHECK(WORD(IDS_AT) == own_ids && ram[COUNT_AT] == 29u && !taken(STATE, 1u, 20u));
    /* Every ID is the outfit it was: costume_picture.cpp keeps pictures by ID for the whole run. */
    for (unsigned i = 0u; i < RECOMP_EXTRA_COSTUME_SLOTS; ++i) {
        const char *stem = recomp_extra_costume_stem(CHARACTER, RECOMP_EXTRA_COSTUME_FIRST + i);
        CHECK(strcmp(stem != NULL ? stem : "", own_stems[i]) == 0);
    }
}

static void add_hair_mod(const char *mod, const char *stem)
{
    snprintf(hair_mods[hair_mod_count].stem, sizeof hair_mods[0].stem, "%s", stem);
    for (unsigned k = 0u; k < 2u; ++k) {
        char *path = hair_mods[hair_mod_count].path[k];
        snprintf(path, sizeof hair_mods[0].path[0], "ec_hair_test/%s/costumes/05/%s.%s", mod, stem, k == 0u ? "xpr" : "cat");
        FILE *from = fopen(test_paths[k], "rb"), *to = fopen(path, "wb");
        uint8_t bytes[61];
        CHECK(from != NULL && to != NULL);
        if (from == NULL || to == NULL) exit(1);
        CHECK(fwrite(bytes, 1u, fread(bytes, 1u, sizeof bytes, from), to) == sizeof bytes);
        fclose(from);
        fclose(to);
    }
    ++hair_mod_count;
}

/* Another name for the files of the last mod added as stem. */
static void copy_hair_mod(const char *stem, const char *copy)
{
    unsigned from = hair_mod_count;
    while (from-- > 0u && strcmp(hair_mods[from].stem, stem) != 0) {}
    CHECK(from < hair_mod_count);
    if (from >= hair_mod_count) return;
    hair_mods[hair_mod_count] = hair_mods[from];
    snprintf(hair_mods[hair_mod_count++].stem, sizeof hair_mods[0].stem, "%s", copy);
}

static void remove_hair_mods(void)
{
    for (unsigned i = 0u; i < hair_mod_count; ++i)
        for (unsigned k = 0u; k < 2u; ++k) remove(hair_mods[i].path[k]);
    hair_mod_count = 0u;
}

static void reinstall_hair_mods(void)
{
    WORD(IDS_AT) = IDS; WORD(WIDTHS_AT) = WIDTHS; WORD(PAIRS_AT) = PAIRS; WORD(VALUES_AT) = VALUES;
    ram[COUNT_AT] = 21u; ram[GROUPS_AT] = 20u;
    recomp_extra_costumes_install();
}

/* A player with one DOA4 outfit on Cos. 1, one of two colors in slot 30, their other
   hairstyles, and outfits of their own from first up. */
static unsigned install_hair_mods(unsigned first, unsigned own, const char *own_style, RecompCostumeUnit *units)
{
    static const char *const DOA4[] = {"s00_0", "s00_0h1", "s00_0h2", "s00_0h3",
        "30", "30h1", "30h2", "30_1", "30_1h1", "30_1h2"};
    remove_hair_mods();
    for (unsigned i = 0u; i < sizeof DOA4 / sizeof DOA4[0]; ++i)
        add_hair_mod(own_style != NULL && strcmp(DOA4[i], own_style) == 0 ? "mine" : "doa4", DOA4[i]);
    const unsigned per_slot = own <= 2u ? 1u : 4u;
    for (unsigned i = 0u; i < own; ++i) {
        char stem[12];
        unsigned slot = first + i / per_slot;
        if (slot >= 30u) ++slot;
        const unsigned col = i % per_slot;
        snprintf(stem, sizeof stem, col == 0u ? "%02u" : "%02u_%u", slot, col);
        add_hair_mod("mine", stem);
    }
    reinstall_hair_mods();
    const RecompCostumeUnit *mine;
    const unsigned count = recomp_extra_costumes_units(&mine);
    memcpy(units, mine, count * sizeof *units);
    return count;
}

/* Outfits of eight colors each, from slot 01 up. */
static void fill_slots(unsigned costumes)
{
    for (unsigned i = 0u; i < costumes; ++i) {
        char stem[12];
        snprintf(stem, sizeof stem, i % 8u == 0u ? "%02u" : "%02u_%u", 1u + i / 8u, i % 8u);
        add_hair_mod("mine", stem);
    }
}

/* Duplicates are found whatever the slots left, and take none. */
static void test_duplicate_outfits(void)
{
    const RecompCostumeUnit *units;
    uint8_t g = 0u, c = 0u;
    char stem[12];
    remove_hair_mods();
    add_hair_mod("mine", "00");
    add_hair_mod("mine", "00_1");
    const unsigned filled = RECOMP_EXTRA_COSTUME_SLOTS - 3u;
    const unsigned fill_groups = (filled + 7u) / 8u;
    fill_slots(filled); /* MAX - 1 of MAX */
    copy_hair_mod("00", "25");
    copy_hair_mod("00_1", "25_1");
    copy_hair_mod("00", "26"); /* shares only its first color, and has one slot left */
    add_hair_mod("mine", "26_1");
    copy_hair_mod("00", "27"); /* no slot left */
    copy_hair_mod("00_1", "27_1");
    reinstall_hair_mods();
    CHECK(recomp_extra_costumes_units(&units) == 2u + fill_groups && units[1u + fill_groups].variants == 1u);
    CHECK(recomp_extra_costume_resolve_stem(CHARACTER, "25_1", 20u, &g, &c) && g == 20u && c == 1u);
    CHECK(recomp_extra_costume_resolve_stem(CHARACTER, "26", 20u, &g, &c) && g == 21u + fill_groups && c == 0u);
    CHECK(!recomp_extra_costume_resolve_stem(CHARACTER, "26_1", 20u, &g, &c));
    CHECK(recomp_extra_costume_resolve_stem(CHARACTER, "27_1", 20u, &g, &c) && g == 20u && c == 1u);

    /* More discarded files than slots, one with a hairstyle that cannot load. */
    remove_hair_mods();
    add_hair_mod("mine", "00");
    add_hair_mod("mine", "00_1");
    add_hair_mod("mine", "00_2");
    for (unsigned slot = 1u; slot < 20u; ++slot) {
        for (unsigned col = 0u; col < 3u; ++col) {
            char from[12];
            snprintf(from, sizeof from, col == 0u ? "00" : "00_%u", col);
            snprintf(stem, sizeof stem, col == 0u ? "%02u" : "%02u_%u", slot, col);
            copy_hair_mod(from, stem);
        }
    }
    add_hair_mod("mine", "19h1");
    remove(hair_mods[hair_mod_count - 1u].path[1]);
    reinstall_hair_mods();
    CHECK(recomp_extra_costumes_units(&units) == 1u);
    for (unsigned slot = 1u; slot < 20u; ++slot) {
        snprintf(stem, sizeof stem, "%02u_2", slot);
        CHECK(recomp_extra_costume_resolve_stem(CHARACTER, stem, 20u, &g, &c) && g == 20u && c == 2u);
    }

    /* Outfits on a stock row, whose duplicate has a hairstyle too. */
    remove_hair_mods();
    add_hair_mod("mine", "s00_0");
    add_hair_mod("mine", "s00_0h1");
    copy_hair_mod("s00_0", "s00_1");
    copy_hair_mod("s00_0h1", "s00_1h1");
    copy_hair_mod("s00_0", "s00_2"); /* without the hairstyle */
    reinstall_hair_mods();
    CHECK(recomp_extra_costumes_units(&units) == 2u);
    uint8_t kept = 0u;
    CHECK(recomp_extra_costume_resolve_stem(CHARACTER, "s00_0h1", 20u, &g, &kept));
    CHECK(recomp_extra_costume_resolve_stem(CHARACTER, "s00_1h1", 20u, &g, &c) && c == kept);

    /* A missing color number leaves no gap in the menu, so it does not tell outfits apart. */
    remove_hair_mods();
    add_hair_mod("mine", "00");
    add_hair_mod("mine", "00_2");
    add_hair_mod("mine", "00_2h1");
    copy_hair_mod("00", "01");
    copy_hair_mod("00_2", "01_1");
    copy_hair_mod("00_2h1", "01_1h1");
    copy_hair_mod("00", "02"); /* the first color only */
    reinstall_hair_mods();
    CHECK(recomp_extra_costumes_units(&units) == 2u);
    CHECK(recomp_extra_costume_resolve_stem(CHARACTER, "01_1", 20u, &g, &c) && g == 20u && c == 1u);
    CHECK(recomp_extra_costume_resolve_stem(CHARACTER, "01_1h1", 20u, &g, &c) && g == 20u && c == 2u);
    CHECK(!recomp_extra_costume_resolve_stem(CHARACTER, "01_2", 20u, &g, &c));

    /* A player's own style keeps its slot, though DOA4's copy of the outfit is listed first. */
    remove_hair_mods();
    add_hair_mod("doa4", "30");
    add_hair_mod("doa4", "30h1");
    copy_hair_mod("30", "00");
    copy_hair_mod("30h1", "00h1");
    fill_slots(RECOMP_EXTRA_COSTUME_SLOTS - 1u);
    reinstall_hair_mods();
    CHECK(recomp_extra_costume_resolve_stem(CHARACTER, "00h1", 20u, &g, &c) && c == 1u);

    /* One that cannot load is nobody's, whoever's it would be. */
    remove_hair_mods();
    add_hair_mod("doa4", "30");
    add_hair_mod("doa4", "30h1");
    copy_hair_mod("30", "00");
    copy_hair_mod("30h1", "00h1");
    remove(hair_mods[1].path[1]);
    reinstall_hair_mods();
    CHECK(recomp_extra_costumes_units(&units) == 1u);
    CHECK(recomp_extra_costume_resolve_stem(CHARACTER, "00", 20u, &g, &c) && g == 20u && c == 0u);
    remove_hair_mods();
}

static unsigned file_of(unsigned id) { return WORD(WORD(PAIRS_AT) + id * 4u) & 0xffffu; }

/* DOA4's hairstyles fill what the outfits leave, for one player and for two, and
   never change which outfits two players have in common. */
static void test_doa4_hairs(void)
{
    enum { MAX = RECOMP_EXTRA_COSTUME_SLOTS, FILL = MAX - 8u, FULL = 21u + MAX };
    static RecompCostumeUnit units[3][MAX];
    unsigned count[3];
    static const char *const DIRS[] = {"ec_hair_test", "ec_hair_test/doa4", "ec_hair_test/doa4/costumes",
        "ec_hair_test/doa4/costumes/05", "ec_hair_test/mine", "ec_hair_test/mine/costumes", "ec_hair_test/mine/costumes/05"};
    for (unsigned i = 0u; i < sizeof DIRS / sizeof DIRS[0]; ++i) test_mkdir(DIRS[i]);
    FILE *manifest = fopen("ec_hair_test/doa4/costumes/._doa4_manifest.json", "wb");
    CHECK(manifest != NULL);
    if (manifest == NULL) return;
    fputs("{\"stems\": {\"a\": \"costumes/05/s00_0\", \"ah1\": \"costumes/05/s00_0h1\", \"ah2\": \"costumes/05/s00_0h2\", "
          "\"ah3\": \"costumes/05/s00_0h3\", \"b\": \"costumes/05/30\", \"bh1\": \"costumes/05/30h1\", \"bh2\": \"costumes/05/30h2\", "
          "\"c\": \"costumes/05/30_1\", \"ch1\": \"costumes/05/30_1h1\", \"ch2\": \"costumes/05/30_1h2\"}}", manifest);
    fclose(manifest);
    unlocked = 20u;
    ram[ORDER] = CHARACTER;

    /* Two of their own: everything fits, each style after its color's. */
    count[0] = install_hair_mods(0u, 2u, NULL, units[0]);
    CHECK(count[0] == 4u + 7u && call(0x11e410u, CHARACTER, 0u, 0u) == 23u && ram[COUNT_AT] == 21u + 12u);
    CHECK(ram[WORD(WIDTHS_AT)] == 2u + 4u && ram[WORD(WIDTHS_AT) + 20u] == 6u);
    CHECK(recomp_extra_costumes_hairs(CHARACTER, 0u, 0u, 1u) == 4u);
    uint8_t g = 0u, c = 0u;
    static const char *const ROW30[] = {"30", "30h1", "30h2", "30_1", "30_1h1", "30_1h2"};
    unsigned own_file[2][6], own_stock[2][4];
    for (unsigned i = 0u; i < 6u; ++i) {
        CHECK(recomp_extra_costume_resolve_stem(CHARACTER, ROW30[i], 20u, &g, &c) && g == 20u && c == i);
        own_file[0][i] = file_of(ram[WORD(IDS_AT) + 2u + 4u + 19u + i]);
    }
    for (unsigned h = 0u; h < 4u; ++h) own_stock[0][h] = file_of(ram[WORD(IDS_AT) + 2u + h]);
    /* Each outfit is the same unit whatever styles it has, and is followed by them. */
    for (unsigned i = 0u; i < count[0]; ++i)
        CHECK(units[0][i].hairs == 0u && (units[0][i].group == RECOMP_COSTUME_HAIR) ==
            ((i >= 1u && i <= 3u) || (i >= 5u && i <= 8u)));
    const uint32_t *blends;
    CHECK(recomp_extra_costumes_blends(&blends) == 12u);

    /* FILL of their own leave five slots: the first style for each color, then the second for two. */
    count[1] = install_hair_mods(3u, FILL, NULL, units[1]);
    (void)call(0x11e410u, CHARACTER, 0u, 0u);
    CHECK(count[1] == (FILL + 3u) / 4u + 2u + 5u && ram[COUNT_AT] == FULL);
    CHECK(recomp_extra_costumes_hairs(CHARACTER, 0u, 0u, 1u) == 3u);
    for (unsigned i = 0u; i < 6u; ++i) {
        const bool fits = recomp_extra_costume_resolve_stem(CHARACTER, ROW30[i], 20u, &g, &c);
        CHECK(fits == (i != 5u));
        unsigned at = 0u;
        for (unsigned k = 0u; k < g; ++k) at += ram[WORD(WIDTHS_AT) + k];
        own_file[1][i] = fits ? file_of(ram[WORD(IDS_AT) + at + c]) : 0u;
    }
    for (unsigned h = 0u; h < 3u; ++h) own_stock[1][h] = file_of(ram[WORD(IDS_AT) + 2u + h]);

    /* Together: 3 colors, 2 and FILL leave three slots, one style for each color, the same on both machines. */
    uint8_t ids[3][FULL], widths[3][24];
    uint8_t hair_id = 0u;
    RecompCostumePin pin = {0};
    for (unsigned local = 0u; local < 2u; ++local) {
        if (local == 0u) (void)install_hair_mods(0u, 2u, NULL, units[2]);
        else (void)install_hair_mods(3u, FILL, NULL, units[2]);
        recomp_extra_costumes_share(&(RecompCostumeShare){.units = {units[0], units[1]}, .count = {count[0], count[1]}, .local = (int)local});
        (void)call(0x11e410u, CHARACTER, 0u, 0u);
        CHECK(ram[COUNT_AT] == FULL && ram[WORD(WIDTHS_AT)] == 2u + 2u);
        memcpy(ids[local], ram + WORD(IDS_AT), FULL);
        memcpy(widths[local], ram + WORD(WIDTHS_AT), 24u);
        const uint8_t *row30 = ram + WORD(IDS_AT) + 4u + 19u;
        CHECK(ram[WORD(WIDTHS_AT) + 20u] == 4u);
        CHECK(file_of(ram[WORD(IDS_AT) + 2u]) == own_stock[local][0] && file_of(ram[WORD(IDS_AT) + 3u]) == own_stock[local][1]);
        CHECK(file_of(row30[0]) == own_file[local][0] && file_of(row30[1]) == own_file[local][1] &&
              file_of(row30[2]) == own_file[local][3] && file_of(row30[3]) == own_file[local][4]);
        hair_id = row30[3];
        CHECK(recomp_extra_costumes_pin(CHARACTER, hair_id, &pin) && pin.unit.group == RECOMP_COSTUME_HAIR &&
              pin.first + 80u == hair_id && recomp_extra_costumes_watchable(&pin.unit));
        recomp_extra_costumes_unshare(false);
    }
    CHECK(memcmp(ids[0], ids[1], FULL) == 0 && memcmp(widths[0], widths[1], 24u) == 0);

    /* A viewer finds the files of the hairstyle in a fight by its ID alone. */
    recomp_extra_costumes_show_pins(&pin, 1u, false);
    CHECK(file_of(hair_id) == own_file[1][4]);

    /* A spectator with none of it builds the same list, with the fight's blending for the style's stand-in. */
    remove_hair_mods();
    mods = false;
    WORD(IDS_AT) = IDS; WORD(WIDTHS_AT) = WIDTHS; WORD(PAIRS_AT) = PAIRS; WORD(VALUES_AT) = VALUES;
    ram[COUNT_AT] = 21u;
    recomp_extra_costumes_install();
    static uint32_t their_blends[RECOMP_COSTUME_IDS];
    their_blends[1] = 0x0304u; /* s00_0h1, after s00_0 */
    recomp_extra_costumes_share(&(RecompCostumeShare){.units = {units[0], units[1]}, .count = {count[0], count[1]},
        .local = -1, .blends = their_blends});
    (void)call(0x11e410u, CHARACTER, 0u, 0u);
    memcpy(ids[2], ram + WORD(IDS_AT), FULL);
    CHECK(memcmp(ids[0], ids[2], FULL) == 0);
    (void)call(0x5c240u, 1u, CHARACTER, ids[2][3]);
    CHECK(WORD(0x00850714u) == 0x0304u);

    /* Another player may send anything: a style with no outfit, for no color, or of someone else's. */
    RecompCostumeUnit bad[] = {units[0][1], units[0][0], units[0][1], units[0][1], units[0][1], units[0][1], units[0][1]};
    bad[2].variants = 0u;
    bad[3].variants = 200u;
    bad[4].character = 99u;
    bad[5].variants = 2u; /* of an outfit with one color */
    bad[6].hairs = 0xffffu;
    recomp_extra_costumes_share(&(RecompCostumeShare){.units = {bad, bad}, .count = {7u, 7u}, .local = -1});
    (void)call(0x11e410u, CHARACTER, 0u, 0u);
    CHECK(ram[COUNT_AT] == 22u && ram[WORD(WIDTHS_AT)] == 3u);

    /* The same outfit installed twice, each with a style of its own. */
    RecompCostumeUnit twice[] = {units[0][0], units[0][1], units[0][0], units[0][1]};
    twice[0].group = twice[2].group = RECOMP_COSTUME_STANDALONE;
    ++twice[3].hash;
    recomp_extra_costumes_share(&(RecompCostumeShare){.units = {twice, twice}, .count = {4u, 4u}, .local = -1});
    (void)call(0x11e410u, CHARACTER, 0u, 0u);
    CHECK(ram[WORD(WIDTHS_AT) + 20u] == 2u && ram[WORD(WIDTHS_AT) + 21u] == 2u);
    /* A style listed after another outfit, or without the one before it, is not that outfit's. */
    RecompCostumeUnit moved[] = {units[0][0], units[0][4], units[0][1]}, gap[] = {units[0][0], units[0][2], units[0][3]};
    const RecompCostumeUnit wrong[] = {units[0][0], twice[3], units[0][2], units[0][3]};
    recomp_extra_costumes_share(&(RecompCostumeShare){.units = {moved, units[0]}, .count = {3u, count[0]}, .local = -1});
    (void)call(0x11e410u, CHARACTER, 0u, 0u);
    CHECK(ram[WORD(WIDTHS_AT)] == 3u && ram[WORD(WIDTHS_AT) + 20u] == 2u);
    recomp_extra_costumes_share(&(RecompCostumeShare){.units = {units[0], gap}, .count = {4u, 3u}, .local = -1});
    (void)call(0x11e410u, CHARACTER, 0u, 0u);
    CHECK(ram[WORD(WIDTHS_AT)] == 3u);
    recomp_extra_costumes_share(&(RecompCostumeShare){.units = {wrong, units[0]}, .count = {4u, 4u}, .local = -1});
    (void)call(0x11e410u, CHARACTER, 0u, 0u);
    CHECK(ram[WORD(WIDTHS_AT)] == 3u);
    /* One only the first player has stays without, whatever follows it. */
    recomp_extra_costumes_share(&(RecompCostumeShare){.units = {twice, twice + 1}, .count = {2u, 1u}, .local = -1});
    (void)call(0x11e410u, CHARACTER, 0u, 0u);
    CHECK(ram[COUNT_AT] == 22u && ram[WORD(WIDTHS_AT) + 20u] == 1u);
    mods = true;

    /* A player's own style is the outfit's, and DOA4's come after it. */
    (void)install_hair_mods(0u, 0u, "30h1", units[2]);
    (void)call(0x11e410u, CHARACTER, 0u, 0u);
    for (unsigned i = 0u; i < 6u; ++i)
        CHECK(recomp_extra_costume_resolve_stem(CHARACTER, ROW30[i], 20u, &g, &c) && g == 20u && c == i);
    CHECK(units[2][4].group == RECOMP_COSTUME_STANDALONE && units[2][4].hairs == 1u && units[2][4].variants == 2u);
    /* Theirs after a DOA4 one gets both their slots before any other style. */
    (void)install_hair_mods(3u, MAX - 5u, "30h2", units[2]);
    (void)call(0x11e410u, CHARACTER, 0u, 0u);
    for (unsigned i = 0u; i < 6u; ++i)
        CHECK(recomp_extra_costume_resolve_stem(CHARACTER, ROW30[i], 20u, &g, &c) == (i < 4u));
    CHECK(units[2][1].hairs == 0u && units[2][3].group == RECOMP_COSTUME_HAIR && ram[WORD(WIDTHS_AT)] == 3u);
    /* But no costume's slot: one is left here, which theirs could not use. */
    (void)install_hair_mods(3u, MAX - 4u, "30h2", units[2]);
    (void)call(0x11e410u, CHARACTER, 0u, 0u);
    char last_own[12];
    const unsigned last_idx = MAX - 5u;
    const unsigned last_slot = 3u + last_idx / 4u + (3u + last_idx / 4u >= 30u ? 1u : 0u);
    snprintf(last_own, sizeof last_own, last_idx % 4u == 0u ? "%02u" : "%02u_%u", last_slot, last_idx % 4u);
    CHECK(recomp_extra_costume_resolve_stem(CHARACTER, last_own, 20u, &g, &c) && ram[WORD(WIDTHS_AT)] == 4u);
    CHECK(!recomp_extra_costume_resolve_stem(CHARACTER, "30h1", 20u, &g, &c));

    test_duplicate_outfits();
    remove("ec_hair_test/doa4/costumes/._doa4_manifest.json");
    for (unsigned i = sizeof DIRS / sizeof DIRS[0]; i-- > 0u;) test_rmdir(DIRS[i]);
}

int main(void)
{
    memset(ram + 0x00df5898u, 0xff, 14u);
    test_paths[0] = "extra_costumes_test_00.xpr";
    test_paths[1] = "extra_costumes_test_00.cat";
    test_paths[2] = "extra_costumes_test_03.xpr";
    test_paths[3] = "extra_costumes_test_03.cat";
    test_paths[4] = "extra_costumes_test_bad.cat";
    uint8_t xpr0[61], cat0[61], xpr3[80], cat3[61], badcat[61];
    memset(xpr0, 1, sizeof xpr0);
    memcpy(xpr0, "XPR0", 4u); put32(xpr0 + 4u, sizeof xpr0); put32(xpr0 + 8u, 32u);
    memset(cat0, 2, sizeof cat0); put32(cat0, 32u);
    memset(xpr3, 3, sizeof xpr3);
    const uint32_t big_total = RECOMP_BIG_XPR_SLOT_BYTES + 4096u;
    memcpy(xpr3, "XPR0", 4u); put32(xpr3 + 4u, big_total); put32(xpr3 + 8u, sizeof xpr3);
    memset(cat3, 4, sizeof cat3); put32(cat3, 32u);
    memset(badcat, 5, sizeof badcat); put32(badcat, 99u);
    write_file(test_paths[0], xpr0, sizeof xpr0, sizeof xpr0, 1u);
    write_file(test_paths[1], cat0, sizeof cat0, sizeof cat0, 2u);
    write_file(test_paths[2], xpr3, sizeof xpr3, big_total, 9u);
    write_file(test_paths[3], cat3, sizeof cat3, sizeof cat3, 4u);
    write_file(test_paths[4], badcat, sizeof badcat, sizeof badcat, 5u);

    memset(ram + ORDER, 0xff, 15u);
    ram[ORDER] = CHARACTER;
    WORD(IDS_AT) = IDS;
    WORD(WIDTHS_AT) = WIDTHS;
    WORD(PAIRS_AT) = PAIRS;
    WORD(VALUES_AT) = VALUES;
    ram[COUNT_AT] = 21u;
    ram[GROUPS_AT] = 20u;
    memset(ram + WIDTHS, 1, 20u);
    ram[WIDTHS] = 2u;
    for (unsigned i = 0; i < 21u; ++i) ram[IDS + i] = (uint8_t)(i + 1u);
    ram[IDS + 1u] = 79u;
    WORD(PAIRS + 79u * 4u) = 0x8180u;
    ram[VALUES + 1u] = 42u;
    recomp_extra_costumes_install();
    recomp_extra_costumes_set_online(false);
    CHECK(call(0x11e410u, CHARACTER, 0u, 0u) == 22u);
    CHECK(call(0x11ed40u, CHARACTER, 0u, 0u) == 22u);
    CHECK(ram[COUNT_AT] == 29u && ram[GROUPS_AT] == 20u);
    CHECK(memcmp(ram + WORD(IDS_AT), ram + IDS, 21u) == 0);
    CHECK(memcmp(ram + WORD(WIDTHS_AT), ram + WIDTHS, 20u) == 0);
    /* Group 20 = slot 00 + 00h1 + 00h2 (width 3, 1 color); Group 21 = slot 03..03_4 (width 5, 5 colors). */
    CHECK(ram[WORD(WIDTHS_AT) + 20u] == 3u && ram[WORD(WIDTHS_AT) + 21u] == 5u);
    CHECK(ram[WORD(IDS_AT) + 21u] == 80u && ram[WORD(IDS_AT) + 22u] == 81u &&
          ram[WORD(IDS_AT) + 23u] == 82u && ram[WORD(IDS_AT) + 24u] == 83u &&
          ram[WORD(IDS_AT) + 28u] == 87u);
    CHECK(WORD(WORD(PAIRS_AT) + 79u * 4u) == 0x8180u);
    CHECK(ram[WORD(VALUES_AT) + 83u] == 42u && ram[WORD(VALUES_AT) + 87u] == 42u);
    CHECK(call(0x11e490u, CHARACTER, 79u, 0x90u) == 0u && ram[0x90] == 1u);
    CHECK(call(0x11e490u, CHARACTER, 81u, 0x90u) == 20u && ram[0x90] == 1u);
    CHECK(call(0x11e490u, CHARACTER, 83u, 0x90u) == 21u && ram[0x90] == 0u);
    CHECK(call(0x11e490u, CHARACTER, 84u, 0x90u) == 21u && ram[0x90] == 1u);
    CHECK(call(0x11e490u, CHARACTER, 87u, 0x90u) == 21u && ram[0x90] == 4u);
    /* group_width (0x11e540) reports total width; select_column (0x1235e0) feeds only the active color's hair count. */
    CHECK((call(0x11e540u, CHARACTER, 20u, 0u) & 0xffu) == 3u);
    CHECK((call(0x11e540u, CHARACTER, 21u, 0u) & 0xffu) == 5u);
    pad_held_override = 2u;
    recomp_runtime.registers.esp = STACK;
    recomp_runtime.registers.ecx = CHARACTER;
    recomp_runtime.registers.eax = 20u; /* slot 00 has 3 hairstyles */
    recomp_extra_costumes_lookup_manual(0x1235e0u)();
    CHECK(select_col_seen_width == 3u && (recomp_runtime.registers.eax & 0xffu) == 2u);
    CHECK(ram[WORD(WIDTHS_AT) + 20u] == 3u);
    pad_held_override = 1u;
    recomp_runtime.registers.esp = STACK;
    recomp_runtime.registers.ecx = CHARACTER;
    recomp_runtime.registers.eax = 21u; /* slot 03 color 0 has 1 hairstyle: held button must not jump to color 1 */
    recomp_extra_costumes_lookup_manual(0x1235e0u)();
    CHECK(select_col_seen_width == 1u && (recomp_runtime.registers.eax & 0xffu) == 0u);
    CHECK(ram[WORD(WIDTHS_AT) + 20u] == 3u); /* slot 20 restored */
    pad_held_override = 0u;

    /* Left/Right live color cycling in select_state_choose_costume (0x123e90). */
    const uint32_t STATE = 0x600u;
    memset(ram + STATE, 0, 0x40u);
    ram[STATE + 0u] = 21u;      /* group 21 (5 colors: IDs 83..87) */
    ram[STATE + 0x12u] = CHARACTER;
    ram[STATE + 0x13u] = 83u;   /* col 0 */
    ram[STATE + 0x14u] = 0u;    /* slot_idx = 0 */
    ram[STATE + 0x18u] = 0u;    /* side 0 */
    WORD(STATE + 0x28u) = 99u;
    WORD(STATE + 0x38u) = 1u;   /* submenu open */
    ram[0x008a56dcu] = 0u;
    ram[0x0087d48eu] = 58u;
    ram[0x00df5a8du] = 1u;
    stub_right = true;
    CHECK(call(0x123e90u, 0u, STATE, 0u) == 1u);
    CHECK(stub_sfx_calls == 1u && stub_resolve_calls == 1u && stub_set_calls == 1u && stub_load_calls == 1u);
    CHECK(stub_last_resolve_col == 1u && stub_last_set_costume == 84u && ram[STATE + 0x13u] == 84u);
    CHECK(ram[0x00df5a8du] == 0u && WORD(STATE + 0x28u) == 0u);
    /* Step through color 2, 3, 4 and wrap back to 0, then Left wraps to 4. */
    call(0x123e90u, 0u, STATE, 0u); CHECK(stub_last_resolve_col == 2u && ram[STATE + 0x13u] == 85u);
    call(0x123e90u, 0u, STATE, 0u); CHECK(stub_last_resolve_col == 3u && ram[STATE + 0x13u] == 86u);
    call(0x123e90u, 0u, STATE, 0u); CHECK(stub_last_resolve_col == 4u && ram[STATE + 0x13u] == 87u);
    call(0x123e90u, 0u, STATE, 0u); CHECK(stub_last_resolve_col == 0u && ram[STATE + 0x13u] == 83u);
    stub_right = false; stub_left = true;
    call(0x123e90u, 0u, STATE, 0u); CHECK(stub_last_resolve_col == 4u && ram[STATE + 0x13u] == 87u);
    stub_left = false;
    /* Confirm with A (no held modifier) must return previewed col 4 and keep confirm pose on col 4. */
    stub_confirm = true;
    call(0x123e90u, 0u, STATE, 0u);
    CHECK(stub_confirmed_col == 4u && stub_confirm_preview_col == 4u);
    stub_confirm = false;
    /* Stepping Right to color 2 (1 hairstyle) and holding modifier 1 stays on color 2 (no cross-color bleed). */
    ram[STATE + 0x13u] = 83u;
    stub_right = true;
    call(0x123e90u, 0u, STATE, 0u);
    call(0x123e90u, 0u, STATE, 0u);
    CHECK(stub_last_resolve_col == 2u);
    stub_right = false; pad_held_override = 1u; stub_confirm = true;
    call(0x123e90u, 0u, STATE, 0u);
    CHECK(stub_confirmed_col == 2u && stub_confirm_preview_col == 2u);
    pad_held_override = 0u; stub_confirm = false;
    /* Hairstyles alone (stock group 0 with width 2, or mod group 20 with 00/00h1/00h2) do NOT cycle on Left/Right. */
    const unsigned before_hair_lr = stub_resolve_calls;
    ram[STATE + 0u] = 0u;
    ram[STATE + 0x13u] = 1u;
    stub_right = true;
    call(0x123e90u, 0u, STATE, 0u);
    CHECK(stub_resolve_calls == before_hair_lr && ram[STATE + 0x13u] == 1u);
    ram[STATE + 0u] = 20u;
    ram[STATE + 0x13u] = 80u;
    call(0x123e90u, 0u, STATE, 0u);
    CHECK(stub_resolve_calls == before_hair_lr && ram[STATE + 0x13u] == 80u);
    /* Held modifier 1 on mod group 20 selects 00h1 (col 1), keeping confirm pose on col 0. */
    stub_right = false; pad_held_override = 1u; stub_confirm = true;
    call(0x123e90u, 0u, STATE, 0u);
    CHECK(stub_confirmed_col == 1u && stub_confirm_preview_col == 0u);
    pad_held_override = 0u; stub_confirm = false;
    /* Up/Down moving to another group resets selected_var to 0; closing submenu resets state. */
    ram[STATE + 0u] = 21u;
    ram[STATE + 0x13u] = 83u;
    stub_right = true;
    call(0x123e90u, 0u, STATE, 0u);
    CHECK(stub_last_resolve_col == 1u);
    stub_up_down = true;
    call(0x123e90u, 0u, STATE, 0u);
    stub_up_down = false; stub_right = false; stub_confirm = true;
    call(0x123e90u, 0u, STATE, 0u);
    CHECK(stub_confirmed_col == 0u);
    stub_confirm = false;
    ram[STATE + 0u] = 21u;
    ram[STATE + 0x13u] = 83u;
    stub_right = true;
    call(0x123e90u, 0u, STATE, 0u);
    CHECK(stub_last_resolve_col == 1u);
    stub_right = false; stub_close = true;
    call(0x123e90u, 0u, STATE, 0u);
    stub_close = false;
    WORD(STATE + 0x38u) = 1u;
    ram[STATE + 0x13u] = 83u;
    stub_confirm = true;
    call(0x123e90u, 0u, STATE, 0u);
    CHECK(stub_confirmed_col == 0u);
    stub_confirm = false;
    /* Online Character Select: Left/Right cycling stays active, polls pad=side directly
       (ignoring PAD_FOR_SIDE), uses online apply/portrait hooks, broadcasts to spectators,
       keeps confirm pose on chosen variant, and isolates per-side unlocked counts in mirrors. */
    const uint32_t STATE1 = 0x640u;
    memset(ram + STATE1, 0, 0x40u);
    ram[STATE1 + 0u] = 3u;      /* side 1 has unlocked_side1=2 => group 3 is extra 03 (IDs 83..87) */
    ram[STATE1 + 0x12u] = CHARACTER;
    ram[STATE1 + 0x13u] = 83u;
    ram[STATE1 + 0x14u] = 0u;
    ram[STATE1 + 0x18u] = 1u;   /* side 1 */
    WORD(STATE1 + 0x38u) = 1u;
    ram[0x008a56dcu + 1u] = 3u; /* PAD_FOR_SIDE[1] != 1, must be ignored online */
    unlocked_side1 = 2u;
    stub_online = true; stub_online_apply = true; stub_right = true;
    stub_p0_side = 0u; stub_local_slot = 0u; /* local side = 0 ^ 0 ^ 1 = 1 */
    stub_online_resolve_calls = stub_online_load_calls = stub_bcast_calls = 0u;
    call(0x123e90u, 0x1234u, STATE1, 0u);
    CHECK(stub_last_dir_pad == 0x006e2264u + 1u * 8u);
    CHECK(stub_online_resolve_calls == 1u && stub_online_load_calls == 1u);
    CHECK(stub_last_resolve_col == 1u && ram[STATE1 + 0x13u] == 84u);
    CHECK(stub_bcast_calls == 1u && stub_bcast_args[0] == CHARACTER && stub_bcast_args[1] == 84u);
    /* Confirm online on side 1 returns col 1 and keeps confirm pose on col 1. */
    stub_right = false; stub_confirm = true;
    call(0x123e90u, 0x1234u, STATE1, 0u);
    CHECK(stub_confirmed_col == 1u && stub_confirm_preview_col == 1u);
    /* Side 0 (unlocked=20) immediately after side 1 (unlocked=2) re-syncs row to unlocked=20. */
    stub_confirm = false; stub_right = true;
    ram[STATE + 0u] = 21u;
    ram[STATE + 0x13u] = 83u;
    call(0x123e90u, 0x1234u, STATE, 0u);
    CHECK(stub_last_dir_pad == 0x006e2264u + 0u * 8u);
    CHECK(stub_last_resolve_col == 1u && ram[STATE + 0x13u] == 84u);
    /* Remote side (side 0 while local_slot=0 => local side 1) does not broadcast 0x293e50. */
    CHECK(stub_bcast_calls == 1u);
    unlocked_side1 = 0u;
    stub_online = false; stub_online_apply = false; stub_right = false;

    uint8_t g_pos = 0u, c_pos = 0u;
    CHECK(recomp_extra_costume_position(CHARACTER, 83u, 20u, &g_pos, &c_pos) && g_pos == 21u && c_pos == 0u);
    CHECK(recomp_extra_costume_position(CHARACTER, 87u, 20u, &g_pos, &c_pos) && g_pos == 21u && c_pos == 4u);
    CHECK(!recomp_extra_costume_position(CHARACTER, 88u, 20u, &g_pos, &c_pos));
    CHECK(recomp_extra_costume_stem(CHARACTER, 87u) != NULL &&
        strcmp(recomp_extra_costume_stem(CHARACTER, 87u), "03_4") == 0);
    CHECK(recomp_extra_costume_resolve_stem(CHARACTER, "03_4", 20u, &g_pos, &c_pos) && g_pos == 21u && c_pos == 4u);
    CHECK(!recomp_extra_costume_resolve_stem(CHARACTER, "99", 20u, &g_pos, &c_pos));
    CHECK(call(0xd6f60u, 1u, BUFFER, 0x80u) == 2u);
    const uint32_t pair = WORD(WORD(PAIRS_AT) + 83u * 4u);
    memset(ram + BUFFER, 0xee, 2049u);
    /* Oversized XPR serves only its 80-byte header into the 2048-byte sector. */
    CHECK(call(0xd6f60u, pair & 0xffffu, BUFFER, 0x80u) == 3u && memcmp(ram + BUFFER, "XPR0", 4u) == 0);
    CHECK(stub_noted_addr == BUFFER && stub_noted_path == test_paths[2]);
    CHECK(WORD(0x80u) == 2048u && ram[BUFFER + 79u] == 3u && ram[BUFFER + 80u] == 0u);
    CHECK(ram[BUFFER + 2047u] == 0u && ram[BUFFER + 2048u] == 0xeeu);
    CHECK(call(0xd6f60u, pair >> 16, BUFFER, 0u) == 3u && ram[BUFFER + 4u] == 4u);
    CHECK(stub_noted_addr == BUFFER && stub_noted_path == test_paths[3]);

    /* Remember Picks in Earn mode must sync the guest table to `unlocked`
       before the caller resolves the returned group and column to a costume ID. */
    CHECK(recomp_extra_costume_position(CHARACTER, 87u, 2u, &g_pos, &c_pos) && g_pos == 3u && c_pos == 4u);
    CHECK(ram[WORD(IDS_AT) + 3u] == 80u && ram[WORD(IDS_AT) + 6u] == 83u && ram[WORD(IDS_AT) + 10u] == 87u);

    unlocked = 2u;
    CHECK(call(0x11ed40u, CHARACTER, 0u, 0u) == 4u);
    CHECK(ram[WORD(IDS_AT) + 2u] == 3u && ram[WORD(IDS_AT) + 3u] == 80u);
    CHECK(ram[WORD(IDS_AT) + 11u] == 4u && ram[GROUPS_AT] == 20u);
    CHECK(call(0x11e490u, CHARACTER, 87u, 0x90u) == 3u && ram[0x90] == 4u);
    CHECK(call(0x11e490u, CHARACTER, 21u, 0x90u) == 21u);
    /* Transitioning online keeps extended costume tables active while resetting variant state. */
    recomp_extra_costumes_set_online(true);
    CHECK(WORD(IDS_AT) != IDS && WORD(WIDTHS_AT) != WIDTHS && WORD(PAIRS_AT) != PAIRS && WORD(VALUES_AT) != VALUES);
    CHECK(call(0x11e410u, CHARACTER, 0u, 0u) == 4u && call(0x11e490u, CHARACTER, 87u, 0x90u) == 3u);
    CHECK(recomp_extra_costume_position(CHARACTER, 87u, 2u, &g_pos, &c_pos) && g_pos == 3u && c_pos == 4u);
    recomp_extra_costumes_set_online(false);
    CHECK(call(0x11e410u, CHARACTER, 0u, 0u) == 4u);
    unlocked = 20u;
    CHECK(call(0x11e410u, CHARACTER, 0u, 0u) == 22u && memcmp(ram + WORD(IDS_AT), ram + IDS, 21u) == 0);
    /* Stock recolor folding + stock-attached sGG_C[hH] mod variant on fighter 0 (Zack: 8 stock groups/IDs). */
    WORD(IDS_AT) = IDS; WORD(WIDTHS_AT) = WIDTHS; WORD(PAIRS_AT) = PAIRS; WORD(VALUES_AT) = VALUES; ram[COUNT_AT] = 21u;
    enum { ZACK_IDS = 0x700u, ZACK_WIDTHS = 0x720u, ZACK_PAIRS = 0x740u, ZACK_VALUES = 0x7c0u };
    ram[ORDER + 1u] = 0u;
    WORD(0x6e0f28u) = ZACK_IDS;
    WORD(0x6e0fa0u) = ZACK_WIDTHS;
    WORD(0x693b54u) = ZACK_PAIRS;
    WORD(0x6b2870u) = ZACK_VALUES;
    ram[0x6e0ee8u] = 8u;
    ram[0x6e0f08u] = 8u;
    memset(ram + ZACK_WIDTHS, 1, 8u);
    for (unsigned i = 0u; i < 8u; ++i) ram[ZACK_IDS + i] = (uint8_t)i;
    ram[ZACK_VALUES] = 17u;
    recomp_extra_costumes_install();
    recomp_extra_costumes_set_online(false);
    unlocked = 8u;
    /* Zack: 8 stock groups fold Cos.6->Cos.2 and Cos.7->Cos.3 => 6 visible stock rows; Cos.8 gains s07_0 + s07_0h1 (ids 80, 81). */
    CHECK(call(0x11e410u, 0u, 0u, 0u) == 6u);
    CHECK(ram[WORD(0x6e0fa0u) + 1u] == 2u && ram[WORD(0x6e0fa0u) + 2u] == 2u && ram[WORD(0x6e0fa0u) + 5u] == 3u);
    CHECK(call(0x11e490u, 0u, 5u, 0x90u) == 1u && ram[0x90] == 1u);
    CHECK(call(0x11e490u, 0u, 6u, 0x90u) == 2u && ram[0x90] == 1u);
    CHECK(call(0x11e490u, 0u, 80u, 0x90u) == 5u && ram[0x90] == 1u);
    CHECK(call(0x11e490u, 0u, 81u, 0x90u) == 5u && ram[0x90] == 2u);
    CHECK(recomp_extra_costume_position(0u, 80u, 8u, &g_pos, &c_pos) && g_pos == 5u && c_pos == 1u);
    CHECK(recomp_extra_costume_resolve_stem(0u, "s07_0h1", 8u, &g_pos, &c_pos) && g_pos == 5u && c_pos == 2u);
    /* Legacy stock group 5 on Zack folds into visible row 1, col 1; stock ID 5 resolves the same. */
    CHECK(recomp_extra_costume_resolve_legacy_stock(0u, 5u, 8u, &g_pos, &c_pos) && g_pos == 1u && c_pos == 1u);
    CHECK(recomp_extra_costume_resolve_stock(0u, 5u, 8u, &g_pos, &c_pos) == 1 && g_pos == 1u && c_pos == 1u);
    /* Left/Right on Zack group 5 cycles ONLY between stock (col 0) and s07_0 (col 1), skipping s07_0h1 (col 2). */
    ram[STATE + 0u] = 5u;
    ram[STATE + 0x12u] = 0u;
    ram[STATE + 0x13u] = 7u; /* stock Cos. 8, col 0 */
    WORD(STATE + 0x38u) = 1u;
    stub_right = true;
    call(0x123e90u, 0u, STATE, 0u);
    CHECK(stub_last_resolve_col == 1u && ram[STATE + 0x13u] == 80u);
    /* Second Right wraps back to col 0 (does NOT land on col 2 = s07_0h1). */
    call(0x123e90u, 0u, STATE, 0u);
    CHECK(stub_last_resolve_col == 0u && ram[STATE + 0x13u] == 7u);
    /* Step back to s07_0 (col 1) and confirm with held modifier 1 => selects s07_0h1 (col 2), confirm pose stays on col 1. */
    call(0x123e90u, 0u, STATE, 0u);
    stub_right = false; pad_held_override = 1u; stub_confirm = true;
    call(0x123e90u, 0u, STATE, 0u);
    CHECK(stub_confirmed_col == 2u && stub_confirm_preview_col == 1u);
    pad_held_override = 0u; stub_confirm = false;
    /* Both preset paths pass the row's first ID to select_set_slot_pick.
       Show the restored color immediately, without its held-button hair. */
    ram[STATE + 0x13u] = 81u;
    recomp_runtime.registers.edi = STATE;
    WORD(STACK) = 0x11fb64u;
    call(0x12e890u, 0u, 0u, 7u);
    CHECK(stub_last_set_costume == 80u && ram[STATE + 0x13u] == 81u);
    CHECK(WORD(STACK + 12u) == 7u);
    stub_confirm = true;
    call(0x123e90u, 0u, STATE, 0u);
    CHECK(stub_confirmed_col == 1u && stub_confirm_preview_col == 1u);
    stub_confirm = false;
    recomp_runtime.registers.edi = 0u;
    recomp_runtime.registers.esi = STATE;
    WORD(STACK) = 0x11fe88u;
    ram[STATE] = 1u;
    ram[STATE + 0x13u] = 5u;
    call(0x12e890u, 0u, 0u, 1u);
    CHECK(stub_last_set_costume == 5u && ram[STATE + 0x13u] == 5u);
    call(0x12e890u, 0u, 0u, 7u);
    CHECK(stub_last_set_costume == 7u); /* different row */
    call(0x12e890u, 4u, 0u, 1u);
    CHECK(stub_last_set_costume == 1u); /* invalid preview slot */
    call(0x12e890u, 0u, 0u, 5u);
    CHECK(stub_last_set_costume == 5u); /* non-zero column passthrough */
    ram[STATE + 0x13u] = 0xffu;
    call(0x12e890u, 0u, 0u, 1u);
    CHECK(stub_last_set_costume == 1u); /* invalid saved variant ID */
    ram[STATE + 0x13u] = 5u;
    ram[STATE + 0x12u] = CHARACTER;
    call(0x12e890u, 0u, 0u, 1u);
    CHECK(stub_last_set_costume == 1u); /* mismatched character */
    ram[STATE + 0x12u] = 0u;
    recomp_runtime.registers.esi = 0u;
    call(0x12e890u, 0u, 0u, 1u);
    CHECK(stub_last_set_costume == 1u); /* null state pointer */
    recomp_runtime.registers.esi = STATE;
    recomp_extra_costumes_set_online(true);
    call(0x12e890u, 0u, 0u, 1u);
    CHECK(stub_last_set_costume == 1u);
    recomp_extra_costumes_set_online(false);
    WORD(STACK) = 0u;
    call(0x12e890u, 0u, 0u, 1u);
    CHECK(stub_last_set_costume == 1u); /* unrelated caller */
    /* Mirror collision in merged/multi-variant groups: Zack group 1 merges stock Cos.2 (id 1) and Cos.6 (id 5). */
    memset(ram + 0x00df5898u, 0xff, 14u);
    memset(ram + 0x00855bf4u, 0xff, 14u);
    memset(ram + 0x0087d3b8u, 0, 14u);
    memset(ram + 0x00df56b0u, 0, 4u * 0x40u);
    memset(ram + 0x008a56d4u, 0, 4u);
    memset(stub_pad_has_side, 0, sizeof stub_pad_has_side);
    /* Sparring/mirror: team 0 confirmed Zack group 1 variant 0 (id 1). */
    ram[0x00df5898u + 0u] = 1u;
    ram[0x00855bf4u + 0u] = 0u;
    ram[0x0087d3b8u + 0u] = 1u;
    const uint32_t P2_STATE = 0x00df56b0u + 0x40u;
    ram[P2_STATE + 0u] = 1u;      /* group 1 (merged id 1 + id 5) */
    ram[P2_STATE + 0x12u] = 0u;   /* Zack */
    ram[P2_STATE + 0x13u] = 1u;   /* default col 0 = id 1 */
    ram[P2_STATE + 0x14u] = 0u;   /* cursor 0 */
    ram[P2_STATE + 0x18u] = 1u;   /* side 1 */
    WORD(P2_STATE + 0x38u) = 1u;
    stub_pick_slot = 1u;          /* team 1 picking against team 0 */
    /* 0x121300: group 1 still has free variant 1 (id 5), so do NOT skip the group! */
    recomp_runtime.registers.edi = P2_STATE;
    CHECK(call(0x121300u, 1u, 0u, 0u) == 0u);
    /* Single-variant group 0 delegates to native sub_00121300. */
    stub_native_taken_calls = 0u;
    recomp_runtime.registers.edi = P2_STATE;
    CHECK(call(0x121300u, 0u, 0u, 0u) == 1u && stub_native_taken_calls == 1u);
    /* 0x1214b0 with col=0 auto-advances P2 from taken variant 0 (id 1) to free variant 1 (id 5). */
    CHECK(call(0x1214b0u, P2_STATE, 0u, 0u) == 1u && ram[P2_STATE + 0x13u] == 5u);
    /* Left/Right on 2-variant group 1 with variant 0 taken stays on variant 1 (no collision, no SFX). */
    const unsigned sfx_before_mirror_lr = stub_sfx_calls;
    stub_right = true;
    call(0x123e90u, 0u, P2_STATE, 0u);
    CHECK(ram[P2_STATE + 0x13u] == 5u && stub_sfx_calls == sfx_before_mirror_lr);
    stub_right = false;
    /* Confirming P2 yields col 1 (id 5), and confirm_preview_col is one-shot (does not leak to next 0x11e570). */
    stub_confirm = true;
    call(0x123e90u, 0u, P2_STATE, 0u);
    CHECK(stub_confirmed_col == 1u && stub_confirm_preview_col == 1u);
    stub_confirm = false;
    stub_confirm_preview_col = 0xffu;
    CHECK(call(0x11e570u, 0u, 1u, 0u) == 80u && stub_confirm_preview_col == 0u);
    /* If BOTH variants of group 1 are confirmed on team 0, 0x121300 returns 1 (skip the full group). */
    ram[0x00df5898u + 1u] = 1u;
    ram[0x00855bf4u + 1u] = 0u;
    ram[0x0087d3b8u + 1u] = 5u;
    recomp_runtime.registers.edi = P2_STATE;
    CHECK(call(0x121300u, 1u, 0u, 0u) == 1u);
    /* Hovering opposite-side cursor (2P Versus unconfirmed): P1 hovers on Zack group 1 variant 0 (id 1). */
    memset(ram + 0x00df5898u, 0xff, 14u);
    const uint32_t P1_STATE = 0x00df56b0u;
    ram[P1_STATE + 0u] = 1u;
    ram[P1_STATE + 0x12u] = 0u;
    ram[P1_STATE + 0x13u] = 1u;
    ram[P1_STATE + 0x14u] = 0u;
    ram[P1_STATE + 0x18u] = 0u;
    ram[0x008a56f4u + 0u] = 0u;
    ram[0x008a56d4u + 0u] = 1u;
    stub_pad_has_side[0] = true;
    recomp_runtime.registers.edi = P2_STATE;
    CHECK(call(0x121300u, 1u, 0u, 0u) == 0u);
    CHECK(call(0x1214b0u, P2_STATE, 0u, 0u) == 1u && ram[P2_STATE + 0x13u] == 5u);
    /* Multi-variant Left/Right skipping: Kasumi group 21 (5 colors 83..87), team 0 holds 83 & 85. */
    ram[0x008a56d4u + 0u] = 0u;
    stub_pad_has_side[0] = false;
    ram[0x00df5898u + 0u] = 21u; ram[0x00855bf4u + 0u] = CHARACTER; ram[0x0087d3b8u + 0u] = 83u;
    ram[0x00df5898u + 1u] = 21u; ram[0x00855bf4u + 1u] = CHARACTER; ram[0x0087d3b8u + 1u] = 85u;
    ram[P2_STATE + 0u] = 21u;
    ram[P2_STATE + 0x12u] = CHARACTER;
    ram[P2_STATE + 0x13u] = 83u;
    unlocked = 20u;
    CHECK(call(0x11e410u, CHARACTER, 1u, 0u) == 22u);
    /* Pre-loaded taken variant (e.g. Remember Picks) auto-bumps on costume list entry to free variant 1 (84). */
    WORD(P2_STATE + 0x38u) = 1u;
    call(0x123e90u, 0u, P2_STATE, 0u);
    CHECK(ram[P2_STATE + 0x13u] == 84u);
    /* Pressing Right skips taken variant 2 (85) and lands on variant 3 (86). */
    stub_right = true;
    call(0x123e90u, 0u, P2_STATE, 0u);
    CHECK(ram[P2_STATE + 0x13u] == 86u);
    stub_right = false;
    /* select_costumes_match (0xc5490): different variants in same merged group do NOT match; same variant + diff hair DOES match. */
    recomp_runtime.registers.esp = STACK;
    WORD(STACK + 4u) = 0u; WORD(STACK + 8u) = 1u; WORD(STACK + 12u) = 0u; WORD(STACK + 16u) = 5u;
    stub_native_match_calls = 0u;
    recomp_extra_costumes_lookup_manual(0xc5490u)();
    CHECK(recomp_runtime.registers.eax == 0u && stub_native_match_calls == 0u);
    recomp_runtime.registers.esp = STACK;
    WORD(STACK + 4u) = 0u; WORD(STACK + 8u) = 80u; WORD(STACK + 12u) = 0u; WORD(STACK + 16u) = 81u;
    recomp_extra_costumes_lookup_manual(0xc5490u)();
    CHECK(recomp_runtime.registers.eax == 1u);
    /* Clean up mirror test state before subsequent checks. */
    memset(ram + 0x00df5898u, 0xff, 14u);
    memset(ram + 0x00855bf4u, 0xff, 14u);
    memset(ram + 0x0087d3b8u, 0, 14u);
    stub_pick_slot = 0u;
    /* Stock replacement r02 on Zack raw ID 2 notes .cat and stays active both offline and online. */
    const uint32_t zack_pair2 = WORD(WORD(0x693b54u) + 2u * 4u);
    CHECK((zack_pair2 & 0xffffu) >= 0x4000u + 2u * 25u * RECOMP_EXTRA_COSTUME_SLOTS && ((zack_pair2 >> 16) & 0xffffu) == (zack_pair2 & 0xffffu) + 1u);
    last_noted_cat_path = NULL;
    CHECK(call(0xd6f60u, (zack_pair2 >> 16) & 0xffffu, BUFFER, 0x94u) == 3u);
    CHECK(ram[BUFFER + 4u] == 4u && last_noted_cat_path == test_paths[3]);
    recomp_extra_costumes_set_online(true);
    CHECK(WORD(0x693b54u) != ZACK_PAIRS && WORD(WORD(0x693b54u) + 2u * 4u) == zack_pair2);
    recomp_extra_costumes_set_online(false);
    /* In Earn mode (unlocked=3), folded stock recolors Cos.6->Cos.2 and Cos.7->Cos.3
       unlock with their merge parents, while stock-attached s07_0 (on locked stock
       group 7) stays selectable as promoted row 3. */
    unlocked = 3u;
    CHECK(call(0x11e410u, 0u, 0u, 0u) == 4u && ram[WORD(0x6e0fa0u) + 1u] == 2u &&
        ram[WORD(0x6e0fa0u) + 2u] == 2u && ram[WORD(0x6e0fa0u) + 3u] == 2u);
    CHECK(ram[0x6e0ee8u] == 10u);
    CHECK(recomp_extra_costume_resolve_stem(0u, "s07_0", 3u, &g_pos, &c_pos) && g_pos == 3u && c_pos == 0u);
    CHECK(recomp_extra_costume_resolve_stem(0u, "s07_0h1", 3u, &g_pos, &c_pos) && g_pos == 3u && c_pos == 1u);
    CHECK(recomp_extra_costume_resolve_stock(0u, 5u, 3u, &g_pos, &c_pos) == 1 && g_pos == 1u && c_pos == 1u);
    CHECK(recomp_extra_costume_resolve_stock(0u, 6u, 3u, &g_pos, &c_pos) == 1 && g_pos == 2u && c_pos == 1u);
    CHECK(recomp_extra_costume_resolve_legacy_stock(0u, 5u, 3u, &g_pos, &c_pos) && g_pos == 1u && c_pos == 1u);
    CHECK(!recomp_extra_costume_resolve_legacy_stock(0u, 7u, 3u, &g_pos, &c_pos));
    /* Earned, s07_0 waits for its outfit but stays in the full list. */
    earn = true;
    CHECK(call(0x11e410u, 0u, 0u, 0u) == 3u && ram[0x6e0ee8u] == 10u);
    CHECK(!recomp_extra_costume_resolve_stem(0u, "s07_0", 3u, &g_pos, &c_pos));
    CHECK(call(0x11e490u, 0u, 80u, 0x90u) == 3u && ram[0x90] == 0u);
    recomp_extra_costumes_set_online(true); /* both machines need the same list */
    CHECK(call(0x11e410u, 0u, 0u, 0u) == 4u);
    recomp_extra_costumes_set_online(false);
    earn = false;
    CHECK(call(0x11e410u, 0u, 0u, 0u) == 4u);
    /* Merged variant (id 5) is visible and substituted on preset return in Earn mode. */
    ram[STATE + 0x12u] = 0u;
    ram[STATE + 0x13u] = 5u;
    recomp_runtime.registers.esi = STATE;
    WORD(STACK) = 0x11fe88u;
    call(0x12e890u, 0u, 0u, 1u);
    CHECK(stub_last_set_costume == 5u);
    WORD(STACK) = 0u;
    unlocked = 20u;

    test_share();

    /* Earn mode with both a locked merge-child stock add-on (s05_0, merge parent group 1)
       and a locked two-color stock add-on (s07_0/h1 + s07_1, group 7): merged stock recolors
       5->1 and 6->2 unlock with their parents, and both add-ons stay selectable and listed
       while unmerged locked stock group 7 stays locked. */
    WORD(IDS_AT) = IDS; WORD(WIDTHS_AT) = WIDTHS; WORD(PAIRS_AT) = PAIRS; WORD(VALUES_AT) = VALUES; ram[COUNT_AT] = 21u;
    WORD(0x6e0f28u) = ZACK_IDS; WORD(0x6e0fa0u) = ZACK_WIDTHS; WORD(0x693b54u) = ZACK_PAIRS; WORD(0x6b2870u) = ZACK_VALUES;
    ram[0x6e0ee8u] = 8u;
    zack_child_mod = true;
    recomp_extra_costumes_install();
    recomp_extra_costumes_set_online(false);
    unlocked = 3u;
    CHECK(call(0x11e410u, 0u, 0u, 0u) == 4u);
    CHECK(ram[0x6e0ee8u] == 12u);
    CHECK(ram[WORD(0x6e0fa0u) + 1u] == 3u); /* stock id 1 + folded stock id 5 + s05_0 (id 80) */
    CHECK(ram[WORD(0x6e0fa0u) + 2u] == 2u); /* stock id 2 + folded stock id 6 */
    CHECK(ram[WORD(0x6e0fa0u) + 3u] == 3u); /* promoted s07_0 (81/82) + s07_1 (83) */
    CHECK(recomp_extra_costume_resolve_stock(0u, 5u, 3u, &g_pos, &c_pos) == 1 && g_pos == 1u && c_pos == 1u);
    CHECK(recomp_extra_costume_resolve_stock(0u, 6u, 3u, &g_pos, &c_pos) == 1 && g_pos == 2u && c_pos == 1u);
    CHECK(recomp_extra_costume_resolve_stem(0u, "s05_0", 3u, &g_pos, &c_pos) && g_pos == 1u && c_pos == 2u);
    CHECK(recomp_extra_costume_resolve_stem(0u, "s07_0", 3u, &g_pos, &c_pos) && g_pos == 3u && c_pos == 0u);
    CHECK(recomp_extra_costume_resolve_stem(0u, "s07_0h1", 3u, &g_pos, &c_pos) && g_pos == 3u && c_pos == 1u);
    CHECK(recomp_extra_costume_resolve_stem(0u, "s07_1", 3u, &g_pos, &c_pos) && g_pos == 3u && c_pos == 2u);
    {
        RecompCostumeEntry earn_entries[8];
        const unsigned earn_n = recomp_extra_costumes_list_entries(0u, 0u, earn_entries, 8u);
        CHECK(earn_n == 8u);
        CHECK(earn_entries[1].group == 1u && earn_entries[1].variant == 0u && earn_entries[1].raw_id == 1u);
        CHECK(earn_entries[2].group == 1u && earn_entries[2].variant == 1u && earn_entries[2].raw_id == 5u);
        CHECK(earn_entries[3].group == 1u && earn_entries[3].variant == 2u && earn_entries[3].raw_id == 80u);
        CHECK(earn_entries[4].group == 2u && earn_entries[4].variant == 0u && earn_entries[4].raw_id == 2u);
        CHECK(earn_entries[5].group == 2u && earn_entries[5].variant == 1u && earn_entries[5].raw_id == 6u);
        CHECK(earn_entries[6].group == 3u && earn_entries[6].variant == 0u && earn_entries[6].raw_id == 81u);
        CHECK(earn_entries[7].group == 3u && earn_entries[7].variant == 1u && earn_entries[7].raw_id == 83u);
    }
    /* Cross-unlock mirror collision regression: P1 (unlocked=8) has stock ID 3 at group 3,
       while P2 (unlocked_side1=3) has promoted s07_0 (81) & s07_1 (83) at group 3. Neither a
       confirmed stock ID 3 nor a live P1 cursor on (group 3, id 3) may block P2's variant 0 (81). */
    {
        unlocked = 8u;
        unlocked_side1 = 3u;
        CHECK(call(0x11e410u, 0u, 1u, 0u) == 4u); /* sync row to side 1's 3 unlocks */
        memset(ram + 0x00df5898u, 0xff, 14u);
        memset(ram + 0x00855bf4u, 0xff, 14u);
        memset(ram + 0x0087d3b8u, 0, 14u);
        memset(ram + 0x00df56b0u, 0, 4u * 0x40u);
        memset(ram + 0x008a56d4u, 0, 4u);
        memset(stub_pad_has_side, 0, sizeof stub_pad_has_side);
        ram[P2_STATE + 0u] = 3u;      /* promoted group 3: s07_0 (81/82), s07_1 (83) */
        ram[P2_STATE + 0x12u] = 0u;   /* Zack */
        ram[P2_STATE + 0x13u] = 81u;  /* s07_0 */
        ram[P2_STATE + 0x14u] = 0u;   /* cursor 0 */
        ram[P2_STATE + 0x18u] = 1u;   /* side 1 */
        WORD(P2_STATE + 0x38u) = 1u;
        stub_pick_slot = 1u;
        /* Confirmed unrelated stock pick: team 0 confirmed Zack group 3, stock ID 3. */
        ram[0x00df5898u + 0u] = 3u;
        ram[0x00855bf4u + 0u] = 0u;
        ram[0x0087d3b8u + 0u] = 3u;
        recomp_runtime.registers.edi = P2_STATE;
        CHECK(call(0x121300u, 3u, 0u, 0u) == 0u);
        CHECK(call(0x1214b0u, P2_STATE, 0u, 0u) == 1u && ram[P2_STATE + 0x13u] == 81u);
        call(0x123e90u, 0u, P2_STATE, 0u);
        CHECK(ram[P2_STATE + 0x13u] == 81u);
        stub_confirm = true;
        call(0x123e90u, 0u, P2_STATE, 0u);
        CHECK(stub_confirmed_col == 0u);
        stub_confirm = false;
        /* Live opposite-side cursor on unrelated stock pick: P1 hovers (group 3, stock ID 3). */
        memset(ram + 0x00df5898u, 0xff, 14u);
        ram[P1_STATE + 0u] = 3u;
        ram[P1_STATE + 0x12u] = 0u;
        ram[P1_STATE + 0x13u] = 3u;
        ram[P1_STATE + 0x14u] = 0u;
        ram[P1_STATE + 0x18u] = 0u;
        ram[0x008a56f4u + 0u] = 0u;
        ram[0x008a56d4u + 0u] = 1u;
        stub_pad_has_side[0] = true;
        ram[P2_STATE + 0x13u] = 81u;
        CHECK(call(0x1214b0u, P2_STATE, 0u, 0u) == 1u && ram[P2_STATE + 0x13u] == 81u);
        call(0x123e90u, 0u, P2_STATE, 0u);
        CHECK(ram[P2_STATE + 0x13u] == 81u);
        stub_right = true;
        call(0x123e90u, 0u, P2_STATE, 0u);
        CHECK(ram[P2_STATE + 0x13u] == 83u);
        stub_right = false;
        stub_left = true;
        call(0x123e90u, 0u, P2_STATE, 0u);
        CHECK(ram[P2_STATE + 0x13u] == 81u);
        stub_left = false;
        /* Unknown ID (0xff) on the same group index still falls back to blocking variant 0. */
        ram[P1_STATE + 0x13u] = 0xffu;
        CHECK(call(0x1214b0u, P2_STATE, 0u, 0u) == 1u && ram[P2_STATE + 0x13u] == 83u);
        ram[0x008a56d4u + 0u] = 0u;
        stub_pad_has_side[0] = false;
        stub_pick_slot = 0u;
        unlocked_side1 = 0u;
    }
    /* Unlocking all 8 stock groups folds s05_0 after stock id 5 on group 1 and s07_0/s07_1 onto group 5. */
    unlocked = 8u;
    CHECK(call(0x11e410u, 0u, 0u, 0u) == 6u);
    CHECK(recomp_extra_costume_resolve_stem(0u, "s05_0", 8u, &g_pos, &c_pos) && g_pos == 1u && c_pos == 2u);
    CHECK(recomp_extra_costume_resolve_stem(0u, "s07_0", 8u, &g_pos, &c_pos) && g_pos == 5u && c_pos == 1u);
    CHECK(recomp_extra_costume_resolve_stem(0u, "s07_1", 8u, &g_pos, &c_pos) && g_pos == 5u && c_pos == 3u);
    zack_child_mod = false;
    unlocked = 20u;

    /* With mods disabled, retail Zack (8 stock groups matching stock_merges) must
       stay untouched on the stock tables rather than folding down to 6 rows. */
    WORD(IDS_AT) = IDS; WORD(WIDTHS_AT) = WIDTHS; WORD(PAIRS_AT) = PAIRS; WORD(VALUES_AT) = VALUES; ram[COUNT_AT] = 21u;
    WORD(0x6e0f28u) = ZACK_IDS; WORD(0x6e0fa0u) = ZACK_WIDTHS; WORD(0x693b54u) = ZACK_PAIRS; WORD(0x6b2870u) = ZACK_VALUES;
    ram[0x6e0ee8u] = 8u;
    mods = false;
    recomp_extra_costumes_install();
    recomp_extra_costumes_set_online(false);
    CHECK(call(0x11e410u, 0u, 0u, 0u) == unlocked);
    CHECK(WORD(IDS_AT) == IDS && WORD(0x6e0fa0u) == ZACK_WIDTHS && ram[0x6e0f08u] == 8u);
    /* Saved stock identity "s:5" still resolves to native stock group 5, col 0 once unmodded. */
    CHECK(recomp_extra_costume_resolve_stock(0u, 5u, 8u, &g_pos, &c_pos) == 1 && g_pos == 5u && c_pos == 0u);
    CHECK(recomp_extra_costume_resolve_stock(0u, 5u, 3u, &g_pos, &c_pos) == 0);

    /* Christie (character 20, outside CHARACTER_ORDER): offline extra costumes extend her 5 base outfits
       and chain through recomp_extra_costumes_unlocked_groups_with_base / start_read_with_fallback. */
    enum {
        CRI_IDS = 0x16000u, CRI_WIDTHS = 0x16100u, CRI_PAIRS = 0x16200u, CRI_VALUES = 0x16300u
    };
    ram[0x6e0ee8u + 20u] = 5u;
    ram[0x6e0f08u + 20u] = 5u;
    WORD(0x6e0f28u + 20u * 4u) = CRI_IDS;
    WORD(0x6e0fa0u + 20u * 4u) = CRI_WIDTHS;
    WORD(0x693b54u + 20u * 8u) = CRI_PAIRS;
    WORD(0x6b2870u + 20u * 4u) = CRI_VALUES;
    for (unsigned i = 0u; i < 5u; ++i) {
        ram[CRI_IDS + i] = (uint8_t)i;
        ram[CRI_WIDTHS + i] = 1u;
        WORD(CRI_PAIRS + i * 4u) = (0x7f10u + 2u * i) | ((0x7f11u + 2u * i) << 16);
        ram[CRI_VALUES + i] = 11u;
    }
    mods = true;
    christie_mods = true;
    recomp_extra_costumes_install();
    recomp_extra_costumes_set_online(false);
    /* Each of Christie's stand-ins has her bones, and not all hers are the same. */
    CHECK(offered(20u, 1u, 60u) && !offered(20u, 1u, 61u) && offered(20u, 3u, 61u) && !offered(20u, 3u, 60u));
    CHECK(offered(20u, RECOMP_COSTUME_STANDALONE, 60u) && !offered(20u, RECOMP_COSTUME_STANDALONE, 0u));
    recomp_extra_costumes_unshare(true);
    /* Chained unlocked_groups_with_base: her 5 base costumes are 3 outfits, + 2 extra = 5. */
    recomp_runtime.registers.esp = 0x2000u;
    WORD(0x2004u) = 20u;
    WORD(0x2008u) = 0u;
    recomp_extra_costumes_unlocked_groups_with_base(stub_christie_unlocked);
    CHECK(recomp_runtime.registers.eax == 5u);
    CHECK(strcmp(recomp_extra_costume_stem(20u, 80u), "00") == 0);
    CHECK(recomp_extra_costume_resolve_stem(20u, "01", 5u, &g_pos, &c_pos) && g_pos == 4u && c_pos == 0u);
    /* Chained start_read_with_fallback delegates non-extra file IDs (e.g. Christie's 0x7f10) to fallback,
       and pre-zeroes size_out so a stale value cannot invalidate unrelated multi-cloth records. */
    recomp_runtime.registers.esp = 0x2000u;
    WORD(0x2004u) = 0x7f10u;
    WORD(0x2008u) = BUFFER;
    WORD(0x200cu) = 0x94u;
    WORD(0x94u) = 0x5000u;
    recomp_extra_costumes_start_read_with_fallback(stub_fallback_read);
    CHECK(recomp_runtime.registers.eax == 7u && last_noted_cat_size == 0u);
    recomp_extra_costumes_set_online(true);
    recomp_runtime.registers.esp = 0x2000u;
    WORD(0x2004u) = 20u;
    WORD(0x2008u) = 0u;
    recomp_extra_costumes_unlocked_groups_with_base(stub_christie_unlocked);
    CHECK(recomp_runtime.registers.eax == 5u && WORD(0x693b54u + 20u * 8u) != CRI_PAIRS);
    /* Regression: repeated unlocked-group queries for Christie across Random rolls,
       Versus rematch, Survival, and Earn mode (Kasumi unlocked=2 < 5) must keep her
       3 base + 2 extra outfits without hitting extra-costumes:count. */
    recomp_extra_costumes_set_online(false);
    unlocked = 2u;
    unlocked_side1 = 2u;
    for (unsigned side = 0u; side < 2u; ++side) {
        recomp_runtime.registers.esp = 0x2000u;
        WORD(0x2004u) = 20u;
        WORD(0x2008u) = side;
        recomp_extra_costumes_unlocked_groups_with_base(stub_christie_unlocked);
        CHECK(recomp_runtime.registers.eax == 5u);
    }
    CHECK(ram[0x6e0f08u + 20u] == 5u && ram[0x6e0ee8u + 20u] == 7u);
    CHECK(recomp_extra_costume_resolve_stock(20u, 4u, 5u, &g_pos, &c_pos) == 1 && g_pos == 2u && c_pos == 1u);
    CHECK(recomp_extra_costume_resolve_stock(20u, 2u, 5u, &g_pos, &c_pos) == 1 && g_pos == 1u && c_pos == 1u);
    CHECK(recomp_extra_costume_resolve_stem(20u, "00", 5u, &g_pos, &c_pos) && g_pos == 3u && c_pos == 0u);
    {
        RecompCostumeEntry cri_list[16];
        CHECK(recomp_extra_costumes_list_entries(20u, 0u, cri_list, 16u) == 7u &&
            cri_list[4].raw_id == 4u && cri_list[4].source == RECOMP_COSTUME_SOURCE_DOA3 &&
            cri_list[5].raw_id == 80u && cri_list[6].raw_id == 81u);
    }
    /* Under Earn her first two are whole outfits, and the next clear opens the third whole. */
    earn = true;
    CHECK(recomp_extra_costume_resolve_stock(20u, 0u, 2u, &g_pos, &c_pos) == 1 && g_pos == 0u && c_pos == 0u);
    CHECK(recomp_extra_costume_resolve_stock(20u, 2u, 2u, &g_pos, &c_pos) == 1 && g_pos == 1u && c_pos == 1u);
    CHECK(recomp_extra_costume_resolve_stock(20u, 3u, 3u, &g_pos, &c_pos) == 0);
    CHECK(recomp_extra_costume_resolve_stock(20u, 4u, 4u, &g_pos, &c_pos) == 1 && g_pos == 2u && c_pos == 1u);
    CHECK(recomp_extra_costumes_next_stock(20u, 2u) == 5u && recomp_extra_costumes_next_stock(20u, 3u) == 5u &&
        recomp_extra_costumes_next_stock(20u, 4u) == 4u && recomp_extra_costumes_next_stock(20u, 5u) == 5u);
    earn = false;
    unlocked = 8u;
    unlocked_side1 = 0u;

    /* Authoritative source metadata & browser enumeration:
       - Unmodified DOA2U stock -> DOA2U
       - Unmodified Christie base -> DOA3
       - Manifest-claimed DOA3 / DOA4 mods -> DOA3 / DOA4 with stem label
       - Unlabelled mod (even in a folder named kas06) and contradictory dual-manifest mod -> UNKNOWN
       - Preview helper updates record group/variant and enforces taken checks. */
    {
#ifndef RECOMP_EXTRA_COSTUMES_HAS_SOURCE_METADATA
#error "RECOMP_EXTRA_COSTUMES_HAS_SOURCE_METADATA must be defined"
#endif
        RecompCostumeEntry list[32];
        /* Christie's 5 base outfits report DOA3; her 2 unlabelled extra mods report UNKNOWN. */
        const unsigned cri_n = recomp_extra_costumes_list_entries(20u, 0u, list, 32u);
        CHECK(cri_n == 7u);
        CHECK(list[0].source == RECOMP_COSTUME_SOURCE_DOA3 && strcmp(list[0].label, "COS. 1") == 0);
        CHECK(list[4].source == RECOMP_COSTUME_SOURCE_DOA3 && strcmp(list[4].label, "COS. 3 (2/2)") == 0);
        CHECK(list[5].source == RECOMP_COSTUME_SOURCE_UNKNOWN && strcmp(list[5].label, "COS. 4") == 0);
        CHECK(list[6].source == RECOMP_COSTUME_SOURCE_UNKNOWN && strcmp(list[6].label, "COS. 5") == 0);

        /* Set up 4 mod directories: DOA3 manifest, DOA4 manifest, unlabelled "kas06", and dual-manifest conflict. */
        test_mkdir("ec_src_test");
        test_mkdir("ec_src_test/m_doa3");
        test_mkdir("ec_src_test/m_doa3/costumes");
        test_mkdir("ec_src_test/m_doa3/costumes/05");
        test_mkdir("ec_src_test/m_doa4");
        test_mkdir("ec_src_test/m_doa4/costumes");
        test_mkdir("ec_src_test/m_doa4/costumes/05");
        test_mkdir("ec_src_test/kas06");
        test_mkdir("ec_src_test/kas06/costumes");
        test_mkdir("ec_src_test/kas06/costumes/05");
        test_mkdir("ec_src_test/m_both");
        test_mkdir("ec_src_test/m_both/costumes");
        test_mkdir("ec_src_test/m_both/costumes/05");

        manifest_paths[0] = "ec_src_test/m_doa3/costumes/05/00.xpr";
        manifest_paths[1] = "ec_src_test/m_doa3/costumes/05/00.cat";
        manifest_paths[2] = "ec_src_test/m_doa4/costumes/05/01.xpr";
        manifest_paths[3] = "ec_src_test/m_doa4/costumes/05/01.cat";
        manifest_paths[4] = "ec_src_test/kas06/costumes/05/02.xpr";
        manifest_paths[5] = "ec_src_test/kas06/costumes/05/02.cat";
        manifest_paths[6] = "ec_src_test/m_both/costumes/05/03.xpr";
        manifest_paths[7] = "ec_src_test/m_both/costumes/05/03.cat";
        for (unsigned k = 0u; k < 4u; ++k) {
            write_file(manifest_paths[k * 2u], xpr0, sizeof xpr0, sizeof xpr0, 1u);
            write_file(manifest_paths[k * 2u + 1u], cat0, sizeof cat0, sizeof cat0, 2u);
        }
        {
            FILE *mf = fopen("ec_src_test/m_doa3/costumes/._doa3_manifest.json", "wb");
            CHECK(mf != NULL);
            if (mf) { fputs("{\"stems\": {\"kasa2\": \"costumes/05/00\"}}\n", mf); fclose(mf); }
            mf = fopen("ec_src_test/m_doa4/costumes/._doa4_manifest.json", "wb");
            CHECK(mf != NULL);
            if (mf) {
                fputs("{\"version\": 1, \"ok\": true, \"nil\": null, \"arr\": [false, -3.5e+1], "
                      "\"stems\": {\"kas06\": \"costumes/05/01\", \"style\": \"costumes/05/07h1\"}, \"note\": \"a\\nb\\u0020\"}\n", mf);
                fclose(mf);
            }
            mf = fopen("ec_src_test/m_both/costumes/._doa3_manifest.json", "wb");
            CHECK(mf != NULL);
            if (mf) { fputs("{\"stems\": {\"x3\": \"costumes/05/03\"}}\n", mf); fclose(mf); }
            mf = fopen("ec_src_test/m_both/costumes/._doa4_manifest.json", "wb");
            CHECK(mf != NULL);
            if (mf) { fputs("{\"stems\": {\"x4\": \"costumes/05/03\"}}\n", mf); fclose(mf); }
        }

        /* Restore Kasumi's stock pointers and reinstall with manifest mods. */
        WORD(IDS_AT) = IDS; WORD(WIDTHS_AT) = WIDTHS; WORD(PAIRS_AT) = PAIRS; WORD(VALUES_AT) = VALUES;
        ram[COUNT_AT] = 21u; ram[GROUPS_AT] = 20u;
        unlocked = 2u;
        christie_mods = false;
        manifest_mods = true;
        mods = true;
        recomp_extra_costumes_install();
        recomp_extra_costumes_set_online(false);
        const unsigned kas_n = recomp_extra_costumes_list_entries(5u, 0u, list, 32u);
        CHECK(kas_n == 6u);
        CHECK(list[0].source == RECOMP_COSTUME_SOURCE_DOA2U && list[0].group == 0u);
        CHECK(list[1].source == RECOMP_COSTUME_SOURCE_DOA2U && list[1].group == 1u);
        CHECK(list[2].source == RECOMP_COSTUME_SOURCE_DOA3 && strstr(list[2].label, "kasa2") != NULL);
        CHECK(list[3].source == RECOMP_COSTUME_SOURCE_DOA4 && strstr(list[3].label, "kas06") != NULL);
        CHECK(list[4].source == RECOMP_COSTUME_SOURCE_UNKNOWN && strstr(list[4].label, "kas06") == NULL);
        CHECK(list[5].source == RECOMP_COSTUME_SOURCE_UNKNOWN);

        /* Only 04 duplicates 00. Keep 05's different CAT, 06's cloth and 07's deferred DOA4 hairstyle. */
        duplicate_mod = true;
        WORD(IDS_AT) = IDS; WORD(WIDTHS_AT) = WIDTHS; WORD(PAIRS_AT) = PAIRS; WORD(VALUES_AT) = VALUES;
        ram[COUNT_AT] = 21u; ram[GROUPS_AT] = 20u;
        recomp_extra_costumes_install();
        CHECK(recomp_extra_costumes_list_entries(5u, 0u, list, 32u) == 9u);
        CHECK(recomp_extra_costume_resolve_stem(5u, "04", 2u, &g_pos, &c_pos) && g_pos == 2u && c_pos == 0u);
        CHECK(recomp_extra_costume_resolve_stem(5u, "05", 2u, &g_pos, &c_pos) && g_pos == 6u);
        CHECK(recomp_extra_costume_resolve_stem(5u, "06", 2u, &g_pos, &c_pos) && g_pos == 7u);
        CHECK(recomp_extra_costume_resolve_stem(5u, "07h1", 2u, &g_pos, &c_pos) && g_pos == 8u && c_pos == 1u);
        const RecompCostumeUnit *installed;
        const uint32_t *blends;
        CHECK(recomp_extra_costumes_units(&installed) == 8u);
        CHECK(recomp_extra_costumes_blends(&blends) == 8u);
        duplicate_mod = false;

        /* Mixed ownership: a later mod overrides only the CAT while the winning
           XPR stays in the manifest mod's directory. Both resolved files must
           belong to the same mod, so attribution falls back to UNKNOWN. */
        test_mkdir("ec_src_test/m_cat_override");
        test_mkdir("ec_src_test/m_cat_override/costumes");
        test_mkdir("ec_src_test/m_cat_override/costumes/05");
        write_file("ec_src_test/m_cat_override/costumes/05/01.cat", cat0, sizeof cat0, sizeof cat0, 2u);
        const char *doa4_cat = manifest_paths[3];
        manifest_paths[3] = "ec_src_test/m_cat_override/costumes/05/01.cat";
        WORD(IDS_AT) = IDS; WORD(WIDTHS_AT) = WIDTHS; WORD(PAIRS_AT) = PAIRS; WORD(VALUES_AT) = VALUES;
        ram[COUNT_AT] = 21u; ram[GROUPS_AT] = 20u;
        recomp_extra_costumes_install();
        recomp_extra_costumes_set_online(false);
        CHECK(recomp_extra_costumes_list_entries(5u, 0u, list, 32u) == 6u);
        CHECK(list[3].source == RECOMP_COSTUME_SOURCE_UNKNOWN && strstr(list[3].label, "kas06") == NULL);
        /* Restore the same-mod pair before the remaining checks, and claim the
           "kas06" folder's costume for the DOA1U importer. */
        manifest_paths[3] = doa4_cat;
        /* Whichever slot it has, an older game's costume is listed before DOA3's and DOA4's. */
        static const struct { const char *manifest; RecompCostumeSource source; } older[] = {
            { "ec_src_test/kas06/costumes/._doa1ps1_manifest.json", RECOMP_COSTUME_SOURCE_DOA1 },
            { "ec_src_test/kas06/costumes/._doa2hc_manifest.json", RECOMP_COSTUME_SOURCE_DOA2HC },
            { "ec_src_test/kas06/costumes/._doa1_manifest.json", RECOMP_COSTUME_SOURCE_DOA1U },
        };
        for (unsigned k = 0u; k < 3u; ++k) {
            if (k != 0u) remove(older[k - 1u].manifest);
            FILE *mf = fopen(older[k].manifest, "wb");
            CHECK(mf != NULL);
            if (mf) { fputs("{\"stems\": {\"tra00\": \"costumes/05/02\"}}\n", mf); fclose(mf); }
            WORD(IDS_AT) = IDS; WORD(WIDTHS_AT) = WIDTHS; WORD(PAIRS_AT) = PAIRS; WORD(VALUES_AT) = VALUES;
            ram[COUNT_AT] = 21u; ram[GROUPS_AT] = 20u;
            recomp_extra_costumes_install();
            recomp_extra_costumes_set_online(false);
            CHECK(recomp_extra_costumes_list_entries(5u, 0u, list, 32u) == 6u);
            CHECK(list[2].source == older[k].source && strstr(list[2].label, "tra00") != NULL);
            CHECK(list[3].source == RECOMP_COSTUME_SOURCE_DOA3 && strstr(list[3].label, "kasa2") != NULL);
            CHECK(list[4].source == RECOMP_COSTUME_SOURCE_DOA4 && strstr(list[4].label, "kas06") != NULL);
            CHECK(list[5].source == RECOMP_COSTUME_SOURCE_UNKNOWN);
        }
        {
            /* Online, the same files are one outfit, whichever importer or mod each player has them from. */
            const RecompCostumeUnit *units, *doa1u = NULL;
            const unsigned unit_count = recomp_extra_costumes_units(&units);
            for (unsigned i = 0u; i < unit_count; ++i)
                if (units[i].source == RECOMP_COSTUME_SOURCE_DOA1U) doa1u = &units[i];
            CHECK(doa1u != NULL);
            if (doa1u != NULL) {
                RecompCostumeUnit theirs = *doa1u;
                RecompCostumePin pin;
                theirs.source = RECOMP_COSTUME_SOURCE_UNKNOWN;
                recomp_extra_costumes_share(&(RecompCostumeShare){.units = {doa1u, &theirs}, .count = {1u, 1u}});
                CHECK(recomp_extra_costumes_pin(5u, RECOMP_EXTRA_COSTUME_FIRST, &pin) && pin.unit.hash == doa1u->hash);
                CHECK(!recomp_extra_costumes_pin(5u, RECOMP_EXTRA_COSTUME_FIRST + 1u, &pin));
                recomp_extra_costumes_unshare(false);
            }
        }

        /* Live preview switch updates record group and calls DOA2U preview loaders. */
        const uint32_t st = 0x00df56b0u;
        memset(ram + st, 0, 0x40u);
        ram[st + 0x12u] = 5u;
        ram[st + 0x14u] = 0u;
        ram[st + 0x18u] = 0u;
        memset(ram + 0x00df5898u, 0xff, 14u);
        stub_online = false;
        stub_load_calls = 0u;
        CHECK(recomp_extra_costumes_preview_entry(0x1234u, st, 3u, 0u, RECOMP_EXTRA_COSTUME_HAIR_NATIVE, true, false));
        CHECK(ram[st] == 3u && stub_load_calls == 1u && recomp_extra_costumes_selected_variant(0u) == 0u);
        /* Rejects out-of-range group and invalid negative hair. */
        CHECK(!recomp_extra_costumes_preview_entry(0x1234u, st, 99u, 0u, RECOMP_EXTRA_COSTUME_HAIR_NATIVE, true, false));
        CHECK(!recomp_extra_costumes_preview_entry(0x1234u, st, 0u, 0u, -2, false, false));

        /* A previewed hairstyle (including 0) is what confirm uses for both fight
           and confirm pose, once, even with a native modifier held; native preview
           or a subsequent confirm leaves selection to the pad buttons. */
        CHECK(recomp_extra_costumes_hairs(5u, 0u, 0u, 0u) == 2u && recomp_extra_costumes_hairs(5u, 0u, 1u, 0u) == 1u);
        CHECK(!recomp_extra_costumes_preview_entry(0x1234u, st, 0u, 0u, 2, false, false));
        CHECK(recomp_extra_costumes_preview_entry(0x1234u, st, 0u, 0u, 1, false, false));
        CHECK(stub_last_resolve_col == 1u && ram[st + 0x13u] == 79u);
        WORD(st + 0x38u) = 1u;
        stub_confirm = true;
        call(0x123e90u, 0u, st, 0u);
        CHECK(stub_confirmed_col == 1u && stub_confirm_preview_col == 1u);
        call(0x123e90u, 0u, st, 0u);
        CHECK(stub_confirmed_col == 0u && stub_confirm_preview_col == 0u);
        pad_held_override = 1u;
        CHECK(recomp_extra_costumes_preview_entry(0x1234u, st, 0u, 0u, 0, false, false));
        call(0x123e90u, 0u, st, 0u);
        CHECK(stub_confirmed_col == 0u && stub_confirm_preview_col == 0u);
        call(0x123e90u, 0u, st, 0u);
        CHECK(stub_confirmed_col == 1u && stub_confirm_preview_col == 0u);
        CHECK(recomp_extra_costumes_preview_entry(0x1234u, st, 0u, 0u, RECOMP_EXTRA_COSTUME_HAIR_NATIVE, false, false));
        call(0x123e90u, 0u, st, 0u);
        CHECK(stub_confirmed_col == 1u && stub_confirm_preview_col == 0u);
        recomp_extra_costumes_set_hair_override(0u, 0);
        call(0x123e90u, 0u, st, 0u);
        CHECK(stub_confirmed_col == 0u && stub_confirm_preview_col == 0u);
        recomp_extra_costumes_set_hair_override(0u, 0);
        recomp_extra_costumes_set_hair_override(0u, RECOMP_EXTRA_COSTUME_HAIR_NATIVE);
        call(0x123e90u, 0u, st, 0u);
        CHECK(stub_confirmed_col == 1u && stub_confirm_preview_col == 0u);
        pad_held_override = 0u;
        stub_confirm = false;

        /* Malformed manifests (truncated, trailing garbage, invalid skipped values) must be rejected as UNKNOWN. */
        static const char *bad_manifests[] = {
            "{\"stems\":{\"kas06\":\"costumes/05/01\"",
            "{\"stems\":{\"kas06\":\"costumes/05/01\"}} trailing",
            "{\"stems\":{\"kas06\":\"costumes/05/01\"}, \"extra\": nope}",
            "{\"extra\": 01, \"stems\":{\"kas06\":\"costumes/05/01\"}}",
            "{\"stems\":{\"kas06\":\"costumes/05/01\", \"bad\": 123}}",
        };
        for (unsigned b = 0u; b < sizeof bad_manifests / sizeof bad_manifests[0]; ++b) {
            FILE *mf = fopen("ec_src_test/m_doa4/costumes/._doa4_manifest.json", "wb");
            CHECK(mf != NULL);
            if (mf) { fputs(bad_manifests[b], mf); fclose(mf); }
            WORD(IDS_AT) = IDS; WORD(WIDTHS_AT) = WIDTHS; WORD(PAIRS_AT) = PAIRS; WORD(VALUES_AT) = VALUES;
            ram[COUNT_AT] = 21u; ram[GROUPS_AT] = 20u;
            recomp_extra_costumes_install();
            recomp_extra_costumes_set_online(false);
            CHECK(recomp_extra_costumes_list_entries(5u, 0u, list, 32u) == 6u);
            CHECK(list[4].source == RECOMP_COSTUME_SOURCE_UNKNOWN && strstr(list[4].label, "kas06") == NULL);
        }

        /* The DOA5 importer's manifest names its source too. */
        {
            remove("ec_src_test/kas06/costumes/._doa1_manifest.json");
            FILE *mf = fopen("ec_src_test/kas06/costumes/._doa5_manifest.json", "wb");
            CHECK(mf != NULL);
            if (mf) { fputs("{\"stems\": {\"kas61\": \"costumes/05/02\"}}\n", mf); fclose(mf); }
            WORD(IDS_AT) = IDS; WORD(WIDTHS_AT) = WIDTHS; WORD(PAIRS_AT) = PAIRS; WORD(VALUES_AT) = VALUES;
            ram[COUNT_AT] = 21u; ram[GROUPS_AT] = 20u;
            recomp_extra_costumes_install();
            recomp_extra_costumes_set_online(false);
            CHECK(recomp_extra_costumes_list_entries(5u, 0u, list, 32u) == 6u);
            CHECK(list[3].source == RECOMP_COSTUME_SOURCE_DOA5 && strstr(list[3].label, "kas61") != NULL);
        }

        /* Stock-only preview must reset selected_var[side] after a nonzero modded variant on the same side. */
        WORD(IDS_AT) = IDS; WORD(WIDTHS_AT) = WIDTHS; WORD(PAIRS_AT) = PAIRS; WORD(VALUES_AT) = VALUES;
        ram[COUNT_AT] = 21u; ram[GROUPS_AT] = 20u;
        WORD(0x6e0f28u) = ZACK_IDS; WORD(0x6e0fa0u) = ZACK_WIDTHS; WORD(0x693b54u) = ZACK_PAIRS; WORD(0x6b2870u) = ZACK_VALUES;
        ram[0x6e0ee8u] = 8u; ram[0x6e0f08u] = 8u;
        WORD(0x6e0f28u + 20u * 4u) = CRI_IDS; WORD(0x6e0fa0u + 20u * 4u) = CRI_WIDTHS;
        WORD(0x693b54u + 20u * 8u) = CRI_PAIRS; WORD(0x6b2870u + 20u * 4u) = CRI_VALUES;
        ram[0x6e0ee8u + 20u] = 5u; ram[0x6e0f08u + 20u] = 5u;
        unlocked = 8u;
        manifest_mods = false;
        christie_mods = false;
        mods = true;
        recomp_extra_costumes_install();
        recomp_extra_costumes_set_online(false);
        ram[st + 0x12u] = 0u; /* Zack (modded: merged group 1 has variant 1) */
        ram[st + 0x14u] = 0u;
        ram[st + 0x18u] = 0u;
        CHECK(recomp_extra_costumes_preview_entry(0x1234u, st, 1u, 1u, RECOMP_EXTRA_COSTUME_HAIR_NATIVE, true, false));
        CHECK(recomp_extra_costumes_selected_variant(0u) == 1u);
        /* Hair count syncs per side: side 1 with fewer unlocks still sees merged variant 1
           when parent group 1 is unlocked, and hides it when parent group 1 is locked. */
        unlocked_side1 = 3u;
        CHECK(recomp_extra_costumes_hairs(0u, 1u, 1u, 1u) == 1u);
        unlocked_side1 = 1u;
        CHECK(recomp_extra_costumes_hairs(0u, 1u, 1u, 1u) == 0u);
        CHECK(recomp_extra_costumes_hairs(0u, 0u, 1u, 1u) == 1u);
        unlocked_side1 = 0u;
        /* Taken-variant fallback that drops a previewed hairstyle must refresh the preview
           and defer confirmation so A confirms the hairstyle shown rather than clamping silently. */
        CHECK(recomp_extra_costumes_hairs(0u, 0u, 5u, 1u) == 2u && recomp_extra_costumes_hairs(0u, 0u, 5u, 0u) == 1u);
        CHECK(recomp_extra_costumes_preview_entry(0x1234u, st, 5u, 1u, 1, false, false));
        CHECK(recomp_extra_costumes_selected_variant(0u) == 1u && stub_last_resolve_col == 2u);
        ram[0x00df5898u + 7u] = 5u;
        ram[0x00855bf4u + 7u] = 0u;
        ram[0x0087d3b8u + 7u] = ram[st + 0x13u];
        WORD(st + 0x38u) = 1u;
        stub_confirm = true;
        stub_confirmed_col = 0xffu;
        stub_load_calls = 0u;
        call(0x123e90u, 0x1234u, st, 0u);
        CHECK(stub_confirmed_col == 0xffu && stub_load_calls == 1u &&
              recomp_extra_costumes_selected_variant(0u) == 0u && stub_last_resolve_col == 0u);
        pad_held_override = 1u;
        call(0x123e90u, 0x1234u, st, 0u);
        CHECK(stub_confirmed_col == 0u && stub_confirm_preview_col == 0u);
        ram[0x00df5898u + 7u] = 0xffu;
        pad_held_override = 0u;
        stub_confirm = false;
        CHECK(recomp_extra_costumes_preview_entry(0x1234u, st, 1u, 1u, RECOMP_EXTRA_COSTUME_HAIR_NATIVE, true, false));
        CHECK(recomp_extra_costumes_selected_variant(0u) == 1u);
        ram[st + 0x12u] = 20u; /* Christie (stock-only with christie_mods=false) */
        CHECK(!recomp_extra_costumes_preview_entry(0x1234u, st, 0u, 0u, RECOMP_EXTRA_COSTUME_HAIR_NATIVE, true, false));
        CHECK(recomp_extra_costumes_selected_variant(0u) == 1u);
        CHECK(recomp_extra_costumes_preview_entry(0x1234u, st, 0u, 0u, RECOMP_EXTRA_COSTUME_HAIR_NATIVE, false, false));
        CHECK(recomp_extra_costumes_selected_variant(0u) == 0u);

        /* The same for a fighter without added costumes, including a nonzero stock group
           and explicit hairstyle 0 overriding a held native modifier. */
        CHECK(recomp_extra_costumes_hairs(20u, 0u, 0u, 0u) == 1u && recomp_extra_costumes_hairs(20u, 0u, 0u, 1u) == 0u);
        CHECK(!recomp_extra_costumes_preview_entry(0x1234u, st, 0u, 0u, 1, false, false));
        ram[WORD(0x6e0fa0u + 20u * 4u)] = 2u;
        ram[WORD(0x6e0fa0u + 20u * 4u) + 1u] = 2u;
        CHECK(recomp_extra_costumes_preview_entry(0x1234u, st, 1u, 0u, 1, false, false) && stub_last_resolve_col == 1u);
        WORD(st + 0x38u) = 1u;
        stub_confirm = true;
        call(0x123e90u, 0u, st, 0u);
        CHECK(stub_confirmed_col == 1u && stub_confirm_preview_col == 1u);
        call(0x123e90u, 0u, st, 0u);
        CHECK(stub_confirmed_col == 0u && stub_confirm_preview_col == 0u);
        pad_held_override = 1u;
        CHECK(recomp_extra_costumes_preview_entry(0x1234u, st, 1u, 0u, 0, false, false) && stub_last_resolve_col == 0u);
        call(0x123e90u, 0u, st, 0u);
        CHECK(stub_confirmed_col == 0u && stub_confirm_preview_col == 0u);
        call(0x123e90u, 0u, st, 0u);
        CHECK(stub_confirmed_col == 1u && stub_confirm_preview_col == 0u);
        CHECK(recomp_extra_costumes_preview_entry(0x1234u, st, 1u, 0u, RECOMP_EXTRA_COSTUME_HAIR_NATIVE, false, false));
        call(0x123e90u, 0u, st, 0u);
        CHECK(stub_confirmed_col == 1u && stub_confirm_preview_col == 0u);
        pad_held_override = 0u;
        stub_confirm = false;

        for (unsigned k = 0u; k < 8u; ++k) remove(manifest_paths[k]);
        remove("ec_src_test/m_cat_override/costumes/05/01.cat");
        remove("ec_src_test/kas06/costumes/._doa1_manifest.json");
        remove("ec_src_test/m_doa3/costumes/._doa3_manifest.json");
        remove("ec_src_test/m_doa4/costumes/._doa4_manifest.json");
        remove("ec_src_test/kas06/costumes/._doa5_manifest.json");
        remove("ec_src_test/m_both/costumes/._doa3_manifest.json");
        remove("ec_src_test/m_both/costumes/._doa4_manifest.json");
        test_rmdir("ec_src_test/m_cat_override/costumes/05");
        test_rmdir("ec_src_test/m_cat_override/costumes");
        test_rmdir("ec_src_test/m_cat_override");
        test_rmdir("ec_src_test/m_doa3/costumes/05");
        test_rmdir("ec_src_test/m_doa3/costumes");
        test_rmdir("ec_src_test/m_doa3");
        test_rmdir("ec_src_test/m_doa4/costumes/05");
        test_rmdir("ec_src_test/m_doa4/costumes");
        test_rmdir("ec_src_test/m_doa4");
        test_rmdir("ec_src_test/kas06/costumes/05");
        test_rmdir("ec_src_test/kas06/costumes");
        test_rmdir("ec_src_test/kas06");
        test_rmdir("ec_src_test/m_both/costumes/05");
        test_rmdir("ec_src_test/m_both/costumes");
        test_rmdir("ec_src_test/m_both");
        test_rmdir("ec_src_test");
    }

    /* Kasumi (5, 20 stock groups, 80 IDs) folds stock groups 1->0, 3->2, 5->4.
       Verify recomp_extra_costume_stock_id returns the original unfolded stock IDs
       even while IDS/WIDTHS are folded (both Unlock All and Earn mode). */
    {
        enum {
            KAS_IDS = 0x200000u, KAS_WIDTHS = 0x200100u, KAS_PAIRS = 0x200200u, KAS_VALUES = 0x200400u
        };
        WORD(0x6e0f28u) = ZACK_IDS; WORD(0x6e0fa0u) = ZACK_WIDTHS; WORD(0x693b54u) = ZACK_PAIRS; WORD(0x6b2870u) = ZACK_VALUES;
        ram[0x6e0ee8u] = 8u; ram[0x6e0f08u] = 8u;
        WORD(0x6e0f28u + 20u * 4u) = CRI_IDS; WORD(0x6e0fa0u + 20u * 4u) = CRI_WIDTHS;
        WORD(0x693b54u + 20u * 8u) = CRI_PAIRS; WORD(0x6b2870u + 20u * 4u) = CRI_VALUES;
        ram[0x6e0ee8u + 20u] = 5u; ram[0x6e0f08u + 20u] = 5u;
        WORD(0x6e0f28u + 5u * 4u) = KAS_IDS;
        WORD(0x6e0fa0u + 5u * 4u) = KAS_WIDTHS;
        WORD(0x693b54u + 5u * 8u) = KAS_PAIRS;
        WORD(0x6b2870u + 5u * 4u) = KAS_VALUES;
        ram[0x6e0ee8u + 5u] = 80u;
        ram[0x6e0f08u + 5u] = 20u;
        memset(ram + KAS_WIDTHS, 4, 20u);
        for (unsigned i = 0u; i < 80u; ++i) {
            ram[KAS_IDS + i] = (uint8_t)i;
            WORD(KAS_PAIRS + i * 4u) = (0x1000u + 2u * i) | ((0x1001u + 2u * i) << 16);
            ram[KAS_VALUES + i] = 1u;
        }
        mods = true;
        manifest_mods = false;
        christie_mods = false;
        recomp_extra_costumes_install();
        recomp_extra_costumes_set_online(false);
        unlocked = 20u;
        CHECK(call(0x11e410u, 5u, 0u, 0u) == 16u); /* 14 folded stock rows + 2 extra groups */
        uint8_t sid = 0xffu;
        CHECK(recomp_extra_costume_stock_id(5u, 0u, 0u, &sid) == 1 && sid == 0u);
        CHECK(recomp_extra_costume_stock_id(5u, 1u, 0u, &sid) == 1 && sid == 4u);
        CHECK(recomp_extra_costume_stock_id(5u, 2u, 0u, &sid) == 1 && sid == 8u);
        CHECK(recomp_extra_costume_stock_id(5u, 4u, 0u, &sid) == 1 && sid == 16u);
        /* Folded row 1 col 0 is stock group 2 (id 8); folded row 2 col 0 is stock group 4 (id 16). */
        CHECK(ram[WORD(0x6e0f28u + 5u * 4u) + ram[WORD(0x6e0fa0u + 5u * 4u) + 0u]] == 8u);
        CHECK(ram[WORD(0x6e0f28u + 5u * 4u) + ram[WORD(0x6e0fa0u + 5u * 4u) + 0u] + ram[WORD(0x6e0fa0u + 5u * 4u) + 1u]] == 16u);
        /* Earn mode (unlocked = 2): folded row 1 shifts to extra costume 80, yet stock_id stays 4. */
        unlocked = 2u;
        CHECK(call(0x11e410u, 5u, 0u, 0u) == 3u); /* 1 merged stock row + 2 extra groups */
        CHECK(ram[WORD(0x6e0f28u + 5u * 4u) + ram[WORD(0x6e0fa0u + 5u * 4u) + 0u]] == 80u);
        CHECK(recomp_extra_costume_stock_id(5u, 1u, 0u, &sid) == 1 && sid == 4u);
        /* Out-of-range group/col on active row returns 0; unmodded fighter returns -1. */
        CHECK(recomp_extra_costume_stock_id(5u, 20u, 0u, &sid) == 0);
        CHECK(recomp_extra_costume_stock_id(5u, 0u, 4u, &sid) == 0);
        CHECK(recomp_extra_costume_stock_id(1u, 0u, 0u, &sid) == -1);

        /* Earned: two outfits at the start, each with its recolor (0+1, 2+3), then one more a clear. */
        earn = true;
        added_open = 0u;
        const uint32_t earn_ids = WORD(0x6e0f28u + 5u * 4u), earn_widths = WORD(0x6e0fa0u + 5u * 4u);
        CHECK(recomp_extra_costumes_added_lines(5u) == 2u && recomp_extra_costumes_added_lines(255u) == 0u);
        CHECK(call(0x11e410u, 5u, 0u, 0u) == 2u); /* the same count: only the setting changed */
        CHECK(ram[earn_widths] == 8u && ram[earn_widths + 1u] == 8u && ram[earn_ids + 8u] == 8u);
        uint8_t earn_g = 0xffu, earn_c = 0xffu;
        CHECK(recomp_extra_costume_resolve_stock(5u, 14u, 2u, &earn_g, &earn_c) == 1 && earn_g == 1u && earn_c == 6u);
        CHECK(recomp_extra_costume_resolve_legacy_stock(5u, 3u, 2u, &earn_g, &earn_c) && earn_g == 1u && earn_c == 4u);
        CHECK(!recomp_extra_costume_resolve_legacy_stock(5u, 4u, 2u, &earn_g, &earn_c));
        CHECK(!recomp_extra_costume_position(5u, 80u, 2u, &earn_g, &earn_c));
        added_open = 1u; /* the same stock count: only the added one changed */
        CHECK(call(0x11e410u, 5u, 0u, 0u) == 3u);
        CHECK(recomp_extra_costume_position(5u, 80u, 2u, &earn_g, &earn_c) && earn_g == 2u && earn_c == 0u);
        CHECK(!recomp_extra_costume_position(5u, 87u, 2u, &earn_g, &earn_c));
        unsigned clears = 0u;
        for (unsigned next; (next = recomp_extra_costumes_next_stock(5u, unlocked)) != unlocked; ++clears) {
            unlocked = next;
            CHECK(call(0x11e410u, 5u, 0u, 0u) == 4u + clears);
            bool seen[88] = { false }; /* every ID stays in the full list, once */
            for (unsigned i = 0u; i < 88u; ++i) {
                const uint8_t id = ram[earn_ids + i];
                CHECK(id < 88u && !seen[id]);
                if (id < 88u) seen[id] = true;
            }
        }
        CHECK(clears == 12u && unlocked == 20u);
        unlocked = 2u;
        CHECK(recomp_extra_costumes_next_stock(1u, 2u) == (ram[0x6e0f08u + 1u] > 2u ? 3u : 2u)); /* no added costumes */
        earn = false;
        added_open = UINT32_MAX;
        CHECK(call(0x11e410u, 5u, 0u, 0u) == 3u);

        /* Kasumi Story manual path (0xc6f28 / 0xc6f3f / 0xc6f50 / shared 0xc7010)
           and retail Default / Earn-unlock battle callers (Survival, Story, Time Attack):
           test both Earn mode (unlocked=2) and Unlock All (unlocked=20). */
        const unsigned kas_unlocks[2] = { 2u, 20u };
        for (unsigned ui = 0u; ui < 2u; ++ui) {
            unlocked = kas_unlocks[ui];
            call(0x11e410u, 5u, 0u, 0u);
            /* Clone lookup (5,2,0,0) from 0xc6f28 returns original stock id 8. */
            WORD(STACK) = 0x000c6f28u;
            CHECK(call(0x11e570u, 5u, 2u, 0u) == 8u);
            /* Shared return 0xc7010 preserves (5,3,0,0) -> original stock id 12
               and (5,1,0,0) -> original stock id 4 (costume 2 mirror fallback). */
            WORD(STACK) = 0x000c7010u;
            CHECK(call(0x11e570u, 5u, 3u, 0u) == 12u);
            CHECK(call(0x11e570u, 5u, 1u, 0u) == 4u);
            /* Survival, Time Attack, and Time Attack Tag Default mirror fallbacks
               (5,1,0,0) resolve original stock group 1 (id 4), not folded row 1. */
            WORD(STACK) = 0x000c6c17u;
            CHECK(call(0x11e570u, 5u, 1u, 0u) == 4u);
            WORD(STACK) = 0x000ca129u;
            CHECK(call(0x11e570u, 5u, 1u, 0u) == 4u);
            WORD(STACK) = 0x000c78d8u;
            CHECK(call(0x11e570u, 5u, 1u, 0u) == 4u);
            /* Earn-mode "costume about to unlock" callers resolve unfolded stock group 2 (id 8). */
            static const uint32_t unlock_rets[5] = {
                0x000c6fa5u, 0x000ca1b9u, 0x000ca217u, 0x000c7992u, 0x000c79fau,
            };
            for (unsigned r = 0u; r < 5u; ++r) {
                WORD(STACK) = unlock_rets[r];
                CHECK(call(0x11e570u, 5u, 2u, 0u) == 8u);
            }
            /* Start-button Tag Battle random stock picks resolve unfolded stock groups. */
            WORD(STACK) = 0x000c434au;
            CHECK(call(0x11e570u, 5u, 1u, 0u) == 4u);
            WORD(STACK) = 0x000c43ebu;
            CHECK(call(0x11e570u, 5u, 1u, 0u) == 4u);
            /* Mirror comparisons (0xc6f3f / 0xc6f50) use original stock groups:
               stock group 2 (ids 8..11) matches; stock group 3 (id 12) and extra 80 do not. */
            WORD(STACK) = 0x000c6f3fu;
            CHECK(call(0x11e490u, 5u, 8u, 0x90u) == 2u && ram[0x90] == 0u);
            WORD(STACK) = 0x000c6f50u;
            CHECK(call(0x11e490u, 5u, 10u, 0x90u) == 2u && ram[0x90] == 2u);
            WORD(STACK) = 0x000c6f50u;
            CHECK(call(0x11e490u, 5u, 12u, 0x90u) == 3u && ram[0x90] == 0u);
            WORD(STACK) = 0x000c6f50u;
            CHECK(call(0x11e490u, 5u, 80u, 0x90u) == 20u && ram[0x90] == 0u);
            /* Time Attack, Time Attack Tag, Start-Story theme and Start-Tag mirror
               position checks use original stock groups so folded C2 (id 4) does
               not falsely clash with C1 (id 0). */
            static const uint32_t stock_pos_rets[11] = {
                0x000ca0fcu, 0x000ca10eu, 0x000c7864u, 0x000c7876u, 0x000c78afu, 0x000c78c5u,
                0x000c40dbu, 0x000c4119u, 0x000c4159u, 0x000c43a1u, 0x000c43beu,
            };
            for (unsigned r = 0u; r < 11u; ++r) {
                WORD(STACK) = stock_pos_rets[r];
                CHECK(call(0x11e490u, 5u, 0u, 0x90u) == 0u && ram[0x90] == 0u);
                CHECK(call(0x11e490u, 5u, 4u, 0x90u) == 1u && ram[0x90] == 0u);
                CHECK(call(0x11e490u, 5u, 80u, 0x90u) == 20u && ram[0x90] == 0u);
            }
        }
        /* list_entries on folded Kasumi enumerates every unlocked outfit color
           once (at base hair 0, never duplicating stock hair 1..3 or extra
           00h1/00h2 ids 81/82), including folded recolors in Unlock All and
           omitting locked groups in Earn mode. */
        {
            RecompCostumeEntry kas_list[32];
            unlocked = 20u;
            const unsigned n_all = recomp_extra_costumes_list_entries(5u, 0u, kas_list, 32u);
            CHECK(n_all == 26u);
            unsigned stock_mask = 0u, extra_seen = 0u, bad_hair = 0u;
            for (unsigned i = 0u; i < n_all && i < 32u; ++i) {
                const uint8_t id = kas_list[i].raw_id;
                if (id < 80u) {
                    if ((id % 4u) != 0u) ++bad_hair;
                    else stock_mask |= 1u << (id / 4u);
                } else {
                    if (id == 81u || id == 82u) ++bad_hair;
                    ++extra_seen;
                }
            }
            CHECK(stock_mask == ((1u << 20u) - 1u) && extra_seen == 6u && bad_hair == 0u);
            unlocked = 2u;
            const unsigned n_earn = recomp_extra_costumes_list_entries(5u, 0u, kas_list, 32u);
            CHECK(n_earn == 8u);
            unsigned earn_stock_mask = 0u, earn_extra = 0u;
            for (unsigned i = 0u; i < n_earn && i < 32u; ++i) {
                const uint8_t id = kas_list[i].raw_id;
                if (id < 80u) earn_stock_mask |= 1u << (id / 4u);
                else ++earn_extra;
            }
            CHECK(earn_stock_mask == 0x3u && earn_extra == 6u);
        }
        /* Non-story / shared-return / ordinary select isolation (with unlocked=20): */
        unlocked = 20u;
        call(0x11e410u, 5u, 0u, 0u);
        /* Ordinary caller on 0x11e570 still delegates to sub_0011E570 (stub returns 80). */
        WORD(STACK) = 0x00123456u;
        CHECK(call(0x11e570u, 5u, 2u, 0u) == 80u);
        /* Shared return 0xc7010 with other char or other group still delegates. */
        WORD(STACK) = 0x000c7010u;
        CHECK(call(0x11e570u, 0u, 3u, 0u) == 80u);
        CHECK(call(0x11e570u, 5u, 4u, 0u) == 80u);
        /* Ordinary caller on 0x11e490 still returns folded row 1 col 4 for stock id 12. */
        WORD(STACK) = 0x00123456u;
        CHECK(call(0x11e490u, 5u, 12u, 0x90u) == 1u && ram[0x90] == 4u);
        /* Non-Kasumi char at 0xc6f3f / 0xc6f50 still uses folded row (Zack id 5 -> row 1 col 1). */
        WORD(STACK) = 0x000c6f3fu;
        CHECK(call(0x11e490u, 0u, 5u, 0x90u) == 1u && ram[0x90] == 1u);
        WORD(STACK) = 0x000c6f50u;
        CHECK(call(0x11e490u, 0u, 5u, 0x90u) == 1u && ram[0x90] == 1u);
        WORD(STACK) = 0u;
    }

    /* Team Battle (g_game_mode = 8, frontend mode 4) regression for Christie (char 20)
       with 2 base costumes initialized before extra_costumes install and 5 extra costume
       groups (including a 2-variant group on slot 04 to cover 7-slot team collision checks). */
    {
        enum {
            CRI_IDS = 0x16000u, CRI_WIDTHS = 0x16100u, CRI_PAIRS = 0x16200u, CRI_VALUES = 0x16300u
        };
        memset(ram + ORDER, 0xff, 15u);
        ram[0x00878392u] = 8u; /* g_game_mode = Team Battle */
        WORD(0x00df57b4u) = 4u; /* g_frontend_selected_mode = TEAM */
        christie_base_count = 2u;
        ram[0x6e0ee8u + 20u] = 2u;
        ram[0x6e0f08u + 20u] = 2u;
        WORD(0x6e0f28u + 20u * 4u) = CRI_IDS;
        WORD(0x6e0fa0u + 20u * 4u) = CRI_WIDTHS;
        WORD(0x693b54u + 20u * 8u) = CRI_PAIRS;
        WORD(0x6b2870u + 20u * 4u) = CRI_VALUES;
        for (unsigned i = 0u; i < 2u; ++i) {
            ram[CRI_IDS + i] = (uint8_t)i;
            ram[CRI_WIDTHS + i] = 1u;
            WORD(CRI_PAIRS + i * 4u) = (0x7f10u + 2u * i) | ((0x7f11u + 2u * i) << 16);
            ram[CRI_VALUES + i] = 110u;
        }
        mods = true;
        manifest_mods = false;
        christie_mods = false;
        christie_team_mods = true;
        recomp_extra_costumes_install();
        recomp_extra_costumes_set_online(false);
        CHECK(ram[0x6e0f08u + 20u] == 2u && ram[0x6e0ee8u + 20u] == 8u);
        /* Chained unlocked_groups_with_base for both teams must not hit extra-costumes:count. */
        for (unsigned side = 0u; side < 2u; ++side) {
            recomp_runtime.registers.esp = 0x2000u;
            WORD(0x2004u) = 20u;
            WORD(0x2008u) = side;
            recomp_extra_costumes_unlocked_groups_with_base(stub_christie_unlocked);
            CHECK(recomp_runtime.registers.eax == 7u);
        }
        /* Every group index 0..6 resolves to valid base/extra IDs, file pairs and battle values. */
        static const uint8_t expected_ids[8] = { 0u, 1u, 80u, 81u, 82u, 83u, 84u, 85u };
        static const uint8_t expected_widths[7] = { 1u, 1u, 1u, 1u, 1u, 1u, 2u };
        CHECK(memcmp(ram + WORD(0x6e0f28u + 20u * 4u), expected_ids, sizeof expected_ids) == 0);
        CHECK(memcmp(ram + WORD(0x6e0fa0u + 20u * 4u), expected_widths, sizeof expected_widths) == 0);
        for (unsigned i = 0u; i < sizeof expected_ids; ++i) {
            const uint8_t id = expected_ids[i];
            const uint32_t pair = WORD(WORD(0x693b54u + 20u * 8u) + id * 4u);
            if (id < 2u) CHECK((pair & 0xffffu) == 0x7f10u + 2u * id);
            else CHECK((pair & 0xffffu) >= 0x4000u);
            CHECK(ram[WORD(0x6b2870u + 20u * 4u) + id] == 110u);
        }
        /* Position lookup and file queue chaining work for base and extra Team Battle IDs. */
        CHECK(call(0x11e490u, 20u, 84u, 0x90u) == 6u && ram[0x90] == 0u);
        CHECK(call(0x11e490u, 20u, 85u, 0x90u) == 6u && ram[0x90] == 1u);
        uint8_t team_g = 0u, team_c = 0u;
        CHECK(recomp_extra_costume_resolve_stem(20u, "04_1", 2u, &team_g, &team_c) &&
              team_g == 6u && team_c == 1u);
        recomp_runtime.registers.esp = 0x2000u;
        WORD(0x2004u) = 0x7f10u;
        WORD(0x2008u) = BUFFER;
        WORD(0x200cu) = 0x94u;
        recomp_extra_costumes_start_read_with_fallback(stub_fallback_read);
        CHECK(recomp_runtime.registers.eax == 7u);
        const uint32_t extra_pair = WORD(WORD(0x693b54u + 20u * 8u) + 84u * 4u);
        memset(ram + BUFFER, 0xee, 2048u);
        CHECK(call(0xd6f60u, extra_pair & 0xffffu, BUFFER, 0x94u) == 3u &&
              memcmp(ram + BUFFER, "XPR0", 4u) == 0);
        /* 7-slot Team Battle roster collision check: team 0 slot 6 confirms Christie id 84;
           team 1 still has free variant id 85 in group 6, and matching rejects id 84 vs id 85. */
        memset(ram + 0x00df5898u, 0xff, 14u);
        memset(ram + 0x00855bf4u, 0xff, 14u);
        memset(ram + 0x0087d3b8u, 0, 14u);
        memset(ram + 0x00df56b0u, 0, 4u * 0x40u);
        ram[0x00df5898u + 6u] = 6u;
        ram[0x00855bf4u + 6u] = 20u;
        ram[0x0087d3b8u + 6u] = 84u;
        const uint32_t T2_STATE = 0x00df56b0u + 0x40u;
        ram[T2_STATE + 0u] = 6u;
        ram[T2_STATE + 0x12u] = 20u;
        ram[T2_STATE + 0x13u] = 84u;
        ram[T2_STATE + 0x14u] = 0u;
        ram[T2_STATE + 0x18u] = 1u;
        stub_pick_slot = 1u;
        recomp_runtime.registers.edi = T2_STATE;
        CHECK(call(0x121300u, 6u, 0u, 0u) == 0u);
        CHECK(call(0x1214b0u, T2_STATE, 0u, 0u) == 1u && ram[T2_STATE + 0x13u] == 85u);
        recomp_runtime.registers.esp = STACK;
        WORD(STACK + 4u) = 20u; WORD(STACK + 8u) = 84u; WORD(STACK + 12u) = 20u; WORD(STACK + 16u) = 85u;
        recomp_extra_costumes_lookup_manual(0xc5490u)();
        CHECK(recomp_runtime.registers.eax == 0u);
        ram[0x00df5898u + 5u] = 6u;
        ram[0x00855bf4u + 5u] = 20u;
        ram[0x0087d3b8u + 5u] = 85u;
        recomp_runtime.registers.edi = T2_STATE;
        CHECK(call(0x121300u, 6u, 0u, 0u) == 1u);
        memset(ram + 0x00df5898u, 0xff, 14u);
        memset(ram + 0x00855bf4u, 0xff, 14u);
        memset(ram + 0x0087d3b8u, 0, 14u);
        stub_pick_slot = 0u;
        christie_team_mods = false;
        ram[0x00878392u] = 0u;
        WORD(0x00df57b4u) = 0u;

        /* IDs past 127 and three-digit stems: 2 stock rows + 125 extra rows hit the
           127-row cap at slot 125; slots 100..124 carry a _1 color, so 150 pairs use IDs 80..229. */
        many_mods = true;
        ram[0x6e0ee8u + 20u] = 2u;
        ram[0x6e0f08u + 20u] = 2u;
        WORD(0x6e0f28u + 20u * 4u) = CRI_IDS;
        WORD(0x6e0fa0u + 20u * 4u) = CRI_WIDTHS;
        WORD(0x693b54u + 20u * 8u) = CRI_PAIRS;
        WORD(0x6b2870u + 20u * 4u) = CRI_VALUES;
        recomp_extra_costumes_install();
        recomp_extra_costumes_set_online(false);
        recomp_runtime.registers.esp = 0x2000u;
        WORD(0x2004u) = 20u;
        WORD(0x2008u) = 0u;
        recomp_extra_costumes_unlocked_groups_with_base(stub_christie_unlocked);
        CHECK((recomp_runtime.registers.eax & 0xffu) == 127u);
        CHECK(ram[0x6e0ee8u + 20u] == 152u);
        const char *stem128 = recomp_extra_costume_stem(20u, 128u);
        const char *stem180 = recomp_extra_costume_stem(20u, 180u);
        const char *stem229 = recomp_extra_costume_stem(20u, 229u);
        CHECK(stem128 != NULL && strcmp(stem128, "48") == 0);
        CHECK(stem180 != NULL && strcmp(stem180, "100") == 0);
        CHECK(stem229 != NULL && strcmp(stem229, "124_1") == 0);
        CHECK(recomp_extra_costume_stem(20u, 230u) == NULL);
        CHECK(recomp_extra_costume_resolve_stem(20u, "124_1", 2u, &team_g, &team_c) &&
              team_g == 126u && team_c == 1u);
        CHECK(call(0x11e490u, 20u, 229u, 0x90u) == 126u && ram[0x90] == 1u);
        CHECK(call(0x11e490u, 20u, 128u, 0x90u) == 50u && ram[0x90] == 0u);
        const uint32_t high_pair = WORD(WORD(0x693b54u + 20u * 8u) + 229u * 4u);
        CHECK((high_pair & 0xffffu) >= 0x4000u);
        memset(ram + BUFFER, 0xee, 2048u);
        CHECK(call(0xd6f60u, high_pair & 0xffffu, BUFFER, 0x94u) == 3u &&
              memcmp(ram + BUFFER, "XPR0", 4u) == 0);
        many_mods = false;
    }

    test_doa4_hairs();
    for (unsigned i = 0u; i < 5u; ++i) remove(test_paths[i]);
    if (!failures) puts("extra costumes passed");
    return failures != 0;
}
