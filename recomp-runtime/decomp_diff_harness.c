/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "decomp_diff_harness.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { ROW = 16u };

static bool differ_u32(RecompDecompDiff *diff, const char *name, uint32_t reference, uint32_t candidate)
{
    if (reference == candidate) return false;
    diff->result = RECOMP_DECOMP_DIFF_REGISTER;
    snprintf(diff->text, sizeof diff->text, "register %s: reference 0x%08" PRIx32 ", candidate 0x%08" PRIx32,
        name, reference, candidate);
    return true;
}

/* Bits, not values: -0 and NaN payloads reach guest RAM on the next store. */
static bool differ_bits(RecompDecompDiff *diff, const char *name, const void *reference, const void *candidate,
    size_t dwords)
{
    for (size_t i = 0u; i < dwords; ++i) {
        uint32_t left, right;
        char lane[32];
        memcpy(&left, (const uint8_t *)reference + i * 4u, 4u);
        memcpy(&right, (const uint8_t *)candidate + i * 4u, 4u);
        snprintf(lane, sizeof lane, "%s dword %u", name, (unsigned)i);
        if (differ_u32(diff, lane, left, right)) return true;
    }
    return false;
}

static bool differ_cpu(RecompDecompDiff *diff, const RecompRuntime *a, const RecompRuntime *b, uint32_t skip)
{
    const RecompRegisters *x = &a->registers, *y = &b->registers;
    char name[16];

    if (differ_u32(diff, "eax", x->eax, y->eax) || differ_u32(diff, "ecx", x->ecx, y->ecx) ||
        differ_u32(diff, "edx", x->edx, y->edx) || differ_u32(diff, "ebx", x->ebx, y->ebx) ||
        differ_u32(diff, "esi", x->esi, y->esi) || differ_u32(diff, "edi", x->edi, y->edi) ||
        differ_u32(diff, "ebp", x->ebp, y->ebp) || differ_u32(diff, "esp", x->esp, y->esp) ||
        differ_u32(diff, "direction flag", a->direction_flag != 0, b->direction_flag != 0) ||
        differ_u32(diff, "x87 control word", a->fpu_control_word, b->fpu_control_word) ||
        differ_u32(diff, "x87 top", a->fpu_top & 7u, b->fpu_top & 7u))
        return true;
    if ((skip & RECOMP_DIFF_SKIP_EFLAGS) == 0u &&
        differ_u32(diff, "eflags", a->arithmetic_flags, b->arithmetic_flags))
        return true;
    if ((skip & RECOMP_DIFF_SKIP_X87_STATUS) == 0u &&
        (differ_u32(diff, "x87 status", a->fpu_status_cc, b->fpu_status_cc) ||
            differ_u32(diff, "x87 compare", (uint32_t)a->fpu_compare, (uint32_t)b->fpu_compare)))
        return true;
    /* The runtime keeps no tag word. An empty stack has top 0, so the slots in
       use run from top to 7. shortcut: a full stack also has top 0; upgrade if a
       guest function ever returns with eight values pushed. */
    const unsigned live = (8u - (a->fpu_top & 7u)) & 7u;
    for (unsigned i = 0u; i < 8u; ++i) {
        const unsigned slot = (a->fpu_top + i) & 7u;
        if (i >= live && (skip & RECOMP_DIFF_SKIP_X87_EMPTY) != 0u) break;
        snprintf(name, sizeof name, "st(%u)%s", i, i >= live ? " empty" : "");
        if (differ_bits(diff, name, &a->fpu_stack[slot], &b->fpu_stack[slot], 2u)) return true;
    }
    for (unsigned i = 0u; i < 8u; ++i) {
        snprintf(name, sizeof name, "xmm%u", i);
        if ((skip & RECOMP_DIFF_SKIP_XMM) == 0u && differ_bits(diff, name, &a->xmm[i], &b->xmm[i], 4u)) return true;
        snprintf(name, sizeof name, "mm%u", i);
        if ((skip & RECOMP_DIFF_SKIP_MMX) == 0u && differ_bits(diff, name, &a->mmx[i], &b->mmx[i], 2u)) return true;
    }
    return false;
}

