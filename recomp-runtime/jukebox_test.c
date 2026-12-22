/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
/* Exercise the player, the names and assignments' files, and assignment
   failure paths without a game or audio device. */
#include <stdbool.h>
static bool use_test_clock;
static double test_clock_ms;
static double jukebox_test_now_ms(void) { return test_clock_ms; }
#define RECOMP_JUKEBOX_NOW_MS() (use_test_clock ? jukebox_test_now_ms() : recomp_host_monotonic_ms())
#include "adx_encoder.h"
#include "jukebox.c"

static unsigned failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "jukebox: %s\n", #c); ++failures; } } while (0)

/* The toast is the runner's overlay: record what the Jukebox asks it to show. */
static unsigned toasts;
static char toast_album[32], toast_track[96];
void recomp_jukebox_toast_show(const char *album, const char *track)
{
    ++toasts;
    snprintf(toast_album, sizeof toast_album, "%s", album);
    snprintf(toast_track, sizeof toast_track, "%s", track);
}
void recomp_jukebox_toast_reset(void)
{
    toasts = 0u;
    toast_album[0] = toast_track[0] = '\0';
}

static unsigned resets;
void recomp_audio_output_reset_voice(uint32_t slot) { (void)slot; ++resets; }
void recomp_dsound_buffer_set_output_muted(bool muted) { (void)muted; }
static uint32_t music_mute_handle_stub;
static bool music_mute_playing_stub = true;
static int32_t music_mute_volume_stub = -1200;
void recomp_dsound_buffer_set_music_mute(uint32_t handle) { music_mute_handle_stub = handle; }
bool recomp_dsound_buffer_music_mute_status(int32_t *volume_out)
{
    if (volume_out != NULL) *volume_out = music_mute_volume_stub;
    return music_mute_handle_stub != 0u && music_mute_playing_stub;
}
/* The importer, faked: the page only starts it and reads how it ended. */
static RecompJukeboxImport fake_import;
static char fake_line[160];
static bool fake_available = true, fake_busy;
static unsigned import_starts;
bool recomp_jukebox_import_available(void) { return fake_available; }
bool recomp_jukebox_import_start(const char *out)
{
    (void)out;
    if (fake_busy) return false;
    ++import_starts;
    return true;
}
RecompJukeboxImport recomp_jukebox_import_poll(char *line, size_t size)
{
    snprintf(line, size, "%s", fake_line);
    const RecompJukeboxImport state = fake_import;
    if (state == RECOMP_JUKEBOX_IMPORT_DONE || state == RECOMP_JUKEBOX_IMPORT_FAILED) fake_import = RECOMP_JUKEBOX_IMPORT_IDLE;
    return state;
}
static bool allow_submit;
static uint32_t last_submit_bytes;
static int32_t last_submit_volume;
void recomp_audio_output_submit(uint32_t slot, const uint8_t *pcm, uint32_t bytes,
    uint32_t rate, uint32_t channels, uint32_t bits, int32_t volume)
{
    (void)slot; (void)pcm; (void)rate; (void)channels; (void)bits;
    if (!allow_submit) abort(); /* Unexpected audio emission. */
    last_submit_bytes = bytes;
    last_submit_volume = volume;
}

static void write_file(const char *path, const void *data, size_t size)
{
    FILE *file = fopen(path, "wb");
    CHECK(file != NULL);
    if (file == NULL) return;
    CHECK(fwrite(data, 1u, size, file) == size);
    fclose(file);
}

static size_t read_text(const char *path, char *out, size_t size)
{
    out[0] = '\0';
    FILE *file = fopen(path, "rb");
    if (file == NULL) return 0u;
    const size_t got = fread(out, 1u, size - 1u, file);
    fclose(file);
    out[got] = '\0';
    return got;
}

static unsigned count_text(const char *text, const char *part)
{
    unsigned count = 0u;
    for (const char *at = strstr(text, part); at != NULL; at = strstr(at + 1, part)) ++count;
    return count;
}

/* names.txt keeps the player's own lines and only adds the missing ones. */
static void test_names(const char *base)
{
    static const char initial[] =
        "# keep me\nalbum = Player Title\none.adx = Renamed\nmystery = whatever\n";
    char path[512], text[4096], again[4096];
    make_folder(base);
    snprintf(jukebox_root, sizeof jukebox_root, "%s/names", base);
    make_folder(jukebox_root);
    snprintf(path, sizeof path, "%s/album", jukebox_root);
    make_folder(path);
    snprintf(path, sizeof path, "%s/album/names.txt", jukebox_root);
    write_file(path, initial, sizeof initial - 1u);

    Track tracks[2] = {{0}};
    snprintf(tracks[0].file, sizeof tracks[0].file, "one.adx");
    snprintf(tracks[0].name, sizeof tracks[0].name, "One");
    snprintf(tracks[1].file, sizeof tracks[1].file, "two.adx");
    snprintf(tracks[1].name, sizeof tracks[1].name, "Two");
    Album album = {0};
    album.tracks = tracks;
    album.count = 2u;
    snprintf(album.tab, sizeof album.tab, "TEST");
    snprintf(album.title, sizeof album.title, "Default");
    apply_names(&album, "album");
    CHECK(strcmp(album.title, "Player Title") == 0);
    CHECK(strcmp(tracks[0].name, "Renamed") == 0 && strcmp(tracks[1].name, "Two") == 0);
    (void)read_text(path, text, sizeof text);
    CHECK(strstr(text, "# keep me") != NULL);
    CHECK(strstr(text, "mystery = whatever") != NULL);
    CHECK(strstr(text, "album = Player Title") != NULL);
    CHECK(count_text(text, "one.adx") == 1u);
    CHECK(strstr(text, "two.adx = Two") != NULL);
    /* Complete: a second pass leaves every line where it was. */
    apply_names(&album, "album");
    CHECK(read_text(path, again, sizeof again) == strlen(text) && strcmp(text, again) == 0);

    /* A line longer than PATH_SIZE stays one line: its tail that looks like an
       entry renames nothing, and the line is kept whole. */
    static char long_comment[1100];
    memset(long_comment, 'x', 1023u);
    long_comment[0] = '#';
    snprintf(long_comment + 1023, sizeof long_comment - 1023u, "two.adx = Sneaky\n");
    write_file(path, long_comment, strlen(long_comment));
    apply_names(&album, "album");
    CHECK(strcmp(tracks[1].name, "Two") == 0);
    CHECK(read_text(path, again, sizeof again) > 0u && strstr(again, long_comment) != NULL);

    /* Its last line without a newline is kept, and gains one. */
    write_file(path, "# last", 6u);
    apply_names(&album, "album");
    (void)read_text(path, again, sizeof again);
    CHECK(strcmp(again, "# last\nalbum = Player Title\n\none.adx = Renamed\ntwo.adx = Two\n") == 0);

    /* A file that exists but cannot be read is not intact: a directory fails to
       open on Windows and fails to read elsewhere. Only an absent one is. */
    Lines lines;
    snprintf(path, sizeof path, "%s/unreadable", jukebox_root);
    make_folder(path);
    lines_open(&lines, path);
    while (lines_next(&lines)) {}
    CHECK(!lines.intact);
    lines_close(&lines);
    snprintf(path, sizeof path, "%s/absent.txt", jukebox_root);
    lines_open(&lines, path);
    while (lines_next(&lines)) {}
    CHECK(lines.intact);
    lines_close(&lines);
}

/* tracks.txt may only name files beside it. */
static void test_tracks(const char *base)
{
    static const char tracks[] =
        "#title\tBad Album\n"
        "good.adx\t-2\t-2\tGood\n"
        "../evil.adx\t-2\t-2\tEvil\n"
        "sub/bad.adx\t-2\t-2\tSub\n"
        "c:abs.adx\t-2\t-2\tAbs\n"
        "\t-2\t-2\tEmpty\n"
        "back\\slash.adx\t-2\t-2\tBack\n";
    char path[512];
    make_folder(base);
    snprintf(jukebox_root, sizeof jukebox_root, "%s/folders", base);
    make_folder(jukebox_root);
    snprintf(path, sizeof path, "%s/bad", jukebox_root);
    make_folder(path);
    snprintf(path, sizeof path, "%s/bad/tracks.txt", jukebox_root);
    write_file(path, tracks, sizeof tracks - 1u);

    Album album = {0};
    album.missing = "none";
    load_folder(&album, "bad", "BAD");
    CHECK(strcmp(album.title, "Bad Album") == 0);
    CHECK(album.count == 1u);
    if (album.count == 1u) {
        CHECK(strcmp(album.tracks[0].name, "Good") == 0);
        CHECK(strcmp(album.tracks[0].file, "good.adx") == 0);
        snprintf(path, sizeof path, "%s/bad/good.adx", jukebox_root);
        CHECK(strcmp(album.tracks[0].path, path) == 0);
    }
    free(album.tracks);
}

#ifndef _WIN32
/* A known album's folder in other capitals is still that album, and is not
   listed twice. */
static void test_known_folder_case(const char *base)
{
    static const char tracks[] = "song.adx\t-2\t-2\tSong\n";
    char path[512];
    make_folder(base);
    snprintf(jukebox_root, sizeof jukebox_root, "%s/case", base);
    make_folder(jukebox_root);
    snprintf(disc_root, sizeof disc_root, "%s", base); /* no disc: DOA2U and DOA1U are empty */
    snprintf(path, sizeof path, "%s/doaxbv", jukebox_root); /* an empty exact name must not win */
    make_folder(path);
    snprintf(path, sizeof path, "%s/DOAXBV", jukebox_root);
    make_folder(path);
    snprintf(path, sizeof path, "%s/DOAXBV/song.adx", jukebox_root);
    write_file(path, "QQQQ", 4u);
    snprintf(path, sizeof path, "%s/DOAXBV/tracks.txt", jukebox_root);
    write_file(path, tracks, sizeof tracks - 1u);
    load_library();
    const int album = find_album("DOAX");
    CHECK(album >= 0 && albums[album].count == 1u);
    unsigned listed = 0u;
    for (unsigned a = 0u; a < album_count; ++a) listed += albums[a].count;
    CHECK(listed == 1u);
}
#endif

/* The player's files and the game's table name music in any case. */
static void test_target_names(void)
{
    target_count = 2u;
    memset(targets, 0, sizeof targets);
    snprintf(targets[0].file, sizeof targets[0].file, "one.adx");
    snprintf(targets[0].name, sizeof targets[0].name, "One");
    snprintf(targets[1].file, sizeof targets[1].file, "two.adx");
    snprintf(targets[1].name, sizeof targets[1].name, "Two (Remix)");
    targets[1].entry = 1;
    CHECK(find_target("one.adx") == 0);
    CHECK(find_target("ONE.ADX") == 0);
    CHECK(find_target("two.adx") == 1);
    CHECK(find_target("nope.adx") == -1);
    target_count = 0u;
}

static void test_stage_names(const char *base)
{
    static const char previous[] = "# keep me\nalbum = My Album\n"
        "shared.adx = Ky\nold.adx = Ky (DOA1)\nmix.adx = Ky (Remix)\ncustom.adx = My Remix\n";
    char path[512], text[1024];
    make_folder(base);
    snprintf(jukebox_root, sizeof jukebox_root, "%s/stages", base);
    make_folder(jukebox_root);
    snprintf(path, sizeof path, "%s/doa2u", jukebox_root);
    make_folder(path);
    snprintf(path, sizeof path, "%s/doa2u/names.txt", jukebox_root);
    write_file(path, previous, sizeof previous - 1u);

    Track tracks[] = {
        {.name = "Ky", .file = "shared.adx"},
        {.name = "Ky (DOA1)", .file = "old.adx"},
        {.name = "Other (DOA1)", .file = "new.adx"},
        {.name = "Ky (Remix)", .file = "mix.adx"},
        {.name = "Other (Remix)", .file = "custom.adx"},
        {.name = "Third (Remix)", .file = "third.adx"},
    };
    static const unsigned ids[] = {3u, 44u, 45u, 49u, 50u, 63u};
    Album album = {.tracks = tracks, .count = sizeof tracks / sizeof tracks[0]};
    for (unsigned i = 0; i < album.count; ++i) tracks[i].display = doa2u_music_stage(ids[i]);
    apply_names(&album, "doa2u");
    CHECK(strcmp(tracks[0].name, "Ky") == 0);
    CHECK(strcmp(tracks[1].name, "The Burai Zenin") == 0);
    CHECK(strcmp(tracks[2].name, "The L's Castle") == 0);
    CHECK(strcmp(tracks[3].name, "The Ray House - Ky") == 0);
    CHECK(strcmp(tracks[4].name, "My Remix") == 0);
    CHECK(strcmp(tracks[5].name, "The Ray House - Third") == 0);
    CHECK(read_text(path, text, sizeof text) > 0u);
    CHECK(strstr(text, "# keep me\nalbum = My Album") != NULL);
    CHECK(count_text(text, "old.adx") == 1u && strstr(text, "old.adx = The Burai Zenin") != NULL);
    CHECK(strstr(text, "old.adx = The Burai Zenin\nmix.adx = The Ray House - Ky\ncustom.adx") != NULL);
    CHECK(strstr(text, "custom.adx = My Remix") != NULL);

    snprintf(path, sizeof path, "%s/doa4", jukebox_root);
    make_folder(path);
    snprintf(path, sizeof path, "%s/doa4/tracks.txt", jukebox_root);
    static const char imported[] = "01_rmx_kas.adx\t-1\t-1\tKasumi / Alpha-152 (Remix)\n"
        "02_rmx_alp.adx\t-1\t-1\tMy Mix (Remix)\n03_bgm_ky.adx\t-1\t-1\tKy\n";
    write_file(path, imported, sizeof imported - 1u);
    Album doa4 = {0};
    load_folder(&doa4, "doa4", "DOA4");
    CHECK(doa4.count == 3u && strcmp(doa4.tracks[0].name, "Crash Club - Kasumi / Alpha-152") == 0);
    CHECK(doa4.count == 3u && strcmp(doa4.tracks[1].name, "My Mix (Remix)") == 0);
    CHECK(doa4.count == 3u && strcmp(doa4.tracks[2].name, "Ky") == 0);
    free(doa4.tracks);
    /* A custom title matches tracks.txt, so the name file must keep it rather than convert it. */
    snprintf(path, sizeof path, "%s/doa4/names.txt", jukebox_root);
    static const char custom_names[] = "album = My DOA4\n02_rmx_alp.adx = My Mix (Remix)\n";
    write_file(path, custom_names, sizeof custom_names - 1u);
    Album named = {0};
    load_folder(&named, "doa4", "DOA4");
    CHECK(named.count == 3u && strcmp(named.tracks[0].name, "Crash Club - Kasumi / Alpha-152") == 0);
    CHECK(named.count == 3u && strcmp(named.tracks[1].name, "My Mix (Remix)") == 0);
    free(named.tracks);
    CHECK(read_text(path, text, sizeof text) > 0u);
    CHECK(strstr(text, "02_rmx_alp.adx = My Mix (Remix)") != NULL && strstr(text, "Crash Club - My") == NULL);

    snprintf(path, sizeof path, "%s/doad", jukebox_root);
    make_folder(path);
    snprintf(path, sizeof path, "%s/doad/tracks.txt", jukebox_root);
    static const char dimensions[] = "01.adx\t-1\t-1\tVs. Ridley (Metroid Other M)\n"
        "02.adx\t-1\t-1\tHitohira ~Dimensions Remix~\n03.adx\t-1\t-1\tMy Song\n";
    write_file(path, dimensions, sizeof dimensions - 1u);
    Album doad = {0};
    load_folder(&doad, "doad", "DOAD");
    CHECK(doad.count == 3u && strcmp(doad.tracks[0].name, "Geothermal Power Plant") == 0);
    CHECK(doad.count == 3u && strcmp(doad.tracks[1].name, "Kasumi") == 0);
    CHECK(doad.count == 3u && strcmp(doad.tracks[2].name, "My Song") == 0);
    free(doad.tracks);
}

