/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "adx_decoder.h"
#include "adx_encoder.h"
#include "mod_loader.h"
#include "atomic_file.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#include <process.h>
#include <sys/utime.h>
#define make_dir(p) _mkdir(p)
/* Mod paths are compared as strings, and the loader joins them with the host's
   separator. */
#define MOD_SEP "\\"
#else
#include <unistd.h>
#include <dirent.h>
#include <utime.h>
#include <fcntl.h>
#include <sys/resource.h>
#define make_dir(p) mkdir(p, 0777)
#define MOD_SEP "/"
#endif

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static uint32_t get32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static void write_file(const char *path, const void *data, size_t size)
{
    FILE *file = fopen(path, "wb");
    CHECK(file != NULL);
    if (file == NULL) return;
    fwrite(data, 1u, size, file);
    fclose(file);
}

static FILE *base_file;
static bool base_read(void *context, uint64_t offset, void *buffer, uint32_t length, uint32_t *read)
{
    (void)context;
    fseek(base_file, (long)offset, SEEK_SET);
    *read = (uint32_t)fread(buffer, 1u, length, base_file);
    return true;
}

/* An archive of three named entries: "aaa" (5 bytes), "bbb" (3000) and "ccc" (7). */
static void make_archive(const char *path)
{
    static uint8_t afs[4 * 2048 + 2048];
    memset(afs, 0, sizeof afs);
    memcpy(afs, "AFS\0", 4u);
    put32(afs + 4, 3u);
    const uint32_t offsets[3] = {2048u, 4096u, 8192u}, sizes[3] = {5u, 3000u, 7u};
    for (unsigned i = 0u; i < 3u; ++i) {
        put32(afs + 8 + 8 * i, offsets[i]);
        put32(afs + 12 + 8 * i, sizes[i]);
        memset(afs + offsets[i], 'a' + (int)i, sizes[i]);
    }
    put32(afs + 8 + 8 * 3, 8192u + 2048u - 3u * 48u);
    put32(afs + 12 + 8 * 3, 3u * 48u);
    uint8_t *names = afs + 8192u + 2048u - 3u * 48u;
    const char *n[3] = {"aaa.adx", "bbb.adx", "ccc.bin"};
    for (unsigned i = 0u; i < 3u; ++i) {
        strcpy((char *)names + 48 * i, n[i]);
        put32(names + 48 * i + 44, sizes[i]);
    }
    write_file(path, afs, sizeof afs);
}

static void test_archive_overlay(const char *root)
{
    char disc[512], mods[512], path[512];
    snprintf(disc, sizeof disc, "%s/disc", root);
    snprintf(mods, sizeof mods, "%s/mods", root);
    make_dir(disc);
    snprintf(path, sizeof path, "%s/doa2", disc);
    make_dir(path);
    snprintf(path, sizeof path, "%s/doa2/bgm.afs", disc);
    make_archive(path);
    snprintf(path, sizeof path, "%s/doa2/movie.sfd", disc);
    write_file(path, "original", 8u);
    make_dir(mods);
    /* Two mods: "b" replaces bbb by name; "a" replaces it too but loads first, and replaces ccc by index. */
    snprintf(path, sizeof path, "%s/a", mods); make_dir(path);
    snprintf(path, sizeof path, "%s/a/doa2", mods); make_dir(path);
    snprintf(path, sizeof path, "%s/a/doa2/bgm.afs", mods); make_dir(path);
    snprintf(path, sizeof path, "%s/a/doa2/bgm.afs/bbb.adx", mods); write_file(path, "AAAA", 4u);
    snprintf(path, sizeof path, "%s/a/doa2/bgm.afs/2_anything.bin", mods); write_file(path, "zz", 2u);
    snprintf(path, sizeof path, "%s/b", mods); make_dir(path);
    snprintf(path, sizeof path, "%s/b/doa2", mods); make_dir(path);
    snprintf(path, sizeof path, "%s/b/doa2/bgm.afs", mods); make_dir(path);
    snprintf(path, sizeof path, "%s/b/doa2/bgm.afs/bbb.wav.adx", mods); write_file(path, "unused", 6u);
    snprintf(path, sizeof path, "%s/b/doa2/bgm.afs/BBB.ADX", mods); write_file(path, "BBBBBBBBBB", 10u);
    snprintf(path, sizeof path, "%s/b/doa2/movie.sfd", mods); write_file(path, "modded!", 7u);
    snprintf(path, sizeof path, "%s/_off", mods); make_dir(path);
    snprintf(path, sizeof path, "%s/_off/doa2", mods); make_dir(path);
    snprintf(path, sizeof path, "%s/_off/doa2/movie.sfd", mods); write_file(path, "off", 3u);

    CHECK(recomp_mod_loader_install(mods, disc));
    CHECK(recomp_mod_loader_count() == 2u);
    CHECK(recomp_mod_loader_digest() != 0u);
    const char *replacement = recomp_mod_replacement("doa2/movie.sfd");
    CHECK(replacement != NULL && (strstr(replacement, "/b/") != NULL || strstr(replacement, "\\b\\") != NULL));
    CHECK(recomp_mod_overlay("doa2/bgm.afs", 1234u) == NULL); /* not the original's size */
    const RecompModOverlay *overlay = recomp_mod_overlay("doa2/bgm.afs", 4u * 2048u + 2048u);
    CHECK(overlay != NULL);
    if (overlay == NULL) return;

    snprintf(path, sizeof path, "%s/doa2/bgm.afs", disc);
    base_file = fopen(path, "rb");
    const uint64_t size = recomp_mod_overlay_size(overlay);
    uint8_t *data = calloc(1u, (size_t)size + 16u);
    uint32_t got = 0u;
    /* Read in odd pieces, across piece boundaries. */
    for (uint64_t at = 0u; at < size;) {
        uint32_t step = 0u;
        CHECK(recomp_mod_overlay_read(overlay, base_read, NULL, at, data + at, 777u, &step));
        if (step == 0u) break;
        at += step;
        got += step;
    }
    CHECK(got == size);
    CHECK(memcmp(data, "AFS\0", 4u) == 0 && get32(data + 4) == 3u);
    const uint32_t o0 = get32(data + 8), s0 = get32(data + 12), o1 = get32(data + 16), s1 = get32(data + 20),
                   o2 = get32(data + 24), s2 = get32(data + 28), on = get32(data + 32), sn = get32(data + 36);
    CHECK(s0 == 5u && memcmp(data + o0, "aaaaa", 5u) == 0);
    CHECK(s1 == 10u && memcmp(data + o1, "BBBBBBBBBB", 10u) == 0); /* the later mod's */
    CHECK(s2 == 2u && memcmp(data + o2, "zz", 2u) == 0);
    CHECK(o0 % 2048u == 0u && o1 % 2048u == 0u && o2 % 2048u == 0u && o0 < o1 && o1 < o2);
    CHECK(sn == 3u * 48u && strcmp((char *)data + on + 48, "bbb.adx") == 0 && get32(data + on + 48 + 44) == 10u);
    CHECK(on + sn <= size);
    uint32_t past = 99u;
    CHECK(recomp_mod_overlay_read(overlay, base_read, NULL, size, data, 10u, &past) && past == 0u);
    free(data);
    fclose(base_file);
    recomp_mod_loader_shutdown();
    CHECK(recomp_mod_loader_count() == 0u && recomp_mod_replacement("doa2/movie.sfd") == NULL);
}

static const RecompModSource *once_source;
static unsigned starts;
static const RecompModSource *on_start(const char *key, unsigned index, const RecompModSource *wanted)
{
    (void)key; (void)wanted;
    ++starts;
    return index == 2u ? once_source : NULL;
}

/* A disc extracted with its own upper-case names still finds its archives: keys
   are lower case and a POSIX host is case-sensitive. */
static void test_archive_case(const char *root)
{
    char disc[512], mods[512], path[512], archive[512];
    snprintf(disc, sizeof disc, "%s/case-disc", root);
    snprintf(mods, sizeof mods, "%s/case-mods", root);
    make_dir(disc);
    snprintf(path, sizeof path, "%s/DOA2", disc); make_dir(path);
    snprintf(archive, sizeof archive, "%s/DOA2/BGM.AFS", disc); make_archive(archive);
    make_dir(mods);
    snprintf(path, sizeof path, "%s/x", mods); make_dir(path);
    snprintf(path, sizeof path, "%s/x/doa2", mods); make_dir(path);
    snprintf(path, sizeof path, "%s/x/doa2/bgm.afs", mods); make_dir(path);
    snprintf(path, sizeof path, "%s/x/doa2/bgm.afs/aaa.adx", mods); write_file(path, "AAAAA", 5u);

    CHECK(recomp_mod_loader_install(mods, disc));
    CHECK(recomp_mod_loader_count() == 1u);
    const RecompModOverlay *overlay = recomp_mod_overlay("doa2/bgm.afs", 4u * 2048u + 2048u);
    CHECK(overlay != NULL);
    if (overlay == NULL) { recomp_mod_loader_shutdown(); return; }
    uint64_t offset = 0u;
    CHECK(recomp_mod_entry_offset("doa2/bgm.afs", 4u * 2048u + 2048u, 0u, &offset));
    base_file = fopen(archive, "rb");
    uint8_t probe[8] = {0};
    uint32_t got = 0u;
    CHECK(recomp_mod_overlay_read(overlay, base_read, NULL, offset, probe, 5u, &got) && memcmp(probe, "AAAAA", 5u) == 0);
    fclose(base_file);
    recomp_mod_loader_shutdown();
}

