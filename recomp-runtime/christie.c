/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "christie_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>

static bool path_exists(const char *path)
{
#ifdef _WIN32
    struct _stat st;
    return _stat(path, &st) == 0;
#else
    struct stat st;
    return stat(path, &st) == 0;
#endif
}

/* Playable DOA3 Christie runtime integration.
   - christie.c: folder install, online digest, boot asset installation, disc
     file serving (0xd6f60 / 0xd8500), and guest table wiring.
   - christie_cameras.c: Character Select, DOA3 throw/hold, and lifted DOA2U
     slope-chase camera table installation.
   - christie_ui.c: Character Select grid/preview, Tag Select, voices,
     subtitles (win/intro/tag/Continue), and Pause/Exercise Command List.
   - christie_combat.c: combat conditions, AI/dummy, physics/launches, throw
     links, DOA4 slope throws, 6F+K pose spin, rumble, and roster/stats guards. */

extern void sub_000D6F60(void);
extern void sub_000D8500(void);

ChristieState christie = { .voice_entry = -1 };

static const char VOICE_GUEST_PATH[] = "d:\\christie\\voice.afs";
static const char VOICE_DISC_PATH[] = "christie\\voice.afs"; /* as the file layer compares it */

/* 0xdd290 dispatches the current move to 0xba910 (win) or 0xbabf0 (intro).
   Both walk 28-byte rows until move 0xffff. Preserve Helena's original lists. */
static const struct { uint32_t table, empty, helena, rows; } subtitle_lists[] = {
    {0x690348u, 0x69032cu, 0x68fa10u, 11u},
    {0x691088u, 0x691068u, 0x690b18u, 7u}
};

/* Each list begins with the imported pair, then the original list
   including its terminator. Helena keeps her two intro and five win pairs. */
static const struct { uint32_t table, empty, helena, rows; } tag_poses[] = {
    {0x6ae360u, 0x6ae350u, 0x6ae240u, 2u},
    {0x6ae738u, 0x6ae728u, 0x6ae588u, 5u}
};

/* An id's file in the folder and the room its buffer has; false for the disc's ids. */
static bool file_of(uint16_t id, char *path, size_t size, uint32_t *room)
{
    static const char *const bank[4] = {"christie.bin", "christie.mot", "m_christie.mot", "c_christie.mot"};
    if (id >= FIRST_ID && id < FIRST_ID + 4u) {
        snprintf(path, size, "%s/%s", christie.folder, bank[id - FIRST_ID]);
        *room = id == FIRST_ID ? BIN_ROOM : MOT_ROOM;
        return true;
    }
    if (id == COMMON_SCRIPTS_ID) {
        snprintf(path, size, "%s/anime_cm.bin", christie.folder);
        *room = COMMON_SCRIPTS_ROOM;
        return true;
    }
    if (id == HELENA_BIN_ID || id == HELENA_MOT_ID) {
        snprintf(path, size, "%s/helena.%s", christie.folder, id == HELENA_BIN_ID ? "bin" : "mot");
        *room = id == HELENA_BIN_ID ? BIN_ROOM : 0x120000u;
        return true;
    }
    if (id == COMMON_MOTIONS_ID) {
        snprintf(path, size, "%s/comon.mot", christie.folder);
        *room = COMMON_ROOM;
        return true;
    }
    if (id == SOUND_BANK_ID) {
        snprintf(path, size, "%s/voice_go.wva", christie.folder);
        *room = SOUND_ROOM;
        return true;
    }
    if (id < FIRST_COSTUME_ID || id >= FIRST_COSTUME_ID + 2u * MAX_COSTUMES) return false;
    const unsigned part = id - FIRST_COSTUME_ID;
    snprintf(path, size, "%s/cos%02u.%s", christie.folder, part / 2u, part % 2u == 0u ? "xpr" : "cat");
    *room = part % 2u == 0u ? XPR_ROOM : CAT_ROOM;
    return true;
}

/* The file's size if it is there and fits its room, else 0. */
static uint32_t file_size(uint16_t id)
{
    char path[1100];
    uint32_t room;
    if (!file_of(id, path, sizeof path, &room)) return 0u;
    FILE *file = fopen(path, "rb");
    if (file == NULL) return 0u;
    const long size = fseek(file, 0, SEEK_END) == 0 ? ftell(file) : 0;
    fclose(file);
    return size > 0 && (uint32_t)size <= room ? (uint32_t)size : 0u;
}

/* Her voice.afs's sector count per entry, which must follow each other from
   sector 1 as ADXF counts them; 0 entries, and her lines stay silent, otherwise. */
static uint32_t read_voices(const char *path)
{
    uint32_t head[2 + 2u * MAX_VOICES];
    FILE *file = fopen(path, "rb");
    const size_t words = file != NULL ? fread(head, 4u, sizeof head / 4u, file) : 0u;
    if (file != NULL) fclose(file);
    if (words < 2u || memcmp(head, "AFS", 4u) != 0 || head[1] == 0u || head[1] > MAX_VOICES ||
        words < 2u + 2u * head[1])
        return 0u;
    uint32_t at = VOICE_SECTOR;
    for (uint32_t i = 0u; i < head[1]; ++i) {
        const uint32_t sectors = (head[3u + 2u * i] + VOICE_SECTOR - 1u) / VOICE_SECTOR;
        if (head[2u + 2u * i] != at || sectors == 0u || sectors > 0xffffu) return 0u;
        christie.voice_sectors[i] = (uint16_t)sectors;
        at += sectors * VOICE_SECTOR;
    }
    return head[1];
}

bool recomp_christie_install(const char *files)
{
    christie.costumes = 0u;
    if (files == NULL || snprintf(christie.folder, sizeof christie.folder, "%s", files) >= (int)sizeof christie.folder)
        return false;
    char path[1100];
    snprintf(path, sizeof path, "%s/.installing", christie.folder);
    if (path_exists(path)) {
        recomp_kernel_file_alias(VOICE_DISC_PATH, NULL);
        fprintf(stderr, "recomp christie: skipping incomplete install in %s\n", christie.folder);
        return false;
    }
    for (uint16_t id = FIRST_ID; id < FIRST_ID + 4u; ++id)
        if (file_size(id) == 0u) return false;
    while (christie.costumes < MAX_COSTUMES &&
        file_size((uint16_t)(FIRST_COSTUME_ID + 2u * christie.costumes)) != 0u &&
        file_size((uint16_t)(FIRST_COSTUME_ID + 2u * christie.costumes + 1u)) != 0u)
        ++christie.costumes;
    if (christie.costumes != 0u)
        fprintf(stderr, "recomp christie: %u costumes in %s\n", christie.costumes, christie.folder);
    snprintf(path, sizeof path, "%s/links.bin", christie.folder);
    FILE *file = fopen(path, "rb");
    christie.link_bytes = file != NULL ? (uint32_t)fread(christie.links, 1u, sizeof christie.links, file) : 0u;
    if (file != NULL) fclose(file);
    if (christie.link_bytes % LINK_ROW != 0u) christie.link_bytes = 0u;
    snprintf(path, sizeof path, "%s/edges.bin", christie.folder);
    file = fopen(path, "rb");
    const size_t edge_size = file != NULL ? fread(christie.edges, 1u, sizeof christie.edges, file) : 0u;
    const bool edge_extra = file != NULL && fgetc(file) != EOF;
    if (file != NULL) fclose(file);
    christie.edge_throws = edge_size == sizeof christie.edges && !edge_extra;
    christie.sound_bank = file_size(SOUND_BANK_ID) != 0u;
    christie.common_motions = file_size(COMMON_MOTIONS_ID) != 0u;
    christie.common_scripts = christie.common_motions && file_size(COMMON_SCRIPTS_ID) != 0u;
    snprintf(path, sizeof path, "%s/voice.afs", christie.folder);
    christie.voice_count = christie.costumes != 0u ? read_voices(path) : 0u;
    recomp_kernel_file_alias(VOICE_DISC_PATH, christie.voice_count != 0u ? path : NULL);
    return christie.costumes != 0u;
}

