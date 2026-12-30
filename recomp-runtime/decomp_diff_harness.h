/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Runs a lifted function and its C replacement from one guest state and
   reports the first difference (docs/decomp-guide.md, ADR 0002). */
#ifndef DOA2U_RECOMP_DECOMP_DIFF_HARNESS_H
#define DOA2U_RECOMP_DECOMP_DIFF_HARNESS_H

#include "runtime.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Guest addresses [start, stop) left out of the RAM compare. ADR 0002 allows
   stack scrap only when no lifted caller or rollback hash reads it: say why. */
typedef struct RecompDecompIgnore {
    uint32_t start, stop;
    const char *reason;
} RecompDecompIgnore;

/* CPU state the replacement does not promise to reproduce. Everything is
   compared unless its bit is set; EAX..ESP, the x87 top, control word and
   direction flag always are. */
enum {
    RECOMP_DIFF_SKIP_EFLAGS = 1u << 0,
    RECOMP_DIFF_SKIP_X87_STATUS = 1u << 1, /* condition bits and the last compare */
    RECOMP_DIFF_SKIP_X87_EMPTY = 1u << 2,  /* popped values left in empty stack slots */
    RECOMP_DIFF_SKIP_XMM = 1u << 3,
    RECOMP_DIFF_SKIP_MMX = 1u << 4,
};

typedef struct RecompDecompDiffConfig {
    uint8_t *ram;           /* all guest RAM the functions may touch, from guest address 0 */
    size_t ram_size;
    const RecompDecompIgnore *ignore;
    size_t ignore_count;
    uint32_t skip;
} RecompDecompDiffConfig;

typedef enum RecompDecompDiffResult {
    RECOMP_DECOMP_DIFF_MATCH,
    RECOMP_DECOMP_DIFF_REGISTER,
    RECOMP_DECOMP_DIFF_RAM,
    RECOMP_DECOMP_DIFF_ERROR, /* bad config or no memory; nothing was compared */
} RecompDecompDiffResult;

typedef struct RecompDecompDiff {
    RecompDecompDiffResult result;
    uint32_t address;         /* first differing guest address, for RAM */
    size_t ram_bytes;         /* differing bytes outside the ignored ranges */
    char text[512];           /* the first mismatch, or why there was an error */
} RecompDecompDiff;

/* Runs both from the current guest RAM and recomp_runtime, then puts that
   state back. Registers are compared before RAM, bit for bit. Host state a
   function changes (static caches, devices) is not rewound. */
RecompDecompDiffResult recomp_decomp_diff(RecompFunction reference, RecompFunction candidate,
    const RecompDecompDiffConfig *config, RecompDecompDiff *diff);

#ifdef __cplusplus
}
#endif

#endif