/* Two mod sets that put the same file in different entries read different
   archives, so their digests differ and netplay does not pair them. */
static void test_digest_entries(const char *root)
{
    static const char *const entries[2] = {"1.adx", "2.bin"};
    char disc[512], mods[512], path[512];
    uint64_t digests[2] = {0u, 0u};
    snprintf(disc, sizeof disc, "%s/digest-disc", root);
    make_dir(disc);
    snprintf(path, sizeof path, "%s/doa2", disc); make_dir(path);
    snprintf(path, sizeof path, "%s/doa2/bgm.afs", disc); make_archive(path);
    for (unsigned i = 0u; i < 2u; ++i) {
        snprintf(mods, sizeof mods, "%s/digest-mods-%u", root, i);
        make_dir(mods);
        snprintf(path, sizeof path, "%s/x", mods); make_dir(path);
        snprintf(path, sizeof path, "%s/x/doa2", mods); make_dir(path);
        snprintf(path, sizeof path, "%s/x/doa2/bgm.afs", mods); make_dir(path);
        snprintf(path, sizeof path, "%s/x/doa2/bgm.afs/%s", mods, entries[i]);
        write_file(path, "ZZZZ", 4u);
        CHECK(recomp_mod_loader_install(mods, disc));
        digests[i] = recomp_mod_loader_digest();
        CHECK(digests[i] != 0u);
        recomp_mod_loader_shutdown();
    }
    CHECK(digests[0] != digests[1]);
}

static void read_all(const RecompModOverlay *overlay, uint8_t *data, uint64_t size)
{
    for (uint64_t at = 0u; at < size;) {
        uint32_t step = 0u;
        CHECK(recomp_mod_overlay_read(overlay, base_read, NULL, at, data + at, 4096u, &step));
        if (step == 0u) break;
        at += step;
    }
}

/* Costume archives pair entries of one stem (a.xpr, a.cat): a mod file
   with an extension other than .wav replaces only the entry of its full name,
   and a .wav names no entry that is not an .adx. */
static void test_same_stem_entries(const char *root)
{
    static uint8_t afs[3 * 2048];
    memset(afs, 0, sizeof afs);
    memcpy(afs, "AFS\0", 4u);
    put32(afs + 4, 2u);
    const char *n[2] = {"a.xpr", "a.cat"};
    for (unsigned i = 0u; i < 2u; ++i) {
        put32(afs + 8 + 8 * i, 2048u * (i + 1u));
        put32(afs + 12 + 8 * i, 6u);
        memset(afs + 2048u * (i + 1u), 'x' + (int)i, 6u); /* xxxxxx, yyyyyy */
    }
    put32(afs + 8 + 8 * 2, 3u * 2048u - 2u * 48u);
    put32(afs + 12 + 8 * 2, 2u * 48u);
    for (unsigned i = 0u; i < 2u; ++i) strcpy((char *)afs + 3u * 2048u - 2u * 48u + 48 * i, n[i]);
    static const char *const sets[3][2] = {{"a.xpr", NULL}, {"A.XPR", "a.cat"}, {"a.wav", NULL}};
    for (unsigned s = 0u; s < 3u; ++s) {
        char disc[512], mods[512], path[512], archive[512];
        snprintf(disc, sizeof disc, "%s/stem-disc-%u", root, s);
        snprintf(mods, sizeof mods, "%s/stem-mods-%u", root, s);
        make_dir(disc);
        snprintf(path, sizeof path, "%s/doa2", disc); make_dir(path);
        snprintf(archive, sizeof archive, "%s/doa2/datahdd2.afs", disc);
        write_file(archive, afs, sizeof afs);
        make_dir(mods);
        snprintf(path, sizeof path, "%s/m", mods); make_dir(path);
        snprintf(path, sizeof path, "%s/m/doa2", mods); make_dir(path);
        snprintf(path, sizeof path, "%s/m/doa2/datahdd2.afs", mods); make_dir(path);
        snprintf(path, sizeof path, "%s/m/doa2/datahdd2.afs/%s", mods, sets[s][0]);
        write_file(path, "XPRXPRXPRX", 10u); /* larger than the original */
        if (sets[s][1] != NULL) {
            snprintf(path, sizeof path, "%s/m/doa2/datahdd2.afs/%s", mods, sets[s][1]);
            write_file(path, "CAT", 3u);
        }
        const bool installed = recomp_mod_loader_install(mods, disc);
        CHECK(installed || s == 2u); /* a .wav that names no entry leaves nothing to serve */
        const RecompModOverlay *overlay = recomp_mod_overlay("doa2/datahdd2.afs", sizeof afs);
        if (s == 2u) { CHECK(overlay == NULL); recomp_mod_loader_shutdown(); continue; }
        CHECK(overlay != NULL);
        if (overlay == NULL) { recomp_mod_loader_shutdown(); continue; }
        base_file = fopen(archive, "rb");
        const uint64_t size = recomp_mod_overlay_size(overlay);
        uint8_t *data = calloc(1u, (size_t)size);
        CHECK(data != NULL);
        if (data != NULL) read_all(overlay, data, size);
        fclose(base_file);
        if (data != NULL) {
            const uint32_t o0 = get32(data + 8), s0 = get32(data + 12), o1 = get32(data + 16), s1 = get32(data + 20);
            CHECK(s0 == 10u && o0 + s0 <= size && memcmp(data + o0, "XPRXPRXPRX", 10u) == 0);
            if (s == 0u) CHECK(s1 == 6u && o1 + s1 <= size && memcmp(data + o1, "yyyyyy", 6u) == 0);
            else CHECK(s1 == 3u && o1 + s1 <= size && memcmp(data + o1, "CAT", 3u) == 0);
        }
        free(data);
        recomp_mod_loader_shutdown();
    }
}

/* A reserved archive: every entry gets the same room, and a track assigned
   while the game runs plays from that entry's next start. */
static void test_reserved_slots(const char *root)
{
    char disc[512], mods[512], path[512], track[512];
    snprintf(disc, sizeof disc, "%s/disc2", root);
    snprintf(mods, sizeof mods, "%s/nomods", root);
    make_dir(disc);
    snprintf(path, sizeof path, "%s/doa2", disc);
    make_dir(path);
    snprintf(path, sizeof path, "%s/doa2/bgm.afs", disc);
    make_archive(path);
    snprintf(track, sizeof track, "%s/track.adx", root);
    write_file(track, "QQQQQQ", 6u);
    recomp_mod_loader_reserve("doa2/bgm.afs", 5000u);
    CHECK(recomp_mod_loader_install(mods, disc));
    CHECK(recomp_mod_loader_count() == 0u && recomp_mod_loader_digest() == 0u);
    const RecompModOverlay *overlay = recomp_mod_overlay("doa2/bgm.afs", 4u * 2048u + 2048u);
    CHECK(overlay != NULL);
    if (overlay == NULL) return;
    CHECK(recomp_mod_entry_index("doa2/bgm.afs", "ccc.bin") == 2 && recomp_mod_slot_size("doa2/bgm.afs", 1u) == 6144u);
    const uint64_t size = recomp_mod_overlay_size(overlay);
    uint8_t *data = calloc(1u, (size_t)size + 16u);
    base_file = fopen(path, "rb");
    read_all(overlay, data, size);
    const uint32_t o1 = get32(data + 16), s1 = get32(data + 20);
    uint64_t served = 0u;
    CHECK(recomp_mod_entry_offset("doa2/bgm.afs", 10240u, 1u, &served) && served == o1 && served != 4096u);
    CHECK(!recomp_mod_entry_offset("doa2/bgm.afs", 10240u, 3u, &served));
    recomp_mod_loader_enable_slots(false);
    CHECK(!recomp_mod_entry_offset("doa2/bgm.afs", 10240u, 1u, &served));
    recomp_mod_loader_enable_slots(true);
    CHECK(s1 == 6144u && data[o1] == 'b' && data[o1 + 2999u] == 'b' && data[o1 + 3000u] == 0u);
    const RecompModSource *q = recomp_mod_source(track, 0u, 0u);
    CHECK(q != NULL && recomp_mod_assign("doa2/bgm.afs", 1u, q));
    /* A read past the start keeps what is playing; the next start plays the new track. */
    uint8_t probe[8] = {0};
    uint32_t got = 0u;
    CHECK(recomp_mod_overlay_read(overlay, base_read, NULL, o1 + 4u, probe, 4u, &got) && probe[0] == 'b');
    CHECK(recomp_mod_overlay_read(overlay, base_read, NULL, o1, probe, 8u, &got) && memcmp(probe, "QQQQQQ\0\0", 8u) == 0);
    CHECK(recomp_mod_assign("doa2/bgm.afs", 1u, NULL));
    CHECK(recomp_mod_overlay_read(overlay, base_read, NULL, o1, probe, 4u, &got) && probe[0] == 'b');
    /* The start hook plays a track once instead. */
    once_source = q;
    recomp_mod_entry_start = on_start;
    const uint32_t o2 = get32(data + 24);
    CHECK(recomp_mod_overlay_read(overlay, base_read, NULL, o2, probe, 2u, &got) && probe[0] == 'Q' && starts == 1u);
    recomp_mod_entry_start = NULL;
    CHECK(recomp_mod_overlay_read(overlay, base_read, NULL, o2, probe, 2u, &got) && probe[0] == 'c');
    fclose(base_file);
    free(data);
    recomp_mod_loader_shutdown();
    recomp_mod_loader_reserve(NULL, 0u);
}