bool recomp_christie_enabled(void) { return christie.enabled; }

uint32_t recomp_christie_ko_replay_list(void) { return christie.enabled ? christie.assets.ko_replay_list : 0u; }

bool recomp_christie_tag_costume(uint8_t character, uint8_t *costume)
{
    if (!christie.enabled || character != CHRISTIE) return false;
    if (costume != NULL) *costume = christie.tag_costume;
    return true;
}

uint64_t recomp_christie_digest(void)
{
    static const char *const names[] = {"christie.bin", "christie.mot", "m_christie.mot", "c_christie.mot",
        "voice_go.wva", "voice.afs", "links.bin", "edges.bin", "collisions.bin", "cameras.bin", "face0.argb",
        "face1.argb", "comon.mot", "anime_cm.bin", "throw_cameras.bin", "command_list.bin",
        "launches.bin", "dummy.bin", "poses.bin", "rumble.bin", "helena.bin", "helena.mot", "subtitles.bin",
        "win_cameras.bin", "tag_ch.mot", "tag_hc.mot", "helena_cameras.bin"};
    if (christie.costumes == 0u) return 0u;
    uint64_t hash = 0xcbf29ce484222325ull;
    char path[1100], name[32];
    uint8_t buffer[32768];
    const unsigned base_count = (unsigned)(sizeof names / sizeof names[0]);
    for (unsigned i = 0u; i < base_count + 2u * christie.costumes; ++i) {
        const unsigned costume = i - base_count;
        if (i < base_count) snprintf(name, sizeof name, "%s", names[i]);
        else snprintf(name, sizeof name, "cos%02u.%s", costume / 2u, costume % 2u == 0u ? "xpr" : "cat");
        snprintf(path, sizeof path, "%s/%s", christie.folder, name);
        FILE *file = fopen(path, "rb");
        for (const char *c = name; *c != '\0'; ++c) hash = (hash ^ (uint8_t)*c) * 0x100000001b3ull;
        if (file == NULL) continue;
        size_t got;
        while ((got = fread(buffer, 1u, sizeof buffer, file)) != 0u)
            for (size_t k = 0u; k < got; ++k) hash = (hash ^ buffer[k]) * 0x100000001b3ull;
        fclose(file);
    }
    return hash;
}

/* Reads into guest RAM via a stack bounce buffer so large POSIX fread calls
   cannot issue read() straight into an mprotect-tracked page (EFAULT). */
static bool fread_guest(uint8_t *dst, size_t size, FILE *file)
{
    uint8_t bounce[16384];
    size_t done = 0u;
    while (done < size) {
        const size_t step = size - done < sizeof bounce ? size - done : sizeof bounce;
        const size_t got = fread(bounce, 1u, step, file);
        if (got == 0u) return false;
        memcpy(dst + done, bounce, got);
        done += got;
    }
    return true;
}

/* Reads an exact-sized file into newly allocated guest runner memory; checks
   length before allocating so wrong-sized files never leak runner pool bytes. */
static uint32_t install_table(const char *name, uint32_t size)
{
    char path[1100];
    snprintf(path, sizeof path, "%s/%s", christie.folder, name);
    FILE *file = fopen(path, "rb");
    if (!file) return 0u;
    const long len = fseek(file, 0, SEEK_END) == 0 ? ftell(file) : -1;
    if (len != (long)size || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return 0u;
    }
    const uint32_t table = recomp_runner_alloc(size, 4u);
    const bool ok = table && fread_guest(recomp_memory(table, size), size, file);
    fclose(file);
    return ok ? table : 0u;
}

/* Her knock-back rows with their end row, in runner memory; 0 without collisions.bin. */
static uint32_t install_collisions(void)
{
    uint8_t rows[MAX_COLLISIONS * COLLISION_ROW];
    char path[1100];
    snprintf(path, sizeof path, "%s/collisions.bin", christie.folder);
    FILE *file = fopen(path, "rb");
    const size_t size = file != NULL ? fread(rows, 1u, sizeof rows, file) : 0u;
    if (file != NULL) fclose(file);
    if (size == 0u || size % COLLISION_ROW != 0u) return 0u;
    const uint32_t list = recomp_runner_alloc((uint32_t)size + COLLISION_ROW, 4u);
    if (list == 0u) return 0u;
    memcpy(recomp_memory(list, size), rows, size);
    memset(recomp_memory(list + (uint32_t)size, COLLISION_ROW), 0, COLLISION_ROW);
    christie_put_u16(list + (uint32_t)size, 0xffffu);
    return list;
}

/* Group 0x2a's rect table with four more rows: her 80x48 single face in spvs.xpr's
   textures 11 and 14, and her 60x48 tag face in textures 5 and 8. */
static uint32_t install_panel_rects(void)
{
    christie.assets.disc_panel_rects = *recomp_memory_u32(SPRITE_GROUPS + PANEL_GROUP * 4u);
    if (christie.assets.disc_panel_rects == 0u) return 0u;
    const uint32_t size = PANEL_ROWS * SPRITE_ROW;
    const uint32_t table = recomp_runner_alloc(size + 4u * SPRITE_ROW, 4u);
    if (table == 0u) return 0u;
    memcpy(recomp_memory(table, size), recomp_memory(christie.assets.disc_panel_rects, size), size);
    static const struct { uint16_t width, texture; } added[4] = {
        {80u, 11u}, {80u, 14u}, {60u, 5u}, {60u, 8u},
    };
    for (uint32_t i = 0u; i < 4u; ++i) {
        const uint32_t row = table + size + i * SPRITE_ROW;
        memset(recomp_memory(row, SPRITE_ROW), 0, SPRITE_ROW);
        christie_put_u16(row + 4u, added[i].width);
        christie_put_u16(row + 6u, 48u);
        christie_put_u16(row + 8u, added[i].texture);
        christie_put_u16(row + 10u, PANEL_GROUP);
    }
    return table;
}

