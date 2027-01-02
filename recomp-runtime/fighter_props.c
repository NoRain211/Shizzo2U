/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "fighter_props.h"

#include "d3d8_adapter.h"
#include "kernel_abi.h"
#include "runner_assets.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <dirent.h>
#include <strings.h>
#endif

extern void sub_000587F0(void);

enum {
    FN_PHYSICS_INIT = 0x000587f0u,
    GUEST_FILE_PAIRS = 0x00693b54u,       /* stride 8: per character, ptr to {u16 xpr_fid, u16 cat_fid}[] */
    GUEST_FILE_TABLE = 0x0069f120u,       /* per file ID: {u8 part, u8, u16 afs_index} */
    GUEST_CHAR_STAT_INDEX = 0x006959c0u,  /* u8[25]: character -> stat index */
    GUEST_CHAR_PHYS_TABLE = 0x0064c75cu,  /* u32[15]: per-stat-index appended physics table */
    GUEST_SLOT_INFO = 0x00850848u,        /* stride 0x10: +2 character_id, +3 costume_id */
    GUEST_SLOT_OBJECTS = 0x00eb34a0u,     /* u32[4][128]: per-slot OBJ\0 pointers */
    GUEST_FIGHTER_BANKS = 0x00eb3ca0u,    /* stride 0x4c: +0x3c object_count */

    HELENA_CHAR = 7u,
    FIGHTER_SLOTS = 4u,
    SLOT_OBJECTS = 128u,
    CHAR_PHYS_SLOTS = 15u,
    MAX_STRANDS = 80u,
    MAX_EXTRAS = 5u,
    MAX_RIGIDS = 16u,
    MAX_FE_GROUPS = 16u,
    PHYSICS_POOL_LIMIT = 0xc800u,
    MAX_CHAIN_LINKS = 16u,

    KIND8_BYTES = 0x44u,
    STRAND_BYTES = 0x64u,
    TYPE3_BYTES = 0x1cu,
    COLLIDER_BYTES = 0x1cu,
    PHYS_DIR_CAP = 5u,                    /* kind 8 + kind 1 + kind 3 + kind 0xfe + 0xff */

    MAX_XPR_VBS = 256u,
    MAX_XPR_TEXS = 256u,
    MAX_XPR_OBJS = 256u,
    MAX_PROP_TEXS = 16u,
    MAX_PROP_GROUPS = 16u,                /* OBJ ngroups * 2 <= 32, Helena props have 1 active group */
    MAX_XPR_FILE_BYTES = 4u * 1024u * 1024u,
    MAX_CAT_FILE_BYTES = 1u * 1024u * 1024u,
    MAX_PHYS_SCAN = 512u,
    PATH_CAP = 1024u,
};

typedef struct PropObjSpec {
    uint32_t obj_off;
    uint32_t obj_hdr_bytes;
    uint32_t ngroups;
    uint32_t group_vb_idx[MAX_PROP_GROUPS];
    uint32_t group_vb_bytes[MAX_PROP_GROUPS];
    uint32_t group_ib_off[MAX_PROP_GROUPS];
    uint32_t group_ib_bytes[MAX_PROP_GROUPS];
    bool has_vb[MAX_PROP_GROUPS];
    bool has_ib[MAX_PROP_GROUPS];
} PropObjSpec;

typedef struct SlotGuest {
    uint32_t chain_obj;
    uint32_t chain_vb_hdr;
    uint32_t chain_vb_data;
    uint32_t kind8_rec;
    uint32_t chain_rec;
    uint32_t chain_binding;
    uint32_t rose_v0;
    uint32_t rose_v1;
    uint32_t phys_dir;
} SlotGuest;

typedef struct PropsState {
    bool loaded;
    bool has_locket;
    bool has_chain;
    bool has_rose;
    uint8_t chain_nlinks;
    uint32_t locket_body_obj;
    uint32_t locket_lid_obj;
    uint32_t rose_obj;
    uint32_t chain_vb_bytes;
    uint8_t *chain_rest_vb; /* host backup so each slot load resets deformed chain vertices */
    SlotGuest slots[FIGHTER_SLOTS];
} PropsState;

static PropsState g_props;

/* ---- Little-endian & guest memory helpers -------------------------------- */

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static float rdf32(const uint8_t *p)
{
    float v;
    memcpy(&v, p, sizeof v);
    return v;
}

static void wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint32_t align_up(uint32_t v, uint32_t align)
{
    return (v + align - 1u) & ~(align - 1u);
}

static bool guest_span_ok(uint32_t addr, uint32_t size)
{
    if (addr == 0u) return false;
    const uint32_t window = addr & ~(RECOMP_XBOX_RAM_SIZE - 1u);
    const uint32_t offset = addr & (RECOMP_XBOX_RAM_SIZE - 1u);
    return (window == 0u || window == RECOMP_XBOX_CACHED_ALIAS ||
        window == RECOMP_XBOX_PHYSICAL_ALIAS) && size <= RECOMP_XBOX_RAM_SIZE - offset;
}

/* ---- MT19937 stream decryptor (matches DOA2.xbe 0x289e40 and CAT) -------- */

static void decrypt_mt_stream(uint8_t *buf, uint32_t length, uint32_t seed)
{
    enum { WORDS = 624u };
    uint32_t mt[WORDS];
    mt[0] = seed;
    for (uint32_t i = 1u; i < WORDS; ++i) {
        mt[i] = 1812433253u * (mt[i - 1u] ^ (mt[i - 1u] >> 30)) + i;
    }
    for (uint32_t w = 0u; w < length / 4u; ++w) {
        const uint32_t i = w % WORDS;
        const uint32_t y = (mt[i] & 0x80000000u) | (mt[(i + 1u) % WORDS] & 0x7fffffffu);
        uint32_t v = mt[i] = mt[(i + 397u) % WORDS] ^ (y >> 1) ^ ((y & 1u) != 0u ? 0x9908b0dfu : 0u);
        v ^= v >> 11;
        v ^= (v << 7) & 0x9d2c5680u;
        v ^= (v << 15) & 0xefc60000u;
        v ^= v >> 18;
        wr32(buf + 4u * w, rd32(buf + 4u * w) ^ (v + 0x31415926u));
    }
}

static bool decrypt_cat_inplace(uint8_t *cat, size_t size)
{
    if (size < 0x14u) return false;
    if (rd32(cat) == 0x20u) return true;
    uint32_t length = 0u;
    for (uint32_t at = 16u; at != 0u && length == 0u; at -= 4u) length = rd32(cat + at);
    if (length > size - 0x14u) length = (uint32_t)(size - 0x14u);
    const uint32_t seed = rd32(cat) ^ 0x20u;
    decrypt_mt_stream(cat + 0x14u, length, seed);
    wr32(cat, 0x20u);
    return true;
}

static bool decrypt_xpr_inplace(uint8_t *xpr, size_t size)
{
    if (size < 0x14u) return false;
    const uint32_t total = rd32(xpr + 4u);
    if (total < 0x14u || total > size) return false;
    if (rd32(xpr) == 0x30525058u) return true;
    const uint32_t seed = rd32(xpr) ^ 0x30525058u;
    decrypt_mt_stream(xpr + 0x0cu, total - 0x0cu, seed);
    wr32(xpr, 0x30525058u);
    return true;
}

/* ---- Disc AFS reader (bypasses mod overlays) ----------------------------- */