/* The digest covers every byte: a mod whose middle changed, at the same size
   with both ends untouched, is a different mod set. */
static void test_digest_interior(const char *root)
{
    static uint8_t data[20000];
    char disc[512], mods[512], path[512];
    snprintf(disc, sizeof disc, "%s/interior-disc", root);
    make_dir(disc);
    snprintf(path, sizeof path, "%s/doa2", disc); make_dir(path);
    snprintf(path, sizeof path, "%s/doa2/movie.sfd", disc); write_file(path, "original", 8u);
    snprintf(mods, sizeof mods, "%s/interior-mods", root);
    make_dir(mods);
    snprintf(path, sizeof path, "%s/x", mods); make_dir(path);
    snprintf(path, sizeof path, "%s/x/doa2", mods); make_dir(path);
    snprintf(path, sizeof path, "%s/x/doa2/movie.sfd", mods);
    memset(data, 'a', sizeof data);
    write_file(path, data, sizeof data);
    CHECK(recomp_mod_loader_install(mods, disc));
    const uint64_t first = recomp_mod_loader_digest();
    recomp_mod_loader_shutdown();
    data[sizeof data / 2u] = 'b';
    write_file(path, data, sizeof data);
    CHECK(recomp_mod_loader_install(mods, disc));
    const uint64_t second = recomp_mod_loader_digest();
    CHECK(first != 0u && second != 0u && first != second);
    recomp_mod_loader_shutdown();
    /* A file is read again only when its size or time changed. */
    struct utimbuf old = {1000000000, 1000000000};
    uint64_t seen[4];
    for (unsigned i = 0u; i < 4u; ++i) {
        data[1] = (uint8_t)('0' + i);
        write_file(path, data, sizeof data);
        if (i == 3u) old.modtime += 1;
        if (i > 0u) CHECK(utime(path, &old) == 0);
        CHECK(recomp_mod_loader_install(mods, disc));
        seen[i] = recomp_mod_loader_digest();
        recomp_mod_loader_shutdown();
    }
    CHECK(seen[0] != seen[1] && seen[1] == seen[2] && seen[2] != seen[3]);
}

/* Online, a reserved archive that mods also change plays each entry's own
   track: a Jukebox assignment cannot make two games read different bytes. */
static void test_reserved_slots_online(const char *root)
{
    char disc[512], mods[512], path[512], archive[512], track[512];
    snprintf(disc, sizeof disc, "%s/disc3", root);
    snprintf(mods, sizeof mods, "%s/mods3", root);
    make_dir(disc);
    snprintf(path, sizeof path, "%s/doa2", disc); make_dir(path);
    snprintf(archive, sizeof archive, "%s/doa2/bgm.afs", disc); make_archive(archive);
    make_dir(mods);
    snprintf(path, sizeof path, "%s/m", mods); make_dir(path);
    snprintf(path, sizeof path, "%s/m/doa2", mods); make_dir(path);
    snprintf(path, sizeof path, "%s/m/doa2/bgm.afs", mods); make_dir(path);
    snprintf(path, sizeof path, "%s/m/doa2/bgm.afs/bbb.adx", mods); write_file(path, "MMMMMMMMMM", 10u);
    snprintf(track, sizeof track, "%s/track3.adx", root);
    write_file(track, "QQQQQQ", 6u);

    recomp_mod_loader_reserve("doa2/bgm.afs", 5000u);
    CHECK(recomp_mod_loader_install(mods, disc));
    CHECK(recomp_mod_loader_count() == 1u && recomp_mod_loader_digest() != 0u);
    const RecompModOverlay *overlay = recomp_mod_overlay("doa2/bgm.afs", 4u * 2048u + 2048u);
    CHECK(overlay != NULL);
    if (overlay == NULL) { recomp_mod_loader_shutdown(); recomp_mod_loader_reserve(NULL, 0u); return; }
    base_file = fopen(archive, "rb");
    uint64_t offset = 0u;
    uint8_t probe[16] = {0};
    uint32_t got = 0u;
    const RecompModSource *q = recomp_mod_source(track, 0u, 0u);
    CHECK(recomp_mod_entry_offset("doa2/bgm.afs", 10240u, 1u, &offset));
    CHECK(q != NULL && recomp_mod_assign("doa2/bgm.afs", 1u, q));
    /* Offline the assignment plays from the entry's next start. */
    CHECK(recomp_mod_overlay_read(overlay, base_read, NULL, offset, probe, 8u, &got) &&
        memcmp(probe, "QQQQQQ\0\0", 8u) == 0);
    /* Online it does not, while the mod's own entry still does, and the hook
       that could pick a track once is not called. */
    recomp_mod_loader_enable_slots(false);
    starts = 0u;
    once_source = q;
    recomp_mod_entry_start = on_start;
    memset(probe, 0, sizeof probe);
    CHECK(recomp_mod_overlay_read(overlay, base_read, NULL, offset, probe, 16u, &got) &&
        memcmp(probe, "MMMMMMMMMM\0\0\0\0\0\0", 16u) == 0);
    CHECK(starts == 0u);
    CHECK(recomp_mod_overlay_read(overlay, base_read, NULL, offset + 4u, probe, 8u, &got) &&
        memcmp(probe, "MMMMMM\0\0", 8u) == 0);
    recomp_mod_entry_start = NULL;
    recomp_mod_loader_enable_slots(true);
    fclose(base_file);
    recomp_mod_loader_shutdown();
    recomp_mod_loader_reserve(NULL, 0u);
}

/* Folder metadata from Finder, macOS zips and Explorer is no part of a mod:
   it neither turns a mod on nor changes the digest netplay pairs by. */
static void test_junk_files(const char *root)
{
    char disc[512], mods[512], path[512];
    snprintf(disc, sizeof disc, "%s/junk-disc", root);
    snprintf(mods, sizeof mods, "%s/junk-mods", root);
    make_dir(disc);
    snprintf(path, sizeof path, "%s/doa2", disc); make_dir(path);
    snprintf(path, sizeof path, "%s/doa2/bgm.afs", disc); make_archive(path);
    snprintf(path, sizeof path, "%s/doa2/movie.sfd", disc); write_file(path, "original", 8u);
    make_dir(mods);
    snprintf(path, sizeof path, "%s/x", mods); make_dir(path);
    snprintf(path, sizeof path, "%s/x/doa2", mods); make_dir(path);
    snprintf(path, sizeof path, "%s/x/doa2/movie.sfd", mods); write_file(path, "modded!", 7u);
    CHECK(recomp_mod_loader_install(mods, disc));
    const uint64_t clean = recomp_mod_loader_digest();
    CHECK(recomp_mod_loader_count() == 1u && clean != 0u);
    recomp_mod_loader_shutdown();

    static const char *const junk[] = {
        "x/.DS_Store", "x/Desktop.ini", "x/doa2/Thumbs.db", "x/doa2/._movie.sfd", "x/doa2/.ds_store",
        "x/doa2/bgm.afs/._bbb.adx", "x/doa2/bgm.afs/.DS_Store", "x/doa2/bgm.afs/THUMBS.DB",
        "x/__MACOSX/doa2/movie.sfd", "x/__MACOSX/doa2/._movie.sfd", "junk/.DS_Store", "junk/desktop.ini",
        "junk/doa2/Thumbs.db", "__MACOSX/x/doa2/movie.sfd",
    };
    static const char *const folders[] = {
        "x/doa2/bgm.afs", "x/__MACOSX", "x/__MACOSX/doa2", "junk", "junk/doa2", "__MACOSX", "__MACOSX/x",
        "__MACOSX/x/doa2",
    };
    for (size_t i = 0u; i < sizeof folders / sizeof folders[0]; ++i) {
        snprintf(path, sizeof path, "%s/%s", mods, folders[i]);
        make_dir(path);
    }
    for (size_t i = 0u; i < sizeof junk / sizeof junk[0]; ++i) {
        snprintf(path, sizeof path, "%s/%s", mods, junk[i]);
        write_file(path, "junk", 4u);
    }
    CHECK(recomp_mod_loader_install(mods, disc));
    CHECK(recomp_mod_loader_count() == 1u && recomp_mod_loader_digest() == clean);
    const char *replacement = recomp_mod_replacement("doa2/movie.sfd");
    CHECK(replacement != NULL && strstr(replacement, "MACOSX") == NULL);
    CHECK(recomp_mod_replacement("doa2/._movie.sfd") == NULL && recomp_mod_replacement("doa2/thumbs.db") == NULL);
    CHECK(recomp_mod_overlay("doa2/bgm.afs", 4u * 2048u + 2048u) == NULL); /* only junk in its folder */
    recomp_mod_loader_shutdown();
}