/* Partition HER_PARTITION's table in runner memory, as adxf_load_partition leaves one. */
static uint32_t install_voice_partition(void)
{
    if (christie.voice_count == 0u) return 0u;
    const uint32_t size = PARTITION_SIZE + 2u * christie.voice_count;
    const uint32_t table = recomp_runner_alloc(size, 4u);
    if (table == 0u) return 0u;
    memset(recomp_memory(table, size), 0, size);
    *recomp_memory_u32(table + 8u) = christie.voice_count;
    memcpy(recomp_memory(table + 0x10u, sizeof VOICE_GUEST_PATH), VOICE_GUEST_PATH, sizeof VOICE_GUEST_PATH);
    christie_put_u16(table + 0x118u, 1u);
    for (uint32_t i = 0u; i < christie.voice_count; ++i)
        christie_put_u16(table + 0x11au + 2u * i, christie.voice_sectors[i]);
    return table;
}

/* Validate and pre-relocate a DOA3 pair motion patch ({mot_id, rec_off} pairs
   terminated by -1, each record holding 44 channel offsets) in runner memory. */
static uint32_t install_tag_patch(const char *name, const uint32_t required[3])
{
    char path[1100];
    snprintf(path, sizeof path, "%s/%s", christie.folder, name);
    FILE *file = fopen(path, "rb");
    if (file == NULL) return 0u;
    const long len = fseek(file, 0, SEEK_END) == 0 ? ftell(file) : -1;
    if (len < 176 || len > (long)TAG_PATCH_MAX || (len & 3) != 0 || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return 0u;
    }
    const uint32_t size = (uint32_t)len;
    uint8_t *buf = (uint8_t *)malloc(size);
    if (buf == NULL) { fclose(file); return 0u; }
    const bool read_ok = fread(buf, 1u, size, file) == size;
    fclose(file);
    if (!read_ok) { free(buf); return 0u; }

    bool seen[3] = {false, false, false};
    uint32_t rec_offs[16];
    uint32_t count = 0u;
    uint32_t header_end = 0u;
    bool ok = false;
    for (uint32_t p = 0u; p + 8u <= size && count < 16u; p += 8u, ++count) {
        int32_t mot;
        uint32_t rec_off;
        memcpy(&mot, buf + p, 4u);
        memcpy(&rec_off, buf + p + 4u, 4u);
        if (mot < 0) {
            ok = (mot == -1);
            header_end = p + 4u;
            break;
        }
        if ((uint32_t)mot >= 1024u || (rec_off & 3u) != 0u || size < 176u || rec_off > size - 176u) break;
        bool overlap = false;
        for (uint32_t j = 0u; j < count; ++j) {
            if (rec_off < rec_offs[j] + 176u && rec_offs[j] < rec_off + 176u) { overlap = true; break; }
        }
        if (overlap) break;
        rec_offs[count] = rec_off;
        bool channels_ok = true;
        for (uint32_t ch = 0u; ch < 44u; ++ch) {
            uint32_t off;
            memcpy(&off, buf + rec_off + 4u * ch, 4u);
            if (off == 0u || off >= size) { channels_ok = false; break; }
        }
        if (!channels_ok) break;
        for (uint32_t r = 0u; r < 3u; ++r)
            if ((uint32_t)mot == required[r]) seen[r] = true;
    }
    for (uint32_t j = 0u; ok && j < count; ++j)
        if (rec_offs[j] < header_end) ok = false;
    if (!ok || !seen[0] || !seen[1] || !seen[2]) { free(buf); return 0u; }

    const uint32_t base = recomp_runner_alloc(size, 4u);
    if (base == 0u) { free(buf); return 0u; }
    memcpy(recomp_memory(base, size), buf, size);
    free(buf);
    for (uint32_t p = 0u; ; p += 8u) {
        const int32_t mot = (int32_t)*recomp_memory_u32(base + p);
        if (mot < 0) break;
        const uint32_t rec = base + *recomp_memory_u32(base + p + 4u);
        for (uint32_t ch = 0u; ch < 44u; ++ch) {
            uint32_t *slot = recomp_memory_u32(rec + 4u * ch);
            *slot += base;
        }
    }
    return base;
}

static void write_tag_throw_row(uint32_t dst, uint8_t partner, uint16_t mv, uint16_t pmv, float dist)
{
    memset(recomp_memory(dst, TAG_ROW), 0, TAG_ROW);
    *recomp_memory(dst, 1u) = partner;
    christie_put_u16(dst + 2u, mv);
    christie_put_u16(dst + 4u, pmv);
    memcpy(recomp_memory(dst + 8u, 4u), &dist, 4u);
}

/* Christie's generic (4P+K+H) and special+generic (66P+K+H) tag-throw tables,
   plus Helena's TAG_THROWS[0] prepended with her Christie pair throw. */
static void install_tag_throws(void)
{
    ChristieAssets *const a = &christie.assets;
    const uint32_t generic = recomp_runner_alloc(2u * TAG_ROW, 4u);
    if (generic != 0u) {
        write_tag_throw_row(generic, 0xffu, TAG_THROW_MOVE, GENERIC_PARTNER, 4.5f);
        write_tag_throw_row(generic + TAG_ROW, 0xffu, 0xffffu, 0xffffu, 0.0f);
        a->tag_throws_generic = generic;
    }
    if (a->tag_patch_ch != 0u) {
        const uint32_t special = recomp_runner_alloc(3u * TAG_ROW, 4u);
        if (special != 0u) {
            write_tag_throw_row(special, HELENA, TAG_PAIR_CH_MOVE, TAG_PAIR_CH_PARTNER, -2.5f);
            write_tag_throw_row(special + TAG_ROW, 0xffu, TAG_THROW_MOVE, GENERIC_PARTNER, 4.5f);
            write_tag_throw_row(special + 2u * TAG_ROW, 0xffu, 0xffffu, 0xffffu, 0.0f);
            a->tag_throws_special = special;
        }
    }
    if (a->helena_tag_throw && a->tag_patch_hc != 0u) {
        const uint32_t tbl0 = *recomp_memory_u32(TAG_THROWS);
        const uint32_t disc = tbl0 != 0u ? *recomp_memory_u32(tbl0 + HELENA * 4u) : 0u;
        if (disc != 0u) {
            uint32_t rows = 0u;
            while (rows < 16u && christie_get_u16(disc + rows * TAG_ROW + 2u) != 0xffffu) ++rows;
            if (rows < 16u) {
                const uint32_t stock_bytes = (rows + 1u) * TAG_ROW;
                const uint32_t list = recomp_runner_alloc(TAG_ROW + stock_bytes, 4u);
                if (list != 0u) {
                    write_tag_throw_row(list, CHRISTIE, TAG_PAIR_HC_MOVE, TAG_PAIR_HC_PARTNER, 5.1f);
                    memcpy(recomp_memory(list + TAG_ROW, stock_bytes), recomp_memory(disc, stock_bytes), stock_bytes);
                    a->disc_helena_tag_throws = disc;
                    a->helena_tag_throws = list;
                }
            }
        }
    }
}

