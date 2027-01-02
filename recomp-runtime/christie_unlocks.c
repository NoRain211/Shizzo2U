/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "christie_unlocks.h"
#include "atomic_file.h"
#include "christie_internal.h"
#include "costume_unlocks.h"
#include "extra_costumes.h"

#include <errno.h>

extern void sub_0006A3E0(void); /* message text (id, language or 0xff) */
extern void sub_000A0920(void); /* shows a message box */
extern void sub_000DBE10(void);
extern void sub_002B8FCB(void); /* swprintf */

enum {
    STARTING_COSTUMES = 2u, FILE_VERSION = 1u,
    /* unlock_notice_draw(index), cdecl: AL is 0 past the last notice. It names
       a fighter through 0x6959c0, where hers is another fighter's index. */
    NOTICE_DRAW = 0x000dbe10u,
    NOTICES = 0x008a61b0u, NOTICE_COUNT = 0x008a61c0u, NOTICE_MAX = 8u, NOTICE_COSTUME = 0u,
    COSTUME_MESSAGE = 0x45u, BUTTON_MESSAGE = 0x16cu, BUTTON_FORMAT = 0x0043e2e8u,
    MESSAGE_BYTES = 0x200u, BUTTON_BYTES = 0x100u, /* as the game's own buffers */
};

typedef struct {
    uint32_t version;
    uint8_t stock;      /* DOA3 costumes earned past the first two */
    uint8_t added;      /* added lines opened */
    uint8_t added_next; /* whose turn: 0 DOA3, 1 added */
    uint8_t reserved;
} Progress;
_Static_assert(sizeof(Progress) == 8, "christie unlock file size");

static Progress progress;
static char path[2048], loaded_root[1900];
static uint8_t loaded_profile[30];
static bool loaded, writable, online;
static uint32_t notice_text;

static void start_over(void)
{
    memset(&progress, 0, sizeof progress);
    progress.version = FILE_VERSION;
}

static bool valid(void)
{
    return progress.version == FILE_VERSION && progress.stock <= MAX_COSTUMES - STARTING_COSTUMES &&
        progress.added <= RECOMP_EXTRA_COSTUME_SLOTS && progress.added_next <= 1u && progress.reserved == 0u;
}

static void load(void)
{
    errno = 0;
    FILE *in = fopen(path, "rb");
    if (in == NULL) {
        writable = errno == ENOENT;
        if (!writable)
            fprintf(stderr, "recomp christie: could not open costume unlocks (%s); keeping file untouched\n",
                strerror(errno));
        return;
    }
    const bool whole = fread(&progress, sizeof progress, 1u, in) == 1u && fgetc(in) == EOF;
    writable = ferror(in) == 0;
    fclose(in);
    if (writable && whole && valid()) return;
    start_over();
    fprintf(stderr, "recomp christie: %s\n", writable ? "ignoring damaged costume unlocks"
        : "could not read costume unlocks; keeping file untouched");
}

/* Without a profile, progress lasts until one loads or the game closes. */
static void sync_profile(void)
{
    uint8_t profile[30];
    const bool has_profile = christie_active_profile(profile);
    const char *root = recomp_disc_root_path != NULL ? recomp_disc_root_path : "";
    if (loaded && memcmp(profile, loaded_profile, sizeof profile) == 0 &&
        strncmp(root, loaded_root, sizeof loaded_root - 1u) == 0) return;
    loaded = true;
    memcpy(loaded_profile, profile, sizeof profile);
    snprintf(loaded_root, sizeof loaded_root, "%s", root);
    start_over();
    writable = false;
    if (!has_profile || root[0] == '\0') return;
    const int n = snprintf(path, sizeof path, "%s/.recomp-storage/christie-unlocks-v1-%016llx", root,
        (unsigned long long)christie_profile_hash(profile));
    if (n > 0 && n < (int)sizeof path) load();
}

static void save(void)
{
    if (!writable) return;
    char temporary[sizeof path + 48u];
    FILE *out = recomp_atomic_open(path, temporary, sizeof temporary);
    if (out == NULL || !recomp_atomic_commit(out, temporary, path, fwrite(&progress, sizeof progress, 1u, out) == 1u))
        fprintf(stderr, "recomp christie: could not save costume unlocks\n");
}

static unsigned added_open(unsigned total)
{
    sync_profile();
    return progress.added < total ? progress.added : total;
}

void christie_unlocks_init(void)
{
    loaded = writable = false;
    start_over();
    notice_text = recomp_runner_alloc(MESSAGE_BYTES + BUTTON_BYTES, 4u);
    recomp_costume_unlocks_set_christie_hook(added_open);
}

void recomp_christie_unlocks_set_online(bool on) { online = on; }

unsigned christie_unlocks_stock_open(unsigned total)
{
    if (online || !recomp_costume_unlocks_earn()) return total;
    sync_profile();
    const unsigned open = STARTING_COSTUMES + progress.stock;
    return open < total ? open : total;
}

void christie_unlocks_clear(void)
{
    if (online || !recomp_costume_unlocks_earn()) return;
    sync_profile();
    const unsigned stock = STARTING_COSTUMES + progress.stock;
    const unsigned next_stock = recomp_extra_costumes_next_stock(CHRISTIE, stock);
    const bool stock_left = next_stock > stock && next_stock <= christie.costumes;
    const bool added_left = progress.added < recomp_extra_costumes_added_lines(CHRISTIE);
    if (!stock_left && !added_left) return;
    if (stock_left && (!added_left || progress.added_next == 0u)) {
        progress.stock = (uint8_t)(next_stock - STARTING_COSTUMES);
        progress.added_next = 1u;
    } else {
        ++progress.added;
        progress.added_next = 0u;
    }
    save();
    uint32_t *count = recomp_memory_u32(NOTICE_COUNT);
    if (*count >= NOTICE_MAX) return;
    uint8_t *notice = recomp_memory(NOTICES + *count * 2u, 2u);
    notice[0] = NOTICE_COSTUME;
    notice[1] = CHRISTIE;
    ++*count;
}

static uint32_t message(uint32_t id)
{
    const uint32_t args[2] = {id, 0xffu};
    return kernel_call_lifted(sub_0006A3E0, args, 2u);
}

static void notice_draw(void)
{
    const uint32_t index = kernel_arg(1u) & 0xffu;
    const uint8_t *notice = index < NOTICE_MAX && index < *recomp_memory_u32(NOTICE_COUNT)
        ? recomp_memory(NOTICES + index * 2u, 2u) : NULL;
    if (notice == NULL || notice[0] != NOTICE_COSTUME || notice[1] != CHRISTIE || notice_text == 0u) {
        sub_000DBE10();
        return;
    }
    const uint32_t button_text = notice_text + MESSAGE_BYTES;
    const uint32_t text[3] = {notice_text, message(COSTUME_MESSAGE), CHRISTIE_NAME};
    kernel_call_lifted(sub_002B8FCB, text, 3u);
    const uint32_t button[3] = {button_text, BUTTON_FORMAT, message(BUTTON_MESSAGE)};
    kernel_call_lifted(sub_002B8FCB, button, 3u);
    const uint32_t show[6] = {1u, 0xbu, notice_text, button_text, 0u, 0u};
    kernel_call_lifted(sub_000A0920, show, 6u);
    kernel_return_caller_cleanup(1u);
}

RecompFunction christie_lookup_unlocks(uint32_t guest_address)
{
    return guest_address == NOTICE_DRAW ? notice_draw : NULL;
}