/* The same mods give the same digest whatever order the file system lists
   them in or order.txt loads them in, so a Mac and a PC pair. Within a mod,
   two files naming one entry resolve by name, not by listing order. */
static void test_digest_order(const char *root)
{
    char disc[512], path[512];
    uint64_t digests[2] = {0u, 0u};
    snprintf(disc, sizeof disc, "%s/order-disc", root);
    make_dir(disc);
    snprintf(path, sizeof path, "%s/doa2", disc); make_dir(path);
    snprintf(path, sizeof path, "%s/doa2/bgm.afs", disc); make_archive(path);
    snprintf(path, sizeof path, "%s/doa2/se.afs", disc); make_archive(path);
    /* Each mod's files, created first to last in set 0 and last to first in set 1. */
    static const char *const files[] = {
        "p/doa2/a.bin", "p/doa2/b.bin", "p/doa2/bgm.afs/bbb.adx", "p/doa2/bgm.afs/1.adx", "p/doa2/bgm.afs/ccc.bin",
        "q/doa2/c.bin", "q/doa2/se.afs/0.adx", "q/doa2/se.afs/ccc.bin",
    };
    static const char *const folders[] = {"p", "p/doa2", "p/doa2/bgm.afs", "q", "q/doa2", "q/doa2/se.afs"};
    for (unsigned set = 0u; set < 2u; ++set) {
        char mods[512];
        snprintf(mods, sizeof mods, "%s/order-mods-%u", root, set);
        make_dir(mods);
        for (size_t i = 0u; i < sizeof folders / sizeof folders[0]; ++i) {
            snprintf(path, sizeof path, "%s/%s", mods, folders[i]);
            make_dir(path);
        }
        const size_t count = sizeof files / sizeof files[0];
        for (size_t k = 0u; k < count; ++k) {
            const size_t i = set == 0u ? k : count - 1u - k;
            snprintf(path, sizeof path, "%s/%s", mods, files[i]);
            write_file(path, files[i], strlen(files[i])); /* each file's own bytes */
        }
        snprintf(path, sizeof path, "%s/order.txt", mods);
        write_file(path, set == 0u ? "p\nq\n" : "q\np\n", 4u);
        CHECK(recomp_mod_loader_install(mods, disc));
        CHECK(recomp_mod_loader_count() == 2u);
        digests[set] = recomp_mod_loader_digest();
        /* 1.adx and bbb.adx both name entry 1: bbb.adx, last by name, wins. */
        const RecompModOverlay *overlay = recomp_mod_overlay("doa2/bgm.afs", 4u * 2048u + 2048u);
        uint64_t offset = 0u;
        CHECK(overlay != NULL && recomp_mod_entry_offset("doa2/bgm.afs", 4u * 2048u + 2048u, 1u, &offset));
        if (overlay != NULL) {
            char probe[32] = {0};
            uint32_t got = 0u;
            snprintf(path, sizeof path, "%s/doa2/bgm.afs", disc);
            base_file = fopen(path, "rb");
            CHECK(recomp_mod_overlay_read(overlay, base_read, NULL, offset, probe, 22u, &got) &&
                memcmp(probe, "p/doa2/bgm.afs/bbb.adx", 22u) == 0);
            fclose(base_file);
        }
        recomp_mod_loader_shutdown();
    }
    CHECK(digests[0] != 0u && digests[0] == digests[1]);
}

/* A mod in the Jukebox's reserved archive gives one digest whatever room the
   player's largest track reserves, or none; online, every such game reads the
   mods' own layout. */
static void test_digest_reserved(const char *root)
{
    static const uint64_t slots[3] = {0u, 5000u, 20000u};
    char disc[512], mods[512], path[512], archive[512];
    uint64_t digests[3] = {0u, 0u, 0u}, offsets[3] = {0u, 0u, 0u}, size = 0u;
    snprintf(disc, sizeof disc, "%s/reserve-disc", root);
    snprintf(mods, sizeof mods, "%s/reserve-mods", root);
    make_dir(disc);
    snprintf(path, sizeof path, "%s/doa2", disc); make_dir(path);
    snprintf(archive, sizeof archive, "%s/doa2/bgm.afs", disc); make_archive(archive);
    make_dir(mods);
    snprintf(path, sizeof path, "%s/m", mods); make_dir(path);
    snprintf(path, sizeof path, "%s/m/doa2", mods); make_dir(path);
    snprintf(path, sizeof path, "%s/m/doa2/bgm.afs", mods); make_dir(path);
    snprintf(path, sizeof path, "%s/m/doa2/bgm.afs/bbb.adx", mods); write_file(path, "MMMMMMMMMM", 10u);
    base_file = fopen(archive, "rb");
    for (unsigned s = 0u; s < 3u; ++s) {
        if (slots[s] != 0u) recomp_mod_loader_reserve("doa2/bgm.afs", slots[s]);
        CHECK(recomp_mod_loader_install(mods, disc));
        CHECK(recomp_mod_loader_count() == 1u);
        digests[s] = recomp_mod_loader_digest();
        if (slots[s] != 0u) {
            uint64_t offline = 0u;
            CHECK(recomp_mod_slot_size("doa2/bgm.afs", 0u) >= slots[s]);
            CHECK(recomp_mod_entry_offset("doa2/bgm.afs", 10240u, 2u, &offline) && offline != offsets[2]);
            recomp_mod_loader_enable_slots(false);
        }
        const RecompModOverlay *overlay = recomp_mod_overlay("doa2/bgm.afs", 10240u);
        CHECK(overlay != NULL);
        for (unsigned e = 0u; e < 3u; ++e) {
            uint64_t offset = 0u;
            CHECK(recomp_mod_entry_offset("doa2/bgm.afs", 10240u, e, &offset));
            if (s == 0u) offsets[e] = offset;
            else CHECK(offset == offsets[e]);
        }
        if (s == 0u) size = recomp_mod_overlay_size(overlay);
        else CHECK(recomp_mod_overlay_size(overlay) == size);
        uint8_t probe[10] = {0};
        uint32_t got = 0u;
        CHECK(overlay != NULL && recomp_mod_overlay_read(overlay, base_read, NULL, offsets[1], probe, 10u, &got) &&
            memcmp(probe, "MMMMMMMMMM", 10u) == 0);
        recomp_mod_loader_enable_slots(true);
        recomp_mod_loader_shutdown();
        recomp_mod_loader_reserve(NULL, 0u);
    }
    fclose(base_file);
    CHECK(digests[0] != 0u && digests[0] == digests[1] && digests[1] == digests[2]);

    /* A mod file that names no entry in a Jukebox-reserved archive must not flip
       mods_on or emit a non-zero digest: Jukebox slots stay active, online pairs unmodded. */
    snprintf(mods, sizeof mods, "%s/reserve-unmatched-mods", root);
    make_dir(mods);
    snprintf(path, sizeof path, "%s/m", mods); make_dir(path);
    snprintf(path, sizeof path, "%s/m/doa2", mods); make_dir(path);
    snprintf(path, sizeof path, "%s/m/doa2/bgm.afs", mods); make_dir(path);
    snprintf(path, sizeof path, "%s/m/doa2/bgm.afs/does_not_exist.adx", mods); write_file(path, "XXXX", 4u);
    recomp_mod_loader_reserve("doa2/bgm.afs", 5000u);
    CHECK(recomp_mod_loader_install(mods, disc));
    CHECK(recomp_mod_loader_count() == 0u && recomp_mod_loader_digest() == 0u);
    CHECK(recomp_mod_slot_size("doa2/bgm.afs", 0u) >= 5000u);
    recomp_mod_loader_shutdown();

    /* Adding a real mod alongside the unmatched one reports count == 1 and the exact same digest. */
    snprintf(path, sizeof path, "%s/real", mods); make_dir(path);
    snprintf(path, sizeof path, "%s/real/doa2", mods); make_dir(path);
    snprintf(path, sizeof path, "%s/real/doa2/bgm.afs", mods); make_dir(path);
    snprintf(path, sizeof path, "%s/real/doa2/bgm.afs/bbb.adx", mods); write_file(path, "MMMMMMMMMM", 10u);
    CHECK(recomp_mod_loader_install(mods, disc));
    CHECK(recomp_mod_loader_count() == 1u && recomp_mod_loader_digest() == digests[0]);
    recomp_mod_loader_shutdown();
    recomp_mod_loader_reserve(NULL, 0u);
}

static void test_keys(void)
{
    char key[256];
    CHECK(recomp_mod_key("C:\\Game\\disc\\", "c:\\game\\disc\\DOA2\\BGM.afs", key, sizeof key) && strcmp(key, "doa2/bgm.afs") == 0);
    CHECK(recomp_mod_key("C:\\Game\\disc", "C:\\Game\\disc\\.recomp-storage\\partition5\\voice.afs", key, sizeof key) &&
        strcmp(key, "doa2/voice.afs") == 0);
    CHECK(!recomp_mod_key("C:\\Game\\disc", "C:\\Game\\discs\\x.afs", key, sizeof key));
    CHECK(!recomp_mod_key("C:\\Game\\disc", "C:\\Game\\disc\\.recomp-storage\\partition1\\save.dat", key, sizeof key));
}