static uint32_t utf16_end(const uint8_t *blob, size_t size, uint32_t off, uint32_t header)
{
    if (off < header || off > size - 2u || (off & 1u) != 0u) return 0u;
    for (uint32_t pos = off; pos + 2u <= size; pos += 2u)
        if (christie_buf_u16(blob, pos) == 0u) return pos;
    return 0u;
}

static bool valid_move_seq_off(const uint8_t *blob, size_t size, uint32_t off, uint32_t header)
{
    if (off < header + 2u || off > size - 2u || (off & 1u) != 0u) return false;
    if (christie_buf_u16(blob, off) == 0xffffu) return false;
    for (uint32_t pos = off; pos >= header + 2u; pos -= 2u)
        if (christie_buf_u16(blob, pos - 2u) == 0xffffu) return true;
    return false;
}

/* Her DOA3 Pause / Exercise command list from command_list.bin. */
static void install_command_list(void)
{
    uint8_t *blob = (uint8_t *)malloc(CMD_LIST_MAX + 1u);
    if (blob == NULL) return;
    char path[1100];
    snprintf(path, sizeof path, "%s/command_list.bin", christie.folder);
    FILE *file = fopen(path, "rb");
    const size_t size = file != NULL ? fread(blob, 1u, CMD_LIST_MAX + 1u, file) : 0u;
    if (file != NULL) fclose(file);
    if (size < CMD_LIST_HEADER || size > CMD_LIST_MAX || (size & 3u) != 0u) { free(blob); return; }

    const uint8_t flags = blob[7];
    if (flags > 1u) { free(blob); return; }
    const uint32_t header = flags != 0u ? CMD_LIST_HEADER_RUNNING : CMD_LIST_HEADER;
    if (size < header) { free(blob); return; }

    uint32_t page_offs[7], title_off;
    memcpy(page_offs, blob + 8u, sizeof page_offs);
    memcpy(&title_off, blob + 36u, 4u);
    if (!utf16_end(blob, size, title_off, header)) { free(blob); return; }

    uint32_t running_offs[CONTINUE_LANGS];
    if (flags != 0u) {
        memcpy(running_offs, blob + CMD_LIST_HEADER, sizeof running_offs);
        for (uint32_t lang = 0u; lang < CONTINUE_LANGS; ++lang)
            if (!utf16_end(blob, size, running_offs[lang], header)) { free(blob); return; }
    }

    for (uint32_t p = 0u; p < 7u; ++p) {
        const uint32_t count = blob[p];
        if (count == 0u) {
            if (page_offs[p] != 0u) { free(blob); return; }
            continue;
        }
        if (page_offs[p] < header || (page_offs[p] & 3u) != 0u ||
            page_offs[p] > size || count * CMD_LIST_ENTRY > size - page_offs[p]) {
            free(blob);
            return;
        }
        const uint32_t page_end = page_offs[p] + count * CMD_LIST_ENTRY;
        for (uint32_t q = 0u; q < p; ++q) {
            if (blob[q] == 0u) continue;
            const uint32_t other_end = page_offs[q] + blob[q] * CMD_LIST_ENTRY;
            if (page_offs[p] < other_end && page_offs[q] < page_end) {
                free(blob);
                return;
            }
        }
        for (uint32_t j = 0u; j < count; ++j) {
            const uint32_t entry = page_offs[p] + j * CMD_LIST_ENTRY;
            static const uint32_t str_fields[4] = {0u, 4u, 12u, 16u};
            for (uint32_t f = 0u; f < 4u; ++f) {
                uint32_t off;
                memcpy(&off, blob + entry + str_fields[f], 4u);
                if (off != 0u && !utf16_end(blob, size, off, header)) { free(blob); return; }
            }
            for (uint32_t m = 0u; m < 6u; ++m) {
                uint32_t off;
                memcpy(&off, blob + entry + 20u + m * 4u, 4u);
                if (off != 0u && !valid_move_seq_off(blob, size, off, header)) { free(blob); return; }
            }
        }
    }

    const uint32_t base = recomp_runner_alloc((uint32_t)size, 4u);
    if (base == 0u) { free(blob); return; }
    memcpy(recomp_memory(base, size), blob, size);
    if (flags != 0u) {
        for (uint32_t lang = 0u; lang < CONTINUE_LANGS; ++lang)
            *recomp_memory_u32(base + CMD_LIST_HEADER + lang * 4u) = base + running_offs[lang];
        christie.assets.cmd_list_running_sit = base + CMD_LIST_HEADER;
    }
    for (uint32_t p = 0u; p < 7u; ++p) {
        const uint32_t count = blob[p];
        if (count == 0u) continue;
        *recomp_memory_u32(base + 8u + p * 4u) = base + page_offs[p];
        for (uint32_t j = 0u; j < count; ++j) {
            const uint32_t entry = base + page_offs[p] + j * CMD_LIST_ENTRY;
            static const uint32_t ptr_fields[10] = {0u, 4u, 12u, 16u, 20u, 24u, 28u, 32u, 36u, 40u};
            for (uint32_t f = 0u; f < 10u; ++f) {
                uint32_t *slot = recomp_memory_u32(entry + ptr_fields[f]);
                if (*slot != 0u) *slot += base;
            }
            *recomp_memory(entry + 44u, 1u) = 0u;
        }
    }
    christie.assets.cmd_list_counts = base;
    christie.assets.cmd_list_pages = base + 8u;
    christie.assets.cmd_list_title = base + title_off;
    christie.assets.has_command_list = true;
    free(blob);
}

/* DOA2U measures DOA3's @+3 spacing (0xba670), but its text escape parser
   (0xacea0) does not draw it correctly. Keep existing imports usable. */
static const uint16_t spaced_ellipsis[] = {'.', '@', '+', '3', '.', '@', '+', '3', '.'};

/* 20 win/intro pose rows (9 Christie + 1 Helena tag per list) followed by both
   Continue lines (rows 20 and 21). Validate every offset before relocating. */