/* Synthetic discs below write their own tables; nothing here is a retail name. */
enum {
    AFS_ENTRY = 0x800, AFS_ENTRY_SIZE = 0x800, AFS_ENTRIES = 65,
    AFS_NAMES_AT = AFS_ENTRY + AFS_ENTRY_SIZE * AFS_ENTRIES, ARCHIVE_SIZE = AFS_NAMES_AT + 48 * AFS_ENTRIES,
    XBE_SIZE = 0x3000, XBE_HEADERS_AT = 0x200, XBE_DATA = 0x400,
    XBE_TABLE_AT = 0x1000, XBE_LABELS_AT = 0x2000, XBE_NAMES_AT = 0x2800,
    NAME_BYTES = 64, RATE = 22050, SECONDS = 22050,
};

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

/* The 0x20-byte ADX header of an entry: one channel, RATE, a given length. */
static void put_adx(uint8_t *entry, uint32_t samples)
{
    entry[0] = 0x80u; entry[1] = 0x00u; entry[2] = 0x20u;
    entry[4] = 3u; entry[5] = 0x12u; entry[6] = 4u; entry[7] = 1u;
    put_be32(entry + 8, RATE);
    put_be32(entry + 12, samples);
}

/* A synthetic bgm.afs: an entry per name, an ADX of the given samples long. */
static void make_archive(const char *path, const char *const names[], const uint32_t samples[], unsigned count)
{
    static uint8_t afs[ARCHIVE_SIZE];
    memset(afs, 0, sizeof afs);
    memcpy(afs, "AFS\0", 4u);
    put32(afs + 4, count);
    for (unsigned i = 0u; i < count; ++i) {
        put32(afs + 8u + 8u * i, AFS_ENTRY + AFS_ENTRY_SIZE * i);
        put32(afs + 12u + 8u * i, AFS_ENTRY_SIZE);
        memset(afs + AFS_ENTRY + AFS_ENTRY_SIZE * i, 'a', AFS_ENTRY_SIZE);
        put_adx(afs + AFS_ENTRY + AFS_ENTRY_SIZE * i, samples[i]);
        snprintf((char *)afs + AFS_NAMES_AT + 48u * i, 48u, "%s", names[i]);
    }
    put32(afs + 8u + 8u * count, AFS_NAMES_AT);
    put32(afs + 12u + 8u * count, 48u * count);
    write_file(path, afs, sizeof afs);
}

/* A synthetic executable whose data section holds a music table at table_va:
   DOA2.xbe's entries are label, unused, file, unused; Doa1.xbe's are a file
   pointer each. */
static void make_executable(const char *path, uint32_t table_va, bool labelled,
    const char *const labels[], const char *const files[], unsigned count)
{
    uint8_t xbe[XBE_SIZE];
    memset(xbe, 0, sizeof xbe);
    const uint32_t base = table_va - XBE_TABLE_AT;
    memcpy(xbe, "XBEH", 4u);
    put32(xbe + 0x104, base);
    put32(xbe + 0x11c, 2u);
    put32(xbe + 0x120, base + XBE_HEADERS_AT);
    put32(xbe + XBE_HEADERS_AT + 4u, base);
    put32(xbe + XBE_HEADERS_AT + 8u, XBE_DATA);
    put32(xbe + XBE_HEADERS_AT + 16u, XBE_DATA);
    put32(xbe + XBE_HEADERS_AT + 60u, base + XBE_DATA);
    put32(xbe + XBE_HEADERS_AT + 64u, sizeof xbe - XBE_DATA);
    put32(xbe + XBE_HEADERS_AT + 68u, XBE_DATA);
    put32(xbe + XBE_HEADERS_AT + 72u, sizeof xbe - XBE_DATA);
    for (unsigned i = 0u; i < count; ++i) {
        const uint32_t name = base + XBE_NAMES_AT + NAME_BYTES * i;
        snprintf((char *)xbe + XBE_NAMES_AT + NAME_BYTES * i, NAME_BYTES, "%s", files[i]);
        if (!labelled) {
            put32(xbe + XBE_TABLE_AT + 4u * i, name);
            continue;
        }
        put32(xbe + XBE_TABLE_AT + 16u * i, base + XBE_LABELS_AT + NAME_BYTES * i);
        put32(xbe + XBE_TABLE_AT + 16u * i + 8u, name);
        snprintf((char *)xbe + XBE_LABELS_AT + NAME_BYTES * i, NAME_BYTES, "%s", labels[i]);
    }
    write_file(path, xbe, sizeof xbe);
}

/* The music table gives the album its order and labels; its unused slot (a
   one-sample placeholder) is left out, and a file it names twice is one
   track named for both. */
static void test_music_table(const char *base)
{
    static const char *const names[] = {"one.adx", "two.adx", "unused.adx"};
    static const uint32_t samples[] = {SECONDS * 2u, SECONDS, 1u};
    static const char *const labels[] = {"Remix_Ky", "End_Ky", "Hidden", "End_Other", "NameEntry"};
    static const char *const files[] = {"one.adx", "two.adx", "unused.adx", "two.adx", "absent.adx"};
    char disc[512], path[512], text[4096];
    make_folder(base);
    snprintf(disc, sizeof disc, "%s/table-disc", base);
    make_folder(disc);
    snprintf(path, sizeof path, "%s/DOA2", disc);
    make_folder(path);
    snprintf(path, sizeof path, "%s/DOA2/bgm.afs", disc);
    make_archive(path, names, samples, 3u);
    snprintf(path, sizeof path, "%s/DOA2.xbe", disc);
    make_executable(path, DOA2U_MUSIC, true, labels, files, 5u);
    snprintf(disc_root, sizeof disc_root, "%s", disc);
    snprintf(jukebox_root, sizeof jukebox_root, "%s/jukebox", base);

    Album album = {0};
    load_doa2u(&album);
    CHECK(album.count == 2u);
    if (album.count == 2u) {
        CHECK(strcmp(album.tracks[0].file, "one.adx") == 0);
        CHECK(strcmp(album.tracks[0].name, "Ky (Remix)") == 0);
        CHECK(album.tracks[0].offset == AFS_ENTRY && album.tracks[0].size == AFS_ENTRY_SIZE);
        CHECK(strcmp(album.tracks[1].file, "two.adx") == 0);
        CHECK(strcmp(album.tracks[1].name, "Ky's Ending / Other's Ending") == 0);
        CHECK(album.tracks[1].offset == AFS_ENTRY + AFS_ENTRY_SIZE);
    }
    snprintf(path, sizeof path, "%s/doa2u/names.txt", jukebox_root);
    (void)read_text(path, text, sizeof text);
    CHECK(strstr(text, "one.adx = Ky (Remix)") != NULL);
    CHECK(strstr(text, "two.adx = Ky's Ending / Other's Ending") != NULL);
    free(album.tracks);

    /* Without the executable the album is empty rather than made up. */
    snprintf(path, sizeof path, "%s/DOA2.xbe", disc);
    remove(path);
    Album missing = {0};
    load_doa2u(&missing);
    CHECK(missing.count == 0u);
    free(missing.tracks);
}

/* Doa1.xbe's music table lists 0x2e02f8's files in its order; the names are
   the shared fighter codes, and a file that is not ADX is left out. */
static void test_doa1u_table(const char *base)
{
    static const char *const files[] = {"aa_sng.adx", "bb_lose.adx", "cc_sng.adx"};
    static const char *const missing[] = {"aa_sng.adx"};
    char disc[512], path[512], sound[512], file[32], name[NAME_SIZE];
    make_folder(base);
    snprintf(disc, sizeof disc, "%s/doa1-disc", base);
    make_folder(disc);
    snprintf(sound, sizeof sound, "%s/DOA1", disc);
    make_folder(sound);
    snprintf(sound, sizeof sound, "%s/DOA1/Sound", disc);
    make_folder(sound);
    for (unsigned i = 0u; i < 2u; ++i) {
        uint8_t adx[64] = {0};
        put_adx(adx, SECONDS);
        snprintf(path, sizeof path, "%s/%s", sound, files[i]);
        write_file(path, adx, sizeof adx);
    }
    snprintf(path, sizeof path, "%s/%s", sound, files[2]);
    write_file(path, "no", 2u);
    snprintf(path, sizeof path, "%s/Doa1.xbe", disc);
    make_executable(path, DOA1U_MUSIC, false, NULL, files, 3u);
    snprintf(disc_root, sizeof disc_root, "%s", disc);
    snprintf(jukebox_root, sizeof jukebox_root, "%s/jukebox", base);

    Album album = {0};
    load_doa1u(&album);
    CHECK(album.count == 2u);
    if (album.count == 2u) {
        CHECK(strcmp(album.tracks[0].file, files[0]) == 0);
        CHECK(strcmp(album.tracks[0].name, "Aa Sng") == 0);
        CHECK(strcmp(album.tracks[1].file, files[1]) == 0);
        CHECK(strcmp(album.tracks[1].name, "Bb Lose") == 0);
    }
    free(album.tracks);

    /* The label follows the code the table's names use. */
    snprintf(file, sizeof file, "%s_lose2.adx", DOA1U_CODES[0].code);
    doa1u_label(file, name, sizeof name);
    CHECK(strstr(name, "(Lose 2)") != NULL);

    /* A table with no strings ends; the album is then empty. */
    snprintf(path, sizeof path, "%s/Doa1.xbe", disc);
    make_executable(path, DOA1U_MUSIC, false, NULL, missing, 0u);
    Album empty = {0};
    load_doa1u(&empty);
    CHECK(empty.count == 0u);
    free(empty.tracks);
}

/* The folders the Launcher imports keep their tabs; doaxbv is the DOAX album and doad Dimensions'.
   The build's doa2u-movies and three of the player's own still fit beside them. */
static void test_known_albums(const char *base)
{
    static const char *const FOLDERS[] = {"doa3", "doa4", "doaxbv", "doad", "doa2u-movies", "mine1", "mine2", "mine3"};
    static const char *const TABS[] = {"DOA3", "DOA4", "DOAX", "DOAD", "DOA2U-MOVIES", "MINE1", "MINE2", "MINE3"};
    static const char tracks[] = "a.adx\t-2\t-2\tA\n";
    enum { FOLDER_COUNT = sizeof FOLDERS / sizeof FOLDERS[0] };
    char path[512];
    make_folder(base);
    snprintf(jukebox_root, sizeof jukebox_root, "%s/known", base);
    make_folder(jukebox_root);
    for (unsigned i = 0u; i < FOLDER_COUNT; ++i) {
        snprintf(path, sizeof path, "%s/%s", jukebox_root, FOLDERS[i]);
        make_folder(path);
        snprintf(path, sizeof path, "%s/%s/tracks.txt", jukebox_root, FOLDERS[i]);
        write_file(path, tracks, sizeof tracks - 1u);
    }
    snprintf(disc_root, sizeof disc_root, "%s", base); /* no disc: DOA2U and DOA1U are empty */
    load_library();
    CHECK(album_count == 3u + FOLDER_COUNT); /* DOA2U, DOA1U, USER + each folder once */
    CHECK(find_album("USER") >= 0);
    for (unsigned i = 0u; i < FOLDER_COUNT; ++i) {
        const int album = find_album(TABS[i]);
        CHECK(album >= 0);
        if (album >= 0) {
            CHECK(strcmp(albums[album].tab, TABS[i]) == 0);
            CHECK(albums[album].count == 1u);
        }
    }
    for (unsigned a = 0u; a < album_count; ++a) free(albums[a].tracks);
    album_count = 0u;
}