/* Workers share the costume hashing; each file must still get its own hash,
   also when there are too few file descriptors for all of them (scarce). */
static void test_costume_hashes(const char *root, bool scarce)
{
    enum { FILES = 60 };
    char dir[768], disc[768], mods[768], path[768], key[64];
    snprintf(dir, sizeof dir, "%s/hashes", root);
    snprintf(disc, sizeof disc, "%s/disc", dir);
    snprintf(mods, sizeof mods, "%s/mods", dir);
    make_dir(dir); make_dir(disc); make_dir(mods);
    uint8_t data[FILES * 700u];
    memset(data, 0x5a, sizeof data);
    snprintf(path, sizeof path, "%s/m1", mods); make_dir(path);
    snprintf(path, sizeof path, "%s/m1/costumes", mods); make_dir(path);
    snprintf(path, sizeof path, "%s/m1/costumes/05", mods); make_dir(path);
    for (unsigned i = 0u; i < FILES; ++i) {
        snprintf(path, sizeof path, "%s/m1/costumes/05/%02u.xpr", mods, i);
        write_file(path, data, i * 700u);
    }
#ifndef _WIN32
    struct rlimit limit, low;
    CHECK(getrlimit(RLIMIT_NOFILE, &limit) == 0);
    if (scarce) {
        const int next = open("/dev/null", O_RDONLY);
        CHECK(next >= 0);
        close(next);
        low = limit;
        low.rlim_cur = (rlim_t)next + 2u;
        CHECK(setrlimit(RLIMIT_NOFILE, &low) == 0);
    }
#else
    (void)scarce;
#endif
    CHECK(recomp_mod_loader_install(mods, disc));
#ifndef _WIN32
    CHECK(setrlimit(RLIMIT_NOFILE, &limit) == 0);
#endif
    for (unsigned i = 0u; i < FILES; ++i) {
        const uint64_t size = i * 700u;
        uint64_t expect = 0xcbf29ce484222325ull;
        for (unsigned b = 0u; b < 8u; ++b) expect = (expect ^ (uint8_t)(size >> 8u * b)) * 0x100000001b3ull;
        for (unsigned b = 0u; b < size; ++b) expect = (expect ^ 0x5au) * 0x100000001b3ull;
        expect = (expect ^ 1u) * 0x100000001b3ull; /* read whole */
        snprintf(key, sizeof key, "costumes/05/%02u.xpr", i);
        CHECK(recomp_mod_replacement_hash(key) == expect);
    }
    recomp_mod_loader_shutdown();
}

static void test_open_writes(void)
{
    /* A read of the disc may be served by a mod. */
    CHECK(!recomp_mod_open_writes(0x80000000u /* GENERIC_READ */, 1u, 0u));
    CHECK(!recomp_mod_open_writes(0x00000001u /* FILE_READ_DATA */ | 0x00000080u /* FILE_READ_ATTRIBUTES */, 1u, 0u));
    /* Every right that can change the file or its metadata, so a redirected
       handle can never delete or overwrite a mod's file. */
    CHECK(recomp_mod_open_writes(0x40000000u /* GENERIC_WRITE */, 1u, 0u));
    CHECK(recomp_mod_open_writes(0x10000000u /* GENERIC_ALL */, 1u, 0u));
    CHECK(recomp_mod_open_writes(0x00000002u /* FILE_WRITE_DATA */, 1u, 0u));
    CHECK(recomp_mod_open_writes(0x00000004u /* FILE_APPEND_DATA */, 1u, 0u));
    CHECK(recomp_mod_open_writes(0x00000010u /* FILE_WRITE_EA */, 1u, 0u));
    CHECK(recomp_mod_open_writes(0x00000100u /* FILE_WRITE_ATTRIBUTES */, 1u, 0u));
    CHECK(recomp_mod_open_writes(0x80000000u | 0x00010000u /* DELETE */, 1u, 0u));
    CHECK(recomp_mod_open_writes(0x00040000u /* WRITE_DAC */, 1u, 0u));
    CHECK(recomp_mod_open_writes(0x00080000u /* WRITE_OWNER */, 1u, 0u));
    /* Supersede, create, overwrite and overwrite-if make a file at the path,
       as does delete on close; open and open-if leave an existing file alone. */
    for (uint32_t disposition = 0u; disposition <= 5u; ++disposition)
        CHECK(recomp_mod_open_writes(0x80000000u, disposition, 0u) ==
            (disposition == 0u || disposition == 2u || disposition >= 4u));
    CHECK(recomp_mod_open_writes(0x80000000u, 1u, 0x04000000u /* FILE_DELETE_ON_CLOSE */));
}

static void test_adx_round_trip(void)
{
    enum { FRAMES = 44100 / 2, RATE = 44100 };
    int16_t *pcm = malloc(FRAMES * 2 * sizeof *pcm);
    for (unsigned i = 0u; i < FRAMES; ++i) {
        pcm[2 * i] = (int16_t)(12000.0 * sin(2.0 * 3.14159265 * 440.0 * i / RATE));
        pcm[2 * i + 1] = (int16_t)(9000.0 * sin(2.0 * 3.14159265 * 1250.0 * i / RATE + 1.0));
    }
    size_t size = 0u;
    uint8_t *adx = recomp_adx_encode(pcm, FRAMES, 2u, RATE, 1000, FRAMES, &size);
    CHECK(adx != NULL);
    if (adx == NULL) { free(pcm); return; }
    RecompAdxDecoder decoder;
    const uint32_t data = recomp_adx_open(&decoder, adx, (uint32_t)size);
    CHECK(data != 0u && decoder.channels == 2u && decoder.sample_rate == RATE);
    /* The loop: 24 samples of silence first, so sample 1000 becomes 1024, frame 32, on a sector. */
    const uint32_t lead = (adx[0x14] << 8) | adx[0x15];
    const uint32_t begin = (uint32_t)adx[0x1c] << 24 | (uint32_t)adx[0x1d] << 16 | (uint32_t)adx[0x1e] << 8 | adx[0x1f];
    const uint32_t begin_byte = (uint32_t)adx[0x20] << 24 | (uint32_t)adx[0x21] << 16 | (uint32_t)adx[0x22] << 8 | adx[0x23];
    CHECK(lead == 24u && begin == 1024u && begin_byte % 2048u == 0u && begin_byte == data + 32u * 36u);
    CHECK(decoder.total_samples == FRAMES + lead);
    double error = 0.0, signal = 0.0;
    uint32_t at = data, decoded = 0u;
    int16_t out[RECOMP_ADX_FRAME_SAMPLES * 2];
    for (uint32_t n; (n = recomp_adx_decode(&decoder, adx + at, out)) != 0u; at += 36u) {
        for (uint32_t i = 0u; i < n; ++i) {
            const int64_t source = (int64_t)decoded + i - lead;
            for (unsigned ch = 0u; ch < 2u; ++ch) {
                const double want = source >= 0 ? pcm[source * 2 + ch] : 0.0, diff = out[i * 2 + ch] - want;
                error += diff * diff;
                signal += want * want;
            }
        }
        decoded += n;
    }
    CHECK(decoded == FRAMES + lead);
    const double snr = 10.0 * log10(signal / (error + 1.0));
    if (snr < 20.0) fprintf(stderr, "ADX round trip SNR %.1f dB\n", snr);
    CHECK(snr >= 20.0);
    free(adx);
    free(pcm);
}

static void test_wav(void)
{
    uint8_t wav[44 + 8 + 68];
    memset(wav, 0, sizeof wav);
    memcpy(wav, "RIFF", 4u);
    put32(wav + 4, sizeof wav - 8u);
    memcpy(wav + 8, "WAVEfmt ", 8u);
    put32(wav + 16, 16u);
    wav[20] = 1u; wav[22] = 1u;
    put32(wav + 24, 22050u);
    put32(wav + 28, 44100u);
    wav[32] = 2u; wav[34] = 16u;
    memcpy(wav + 36, "data", 4u);
    put32(wav + 40, 8u);
    wav[44] = 0x34; wav[45] = 0x12; wav[50] = 0xff; wav[51] = 0xff;
    memcpy(wav + 52, "smpl", 4u);
    put32(wav + 56, 60u);
    put32(wav + 60 + 28, 1u);
    put32(wav + 60 + 36 + 8, 1u);
    put32(wav + 60 + 36 + 12, 2u);
    uint32_t frames, channels, rate;
    int64_t start, end;
    int16_t *pcm = recomp_wav_read(wav, sizeof wav, &frames, &channels, &rate, &start, &end);
    CHECK(pcm != NULL && frames == 4u && channels == 1u && rate == 22050u);
    CHECK(pcm != NULL && pcm[0] == 0x1234 && pcm[3] == -1);
    CHECK(start == 1 && end == 3);
    free(pcm);
}

