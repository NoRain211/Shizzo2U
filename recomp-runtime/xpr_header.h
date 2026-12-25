/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_XPR_HEADER_H
#define DOA2U_RECOMP_XPR_HEADER_H

#include <stdint.h>

/* xpr_bank_load (0x28a080) registers every resource of a package at file +
   header size + its data offset, so a data section kept elsewhere (big_xpr.c,
   custom_stages.c) needs only those offsets moved by the distance. */

static inline uint32_t xpr_get32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static inline void xpr_put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

/* Steps *at (12 at first) past the next resource record and returns where its
   data offset is. 0 at the end of the list, with *at on the 0xffffffff that ends
   it, or on a record that is not valid. */
static inline uint32_t xpr_next_offset(const uint8_t *header, uint32_t header_size, uint32_t *at)
{
    /* Resource record sizes by type; user data (bit 31) carries its own. */
    static const uint8_t record_bytes[8] = {12u, 12u, 20u, 12u, 20u, 20u, 0u, 0u};
    while (*at + 8u <= header_size) {
        const uint32_t p = *at, common = xpr_get32(header + p);
        if (common == 0xffffffffu) break;
        if ((common & 0x80000000u) != 0u) {
            const uint32_t size = xpr_get32(header + p + 4u);
            if (size > header_size - p - 8u) break;
            *at = p + 8u + size;
            continue;
        }
        const uint32_t bytes = record_bytes[(common >> 16) & 7u];
        if (bytes == 0u || bytes > header_size - p) break;
        *at = p + bytes;
        return p + 4u;
    }
    return 0u;
}

/* Adds delta to every resource's data offset in the header. Returns how many
   it changed, and where the first one is. */
static inline uint32_t xpr_turn_offsets(uint8_t *header, uint32_t header_size, uint32_t delta, uint32_t *first)
{
    uint32_t turned = 0u, at = 12u, offset;
    while ((offset = xpr_next_offset(header, header_size, &at)) != 0u) {
        xpr_put32(header + offset, xpr_get32(header + offset) + delta);
        if (turned++ == 0u) *first = offset;
    }
    return turned;
}

#endif