#ifndef _WIN32
static bool child_name_ci(const char *folder, const char *name, char *out, size_t out_size)
{
    DIR *dir = opendir(folder);
    if (dir == NULL) return false;
    char found[256] = {0};
    bool any = false;
    for (struct dirent *entry; (entry = readdir(dir)) != NULL;) {
        if (strcasecmp(entry->d_name, name) != 0) continue;
        const bool exact = strcmp(entry->d_name, name) == 0;
        if (exact || !any || strcmp(entry->d_name, found) < 0)
            snprintf(found, sizeof found, "%s", entry->d_name);
        any = true;
        if (exact) break;
    }
    closedir(dir);
    if (any) snprintf(out, out_size, "%s", found);
    return any;
}
#endif

static bool resolve_disc_path(const char *disc_root, const char *key, char *out, size_t out_size)
{
    if (disc_root == NULL || disc_root[0] == '\0' || key == NULL) return false;
#ifdef _WIN32
    snprintf(out, out_size, "%s\\%s", disc_root, key);
    for (char *p = out; *p != '\0'; ++p) {
        if (*p == '/') *p = '\\';
    }
    return true;
#else
    snprintf(out, out_size, "%s", disc_root);
    for (const char *at = key; *at != '\0';) {
        const char *slash = strchr(at, '/');
        const size_t len = slash != NULL ? (size_t)(slash - at) : strlen(at);
        char part[256], stored[256], next[PATH_CAP];
        if (len == 0u || len >= sizeof part) return false;
        memcpy(part, at, len);
        part[len] = '\0';
        if (!child_name_ci(out, part, stored, sizeof stored)) return false;
        snprintf(next, sizeof next, "%s/%s", out, stored);
        snprintf(out, out_size, "%s", next);
        at = slash != NULL ? slash + 1 : at + len;
    }
    return true;
#endif
}

static uint8_t *read_afs_entry(const char *disc_root, uint8_t partition, uint16_t index,
    uint32_t max_bytes, size_t *out_size)
{
    static const char *const ARCHIVES[3] = {
        "doa2/datadvd.afs",
        "doa2/datahdd.afs",
        "doa2/datahdd2.afs",
    };
    *out_size = 0u;
    if (partition >= 3u) return NULL;
    char path[PATH_CAP];
    if (!resolve_disc_path(disc_root, ARCHIVES[partition], path, sizeof path)) return NULL;
    FILE *f = fopen(path, "rb");
    if (f == NULL) return NULL;
    uint8_t head[8], entry[8];
    uint8_t *data = NULL;
    if (fread(head, 1u, sizeof head, f) == sizeof head && memcmp(head, "AFS", 3u) == 0) {
        const uint32_t count = rd32(head + 4u);
        if ((uint32_t)index < count &&
            fseek(f, (long)(8u + 8u * (uint64_t)index), SEEK_SET) == 0 &&
            fread(entry, 1u, sizeof entry, f) == sizeof entry) {
            const uint32_t off = rd32(entry);
            const uint32_t sz = rd32(entry + 4u);
            if (sz >= 0x14u && sz <= max_bytes &&
                fseek(f, (long)off, SEEK_SET) == 0) {
                data = (uint8_t *)malloc(sz);
                if (data != NULL) {
                    if (fread(data, 1u, sz, f) == sz) {
                        *out_size = sz;
                    } else {
                        free(data);
                        data = NULL;
                    }
                }
            }
        }
    }
    fclose(f);
    return data;
}

/* ---- Stock CAT / XPR parsing --------------------------------------------- */

typedef struct StockCatProps {
    bool has_locket;
    bool has_chain;
    bool has_rose;
    uint8_t kind8_raw[KIND8_BYTES];
    uint16_t locket_obj[3];
    uint8_t chain_raw[STRAND_BYTES];
    uint8_t chain_nlinks;
    uint16_t chain_obj;
    uint32_t col_off, col_count;
    uint32_t pts_off, pts_bytes, pts_count;
    uint32_t refs_off, refs_bytes;
    uint8_t rose_v0[TYPE3_BYTES];
    uint8_t rose_v1[TYPE3_BYTES];
    uint16_t rose_obj;
} StockCatProps;

static bool parse_stock_cat(const uint8_t *cat, size_t size, StockCatProps *out)
{
    memset(out, 0, sizeof *out);
    if (size < 0x14u) return false;
    const uint32_t sec_b = rd32(cat + 8u);
    if (sec_b < 0x14u || sec_b > size - 8u) return false;

    uint32_t cur = sec_b;
    uint8_t prev_k = 0xffu;
    uint32_t prev_off = 0u;
    for (unsigned i = 0u; i < MAX_PHYS_SCAN && cur <= size - 8u; ++i, cur += 8u) {
        const uint8_t k = cat[cur];
        const uint32_t off = rd32(cat + cur + 4u);
        if (k == 0xffu) break;
        if (off > size - sec_b) {
            prev_k = k;
            prev_off = off;
            continue;
        }
        const uint32_t rec = sec_b + off;
        if (k == 8u && !out->has_locket && KIND8_BYTES <= size - rec) {
            memcpy(out->kind8_raw, cat + rec, KIND8_BYTES);
            out->locket_obj[0] = rd16(cat + rec + 0x02u);
            out->locket_obj[1] = rd16(cat + rec + 0x1au);
            out->locket_obj[2] = rd16(cat + rec + 0x32u);
            out->has_locket = true;
        } else if (k == 1u && !out->has_chain && STRAND_BYTES <= size - rec &&
            cat[rec + 1u] == 0x80u) {
            const uint8_t nlinks = cat[rec];
            const uint32_t col_rel = rd32(cat + rec + 0x48u);
            const uint32_t bind_rel = rd32(cat + rec + 0x4cu);
            const uint32_t pts_rel = rd32(cat + rec + 0x50u);
            const uint32_t refs_rel = rd32(cat + rec + 0x54u);
            const uint32_t stop_rel = rd32(cat + rec + 0x58u);
            const uint32_t p5c_rel = rd32(cat + rec + 0x5cu);
            const uint32_t p60_rel = rd32(cat + rec + 0x60u);
            if (nlinks >= 1u && nlinks <= MAX_CHAIN_LINKS &&
                stop_rel == 0u && p5c_rel == 0u && p60_rel == 0u &&
                bind_rel <= size - sec_b && 4u <= size - (sec_b + bind_rel) &&
                rd16(cat + sec_b + bind_rel) == 0xfffeu &&
                pts_rel <= size - sec_b && refs_rel <= size - sec_b) {
                uint32_t col_count = 0u;
                bool col_ok = true;
                if (col_rel != 0u) {
                    if (col_rel > size - sec_b) {
                        col_ok = false;
                    } else {
                        uint32_t cp = sec_b + col_rel;
                        while (col_count < 64u) {
                            if (cp + 2u > size) { col_ok = false; break; }
                            if (cat[cp + 1u] == 0xffu) break;
                            if (cp + COLLIDER_BYTES > size) { col_ok = false; break; }
                            ++col_count;
                            cp += COLLIDER_BYTES;
                        }
                        if (col_count == 64u) col_ok = false;
                    }
                }
                uint32_t pp = sec_b + pts_rel;
                uint32_t seps = 0u, pts = 0u;
                bool pts_ok = true;
                while (seps < nlinks) {
                    if (pp + 16u > size || pts > 2048u) { pts_ok = false; break; }
                    if (rdf32(cat + pp) == 999.0f) ++seps;
                    else ++pts;
                    pp += 16u;
                }
                uint32_t rp = sec_b + refs_rel;
                bool refs_ok = pts_ok;
                for (uint32_t pi = 0u; refs_ok && pi < pts; ++pi) {
                    if (rp + 4u > size) { refs_ok = false; break; }
                    uint32_t v = rd32(cat + rp);
                    rp += 4u;
                    if (v != 0xffffffffu) {
                        while ((v & 1u) != 0u) {
                            if (rp + 4u > size) { refs_ok = false; break; }
                            v = rd32(cat + rp);
                            rp += 4u;
                        }
                    }
                }
                if (col_ok && pts_ok && refs_ok) {
                    memcpy(out->chain_raw, cat + rec, STRAND_BYTES);
                    out->chain_nlinks = nlinks;
                    out->chain_obj = rd16(cat + sec_b + bind_rel + 2u);
                    out->col_off = col_rel != 0u ? sec_b + col_rel : 0u;
                    out->col_count = col_count;
                    out->pts_off = sec_b + pts_rel;
                    out->pts_bytes = pp - (sec_b + pts_rel);
                    out->pts_count = pts;
                    out->refs_off = sec_b + refs_rel;
                    out->refs_bytes = rp - (sec_b + refs_rel);
                    out->has_chain = true;
                }
            }
        } else if (k == 0xfeu && prev_k == 3u && !out->has_rose &&
            prev_off <= size - sec_b && TYPE3_BYTES <= size - (sec_b + prev_off) &&
            TYPE3_BYTES <= size - rec) {
            const uint32_t r0 = sec_b + prev_off;
            const uint16_t o0 = rd16(cat + r0);
            const uint16_t o1 = rd16(cat + rec);
            if (o0 == o1 && (o0 & 0xf000u) == 0u &&
                cat[r0 + 2u] == 0u && cat[r0 + 3u] == 11u &&
                cat[rec + 2u] == 1u && cat[rec + 3u] == 11u) {
                memcpy(out->rose_v0, cat + r0, TYPE3_BYTES);
                memcpy(out->rose_v1, cat + rec, TYPE3_BYTES);
                out->rose_obj = o0;
                out->has_rose = true;
            }
        }
        prev_k = k;
        prev_off = off;
    }
    if (out->has_chain && (!out->has_locket || out->chain_obj != out->locket_obj[2])) {
        out->has_chain = false;
    }
    return out->has_locket || out->has_rose;
}