static bool cached_adx(const char *folder, char *out, size_t size)
{
#ifdef _WIN32
    char pattern[700];
    snprintf(pattern, sizeof pattern, "%s/*.adx", folder);
    WIN32_FIND_DATAA found;
    HANDLE find = FindFirstFileA(pattern, &found);
    if (find == INVALID_HANDLE_VALUE) return false;
    snprintf(out, size, "%s/%s", folder, found.cFileName);
    FindClose(find);
    return true;
#else
    DIR *dir = opendir(folder);
    if (dir == NULL) return false;
    bool found = false;
    for (struct dirent *entry; (entry = readdir(dir)) != NULL;) {
        const size_t n = strlen(entry->d_name);
        if (n < 4u || strcmp(entry->d_name + n - 4u, ".adx") != 0) continue;
        snprintf(out, size, "%s/%s", folder, entry->d_name);
        found = true;
        break;
    }
    closedir(dir);
    return found;
#endif
}

static void test_cache_recovery(const char *root)
{
    char disc[700], mods[700], path[800], cache[800], cached[900], stale[950];
    snprintf(disc, sizeof disc, "%s/cache-disc", root);
    make_dir(disc);
    snprintf(path, sizeof path, "%s/doa2", disc); make_dir(path);
    snprintf(path, sizeof path, "%s/doa2/bgm.afs", disc); make_archive(path);
    snprintf(mods, sizeof mods, "%s/cache-mods", root); make_dir(mods);
    snprintf(path, sizeof path, "%s/a", mods); make_dir(path);
    snprintf(path, sizeof path, "%s/a/doa2", mods); make_dir(path);
    snprintf(path, sizeof path, "%s/a/doa2/bgm.afs", mods); make_dir(path);
    snprintf(path, sizeof path, "%s/a/doa2/bgm.afs/aaa.wav", mods);
    uint8_t wav[52] = {0};
    memcpy(wav, "RIFF", 4u); put32(wav + 4, 44u); memcpy(wav + 8, "WAVEfmt ", 8u);
    put32(wav + 16, 16u); wav[20] = 1u; wav[22] = 1u;
    put32(wav + 24, 22050u); put32(wav + 28, 44100u); wav[32] = 2u; wav[34] = 16u;
    memcpy(wav + 36, "data", 4u); put32(wav + 40, 8u); wav[44] = 0x40u;
    write_file(path, wav, sizeof wav);
    CHECK(recomp_mod_loader_install(mods, disc));
    snprintf(cache, sizeof cache, "%s/.cache", mods);
    CHECK(cached_adx(cache, cached, sizeof cached));
    recomp_mod_loader_shutdown();
    /* An old final cache was interrupted; a stale temp must never be served. */
    write_file(cached, "partial", 7u);
    snprintf(stale, sizeof stale, "%s.tmp.stale", cached);
    write_file(stale, "partial", 7u);
    CHECK(recomp_mod_loader_install(mods, disc));
    FILE *file = fopen(cached, "rb");
    uint8_t data[128] = {0};
    size_t bytes = file != NULL ? fread(data, 1u, sizeof data, file) : 0u;
    if (file != NULL) fclose(file);
    RecompAdxDecoder decoder;
    CHECK(recomp_adx_open(&decoder, data, (uint32_t)bytes) != 0u && decoder.total_samples == 4u);
    const RecompModOverlay *overlay = recomp_mod_overlay("doa2/bgm.afs", 10240u);
    CHECK(overlay != NULL);
    recomp_mod_loader_shutdown();
    remove(stale);
}

static void test_atomic_file(const char *root)
{
    char path[600], temporary[700];
    snprintf(path, sizeof path, "%s/atomic.txt", root);
    write_file(path, "original", 8u);
    FILE *file = recomp_atomic_open(path, temporary, sizeof temporary);
    CHECK(file != NULL);
    if (file == NULL) return;
    fwrite("partial", 1u, 7u, file);
    CHECK(!recomp_atomic_commit(file, temporary, path, false));
    char bytes[8] = {0};
    file = fopen(path, "rb");
    CHECK(file != NULL && fread(bytes, 1u, sizeof bytes, file) == sizeof bytes && memcmp(bytes, "original", 8u) == 0);
    if (file != NULL) fclose(file);
    file = recomp_atomic_open(path, temporary, sizeof temporary);
    CHECK(file != NULL);
    if (file == NULL) return;
    fwrite("complete", 1u, 8u, file);
    CHECK(recomp_atomic_commit(file, temporary, path, true));
    file = fopen(path, "rb");
    CHECK(file != NULL && fread(bytes, 1u, sizeof bytes, file) == sizeof bytes && memcmp(bytes, "complete", 8u) == 0);
    if (file != NULL) fclose(file);
}

static void test_big_xpr_data(const char *root)
{
    char dir[768], disc[768], mods[768], path[768];
    snprintf(dir, sizeof dir, "%s/bigxpr", root);
    snprintf(disc, sizeof disc, "%s/disc", dir);
    snprintf(mods, sizeof mods, "%s/mods", dir);
    make_dir(dir); make_dir(disc); make_dir(mods);
    snprintf(path, sizeof path, "%s/m1", mods); make_dir(path);
    snprintf(path, sizeof path, "%s/m1/costumes", mods); make_dir(path);
    snprintf(path, sizeof path, "%s/m1/costumes/05", mods); make_dir(path);
    snprintf(path, sizeof path, "%s/m1/costumes/05/00.xpr", mods);

    const uint32_t header_size = 64u, total_size = 0x200000u + 256u, data_size = total_size - header_size;
    uint8_t *buf = calloc(1u, total_size);
    CHECK(buf != NULL);
    if (buf == NULL) return;
    memcpy(buf, "XPR0", 4u);
    put32(buf + 4u, total_size);
    put32(buf + 8u, header_size);
    buf[16] = 0x42u;
    buf[header_size] = 0x7au;
    buf[total_size - 1u] = 0x9bu;
    write_file(path, buf, total_size);

    CHECK(recomp_mod_loader_install(mods, disc));
    /* A costume changes only looks: it has a hash of its own and does not split players. */
    CHECK(recomp_mod_replacement("costumes/05/00.xpr") != NULL);
    CHECK(recomp_mod_replacement_hash("costumes/05/00.xpr") != 0u);
    CHECK(recomp_mod_loader_count() == 1u && recomp_mod_loader_digest() == 0u);
    CHECK(recomp_mod_xpr_data(0x80200000u, buf, header_size, total_size, NULL, NULL) == 1);
    uint8_t *out = calloc(1u, data_size);
    int index = -1;
    CHECK(out != NULL &&
        recomp_mod_xpr_data(0x80200000u, buf, header_size, total_size, out, &index) == 1 && index == 0);
    CHECK(out != NULL && out[0] == 0x7au && out[data_size - 1u] == 0x9bu);
    buf[16] = 0x99u;
    CHECK(recomp_mod_xpr_data(0x80200000u, buf, header_size, total_size, out, NULL) == 0);
    free(out);
    free(buf);
    recomp_mod_loader_shutdown();
}

/* Two recolors of one model can carry the same header and sizes, so the load
   takes the file whose read filled the slot; a note that names no oversized
   model, or none at all, falls back to the header scan. */