static FILE *base_file;
static bool base_read(void *context, uint64_t offset, void *buffer, uint32_t length, uint32_t *read)
{
    (void)context;
    if (base_file == NULL || fseek(base_file, (long)offset, SEEK_SET) != 0) return false;
    *read = (uint32_t)fread(buffer, 1u, length, base_file);
    return true;
}

/* What the entry plays when its track starts now. */
static uint8_t entry_byte(const RecompModOverlay *overlay, uint64_t at)
{
    uint8_t probe[8] = {0};
    uint32_t got = 0u;
    if (!recomp_mod_overlay_read(overlay, base_read, NULL, at, probe, sizeof probe, &got) ||
        got != sizeof probe)
        return 0u;
    return probe[0];
}

/* Assigning keeps a failed change from losing the track that worked, and a
   reload puts a target the file no longer names back on its own music. */
static void test_assignments(const char *base)
{
    static uint8_t huge_data[7000];
    static const char tracks[] = "track.adx\t-2\t-2\tTrack\nhuge.adx\t-2\t-2\tHuge\n";
    char disc[512], mods[512], private_dir[512], path[512], text[2048];
    memset(huge_data, 'Z', sizeof huge_data);
    make_folder(base);
    snprintf(disc, sizeof disc, "%s/disc", base);
    make_folder(disc);
    snprintf(path, sizeof path, "%s/DOA2", disc);
    make_folder(path);
    snprintf(path, sizeof path, "%s/DOA2/bgm.afs", disc);
    {
        /* The third entry is a second copy of the first, as bgm.afs holds
           End_Leifang's and End_Helena's music. */
        static const char *const names[] = {"one.adx", "two.adx", "one.adx"};
        static const uint32_t samples[] = {SECONDS, SECONDS, SECONDS};
        make_archive(path, names, samples, 3u);
    }
    snprintf(path, sizeof path, "%s/DOA2.xbe", disc);
    {
        static const char *const labels[] = {"First Theme", "Second Theme", "First Again"};
        static const char *const files[] = {"one.adx", "two.adx", "one.adx"};
        make_executable(path, DOA2U_MUSIC, true, labels, files, 3u);
    }
    snprintf(mods, sizeof mods, "%s/mods", base);
    make_folder(mods);
    snprintf(jukebox_root, sizeof jukebox_root, "%s/jukebox", base);
    make_folder(jukebox_root);
    snprintf(path, sizeof path, "%s/assignments.txt", jukebox_root);
    remove(path);
    snprintf(path, sizeof path, "%s/doa2u/names.txt", jukebox_root);
    remove(path); /* an earlier run's names would rename the shared track */
    snprintf(path, sizeof path, "%s/doa3", jukebox_root);
    make_folder(path);
    snprintf(path, sizeof path, "%s/doa3/track.adx", jukebox_root);
    write_file(path, "QQQQQQ", 6u);
    snprintf(path, sizeof path, "%s/doa3/huge.adx", jukebox_root);
    write_file(path, huge_data, sizeof huge_data);
    snprintf(path, sizeof path, "%s/doa3/tracks.txt", jukebox_root);
    write_file(path, tracks, sizeof tracks - 1u);

    recomp_mod_loader_reserve(BGM, 5000u);
    CHECK(recomp_mod_loader_install(mods, disc));
    snprintf(private_dir, sizeof private_dir, "%s/private", base);
    recomp_jukebox_prepare(disc, private_dir);
    recomp_jukebox_install(false);
    CHECK(assigning);
    CHECK(target_count == 2u);
    if (target_count == 2u) {
        CHECK(strcmp(targets[0].file, "one.adx") == 0);
        CHECK(strcmp(targets[0].name, "First Theme / First Again") == 0);
        CHECK(strcmp(targets[1].file, "two.adx") == 0);
        CHECK(strcmp(targets[1].name, "Second Theme") == 0);
        CHECK(targets[0].twin == 2 && targets[1].twin == -1);
    }

    const RecompModOverlay *overlay = recomp_mod_overlay(BGM, ARCHIVE_SIZE);
    uint64_t at = 0u, second_at = 0u, twin_at = 0u;
    CHECK(overlay != NULL && recomp_mod_entry_offset(BGM, ARCHIVE_SIZE, 0u, &at) &&
        recomp_mod_entry_offset(BGM, ARCHIVE_SIZE, 1u, &second_at) &&
        recomp_mod_entry_offset(BGM, ARCHIVE_SIZE, 2u, &twin_at));
    snprintf(path, sizeof path, "%s/DOA2/bgm.afs", disc);
    base_file = fopen(path, "rb");
    CHECK(base_file != NULL);
    if (overlay == NULL || base_file == NULL) return;
    CHECK(entry_byte(overlay, at) == 0x80u);

    const int doa3 = find_album("DOA3");
    const int track = doa3 >= 0 ? find_track((unsigned)doa3, "track.adx") : -1;
    const int huge = doa3 >= 0 ? find_track((unsigned)doa3, "huge.adx") : -1;
    CHECK(track >= 0 && huge >= 0);
    if (doa3 >= 0 && track >= 0 && huge >= 0) {
        /* A track that fits plays from the slot. */
        page.album = (unsigned)doa3;
        page.track = (unsigned)track;
        page.target = 0u;
        recomp_jukebox_confirm(ROW_TARGET);
        CHECK(targets[0].album == doa3 && targets[0].track == track);
        CHECK(entry_byte(overlay, at) == 'Q');
        /* The assigned track's first read is a track start: the toast names it. */
        CHECK(toasts == 1u && strcmp(toast_album, "DOA3") == 0 && strcmp(toast_track, "Track") == 0);
        /* The second copy of the same music plays the assignment too, and is
           a track start of its own. */
        CHECK(entry_byte(overlay, twin_at) == 'Q');
        CHECK(toasts == 2u);
        CHECK(entry_byte(overlay, at) == 'Q');
        CHECK(toasts == 3u);
        toasts = 1u; /* the checks below count from the first toast */
        /* The same music reopened (a loop, a probe) is no new track. */
        CHECK(entry_byte(overlay, at) == 'Q');
        CHECK(toasts == 1u);
        /* An entry with no assignment starts no toast, but it is other music:
           the assigned one starting after it is a change again. */
        (void)entry_byte(overlay, second_at);
        CHECK(toasts == 1u);
        CHECK(entry_byte(overlay, at) == 'Q');
        CHECK(toasts == 2u);
        /* A track index past the album (a half-written assignment) names nothing. */
        const int kept = targets[0].track;
        targets[0].track = (int)albums[doa3].count;
        (void)entry_byte(overlay, second_at);
        (void)entry_byte(overlay, at);
        CHECK(toasts == 2u);
        targets[0].track = kept;
        /* Going online mid-run, the open archive plays the entry's own track,
           and going offline again brings the assignment back. */
        recomp_jukebox_set_online(true);
        CHECK(!assigning && entry_byte(overlay, at) == 0x80u);
        CHECK(entry_byte(overlay, twin_at) == 0x80u);
        CHECK(toasts == 2u); /* slots off: the game's own track, no toast */
        recomp_jukebox_set_online(false);
        CHECK(assigning && entry_byte(overlay, at) == 'Q');
        CHECK(toasts == 3u);
        CHECK(entry_byte(overlay, twin_at) == 'Q');
        /* Online, the page plays nothing over the game. */
        recomp_jukebox_set_online(true);
        recomp_jukebox_confirm(ROW_TRACK);
        CHECK(!player.playing && strstr(page.note, "online") != NULL);
        recomp_jukebox_set_online(false);
        /* A boot installed online keeps its slots off after logoff, but
           previews, which read their own files, are not refused. */
        recomp_jukebox_install(true);
        recomp_jukebox_set_online(false);
        CHECK(!assigning && entry_byte(overlay, at) == 0x80u);
        recomp_jukebox_confirm(ROW_TRACK);
        CHECK(strstr(page.note, "online") == NULL);
        recomp_jukebox_install(false);
        CHECK(assigning && entry_byte(overlay, at) == 'Q');
        snprintf(path, sizeof path, "%s/assignments.txt", jukebox_root);
        (void)read_text(path, text, sizeof text);
        CHECK(strstr(text, "one.adx\tDOA3\ttrack.adx") != NULL);

        /* The page reload keeps an assignment that still resolves. */
        recomp_jukebox_page_opened();
        CHECK(targets[0].album == doa3 && targets[0].track == track);
        CHECK(entry_byte(overlay, at) == 'Q');

        /* The saved names match in any case. */
        static const char upper[] = "ONE.ADX\tdoa3\tTRACK.ADX\n";
        write_file(path, upper, sizeof upper - 1u);
        recomp_jukebox_page_opened();
        CHECK(targets[0].album == doa3 && targets[0].track == track);
        CHECK(entry_byte(overlay, at) == 'Q');

        /* A track too big for the slot fails and leaves the working one. */
        page.album = (unsigned)doa3;
        page.track = (unsigned)huge;
        page.target = 0u;
        recomp_jukebox_confirm(ROW_TARGET);
        CHECK(targets[0].album == doa3 && targets[0].track == track);
        CHECK(entry_byte(overlay, at) == 'Q');

        /* A save keeps the lines it cannot place: an album that is missing for
           now, a music entry this build does not list, and a player's comment. */
        static const char held[] =
            "# The Jukebox's assignments: the game's music<TAB>album<TAB>track file. Set in game.\n"
            "# A comment the player keeps.\n"
            "one.adx\tDOA4\tkept.adx\nghost.adx\tDOA3\ttrack.adx\n";
        write_file(path, held, sizeof held - 1u);
        recomp_jukebox_page_opened();
        CHECK(targets[0].album == -1 && targets[0].track == -1);
        page.album = (unsigned)doa3;
        page.track = (unsigned)track;
        page.target = 1u;
        recomp_jukebox_confirm(ROW_TARGET);
        CHECK(targets[1].album == doa3 && targets[1].track == track);
        CHECK(entry_byte(overlay, second_at) == 'Q');
        (void)read_text(path, text, sizeof text);
        CHECK(strstr(text, "two.adx\tDOA3\ttrack.adx") != NULL);
        CHECK(strstr(text, "one.adx\tDOA4\tkept.adx") != NULL);
        CHECK(strstr(text, "ghost.adx\tDOA3\ttrack.adx") != NULL);
        CHECK(strstr(text, "# A comment the player keeps.") != NULL);
        /* The save's own header is written once, not kept and written again. */
        CHECK(count_text(text, "# The Jukebox's assignments:") == 1u);
        CHECK(count_text(text, "one.adx") == 1u);

        /* A comment longer than the reader's 512-byte buffer: its tail looks
           like an assignment, but it stays one comment line and assigns nothing. */
        static char long_comment[640];
        memset(long_comment, 'x', 511u);
        long_comment[0] = '#';
        snprintf(long_comment + 511, sizeof long_comment - 511u, "two.adx\tDOA3\ttrack.adx\n");
        write_file(path, long_comment, strlen(long_comment));
        recomp_jukebox_page_opened();
        CHECK(targets[1].album == -1 && targets[1].track == -1);
        page.target = 0u;
        recomp_jukebox_confirm(ROW_TARGET);
        (void)read_text(path, text, sizeof text);
        CHECK(strstr(text, long_comment) != NULL);

        /* A line of the player's longer than that buffer, and no assignment,
           is kept whole too; a last line without a newline gets one. */
        static char player_text[720], expected[720];
        memset(player_text, 'y', 600u);
        memcpy(player_text + 600, "\n# last, no newline", 19u);
        write_file(path, player_text, 619u);
        page.target = 0u;
        recomp_jukebox_confirm(ROW_TARGET);
        (void)read_text(path, text, sizeof text);
        memset(expected, 'y', 600u);
        memcpy(expected + 600, "\n# last, no newline\n", 20u);
        CHECK(strstr(text, expected) != NULL);

        /* A target the reloaded file no longer names plays its own music. */
        remove(path);
        recomp_jukebox_page_opened();
        CHECK(targets[0].album == -1 && targets[0].track == -1);
        CHECK(targets[1].album == -1 && targets[1].track == -1);
        CHECK(entry_byte(overlay, at) == 0x80u);
        CHECK(entry_byte(overlay, second_at) == 0x80u);
        CHECK(entry_byte(overlay, twin_at) == 0x80u);

        /* IMPORT DISC starts the importer, or says where to import without one. */
        fake_available = false;
        recomp_jukebox_confirm(ROW_IMPORT);
        CHECK(import_starts == 0u && strstr(page.note, "launcher") != NULL);
        fake_available = true;
        recomp_jukebox_confirm(ROW_IMPORT);
        CHECK(import_starts == 1u && strstr(page.note, "disc image") != NULL);
        fake_busy = true;
        recomp_jukebox_confirm(ROW_IMPORT);
        CHECK(import_starts == 1u && strstr(page.note, "Wait") != NULL);
        fake_busy = false;

        /* An import that ends reads the albums again: the new one is listed,
           the page stays on its album, and an assignment keeps its track. */
        page.album = (unsigned)doa3;
        page.track = (unsigned)track;
        page.target = 0u;
        recomp_jukebox_confirm(ROW_TARGET);
        CHECK(entry_byte(overlay, at) == 'Q');
        static const char doa4_tracks[] = "song.adx\t-2\t-2\tSong\n";
        snprintf(path, sizeof path, "%s/doa4", jukebox_root);
        make_folder(path);
        snprintf(path, sizeof path, "%s/doa4/song.adx", jukebox_root);
        write_file(path, "RRRR", 4u);
        snprintf(path, sizeof path, "%s/doa4/tracks.txt", jukebox_root);
        write_file(path, doa4_tracks, sizeof doa4_tracks - 1u);
        const int doa4_before = find_album("DOA4");
        CHECK(doa4_before >= 0 && albums[doa4_before].count == 0u);
        fake_import = RECOMP_JUKEBOX_IMPORT_DONE;
        snprintf(fake_line, sizeof fake_line, "Dead or Alive 4: 1 tracks in jukebox/doa4");
        recomp_jukebox_pump();
        const int doa4 = find_album("DOA4");
        CHECK(doa4 >= 0 && albums[doa4].count == 1u);
        CHECK(page.album == (unsigned)find_album("DOA3"));
        CHECK(targets[0].album == find_album("DOA3") && targets[0].track == track);
        CHECK(entry_byte(overlay, at) == 'Q');
        CHECK(strstr(page.note, "Imported") != NULL && strstr(page.note, "Dead or Alive 4") != NULL);
        /* The result stays on the row after the page's note is gone. */
        recomp_jukebox_page_opened();
        CHECK(strcmp(recomp_jukebox_value(ROW_IMPORT), "Imported") == 0);
        /* One that fails says why and changes nothing. */
        fake_import = RECOMP_JUKEBOX_IMPORT_FAILED;
        snprintf(fake_line, sizeof fake_line, "Not a Dead or Alive 3 or Dead or Alive 4 disc.");
        recomp_jukebox_pump();
        CHECK(strstr(page.note, "Not imported") != NULL && strstr(page.note, "Not a Dead") != NULL);
        recomp_jukebox_page_opened();
        CHECK(strcmp(recomp_jukebox_value(ROW_IMPORT), "Not imported") == 0);
        /* A new import clears it. */
        recomp_jukebox_confirm(ROW_IMPORT);
        CHECK(strcmp(recomp_jukebox_value(ROW_IMPORT), "Import Disc") == 0);
        CHECK(targets[0].album == find_album("DOA3") && entry_byte(overlay, at) == 'Q');
        /* The page's lists: the slots, what each plays, and the shown album's tracks. */
        unsigned song_album = 99u, song_track = 99u;
        CHECK(strcmp(recomp_jukebox_slot_name(0u), targets[0].name) == 0 && recomp_jukebox_slot_name(target_count) == NULL);
        CHECK(recomp_jukebox_slot_song(0u, &song_album, &song_track) &&
            song_album == (unsigned)find_album("DOA3") && song_track == (unsigned)track);
        CHECK(!recomp_jukebox_slot_song(1u, &song_album, &song_track) && song_album == 0u && song_track == 1u);
        CHECK(strcmp(recomp_jukebox_track_name(0u), albums[page.album].tracks[0].name) == 0 &&
            recomp_jukebox_track_name(albums[page.album].count) == NULL && !recomp_jukebox_previewing(0u));
        /* The status line says what the slot plays, or the last action. */
        recomp_jukebox_choose(ROW_TARGET, 0u); /* clears the page note */
        CHECK(strstr(recomp_jukebox_status(), ": DOA3 - ") != NULL);
        recomp_jukebox_confirm(ROW_ASSIGNED);
        CHECK(strstr(recomp_jukebox_status(), "plays its own music again") != NULL);
        recomp_jukebox_choose(ROW_TARGET, 0u);
        CHECK(targets[0].album < 0);
        CHECK(strstr(recomp_jukebox_status(), ": Default") != NULL);
        /* The next run starts with DOA4 empty again. */
        snprintf(path, sizeof path, "%s/doa4/song.adx", jukebox_root);
        remove(path);
        snprintf(path, sizeof path, "%s/doa4/tracks.txt", jukebox_root);
        remove(path);
    }
    fclose(base_file);
    base_file = NULL;
    recomp_mod_loader_shutdown();
    recomp_mod_loader_reserve(NULL, 0u);
}