typedef struct XprVb { uint32_t common, data_off, span; } XprVb;
typedef struct XprTex { uint32_t common, data_off, fmt, szw, span; } XprTex;
typedef struct DataSpanKey { uint32_t off; uint16_t kind; uint16_t idx; } DataSpanKey;

static int cmp_data_span(const void *a, const void *b)
{
    const DataSpanKey *x = (const DataSpanKey *)a;
    const DataSpanKey *y = (const DataSpanKey *)b;
    if (x->off != y->off) return x->off < y->off ? -1 : 1;
    if (x->kind != y->kind) return x->kind < y->kind ? -1 : 1;
    return x->idx < y->idx ? -1 : (x->idx > y->idx ? 1 : 0);
}

static bool parse_prop_obj(const uint8_t *xpr, uint32_t hdr_size, uint32_t obj_off,
    const XprVb *vbs, uint32_t vb_count, uint32_t first_vb_idx,
    uint32_t tex_count, uint16_t tex_map[MAX_XPR_TEXS],
    uint16_t *unique_texs, uint32_t *unique_tex_count, PropObjSpec *out)
{
    memset(out, 0, sizeof *out);
    if (obj_off > hdr_size || hdr_size - obj_off < 0x20u) return false;
    if (memcmp(xpr + obj_off, "OBJ\0", 4u) != 0) return false;
    if (rd32(xpr + obj_off + 4u) != 0u) return false; /* rigid 32-byte prop vertices */
    const uint32_t ngroups = rd32(xpr + obj_off + 8u);
    if (ngroups == 0u || ngroups * 2u > MAX_PROP_GROUPS) return false;
    const uint32_t table_bytes = ngroups * 0x20u;
    if (table_bytes > hdr_size - obj_off - 0x20u) return false;

    out->obj_off = obj_off;
    out->ngroups = ngroups;
    uint32_t vbi = first_vb_idx;
    for (uint32_t g = 0u; g < ngroups * 2u; ++g) {
        const uint32_t entry = obj_off + 0x20u + g * 16u;
        const int32_t vc = (int32_t)rd32(xpr + entry);
        const int32_t ic = (int32_t)rd32(xpr + entry + 8u);
        const uint32_t ib_off = rd32(xpr + entry + 12u);
        if (vc > 0) {
            if (vbi >= vb_count || (uint32_t)vc > UINT32_MAX / 32u ||
                vbs[vbi].span < (uint32_t)vc * 32u) return false;
            out->has_vb[g] = true;
            out->group_vb_idx[g] = vbi++;
            out->group_vb_bytes[g] = (uint32_t)vc * 32u;
        }
        if (ic > 0) {
            if ((uint32_t)ic > UINT32_MAX / 2u || ib_off > hdr_size ||
                (uint32_t)ic * 2u > hdr_size - ib_off) return false;
            out->has_ib[g] = true;
            out->group_ib_off[g] = ib_off;
            out->group_ib_bytes[g] = (uint32_t)ic * 2u;
        }
    }

    uint32_t bp = obj_off + 0x20u + table_bytes;
    for (unsigned blk = 0u; blk < 64u; ++blk) {
        if (bp > hdr_size - 4u) return false;
        const uint32_t flags = rd32(xpr + bp);
        if (flags == 0u) {
            out->obj_hdr_bytes = (bp + 4u) - obj_off;
            return true;
        }
        if (hdr_size - bp < 0x80u) return false;
        const uint32_t nxt = rd32(xpr + bp + 4u);
        const uint32_t sc = rd32(xpr + bp + 0x64u);
        if (nxt < 0x80u || nxt > hdr_size - bp || sc > 4u ||
            0x70u + sc * 16u + 16u > nxt) return false;
        for (uint32_t s = 0u; s < sc; ++s) {
            const int32_t tid = (int32_t)rd32(xpr + bp + 0x70u + s * 16u);
            if (tid < 0 || tid == 0x888) continue;
            if ((uint32_t)tid >= tex_count) return false;
            if (tex_map[tid] == 0xffffu) {
                if (*unique_tex_count >= MAX_PROP_TEXS) return false;
                tex_map[tid] = (uint16_t)(*unique_tex_count);
                unique_texs[(*unique_tex_count)++] = (uint16_t)tid;
            }
        }
        bp += nxt;
    }
    return false;
}

static bool chain_refs_in_vb(const uint8_t *cat, const StockCatProps *cp, uint32_t vb_bytes)
{
    if (vb_bytes < 12u) return false;
    uint32_t rp = cp->refs_off;
    for (uint32_t pi = 0u; pi < cp->pts_count; ++pi) {
        uint32_t v = rd32(cat + rp);
        rp += 4u;
        if (v == 0xffffffffu) continue;
        while ((v & 1u) != 0u) {
            const uint32_t off = v & ~1u;
            if (off > vb_bytes - 12u) return false;
            v = rd32(cat + rp);
            rp += 4u;
        }
        if (v > vb_bytes - 12u) return false;
    }
    return true;
}