static void test_big_xpr_shared_header(const char *root)
{
    char dir[768], disc[768], mods[768], path[768], first[768], second[768], plain[768];
    snprintf(dir, sizeof dir, "%s/bigxpr_shared", root);
    snprintf(disc, sizeof disc, "%s/disc", dir);
    snprintf(mods, sizeof mods, "%s/mods", dir);
    make_dir(dir); make_dir(disc); make_dir(mods);
    snprintf(path, sizeof path, "%s" MOD_SEP "m1", mods); make_dir(path);
    snprintf(path, sizeof path, "%s" MOD_SEP "m1" MOD_SEP "costumes", mods); make_dir(path);
    snprintf(path, sizeof path, "%s" MOD_SEP "m1" MOD_SEP "costumes" MOD_SEP "03", mods); make_dir(path);
    snprintf(first, sizeof first, "%s" MOD_SEP "m1" MOD_SEP "costumes" MOD_SEP "03" MOD_SEP "00.xpr", mods);
    snprintf(plain, sizeof plain, "%s" MOD_SEP "m1" MOD_SEP "costumes" MOD_SEP "03" MOD_SEP "other.xpr", mods);
    snprintf(path, sizeof path, "%s" MOD_SEP "m2", mods); make_dir(path);
    snprintf(path, sizeof path, "%s" MOD_SEP "m2" MOD_SEP "costumes", mods); make_dir(path);
    snprintf(path, sizeof path, "%s" MOD_SEP "m2" MOD_SEP "costumes" MOD_SEP "05", mods); make_dir(path);
    snprintf(second, sizeof second, "%s" MOD_SEP "m2" MOD_SEP "costumes" MOD_SEP "05" MOD_SEP "00.xpr", mods);

    const uint32_t header_size = 64u, total_size = 0x200000u + 256u, data_size = total_size - header_size;
    uint8_t *buf = calloc(1u, total_size), *out = calloc(1u, data_size);
    CHECK(buf != NULL && out != NULL);
    if (buf == NULL || out == NULL) { free(buf); free(out); return; }
    memcpy(buf, "XPR0", 4u);
    put32(buf + 4u, total_size);
    put32(buf + 8u, header_size);
    buf[16] = 0x42u;   /* the header both files carry */
    buf[header_size] = 0x7au;
    write_file(first, buf, total_size);
    buf[header_size] = 0x3cu;
    write_file(second, buf, total_size);

    CHECK(recomp_mod_loader_install(mods, disc));
    CHECK(recomp_mod_big_xpr_path(first) != NULL && recomp_mod_big_xpr_path(second) != NULL);
    CHECK(recomp_mod_big_xpr_path(plain) == NULL);
    /* By key, so the first file is the one the scan reaches first. */
    int index = -1;
    CHECK(recomp_mod_xpr_data(0x80200000u, buf, header_size, total_size, out, &index) == 1 && index == 0);
    CHECK(out[0] == 0x7au || out[0] == 0x3cu);
    const uint8_t first_byte = out[0];
    recomp_mod_note_xpr_read(0x80200000u, second);
    CHECK(recomp_mod_xpr_noted(0x80200000u) == 1);
    CHECK(recomp_mod_xpr_data(0x80200000u, buf, header_size, total_size, out, &index) == 1 && index == 1);
    CHECK(out[0] != first_byte);
    recomp_mod_note_xpr_read(0x80200000u, first);
    CHECK(recomp_mod_xpr_data(0x80200000u, buf, header_size, total_size, out, &index) == 1 && index == 0);
    CHECK(out[0] == first_byte);
    /* A read of a file no mod supplies clears the note; the header scan picks. */
    recomp_mod_note_xpr_read(0x80200000u, plain);
    CHECK(recomp_mod_xpr_noted(0x80200000u) < 0);
    CHECK(recomp_mod_xpr_data(0x80200000u, buf, header_size, total_size, out, &index) == 1 && index == 0);
    /* The cached alias of a buffer names the same note, and address 0 never matches. */
    CHECK(recomp_mod_xpr_noted(0u) < 0 && recomp_mod_xpr_noted(0x80000000u) < 0);
    recomp_mod_note_xpr_read(0x80200000u, second);
    CHECK(recomp_mod_xpr_noted(0x00200000u) == 1);
    /* Snapshot round-trip restores read notes too. */
    uint8_t note_state[128];
    CHECK(recomp_mod_xpr_notes_state_size() <= sizeof note_state);
    recomp_mod_xpr_notes_state_save(note_state);
    recomp_mod_note_xpr_read(0x80200000u, first);
    CHECK(recomp_mod_xpr_noted(0x80200000u) == 0);
    recomp_mod_xpr_notes_state_restore(note_state);
    CHECK(recomp_mod_xpr_noted(0x80200000u) == 1);
    free(out);
    free(buf);
    recomp_mod_loader_shutdown();
}

/* A disc whose fighter 5 wears one CAT as raw costume ID 2, with joint blending
   0x30201, scrambled as the game's own CATs are. The executable is a section
   with the two tables that name it. */
static void make_costume_disc(const char *disc)
{
    /* Seed 0x5a5a1234; the script {0x30201, 10}, {0, 0} through costume_format.py's doa2u_xor. */
    static const uint32_t CAT[] = {
        0x20u ^ 0x5a5a1234u, 0x14u, 0u, 0u, 16u, 0xd4551c0bu, 0xeda9067du, 0x0e16407fu, 0x6bd1d25du,
    };
    enum { BASE = 0x10000, DATA = 0x693000, SECTION = 0x200, DATA_AT = 0x1000, ROW = 0x693800, DATA_BYTES = 0xd000 };
    static uint8_t xbe[DATA_AT + DATA_BYTES], afs[64 + sizeof CAT];
    char path[600];
    memcpy(xbe, "XBEH", 4u);
    put32(xbe + 0x104u, BASE);
    put32(xbe + 0x11cu, 1u);
    put32(xbe + 0x120u, BASE + SECTION);
    put32(xbe + SECTION + 4u, DATA);
    put32(xbe + SECTION + 12u, DATA_AT);
    put32(xbe + SECTION + 16u, DATA_BYTES);
    uint8_t *data = xbe + DATA_AT;
    put32(data + (0x693b54u - DATA) + 8u * 5u, ROW);
    put32(data + (ROW - DATA) + 4u * 2u, 7u << 16 | 6u); /* its XPR and CAT file IDs */
    put32(data + (0x69f120u - DATA) + 4u * 7u, 1u << 16 | 2u); /* entry 1 of the third archive */
    snprintf(path, sizeof path, "%s/doa2.xbe", disc);
    write_file(path, xbe, sizeof xbe);
    memcpy(afs, "AFS", 4u);
    put32(afs + 4u, 2u);
    put32(afs + 16u, 64u);
    put32(afs + 20u, sizeof CAT);
    for (unsigned i = 0u; i < sizeof CAT / sizeof CAT[0]; ++i) put32(afs + 64u + 4u * i, CAT[i]);
    snprintf(path, sizeof path, "%s/doa2", disc); make_dir(path);
    snprintf(path, sizeof path, "%s/doa2/datahdd2.afs", disc);
    write_file(path, afs, sizeof afs);
}

/* A stock outfit replaced with its own bone lengths (CAT tag 8) or another joint
   blending (tag 10) changes the fight, so it alone among costumes/ files splits
   players. */
static void test_costume_bones(const char *root)
{
    char disc[512], mods[512], path[600];
    snprintf(disc, sizeof disc, "%s/bones-disc", root); make_dir(disc);
    make_costume_disc(disc);
    snprintf(mods, sizeof mods, "%s/bones-mods", root); make_dir(mods);
    snprintf(path, sizeof path, "%s/m1", mods); make_dir(path);
    snprintf(path, sizeof path, "%s/m1/costumes", mods); make_dir(path);
    snprintf(path, sizeof path, "%s/m1/costumes/05", mods); make_dir(path);
    uint8_t cat[0x200] = {0};
    put32(cat, 0x20u);
    put32(cat + 4u, 0x14u);
    put32(cat + 0x14u, 0x40u); put32(cat + 0x18u, 3u);
    put32(cat + 0x1cu, 0x20u); put32(cat + 0x20u, 8u);
    cat[0x34u] = 7u; /* the block's first byte */
    uint8_t xpr[64] = "XPR0";
    put32(xpr + 4u, sizeof xpr);
    put32(xpr + 8u, 32u);
    char model[600];
    snprintf(model, sizeof model, "%s/m1/costumes/05/r02.xpr", mods);
    write_file(model, xpr, sizeof xpr);
    static const char *const NAMES[] = {"00.cat", "r02.cat"};
    for (unsigned i = 0u; i < 2u; ++i) {
        snprintf(path, sizeof path, "%s/m1/costumes/05/%s", mods, NAMES[i]);
        write_file(path, cat, sizeof cat);
        const uint32_t bones = recomp_mod_cat_bones(path);
        CHECK(bones != 0u);
        CHECK(recomp_mod_loader_install(mods, disc));
        CHECK((recomp_mod_loader_digest() != 0u) == (i == 1u));
        cat[0x34u] ^= 1u;
        write_file(path, cat, sizeof cat);
        CHECK(recomp_mod_cat_bones(path) != bones);
    }
    /* r80 and up are the extra outfits' IDs, which no stock replacement has. */
    char beyond[2][600];
    snprintf(beyond[0], sizeof beyond[0], "%s/m1/costumes/05/r80.xpr", mods);
    snprintf(beyond[1], sizeof beyond[1], "%s/m1/costumes/05/r80.cat", mods);
    CHECK(recomp_mod_loader_install(mods, disc));
    const uint64_t without = recomp_mod_loader_digest();
    write_file(beyond[0], xpr, sizeof xpr);
    write_file(beyond[1], cat, sizeof cat);
    CHECK(recomp_mod_loader_install(mods, disc) && recomp_mod_loader_digest() == without);
    CHECK(remove(beyond[0]) == 0 && remove(beyond[1]) == 0);
    /* Only a pair that installs counts: without a valid XPR the disc's outfit stays, as if no mod were on. */
    CHECK(recomp_mod_loader_install(mods, disc));
    const uint64_t whole = recomp_mod_loader_digest();
    CHECK(whole != 0u);
    CHECK(remove(model) == 0 && recomp_mod_loader_install(mods, disc) && recomp_mod_loader_digest() == 0u);
    xpr[0] = 'Y';
    write_file(model, xpr, sizeof xpr);
    CHECK(recomp_mod_loader_install(mods, disc) && recomp_mod_loader_digest() == 0u);
    xpr[0] = 'X';
    /* Another model, or its file in another mod whatever the load order, changes no bones. */
    static const char *const OTHERS[] = {"m0", "m2"};
    for (unsigned i = 0u; i < 2u; ++i) {
        char other[600];
        CHECK(remove(model) == 0);
        snprintf(other, sizeof other, "%s/%s", mods, OTHERS[i]); make_dir(other);
        snprintf(other, sizeof other, "%s/%s/costumes", mods, OTHERS[i]); make_dir(other);
        snprintf(other, sizeof other, "%s/%s/costumes/05", mods, OTHERS[i]); make_dir(other);
        snprintf(model, sizeof model, "%s/%s/costumes/05/r02.xpr", mods, OTHERS[i]);
        ++xpr[40];
        write_file(model, xpr, sizeof xpr);
        CHECK(recomp_mod_loader_install(mods, disc) && recomp_mod_loader_digest() == whole);
    }
    /* No tag 8: only a blending that is not the disc's splits players. */
    static const struct { uint32_t value, tag; bool splits; } BLENDS[] = {
        {0x30401u, 10u, true}, {0x30200u, 10u, true}, {0u, 9u, true}, {0x30201u, 10u, false},
    };
    for (unsigned i = 0u; i < sizeof BLENDS / sizeof BLENDS[0]; ++i) {
        put32(cat + 0x1cu, BLENDS[i].value);
        put32(cat + 0x20u, BLENDS[i].tag);
        write_file(path, cat, sizeof cat);
        CHECK(recomp_mod_cat_bones(path) == 0u && recomp_mod_loader_install(mods, disc));
        CHECK((recomp_mod_loader_digest() != 0u) == BLENDS[i].splits);
    }
    /* Nothing to compare it with: only the same file pairs. */
    CHECK(recomp_mod_loader_install(mods, mods) && recomp_mod_loader_digest() != 0u);
    put32(cat + 0x1cu, 0u); put32(cat + 0x20u, 9u);
    /* Christie's outfits all set bones, so a replacement that sets none changes hers too. */
    snprintf(path, sizeof path, "%s/m1/costumes/20", mods); make_dir(path);
    snprintf(path, sizeof path, "%s/m1/costumes/20/r00.cat", mods);
    write_file(path, cat, sizeof cat);
    CHECK(recomp_mod_loader_install(mods, disc) && recomp_mod_loader_digest() == 0u);
    snprintf(path, sizeof path, "%s/m1/costumes/20/r00.xpr", mods);
    write_file(path, xpr, sizeof xpr);
    CHECK(recomp_mod_loader_install(mods, disc) && recomp_mod_loader_digest() != 0u);
    /* Only a costume has a hash to compare. */
    snprintf(path, sizeof path, "%s/m1/doa2", mods); make_dir(path);
    snprintf(path, sizeof path, "%s/m1/doa2/movie.sfd", mods);
    write_file(path, cat, sizeof cat);
    CHECK(recomp_mod_loader_install(mods, disc) && recomp_mod_replacement("doa2/movie.sfd") != NULL);
    CHECK(recomp_mod_replacement_hash("doa2/movie.sfd") == 0u && recomp_mod_replacement_hash("costumes/05/00.cat") != 0u);
    /* Joint blending (tag 10): bit 0 picks the pair, bits 8 and 16 start its joints. */
    CHECK(recomp_mod_cat_blends(path) == 0u);
    put32(cat + 0x14u, 0x10100u); put32(cat + 0x18u, 10u);
    put32(cat + 0x1cu, 0x30201u); put32(cat + 0x20u, 10u);
    write_file(path, cat, sizeof cat);
    CHECK(recomp_mod_cat_blends(path) == 0x03020101u && recomp_mod_cat_blends("no such file") == 0u);
    recomp_mod_loader_shutdown();
}

