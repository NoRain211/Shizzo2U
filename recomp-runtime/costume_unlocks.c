/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "costume_unlocks.h"
#include "atomic_file.h"
#include "extra_costumes.h"
#include "kernel_abi.h"

#include <errno.h>
#include <string.h>

/* The results screen (0xd89f0) calls profile_award_fight_unlocks(1) once for
   each finished ladder; every other caller passes 0. The game's own award then
   asks for minimum match settings, rising with the count, and gives nothing
   once a fighter has every stock costume. Here any clear counts. Survival's
   award, all stock costumes at once, stays the game's. */
enum {
    GAME_DATA = 0x0087cfa8u, COSTUMES = 0x2ed8u, CHARACTER_SLOT = 0x006959c0u,
    BATTLE_MODE = 0x0087cfa0u, STORY = 3u, TIME_ATTACK = 4u, TAG_MATCH = 0x0087d49du,
    STORY_CHARACTER = 0x008a3829u,
    SIDE0_HUMAN = 0x0087cfb0u, SIDE_CHARACTER = 0x0087ae31u, SIDE_STRIDE = 0x94u,
    /* Notices the results screen shows next: a type and a character each. */
    NOTICES = 0x008a61b0u, NOTICE_COUNT = 0x008a61c0u, NOTICE_MAX = 8u, NOTICE_COSTUME = 0u,
    CHARACTERS = 25u, CHRISTIE = 20u, PROFILE_BYTES = 30u, FILE_VERSION = 1u,
};

extern void sub_00023BE0(void); /* the active profile's name */
extern void sub_000DC090(void); /* profile_award_next_costume(character) */

typedef struct {
    uint32_t version;
    uint8_t open[CHARACTERS];       /* added lines opened */
    uint8_t added_next[CHARACTERS]; /* whose turn: 0 stock, 1 added */
    uint8_t reserved[2];
} Progress;
_Static_assert(sizeof(Progress) == 56, "costume progress file size");

static Progress progress;
static char path[2048], loaded_root[1900];
static uint8_t loaded_profile[PROFILE_BYTES];
static bool loaded, writable, earn;
static RecompChristieAddedOpen christie_hook;

static bool read_active_profile(uint8_t out[PROFILE_BYTES])
{
    memset(out, 0, PROFILE_BYTES);
    if (*recomp_memory_u32(GAME_DATA) == 0u) return false;
    const RecompRegisters saved = recomp_runtime.registers;
    const uint32_t name = kernel_call_lifted(sub_00023BE0, NULL, 0u);
    recomp_runtime.registers = saved;
    if (name == 0u) return false;
    memcpy(out, recomp_memory(name, PROFILE_BYTES), PROFILE_BYTES);
    for (unsigned i = 0u; i < PROFILE_BYTES; ++i)
        if (out[i] != 0u) return true;
    return false;
}

static bool valid(void)
{
    if (progress.version != FILE_VERSION) return false;
    for (unsigned c = 0u; c < CHARACTERS; ++c)
        if (progress.open[c] > RECOMP_EXTRA_COSTUME_SLOTS || progress.added_next[c] > 1u) return false;
    return true;
}

static void load(void)
{
    writable = true;
    errno = 0;
    FILE *in = fopen(path, "rb");
    if (in == NULL) {
        if (errno == ENOENT) return;
        writable = false;
        fprintf(stderr, "recomp costume unlocks: could not open %s (%s); keeping it untouched\n", path, strerror(errno));
        return;
    }
    const bool whole = fread(&progress, sizeof progress, 1u, in) == 1u && fgetc(in) == EOF;
    const bool failed = ferror(in) != 0;
    fclose(in);
    if (!failed && whole && valid()) return;
    writable = !failed;
    memset(&progress, 0, sizeof progress);
    progress.version = FILE_VERSION;
    fprintf(stderr, "recomp costume unlocks: %s %s\n", path, failed ? "could not be read; keeping it untouched"
        : "is damaged; added costumes start locked");
}

/* Follows the active profile. Without one, progress lasts until a profile
   loads or the game closes, as the stock costumes' does. */
