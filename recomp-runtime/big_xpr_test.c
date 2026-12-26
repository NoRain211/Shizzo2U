/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "big_xpr.h"
#include "kernel_abi.h"
#include "mod_loader.h"
#include "stop_report.h"
#include "xbox_memory_layout.h"

#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Synthetic oversized models in two slots: a vertex buffer, user data, a
   texture, and a data section the stub mod loader supplies. */
enum {
    STACK = 0x00100000u,
    FILE_AT = 0x80200000u,
    FILE2_AT = 0x80600000u,
    BLOCK_AT = RECOMP_XBOX_CACHED_ALIAS + XBOX_MOD_RAM_BASE,
    BLOCK2_AT = BLOCK_AT + RECOMP_BIG_XPR_MAX_DATA,
    HEADER = 0x100u,
    TOTAL = 0x00300000u,
    BANK = 0x00100020u,
    MDL = 0x00100180u,
    REGISTERED = 0x1000u,    /* what registering adds to each data offset */
    VERTICES = 12u,          /* resource records */
    USER = 12u + 12u,
    TEXTURE = 12u + 12u + 8u + 0x20u,
};

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

RecompRuntime recomp_runtime;
uint8_t *recomp_fast_ram;
static uint8_t stack[0x400], slots[2][HEADER], blocks[RECOMP_BIG_XPR_MAX_LOADED][TOTAL];
static uint8_t model_bytes[] = {0x5a, 0xa5};
static unsigned opened, reads, lookups, fixups, block_accesses;
static bool mod_has_file = true;
static jmp_buf stop_jump;
static bool stop_called;
static char stop_text[128];
/* Which registered model the next load names, as the read that filled the
   slot would: two mod files can carry one header. */
static int next_model;

static void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4u); }
static uint32_t get32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4u); return v; }

uint8_t *recomp_memory(uint32_t address, size_t width)
{
    static const uint32_t slot_at[2] = {FILE_AT, FILE2_AT};
    if (address >= STACK && address + width <= STACK + sizeof stack) return &stack[address - STACK];
    for (unsigned i = 0u; i < 2u; ++i) {
        if (address >= slot_at[i] && address + width <= slot_at[i] + HEADER) return &slots[i][address - slot_at[i]];
    }
    for (unsigned i = 0u; i < RECOMP_BIG_XPR_MAX_LOADED; ++i) {
        const uint32_t base = BLOCK_AT + i * RECOMP_BIG_XPR_MAX_DATA;
        if (address >= base && address + width <= base + sizeof blocks[i]) {
            ++block_accesses;
            return &blocks[i][address - base];
        }
    }
    fprintf(stderr, "unexpected guest access %08x\n", address);
    ++failures;
    static uint8_t spare[8];
    return spare;
}
uint32_t *recomp_memory_u32_checked(uint32_t address) { return (uint32_t *)(void *)recomp_memory(address, 4u); }
/* The game's bank load registers each resource, adding its base to the data offset. */
void sub_0028A080(void)
{
    uint8_t *slot = recomp_memory(get32(stack + 8u), HEADER);
    put32(slot + VERTICES + 4u, get32(slot + VERTICES + 4u) + REGISTERED);
    put32(slot + TEXTURE + 4u, get32(slot + TEXTURE + 4u) + REGISTERED);
    ++opened;
}
void sub_00289E90(void) { ++fixups; }
void recomp_stop(int code, const char *format, ...)
{
    va_list args;
    stop_called = true;
    va_start(args, format);
    vsnprintf(stop_text, sizeof stop_text, format, args);
    va_end(args);
    fprintf(stderr, "stop %s\n", stop_text);
    longjmp(stop_jump, code ? code : 1);
}
int recomp_mod_xpr_data(uint32_t file, const uint8_t *header, uint32_t header_size, uint32_t total_size,
    uint8_t *data, int *index)
{
    ++lookups;
    CHECK((file == FILE_AT || file == FILE2_AT) && header_size == get32(header + 8u) && total_size == TOTAL);
    CHECK(header == (file == FILE_AT ? slots[0] : slots[1]));
    if (index != NULL) *index = next_model;
    if (!mod_has_file) return 0;
    if (data == NULL) return 1;
    if (header_size == HEADER) CHECK(get32(header + TEXTURE + 4u) == 0x40u); /* still the file's own bytes */
    memset(data, model_bytes[next_model], total_size - header_size);
    ++reads;
    return 1;
}
/* The read into each slot names its file (kernel_file.c); -1 when none did. */
static int noted_model[2] = {-1, -1};
int recomp_mod_xpr_noted(uint32_t address)
{
    CHECK(address == FILE_AT || address == FILE2_AT);
    return noted_model[address == FILE_AT ? 0 : 1];
}
size_t recomp_mod_xpr_notes_state_size(void) { return sizeof noted_model; }
void recomp_mod_xpr_notes_state_save(void *state) { memcpy(state, noted_model, sizeof noted_model); }
void recomp_mod_xpr_notes_state_restore(const void *state) { memcpy(noted_model, state, sizeof noted_model); }

