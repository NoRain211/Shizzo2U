/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "big_xpr.h"
#include "kernel_abi.h"
#include "mod_loader.h"
#include "stop_report.h"

#include <stdio.h>
#include <string.h>

/* The game uses a fighter's .xpr where it was read. xpr_bank_load (0x28a080,
   cdecl bank, file) registers every vertex buffer and texture resource at
   file + header size + its data offset; a model object takes its vertex
   buffers from those in file order, and its indices from the header. So a
   data section kept elsewhere needs only the resources' data offsets moved by
   the distance between the two. Each file in use owns one fixed block of
   the memory above the game's 64 MB, until its slot is read again.
   shortcut: the table of blocks is not part of a rollback snapshot, so a
   rewind across a model load keeps the newer table; track it there before
   allowing oversized models online. */
enum {
    BANK_LOAD = 0x0028a080u,
    SLOT_BYTES = RECOMP_BIG_XPR_SLOT_BYTES,
    MAX_LOADED = RECOMP_BIG_XPR_MAX_LOADED,
    BLOCK_BYTES = RECOMP_BIG_XPR_MAX_DATA,
};

extern void sub_0028A080(void);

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

/* One oversized file in use: where its slot is, its sizes, and one data offset
   as the game left it after registering. A fresh read of the slot changes the
   sizes or, with the same header size, puts that offset back.
   Entry i owns block i. */
static struct { uint32_t file, total, header, check, value; } loaded[MAX_LOADED];

void recomp_big_xpr_reset(void)
{
    memset(loaded, 0, sizeof loaded);
}

static int place_data(uint32_t file)
{
    unsigned free_entry = MAX_LOADED;
    for (unsigned i = 0u; i < MAX_LOADED; ++i) {
        const bool in_use = loaded[i].file != 0u && *recomp_memory_u32(loaded[i].file + 4u) == loaded[i].total &&
            *recomp_memory_u32(loaded[i].file + 8u) == loaded[i].header &&
            *recomp_memory_u32(loaded[i].check) == loaded[i].value;
        if (in_use && loaded[i].file == file) return (int)i; /* loaded again, not read again */
        if (in_use) continue;
        loaded[i].file = 0u; /* its slot was read again or reused */
        if (free_entry == MAX_LOADED) free_entry = i;
    }
    const uint32_t total = *recomp_memory_u32(file + 4u), header_size = *recomp_memory_u32(file + 8u);
    if (*recomp_memory_u32(file) != 0x30525058u || total <= SLOT_BYTES) return -1;
    if (header_size < 20u || header_size > SLOT_BYTES) return -1;
    /* The game's own larger bundles load through here whole; only a mod's file is short. */
    uint8_t *header = recomp_memory(file, header_size);
    const uint32_t data_size = total - header_size;
    if (free_entry == MAX_LOADED || data_size > BLOCK_BYTES) {
        if (recomp_mod_xpr_data(header, header_size, total, NULL) == 0) return -1;
        recomp_stop(2, free_entry == MAX_LOADED ? "big-xpr:slots" : "big-xpr:memory:%u-bytes", data_size);
    }
    const uint32_t block = RECOMP_XBOX_CACHED_ALIAS + XBOX_MOD_RAM_BASE + free_entry * BLOCK_BYTES;
    const int status = recomp_mod_xpr_data(header, header_size, total, recomp_memory(block, data_size));
    if (status == 0) return -1;
    if (status < 0) recomp_stop(2, "big-xpr:data");
    uint32_t first = 0u;
    if (turn_offsets(header, header_size, block - (file + header_size), &first) == 0u) return -1;
    loaded[free_entry].file = file;
    loaded[free_entry].total = total;
    loaded[free_entry].header = header_size;
    loaded[free_entry].check = file + first;
    loaded[free_entry].value = *recomp_memory_u32(file + first);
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

RecompFunction recomp_big_xpr_lookup_manual(uint32_t guest_address)
{
    return guest_address == BANK_LOAD ? bank_load : NULL;
}