static void install_pose_subtitles(void)
{
    const uint32_t base = install_table("subtitles.bin", SUBTITLE_BYTES);
    if (!base) return;
    uint8_t *blob = recomp_memory(base, SUBTITLE_BYTES);
    bool win_end[SUBTITLE_BYTES / 2u] = {false};
    bool shared = false;
    for (unsigned i = 0; i < SUBTITLE_ROWS; ++i) {
        const uint32_t row = base + i * SUBTITLE_ROW;
        for (unsigned lang = 0; lang < CONTINUE_LANGS; ++lang) {
            const uint32_t off = *recomp_memory_u32(row + 4u * lang);
            const uint32_t end = utf16_end(blob, SUBTITLE_BYTES, off, SUBTITLE_ROWS * SUBTITLE_ROW);
            if (!end) return;
            if (i < 10u) {
                if (end - off >= sizeof spaced_ellipsis &&
                    memcmp(blob + end - sizeof spaced_ellipsis, spaced_ellipsis, sizeof spaced_ellipsis) == 0)
                    win_end[end / 2u] = true;
            } else if (win_end[end / 2u]) shared = true;
        }
    }
    /* An intro or Continue row can share even a suffix of a victory string. */
    uint32_t win_base = base;
    if (shared) {
        win_base = recomp_runner_alloc(SUBTITLE_BYTES, 2u);
        if (!win_base) return;
        memcpy(recomp_memory(win_base, SUBTITLE_BYTES), blob, SUBTITLE_BYTES);
    }
    static const uint16_t plain[] = {'.', '.', '.', 0};
    for (uint32_t end = 0; end < SUBTITLE_BYTES / 2u; ++end)
        if (win_end[end]) memcpy(recomp_memory(win_base + end * 2u - (uint32_t)sizeof spaced_ellipsis,
                                               sizeof plain), plain, sizeof plain);
    for (unsigned i = 0; i < SUBTITLE_ROWS; ++i) {
        const uint32_t row = base + i * SUBTITLE_ROW;
        for (unsigned lang = 0; lang < CONTINUE_LANGS; ++lang) {
            uint32_t *off = recomp_memory_u32(row + 4u * lang);
            *off += i < 10u ? win_base : base;
        }
    }
    christie.assets.continue_sub[0] = base + (SUBTITLE_ROWS - 2u) * SUBTITLE_ROW;
    christie.assets.continue_sub[1] = base + (SUBTITLE_ROWS - 1u) * SUBTITLE_ROW;
    for (unsigned i = 0; i < 2u; ++i) {
        christie.assets.pose_subs[i] = base + i * 10u * SUBTITLE_ROW;
        const uint32_t partner = christie.assets.pose_subs[i] + 9u * SUBTITLE_ROW;
        if (christie.assets.helena_poses) {
            const uint32_t size = (subtitle_lists[i].rows + 1u) * SUBTITLE_ROW;
            const uint32_t list = recomp_runner_alloc(SUBTITLE_ROW + size, 4u);
            if (list) {
                memcpy(recomp_memory(list, SUBTITLE_ROW), recomp_memory(partner, SUBTITLE_ROW), SUBTITLE_ROW);
                memcpy(recomp_memory(list + SUBTITLE_ROW, size), recomp_memory(subtitle_lists[i].helena, size), size);
                christie.assets.helena_subs[i] = list;
            }
        }
        christie_put_u16(partner + 24u, 0xffffu);
    }
}

static uint32_t install_dummy(void)
{
    const uint32_t data = install_table("dummy.bin", 8u + COMBOS * 20u);
    if (!data || (*recomp_memory_u32(data) & 0xffffu) >= 0xfcu ||
        (*recomp_memory_u32(data) >> 16) >= 0xfcu) return 0u;
    const uint32_t list = recomp_runner_alloc(8u + COMBOS * 8u, 4u);
    if (!list) return 0u;
    memcpy(recomp_memory(list, 8u), recomp_memory(data, 8u), 8u);
    for (uint32_t i = 0; i < COMBOS; ++i) {
        const uint32_t src = data + 8u + i * 20u, dst = list + 8u + i * 8u;
        if (*recomp_memory_u32(src) >= 0xfcu || (*recomp_memory_u32(src + 16u) >> 16) != 0u) return 0u;
        *recomp_memory_u32(dst) = *recomp_memory_u32(src);
        *recomp_memory_u32(dst + 4u) = src + 4u;
    }
    return list;
}

static bool helena_tag_rows_ok(const uint8_t *buf, uint32_t h0, uint32_t h21,
    uint32_t first_row, const uint16_t *mots, uint32_t count)
{
    const uint32_t hdr_bytes = HELENA_BIN_SECTIONS * 4u;
    for (uint32_t i = 0u; i < count; ++i) {
        const uint16_t mot = christie_buf_u16(buf, h0 + (first_row + i) * 8u);
        const uint32_t scr = christie_buf_u32(buf, h21 + (uint32_t)mots[i] * 4u);
        if (mot != mots[i] || scr < hdr_bytes || scr > h0 - 2u || (scr & 1u) != 0u)
            return false;
    }
    return true;
}

/* Validate Helena's extended DOA2U move bank structurally rather than by a
   single byte length, so SFX-only script changes (e.g. dropping DOA3 0x58)
   do not silently disable tag poses and her Christie pair throw. */
static bool inspect_helena_bin(bool *has_tag_throw)
{
    *has_tag_throw = false;
    char path[1100];
    uint32_t room = 0u;
    if (!file_of(HELENA_BIN_ID, path, sizeof path, &room)) return false;
    FILE *file = fopen(path, "rb");
    if (file == NULL) return false;
    const long len = fseek(file, 0, SEEK_END) == 0 ? ftell(file) : -1;
    const uint32_t hdr_bytes = HELENA_BIN_SECTIONS * 4u;
    if (len < (long)hdr_bytes || len > (long)room || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return false;
    }
    const uint32_t size = (uint32_t)len;
    uint8_t *buf = (uint8_t *)malloc(size);
    if (buf == NULL) { fclose(file); return false; }
    const bool read_ok = fread(buf, 1u, size, file) == size;
    fclose(file);
    if (!read_ok) { free(buf); return false; }

    bool ok = false;
    bool ext = false;
    const uint32_t h0 = christie_buf_u32(buf, 0u);
    const uint32_t h6 = christie_buf_u32(buf, 6u * 4u);
    const uint32_t h20 = christie_buf_u32(buf, 20u * 4u);
    const uint32_t h21 = christie_buf_u32(buf, 21u * 4u);
    const uint32_t legacy_moves = HELENA_TAG_FIRST + HELENA_TAG_MOVES;
    const uint32_t ext_moves = legacy_moves + HELENA_TAG_THROW_MOVES;
    uint32_t moves = 0u;
    if (h0 >= hdr_bytes + 2u && (h0 & 3u) == 0u && h0 < size &&
        h21 >= hdr_bytes && (h21 & 3u) == 0u) {
        if (h20 == h0 + (legacy_moves + 1u) * 8u && size == h20 + legacy_moves * 12u) {
            moves = legacy_moves;
        } else if (h20 == h0 + (ext_moves + 1u) * 8u && size == h20 + ext_moves * 12u) {
            moves = ext_moves;
            ext = true;
        }
    }
    const uint32_t max_mot = ext ? HELENA_TAG_THROW_MOT2 : HELENA_TAG_INTRO_MOT;
    if (moves != 0u && h21 + (max_mot + 1u) * 4u <= size) {
        static const uint16_t tag_mots[2] = {HELENA_TAG_INTRO_MOT, HELENA_TAG_WIN_MOT};
        static const uint16_t throw_mots[3] = {
            HELENA_TAG_THROW_MOT0, HELENA_TAG_THROW_MOT1, HELENA_TAG_THROW_MOT2
        };
        ok = helena_tag_rows_ok(buf, h0, h21, HELENA_TAG_FIRST, tag_mots, HELENA_TAG_MOVES);
        if (ok && ext) {
            ok = helena_tag_rows_ok(buf, h0, h21, legacy_moves, throw_mots, HELENA_TAG_THROW_MOVES);
            if (ok) {
                const uint32_t s6_slot = buf[h0 + legacy_moves * 8u + 4u];
                const uint32_t s6_slot_v = buf[h0 + (legacy_moves + 1u) * 8u + 4u];
                ok = s6_slot == s6_slot_v && h6 >= hdr_bytes && (h6 & 3u) == 0u &&
                    h6 < h0 && (h0 - h6) / 24u >= s6_slot + 2u;
                for (uint32_t k = 0u; ok && k < s6_slot; ++k)
                    ok = christie_buf_u32(buf, h6 + k * 24u + 8u) != 0xffffffffu;
                if (ok) {
                    const uint32_t dmg_off = christie_buf_u32(buf, h6 + s6_slot * 24u + 8u);
                    const uint32_t term = christie_buf_u32(buf, h6 + (s6_slot + 1u) * 24u + 8u);
                    ok = term == 0xffffffffu &&
                        dmg_off >= h6 + (s6_slot + 2u) * 24u && dmg_off < h0 &&
                        memchr(buf + dmg_off, 0xff, h0 - dmg_off) != NULL;
                }
            }
        }
    }
    free(buf);
    if (ok) *has_tag_throw = ext;
    return ok;
}