/* A preview's own start names its album and track too. */
static void test_preview_toast(void)
{
    const char *path = "jukebox-test-preview.adx";
    int16_t pcm[2u * 64u] = {0};
    size_t size = 0u;
    uint8_t *adx = recomp_adx_encode(pcm, 64u, 2u, 8000u, -1, -1, &size);
    CHECK(adx != NULL);
    if (adx == NULL) return;
    write_file(path, adx, size);
    free(adx);
    static Track track;
    static Album album;
    memset(&track, 0, sizeof track);
    memset(&album, 0, sizeof album);
    snprintf(track.path, sizeof track.path, "%s", path);
    snprintf(track.name, sizeof track.name, "Preview Song");
    album.tracks = &track;
    album.count = 1u;
    snprintf(album.tab, sizeof album.tab, "DOA3");
    albums[0] = album;
    album_count = 1u;
    toasts = 0u;
    play(0u, 0u);
    CHECK(player.playing && toasts == 1u);
    CHECK(strcmp(toast_album, "DOA3") == 0 && strcmp(toast_track, "Preview Song") == 0);
    stop();
    memset(&albums[0], 0, sizeof albums[0]);
    album_count = 0u;
    remove(path);
}

/* A large feed catch-up stays within audio_output's 160,000-byte submit cap. */
static void test_feed_cap(void)
{
    const char *path = "jukebox-test-feed-cap.adx";
    const uint32_t total_frames = 45000u;
    int16_t *pcm = calloc((size_t)total_frames * 2u, sizeof *pcm);
    CHECK(pcm != NULL);
    if (pcm == NULL) return;
    size_t size = 0u;
    uint8_t *adx = recomp_adx_encode(pcm, total_frames, 2u, 48000u, -1, -1, &size);
    free(pcm);
    CHECK(adx != NULL);
    if (adx == NULL) return;
    write_file(path, adx, size);
    free(adx);
    static Track track;
    static Album album;
    memset(&track, 0, sizeof track);
    memset(&album, 0, sizeof album);
    snprintf(track.path, sizeof track.path, "%s", path);
    snprintf(track.name, sizeof track.name, "Long Track");
    album.tracks = &track;
    album.count = 1u;
    snprintf(album.tab, sizeof album.tab, "DOA3");
    albums[0] = album;
    album_count = 1u;
    play(0u, 0u);
    CHECK(player.playing);
    /* 750 ms elapsed + 120 ms lead = 41,760 frames (> 40,000, leaving 130 ms before 1 s stall reset). */
    player.start_ms -= 750.0;
    allow_submit = true;
    last_submit_bytes = 0u;
    feed();
    allow_submit = false;
    CHECK(last_submit_bytes == 40000u * 4u && player.sent == 40000u);
    stop();
    memset(&albums[0], 0, sizeof albums[0]);
    album_count = 0u;
    remove(path);
}

/* The page's deck: what plays and how far, its levels, and the page staying
   on the track as Play All moves on. */
static void test_deck(void)
{
    const char *path = "jukebox-test-deck.adx";
    enum { RATE = 8000, FRAMES = 2 * RATE };
    int16_t *pcm = calloc((size_t)FRAMES * 2u, sizeof *pcm);
    CHECK(pcm != NULL);
    if (pcm == NULL) return;
    size_t size = 0u;
    uint8_t *adx = recomp_adx_encode(pcm, FRAMES, 2u, RATE, -1, -1, &size);
    free(pcm);
    CHECK(adx != NULL);
    if (adx == NULL) return;
    write_file(path, adx, size);
    free(adx);
    static Track tracks[2];
    memset(tracks, 0, sizeof tracks);
    for (unsigned t = 0u; t < 2u; ++t) {
        snprintf(tracks[t].path, sizeof tracks[t].path, "%s", path);
        snprintf(tracks[t].name, sizeof tracks[t].name, t == 0u ? "First" : "Second");
    }
    memset(&albums[0], 0, sizeof albums[0]);
    albums[0].tracks = tracks;
    albums[0].count = 2u;
    snprintf(albums[0].tab, sizeof albums[0].tab, "DOA3");
    album_count = 1u;
    unsigned count = 0u, seconds = 9u, length = 9u, loops = 9u;
    CHECK(strcmp(recomp_jukebox_album_name(0u, &count), "DOA3") == 0 && count == 2u &&
        recomp_jukebox_album_name(1u, &count) == NULL);
    CHECK(!recomp_jukebox_progress(&seconds, &length, &loops) && recomp_jukebox_playing() == NULL);

    /* 1.6 seconds in, by steps short of a stall: the time is what is heard,
       behind what is queued. */
    mode = MODE_ALBUM;
    page.album = page.track = 0u;
    play(0u, 0u);
    allow_submit = true;
    for (unsigned step = 0u; step < 2u; ++step) {
        player.start_ms -= 800.0;
        feed();
    }
    allow_submit = false;
    CHECK(player.sent > RATE && recomp_jukebox_progress(&seconds, &length, &loops) && seconds == 1u && length == 2u &&
        loops == 0u);
    CHECK(strcmp(recomp_jukebox_playing(), "DOA3 - First") == 0);
    float levels[METER_BANDS];
    recomp_jukebox_levels(levels, METER_BANDS);
    CHECK(levels[0] == 0.0f && levels[METER_BANDS - 1u] == 0.0f); /* the track is silent */

    /* Progress and loop count follow the heard sample even after the decoder
       wraps ahead of the ear. Use a controlled clock so host pauses cannot race
       the 2.0 s loop boundary. */
    use_test_clock = true;
    test_clock_ms = 10000.0;
    tracks[0].loop_start = RATE;
    tracks[0].loop_end = 2 * RATE;
    play(0u, 0u);
    allow_submit = true;
    for (unsigned step = 0u; step < 3u; ++step) {
        test_clock_ms += step < 2u ? 800.0 : 320.0; /* 1.92 s heard; +120 ms lead wraps past 2.0 s */
        feed();
    }
    CHECK(player.passes == 1u && player.sent > 2u * RATE);
    CHECK(recomp_jukebox_progress(&seconds, &length, &loops) && seconds == 1u && length == 2u && loops == 0u);
    test_clock_ms += 200.0; /* 2.12 s heard: 0.12 s into loop 1 (at loop_start = 1 s) */
    feed();
    allow_submit = false;
    CHECK(recomp_jukebox_progress(&seconds, &length, &loops) && seconds == 1u && length == 2u && loops == 1u);
    tracks[0].loop_start = tracks[0].loop_end = 0;

    /* Its end moves Play All on, and the page with it; a page on another track stays. */
    player.finished = true;
    test_clock_ms += 5000.0;
    recomp_jukebox_pump();
    CHECK(player.playing && player.track == 1u && page.track == 1u);
    page.track = 0u;
    player.finished = true;
    test_clock_ms += 5000.0;
    recomp_jukebox_pump();
    CHECK(player.playing && player.track == 0u && page.track == 0u);
    page.track = 1u;
    player.finished = true;
    test_clock_ms += 5000.0;
    recomp_jukebox_pump();
    CHECK(player.track == 1u && page.track == 1u);
    stop();
    use_test_clock = false;
    mode = MODE_REPEAT;
    memset(&albums[0], 0, sizeof albums[0]);
    album_count = 0u;
    remove(path);

    /* A tone lights its own band the most, and silence none. */
    static int16_t ring[METER_RING];
    const double rate = 44100.0, hz = 60.0 * pow(200.0, 6.0 / 11.0);
    for (unsigned i = 0u; i < METER_RING; ++i) ring[i] = (int16_t)(16000.0 * sin(2.0 * 3.14159265358979 * hz * i / rate));
    float tone[12];
    band_levels(ring, 4096u, rate, tone, 12u);
    for (unsigned b = 0u; b < 12u; ++b) CHECK(b == 6u ? tone[b] == 1.0f : tone[b] < tone[6]);
    memset(ring, 0, sizeof ring);
    band_levels(ring, 4096u, rate, tone, 12u);
    for (unsigned b = 0u; b < 12u; ++b) CHECK(tone[b] == 0.0f);
}

/* The Online theme starts before logon and keeps playing into match setup.
   Use the imported stereo ADX from the rotation fixture over a mono original. */