static void set_added_costumes(const char *value)
{
#ifdef _WIN32
    _putenv_s("RECOMP_ADDED_COSTUMES", value);
#else
    setenv("RECOMP_ADDED_COSTUMES", value, 1);
#endif
}

/* Added Costumes: Off leaves out the costumes an importer's manifest lists, but not its
   mod's other files or a costume the player added by hand, even in the same folder. */
static void test_added_costumes_off(const char *root)
{
    char disc[512], mods[512], path[600];
    snprintf(disc, sizeof disc, "%s/off-disc", root); make_dir(disc);
    snprintf(mods, sizeof mods, "%s/off-mods", root); make_dir(mods);
    static const char *const FOLDERS[] = {"doa3-disc", "doa3-disc/costumes", "doa3-disc/costumes/05", "doa3-disc/doa2",
        "doa3-disc/costumes/05/00.backup", "own", "own/costumes", "own/costumes/06"};
    for (unsigned i = 0u; i < sizeof FOLDERS / sizeof FOLDERS[0]; ++i) {
        snprintf(path, sizeof path, "%s/%s", mods, FOLDERS[i]); make_dir(path);
    }
    static const char *const FILES[] = {"doa3-disc/costumes/._doa3_manifest.json", "doa3-disc/costumes/05/00.cat",
        "doa3-disc/costumes/05/00.xpr", "doa3-disc/costumes/05/01.cat", "doa3-disc/doa2/movie.sfd", "own/costumes/06/00.cat",
        "doa3-disc/costumes/05/02.cat", "doa3-disc/costumes/05/0.cat", "doa3-disc/costumes/05/03.cat",
        "doa3-disc/costumes/05/04.cat", "doa3-disc/costumes/._doa4_manifest.json", "doa3-disc/costumes/._doa1_manifest.json",
        "doa3-disc/costumes/05/00", "doa3-disc/costumes/05/00.backup/notes"};
    for (unsigned i = 0u; i < sizeof FILES / sizeof FILES[0]; ++i) {
        snprintf(path, sizeof path, "%s/%s", mods, FILES[i]); write_file(path, "{}", 2u);
    }
    static const char MANIFEST[] = "{\"layout\": 2, \"stems\": {\"kas08\": \"costumes/05/00\", "
        "\"kas09\": \"costumes/05/0\\u0032\", \"kas10\": \"costumes/05/03\\u00e9\"}}\n";
    static const char SECOND[] = "{\"stems\": {\"kasumi\": \"Costumes\\\\05\\\\04\"}}\n";
    static const char BROKEN[] = "{\"stems\": {\"kas01\": \"costumes/05/01\"}";
    snprintf(path, sizeof path, "%s/%s", mods, FILES[0]); write_file(path, MANIFEST, sizeof MANIFEST - 1u);
    snprintf(path, sizeof path, "%s/%s", mods, FILES[10]); write_file(path, SECOND, sizeof SECOND - 1u);
    snprintf(path, sizeof path, "%s/%s", mods, FILES[11]); write_file(path, BROKEN, sizeof BROKEN - 1u);
    static const char *const VALUES[] = {"1", "0"};
    uint64_t digests[2];
    for (unsigned i = 0u; i < 2u; ++i) {
        set_added_costumes(VALUES[i]);
        CHECK(recomp_mod_loader_install(mods, disc));
        CHECK((recomp_mod_replacement("costumes/05/00.cat") != NULL) == (i == 0u));
        CHECK((recomp_mod_replacement("costumes/05/00.xpr") != NULL) == (i == 0u));
        CHECK((recomp_mod_replacement("costumes/05/02.cat") != NULL) == (i == 0u)); /* an escaped digit */
        CHECK((recomp_mod_replacement("costumes/05/04.cat") != NULL) == (i == 0u)); /* a second manifest */
        CHECK(recomp_mod_replacement("costumes/05/0.cat") != NULL);
        CHECK(recomp_mod_replacement("costumes/05/00") != NULL); /* neither is a costume file */
        CHECK(recomp_mod_replacement("costumes/05/00.backup/notes") != NULL);
        CHECK(recomp_mod_replacement("costumes/05/01.cat") != NULL); /* only a damaged manifest lists it */
        CHECK(recomp_mod_replacement("costumes/05/03.cat") != NULL);
        CHECK(recomp_mod_replacement("costumes/06/00.cat") != NULL);
        CHECK(recomp_mod_replacement("doa2/movie.sfd") != NULL);
        digests[i] = recomp_mod_loader_digest();
    }
    CHECK(digests[0] != 0u && digests[0] == digests[1]); /* both still meet online */
    set_added_costumes("1");
    recomp_mod_loader_shutdown();
}

int main(void)
{
    char root[512];
#ifdef _WIN32
    snprintf(root, sizeof root, "%s\\mod_loader_test_%d", getenv("TEMP") ? getenv("TEMP") : ".", _getpid());
#else
    snprintf(root, sizeof root, "/tmp/mod_loader_test_%ld", (long)getpid());
#endif
    make_dir(root);
    test_keys();
    test_open_writes();
    test_archive_overlay(root);
    test_archive_case(root);
    test_digest_entries(root);
    test_same_stem_entries(root);
    test_digest_interior(root);
    test_reserved_slots(root);
    test_reserved_slots_online(root);
    test_junk_files(root);
    test_digest_order(root);
    test_digest_reserved(root);
    test_adx_round_trip();
    test_wav();
    test_atomic_file(root);
    test_cache_recovery(root);
    test_costume_bones(root);
    test_added_costumes_off(root);
    test_costume_hashes(root, false);
    test_costume_hashes(root, true);
    test_big_xpr_data(root);
    test_big_xpr_shared_header(root);
    if (failures == 0) printf("mod loader: ok\n");
    return failures == 0 ? 0 : 1;
}