static void install_tag_poses(void)
{
    static const uint16_t pairs[4][3] = {
        {HELENA, 0x1c1u, 0xe1u}, {CHRISTIE, 0xe1u, 0x1c1u},
        {HELENA, 0x1c2u, 0xe2u}, {CHRISTIE, 0xe2u, 0x1c2u}
    };
    bool has_tag_throw;
    if (file_size(HELENA_MOT_ID) != HELENA_MOT_BYTES || !inspect_helena_bin(&has_tag_throw))
        return;
    for (unsigned i = 0; i < 4u; ++i)
        if (memcmp(recomp_memory(christie.assets.pose_lists + TAG_POSE_OFFSET + 16u * i, sizeof pairs[i]),
                   pairs[i], sizeof pairs[i]) != 0) return;
    christie.assets.helena_poses = true;
    christie.assets.helena_tag_throw = (has_tag_throw && christie.assets.tag_patch_hc != 0u);
    for (unsigned t = 0; t < 2u; ++t) {
        for (unsigned lead = 0; lead < 2u; ++lead) {
            const uint32_t size = (lead ? tag_poses[t].rows + 1u : 1u) * 16u;
            const uint32_t list = recomp_runner_alloc(size + 16u, 4u);
            if (!list) continue;
            memcpy(recomp_memory(list, 16u),
                   recomp_memory(christie.assets.pose_lists + TAG_POSE_OFFSET + (2u * t + lead) * 16u, 16u), 16u);
            memcpy(recomp_memory(list + 16u, size),
                   recomp_memory(lead ? tag_poses[t].helena : tag_poses[t].empty, size), size);
            christie.assets.tag_pose_lists[t][lead] = list;
        }
    }
}

void recomp_christie_install_assets(void)
{
    memset(&christie.assets, 0, sizeof christie.assets);
    if (christie.costumes == 0u) return;
    ChristieAssets *const a = &christie.assets;
    christie_records_init();
    a->collision_list = install_collisions();
    a->ko_replay_list = recomp_runner_alloc(4u, 4u);
    static const uint32_t req_ch[3] = {0x2bcu, 0x2bdu, 0x2beu};
    static const uint32_t req_hc[3] = {0x2cbu, 0x2ccu, 0x2cdu};
    a->tag_patch_ch = install_tag_patch("tag_ch.mot", req_ch);
    a->tag_patch_hc = install_tag_patch("tag_hc.mot", req_hc);
    a->launch_rows = install_table("launches.bin", LAUNCH_BYTES);
    for (unsigned i = 0; a->launch_rows && i < LAUNCH_BYTES; i += 12u)
        if (*recomp_memory(a->launch_rows + i + 8u, 1u) >= 5u) a->launch_rows = 0u;
    a->rumble_list = install_table("rumble.bin", RUMBLE_ROWS * RUMBLE_ROW_SIZE);
    a->dummy_actions = install_dummy();
    a->pose_lists = install_table("poses.bin", POSE_BYTES);
    if (a->pose_lists && (*recomp_memory_u32(a->pose_lists + 12u) != 0xffff00ffu ||
                          *recomp_memory_u32(a->pose_lists + 68u) != 0xffff00ffu ||
                          *recomp_memory_u32(a->pose_lists + 104u) != 0xffff00ffu ||
                          *recomp_memory_u32(a->pose_lists + 140u) != 0xffff00ffu ||
                          *recomp_memory_u32(a->pose_lists + TAG_POSE_OFFSET - POSE_ROW) != 2u))
        a->pose_lists = 0u;
    if (a->pose_lists) install_tag_poses();
    install_tag_throws();
    a->pose_cameras = a->pose_lists ? a->pose_lists + POSE_LIST_BYTES : christie_install_pose_cameras();
    a->helena_pose_cameras = a->helena_poses ? christie_install_helena_pose_cameras() : 0u;
    a->win_cameras = christie_install_win_cameras();
    if (!christie_install_cameras()) {
        memset(a->her_tables, 0, sizeof a->her_tables);
        memset(a->her_camera_added, 0, sizeof a->her_camera_added);
        a->move_cameras = 0u;
        a->helena_move_cameras = 0u;
        a->preview_cameras = false;
    }
    a->voice_partition = install_voice_partition();
    install_pose_subtitles();
    install_command_list();
    a->panel_rects = install_panel_rects();
    /* The textures of her Character Select icons, one per video mode. */
    recomp_runner_sprite_cell(RECOMP_RUNNER_SPRITE_CHRISTIE_TEAM_ICON, 0x40001u, 0, TEAM_ICON_TOP,
        TEAM_ICON_WIDTH, TEAM_ICON_TOP + TEAM_ICON_HEIGHT);
    recomp_runner_sprite_cell(RECOMP_RUNNER_SPRITE_CHRISTIE_TEAM_ICON_ALT, 0x40004u, 0, TEAM_ICON_TOP,
        TEAM_ICON_WIDTH, TEAM_ICON_TOP + TEAM_ICON_HEIGHT);
    uint32_t *argb = (uint32_t *)malloc(2u * FACE_SIZE * FACE_SIZE * sizeof(uint32_t));
    if (argb == NULL) return;
    bool ok = true;
    for (unsigned set = 0u; set < 2u; ++set) {
        char path[1100];
        snprintf(path, sizeof path, "%s/face%u.argb", christie.folder, set);
        FILE *file = fopen(path, "rb");
        const size_t pixels = FACE_SIZE * FACE_SIZE;
        const bool read = file != NULL && fread(argb + set * pixels, 4u, pixels, file) == pixels;
        if (file != NULL) fclose(file);
        if (!read) { ok = false; break; }
    }
    if (ok) {
        for (unsigned set = 0u; set < 2u; ++set) {
            const unsigned slot = set == 0u ? RECOMP_RUNNER_SPRITE_CHRISTIE_FACE : RECOMP_RUNNER_SPRITE_CHRISTIE_FACE_ALT;
            recomp_runner_sprite_argb(slot, FACE_LOG_SIZE, FACE_LOG_SIZE, argb + set * FACE_SIZE * FACE_SIZE);
            recomp_runner_sprite_size(slot, FACE_SIZE, FACE_ROWS);
            christie_record_face(set, argb + set * FACE_SIZE * FACE_SIZE);
        }
        a->faces = true;
    }
    free(argb);
}