static void write_fixed_obj(uint32_t dst_addr, const uint8_t *xpr, const PropObjSpec *spec,
    const uint32_t vb_hdr_addrs[MAX_PROP_GROUPS], const uint32_t ib_hdr_addrs[MAX_PROP_GROUPS],
    const uint16_t tex_map[MAX_XPR_TEXS], const uint32_t tex_hdr_addrs[MAX_PROP_TEXS])
{
    uint8_t *dst = recomp_memory(dst_addr, spec->obj_hdr_bytes);
    memcpy(dst, xpr + spec->obj_off, spec->obj_hdr_bytes);
    for (uint32_t g = 0u; g < spec->ngroups * 2u; ++g) {
        const uint32_t entry = 0x20u + g * 16u;
        wr32(dst + entry + 4u, spec->has_vb[g] ? vb_hdr_addrs[g] : 0u);
        wr32(dst + entry + 12u, spec->has_ib[g] ? ib_hdr_addrs[g] : 0u);
    }
    /* Match model_fixup_buffers_and_textures (0x289c80) with fighter bank flags = 7. */
    uint32_t bp = 0x20u + spec->ngroups * 0x20u;
    for (;;) {
        uint32_t flags = rd32(dst + bp);
        if (flags == 0u) break;
        const uint32_t nxt = rd32(dst + bp + 4u);
        const uint32_t sc = rd32(dst + bp + 0x64u);
        if ((flags & 7u) == 1u) flags ^= 2u;
        flags |= 0x40000000u;
        wr32(dst + bp, flags);
        for (uint32_t s = 0u; s < sc; ++s) {
            uint8_t *stage_tex = dst + bp + 0x70u + s * 16u;
            const int32_t tid = (int32_t)rd32(stage_tex);
            if (tid < 0 || tid == 0x888) wr32(stage_tex, 0u);
            else wr32(stage_tex, tex_hdr_addrs[tex_map[tid]]);
        }
        bp += nxt;
    }
}

void recomp_fighter_props_reset(void)
{
    free(g_props.chain_rest_vb);
    memset(&g_props, 0, sizeof g_props);
}

bool recomp_fighter_props_loaded(void)
{
    return g_props.loaded;
}