static void test_online_theme(const char *base, const char *disc, const char *priv)
{
    enum { ONLINE = 64 };
    char path[PATH_SIZE], mods[PATH_SIZE];
    const char *files[ONLINE + 1];
    uint32_t samples[ONLINE + 1];
    for (unsigned i = 0u; i < ONLINE; ++i) {
        files[i] = "unused.adx";
        samples[i] = 1u;
    }
    files[ONLINE] = "lobby.adx";
    samples[ONLINE] = SECONDS;
    snprintf(path, sizeof path, "%s/DOA2/bgm.afs", disc);
    make_archive(path, files, samples, ONLINE + 1u);
    snprintf(path, sizeof path, "%s/DOA2.xbe", disc);
    const char *labels[] = {"Lobby"};
    make_executable(path, DOA2U_MUSIC, true, labels, &files[ONLINE], 1u);
    snprintf(mods, sizeof mods, "%s/mods", base);
    make_folder(mods);
    snprintf(path, sizeof path, "%s/jukebox/assignments.txt", base);
    static const char assignment[] = "lobby.adx\tDOA3\t01.adx\n";
    write_file(path, assignment, sizeof assignment - 1u);
    recomp_mod_loader_reserve(BGM, recomp_jukebox_prepare(disc, priv));
    CHECK(recomp_mod_loader_install(mods, disc));
    recomp_jukebox_install(false);
    CHECK(target_count == 1u && targets[0].entry == ONLINE && targets[0].album == find_album("DOA3"));
    const RecompModOverlay *overlay = recomp_mod_overlay(BGM, ARCHIVE_SIZE);
    uint64_t at = 0u;
    snprintf(path, sizeof path, "%s/DOA2/bgm.afs", disc);
    base_file = fopen(path, "rb");
    CHECK(base_file != NULL && overlay != NULL && recomp_mod_entry_offset(BGM, ARCHIVE_SIZE, ONLINE, &at));
    if (base_file != NULL && overlay != NULL) {
        allow_submit = true;
        recomp_jukebox_music_start(ONLINE, 0x0010001cu);
        CHECK(entry_byte(overlay, at) == 0x80u && entry_byte(overlay, at + 7u) == 1u);
        CHECK(entry_byte(overlay, at + 512u) == 'a');
        CHECK(player.playing && player.versus && !player.user && music_mute_handle_stub == 0x0010001cu);
        CHECK(toasts == 1u && strcmp(toast_album, "DOA3") == 0);
        feed();
        const uint64_t sent = player.sent;
        const unsigned before = resets;
        recomp_jukebox_set_online(true);
        CHECK(!assigning && entry_byte(overlay, at + 512u) == 'a');
        CHECK(sent > 0u && player.sent == sent && resets == before);
        player.start_ms -= 50.0;
        feed();
        CHECK(player.sent > sent && resets == before);
        CHECK(music_mute_handle_stub == 0x0010001cu);
        allow_submit = false;
        recomp_jukebox_music_start(1, 0x0010001cu);
        CHECK(!player.playing && music_mute_handle_stub == 0u);
    }
    if (base_file != NULL) fclose(base_file);
    base_file = NULL;

    recomp_jukebox_install(true);
    recomp_jukebox_music_start(ONLINE, 0x0010001cu);
    CHECK(player.playing && player.versus && !assigning && music_mute_handle_stub == 0x0010001cu);
    recomp_jukebox_install(false);
    page.target = page.album = page.track = 0u; /* assigning the original to itself */
    recomp_jukebox_confirm(ROW_TARGET);
    recomp_jukebox_music_start(ONLINE, 0x0010001cu);
    CHECK(!player.playing && music_mute_handle_stub == 0u);
    recomp_mod_loader_shutdown();
    recomp_mod_loader_reserve(NULL, 0u);
}

/* Versus/Online Versus music rotation: battle theme filtering, game-by-game
   rotation, shuffle without back-to-back repeats, persistence, online &
   rollback safety, and host-side music mute/volume following. */
static void test_versus_rotation(const char *base)
{
    char disc[PATH_SIZE], priv[PATH_SIZE], path[PATH_SIZE], adx_path[PATH_SIZE];
    snprintf(disc, sizeof disc, "%s-disc", base);
    snprintf(priv, sizeof priv, "%s/private", base);
    make_folder(base);
    make_folder(disc);
    make_folder(priv);
    snprintf(path, sizeof path, "%s/DOA2", disc); make_folder(path);
    snprintf(path, sizeof path, "%s/jukebox", base); make_folder(path);
    snprintf(path, sizeof path, "%s/jukebox/doa3", base); make_folder(path);
    snprintf(path, sizeof path, "%s/jukebox/doa4", base); make_folder(path);
    snprintf(path, sizeof path, "%s/jukebox/doaxbv", base); make_folder(path);

    /* Real encoded short ADX file that load() can decode. */
    int16_t pcm[2 * 2048];
    memset(pcm, 0, sizeof pcm);
    size_t enc_size = 0u;
    uint8_t *enc_data = recomp_adx_encode(pcm, 2048u, 2u, 44100u, 0, 2048, &enc_size);
    CHECK(enc_data != NULL && enc_size > 0u);

    /* Synthetic DOA2U bgm.afs with 2 fighter themes (normal + remix) and 1 menu track (fits AFS_NAMES_AT). */
    const char *const files[] = {"bgm_doa2_ks.adx", "rmx_ks.adx", "bgm_doa2_sel.adx"};
    const char *const labels[] = {"Kasumi", "Remix_Kasumi", "Select"};
    const uint32_t samples[] = {SECONDS, SECONDS, SECONDS};
    snprintf(path, sizeof path, "%s/DOA2/bgm.afs", disc);
    make_archive(path, files, samples, 3u);
    snprintf(path, sizeof path, "%s/DOA2.xbe", disc);
    make_executable(path, DOA2U_MUSIC, true, labels, files, 3u);

    /* DOA3: 2 fighter themes (01, 02) + 1 menu (18) + 1 movie (m_intro). */
    const char *const doa3_files[] = {"01.adx", "02.adx", "18.adx", "m_intro.adx"};
    for (unsigned i = 0u; i < 4u; ++i) {
        snprintf(adx_path, sizeof adx_path, "%s/jukebox/doa3/%s", base, doa3_files[i]);
        write_file(adx_path, enc_data, enc_size);
    }
    const char *doa3_txt =
        "#title\tDead or Alive 3\n"
        "01.adx\t-1\t-1\tKasumi\n"
        "02.adx\t-1\t-1\tLeon\n"
        "18.adx\t-1\t-1\tCharacter Select\n"
        "m_intro.adx\t-2\t-2\tIntro\n";
    snprintf(path, sizeof path, "%s/jukebox/doa3/tracks.txt", base);
    write_file(path, doa3_txt, strlen(doa3_txt));

    /* DOA4: 1 fighter theme, 1 remix, 1 menu, 1 movie, plus non-.adx / non-delimited decoys. */
    const char *const doa4_files[] = {
        "01_bgm_kas.adx", "30_rmx_aya.adx", "20_bgm_select.adx", "m_ed.adx",
        "01_bgm_kas_alt.wav", "01_bgm_kasumi.adx"
    };
    for (unsigned i = 0u; i < 6u; ++i) {
        snprintf(adx_path, sizeof adx_path, "%s/jukebox/doa4/%s", base, doa4_files[i]);
        write_file(adx_path, enc_data, enc_size);
    }
    const char *doa4_txt =
        "#title\tDead or Alive 4\n"
        "01_bgm_kas.adx\t-1\t-1\tKasumi\n"
        "30_rmx_aya.adx\t-1\t-1\tAyane (Remix)\n"
        "20_bgm_select.adx\t-1\t-1\tCharacter Select\n"
        "m_ed.adx\t-2\t-2\tEnding\n"
        "01_bgm_kas_alt.wav\t-1\t-1\tKasumi WAV\n"
        "01_bgm_kasumi.adx\t-1\t-1\tKasumi Extra\n";
    snprintf(path, sizeof path, "%s/jukebox/doa4/tracks.txt", base);
    write_file(path, doa4_txt, strlen(doa4_txt));

    /* DOAX: excluded from character battle rotation. */
    snprintf(adx_path, sizeof adx_path, "%s/jukebox/doaxbv/01.adx", base);
    write_file(adx_path, enc_data, enc_size);
    const char *doax_txt = "#title\tDOAX\n01.adx\t-1\t-1\tBeach Song\n";
    snprintf(path, sizeof path, "%s/jukebox/doaxbv/tracks.txt", base);
    write_file(path, doax_txt, strlen(doax_txt));

    snprintf(path, sizeof path, "%s/jukebox/assignments.txt", base);
    remove(path);

    CHECK(recomp_jukebox_prepare(disc, priv) > 0u);
    /* Classification: DOA2U (2: ks, rmx_ks), DOA3 (2: 01, 02), DOA4 (2: bgm_kas, rmx_aya) = 6 total. */
    CHECK(versus_pool.active_albums == 3u && versus_pool.total == 6u);

    /* Point DOA2U's synthetic tracks to a real ADX file so play_versus() can decode them too. */
    snprintf(adx_path, sizeof adx_path, "%s/jukebox/doa3/01.adx", base);
    for (unsigned t = 0u; t < albums[0].count; ++t) {
        snprintf(albums[0].tracks[t].path, sizeof albums[0].tracks[t].path, "%s", adx_path);
        albums[0].tracks[t].offset = 0u;
        albums[0].tracks[t].size = 0u;
    }

    recomp_jukebox_install(false);
    CHECK(recomp_jukebox_choices(ROW_VERSUS) == 3u);
    CHECK(recomp_jukebox_choice(ROW_VERSUS) == 0u);
    CHECK(strcmp(recomp_jukebox_value(ROW_VERSUS), "Original") == 0);

    /* Original mode: does not override Versus BGM. */
    music_mute_handle_stub = 0u;
    recomp_jukebox_versus_select_bgm(0u);
    recomp_jukebox_music_start(0, 0x0010001cu);
    CHECK(!player.playing && music_mute_handle_stub == 0u);

    /* Switch to All Games (Rotate): persists @versus\trotate and rotates DOA2U -> DOA3 -> DOA4 -> DOA2U. */
    recomp_jukebox_choose(ROW_VERSUS, VERSUS_ROTATE);
    CHECK(strcmp(recomp_jukebox_value(ROW_VERSUS), "All Games") == 0);
    char saved[512];
    snprintf(path, sizeof path, "%s/jukebox/assignments.txt", base);
    CHECK(read_text(path, saved, sizeof saved) > 0u && strstr(saved, "@versus\trotate\n") != NULL);

    /* A zero DirectSound buffer handle cannot be muted, so it must not consume a rotation slot. */
    const unsigned cursor_before_zero = versus_pool.album_cursor;
    recomp_jukebox_versus_select_bgm(0u);
    recomp_jukebox_music_start(0, 0u);
    CHECK(!player.playing && versus_pool.album_cursor == cursor_before_zero);

    const char *const expected_tabs[] = {"DOA2U", "DOA3", "DOA4", "DOA2U", "DOA3", "DOA4", "DOA2U"};
    for (unsigned i = 0u; i < 7u; ++i) {
        /* Calling select_bgm twice (like FUN_000cb220 then FUN_000cb270) only advances once on music_start. */
        recomp_jukebox_versus_select_bgm((uint8_t)i);
        recomp_jukebox_versus_select_bgm((uint8_t)i);
        recomp_jukebox_music_start((int32_t)i, 0x0010001cu);
        CHECK(player.playing && player.versus && music_mute_handle_stub == 0x0010001cu);
        CHECK(strcmp(albums[player.album].tab, expected_tabs[i]) == 0);
    }

    /* Feeding waits for the muted BGM buffer to start playing, then submits at its live volume. */
    allow_submit = true;
    last_submit_bytes = 0u;
    last_submit_volume = 0;
    music_mute_playing_stub = false;
    feed();
    CHECK(last_submit_bytes == 0u && !player.versus_seen_playing);
    music_mute_playing_stub = true;
    music_mute_volume_stub = -950;
    feed();
    CHECK(player.versus_seen_playing && last_submit_bytes > 0u && last_submit_volume == -950);
    /* Pausing the BGM buffer pauses host playback; resuming continues. */
    const unsigned resets_before = resets;
    music_mute_playing_stub = false;
    feed();
    CHECK(player.versus_paused && resets == resets_before + 1u);
    music_mute_playing_stub = true;
    feed();
    CHECK(!player.versus_paused);
    allow_submit = false;

    /* Rollback replay frames must not advance rotation, pause, or reset the voice. */
    const unsigned cur_album = player.album, cur_track = player.track;
    const unsigned replay_resets = resets;
    allow_submit = true;
    recomp_jukebox_set_rollback_replaying(true);
    music_mute_playing_stub = false;
    feed();
    allow_submit = false;
    CHECK(!player.versus_paused && resets == replay_resets);
    music_mute_playing_stub = true;
    recomp_jukebox_versus_select_bgm(5u);
    recomp_jukebox_music_start(5, 0x0010001cu);
    recomp_jukebox_music_start(0x10, 0x0010001cu);
    CHECK(player.playing && player.versus && player.album == cur_album && player.track == cur_track);
    recomp_jukebox_set_rollback_replaying(false);

    /* Non-looping Versus restart clears ADX predictor history. */
    player.finished = true;
    player.sent = 0u;
    player.start_ms = now_ms() - 1000.0;
    player.decoder.history[0][0] = 1234;
    player.decoder.history[0][1] = -5678;
    feed();
    CHECK(!player.finished && player.decoder.history[0][0] == 0 && player.decoder.history[0][1] == 0);

    /* Non-Versus BGM start (e.g. Character Select 0x10) stops Versus override and unmutes. */
    recomp_jukebox_music_start(0x10, 0x0010001cu);
    CHECK(!player.playing && music_mute_handle_stub == 0u);

    /* Online boot still loads @versus from assignments.txt and plays Versus rotation! */
    recomp_jukebox_install(true);
    CHECK(versus_mode == VERSUS_ROTATE);
    recomp_jukebox_versus_select_bgm(2u);
    recomp_jukebox_music_start(2, 0x0010001cu);
    CHECK(player.playing && player.versus && music_mute_handle_stub == 0x0010001cu);
    stop();

    /* Shuffle mode: visits all 6 battle themes in one deck, then never repeats back-to-back. */
    recomp_jukebox_choose(ROW_VERSUS, VERSUS_SHUFFLE);
    CHECK(read_text(path, saved, sizeof saved) > 0u && strstr(saved, "@versus\tshuffle\n") != NULL);
    unsigned seen[6] = {0};
    unsigned prev_a = 999u, prev_t = 999u;
    for (unsigned round = 0u; round < 12u; ++round) {
        recomp_jukebox_versus_select_bgm(1u);
        recomp_jukebox_music_start(1, 0x0010001cu);
        CHECK(player.playing && player.versus);
        CHECK(player.album != prev_a || player.track != prev_t);
        prev_a = player.album;
        prev_t = player.track;
        if (round < 6u) {
            for (unsigned k = 0u; k < versus_pool.total; ++k)
                if (versus_pool.tracks[k].album == player.album && versus_pool.tracks[k].track == player.track)
                    ++seen[k];
        }
    }
    for (unsigned k = 0u; k < 6u; ++k) CHECK(seen[k] == 1u);
    stop();

    /* Returning to Original omits @versus from assignments.txt. */
    recomp_jukebox_choose(ROW_VERSUS, VERSUS_ORIGINAL);
    CHECK(read_text(path, saved, sizeof saved) > 0u && strstr(saved, "@versus") == NULL);

    /* Changing Versus Music while assignments are unloaded (e.g. online boot) preserves saved slot rows. */
    const char *kept_line = "kasumi.adx\tDOA3\t01.adx\n";
    write_file(path, kept_line, strlen(kept_line));
    recomp_jukebox_install(true);
    CHECK(!assigning && !assignments_loaded);
    recomp_jukebox_choose(ROW_VERSUS, VERSUS_ROTATE);
    CHECK(read_text(path, saved, sizeof saved) > 0u && strstr(saved, "@versus\trotate\n") != NULL &&
        strstr(saved, kept_line) != NULL);
    free(enc_data);
    test_online_theme(base, disc, priv);
}