static void fill_slot(unsigned i, uint32_t total)
{
    uint8_t *slot = slots[i];
    memset(slot, 0, HEADER);
    memcpy(slot, "XPR0", 4u);
    put32(slot + 4u, total);
    put32(slot + 8u, HEADER);
    put32(slot + VERTICES, 0x00000001u);       /* a vertex buffer */
    put32(slot + VERTICES + 4u, 0x10u);        /* its offset in the data section */
    put32(slot + USER, 0x80000000u);           /* user data keeps its own bytes */
    put32(slot + USER + 4u, 0x20u);
    put32(slot + USER + 12u, 0x30u);
    put32(slot + TEXTURE, 0x00040001u);
    put32(slot + TEXTURE + 4u, 0x40u);
    put32(slot + TEXTURE + 20u, 0xffffffffu);
}

static void open_slot(unsigned i)
{
    recomp_runtime.registers.esp = STACK;
    put32(stack + 4u, BANK);
    put32(stack + 8u, i == 0u ? FILE_AT : FILE2_AT);
    recomp_big_xpr_lookup_manual(0x0028a080u)();
}

int main(void)
{
    const uint32_t delta = BLOCK_AT - (FILE_AT + HEADER), delta2 = BLOCK2_AT - (FILE2_AT + HEADER);
    CHECK(recomp_big_xpr_lookup_manual(0x000ab090u) == NULL);
    put32(stack + (BANK - STACK) + 0x38u, 128u);
    put32(stack + (BANK - STACK) + 0x24u, MDL);
    put32(stack + (MDL - STACK) + 4u, 128u);
    CHECK(recomp_big_xpr_lookup_manual(0x00289e90u) != NULL);

    fill_slot(0u, TOTAL);
    open_slot(0u);
    CHECK(opened == 1u && reads == 1u && lookups == 1u); /* single pass: no double header scan */
    CHECK(get32(slots[0] + TEXTURE + 4u) == 0x40u + delta + REGISTERED);
    CHECK(get32(slots[0] + VERTICES + 4u) == 0x10u + delta + REGISTERED);
    CHECK(get32(slots[0] + USER + 12u) == 0x30u);
    CHECK(blocks[0][0] == 0x5a);

    fill_slot(1u, TOTAL); /* a second model while the first is in use takes its own block */
    open_slot(1u);
    CHECK(opened == 2u && reads == 2u && lookups == 2u);
    CHECK(get32(slots[1] + TEXTURE + 4u) == 0x40u + delta2 + REGISTERED);
    CHECK(blocks[1][0] == 0x5a);

    fill_slot(0u, 0x1000u); /* an ordinary file read into the first slot frees its block */
    open_slot(0u);
    CHECK(opened == 3u && reads == 2u);
    CHECK(get32(slots[0] + TEXTURE + 4u) == 0x40u + REGISTERED);

    fill_slot(0u, TOTAL); /* so the next oversized file there takes the first block again */
    open_slot(0u);
    CHECK(opened == 4u && reads == 3u);
    CHECK(get32(slots[0] + TEXTURE + 4u) == 0x40u + delta + REGISTERED);

    fill_slot(0u, TOTAL); /* the game's own large bundle, which no mod supplies, is left alone */
    mod_has_file = false;
    open_slot(0u);
    CHECK(opened == 5u && reads == 3u);
    CHECK(get32(slots[0] + TEXTURE + 4u) == 0x40u + REGISTERED);

    /* A model with a shorter header leaves the last one's later words in the
       slot, its registered data offset among them, and is still placed. */
    mod_has_file = true;
    memset(slots[0], 0, HEADER);
    memcpy(slots[0], "XPR0", 4u);
    put32(slots[0] + 4u, TOTAL);
    put32(slots[0] + 8u, 0x80u);
    put32(slots[0] + 12u, 0x80000000u);     /* user data first, */
    put32(slots[0] + 16u, 0x40u);
    put32(slots[0] + 0x54u, 0x00000001u);   /* so the vertex buffer comes late */
    put32(slots[0] + 0x58u, 0x10u);
    put32(slots[0] + 0x60u, 0xffffffffu);
    open_slot(0u);
    CHECK(reads == 4u && get32(slots[0] + 0x58u) == 0x10u + BLOCK_AT - (FILE_AT + 0x80u));
    memset(slots[0], 0, 0x40u);             /* the read of a 0x40-byte header */
    memcpy(slots[0], "XPR0", 4u);
    put32(slots[0] + 4u, TOTAL);
    put32(slots[0] + 8u, 0x40u);
    put32(slots[0] + VERTICES, 0x00000001u);
    put32(slots[0] + VERTICES + 4u, 0x10u);
    put32(slots[0] + VERTICES + 12u, 0xffffffffu);
    open_slot(0u);
    CHECK(reads == 5u && get32(slots[0] + VERTICES + 4u) == 0x10u + BLOCK_AT - (FILE_AT + 0x40u) + REGISTERED);

    /* Reset forgets loaded entries so a fresh boot reuses block 0. */
    recomp_big_xpr_reset();
    fill_slot(1u, TOTAL);
    open_slot(1u);
    CHECK(reads == 6u && get32(slots[1] + TEXTURE + 4u) == 0x40u + BLOCK_AT - (FILE2_AT + HEADER) + REGISTERED);

    /* A rewind puts back which model each block holds, so a rollback across a
       model load restores the saved bytes only to displaced blocks. */
    recomp_big_xpr_reset();
    noted_model[0] = noted_model[1] = -1;
    fill_slot(1u, TOTAL);
    next_model = 0;
    open_slot(1u);                    /* block 0 keeps model 0 */
    fill_slot(0u, TOTAL);
    next_model = 1;
    open_slot(0u);                    /* block 1 keeps model 1, untouched below */
    const size_t state = recomp_big_xpr_state_size();
    void *saved = malloc(state), *other = malloc(state);
    if (saved == NULL || other == NULL) return 1;
    recomp_big_xpr_state_save(saved);
    CHECK(blocks[0][0] == 0x5a && blocks[1][0] == 0xa5);
    model_bytes[0] = 0x33;           /* same file and header, edited payload */
    fill_slot(1u, TOTAL);             /* a later load of model 1 takes block 0 over */
    open_slot(1u);
    CHECK(blocks[0][0] == 0xa5);
    recomp_big_xpr_state_save(other);
    CHECK(!recomp_big_xpr_state_equal(saved, other, state));
    recomp_big_xpr_state_release(other);
    const unsigned reads_before = reads;
    recomp_big_xpr_state_restore(saved);
    CHECK(reads == reads_before);
    CHECK(blocks[0][TOTAL - HEADER - 1u] == 0x5a);
    CHECK(blocks[0][0] == 0x5a && blocks[1][0] == 0xa5);
    recomp_big_xpr_state_save(other);
    CHECK(recomp_big_xpr_state_equal(saved, other, state));
    recomp_big_xpr_state_release(other);
    recomp_big_xpr_state_restore(saved); /* nothing changed: no disk I/O */
    CHECK(reads == reads_before);

    /* In-place writes to a resident block (e.g. cloth strand vertex updates)
       must be captured on save, detected by state_equal, and reverted on
       restore both with and without an intermediate save. */
    blocks[0][0x10] = 0x77;
    recomp_big_xpr_state_save(other);
    CHECK(!recomp_big_xpr_state_equal(saved, other, state));
    recomp_big_xpr_state_restore(saved);
    CHECK(blocks[0][0x10] == 0x5a);
    recomp_big_xpr_state_release(other);
    recomp_big_xpr_state_save(other);
    CHECK(recomp_big_xpr_state_equal(saved, other, state));
    recomp_big_xpr_state_release(other);
    blocks[0][0x10] = 0x88; /* mutate without an intermediate save */
    recomp_big_xpr_state_restore(saved);
    CHECK(blocks[0][0x10] == 0x5a);
    /* A new load at the same path and size may have different bytes. */
    next_model = 0;
    fill_slot(1u, TOTAL);
    open_slot(1u);
    CHECK(blocks[0][0] == 0x33);
    recomp_big_xpr_state_save(other);
    CHECK(!recomp_big_xpr_state_equal(saved, other, state));
    recomp_big_xpr_state_restore(saved);
    CHECK(blocks[0][0] == 0x5a);
    recomp_big_xpr_state_release(other);
    model_bytes[0] = 0x5a;
    fill_slot(1u, TOTAL);
    open_slot(1u);
    recomp_big_xpr_state_save(other);
    CHECK(recomp_big_xpr_state_equal(saved, other, state));
    recomp_big_xpr_state_release(other);
    recomp_big_xpr_state_release(saved);
    /* The read into that slot named model 0, so loading it again re-reads
       nothing; a rewind also restores the read note if a later read replaced it. */
    const unsigned read_before = reads;
    noted_model[1] = 0;
    recomp_big_xpr_state_save(saved);
    noted_model[1] = 1;
    recomp_big_xpr_state_restore(saved);
    CHECK(noted_model[1] == 0);
    open_slot(1u);
    CHECK(reads == read_before);
    recomp_big_xpr_reset();
    recomp_big_xpr_state_restore(saved);
    recomp_big_xpr_state_release(saved);
    recomp_big_xpr_reset();
    free(saved);
    free(other);

    /* A model over the bank's object table capacity stops before object
       pointers are written into the shared fighter slot table. */
    recomp_runtime.registers.eax = BANK;
    recomp_big_xpr_lookup_manual(0x00289e90u)();
    CHECK(fixups == 1u);
    put32(stack + (MDL - STACK) + 4u, 129u);
    stop_called = false;
    const unsigned fixups_before = fixups;
    if (setjmp(stop_jump) == 0) {
        recomp_big_xpr_lookup_manual(0x00289e90u)();
        CHECK(!"expected object-count stop");
    } else {
        CHECK(stop_called && strcmp(stop_text, "big-xpr:objects:129/128") == 0);
    }
    CHECK(fixups == fixups_before);

    if (failures == 0) puts("big xpr test passed");
    return failures != 0;
}