bool recomp_fighter_props_load_from_buffers(
    const uint8_t *xpr_in, size_t xpr_size,
    const uint8_t *cat_in, size_t cat_size)
{
    recomp_fighter_props_reset();
    if (xpr_in == NULL || cat_in == NULL || xpr_size < 0x14u || cat_size < 0x14u ||
        xpr_size > MAX_XPR_FILE_BYTES || cat_size > MAX_CAT_FILE_BYTES) {
        return false;
    }
    uint8_t *xpr = (uint8_t *)malloc(xpr_size);
    uint8_t *cat = (uint8_t *)malloc(cat_size);
    if (xpr == NULL || cat == NULL) {
        free(xpr);
        free(cat);
        return false;
    }
    memcpy(xpr, xpr_in, xpr_size);
    memcpy(cat, cat_in, cat_size);

    bool ok = false;
    StockCatProps cp;
    if (!decrypt_xpr_inplace(xpr, xpr_size) || !decrypt_cat_inplace(cat, cat_size) ||
        !parse_stock_cat(cat, cat_size, &cp)) {
        goto cleanup;
    }

    const uint32_t total_size = rd32(xpr + 4u);
    const uint32_t hdr_size = rd32(xpr + 8u);
    if (hdr_size < 0x14u || hdr_size > total_size || total_size > xpr_size) goto cleanup;
    const uint32_t data_size = total_size - hdr_size;

    XprVb vbs[MAX_XPR_VBS];
    XprTex texs[MAX_XPR_TEXS];
    uint32_t vb_count = 0u, tex_count = 0u;
    uint32_t mdl_off = 0u;
    for (uint32_t p = 12u; p + 8u <= hdr_size;) {
        const uint32_t common = rd32(xpr + p);
        if (common == 0xffffffffu) break;
        if ((common & 0x80000000u) != 0u) {
            const uint32_t sz = rd32(xpr + p + 4u);
            if (sz > hdr_size - p - 8u) break;
            if (common == 0x80000000u) mdl_off = p + 8u;
            p += 8u + sz;
            continue;
        }
        const uint32_t type = (common >> 16) & 7u;
        if (type == 0u) {
            if (p + 12u > hdr_size || vb_count >= MAX_XPR_VBS) goto cleanup;
            vbs[vb_count++] = (XprVb){common, rd32(xpr + p + 4u), 0u};
            p += 12u;
        } else if (type == 4u) {
            if (p + 20u > hdr_size || tex_count >= MAX_XPR_TEXS) goto cleanup;
            texs[tex_count++] = (XprTex){
                common, rd32(xpr + p + 4u), rd32(xpr + p + 12u), rd32(xpr + p + 16u), 0u
            };
            p += 20u;
        } else if (type == 1u || type == 3u) {
            if (p + 12u > hdr_size) goto cleanup;
            p += 12u;
        } else if (type == 2u || type == 5u) {
            if (p + 20u > hdr_size) goto cleanup;
            p += 20u;
        } else {
            break;
        }
    }
    if (mdl_off == 0u || mdl_off + 0x14u > hdr_size) goto cleanup;
    const uint32_t obj_count = rd32(xpr + mdl_off + 4u);
    if (obj_count == 0u || obj_count > MAX_XPR_OBJS ||
        obj_count * 4u > hdr_size - mdl_off - 0x14u) goto cleanup;

    /* Compute each VB and texture data span from sorted data-section offsets. */
    DataSpanKey keys[MAX_XPR_VBS + MAX_XPR_TEXS];
    uint32_t key_count = 0u;
    for (uint32_t i = 0u; i < vb_count; ++i) {
        if (vbs[i].data_off > data_size) goto cleanup;
        keys[key_count++] = (DataSpanKey){vbs[i].data_off, 0u, (uint16_t)i};
    }
    for (uint32_t i = 0u; i < tex_count; ++i) {
        if (texs[i].data_off > data_size) goto cleanup;
        keys[key_count++] = (DataSpanKey){texs[i].data_off, 1u, (uint16_t)i};
    }
    if (key_count > 1u) qsort(keys, key_count, sizeof keys[0], cmp_data_span);
    for (uint32_t i = 0u; i < key_count; ++i) {
        const uint32_t next_off = (i + 1u < key_count) ? keys[i + 1u].off : data_size;
        const uint32_t span = next_off - keys[i].off;
        if (keys[i].kind == 0u) vbs[keys[i].idx].span = span;
        else texs[keys[i].idx].span = span;
    }

    /* Walk every object in MDL order to recover each object's starting VB index. */
    uint32_t obj_first_vb[MAX_XPR_OBJS];
    uint32_t vb_cursor = 0u;
    for (uint32_t oi = 0u; oi < obj_count; ++oi) {
        const uint32_t ooff = rd32(xpr + mdl_off + 0x14u + oi * 4u);
        if (ooff > hdr_size || hdr_size - ooff < 0x20u) goto cleanup;
        const uint32_t ng = rd32(xpr + ooff + 8u);
        if (ng > 32u || ng * 0x20u > hdr_size - ooff - 0x20u) goto cleanup;
        obj_first_vb[oi] = vb_cursor;
        for (uint32_t g = 0u; g < ng * 2u; ++g) {
            if ((int32_t)rd32(xpr + ooff + 0x20u + g * 16u) > 0) ++vb_cursor;
        }
    }

    uint16_t tex_map[MAX_XPR_TEXS];
    uint16_t unique_texs[MAX_PROP_TEXS];
    uint32_t unique_tex_count = 0u;
    for (uint32_t i = 0u; i < MAX_XPR_TEXS; ++i) tex_map[i] = 0xffffu;

    /* Extract 4 logical objects: 0=locket body, 1=locket lid, 2=locket chain, 3=rose. */
    PropObjSpec obj_specs[4];
    bool obj_present[4] = {false, false, false, false};
    if (cp.has_locket) {
        bool all_ok = true;
        for (unsigned k = 0u; k < 3u; ++k) {
            const uint16_t oi = cp.locket_obj[k];
            if (oi >= obj_count || !parse_prop_obj(xpr, hdr_size,
                    rd32(xpr + mdl_off + 0x14u + (uint32_t)oi * 4u),
                    vbs, vb_count, obj_first_vb[oi], tex_count,
                    tex_map, unique_texs, &unique_tex_count, &obj_specs[k])) {
                all_ok = false;
                break;
            }
            obj_present[k] = true;
        }
        if (!all_ok) {
            cp.has_locket = false;
            cp.has_chain = false;
            obj_present[0] = obj_present[1] = obj_present[2] = false;
        }
    }
    if (cp.has_chain) {
        if (!obj_specs[2].has_vb[0] || !chain_refs_in_vb(cat, &cp, obj_specs[2].group_vb_bytes[0])) {
            cp.has_chain = false;
        }
    }
    if (cp.has_rose) {
        const uint16_t oi = cp.rose_obj;
        if (oi < obj_count && parse_prop_obj(xpr, hdr_size,
                rd32(xpr + mdl_off + 0x14u + (uint32_t)oi * 4u),
                vbs, vb_count, obj_first_vb[oi], tex_count,
                tex_map, unique_texs, &unique_tex_count, &obj_specs[3])) {
            obj_present[3] = true;
        } else {
            cp.has_rose = false;
        }
    }
    if (!cp.has_locket && !cp.has_rose) goto cleanup;

    /* Plan contiguous layout inside one 128-byte aligned runner asset block. */
    uint32_t off = 0u;
    uint32_t tex_data_offs[MAX_PROP_TEXS] = {0};
    for (uint32_t t = 0u; t < unique_tex_count; ++t) {
        if (texs[unique_texs[t]].span == 0u) goto cleanup;
        off = align_up(off, 128u);
        tex_data_offs[t] = off;
        off += texs[unique_texs[t]].span;
    }

    uint32_t obj_vb_offs[4][MAX_PROP_GROUPS];
    uint32_t chain_slot_vb_offs[FIGHTER_SLOTS] = {0};
    memset(obj_vb_offs, 0, sizeof obj_vb_offs);
    for (unsigned k = 0u; k < 4u; ++k) {
        if (!obj_present[k]) continue;
        for (uint32_t g = 0u; g < obj_specs[k].ngroups * 2u; ++g) {
            if (!obj_specs[k].has_vb[g]) continue;
            if (k == 2u && g == 0u) {
                for (unsigned s = 0u; s < FIGHTER_SLOTS; ++s) {
                    off = align_up(off, 16u);
                    chain_slot_vb_offs[s] = off;
                    off += obj_specs[k].group_vb_bytes[g];
                }
            } else {
                off = align_up(off, 16u);
                obj_vb_offs[k][g] = off;
                off += obj_specs[k].group_vb_bytes[g];
            }
        }
    }

    uint32_t obj_ib_offs[4][MAX_PROP_GROUPS];
    memset(obj_ib_offs, 0, sizeof obj_ib_offs);
    for (unsigned k = 0u; k < 4u; ++k) {
        if (!obj_present[k]) continue;
        for (uint32_t g = 0u; g < obj_specs[k].ngroups * 2u; ++g) {
            if (!obj_specs[k].has_ib[g]) continue;
            off = align_up(off, 4u);
            obj_ib_offs[k][g] = off;
            off += obj_specs[k].group_ib_bytes[g];
        }
    }

    uint32_t tex_hdr_offs[MAX_PROP_TEXS] = {0};
    for (uint32_t t = 0u; t < unique_tex_count; ++t) {
        off = align_up(off, 4u);
        tex_hdr_offs[t] = off;
        off += 20u;
    }

    uint32_t obj_vb_hdr_offs[4][MAX_PROP_GROUPS];
    uint32_t chain_slot_vb_hdr_offs[FIGHTER_SLOTS] = {0};
    uint32_t obj_ib_hdr_offs[4][MAX_PROP_GROUPS];
    memset(obj_vb_hdr_offs, 0, sizeof obj_vb_hdr_offs);
    memset(obj_ib_hdr_offs, 0, sizeof obj_ib_hdr_offs);
    for (unsigned k = 0u; k < 4u; ++k) {
        if (!obj_present[k]) continue;
        for (uint32_t g = 0u; g < obj_specs[k].ngroups * 2u; ++g) {
            if (obj_specs[k].has_vb[g]) {
                if (k == 2u && g == 0u) {
                    for (unsigned s = 0u; s < FIGHTER_SLOTS; ++s) {
                        off = align_up(off, 4u);
                        chain_slot_vb_hdr_offs[s] = off;
                        off += 12u;
                    }
                } else {
                    off = align_up(off, 4u);
                    obj_vb_hdr_offs[k][g] = off;
                    off += 12u;
                }
            }
            if (obj_specs[k].has_ib[g]) {
                off = align_up(off, 4u);
                obj_ib_hdr_offs[k][g] = off;
                off += 12u;
            }
        }
    }

    uint32_t obj_hdr_offs[4] = {0};
    uint32_t chain_slot_obj_offs[FIGHTER_SLOTS] = {0};
    for (unsigned k = 0u; k < 4u; ++k) {
        if (!obj_present[k]) continue;
        if (k == 2u) {
            for (unsigned s = 0u; s < FIGHTER_SLOTS; ++s) {
                off = align_up(off, 4u);
                chain_slot_obj_offs[s] = off;
                off += obj_specs[k].obj_hdr_bytes;
            }
        } else {
            off = align_up(off, 4u);
            obj_hdr_offs[k] = off;
            off += obj_specs[k].obj_hdr_bytes;
        }
    }

    uint32_t col_guest_off = 0u, pts_guest_off = 0u, refs_guest_off = 0u;
    if (cp.has_chain) {
        if (cp.col_off != 0u) {
            off = align_up(off, 4u);
            col_guest_off = off;
            off += (cp.col_count + 1u) * COLLIDER_BYTES;
        }
        off = align_up(off, 16u);
        pts_guest_off = off;
        off += cp.pts_bytes;
        off = align_up(off, 4u);
        refs_guest_off = off;
        off += cp.refs_bytes;
    }

    SlotGuest slot_offs[FIGHTER_SLOTS];
    memset(slot_offs, 0, sizeof slot_offs);
    for (unsigned s = 0u; s < FIGHTER_SLOTS; ++s) {
        if (cp.has_locket) {
            off = align_up(off, 4u);
            slot_offs[s].kind8_rec = off;
            off += KIND8_BYTES;
        }
        if (cp.has_chain) {
            off = align_up(off, 4u);
            slot_offs[s].chain_rec = off;
            off += STRAND_BYTES;
            off = align_up(off, 4u);
            slot_offs[s].chain_binding = off;
            off += 4u;
        }
        if (cp.has_rose) {
            off = align_up(off, 4u);
            slot_offs[s].rose_v0 = off;
            off += TYPE3_BYTES;
            off = align_up(off, 4u);
            slot_offs[s].rose_v1 = off;
            off += TYPE3_BYTES;
        }
        off = align_up(off, 4u);
        slot_offs[s].phys_dir = off;
        off += PHYS_DIR_CAP * 8u;
    }

    const uint32_t base = recomp_runner_try_alloc(off, 128u);
    if (base == 0u) {
        fprintf(stderr, "recomp fighter-props: runner asset arena full (%u bytes needed); fallback disabled\n", off);
        goto cleanup;
    }

    /* Populate textures and texture headers. */
    uint32_t tex_hdr_addrs[MAX_PROP_TEXS] = {0};
    for (uint32_t t = 0u; t < unique_tex_count; ++t) {
        const XprTex *tx = &texs[unique_texs[t]];
        const uint32_t data_addr = base + tex_data_offs[t];
        const uint32_t hdr_addr = base + tex_hdr_offs[t];
        memcpy(recomp_memory(data_addr, tx->span), xpr + hdr_size + tx->data_off, tx->span);
        recomp_d3d8_invalidate_textures(data_addr, tx->span);
        uint8_t *hdr = recomp_memory(hdr_addr, 20u);
        wr32(hdr + 0u, (tx->common & ~0x780000u) | 1u);
        wr32(hdr + 4u, data_addr & 0x0fffffffu);
        wr32(hdr + 8u, 0u);
        wr32(hdr + 12u, tx->fmt);
        wr32(hdr + 16u, tx->szw);
        tex_hdr_addrs[t] = hdr_addr;
    }

    /* Populate VBs, IBs, and their D3D headers. */
    for (unsigned k = 0u; k < 4u; ++k) {
        if (!obj_present[k]) continue;
        for (uint32_t g = 0u; g < obj_specs[k].ngroups * 2u; ++g) {
            if (obj_specs[k].has_vb[g]) {
                const XprVb *vb = &vbs[obj_specs[k].group_vb_idx[g]];
                const uint32_t vbytes = obj_specs[k].group_vb_bytes[g];
                const uint32_t common = (vb->common & ~0x780000u) | 1u;
                if (k == 2u && g == 0u) {
                    g_props.chain_rest_vb = (uint8_t *)malloc(vbytes);
                    if (g_props.chain_rest_vb != NULL) {
                        memcpy(g_props.chain_rest_vb, xpr + hdr_size + vb->data_off, vbytes);
                        g_props.chain_vb_bytes = vbytes;
                    }
                    for (unsigned s = 0u; s < FIGHTER_SLOTS; ++s) {
                        const uint32_t daddr = base + chain_slot_vb_offs[s];
                        const uint32_t haddr = base + chain_slot_vb_hdr_offs[s];
                        memcpy(recomp_memory(daddr, vbytes), xpr + hdr_size + vb->data_off, vbytes);
                        uint8_t *hdr = recomp_memory(haddr, 12u);
                        wr32(hdr + 0u, common);
                        wr32(hdr + 4u, daddr & 0x0fffffffu);
                        wr32(hdr + 8u, 0u);
                    }
                } else {
                    const uint32_t daddr = base + obj_vb_offs[k][g];
                    const uint32_t haddr = base + obj_vb_hdr_offs[k][g];
                    memcpy(recomp_memory(daddr, vbytes), xpr + hdr_size + vb->data_off, vbytes);
                    uint8_t *hdr = recomp_memory(haddr, 12u);
                    wr32(hdr + 0u, common);
                    wr32(hdr + 4u, daddr & 0x0fffffffu);
                    wr32(hdr + 8u, 0u);
                }
            }
            if (obj_specs[k].has_ib[g]) {
                const uint32_t ibytes = obj_specs[k].group_ib_bytes[g];
                const uint32_t daddr = base + obj_ib_offs[k][g];
                const uint32_t haddr = base + obj_ib_hdr_offs[k][g];
                memcpy(recomp_memory(daddr, ibytes), xpr + obj_specs[k].group_ib_off[g], ibytes);
                uint8_t *hdr = recomp_memory(haddr, 12u);
                wr32(hdr + 0u, 0x00010001u);
                wr32(hdr + 4u, daddr);
                wr32(hdr + 8u, 0u);
            }
        }
    }

    /* Populate fixed-up OBJ\0 headers. */
    for (unsigned k = 0u; k < 4u; ++k) {
        if (!obj_present[k]) continue;
        uint32_t ib_addrs[MAX_PROP_GROUPS] = {0};
        for (uint32_t g = 0u; g < obj_specs[k].ngroups * 2u; ++g) {
            if (obj_specs[k].has_ib[g]) ib_addrs[g] = base + obj_ib_hdr_offs[k][g];
        }
        if (k == 2u) {
            for (unsigned s = 0u; s < FIGHTER_SLOTS; ++s) {
                uint32_t vb_addrs[MAX_PROP_GROUPS] = {0};
                for (uint32_t g = 0u; g < obj_specs[k].ngroups * 2u; ++g) {
                    if (!obj_specs[k].has_vb[g]) continue;
                    vb_addrs[g] = base + (g == 0u ? chain_slot_vb_hdr_offs[s] : obj_vb_hdr_offs[k][g]);
                }
                write_fixed_obj(base + chain_slot_obj_offs[s], xpr, &obj_specs[k],
                    vb_addrs, ib_addrs, tex_map, tex_hdr_addrs);
            }
        } else {
            uint32_t vb_addrs[MAX_PROP_GROUPS] = {0};
            for (uint32_t g = 0u; g < obj_specs[k].ngroups * 2u; ++g) {
                if (obj_specs[k].has_vb[g]) vb_addrs[g] = base + obj_vb_hdr_offs[k][g];
            }
            write_fixed_obj(base + obj_hdr_offs[k], xpr, &obj_specs[k],
                vb_addrs, ib_addrs, tex_map, tex_hdr_addrs);
        }
    }

    /* Populate shared static chain physics data. */
    uint32_t col_addr = 0u, pts_addr = 0u, refs_addr = 0u;
    if (cp.has_chain) {
        if (cp.col_off != 0u) {
            col_addr = base + col_guest_off;
            const uint32_t body_bytes = cp.col_count * COLLIDER_BYTES;
            if (body_bytes != 0u) memcpy(recomp_memory(col_addr, body_bytes), cat + cp.col_off, body_bytes);
            uint8_t *term = recomp_memory(col_addr + body_bytes, COLLIDER_BYTES);
            memset(term, 0, COLLIDER_BYTES);
            term[0] = 0xffu;
            term[1] = 0xffu;
        }
        pts_addr = base + pts_guest_off;
        memcpy(recomp_memory(pts_addr, cp.pts_bytes), cat + cp.pts_off, cp.pts_bytes);
        refs_addr = base + refs_guest_off;
        memcpy(recomp_memory(refs_addr, cp.refs_bytes), cat + cp.refs_off, cp.refs_bytes);
    }

    /* Populate per-slot physics templates (object indices patched per load). */
    g_props.has_locket = cp.has_locket;
    g_props.has_chain = cp.has_chain;
    g_props.has_rose = cp.has_rose;
    g_props.chain_nlinks = cp.chain_nlinks;
    g_props.locket_body_obj = cp.has_locket ? base + obj_hdr_offs[0] : 0u;
    g_props.locket_lid_obj = cp.has_locket ? base + obj_hdr_offs[1] : 0u;
    g_props.rose_obj = cp.has_rose ? base + obj_hdr_offs[3] : 0u;

    for (unsigned s = 0u; s < FIGHTER_SLOTS; ++s) {
        SlotGuest *sg = &g_props.slots[s];
        sg->chain_obj = cp.has_locket ? base + chain_slot_obj_offs[s] : 0u;
        sg->chain_vb_hdr = cp.has_locket && obj_specs[2].has_vb[0] ? base + chain_slot_vb_hdr_offs[s] : 0u;
        sg->chain_vb_data = cp.has_locket && obj_specs[2].has_vb[0] ? base + chain_slot_vb_offs[s] : 0u;
        sg->kind8_rec = cp.has_locket ? base + slot_offs[s].kind8_rec : 0u;
        sg->chain_rec = cp.has_chain ? base + slot_offs[s].chain_rec : 0u;
        sg->chain_binding = cp.has_chain ? base + slot_offs[s].chain_binding : 0u;
        sg->rose_v0 = cp.has_rose ? base + slot_offs[s].rose_v0 : 0u;
        sg->rose_v1 = cp.has_rose ? base + slot_offs[s].rose_v1 : 0u;
        sg->phys_dir = base + slot_offs[s].phys_dir;
        if (cp.has_locket) {
            memcpy(recomp_memory(sg->kind8_rec, KIND8_BYTES), cp.kind8_raw, KIND8_BYTES);
        }
        if (cp.has_chain) {
            uint8_t *crec = recomp_memory(sg->chain_rec, STRAND_BYTES);
            memcpy(crec, cp.chain_raw, STRAND_BYTES);
            wr32(crec + 0x48u, col_addr);
            wr32(crec + 0x4cu, sg->chain_binding);
            wr32(crec + 0x50u, pts_addr);
            wr32(crec + 0x54u, refs_addr);
            wr32(crec + 0x58u, 0u);
            wr32(crec + 0x5cu, 0u);
            wr32(crec + 0x60u, 0u);
            uint8_t *bind = recomp_memory(sg->chain_binding, 4u);
            wr16(bind + 0u, 0xfffeu);
            wr16(bind + 2u, 0u);
        }
        if (cp.has_rose) {
            memcpy(recomp_memory(sg->rose_v0, TYPE3_BYTES), cp.rose_v0, TYPE3_BYTES);
            memcpy(recomp_memory(sg->rose_v1, TYPE3_BYTES), cp.rose_v1, TYPE3_BYTES);
        }
    }

    g_props.loaded = true;
    ok = true;

cleanup:
    free(xpr);
    free(cat);
    return ok;
}