static void write_wav(const char *path, uint32_t frames, uint32_t rate, uint16_t channels)
{
    const uint32_t data_bytes = frames * channels * 2u;
    uint8_t header[44];
    memcpy(header, "RIFF", 4u);
    put32(header + 4u, 36u + data_bytes);
    memcpy(header + 8u, "WAVEfmt ", 8u);
    put32(header + 16u, 16u);
    header[20] = 1u; header[21] = 0u;
    header[22] = (uint8_t)channels; header[23] = 0u;
    put32(header + 24u, rate);
    put32(header + 28u, rate * channels * 2u);
    header[32] = (uint8_t)(channels * 2u); header[33] = 0u;
    header[34] = 16u; header[35] = 0u;
    memcpy(header + 36u, "data", 4u);
    put32(header + 40u, data_bytes);
    FILE *file = fopen(path, "wb");
    CHECK(file != NULL);
    if (file == NULL) return;
    CHECK(fwrite(header, 1u, sizeof header, file) == sizeof header);
    for (uint32_t i = 0u; i < frames * channels; ++i) {
        const int16_t sample = (int16_t)(1000 * (int)((i / channels) % 8u));
        CHECK(fwrite(&sample, sizeof sample, 1u, file) == 1u);
    }
    fclose(file);
}

/* user_music/ MP3, WAV and FLAC files become the USER album, preview on the
   host, assign to slots over the muted original BGM, and join Stage Music
   Random alongside imported stage/battle themes. */
static void use_test_adx(const char *adx_path)
{
    /* Point the synthetic DOA2U tracks at real ADX frames for playback tests. */
    for (unsigned t = 0u; t < albums[0].count; ++t) {
        snprintf(albums[0].tracks[t].path, sizeof albums[0].tracks[t].path, "%s", adx_path);
        albums[0].tracks[t].offset = 0u;
        albums[0].tracks[t].size = 0u;
    }
}

static void test_user_music_and_stage_random(const char *base)
{
    char disc[512], priv[512], mods[512], path[512], music_dir[512], saved[2048];
    char adx_path[512];
    make_folder(base);
    snprintf(disc, sizeof disc, "%s/disc", base);
    snprintf(priv, sizeof priv, "%s/private", base);
    snprintf(mods, sizeof mods, "%s/mods", base);
    snprintf(music_dir, sizeof music_dir, "%s/user_music", base);
    make_folder(disc); make_folder(priv); make_folder(mods); make_folder(music_dir);
    snprintf(path, sizeof path, "%s/DOA2", disc); make_folder(path);

    int16_t pcm[2 * 2048];
    memset(pcm, 0, sizeof pcm);
    for (unsigned i = 0u; i < 2048u; ++i) pcm[2u * i] = pcm[2u * i + 1u] = (int16_t)(i * 3);
    size_t enc_size = 0u;
    uint8_t *enc_data = recomp_adx_encode(pcm, 2048u, 2u, 44100u, 0, 2048, &enc_size);
    CHECK(enc_data != NULL && enc_size > 0u);
    if (enc_data == NULL) return;
    snprintf(adx_path, sizeof adx_path, "%s/real.adx", base);
    write_file(adx_path, enc_data, enc_size);

    static const char *const files[] = {"bgm_doa2_ks.adx", "bgm_doa2_sel.adx"};
    static const char *const labels[] = {"Kasumi", "Select"};
    static const uint32_t samples[] = {SECONDS, SECONDS};
    snprintf(path, sizeof path, "%s/DOA2/bgm.afs", disc);
    make_archive(path, files, samples, 2u);
    snprintf(path, sizeof path, "%s/DOA2.xbe", disc);
    make_executable(path, DOA2U_MUSIC, true, labels, files, 2u);
    snprintf(path, sizeof path, "%s/My Song.wav", music_dir);
    write_wav(path, 11025u, 44100u, 2u);
    snprintf(path, sizeof path, "%s/jukebox", base);
    make_folder(path);
    snprintf(path, sizeof path, "%s/jukebox/assignments.txt", base);
    remove(path);
#ifdef _WIN32
    _putenv_s("RECOMP_USER_MUSIC", music_dir);
#else
    setenv("RECOMP_USER_MUSIC", music_dir, 1);
#endif
    recomp_mod_loader_shutdown();
    recomp_mod_loader_reserve(BGM, 5000u);
    CHECK(recomp_mod_loader_install(mods, disc));
    recomp_jukebox_prepare(disc, priv);
    CHECK(recomp_user_music_count() == 1u);
    const int user = find_album("USER");
    CHECK(user >= 0 && albums[user].count == 1u);
    if (user < 0 || albums[user].count != 1u) {
        free(enc_data);
        return;
    }
    CHECK(strcmp(albums[user].tracks[0].name, "My Song") == 0);
    CHECK(strcmp(albums[user].tracks[0].file, "My Song.wav") == 0);
    CHECK(albums[user].tracks[0].user_id != 0u);
    use_test_adx(adx_path);
    recomp_jukebox_install(false);
    CHECK(target_count == 2u);
    CHECK(stage_pool.total == 2u); /* DOA2U Kasumi stage theme + user song */

    /* Stage Music Random does not replace a Versus start while Versus Music is Original. */
    recomp_jukebox_choose(ROW_STAGES, STAGE_RANDOM);
    const unsigned stage_deck_before = stage_pool.deck_at;
    music_mute_handle_stub = 0u;
    recomp_jukebox_versus_select_bgm(0u);
    recomp_jukebox_music_start(0, 0x0010001cu);
    CHECK(!player.playing && music_mute_handle_stub == 0u);
    CHECK(stage_pool.deck_at == stage_deck_before);
    recomp_jukebox_choose(ROW_STAGES, STAGE_ORIGINAL);

    /* Preview plays the host decoder, not an ADX file, and drives deck progress/levels. */
    page.album = (unsigned)user;
    page.track = 0u;
    allow_submit = true;
    recomp_jukebox_confirm(ROW_TRACK);
    CHECK(player.playing && player.user && !player.versus);
    player.start_ms -= 500.0;
    last_submit_bytes = 0u;
    feed();
    CHECK(last_submit_bytes > 0u);
    unsigned u_sec = 9u, u_len = 9u, u_loops = 9u;
    CHECK(recomp_jukebox_progress(&u_sec, &u_len, &u_loops) && u_loops == 0u);
    float u_levels[METER_BANDS];
    memset(meter_held, 0, sizeof meter_held);
    recomp_jukebox_levels(u_levels, METER_BANDS);
    bool any_level = false;
    for (unsigned b = 0u; b < METER_BANDS; ++b)
        if (u_levels[b] > 0.0f) any_level = true;
    CHECK(any_level);
    allow_submit = false;
    stop();

    /* Slot assignment uses the host override over the muted original BGM. */
    page.album = (unsigned)user;
    page.track = 0u;
    page.target = 0u;
    recomp_jukebox_confirm(ROW_TARGET);
    CHECK(targets[0].album == user && targets[0].track == 0);
    snprintf(path, sizeof path, "%s/jukebox/assignments.txt", base);
    CHECK(read_text(path, saved, sizeof saved) > 0u &&
        strstr(saved, "bgm_doa2_ks.adx\tUSER\tMy Song.wav\n") != NULL);
    music_mute_handle_stub = 0u;
    recomp_jukebox_music_start(0, 0x0010001cu);
    CHECK(player.playing && player.user && player.versus && music_mute_handle_stub == 0x0010001cu);
    allow_submit = true;
    player.start_ms -= 500.0;
    last_submit_bytes = 0u;
    feed();
    CHECK(last_submit_bytes > 0u);
    allow_submit = false;
    recomp_jukebox_music_start(1, 0x0010001cu); /* menu track: no override */
    CHECK(!player.playing && music_mute_handle_stub == 0u);

    /* Stage Music Random overrides stage entries with a shuffled pool. */
    CHECK(recomp_jukebox_choices(ROW_STAGES) == 2u && recomp_jukebox_choice(ROW_STAGES) == 0u);
    recomp_jukebox_choose(ROW_STAGES, STAGE_RANDOM);
    CHECK(strcmp(recomp_jukebox_value(ROW_STAGES), "Random") == 0);
    CHECK(strstr(recomp_jukebox_status(), "random") != NULL);
    CHECK(read_text(path, saved, sizeof saved) > 0u && strstr(saved, "@stages\trandom\n") != NULL);
    unsigned first_a = 999u, first_t = 999u;
    for (unsigned round = 0u; round < 2u; ++round) {
        recomp_jukebox_music_start(0, 0x0010001cu);
        CHECK(player.playing && player.versus && music_mute_handle_stub == 0x0010001cu);
        if (round == 0u) { first_a = player.album; first_t = player.track; }
        else CHECK(player.album != first_a || player.track != first_t);
    }
    stop();

    /* Opening the page keeps the stage deck, its cursor and no-repeat memory. */
    const TrackRef stage_last = stage_pool.last;
    CHECK(stage_pool.deck_count == 2u && stage_pool.deck_at == 2u && stage_pool.has_last);
    recomp_jukebox_page_opened();
    use_test_adx(adx_path); /* The library reload restored the synthetic archive paths. */
    CHECK(stage_pool.total == 2u && stage_pool.deck_count == 2u && stage_pool.deck_at == 2u);
    CHECK(stage_pool.has_last && stage_pool.last.album == stage_last.album &&
        stage_pool.last.track == stage_last.track);
    recomp_jukebox_music_start(0, 0x0010001cu);
    CHECK(player.playing && (player.album != stage_last.album || player.track != stage_last.track));
    stop();

    /* Rollback replay does not change the stage choice. */
    recomp_jukebox_music_start(0, 0x0010001cu);
    const unsigned held_a = player.album, held_t = player.track;
    recomp_jukebox_set_rollback_replaying(true);
    recomp_jukebox_music_start(0, 0x0010001cu);
    recomp_jukebox_set_rollback_replaying(false);
    CHECK(player.playing && player.album == held_a && player.track == held_t);
    stop();
    /* When a stage slot also has a manual ADX assignment, the muted bgm.afs
       entry starting must not overwrite Stage Music Random's toast. */
    {
        const int saved_album = targets[0].album, saved_track = targets[0].track;
        const int saved_entry = targets[0].entry;
        targets[0].album = 0;
        targets[0].track = 1;
        if (targets[0].entry < 0) targets[0].entry = 0;
        toasts = 0u;
        recomp_jukebox_music_start(0, 0x0010001cu);
        CHECK(player.playing && player.versus && toasts == 1u);
        const char *want_album = albums[player.album].tab;
        const char *want_track = albums[player.album].tracks[player.track].name;
        CHECK(strcmp(toast_album, want_album) == 0 && strcmp(toast_track, want_track) == 0);
        (void)entry_start(BGM, (unsigned)targets[0].entry, NULL);
        CHECK(toasts == 1u && strcmp(toast_album, want_album) == 0 && strcmp(toast_track, want_track) == 0);
        stop();
        (void)entry_start(BGM, (unsigned)targets[0].entry, NULL);
        CHECK(toasts == 2u && strcmp(toast_album, albums[0].tab) == 0 &&
            strcmp(toast_track, albums[0].tracks[1].name) == 0);
        targets[0].album = saved_album;
        targets[0].track = saved_track;
        targets[0].entry = saved_entry;
    }
    /* Non-stage entries keep their normal music and stop the host override. */
    recomp_jukebox_music_start(0, 0x0010001cu);
    recomp_jukebox_music_start(1, 0x0010001cu);
    CHECK(!player.playing && music_mute_handle_stub == 0u);
    recomp_jukebox_choose(ROW_STAGES, STAGE_ORIGINAL);
    CHECK(read_text(path, saved, sizeof saved) > 0u && strstr(saved, "@stages") == NULL);

    /* An online boot still honours stage random and user_music assignments. */
    recomp_jukebox_choose(ROW_STAGES, STAGE_RANDOM);
    recomp_jukebox_install(true);
    CHECK(stage_mode == STAGE_RANDOM);
    recomp_jukebox_music_start(0, 0x0010001cu);
    CHECK(player.playing && player.versus);
    stop();

    /* A decoder read error stops host playback instead of rewinding its prefix. */
    const int user_now = find_album("USER");
    CHECK(user_now >= 0 && albums[user_now].count == 1u);
    if (user_now >= 0 && albums[user_now].count == 1u) {
        memset(&player, 0, sizeof player);
        player.playing = true;
        player.versus = true;
        player.user = true;
        player.user_decoder = recomp_user_music_open(albums[user_now].tracks[0].user_id);
        CHECK(player.user_decoder != NULL);
        player.decoder.sample_rate = RECOMP_USER_MUSIC_RATE;
        player.decoder.channels = 2u;
        player.user_failed = true;
        player.finished = true;
        player.versus_seen_playing = true;
        player.start_ms = now_ms() - 1000.0;
        music_mute_handle_stub = 0x0010001cu;
        music_mute_playing_stub = true;
        allow_submit = false;
        feed();
        CHECK(!player.playing && music_mute_handle_stub == 0u);
        stop(); /* Clean up if the above failed. */
    }

    recomp_jukebox_shutdown();
#ifdef _WIN32
    _putenv_s("RECOMP_USER_MUSIC", "");
#else
    unsetenv("RECOMP_USER_MUSIC");
#endif
    recomp_mod_loader_shutdown();
    recomp_mod_loader_reserve(NULL, 0u);
    free(enc_data);
}