static bool ignored(const RecompDecompDiffConfig *config, size_t address)
{
    for (size_t i = 0u; i < config->ignore_count; ++i)
        if (address >= config->ignore[i].start && address < config->ignore[i].stop) return true;
    return false;
}

static void append_row(char *text, size_t size, const char *label, const uint8_t *ram, size_t row, size_t end)
{
    size_t used = strlen(text);
    used += (size_t)snprintf(text + used, size - used, "\n  %s 0x%08zx:", label, row);
    for (size_t at = row; at < end && used < size; ++at)
        used += (size_t)snprintf(text + used, size - used, " %02x", ram[at]);
}

static void compare_ram(RecompDecompDiff *diff, const RecompDecompDiffConfig *config, const uint8_t *before,
    const uint8_t *reference)
{
    const uint8_t *candidate = config->ram;
    enum { BLOCK = 4096u };

    for (size_t block = 0u; block < config->ram_size; block += BLOCK) {
        const size_t end = config->ram_size - block < BLOCK ? config->ram_size : block + BLOCK;
        if (memcmp(reference + block, candidate + block, end - block) == 0) continue;
        for (size_t at = block; at < end; ++at) {
            if (reference[at] == candidate[at] || ignored(config, at)) continue;
            if (diff->ram_bytes++ == 0u) diff->address = (uint32_t)at;
        }
    }
    if (diff->ram_bytes == 0u) return;

    const size_t at = diff->address, row = at - at % ROW;
    const size_t end = config->ram_size - row < ROW ? config->ram_size : row + ROW;
    diff->result = RECOMP_DECOMP_DIFF_RAM;
    snprintf(diff->text, sizeof diff->text,
        "guest RAM 0x%08zx: reference %02x, candidate %02x, before %02x (%zu bytes differ)",
        at, reference[at], candidate[at], before[at], diff->ram_bytes);
    append_row(diff->text, sizeof diff->text, "before   ", before, row, end);
    append_row(diff->text, sizeof diff->text, "reference", reference, row, end);
    append_row(diff->text, sizeof diff->text, "candidate", candidate, row, end);
}

static RecompDecompDiffResult fail(RecompDecompDiff *diff, const char *why)
{
    diff->result = RECOMP_DECOMP_DIFF_ERROR;
    snprintf(diff->text, sizeof diff->text, "%s", why);
    return diff->result;
}

RecompDecompDiffResult recomp_decomp_diff(RecompFunction reference, RecompFunction candidate,
    const RecompDecompDiffConfig *config, RecompDecompDiff *diff)
{
    *diff = (RecompDecompDiff){.result = RECOMP_DECOMP_DIFF_MATCH};
    if (reference == NULL || candidate == NULL) return fail(diff, "no function to compare");
    if (config->ram == NULL || config->ram_size == 0u) return fail(diff, "no guest RAM");
    for (size_t i = 0u; i < config->ignore_count; ++i) {
        const RecompDecompIgnore *range = &config->ignore[i];
        if (range->start >= range->stop || range->stop > config->ram_size)
            return fail(diff, "an ignored range is empty or outside guest RAM");
        if (range->reason == NULL || range->reason[0] == '\0') return fail(diff, "an ignored range gives no reason");
    }

    uint8_t *before = malloc(config->ram_size), *after = malloc(config->ram_size);
    if (before == NULL || after == NULL) {
        free(before);
        free(after);
        return fail(diff, "out of memory for the guest RAM copies");
    }
    const RecompRuntime cpu = recomp_runtime;
    memcpy(before, config->ram, config->ram_size);

    reference();
    const RecompRuntime reference_cpu = recomp_runtime;
    memcpy(after, config->ram, config->ram_size);

    recomp_runtime = cpu;
    memcpy(config->ram, before, config->ram_size);
    candidate();

    if (!differ_cpu(diff, &reference_cpu, &recomp_runtime, config->skip)) compare_ram(diff, config, before, after);
    recomp_runtime = cpu;
    memcpy(config->ram, before, config->ram_size);
    free(before);
    free(after);
    return diff->result;
}