bool recomp_fighter_props_install(const char *disc_root)
{
    recomp_fighter_props_reset();
    if (disc_root == NULL || disc_root[0] == '\0') return false;
    if (!guest_span_ok(GUEST_FILE_PAIRS + HELENA_CHAR * 8u, 4u)) return false;
    const uint32_t row = *recomp_memory_u32(GUEST_FILE_PAIRS + HELENA_CHAR * 8u);
    if (!guest_span_ok(row, 4u)) return false;
    const uint32_t pair = *recomp_memory_u32(row);
    const uint16_t xpr_fid = (uint16_t)(pair & 0xffffu);
    const uint16_t cat_fid = (uint16_t)(pair >> 16);
    if (!guest_span_ok(GUEST_FILE_TABLE + (uint32_t)xpr_fid * 4u, 4u) ||
        !guest_span_ok(GUEST_FILE_TABLE + (uint32_t)cat_fid * 4u, 4u)) return false;

    const uint32_t xpr_entry = *recomp_memory_u32(GUEST_FILE_TABLE + (uint32_t)xpr_fid * 4u);
    const uint32_t cat_entry = *recomp_memory_u32(GUEST_FILE_TABLE + (uint32_t)cat_fid * 4u);
    size_t xpr_size = 0u, cat_size = 0u;
    uint8_t *xpr = read_afs_entry(disc_root, (uint8_t)(xpr_entry & 0xffu),
        (uint16_t)(xpr_entry >> 16), MAX_XPR_FILE_BYTES, &xpr_size);
    uint8_t *cat = xpr != NULL ? read_afs_entry(disc_root, (uint8_t)(cat_entry & 0xffu),
        (uint16_t)(cat_entry >> 16), MAX_CAT_FILE_BYTES, &cat_size) : NULL;
    const bool ok = xpr != NULL && cat != NULL &&
        recomp_fighter_props_load_from_buffers(xpr, xpr_size, cat, cat_size);
    free(xpr);
    free(cat);
    if (ok) {
        fprintf(stderr, "recomp fighter-props: Helena fallback props ready (locket=%d chain=%d rose=%d)\n",
            g_props.has_locket ? 1 : 0, g_props.has_chain ? 1 : 0, g_props.has_rose ? 1 : 0);
    }
    return ok;
}