/* Christie as a CPU opponent plays her imported DOA3 theme (16.adx) over the
   muted fallback BGM while preserving explicit Jukebox choices, other
   opponents, and missing-music fallback. */
static void test_christie_cpu_theme(const char *base)
{
    char disc[512], priv[512], mods[512], music_dir[512], path[512], adx_path[512];
    make_folder(base);
    snprintf(disc, sizeof disc, "%s/disc", base);
    snprintf(priv, sizeof priv, "%s/private", base);
    snprintf(mods, sizeof mods, "%s/mods", base);
    snprintf(music_dir, sizeof music_dir, "%s/user_music", base);
    make_folder(disc); make_folder(priv); make_folder(mods); make_folder(music_dir);
    snprintf(path, sizeof path, "%s/DOA2", disc); make_folder(path);
    snprintf(path, sizeof path, "%s/jukebox", base); make_folder(path);
    snprintf(path, sizeof path, "%s/jukebox/doa3", base); make_folder(path);

    int16_t pcm[2 * 2048];
    memset(pcm, 0, sizeof pcm);
    size_t enc_size = 0u;
    uint8_t *enc_data = recomp_adx_encode(pcm, 2048u, 2u, 44100u, 0, 2048, &enc_size);
    CHECK(enc_data != NULL && enc_size > 0u);
    if (enc_data == NULL) return;

    /* bgm.afs with Leifang (0), Hitomi (1), Select (2). */
    static const char *const files[] = {"bgm_doa2_le.adx", "bgm_doa2_ko.adx", "bgm_doa2_sel.adx"};
    static const char *const labels[] = {"Leifang", "Hitomi", "Select"};
    static const uint32_t samples[] = {SECONDS, SECONDS, SECONDS};
    snprintf(path, sizeof path, "%s/DOA2/bgm.afs", disc);
    make_archive(path, files, samples, 3u);
    snprintf(path, sizeof path, "%s/DOA2.xbe", disc);
    make_executable(path, DOA2U_MUSIC, true, labels, files, 3u);

    snprintf(adx_path, sizeof adx_path, "%s/jukebox/doa3/01.adx", base);
    write_file(adx_path, enc_data, enc_size);
    snprintf(path, sizeof path, "%s/jukebox/doa3/16.adx", base);
    write_file(path, enc_data, enc_size);
    static const char doa3_txt[] =
        "#title\tDead or Alive 3\n"
        "01.adx\t-1\t-1\tKasumi\n"
        "16.adx\t-1\t-1\tChristie\n";
    snprintf(path, sizeof path, "%s/jukebox/doa3/tracks.txt", base);
    write_file(path, doa3_txt, sizeof doa3_txt - 1u);

    snprintf(path, sizeof path, "%s/My Song.wav", music_dir);
    write_wav(path, 11025u, 44100u, 2u);
    snprintf(path, sizeof path, "%s/jukebox/assignments.txt", base);
    remove(path);
#ifdef _WIN32
    _putenv_s("RECOMP_USER_MUSIC", music_dir);
#else
    setenv("RECOMP_USER_MUSIC", music_dir, 1);
#endif
    recomp_mod_loader_shutdown();
    recomp_mod_loader_reserve(BGM, 5000u);
    CHECK(recomp_mod_loader_install(mods, disc));
    CHECK(recomp_jukebox_prepare(disc, priv) > 0u);
    use_test_adx(adx_path);
    recomp_jukebox_install(false);

    const int doa3 = find_album("DOA3");
    const int christie_track = doa3 >= 0 ? find_track((unsigned)doa3, "16.adx") : -1;
    const int user = find_album("USER");
    CHECK(doa3 >= 0 && christie_track >= 0 && user >= 0 && albums[user].count == 1u);

    /* Christie appears as an assignable slot immediately after Hitomi, without
       shifting the DOA2U default track index of later slots (Select). */
    CHECK(target_count == 4u);
    CHECK(strcmp(targets[0].file, "bgm_doa2_le.adx") == 0);
    CHECK(strcmp(targets[1].file, "bgm_doa2_ko.adx") == 0);
    CHECK(strcmp(targets[2].file, CHRISTIE_SLOT_ID) == 0 && strcmp(recomp_jukebox_slot_name(2u), "Christie") == 0);
    CHECK(strcmp(targets[3].file, "bgm_doa2_sel.adx") == 0);
    unsigned song_album = 99u, song_track = 99u;
    CHECK(!recomp_jukebox_slot_song(0u, &song_album, &song_track) && song_album == 0u && song_track == 0u);
    CHECK(!recomp_jukebox_slot_song(1u, &song_album, &song_track) && song_album == 0u && song_track == 1u);
    CHECK(!recomp_jukebox_slot_song(2u, &song_album, &song_track) &&
        song_album == (unsigned)doa3 && song_track == (unsigned)christie_track);
    CHECK(!recomp_jukebox_slot_song(3u, &song_album, &song_track) && song_album == 0u && song_track == 2u);
    CHECK(recomp_jukebox_slot_text(2u) == NULL);
    recomp_jukebox_choose(ROW_TARGET, 2u);
    CHECK(strcmp(recomp_jukebox_value(ROW_ASSIGNED), "Original") == 0);

    /* CPU Christie plays DOA3 / 16.adx by default; double select (cb220 then cb270) is idempotent. */
    music_mute_handle_stub = 0u;
    toasts = 0u;
    recomp_jukebox_cpu_opponent_select_bgm(0u, CHRISTIE_CHARACTER);
    recomp_jukebox_cpu_opponent_select_bgm(0u, CHRISTIE_CHARACTER);
    recomp_jukebox_music_start(0, 0x0010001cu);
    CHECK(player.playing && player.versus && !player.user && music_mute_handle_stub == 0x0010001cu);
    CHECK(player.album == (unsigned)doa3 && player.track == (unsigned)christie_track);
    CHECK(toasts == 1u && strcmp(toast_album, "DOA3") == 0 && strcmp(toast_track, "Christie") == 0);

    /* Other opponents (e.g. Hitomi 0x15) stop Christie's host override and play normal DOA2U music. */
    recomp_jukebox_cpu_opponent_select_bgm(1u, 0x15u);
    recomp_jukebox_music_start(1, 0x0010001cu);
    CHECK(!player.playing && music_mute_handle_stub == 0u);

    /* Explicit Jukebox assignment on Leifang's slot (ADX mod-loader slot):
       - Fighting Christie plays DOA3 / 16.adx and suppresses Leifang's muted-slot toast.
       - Fighting Leifang keeps her explicit Jukebox assignment. */
    page.album = (unsigned)doa3;
    page.track = 0u; /* Kasumi */
    page.target = 0u; /* Leifang */
    recomp_jukebox_confirm(ROW_TARGET);
    CHECK(targets[0].album == doa3 && targets[0].track == 0);
    toasts = 0u;
    recomp_jukebox_cpu_opponent_select_bgm(0u, CHRISTIE_CHARACTER);
    recomp_jukebox_music_start(0, 0x0010001cu);
    CHECK(player.playing && player.album == (unsigned)doa3 && player.track == (unsigned)christie_track);
    CHECK(toasts == 1u && strcmp(toast_track, "Christie") == 0);
    (void)entry_start(BGM, 0u, NULL);
    CHECK(toasts == 1u && strcmp(toast_track, "Christie") == 0);
    recomp_jukebox_cpu_opponent_select_bgm(0u, 0x0cu); /* Leifang */
    recomp_jukebox_music_start(0, 0x0010001cu);
    CHECK(!player.playing && music_mute_handle_stub == 0u);
    (void)entry_start(BGM, 0u, NULL);
    CHECK(toasts == 2u && strcmp(toast_track, "Kasumi") == 0);

    /* Explicit USER host assignment on Leifang's slot:
       - Fighting Christie still plays Christie's DOA3 theme when available.
       - Fighting Leifang plays her USER assignment. */
    page.album = (unsigned)user;
    page.track = 0u;
    page.target = 0u;
    recomp_jukebox_confirm(ROW_TARGET);
    recomp_jukebox_cpu_opponent_select_bgm(0u, CHRISTIE_CHARACTER);
    recomp_jukebox_music_start(0, 0x0010001cu);
    CHECK(player.playing && !player.user && player.album == (unsigned)doa3 &&
        player.track == (unsigned)christie_track);
    recomp_jukebox_cpu_opponent_select_bgm(0u, 0x0cu);
    recomp_jukebox_music_start(0, 0x0010001cu);
    CHECK(player.playing && player.user && player.album == (unsigned)user);
    recomp_jukebox_confirm(ROW_ASSIGNED); /* clear Leifang assignment */
    stop();

    /* Explicit ADX assignment on Christie's own slot overrides automatic 16.adx,
       saves under stable @christie ID, and preserves Stage/Versus random priority. */
    page.album = (unsigned)doa3;
    page.track = 0u; /* Kasumi (01.adx) */
    page.target = 2u; /* Christie */
    recomp_jukebox_confirm(ROW_TARGET);
    CHECK(targets[2].album == doa3 && targets[2].track == 0);
    CHECK(recomp_jukebox_slot_song(2u, &song_album, &song_track) &&
        song_album == (unsigned)doa3 && song_track == 0u);
    CHECK(recomp_jukebox_slot_text(2u) != NULL && strcmp(recomp_jukebox_slot_text(2u), "DOA3 - Kasumi") == 0);
    CHECK(strcmp(recomp_jukebox_value(ROW_ASSIGNED), "DOA3: Kasumi") == 0);
    char saved_text[1024];
    snprintf(path, sizeof path, "%s/jukebox/assignments.txt", base);
    (void)read_text(path, saved_text, sizeof saved_text);
    CHECK(strstr(saved_text, "@christie\tDOA3\t01.adx\n") != NULL);
    toasts = 0u;
    recomp_jukebox_cpu_opponent_select_bgm(0u, CHRISTIE_CHARACTER);
    recomp_jukebox_music_start(0, 0x0010001cu);
    CHECK(player.playing && player.versus && !player.user &&
        player.album == (unsigned)doa3 && player.track == 0u);
    CHECK(toasts == 1u && strcmp(toast_album, "DOA3") == 0 && strcmp(toast_track, "Kasumi") == 0);
    stop();

    /* Explicit Stage Music Random still takes precedence over Christie's explicit assignment. */
    recomp_jukebox_choose(ROW_STAGES, STAGE_RANDOM);
    unsigned stage_at_before = stage_pool.deck_at;
    recomp_jukebox_cpu_opponent_select_bgm(0u, CHRISTIE_CHARACTER);
    recomp_jukebox_music_start(0, 0x0010001cu);
    CHECK(player.playing && player.versus && stage_pool.deck_at != stage_at_before);
    recomp_jukebox_choose(ROW_STAGES, STAGE_ORIGINAL);
    stop();

    /* Explicit USER assignment on Christie's slot persists across reload and reinstall. */
    page.album = (unsigned)user;
    page.track = 0u;
    page.target = 2u;
    recomp_jukebox_confirm(ROW_TARGET);
    CHECK(targets[2].album == user && targets[2].track == 0);
    (void)read_text(path, saved_text, sizeof saved_text);
    CHECK(strstr(saved_text, "@christie\tUSER\tMy Song.wav\n") != NULL);
    recomp_jukebox_page_opened();
    use_test_adx(adx_path);
    CHECK(targets[2].album == user && targets[2].track == 0);
    recomp_jukebox_install(true); /* online boot still loads host assignment */
    CHECK(targets[2].album == user && targets[2].track == 0);
    recomp_jukebox_install(false);
    CHECK(targets[2].album == user && targets[2].track == 0);
    recomp_jukebox_cpu_opponent_select_bgm(0u, CHRISTIE_CHARACTER);
    recomp_jukebox_music_start(0, 0x0010001cu);
    CHECK(player.playing && player.versus && player.user && player.album == (unsigned)user);
    stop();

    /* Clearing Christie's assignment removes @christie and reverts to automatic DOA3 / 16.adx. */
    page.target = 2u;
    recomp_jukebox_confirm(ROW_ASSIGNED);
    CHECK(targets[2].album == -1 && targets[2].track == -1);
    (void)read_text(path, saved_text, sizeof saved_text);
    CHECK(strstr(saved_text, "@christie") == NULL);
    recomp_jukebox_cpu_opponent_select_bgm(0u, CHRISTIE_CHARACTER);
    recomp_jukebox_music_start(0, 0x0010001cu);
    CHECK(player.playing && player.versus && !player.user &&
        player.album == (unsigned)doa3 && player.track == (unsigned)christie_track);
    stop();

    /* Explicit Stage Music Random takes precedence over Christie's automatic CPU theme. */
    recomp_jukebox_choose(ROW_STAGES, STAGE_RANDOM);
    stage_at_before = stage_pool.deck_at;
    recomp_jukebox_cpu_opponent_select_bgm(0u, CHRISTIE_CHARACTER);
    recomp_jukebox_music_start(0, 0x0010001cu);
    CHECK(player.playing && player.versus && stage_pool.deck_at != stage_at_before);
    recomp_jukebox_choose(ROW_STAGES, STAGE_ORIGINAL);
    stop();

    /* Explicit Versus Music rotation stays unaffected when 0xc89d0 finishes with 0xff after 0xc8240. */
    recomp_jukebox_choose(ROW_VERSUS, VERSUS_ROTATE);
    const unsigned vs_before = versus_pool.album_cursor;
    recomp_jukebox_versus_select_bgm(0u);
    recomp_jukebox_cpu_opponent_select_bgm(0u, 0xffu);
    recomp_jukebox_music_start(0, 0x0010001cu);
    CHECK(player.playing && player.versus && versus_pool.album_cursor == vs_before + 1u);
    recomp_jukebox_choose(ROW_VERSUS, VERSUS_ORIGINAL);
    stop();

    /* Non-matching BGM start (e.g. Character Select 2) does not fire pending Christie theme. */
    recomp_jukebox_cpu_opponent_select_bgm(0u, CHRISTIE_CHARACTER);
    recomp_jukebox_music_start(2, 0x0010001cu);
    CHECK(!player.playing && music_mute_handle_stub == 0u);

    /* Zero DirectSound buffer handle cannot be muted: does not start override. */
    recomp_jukebox_cpu_opponent_select_bgm(0u, CHRISTIE_CHARACTER);
    recomp_jukebox_music_start(0, 0u);
    CHECK(!player.playing && music_mute_handle_stub == 0u);

    /* Rollback replay ignores CPU opponent select and music start. */
    recomp_jukebox_set_rollback_replaying(true);
    recomp_jukebox_cpu_opponent_select_bgm(0u, CHRISTIE_CHARACTER);
    recomp_jukebox_music_start(0, 0x0010001cu);
    recomp_jukebox_set_rollback_replaying(false);
    CHECK(!player.playing && music_mute_handle_stub == 0u);

    /* Unresolvable @christie assignment from a missing album is preserved on save
       and falls back to automatic DOA3 / 16.adx at runtime. */
    static const char kept_christie[] = "@christie\tDOA4\tmissing.adx\n";
    snprintf(path, sizeof path, "%s/jukebox/assignments.txt", base);
    write_file(path, kept_christie, sizeof kept_christie - 1u);
    recomp_jukebox_page_opened();
    use_test_adx(adx_path);
    CHECK(targets[2].album == -1 && targets[2].track == -1);
    page.album = (unsigned)doa3;
    page.track = 0u;
    page.target = 0u; /* Leifang */
    recomp_jukebox_confirm(ROW_TARGET);
    (void)read_text(path, saved_text, sizeof saved_text);
    CHECK(strstr(saved_text, "@christie\tDOA4\tmissing.adx\n") != NULL);
    recomp_jukebox_confirm(ROW_ASSIGNED); /* clear Leifang */
    recomp_jukebox_cpu_opponent_select_bgm(0u, CHRISTIE_CHARACTER);
    recomp_jukebox_music_start(0, 0x0010001cu);
    CHECK(player.playing && player.album == (unsigned)doa3 && player.track == (unsigned)christie_track);
    stop();

    /* Missing-music fallback: unreadable explicit Christie assignment falls back to DOA3 / 16.adx. */
    page.album = (unsigned)doa3;
    page.track = 0u; /* 01.adx */
    page.target = 2u; /* Christie */
    recomp_jukebox_confirm(ROW_TARGET);
    remove(adx_path); /* delete 01.adx while 16.adx remains readable */
    recomp_jukebox_cpu_opponent_select_bgm(0u, CHRISTIE_CHARACTER);
    recomp_jukebox_music_start(0, 0x0010001cu);
    CHECK(player.playing && player.versus &&
        player.album == (unsigned)doa3 && player.track == (unsigned)christie_track);
    stop();

    /* Missing-music fallback: unreadable explicit assignment AND unreadable 16.adx leave game BGM unmuted. */
    snprintf(path, sizeof path, "%s/jukebox/doa3/16.adx", base);
    remove(path);
    recomp_jukebox_cpu_opponent_select_bgm(0u, CHRISTIE_CHARACTER);
    recomp_jukebox_music_start(0, 0x0010001cu);
    CHECK(!player.playing && music_mute_handle_stub == 0u);

    /* Unplayable audio (valid ADX header with 0 frames or 0 samples) must not claim ownership. */
    {
        uint8_t header_only[0x24] = {0};
        header_only[0] = 0x80u; header_only[1] = 0x00u; header_only[2] = 0x00u; header_only[3] = 0x20u;
        header_only[4] = 3u; header_only[5] = 0x12u; header_only[6] = 4u; header_only[7] = 2u;
        put_be32(header_only + 8u, 44100u);
        put_be32(header_only + 12u, 2048u);
        header_only[0x10] = 0x01u; header_only[0x11] = 0xf4u; /* cutoff 500 Hz */
        memcpy(header_only + 0x1eu, "(c)CRI", 6u);
        /* Clear explicit @christie assignment and test header-only 16.adx. */
        page.target = 2u;
        recomp_jukebox_confirm(ROW_ASSIGNED);
        write_file(path, header_only, sizeof header_only);
        recomp_jukebox_cpu_opponent_select_bgm(0u, CHRISTIE_CHARACTER);
        recomp_jukebox_music_start(0, 0x0010001cu);
        CHECK(!player.playing && music_mute_handle_stub == 0u);
        /* Valid header with 0 declared samples + trailing bytes also must not claim ownership. */
        uint8_t zero_samples[0x24 + 36] = {0};
        memcpy(zero_samples, header_only, sizeof header_only);
        put_be32(zero_samples + 12u, 0u);
        write_file(path, zero_samples, sizeof zero_samples);
        recomp_jukebox_cpu_opponent_select_bgm(0u, CHRISTIE_CHARACTER);
        recomp_jukebox_music_start(0, 0x0010001cu);
        CHECK(!player.playing && music_mute_handle_stub == 0u);
        /* Header-only explicit @christie assignment falls back to playable 16.adx. */
        write_file(path, enc_data, enc_size);
        write_file(adx_path, header_only, sizeof header_only);
        page.album = (unsigned)doa3;
        page.track = 0u; /* 01.adx */
        page.target = 2u; /* Christie */
        recomp_jukebox_confirm(ROW_TARGET);
        recomp_jukebox_cpu_opponent_select_bgm(0u, CHRISTIE_CHARACTER);
        recomp_jukebox_music_start(0, 0x0010001cu);
        CHECK(player.playing && player.versus &&
            player.album == (unsigned)doa3 && player.track == (unsigned)christie_track);
        stop();
        /* Restore playable 01.adx for subsequent checks. */
        write_file(adx_path, enc_data, enc_size);
    }

    /* Even without BGM mod-loader slots (assigning == false), install loads saved @christie. */
    {
        char assign_path[512];
        snprintf(assign_path, sizeof assign_path, "%s/jukebox/assignments.txt", base);
        static const char no_slot_assign[] = "@versus\trotate\n@christie\tDOA3\t01.adx\n";
        write_file(assign_path, no_slot_assign, sizeof no_slot_assign - 1u);
        recomp_mod_loader_shutdown();
        recomp_mod_loader_reserve(NULL, 0u);
        recomp_jukebox_install(false);
        CHECK(!assigning && versus_mode == VERSUS_ROTATE);
        CHECK(targets[2].album == doa3 && targets[2].track == 0);
        recomp_jukebox_cpu_opponent_select_bgm(0u, CHRISTIE_CHARACTER);
        recomp_jukebox_music_start(0, 0x0010001cu);
        CHECK(player.playing && player.versus &&
            player.album == (unsigned)doa3 && player.track == 0u);
        stop();
        /* Restore mod-loader slots and clear @versus for remaining tests. */
        remove(assign_path);
        recomp_mod_loader_reserve(BGM, 5000u);
        CHECK(recomp_mod_loader_install(mods, disc));
        recomp_jukebox_install(false);
    }

    /* Missing-music fallback: DOA3 album without 16.adx leaves game BGM unmuted and
       recomp_jukebox_slot_song reports no default album match for Christie. */
    page.target = 2u;
    recomp_jukebox_confirm(ROW_ASSIGNED);
    static const char doa3_no_christie[] = "#title\tDead or Alive 3\n01.adx\t-1\t-1\tKasumi\n";
    snprintf(path, sizeof path, "%s/jukebox/doa3/tracks.txt", base);
    write_file(path, doa3_no_christie, sizeof doa3_no_christie - 1u);
    recomp_jukebox_page_opened();
    CHECK(!recomp_jukebox_slot_song(2u, &song_album, &song_track) && song_album >= album_count);
    recomp_jukebox_cpu_opponent_select_bgm(0u, CHRISTIE_CHARACTER);
    recomp_jukebox_music_start(0, 0x0010001cu);
    CHECK(!player.playing && music_mute_handle_stub == 0u);

    /* A full music table keeps its final entry: Christie's slot is extra room. */
    Track *full = calloc(MAX_MUSIC_ENTRIES, sizeof *full);
    CHECK(full != NULL);
    if (full != NULL) {
        Track *const own_tracks = albums[0].tracks;
        const unsigned own_count = albums[0].count;
        snprintf(full[0].file, sizeof full[0].file, "bgm_doa2_ko.adx");
        for (unsigned t = 1u; t < MAX_MUSIC_ENTRIES; ++t)
            snprintf(full[t].file, sizeof full[t].file, "extra_%03u.adx", t);
        albums[0].tracks = full;
        albums[0].count = MAX_MUSIC_ENTRIES;
        recomp_jukebox_install(false);
        CHECK(target_count == MAX_TARGETS);
        CHECK(strcmp(targets[1].file, CHRISTIE_SLOT_ID) == 0);
        CHECK(strcmp(targets[MAX_TARGETS - 1].file, "extra_255.adx") == 0);
        CHECK(!recomp_jukebox_slot_song(MAX_TARGETS - 1, &song_album, &song_track) &&
            song_album == 0u && song_track == MAX_MUSIC_ENTRIES - 1);
        albums[0].tracks = own_tracks;
        albums[0].count = own_count;
        free(full);
        recomp_jukebox_install(false);
        CHECK(target_count == 4u);
    }

    recomp_jukebox_shutdown();
#ifdef _WIN32
    _putenv_s("RECOMP_USER_MUSIC", "");
#else
    unsetenv("RECOMP_USER_MUSIC");
#endif
    recomp_mod_loader_shutdown();
    recomp_mod_loader_reserve(NULL, 0u);
    free(enc_data);
}

