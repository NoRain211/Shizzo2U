/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "big_xpr.h"
#include "kernel_abi.h"
#include "mod_loader.h"
#include "stop_report.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The game uses a fighter's .xpr where it was read. xpr_bank_load (0x28a080,
   cdecl bank, file) registers every vertex buffer and texture resource at
   file + header size + its data offset; a model object takes its vertex
   buffers from those in file order, and its indices from the header. So a
   data section kept elsewhere needs only the resources' data offsets moved by
   the distance between the two. Each file in use owns one fixed block of
   the memory above the game's 64 MB, until its slot is read again.
   A rewind puts back the table of blocks and, for any block that no longer
   holds the model it names, its data section, so a rollback across a model
   load replays onto the same bytes; frames that load no model do no I/O. */
enum {
    BANK_LOAD = 0x0028a080u,
    BANK_FIXUP_MODELS = 0x00289e90u,
    SLOT_BYTES = RECOMP_BIG_XPR_SLOT_BYTES,
    MAX_LOADED = RECOMP_BIG_XPR_MAX_LOADED,
    BLOCK_BYTES = RECOMP_BIG_XPR_MAX_DATA,
};

extern void sub_0028A080(void);
extern void sub_00289E90(void);

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

/* Adds delta to every resource's data offset in the header. Returns how many
   it changed, and where the first one is. */
static uint32_t turn_offsets(uint8_t *header, uint32_t header_size, uint32_t delta, uint32_t *first)
{
    /* Resource record sizes by type; user data (bit 31) carries its own. */
    static const uint8_t record_bytes[8] = {12u, 12u, 20u, 12u, 20u, 20u, 0u, 0u};
    uint32_t turned = 0u;
    for (uint32_t p = 12u; p <= header_size - 8u;) {
        const uint32_t common = get32(header + p);
        if (common == 0xffffffffu) break;
        if ((common & 0x80000000u) != 0u) {
            const uint32_t size = get32(header + p + 4u);
            if (size > header_size - p - 8u) break;
            p += 8u + size;
            continue;
        }
        const uint32_t bytes = record_bytes[(common >> 16) & 7u];
        if (bytes == 0u || bytes > header_size - p) break;
        put32(header + p + 4u, get32(header + p + 4u) + delta);
        if (turned++ == 0u) *first = p + 4u;
        p += bytes;
    }
    return turned;
}

/* One oversized file in use: where its slot is, its sizes, one data offset as
   the game left it after registering, and the mod file it came from. A fresh
   read of the slot changes the sizes or, with the same header size, puts that
   offset back. Entry i owns block i. */
typedef struct Loaded {
    uint32_t file, total, header, check, value;
    int xpr; /* its registry entry in mod_loader.c, which names the file */
} Loaded;

/* Keep one copy per distinct resident block state, only if a frame saves it.
   Unchanged saves share the same Payload; in-place writes (such as skinned
   strand vertices) allocate a new Payload on save and are reverted on restore. */
typedef struct Payload {
    unsigned refs;
    uint8_t bytes[];
} Payload;

typedef struct Saved {
    Loaded slots[MAX_LOADED];
    Payload *payloads[MAX_LOADED];
} Saved;

static Loaded loaded[MAX_LOADED];
static Payload *resident[MAX_LOADED];

static void release(Payload **payload)
{
    if (*payload != NULL && --(*payload)->refs == 0u) free(*payload);
    *payload = NULL;
}

void recomp_big_xpr_reset(void)
{
    memset(loaded, 0, sizeof loaded);
    for (unsigned i = 0u; i < MAX_LOADED; ++i) release(&resident[i]);
}

static uint32_t block_at(unsigned entry)
{
    return RECOMP_XBOX_CACHED_ALIAS + XBOX_MOD_RAM_BASE + entry * BLOCK_BYTES;
}

static int place_data(uint32_t file)
{
    /* The file the read into this slot named. Two mod files can share these
       header bytes, so the slot alone cannot say which model it holds. */
    const int noted = recomp_mod_xpr_noted(file);
    unsigned free_entry = MAX_LOADED;
    for (unsigned i = 0u; i < MAX_LOADED; ++i) {
        const bool in_use = loaded[i].file != 0u && *recomp_memory_u32(loaded[i].file + 4u) == loaded[i].total &&
            *recomp_memory_u32(loaded[i].file + 8u) == loaded[i].header &&
            *recomp_memory_u32(loaded[i].check) == loaded[i].value;
        if (in_use && loaded[i].file == file) {
            /* Loaded again, not read again: its block still holds this model.
               A read of another file with the same header leaves the slot
               looking the same, so only a note that names another file says
               the block is stale; then keep the block and read it again. */
            if (noted < 0 || noted == loaded[i].xpr) return (int)i;
            loaded[i] = (Loaded){0};
            release(&resident[i]);
            free_entry = i;
            break;
        }
        if (in_use) continue;
        loaded[i] = (Loaded){0}; /* its slot was read again or reused */
        release(&resident[i]);
        if (free_entry == MAX_LOADED) free_entry = i;
    }
    const uint32_t total = *recomp_memory_u32(file + 4u), header_size = *recomp_memory_u32(file + 8u);
    if (*recomp_memory_u32(file) != 0x30525058u || total <= SLOT_BYTES) return -1;
    if (header_size < 20u || header_size > SLOT_BYTES) return -1;
    /* The game's own larger bundles load through here whole; only a mod's file is short. */
    uint8_t *header = recomp_memory(file, header_size);
    const uint32_t data_size = total - header_size;
    if (free_entry == MAX_LOADED || data_size > BLOCK_BYTES) {
        if (recomp_mod_xpr_data(file, header, header_size, total, NULL, NULL) == 0) return -1;
        recomp_stop(2, free_entry == MAX_LOADED ? "big-xpr:slots" : "big-xpr:memory:%u-bytes", data_size);
    }
    const uint32_t block = block_at(free_entry);
    int xpr = -1;
    const int status = recomp_mod_xpr_data(file, header, header_size, total, recomp_memory(block, data_size), &xpr);
    if (status == 0) return -1;
    if (status < 0) recomp_stop(2, "big-xpr:data");
    uint32_t first = 0u;
    if (turn_offsets(header, header_size, block - (file + header_size), &first) == 0u) return -1;
    loaded[free_entry] = (Loaded){file, total, header_size, file + first, *recomp_memory_u32(file + first), xpr};
    fprintf(stderr, "recomp mods: model at %08x keeps %u data bytes at %08x\n", file, data_size, block);
    return (int)free_entry;
}