/* Her file lists and faces, or the disc's (Kasumi's) again when she is off. */
void christie_write_lists(void)
{
    const ChristieAssets *const a = &christie.assets;
    const bool on = christie.enabled;
    for (unsigned set = 0u; set < 2u; ++set) {
        const uint32_t table = set == 0u ? FACE_TABLE : FACE_TABLE_ALT;
        *recomp_memory_u32(table + 4u * CHRISTIE) = on && a->faces
            ? recomp_runner_sprite_id(set == 0u ? RECOMP_RUNNER_SPRITE_CHRISTIE_FACE : RECOMP_RUNNER_SPRITE_CHRISTIE_FACE_ALT)
            : *recomp_memory_u32(table + 4u * KASUMI);
    }
    const bool own_sounds = on && christie.sound_bank;
    christie_put_u16(BANKS + CHRISTIE * 2u, own_sounds ? BANK : DISC_BANK);
    christie_put_u16(BANK_FILES + BANK_INDEX * 2u, own_sounds ? SOUND_BANK_ID : DISC_BANK_FILE);
    static const uint16_t her_break[3] = {0x1801u, 0x1801u, 0x1801u};
    static const uint16_t disc_break[3] = {0x1000u, 0x1000u, 0x1000u};
    static const uint16_t her_stage[6] = {0x1806u, 0x1819u, 0x1819u, 0x1806u, 0x1819u, 0x1819u};
    static const uint16_t disc_stage[6] = {0x1001u, 0x100cu, 0x100cu, 0x1001u, 0x100cu, 0x100cu};
    for (uint32_t i = 0u; i < 3u; ++i) christie_put_u16(SHOUT_BREAK + i * 2u, (own_sounds ? her_break : disc_break)[i]);
    for (uint32_t i = 0u; i < 6u; ++i) christie_put_u16(SHOUT_STAGE + i * 2u, (own_sounds ? her_stage : disc_stage)[i]);
    *recomp_memory_u32(COLLISIONS + CHRISTIE * 4u) = on && a->collision_list != 0u ? a->collision_list : DISC_COLLISIONS;
    christie_put_u16(AI_REPLY_MOVES + NO_RECORD * 2u, AI_REPLY_MOVE);
    christie_put_u16(AI_COMEBACK_MOVES + NO_RECORD * 2u, AI_COMEBACK_MOVE);
    if (a->panel_rects != 0u)
        *recomp_memory_u32(SPRITE_GROUPS + PANEL_GROUP * 4u) = on ? a->panel_rects : a->disc_panel_rects;
    static const struct { uint32_t table, offset, empty; } poses[] = {
        {0x6ad958u, 0u, 0x6ad954u}, {0x6adcf0u, 16u, 0x6adce8u},
        {0x6adf00u, 72u, 0x6adefcu}, {0x6ae098u, 108u, 0x6adefcu}
    };
    for (unsigned i = 0; i < sizeof poses / sizeof poses[0]; ++i)
        *recomp_memory_u32(poses[i].table + 4u * CHRISTIE) =
            on && a->pose_lists ? a->pose_lists + poses[i].offset : poses[i].empty;
    for (unsigned i = 0; i < 2u; ++i) {
        *recomp_memory_u32(subtitle_lists[i].table + 4u * CHRISTIE) =
            on && a->pose_subs[i] ? a->pose_subs[i] : subtitle_lists[i].empty;
        if (a->helena_subs[i])
            *recomp_memory_u32(subtitle_lists[i].table + 4u * HELENA) =
                on ? a->helena_subs[i] : subtitle_lists[i].helena;
    }
    for (unsigned t = 0; t < 2u; ++t)
        for (unsigned lead = 0; lead < 2u; ++lead)
            if (a->tag_pose_lists[t][lead])
                *recomp_memory_u32(tag_poses[t].table + 4u * (lead ? HELENA : CHRISTIE)) =
                    on ? a->tag_pose_lists[t][lead] : (lead ? tag_poses[t].helena : tag_poses[t].empty);
    *recomp_memory_u32(POSE_CAMERAS + CHRISTIE * 4u) = on && a->pose_cameras != 0u ? a->pose_cameras : DISC_POSE_CAMERAS;
    if (a->helena_pose_cameras != 0u)
        *recomp_memory_u32(POSE_CAMERAS + HELENA * 4u) = on ? a->helena_pose_cameras : DISC_HELENA_POSE_CAMERAS;
    *recomp_memory_u32(WIN_CAMERAS + CHRISTIE * 4u) = on && a->win_cameras != 0u ? a->win_cameras : DISC_WIN_CAMERAS;
    *recomp_memory_u32(MOVE_CAMERAS + CHRISTIE * 4u) = on && a->move_cameras != 0u ? a->move_cameras : DISC_MOVE_CAMERAS;
    if (a->helena_move_cameras != 0u)
        *recomp_memory_u32(MOVE_CAMERAS + HELENA * 4u) = on ? a->helena_move_cameras : a->disc_helena_move_cameras;
    const uint32_t her_special = a->tag_throws_special != 0u ? a->tag_throws_special : a->tag_throws_generic;
    *recomp_memory_u32(*recomp_memory_u32(TAG_THROWS) + CHRISTIE * 4u) =
        on && her_special != 0u ? her_special : DISC_TAG_THROWS;
    *recomp_memory_u32(*recomp_memory_u32(TAG_THROWS + 8u) + CHRISTIE * 4u) =
        on && a->tag_throws_generic != 0u ? a->tag_throws_generic : DISC_TAG_THROWS;
    if (a->helena_tag_throws != 0u)
        *recomp_memory_u32(*recomp_memory_u32(TAG_THROWS) + HELENA * 4u) =
            on ? a->helena_tag_throws : a->disc_helena_tag_throws;
    const float distance = on ? 2.16f : 0.0f;
    christie_put_u16(TAG_PARTNER + CHRISTIE * 8u, on ? TAG_PARTNER_MOVE : 0xffffu);
    christie_put_u16(TAG_PARTNER + CHRISTIE * 8u + 2u, on ? TAG_PARTNER_MOVE + 1u : 0xffffu);
    memcpy(recomp_memory(TAG_PARTNER + CHRISTIE * 8u + 4u, 4u), &distance, 4u);
    christie_put_u16(ANTI_AIR_PUNCH_HOLDS + CHRISTIE * 2u, on ? ANTI_AIR_PUNCH_HOLD : 0xffffu);
    christie_put_u16(ANTI_AIR_KICK_HOLDS + CHRISTIE * 2u, on ? ANTI_AIR_KICK_HOLD : 0xffffu);
    if (a->her_tables[0] != 0u)
        for (uint32_t t = 0u; t < CAMERA_TABLES; ++t) {
            *recomp_memory_u32(CAMERA_SCRIPT_COUNT + 8u * t) = a->disc_tables[t][0] + (on ? a->her_camera_added[t] : 0u);
            *recomp_memory_u32(CAMERA_SCRIPTS + 8u * t) = on ? a->her_tables[t] : a->disc_tables[t][1];
        }
    *recomp_memory_u32(PREVIEW_CAMERA + CHRISTIE * 4u) = !on ? GENERIC_CAMERA
        : a->preview_cameras ? a->disc_tables[0][0] : *recomp_memory_u32(PREVIEW_CAMERA + HELENA * 4u);
    *recomp_memory_u32(PREVIEW_CONFIRM_CAMERA + CHRISTIE * 4u) = !on ? GENERIC_CAMERA
        : a->preview_cameras ? a->disc_tables[0][0] + 1u : CONFIRM_CAMERA;
    if (!on) {
        uint32_t *row = recomp_memory_u32(FILE_LISTS + CHRISTIE * 8u);
        memcpy(row, recomp_memory_u32(FILE_LISTS + KASUMI * 8u), 8u);
        *recomp_memory(COSTUME_ROWS + CHRISTIE, 1u) = *recomp_memory(COSTUME_TOTAL + CHRISTIE, 1u) = 1u;
        *recomp_memory_u32(COSTUME_IDS + CHRISTIE * 4u) = DISC_COSTUME_IDS;
        *recomp_memory_u32(ROW_SIZES + CHRISTIE * 4u) = DISC_ROW_SIZES;
    }
}