/* A user_music read error is not end of song: next_sample flags it so feed stops. */
static void test_user_decode_error(void)
{
    int16_t frame[2];
    memset(&player, 0, sizeof player);
    player.user = true;
    player.user_decoder = NULL; /* recomp_user_music_read() returns -1 */
    CHECK(!next_sample(frame));
    CHECK(player.user_failed);
    stop();
}

int main(void)
{
    const char *root = "jukebox-test";
    album_count = 1u;
    player.playing = true;
    player.data = malloc(1u);
    player.album = 3u;
    advance();
    CHECK(!player.playing && resets == 1u);
    player.playing = true;
    player.data = malloc(1u);
    player.album = 0u;
    mode = MODE_SHUFFLE;
    advance();
    CHECK(!player.playing && resets == 2u);

    Track missing = {0};
    snprintf(missing.path, sizeof missing.path, "jukebox-test-missing-track.adx");
    snprintf(missing.name, sizeof missing.name, "Missing");
    albums[0].tracks = &missing;
    albums[0].count = 1u;
    Target target = {"original.adx", "Original", 0, -1, 0, 0};
    /* A failed change leaves the target's assignment to its caller. */
    CHECK(!apply(&target) && target.album == 0 && target.track == 0);
    albums[0].tracks = NULL;
    albums[0].count = 0u;
    album_count = 0u;

    char out[96];
    const char *name = "abcdefghijklmnopqrstuvwx\xc3\xa9\xc3\xa9";
    CHECK(strcmp(fit(out, sizeof out, name), name) == 0);
    fit(out, sizeof out, "abcdefghijklmnopqrstuv\xe6\x97\xa5\xc3\xa9\xc3\xa9-more");
    CHECK(strcmp(out, "abcdefghijklmnopqrstuv\xe6\x97\xa5...") == 0);
    char tiny[5];
    fit(tiny, sizeof tiny, "\xe6\x97\xa5\xe6\x97\xa5");
    CHECK(strcmp(tiny, "...") == 0);

    test_names(root);
    test_tracks(root);
#ifndef _WIN32
    test_known_folder_case(root); /* Windows folders match in any case themselves */
#endif
    test_target_names();
    test_stage_names(root);
    test_music_table("jukebox-test-table");
    test_doa1u_table("jukebox-test-doa1");
    test_known_albums("jukebox-test-known");
    test_preview_toast();
    test_feed_cap();
    test_deck();
    test_assignments(root);
    test_versus_rotation("jukebox-test-versus");
    test_user_decode_error();
    test_user_music_and_stage_random("jukebox-test-user");
    test_christie_cpu_theme("jukebox-test-christie-cpu");
    recomp_jukebox_shutdown();
    return failures != 0u;
}