static void bank_load(void)
{
    const uint32_t file = *recomp_memory_u32(recomp_runtime.registers.esp + 8u);
    const int slot = place_data(file);
    sub_0028A080();
    /* Registering the resources adds their base to each data offset, so the
       slot holds the model while the registered value stays. */
    if (slot >= 0) loaded[slot].value = *recomp_memory_u32(loaded[slot].check);
}

/* xpr_bank_fixup_models writes one OBJ pointer per MDL object into the bank's
   fixed table (0x289ec8: MOV [EDI], ECX), whose capacity is at +0x38. Fighter
   slots share one u32[4][128] table at 0xeb34a0, so a model over that count
   would spill into the next fighter slot. Stop before the write loop. */
static void bank_fixup_models(void)
{
    const uint32_t bank = recomp_runtime.registers.eax;
    const uint32_t mdl = *recomp_memory_u32(bank + 0x24u);
    const uint32_t count = *recomp_memory_u32(mdl + 4u);
    const uint32_t capacity = *recomp_memory_u32(bank + 0x38u);
    if (capacity != 0u && count > capacity)
        recomp_stop(2, "big-xpr:objects:%u/%u", count, capacity);
    sub_00289E90();
}

size_t recomp_big_xpr_state_size(void)
{
    return sizeof(Saved) + recomp_mod_xpr_notes_state_size();
}

void recomp_big_xpr_state_save(void *state)
{
    Saved *out = state;
    memcpy(out->slots, loaded, sizeof loaded);
    for (unsigned i = 0u; i < MAX_LOADED; ++i) {
        if (loaded[i].file != 0u) {
            const uint32_t size = loaded[i].total - loaded[i].header;
            const uint8_t *live = recomp_memory(block_at(i), size);
            if (resident[i] == NULL || memcmp(resident[i]->bytes, live, size) != 0) {
                release(&resident[i]);
                Payload *payload = malloc(sizeof *payload + size);
                /* No memory: this save has no copy, so recomp_big_xpr_state_restorable refuses it. */
                if (payload != NULL) {
                    payload->refs = 1u;
                    memcpy(payload->bytes, live, size);
                }
                resident[i] = payload;
            }
        }
        out->payloads[i] = resident[i];
        if (resident[i] != NULL) ++resident[i]->refs;
    }
    recomp_mod_xpr_notes_state_save(out + 1);
}

void recomp_big_xpr_state_release(void *state)
{
    Saved *saved = state;
    for (unsigned i = 0u; i < MAX_LOADED; ++i) release(&saved->payloads[i]);
}

bool recomp_big_xpr_state_restorable(const void *state, size_t size)
{
    const Saved *saved = state;
    (void)size;
    for (unsigned i = 0u; i < MAX_LOADED; ++i)
        if (saved->slots[i].file != 0u && saved->payloads[i] == NULL) return false;
    return true;
}

bool recomp_big_xpr_state_equal(const void *left, const void *right, size_t size)
{
    const Saved *a = left, *b = right;
    if (size != recomp_big_xpr_state_size() || memcmp(a->slots, b->slots, sizeof loaded) != 0 ||
        memcmp(a + 1, b + 1, size - sizeof *a) != 0) return false;
    /* A replay can load identical bytes into a different allocation. */
    for (unsigned i = 0u; i < MAX_LOADED; ++i) {
        if (a->payloads[i] == b->payloads[i]) continue;
        if (a->payloads[i] == NULL || b->payloads[i] == NULL) return false;
        if (memcmp(a->payloads[i]->bytes, b->payloads[i]->bytes,
            a->slots[i].total - a->slots[i].header) != 0) return false;
    }
    return true;
}

void recomp_big_xpr_state_restore(const void *state)
{
    const Saved *saved = state;
    for (unsigned i = 0u; i < MAX_LOADED; ++i) {
        Payload *want = saved->payloads[i];
        if (want == NULL) {
            release(&resident[i]);
            continue;
        }
        const uint32_t size = saved->slots[i].total - saved->slots[i].header;
        uint8_t *live = recomp_memory(block_at(i), size);
        if (want == resident[i]) {
            if (memcmp(live, want->bytes, size) != 0) memcpy(live, want->bytes, size);
            continue;
        }
        release(&resident[i]);
        memcpy(live, want->bytes, size);
        ++want->refs;
        resident[i] = want;
    }
    memcpy(loaded, saved->slots, sizeof loaded);
    recomp_mod_xpr_notes_state_restore(saved + 1);
}

RecompFunction recomp_big_xpr_lookup_manual(uint32_t guest_address)
{
    if (guest_address == BANK_LOAD) return bank_load;
    if (guest_address == BANK_FIXUP_MODELS) return bank_fixup_models;
    return NULL;
}