/* extra_costumes extends these base tables at boot. Grid rebuilds must keep the extended tables. */
void recomp_christie_set_enabled(bool on)
{
    christie.enabled = on && christie.costumes != 0u;
    if (!christie.enabled) return;
    uint32_t *row = recomp_memory_u32(FILE_LISTS + CHRISTIE * 8u);
    for (unsigned i = 0u; i < 3u; ++i) {
        christie_put_u16(LISTS + i * 4u, FIRST_ID);
        christie_put_u16(LISTS + i * 4u + 2u, (uint16_t)(FIRST_ID + 1u + i));
    }
    for (unsigned i = 0u; i < 2u * christie.costumes; ++i)
        christie_put_u16(LISTS + 12u + i * 2u, (uint16_t)(FIRST_COSTUME_ID + i));
    for (unsigned i = 0u; i < MAX_COSTUMES; ++i) {
        *recomp_memory(ID_LIST + i, 1u) = (uint8_t)i;
        *recomp_memory(SIZE_LIST + i, 1u) = 1u;
    }
    row[0] = LISTS;
    row[1] = LISTS + 12u;
    *recomp_memory(COSTUME_ROWS + CHRISTIE, 1u) = *recomp_memory(COSTUME_TOTAL + CHRISTIE, 1u) = (uint8_t)christie.costumes;
    *recomp_memory_u32(COSTUME_IDS + CHRISTIE * 4u) = ID_LIST;
    *recomp_memory_u32(ROW_SIZES + CHRISTIE * 4u) = SIZE_LIST;
}

bool recomp_christie_costume_file(uint16_t file_id, char *path, size_t size)
{
    uint32_t room;
    return christie.enabled && file_id >= FIRST_COSTUME_ID && file_of(file_id, path, size, &room);
}

void recomp_christie_set_matched(bool on)
{
    recomp_christie_set_enabled(on);
    christie_write_lists();
}

bool recomp_christie_cat(unsigned costume, char *path, size_t size)
{
    return costume < christie.costumes && snprintf(path, size, "%s/cos%02u.cat", christie.folder, costume) < (int)size;
}

/* The common motions and scripts are the disc's with hers added past the end,
   and the game keeps them loaded across matches: they stay hers while she is
   installed, whichever way recomp_christie_set_matched has her. */
static bool serves(uint16_t id)
{
    return christie.enabled || (christie.costumes != 0u && (id == COMMON_MOTIONS_ID || id == COMMON_SCRIPTS_ID));
}

static void start_read(void)
{
    const uint32_t esp = recomp_runtime.registers.esp;
    const uint16_t id = christie_get_u16(esp + 4u);
    char path[1100];
    uint32_t room;
    if (!serves(id) || !file_of(id, path, sizeof path, &room) ||
        ((id == HELENA_BIN_ID || id == HELENA_MOT_ID) && !christie.assets.helena_poses) ||
        (id == COMMON_MOTIONS_ID && !christie.common_motions) ||
        (id == COMMON_SCRIPTS_ID && (!christie.common_scripts || !christie.common_motions))) {
        sub_000D6F60();
        return;
    }
    const uint32_t buffer = *recomp_memory_u32(esp + 8u), size_out = *recomp_memory_u32(esp + 12u);
    const uint32_t size = file_size(id), sectors = (size + SECTOR - 1u) / SECTOR * SECTOR;
    FILE *file = size != 0u ? fopen(path, "rb") : NULL;
    uint8_t *target = sectors != 0u ? recomp_memory(buffer, sectors) : NULL;
    const bool ok = file != NULL && target != NULL && fread_guest(target, size, file);
    if (file != NULL) fclose(file);
    if (!ok) {
        fprintf(stderr, "recomp christie: cannot read %s\n", path);
        if (size_out != 0u) *recomp_memory_u32(size_out) = 0u;
        kernel_return_caller_cleanup(0xffffffffu);
        return;
    }
    memset(target + size, 0, sectors - size);
    if (size_out != 0u) *recomp_memory_u32(size_out) = sectors;
    kernel_return_caller_cleanup(READ_DONE_SLOT);
}

static void bank_alloc(void)
{
    sub_000D8500();
    if (christie.costumes == 0u || !christie.common_motions) return;
    uint32_t *data = recomp_memory_u32(COMMON_MOTION_DATA);
    if (xbox_HeapCheckpoint() == *data + DISC_COMMON_ROOM &&
        xbox_HeapAlloc(COMMON_ROOM - DISC_COMMON_ROOM, 4u) == *data + DISC_COMMON_ROOM)
        return;
    const uint32_t moved = xbox_HeapAlloc(COMMON_ROOM, 0x1000u);
    if (moved != 0u) *data = moved;
    else christie.common_motions = false;
}

RecompFunction recomp_christie_lookup_manual(uint32_t guest_address)
{
    if (guest_address == START_READ) return start_read;
    if (guest_address == BANK_ALLOC) return bank_alloc;
    RecompFunction fn = christie_lookup_ui(guest_address);
    if (fn == NULL) fn = christie_lookup_combat(guest_address);
    if (fn == NULL) fn = christie_lookup_records(guest_address);
    return fn != NULL ? fn : christie_lookup_online(guest_address);
}