/* ---- Incoming physics table inspection & pool accounting ----------------- */

typedef struct PhysScan {
    bool has_locket;
    bool has_rose;
    bool empty_table;
    bool pool_unknown;
    uint32_t strand_count;
    uint32_t extra_count;
    uint32_t rigid_count;
    uint32_t fe_groups;
    uint32_t pool_used;
} PhysScan;

static uint32_t estimate_entry_pool(uint8_t kind, uint32_t rec, bool *unknown)
{
    switch (kind) {
    case 1u:
        if (!guest_span_ok(rec, 1u)) { *unknown = true; return 0u; }
        return (uint32_t)(*recomp_memory(rec, 1u)) * 0x40u;
    case 2u: {
        if (!guest_span_ok(rec, 8u)) { *unknown = true; return 0u; }
        uint32_t rows = *recomp_memory(rec + 5u, 1u);
        uint32_t cols = *recomp_memory(rec + 6u, 1u);
        if (rows > 0x1cu) rows = 0x1bu;
        if (cols > 0x18u) cols = 0x17u;
        return rows * 0x1cu + cols * 4u + rows * (cols + 1u) * 0x40u;
    }
    case 4u: {
        if (!guest_span_ok(rec, 0x5cu)) { *unknown = true; return 0u; }
        const uint32_t n = *recomp_memory(rec + 2u, 1u);
        const uint32_t arr = *recomp_memory_u32(rec + 0x58u);
        uint32_t total = n * 0x44u;
        if (arr == 0u) {
            total += n * (uint32_t)(*recomp_memory(rec + 3u, 1u)) * 0x68u;
        } else if (guest_span_ok(arr, n)) {
            for (uint32_t i = 0u; i < n; ++i) total += (uint32_t)(*recomp_memory(arr + i, 1u)) * 0x68u;
        } else {
            *unknown = true;
        }
        return total;
    }
    case 5u: {
        if (!guest_span_ok(rec, 0x20u)) { *unknown = true; return 0u; }
        const uint32_t pts = *recomp_memory_u32(rec + 0x1cu);
        if (!guest_span_ok(pts, 16u)) { *unknown = true; return 0u; }
        uint32_t n = 0u;
        while (n < 512u && guest_span_ok(pts + n * 16u, 4u)) {
            float v;
            memcpy(&v, recomp_memory(pts + n * 16u, 4u), sizeof v);
            if (!(v < 999.0f)) break;
            ++n;
        }
        return n * 0x40u;
    }
    case 9u:
    case 0x0cu:
        return 0x300u;
    case 0x0fu:
        if (!guest_span_ok(rec, 1u)) { *unknown = true; return 0u; }
        return (uint32_t)(*recomp_memory(rec, 1u)) * 0x40u;
    case 0x10u: {
        if (!guest_span_ok(rec, 8u)) { *unknown = true; return 0u; }
        uint32_t rows = *recomp_memory(rec + 5u, 1u);
        uint32_t cols = *recomp_memory(rec + 6u, 1u);
        if (rows > 0x1cu) rows = 0x1cu;
        if (cols > 0x18u) cols = 0x18u;
        return rows * 0x1cu + cols * 4u + rows * cols * 0x40u + rows * cols * 4u * 0x1cu;
    }
    default:
        return 0u;
    }
}