static void sync_profile(void)
{
    uint8_t profile[PROFILE_BYTES];
    const bool has_profile = read_active_profile(profile);
    const char *root = recomp_disc_root_path != NULL ? recomp_disc_root_path : "";
    if (loaded && memcmp(profile, loaded_profile, sizeof profile) == 0 &&
        strncmp(root, loaded_root, sizeof loaded_root - 1u) == 0) return;
    loaded = true;
    memcpy(loaded_profile, profile, sizeof profile);
    snprintf(loaded_root, sizeof loaded_root, "%s", root);
    memset(&progress, 0, sizeof progress);
    progress.version = FILE_VERSION;
    writable = false;
    if (!has_profile || root[0] == '\0') return;
    uint64_t hash = UINT64_C(14695981039346656037);
    for (unsigned i = 0u; i < PROFILE_BYTES; ++i) hash = (hash ^ profile[i]) * UINT64_C(1099511628211);
    const int n = snprintf(path, sizeof path, "%s/.recomp-storage/costume-unlocks-v1-%016llx", root,
        (unsigned long long)hash);
    if (n > 0 && n < (int)sizeof path) load();
}

static void save(void)
{
    if (!writable) return;
    char temporary[sizeof path + 48u];
    FILE *out = recomp_atomic_open(path, temporary, sizeof temporary);
    if (out == NULL || !recomp_atomic_commit(out, temporary, path, fwrite(&progress, sizeof progress, 1u, out) == 1u))
        fprintf(stderr, "recomp costume unlocks: could not save %s\n", path);
}

void recomp_costume_unlocks_reset(void)
{
    loaded = writable = false;
    memset(&progress, 0, sizeof progress);
}

void recomp_costume_unlocks_set_earn(bool on) { earn = on; }
bool recomp_costume_unlocks_earn(void) { return earn; }
void recomp_costume_unlocks_set_christie_hook(RecompChristieAddedOpen hook) { christie_hook = hook; }

unsigned recomp_costume_unlocks_added_open(unsigned character, unsigned total)
{
    if (!earn || total == 0u || character >= CHARACTERS) return total;
    unsigned open;
    if (character == CHRISTIE) {
        if (christie_hook == NULL) return total;
        open = christie_hook(total);
    } else {
        sync_profile();
        open = progress.open[character];
    }
    return open < total ? open : total;
}

static void push_notice(uint8_t character)
{
    uint32_t *count = recomp_memory_u32(NOTICE_COUNT);
    if (*count >= NOTICE_MAX) return;
    uint8_t *notice = recomp_memory(NOTICES + *count * 2u, 2u);
    notice[0] = NOTICE_COSTUME;
    notice[1] = character;
    ++*count;
}

void recomp_costume_unlocks_award(RecompFunction base)
{
    const uint8_t mode = *recomp_memory(BATTLE_MODE, 1u);
    const bool story = mode == STORY, time_attack = mode == TIME_ATTACK && *recomp_memory(TAG_MATCH, 1u) == 0u;
    const uint32_t data = *recomp_memory_u32(GAME_DATA);
    if (!earn || (kernel_arg(1u) & 0xffu) != 1u || (!story && !time_attack) || data == 0u) {
        base();
        return;
    }
    const uint32_t side = ~(uint32_t)*recomp_memory(SIDE0_HUMAN, 1u) & 1u;
    const uint8_t character = *recomp_memory(story ? STORY_CHARACTER : SIDE_CHARACTER + side * SIDE_STRIDE, 1u);
    if (character >= CHARACTERS || character == CHRISTIE) {
        base();
        return;
    }
    sync_profile();
    const uint8_t slot = *recomp_memory(CHARACTER_SLOT + character, 1u);
    uint8_t *stock = recomp_memory(data + COSTUMES + slot, 1u);
    const unsigned next_stock = recomp_extra_costumes_next_stock(character, *stock);
    const bool stock_left = next_stock > *stock;
    const bool added_left = progress.open[character] < recomp_extra_costumes_added_lines(character);
    if (stock_left && (!added_left || progress.added_next[character] == 0u)) {
        const uint32_t argument = character;
        kernel_call_lifted(sub_000DC090, &argument, 1u); /* adds one, with its notice */
        *stock = (uint8_t)next_stock;
        progress.added_next[character] = 1u;
        save();
    } else if (added_left) {
        ++progress.open[character];
        progress.added_next[character] = 0u;
        push_notice(character);
        save();
    }
    kernel_return_caller_cleanup(0u);
}