static void scan_physics_table(uint32_t phys_table, PhysScan *out)
{
    memset(out, 0, sizeof *out);
    if (phys_table == 0u || !guest_span_ok(phys_table, 1u)) return;
    if (*recomp_memory(phys_table, 1u) == 0xffu) {
        out->empty_table = true;
        return;
    }
    uint8_t prev_k = 0xffu;
    uint32_t prev_rec = 0u;
    for (unsigned i = 0u; i < MAX_PHYS_SCAN; ++i) {
        const uint32_t entry = phys_table + i * 8u;
        if (!guest_span_ok(entry, 8u)) break;
        const uint8_t k = *recomp_memory(entry, 1u);
        if (k == 0xffu) break;
        const uint32_t rec = *recomp_memory_u32(entry + 4u);
        if (k == 0xfeu) {
            if (prev_k != 0xfeu && out->fe_groups < MAX_FE_GROUPS) ++out->fe_groups;
            if (prev_k == 3u && guest_span_ok(prev_rec, 4u) && guest_span_ok(rec, 4u)) {
                const uint8_t m0 = *recomp_memory(prev_rec + 2u, 1u);
                const uint8_t m1 = *recomp_memory(rec + 2u, 1u);
                const uint8_t b1 = *recomp_memory(rec + 3u, 1u);
                if (m0 == 0u && m1 == 1u && b1 == 11u) out->has_rose = true;
            }
        } else {
            if (k == 8u) out->has_locket = true;
            if (k == 1u) ++out->strand_count;
            else if (k == 3u) ++out->rigid_count;
            else if (k > 5u && k != 0x0fu && k != 0x10u && k < 0xfau) ++out->extra_count;
            out->pool_used += estimate_entry_pool(k, rec, &out->pool_unknown);
        }
        prev_k = k;
        prev_rec = rec;
    }
}

/* ---- 0x587f0 hook: append missing Helena props via PTR_DAT_0064c75c ------ */

static void physics_init_hook(void)
{
    const uint32_t arg2_addr = recomp_runtime.registers.esp + 8u;
    const uint32_t slot = kernel_arg(1u);
    const uint32_t phys_table = kernel_arg(2u);

    if (!g_props.loaded || slot >= FIGHTER_SLOTS ||
        *recomp_memory(GUEST_SLOT_INFO + slot * 0x10u + 2u, 1u) != HELENA_CHAR) {
        sub_000587F0();
        return;
    }

    const uint8_t stat_idx = *recomp_memory(GUEST_CHAR_STAT_INDEX + HELENA_CHAR, 1u);
    if (stat_idx >= CHAR_PHYS_SLOTS) {
        sub_000587F0();
        return;
    }
    const uint32_t bank_objs = *recomp_memory_u32(GUEST_FIGHTER_BANKS + slot * 0x4cu + 0x3cu);
    if (bank_objs == 0u || bank_objs > SLOT_OBJECTS) {
        sub_000587F0();
        return;
    }

    const uint32_t table_slot_addr = GUEST_CHAR_PHYS_TABLE + (uint32_t)stat_idx * 4u;
    const uint32_t old_append = *recomp_memory_u32(table_slot_addr);
    if (old_append != 0u) {
        sub_000587F0();
        return;
    }

    PhysScan scan;
    scan_physics_table(phys_table, &scan);

    const uint32_t obj_table = GUEST_SLOT_OBJECTS + slot * SLOT_OBJECTS * 4u;
    SlotGuest *const sg = &g_props.slots[slot];
    uint32_t next_obj = bank_objs;
    uint32_t dir_count = 0u;
    uint8_t *const dir = recomp_memory(sg->phys_dir, PHYS_DIR_CAP * 8u);

    if (!scan.has_locket && g_props.has_locket &&
        scan.extra_count < MAX_EXTRAS && next_obj + 3u <= SLOT_OBJECTS) {
        const uint16_t o0 = (uint16_t)next_obj++;
        const uint16_t o1 = (uint16_t)next_obj++;
        const uint16_t o2 = (uint16_t)next_obj++;
        *recomp_memory_u32(obj_table + (uint32_t)o0 * 4u) = g_props.locket_body_obj;
        *recomp_memory_u32(obj_table + (uint32_t)o1 * 4u) = g_props.locket_lid_obj;
        *recomp_memory_u32(obj_table + (uint32_t)o2 * 4u) = sg->chain_obj;
        if (g_props.chain_rest_vb != NULL && g_props.chain_vb_bytes != 0u && sg->chain_vb_data != 0u) {
            memcpy(recomp_memory(sg->chain_vb_data, g_props.chain_vb_bytes),
                g_props.chain_rest_vb, g_props.chain_vb_bytes);
        }
        uint8_t *k8 = recomp_memory(sg->kind8_rec, KIND8_BYTES);
        wr16(k8 + 0x02u, o0);
        wr16(k8 + 0x1au, o1);
        wr16(k8 + 0x32u, o2);
        wr32(dir + dir_count * 8u, 8u);
        wr32(dir + dir_count * 8u + 4u, sg->kind8_rec);
        ++dir_count;

        const uint32_t chain_pool = (uint32_t)g_props.chain_nlinks * 0x40u;
        if (g_props.has_chain && !scan.pool_unknown &&
            scan.strand_count < MAX_STRANDS &&
            scan.pool_used <= PHYSICS_POOL_LIMIT &&
            chain_pool <= PHYSICS_POOL_LIMIT - scan.pool_used) {
            uint8_t *bind = recomp_memory(sg->chain_binding, 4u);
            wr16(bind + 0u, 0xfffeu);
            wr16(bind + 2u, o2);
            wr32(dir + dir_count * 8u, 1u);
            wr32(dir + dir_count * 8u + 4u, sg->chain_rec);
            ++dir_count;
        }
    }

    if (!scan.has_rose && g_props.has_rose &&
        scan.rigid_count < MAX_RIGIDS && scan.fe_groups < MAX_FE_GROUPS &&
        next_obj + 1u <= SLOT_OBJECTS) {
        const uint16_t orose = (uint16_t)next_obj++;
        *recomp_memory_u32(obj_table + (uint32_t)orose * 4u) = g_props.rose_obj;
        wr16(recomp_memory(sg->rose_v0, 2u), orose);
        wr16(recomp_memory(sg->rose_v1, 2u), orose);
        wr32(dir + dir_count * 8u, 3u);
        wr32(dir + dir_count * 8u + 4u, sg->rose_v0);
        ++dir_count;
        wr32(dir + dir_count * 8u, 0xfeu);
        wr32(dir + dir_count * 8u + 4u, sg->rose_v1);
        ++dir_count;
    }

    if (dir_count == 0u) {
        sub_000587F0();
        return;
    }

    wr32(dir + dir_count * 8u, 0xffu);
    wr32(dir + dir_count * 8u + 4u, 0u);

    *recomp_memory_u32(table_slot_addr) = sg->phys_dir;
    /* fighter_physics_table_load skips PTR_DAT_0064c75c when param_2 is non-NULL
       and immediately starts with 0xff; passing NULL enters the appended table. */
    if (scan.empty_table) *recomp_memory_u32(arg2_addr) = 0u;
    sub_000587F0();
    if (scan.empty_table) *recomp_memory_u32(arg2_addr) = phys_table;
    *recomp_memory_u32(table_slot_addr) = old_append;
}

RecompFunction recomp_fighter_props_lookup_manual(uint32_t guest_address)
{
    return guest_address == FN_PHYSICS_INIT ? physics_init_hook : NULL;
}
