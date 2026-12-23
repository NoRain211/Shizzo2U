/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "jukebox.h"
#include "jukebox_import.h"
#include "jukebox_toast.h"
#include "adx_decoder.h"
#include "user_music.h"
#include "audio_output.h"
#include "dsound_buffer_adapter.h"
#include "host_time.h"
#include "kernel_abi.h"
#include "mod_loader.h"
#include "runner_assets.h"
#include "atomic_file.h"
#include "utf8_text.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#ifdef _WIN32
#include <direct.h>
#include <io.h>
#include <windows.h>
#define make_folder(path) _mkdir(path)
#else
#include <dirent.h>
#include <pthread.h>
#include <strings.h>
#define make_folder(path) mkdir(path, 0755)
#endif

/* entry_start runs on the read worker while the guest thread reloads the
   library and changes assignments. The guest thread takes this lock around
   those changes; the worker only tries it, and skips that start's toast
   rather than wait (the track plays either way). */
#ifdef _WIN32
static SRWLOCK library_lock = SRWLOCK_INIT;
static void lock_library(void) { AcquireSRWLockExclusive(&library_lock); }
static bool try_lock_library(void) { return TryAcquireSRWLockExclusive(&library_lock) != 0; }
static void unlock_library(void) { ReleaseSRWLockExclusive(&library_lock); }
#else
static pthread_mutex_t library_lock = PTHREAD_MUTEX_INITIALIZER;
static void lock_library(void) { pthread_mutex_lock(&library_lock); }
static bool try_lock_library(void) { return pthread_mutex_trylock(&library_lock) == 0; }
static void unlock_library(void) { pthread_mutex_unlock(&library_lock); }
#endif

enum {
    PATH_SIZE = 1024, NAME_SIZE = 72,
    LEAD_MS = 120,         /* queued ahead of the clock */
    CHUNK_MS = 20,         /* at least this much a submission */
    FADE_MS = 4000,        /* Play All and Shuffle fade a looping track out */
    PASSES = 2,            /* ... after it has looped this many times */
    MAX_ALBUMS = 18,
    USER_CHUNK_FRAMES = 4096,
    ROW_ALBUM = RECOMP_JUKEBOX_ALBUM, ROW_TRACK = RECOMP_JUKEBOX_TRACK, ROW_MODE = RECOMP_JUKEBOX_MODE,
    ROW_TARGET = RECOMP_JUKEBOX_SLOT, ROW_ASSIGNED = RECOMP_JUKEBOX_DEFAULT, ROW_IMPORT = RECOMP_JUKEBOX_IMPORT,
    ROW_VERSUS = RECOMP_JUKEBOX_VERSUS, ROW_STAGES = RECOMP_JUKEBOX_STAGES,
};

#define BGM "doa2/bgm.afs"
#define HITOMI_BGM_FILE "bgm_doa2_ko.adx"
#define CHRISTIE_SLOT_ID "@christie"

/* ---- Albums --------------------------------------------------------------- */

typedef struct Track {
    char name[NAME_SIZE];
    const char *display;        /* stage or fighter replacing a generated name */
    char file[256];             /* its name in tracks.txt, user_music, or bgm.afs for DOA2U's */
    char path[PATH_SIZE];
    uint32_t offset, size;      /* in the file: an AFS entry, or all of it (size 0) */
    int64_t loop_start, loop_end; /* samples; -1 the ADX header's own, -2 none */
    uint32_t user_id;           /* user_music catalog ID; 0 for an ADX file */
    uint32_t duration_ms;       /* user_music length in ms; 0 for ADX or unknown */
} Track;

typedef struct Album {
    char tab[16];               /* DOA2U, DOA3, DOA4, DOAX, DOAD, USER */
    char title[NAME_SIZE];
    Track *tracks;
    unsigned count;
    const char *missing;        /* why it is empty */
} Album;

static Album albums[MAX_ALBUMS];
static unsigned album_count;
static char disc_root[PATH_SIZE], jukebox_root[PATH_SIZE], user_music_root[PATH_SIZE];

static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

/* ---- The executables ------------------------------------------------------ */

/* An XBE's sections, so the tables in its data section can be read through
   their virtual addresses: the game names its music there, not in bgm.afs. */
typedef struct Xbe {
    FILE *file;
    uint32_t base;
    struct { uint32_t at, size, file_at; } sections[32];
    unsigned count;
} Xbe;

static bool xbe_open(Xbe *xbe, const char *path)
{
    memset(xbe, 0, sizeof *xbe);
    uint8_t magic[4], head[8], directory[8];
    xbe->file = fopen(path, "rb");
    if (xbe->file == NULL) return false;
    bool ok = fseek(xbe->file, 0, SEEK_SET) == 0 && fread(magic, 1u, sizeof magic, xbe->file) == sizeof magic &&
        memcmp(magic, "XBEH", 4u) == 0 &&
        fseek(xbe->file, 0x100, SEEK_SET) == 0 && fread(head, 1u, sizeof head, xbe->file) == sizeof head;
    if (ok) xbe->base = le32(head + 4);
    ok = ok && fseek(xbe->file, 0x11cu, SEEK_SET) == 0 && fread(directory, 1u, 8u, xbe->file) == 8u;
    const uint32_t count = ok ? le32(directory) : 0u, at = ok ? le32(directory + 4) : 0u;
    /* Each section: flags, virtual address, virtual size, file address, file size. */
    ok = ok && at >= xbe->base && count > 0u && count <= sizeof xbe->sections / sizeof xbe->sections[0] &&
        fseek(xbe->file, (long)(at - xbe->base), SEEK_SET) == 0;
    for (uint32_t i = 0u; ok && i < count; ++i) {
        uint8_t section[20];
        ok = fread(section, 1u, sizeof section, xbe->file) == sizeof section &&
            fseek(xbe->file, 56L - (long)sizeof section, SEEK_CUR) == 0;
        if (!ok) break;
        xbe->sections[i].at = le32(section + 4);
        xbe->sections[i].size = le32(section + 16);
        xbe->sections[i].file_at = le32(section + 12);
        ++xbe->count;
    }
    if (!ok) { fclose(xbe->file); xbe->file = NULL; }
    return ok;
}

static void xbe_close(Xbe *xbe)
{
    if (xbe->file != NULL) fclose(xbe->file);
    xbe->file = NULL;
}

static bool xbe_at(const Xbe *xbe, uint32_t va, size_t size, long *at)
{
    for (unsigned i = 0u; i < xbe->count; ++i) {
        const uint32_t start = xbe->sections[i].at;
        if (va < start || (uint64_t)(va - start) + size > xbe->sections[i].size) continue;
        *at = (long)(xbe->sections[i].file_at + (va - start));
        return true;
    }
    return false;
}

static bool xbe_read(Xbe *xbe, uint32_t va, void *out, size_t size)
{
    long at;
    return xbe_at(xbe, va, size, &at) && fseek(xbe->file, at, SEEK_SET) == 0 &&
        fread(out, 1u, size, xbe->file) == size;
}

/* The string a table entry points at; false where the table ends (a 0 pointer). */
static bool xbe_string(Xbe *xbe, uint32_t va, char *out, size_t size)
{
    if (va == 0u || size < 2u) return false;
    for (unsigned i = 0u; i < xbe->count; ++i) {
        const uint32_t start = xbe->sections[i].at;
        if (va < start || va - start >= xbe->sections[i].size) continue;
        const size_t left = xbe->sections[i].size - (va - start);
        const size_t room = left < size ? left : size - 1u;
        if (fseek(xbe->file, (long)(xbe->sections[i].file_at + (va - start)), SEEK_SET) != 0) return false;
        const size_t got = fread(out, 1u, room, xbe->file);
        if (memchr(out, '\0', got) == NULL) return false;
        return true;
    }
    return false;
}

static void host_path(char *path)
{
#ifdef _WIN32
    for (; *path != '\0'; ++path) if (*path == '/') *path = '\\';
#else
    (void)path;
#endif
}

/* A name in the player's files and one in the game's table differ only by case. */
static bool same_name(const char *a, const char *b)
{
    while (*a != '\0' && tolower((unsigned char)*a) == tolower((unsigned char)*b)) { ++a; ++b; }
    return *a == '\0' && *b == '\0';
}

/* A file's own words, for a name no label covers. */
static void stem_label(const char *file, char *out, size_t size)
{
    size_t w = 0u;
    bool start = true;
    for (const char *c = file; *c != '\0' && *c != '.' && w + 1u < size; ++c) {
        if (*c == '_' || *c == '-' || *c == ' ') { start = true; out[w++] = ' '; continue; }
        out[w++] = start ? (char)toupper((unsigned char)*c) : *c;
        start = false;
    }
    out[w] = '\0';
}

/* The music table's own label, made readable: "End_X" is X's ending, "Remix_X"
   a remix, "Con_X" its story track and "DOA1_X" the first game's; a capital
   after a lower-case letter starts a word ("NameEntry"). */
static void readable_label(const char *label, char *out, size_t size)
{
    static const struct { const char *code, *format; } PREFIX[] = {
        {"End_", "%s's Ending"}, {"Remix_", "%s (Remix)"}, {"Con_", "%s (Story)"}, {"DOA1_", "%s (DOA1)"},
    };
    const char *rest = label, *format = "%s";
    for (size_t i = 0u; i < sizeof PREFIX / sizeof PREFIX[0]; ++i) {
        const size_t length = strlen(PREFIX[i].code);
        if (strncmp(label, PREFIX[i].code, length) == 0) {
            rest = label + length;
            format = PREFIX[i].format;
            break;
        }
    }
    char words[NAME_SIZE];
    size_t w = 0u;
    for (const char *c = rest; *c != '\0' && w + 2u < sizeof words; ++c) {
        if (c != rest && islower((unsigned char)c[-1]) &&
            (isupper((unsigned char)*c) || isdigit((unsigned char)*c)))
            words[w++] = ' ';
        words[w++] = *c;
    }
    words[w] = '\0';
    if (words[0] != '\0') snprintf(out, size, format, words);
    else stem_label(label, out, size);
}

static bool add_track(Album *album, const Track *track)
{
    Track *grown = realloc(album->tracks, (album->count + 1u) * sizeof *grown);
    if (grown == NULL) return false;
    album->tracks = grown;
    album->tracks[album->count++] = *track;
    return true;
}

/* A file read for a rewrite: every line of it, whole however long the line is,
   and the ones the rewrite keeps as the player wrote them. A file that could
   not be read or kept whole is no longer intact, and is left as it is rather
   than rewritten without the lines it holds. */
typedef struct Lines {
    FILE *file;
    char *text;                 /* the line being read, and its length */
    size_t size, room;
    char *kept;                 /* the lines the rewrite keeps, as they were */
    size_t kept_size, kept_room, kept_at;  /* ... capacity and length before the last */
    bool intact;
} Lines;

static void lines_open(Lines *lines, const char *path)
{
    memset(lines, 0, sizeof *lines);
    lines->file = fopen(path, "r");
    /* Absent, it is safe to create; present but unopenable, it holds lines we never read. */
    lines->intact = lines->file != NULL || errno == ENOENT;
}

/* The next line into text, however long it is; false at the end of the file,
   which it then closes so the rewrite can replace the file. */
static bool lines_next(Lines *lines)
{
    if (lines->file == NULL) return false;
    lines->size = 0u;
    for (int c = getc(lines->file); c != EOF; c = getc(lines->file)) {
        if (lines->size + 1u >= lines->room) {
            const size_t room = lines->room != 0u ? 2u * lines->room : PATH_SIZE;
            char *grown = realloc(lines->text, room);
            if (grown == NULL) { lines->intact = false; return false; }
            lines->text = grown;
            lines->room = room;
        }
        lines->text[lines->size++] = (char)c;
        if (c == '\n') break;
    }
    if (lines->size == 0u) {
        if (ferror(lines->file)) lines->intact = false; /* getc's EOF was a read error */
        fclose(lines->file);
        lines->file = NULL;
        return false;
    }
    lines->text[lines->size] = '\0';
    return true;
}

/* Keeps the line as the player's, the file's last given the newline it lacks;
   false when memory runs out, which leaves the file alone. */
static bool lines_keep(Lines *lines)
{
    if (lines->size > SIZE_MAX - 2u || lines->kept_size > SIZE_MAX - lines->size - 2u) {
        lines->intact = false;
        return false;
    }
    const size_t need = lines->kept_size + lines->size + 2u;
    if (need > lines->kept_room) {
        size_t room = lines->kept_room != 0u ? lines->kept_room : PATH_SIZE;
        while (room < need) {
            if (room > SIZE_MAX / 2u) { lines->intact = false; return false; }
            room *= 2u;
        }
        char *grown = realloc(lines->kept, room);
        if (grown == NULL) { lines->intact = false; return false; }
        lines->kept = grown;
        lines->kept_room = room;
    }
    lines->kept_at = lines->kept_size;
    memcpy(lines->kept + lines->kept_size, lines->text, lines->size);
    lines->kept_size += lines->size;
    if (lines->text[lines->size - 1u] != '\n') lines->kept[lines->kept_size++] = '\n';
    lines->kept[lines->kept_size] = '\0';
    return true;
}

/* Takes the last line back: it is the file's own, not the player's. */
static void lines_drop(Lines *lines)
{
    lines->kept_size = lines->kept_at;
    lines->kept[lines->kept_size] = '\0';
}

static void lines_close(Lines *lines)
{
    if (lines->file != NULL) fclose(lines->file);
    free(lines->text);
    free(lines->kept);
    memset(lines, 0, sizeof *lines);
}

/* names.txt beside an album's tracks: "file = name" lines a player edits to
   rename tracks, and "album = title". A rewrite keeps player edits, updates
   old stage defaults and lists any missing tracks. */
static char *trim(char *text)
{
    while (*text == ' ' || *text == '\t') ++text;
    size_t length = strlen(text);
    while (length > 0u && (text[length - 1u] == ' ' || text[length - 1u] == '\t')) text[--length] = '\0';
    return text;
}

/* The fight music selector (0xc89d0) fixes entries 44 and 45 by stage.
   On stage 51, 0xc5440 switches to the remix table at 0x692c04. Keep the
   fighter as a qualifier so those 15 slots remain distinguishable. Other
   battle themes depend on the fighter or mode, not a particular stage. */
static const char *doa2u_music_stage(unsigned id)
{
    if (id == 44u) return "The Burai Zenin";
    if (id == 45u) return "The L's Castle";
    if (id >= 49u && id <= 63u) return "The Ray House";
    return NULL;
}

/* The importer names a DOA4 remix cue after its fighters, joined for a shared remix:
   "Kasumi / Alpha-152 (Remix)". Only such a generated name is the stage label to upgrade;
   a player's own title that happens to end in " (Remix)" is left alone. */
static bool doa4_remix_name(const char *name)
{
    static const char *const fighters[] = {
        "Alpha-152", "Ayane", "Bass", "Bayman", "Brad Wong", "Christie", "Ein", "Eliot", "Gen Fu",
        "Hayate", "Helena", "Hitomi", "Jann Lee", "Kasumi", "Kokoro", "La Mariposa", "Leifang",
        "Leon", "Ryu Hayabusa", "Spartan-458", "Tengu", "Tina", "Zack",
    };
    static const char remix[] = " (Remix)";
    const size_t length = strlen(name), tail = sizeof remix - 1u;
    if (length <= tail || strcmp(name + length - tail, remix) != 0) return false;
    size_t at = 0u;
    while (at < length - tail) {
        bool known = false;
        for (size_t i = 0u; i < sizeof fighters / sizeof fighters[0]; ++i) {
            const size_t size = strlen(fighters[i]);
            if (at + size <= length - tail && strncmp(name + at, fighters[i], size) == 0) {
                at += size;
                known = true;
                break;
            }
        }
        if (!known) return false;
        if (at == length - tail) return true;
        if (strncmp(name + at, " / ", 3u) != 0) return false;
        at += 3u;
    }
    return false;
}

static void use_display_name(Track *track)
{
    if (track->display == NULL) return;
    const char *remix = strstr(track->name, " (Remix)");
    if (remix != NULL) {
        char label[NAME_SIZE];
        snprintf(label, sizeof label, "%s - %.*s", track->display, (int)(remix - track->name), track->name);
        snprintf(track->name, sizeof track->name, "%s", label);
    } else snprintf(track->name, sizeof track->name, "%s", track->display);
}

static void apply_names(Album *album, const char *folder)
{
    if (album->count == 0u) return;
    char path[PATH_SIZE], temporary[PATH_SIZE + 64];
    snprintf(path, sizeof path, "%s/%s", jukebox_root, folder);
    make_folder(jukebox_root);
    make_folder(path);
    snprintf(path, sizeof path, "%s/%s/names.txt", jukebox_root, folder);
    bool *listed = calloc(album->count, sizeof *listed);
    if (listed == NULL) return;
    Lines lines;
    lines_open(&lines, path);
    bool titled = false, updated = false;
    while (lines_next(&lines) && lines_keep(&lines)) {
        char *text = lines.text;
        text[strcspn(text, "\r\n")] = '\0';
        if ((unsigned char)text[0] == 0xefu && (unsigned char)text[1] == 0xbbu && (unsigned char)text[2] == 0xbfu) text += 3;
        if (text[0] == '#') continue;
        char *equals = strchr(text, '=');
        if (equals == NULL) continue;
        *equals = '\0';
        const char *key = trim(text), *name = trim(equals + 1);
        if (*name == '\0') continue;
        if (strcmp(key, "album") == 0) {
            snprintf(album->title, sizeof album->title, "%s", name);
            titled = true;
            continue;
        }
        for (unsigned t = 0u; t < album->count; ++t) {
            Track *track = &album->tracks[t];
            if (strcmp(track->file, key) != 0) continue;
            if (!listed[t] && track->display != NULL && strcmp(name, track->name) == 0) {
                /* Upgrade an old default in place. The editor takes its order from this file. */
                use_display_name(track);
                lines_drop(&lines);
                const int n = snprintf(lines.text, lines.room, "%s = %s\n", track->file, track->name);
                if (n < 0 || (size_t)n >= lines.room) lines.intact = false;
                else {
                    lines.size = (size_t)n;
                    lines_keep(&lines);
                }
                updated = true;
            } else snprintf(track->name, sizeof track->name, "%s", name);
            listed[t] = true;
            break;
        }
    }
    bool complete = titled && !updated;
    for (unsigned t = 0u; t < album->count; ++t) {
        if (listed[t]) continue;
        use_display_name(&album->tracks[t]);
        complete = false;
    }
    const bool rewrite = lines.intact && !complete; /* a file not read whole would lose lines */
    FILE *file = rewrite ? recomp_atomic_open(path, temporary, sizeof temporary) : NULL;
    if (rewrite && file == NULL) fprintf(stderr, "recomp jukebox: cannot write %s\n", path);
    if (file != NULL) {
        bool written = lines.kept_size == 0u
            ? fprintf(file, "# The Jukebox's names for the %s album's tracks.\n"
                      "# Change the text after \"=\" and save; the game reads this file when it starts.\n"
                      "# Leave the file name before \"=\" as it is.\n\n", album->tab) > 0
            : fwrite(lines.kept, 1u, lines.kept_size, file) == lines.kept_size;
        if (!titled) written = written && fprintf(file, "album = %s\n\n", album->title) > 0;
        for (unsigned t = 0u; t < album->count; ++t)
            if (!listed[t]) written = written && fprintf(file, "%s = %s\n", album->tracks[t].file, album->tracks[t].name) > 0;
        if (!recomp_atomic_commit(file, temporary, path, written))
            fprintf(stderr, "recomp jukebox: cannot save %s; previous file kept\n", path);
    }
    lines_close(&lines);
    free(listed);
}

/* DOA2.xbe's music table (label, unused, file, unused: 16 bytes an entry, 0
   ending it) names the music bgm.afs holds and gives each its label. A file
   it names twice is one track, labelled for both (bgm.afs holds a copy for
   each, which the track's target assigns together); its unused slots point
   at a one-sample placeholder. */
enum { MAX_MUSIC_ENTRIES = 256 };
static const uint32_t DOA2U_MUSIC = 0x6a0b2cu;

/* The archive entry whose 32-byte name is file, or -1. */
static int archive_entry(const uint8_t *names, uint32_t count, const char *file)
{
    for (uint32_t i = 0u; i < count; ++i) {
        const char *name = (const char *)names + 48u * i;
        size_t n = 0u;
        while (n < 32u && name[n] != '\0' && tolower((unsigned char)file[n]) == tolower((unsigned char)name[n])) ++n;
        if (n < 32u && name[n] == '\0' && file[n] == '\0') return (int)i;
    }
    return -1;
}

/* Whether an archive entry holds a track: at least a second of ADX. */
static bool archive_audio(FILE *file, const uint8_t *table, uint32_t entry)
{
    const uint32_t offset = le32(table + 8u * entry), size = le32(table + 8u * entry + 4u);
    uint8_t head[0x14];
    if (size < sizeof head || fseek(file, (long)offset, SEEK_SET) != 0 ||
        fread(head, 1u, sizeof head, file) != sizeof head)
        return false;
    if (head[0] != 0x80u || head[1] != 0x00u) return false;
    const uint32_t rate = be32(head + 8), samples = be32(head + 12);
    return rate >= 1000u && samples >= rate;
}

static void load_doa2u(Album *album)
{
    snprintf(album->tab, sizeof album->tab, "DOA2U");
    snprintf(album->title, sizeof album->title, "Dead or Alive 2 Ultimate");
    album->missing = "Not on the disc";
    char path[PATH_SIZE];
    snprintf(path, sizeof path, "%s/DOA2/bgm.afs", disc_root);
    host_path(path);
    FILE *file = fopen(path, "rb");
    if (file == NULL) return;
    uint8_t head[8];
    if (fread(head, 1u, 8u, file) != 8u || memcmp(head, "AFS", 3u) != 0) { fclose(file); return; }
    const uint32_t count = le32(head + 4);
    uint8_t *table = count > 0u && count < 4096u ? malloc(8u * (count + 1u)) : NULL;
    uint8_t *names = NULL;
    if (table != NULL && fread(table, 8u, count + 1u, file) == count + 1u) {
        const uint32_t names_at = le32(table + 8u * count), names_size = le32(table + 8u * count + 4u);
        names = names_size >= 48u * count ? malloc(names_size) : NULL;
        if (names != NULL && (fseek(file, (long)names_at, SEEK_SET) != 0 || fread(names, 1u, names_size, file) != names_size)) {
            free(names);
            names = NULL;
        }
    }
    char executable[PATH_SIZE];
    snprintf(executable, sizeof executable, "%s/DOA2.xbe", disc_root);
    host_path(executable);
    Xbe xbe;
    const bool listed = names != NULL && xbe_open(&xbe, executable);
    if (!listed) album->missing = "No music list on the disc";
    for (unsigned n = 0u; listed && n < MAX_MUSIC_ENTRIES; ++n) {
        uint8_t entry[16];
        if (!xbe_read(&xbe, DOA2U_MUSIC + 16u * n, entry, sizeof entry)) break;
        char label[64], name[64];
        if (!xbe_string(&xbe, le32(entry), label, sizeof label) ||
            !xbe_string(&xbe, le32(entry + 8), name, sizeof name))
            break;
        const int at = archive_entry(names, count, name);
        if (at < 0 || !archive_audio(file, table, (uint32_t)at)) continue;
        char readable[NAME_SIZE];
        readable_label(label, readable, sizeof readable);
        unsigned t = 0u;
        for (; t < album->count; ++t) if (same_name(album->tracks[t].file, name)) break;
        if (t < album->count) {
            Track *track = &album->tracks[t];
            if (strstr(track->name, readable) == NULL &&
                strlen(track->name) + strlen(readable) + 4u < sizeof track->name) {
                strcat(track->name, " / ");
                strcat(track->name, readable);
            }
            continue;
        }
        Track track = {0};
        track.display = doa2u_music_stage(n);
        snprintf(track.name, sizeof track.name, "%s", readable);
        snprintf(track.file, sizeof track.file, "%.32s", (const char *)names + 48u * at);
        snprintf(track.path, sizeof track.path, "%s", path);
        track.offset = le32(table + 8u * at);
        track.size = le32(table + 8u * at + 4u);
        track.loop_start = track.loop_end = -1;
        add_track(album, &track);
    }
    if (listed) xbe_close(&xbe);
    fclose(file);
    free(table);
    free(names);
    apply_names(album, "doa2u");
}

/* Dead or Alive Ultimate's own DOA1 (Doa1.xbe) on the same disc: loose ADX in
   DOA1/Sound, in its music table's order (a pointer per file, 0 ending it).
   Its names use DOA3's fighter codes: gy is the slot Leon took in DOA2,
   Bayman's in DOA1. */
static const uint32_t DOA1U_MUSIC = 0x2e02f8u;
static const struct { const char *code, *name; } DOA1U_CODES[] = {
    {"ks", "Kasumi"}, {"lu", "Jann Lee"}, {"le", "Leifang"}, {"km", "Ryu Hayabusa"},
    {"gy", "Bayman"}, {"fa", "Gen Fu"}, {"kl", "Zack"}, {"tn", "Tina"}, {"rd", "Raidou"},
};
static const struct { const char *code, *name; } DOA1U_LABELS[] = {
    {"sel", "Character Select"}, {"name", "Name Entry"}, {"cnt", "Continue"}, {"clr", "Clear"},
    {"trng", "Training"}, {"opmov", "Opening Movie"}, {"edmov", "Ending Movie"}, {"online", "Online"},
};

/* "ks_sng" is Kasumi's theme, "ks_lose" the one she loses to. */
static void doa1u_label(const char *file, char *out, size_t size)
{
    char stem[64];
    snprintf(stem, sizeof stem, "%s", file);
    char *dot = strrchr(stem, '.');
    if (dot != NULL) *dot = '\0';
    char *kind = strchr(stem, '_');
    if (kind != NULL) *kind++ = '\0';
    const char *base = NULL;
    for (size_t i = 0u; i < sizeof DOA1U_CODES / sizeof DOA1U_CODES[0]; ++i)
        if (strcmp(DOA1U_CODES[i].code, stem) == 0) base = DOA1U_CODES[i].name;
    for (size_t i = 0u; i < sizeof DOA1U_LABELS / sizeof DOA1U_LABELS[0]; ++i)
        if (strcmp(DOA1U_LABELS[i].code, stem) == 0) base = DOA1U_LABELS[i].name;
    const char *suffix = "";
    if (kind != NULL && strcmp(kind, "sng") != 0) {
        if (strcmp(kind, "lose") == 0) suffix = " (Lose)";
        else if (strcmp(kind, "lose2") == 0) suffix = " (Lose 2)";
        else suffix = NULL;
    }
    if (base == NULL || suffix == NULL) { stem_label(file, out, size); return; }
    snprintf(out, size, "%s%s", base, suffix);
}

static bool folder_exists(const char *name);
static void load_folder(Album *album, const char *folder, const char *tab);

/* tracks.txt names files in its own folder: not a path out of it. */
static bool bare_name(const char *name)
{
    if (name[0] == '\0' || strstr(name, "..") != NULL) return false;
    for (const char *c = name; *c != '\0'; ++c)
        if (*c == '/' || *c == '\\' || *c == ':') return false;
    return true;
}

static void load_doa1u(Album *album)
{
    /* The build copies them into jukebox\doa1u, levelled with DOA2U's music; the disc's otherwise. */
    if (folder_exists("doa1u")) {
        album->missing = "No tracks listed";
        load_folder(album, "doa1u", "DOA1U");
        if (album->count > 0u) return;
    }
    snprintf(album->tab, sizeof album->tab, "DOA1U");
    snprintf(album->title, sizeof album->title, "Dead or Alive Ultimate");
    album->missing = "Not on the disc";
    char executable[PATH_SIZE];
    snprintf(executable, sizeof executable, "%s/Doa1.xbe", disc_root);
    host_path(executable);
    Xbe xbe;
    if (!xbe_open(&xbe, executable)) return;
    for (unsigned n = 0u; n < MAX_MUSIC_ENTRIES; ++n) {
        uint8_t entry[4];
        if (!xbe_read(&xbe, DOA1U_MUSIC + 4u * n, entry, sizeof entry)) break;
        char file_name[64];
        if (!xbe_string(&xbe, le32(entry), file_name, sizeof file_name)) break;
        if (!bare_name(file_name)) continue;
        Track track = {0};
        doa1u_label(file_name, track.name, sizeof track.name);
        snprintf(track.file, sizeof track.file, "%s", file_name);
        snprintf(track.path, sizeof track.path, "%s/DOA1/Sound/%s", disc_root, file_name);
        host_path(track.path);
        FILE *file = fopen(track.path, "rb");
        uint8_t head[2] = {0};
        const bool adx = file != NULL && fread(head, 1u, 2u, file) == 2u && head[0] == 0x80u && head[1] == 0u;
        if (file != NULL) fclose(file);
        if (!adx) continue;
        track.loop_start = track.loop_end = -1;
        add_track(album, &track);
    }
    xbe_close(&xbe);
    apply_names(album, "doa1u");
}

/* Match the original Dimensions titles, including albums imported before
   stage labels were added. A player's own titles still take precedence. */
static const char *dimensions_label(const char *title)
{
    static const struct { const char *title, *label; } themes[] = {
        {"Tehu Tehu ~Dimensions Remix~", "Ayane"},
        {"YES or YES ~Dimensions Remix~", "Bass"},
        {"Knifepoint", "Bayman"},
        {"Cracker", "Brad Wong"},
        {"Monster", "Christie"},
        {"Vigaku", "Ein"},
        {"Successor", "Eliot"},
        {"Break the Age ~Dimensions Remix~", "Gen Fu"},
        {"Karma", "Genra"},
        {"Reincarnate", "Hayate"},
        {"Blood Tie ~Dimensions Cut~", "Helena"},
        {"Turn on the Lights", "Hitomi"},
        {"Natural High ~Dimensions Remix~", "Jann Lee"},
        {"Hitohira ~Dimensions Remix~", "Kasumi"},
        {"Kasumi Alpha Theme", "Kasumi Alpha"},
        {"Ketsui no Toki", "Shiden / Raidou (Story)"},
        {"Moonlit Lady", "Kokoro"},
        {"Grand Style ~Dimensions Remix~", "Leifang"},
        {"Red Moon", "Leon"},
        {"Tribal Beats", "La Mariposa"},
        {"DEAD OR ALIVE", "Raidou"},
        {"Vs. Ridley (Metroid Other M)", "Geothermal Power Plant"},
        {"The Shooted ~Dimensions Remix~", "Ryu Hayabusa"},
        {"Look Ahead", "Ryu Hayabusa (DOA3)"},
        {"Shiden Theme", "Shiden"},
        {"D.O.A. ~Dimensions Remix~", "Menu"},
        {"Jintsuriki", "Tengu"},
        {"You Are Under My Control ~Dimensions Remix~", "Tina"},
        {"Dimensions Training", "Training"},
        {"B-Boy no B ~Dimensions Remix~", "Zack"},
    };
    for (size_t i = 0; i < sizeof themes / sizeof themes[0]; ++i)
        if (strcmp(title, themes[i].title) == 0) return themes[i].label;
    return NULL;
}

/* tracks.txt: "#title<TAB>name", then file<TAB>loop start<TAB>loop end<TAB>name. */
static void load_folder(Album *album, const char *folder, const char *tab)
{
    char path[PATH_SIZE], line[PATH_SIZE + 128];
    snprintf(album->tab, sizeof album->tab, "%s", tab);
    snprintf(album->title, sizeof album->title, "%s", tab);
    snprintf(path, sizeof path, "%s/%s/tracks.txt", jukebox_root, folder);
    FILE *file = fopen(path, "r");
    if (file == NULL) return;
    while (fgets(line, sizeof line, file) != NULL) {
        line[strcspn(line, "\r\n")] = '\0';
        char *field[4] = {line, NULL, NULL, NULL};
        for (unsigned f = 1u; f < 4u; ++f) {
            char *tab_at = field[f - 1u] != NULL ? strchr(field[f - 1u], '\t') : NULL;
            if (tab_at == NULL) break;
            *tab_at = '\0';
            field[f] = tab_at + 1;
        }
        if (strcmp(field[0], "#title") == 0 && field[1] != NULL) {
            snprintf(album->title, sizeof album->title, "%s", field[1]);
            continue;
        }
        if (field[0][0] == '#' || field[0][0] == '\0' || field[3] == NULL) continue;
        if (!bare_name(field[0])) {
            fprintf(stderr, "recomp jukebox: %s: %s is not a file name in its folder\n", folder, field[0]);
            continue;
        }
        Track track = {0};
        snprintf(track.name, sizeof track.name, "%s", field[3]);
        snprintf(track.file, sizeof track.file, "%s", field[0]);
        /* Use cue names for DOA4 so earlier imports keep their track order and assignments. */
        if (strcmp(tab, "DOA4") == 0 && strstr(track.file, "_rmx_") && doa4_remix_name(track.name))
            track.display = "Crash Club";
        if (strcmp(tab, "DOAD") == 0) track.display = dimensions_label(track.name);
        snprintf(track.path, sizeof track.path, "%s/%s/%s", jukebox_root, folder, field[0]);
        track.loop_start = strtoll(field[1], NULL, 10);
        track.loop_end = strtoll(field[2], NULL, 10);
        add_track(album, &track);
    }
    fclose(file);
    apply_names(album, folder);
}

static bool folder_exists(const char *name)
{
    char path[PATH_SIZE];
    snprintf(path, sizeof path, "%s/%s/tracks.txt", jukebox_root, name);
    FILE *file = fopen(path, "r");
    if (file != NULL) fclose(file);
    return file != NULL;
}

static void copy_line_text(char *out, size_t size, const char *text)
{
    if (size == 0u) return;
    size_t at = 0u;
    for (; text != NULL && text[at] != '\0' && at + 1u < size; ++at) {
        const unsigned char c = (unsigned char)text[at];
        out[at] = c == '\t' || c == '\r' || c == '\n' ? ' ' : (char)c;
    }
    out[at] = '\0';
}

/* The player's own MP3, WAV and FLAC files: a Jukebox album backed by
   user_music.cpp and played/assigned on the host, without re-encoding. */
static void load_user_music(Album *album)
{
    snprintf(album->tab, sizeof album->tab, "USER");
    snprintf(album->title, sizeof album->title, "User Music");
    album->missing = "Put songs in the user_music folder";
    const uint32_t count = recomp_user_music_count();
    for (uint32_t i = 0u; i < count; ++i) {
        const RecompUserMusicTrack *info = recomp_user_music_track(i);
        const char *name = recomp_user_music_name(i);
        const char *file = recomp_user_music_file(i);
        if (info == NULL || name == NULL || file == NULL) continue;
        Track track = {0};
        copy_line_text(track.name, sizeof track.name, name);
        copy_line_text(track.file, sizeof track.file, file);
        track.user_id = info->id;
        track.duration_ms = info->duration_ms;
        track.loop_start = track.loop_end = -2;
        add_track(album, &track);
    }
}

/* A known album's folder as it is spelled on disk. Windows matches any case
   itself; elsewhere a player's DOAXBV folder must still be the doaxbv album,
   as the scan below skips it by its lower-case name. Only a folder with a
   tracks.txt counts, so an empty doaxbv beside a full DOAXBV hides nothing. */
static void known_folder(const char *lower, char *out, size_t size)
{
    snprintf(out, size, "%s", lower);
#ifndef _WIN32
    DIR *dir = opendir(jukebox_root);
    if (dir == NULL) return;
    for (struct dirent *entry; (entry = readdir(dir)) != NULL;)
        if (strcasecmp(entry->d_name, lower) == 0 && folder_exists(entry->d_name)) {
            snprintf(out, size, "%s", entry->d_name);
            if (strcmp(entry->d_name, lower) == 0) break; /* the exact name wins */
        }
    closedir(dir);
#endif
}

static void load_library(void)
{
    for (unsigned a = 0u; a < album_count; ++a) free(albums[a].tracks);
    memset(albums, 0, sizeof albums);
    album_count = 0u;
    load_doa2u(&albums[album_count++]);
    load_doa1u(&albums[album_count++]);
    static const struct { const char *folder, *tab; } KNOWN[] = {
        {"doa3", "DOA3"}, {"doa4", "DOA4"}, {"doaxbv", "DOAX"}, {"doad", "DOAD"}};
    for (size_t k = 0u; k < sizeof KNOWN / sizeof KNOWN[0]; ++k) {
        Album *album = &albums[album_count++];
        album->missing = "Not imported yet";
        char folder[64];
        known_folder(KNOWN[k].folder, folder, sizeof folder);
        load_folder(album, folder, KNOWN[k].tab);
    }
    load_user_music(&albums[album_count++]);
    /* Any other album a player puts beside them, by folder name. */
    bool warned = false;
#ifdef _WIN32
    char pattern[PATH_SIZE];
    struct _finddata_t data;
    snprintf(pattern, sizeof pattern, "%s/*", jukebox_root);
    intptr_t find = _findfirst(pattern, &data);
    if (find != -1) {
        do {
            const char *name = data.name;
            if ((data.attrib & _A_SUBDIR) == 0) continue;
#else
    DIR *dir = opendir(jukebox_root);
    if (dir != NULL) {
        for (struct dirent *entry; (entry = readdir(dir)) != NULL;) {
            const char *name = entry->d_name;
#endif
            if (name[0] == '.') continue;
            char lower_name[64];
            snprintf(lower_name, sizeof lower_name, "%s", name);
            for (char *c = lower_name; *c != '\0'; ++c) *c = (char)tolower((unsigned char)*c);
            if (strcmp(lower_name, "doa3") == 0 || strcmp(lower_name, "doa4") == 0 ||
                strcmp(lower_name, "doaxbv") == 0 || strcmp(lower_name, "doad") == 0 ||
                strcmp(lower_name, "doa1u") == 0 || !folder_exists(name))
                continue;
            if (album_count == MAX_ALBUMS) {
                if (!warned) {
                    fprintf(stderr, "recomp jukebox: only %d albums fit; %s is not listed\n", MAX_ALBUMS, name);
                    warned = true;
                }
                continue;
            }
            char tab[16];
            snprintf(tab, sizeof tab, "%s", name);
            for (char *c = tab; *c != '\0'; ++c) *c = (char)toupper((unsigned char)*c);
            Album *album = &albums[album_count++];
            album->missing = "No tracks listed";
            load_folder(album, name, tab);
#ifdef _WIN32
        } while (_findnext(find, &data) == 0);
        _findclose(find);
    }
#else
        }
        closedir(dir);
    }
#endif
    unsigned total = 0u;
    for (unsigned a = 0u; a < album_count; ++a) total += albums[a].count;
    fprintf(stderr, "recomp jukebox: %u albums, %u tracks\n", album_count, total);
}

static uint64_t track_size(const Track *track)
{
    if (track->size != 0u) return track->size;
    struct stat info;
    return stat(track->path, &info) == 0 ? (uint64_t)info.st_size : 0u;
}

/* ---- The player ------------------------------------------------------------ */

typedef enum Mode { MODE_REPEAT, MODE_ALBUM, MODE_SHUFFLE, MODES } Mode;
static const char *const MODE_NAMES[MODES] = {"Repeat One", "Play All", "Shuffle"};

typedef enum VersusMode { VERSUS_ORIGINAL, VERSUS_ROTATE, VERSUS_SHUFFLE, VERSUS_MODES } VersusMode;
static const char *const VERSUS_NAMES[VERSUS_MODES] = {"Original", "All Games", "Shuffle"};

typedef enum StageMode { STAGE_ORIGINAL, STAGE_RANDOM, STAGE_MODES } StageMode;
static const char *const STAGE_NAMES[STAGE_MODES] = {"Original", "Random"};

typedef struct TrackRef {
    unsigned album, track;
} TrackRef;

typedef struct StagePool {
    TrackRef *tracks;
    unsigned total;
    TrackRef *deck;
    unsigned deck_count, deck_at;
    bool has_last;
    TrackRef last;
    bool seeded;
} StagePool;

typedef struct VersusPool {
    unsigned album_order[MAX_ALBUMS];
    unsigned album_offset[MAX_ALBUMS];
    unsigned album_count[MAX_ALBUMS];
    unsigned active_albums;
    unsigned track_cursor[MAX_ALBUMS];
    unsigned album_cursor;
    TrackRef *tracks;
    unsigned total;
    TrackRef *deck;
    unsigned deck_count, deck_at;
    bool has_last;
    TrackRef last;
    bool seeded;
} VersusPool;

static VersusMode versus_mode = VERSUS_ORIGINAL;
static VersusPool versus_pool;
static StageMode stage_mode = STAGE_ORIGINAL;
static StagePool stage_pool;
static uint32_t stage_random_state = 0x85ebca6bu;
static bool versus_pending;
static uint8_t versus_pending_bgm;
static bool cpu_opponent_pending;
static uint8_t cpu_opponent_pending_bgm;
static uint8_t cpu_opponent_char;
static bool rollback_replaying;

enum { CHRISTIE_CHARACTER = 0x14u };

typedef struct Player {
    bool playing;
    bool versus;                        /* Host music override over the muted game BGM buffer */
    bool online_theme;                  /* continues across Live logon */
    bool versus_seen_playing;           /* muted BGM buffer has begun playing */
    bool versus_paused;                 /* muted BGM buffer paused/stopped */
    int32_t versus_volume;              /* last live BGM volume, held across rollback replay */
    bool user;                          /* user_music decoder instead of an ADX stream */
    bool user_failed;                   /* a decoder read error rather than end of song */
    RecompUserMusicDecoder *user_decoder;
    int16_t user_pcm[2 * USER_CHUNK_FRAMES];
    uint32_t user_frames, user_at;
    unsigned album, track;
    uint8_t *data;
    uint32_t size, data_start, at;      /* the file, its first frame, the next frame */
    RecompAdxDecoder decoder;
    int64_t loop_start, loop_end;       /* samples; loop_end 0 for none */
    uint32_t skip;                      /* samples to drop from the next frame (a loop's start) */
    unsigned passes;                    /* loops played */
    double start_ms;                    /* the clock at sample 0 of the output */
    uint64_t sent;                      /* samples submitted */
    double fade_from;                   /* sent at which the fade began; < 0 none */
    bool finished;                      /* decoded to its end */
    int16_t carry[RECOMP_ADX_FRAME_SAMPLES * 2];
    uint32_t carry_count, carry_used;
} Player;

static Player player;
static Mode mode = MODE_REPEAT;
/* The last samples submitted, as mono, by output sample: the page's level
   meter reads the ones being heard, LEAD_MS behind the newest. */
enum { METER_RING = 16384, METER_SAMPLES = 1024, METER_BANDS = 16 };
static int16_t meter_ring[METER_RING];
static float meter_held[METER_BANDS];
static uint32_t random_state = 0x9e3779b9u;

#ifdef RECOMP_JUKEBOX_NOW_MS
static double now_ms(void) { return RECOMP_JUKEBOX_NOW_MS(); }
#else
static double now_ms(void) { return recomp_host_monotonic_ms(); }
#endif

/* ---- Versus battle theme rotation ----------------------------------------- */

static bool is_code_in(const char *code, size_t len, const char *const *list, size_t count)
{
    for (size_t i = 0u; i < count; ++i) {
        if (strlen(list[i]) != len) continue;
        bool match = true;
        for (size_t j = 0u; j < len; ++j)
            if (tolower((unsigned char)code[j]) != (unsigned char)list[i][j]) { match = false; break; }
        if (match) return true;
    }
    return false;
}

static bool has_adx_ext(const char *p) { return same_name(p, ".adx"); }

static const char *const DOA2U_FIGHTERS[] = {
    "ks", "ln", "gn", "zk", "tg", "le", "jn", "tn", "ba", "ry", "ay", "he", "ei", "by", "ko",
};

static bool is_doa2u_fighter_theme(const char *file)
{
    if (strlen(file) == 15u &&
        tolower((unsigned char)file[0]) == 'b' && tolower((unsigned char)file[1]) == 'g' &&
        tolower((unsigned char)file[2]) == 'm' && file[3] == '_' &&
        tolower((unsigned char)file[4]) == 'd' && tolower((unsigned char)file[5]) == 'o' &&
        tolower((unsigned char)file[6]) == 'a' && file[7] == '2' && file[8] == '_' &&
        has_adx_ext(file + 11))
        return is_code_in(file + 9, 2u, DOA2U_FIGHTERS, sizeof DOA2U_FIGHTERS / sizeof DOA2U_FIGHTERS[0]);
    if (strlen(file) == 10u &&
        tolower((unsigned char)file[0]) == 'r' && tolower((unsigned char)file[1]) == 'm' &&
        tolower((unsigned char)file[2]) == 'x' && file[3] == '_' &&
        has_adx_ext(file + 6))
        return is_code_in(file + 4, 2u, DOA2U_FIGHTERS, sizeof DOA2U_FIGHTERS / sizeof DOA2U_FIGHTERS[0]);
    return false;
}

static bool is_doa2u_stage_file(const char *file)
{
    return is_doa2u_fighter_theme(file) || same_name(file, "bgm_doa2_gn2.adx") ||
        same_name(file, "bgm_doa2_le2.adx") || same_name(file, "bgm_doa2_trainning.adx");
}

/* Whether a track is a character battle theme eligible for Versus/Online
   Versus rotation: DOA2U fighter themes + remixes, DOA1U fighter themes
   (*_sng.adx), DOA3 fighter themes (01..17.adx), and DOA4 fighter themes +
   remixes (<NN>_bgm_<fighter>*.adx, <NN>_rmx_<fighter>*.adx). Menu, ending,
   story, movie, licensed and DOAX tracks stay out of the fight rotation. */
static bool is_battle_theme(const Album *album, const Track *track)
{
    static const char *const DOA1U_FIGHTERS[] = {
        "ks", "lu", "le", "km", "gy", "fa", "kl", "tn", "rd",
    };
    static const char *const DOA4_FIGHTERS[] = {
        "alp", "aya", "bas", "bay", "boy", "bra", "cri", "ein", "gen", "hak", "hel", "hyt",
        "jan", "kas", "kor", "lei", "leo", "lis", "ryu", "spa", "tin", "tng", "zac",
    };
    const char *file = track->file;
    if (same_name(album->tab, "DOA2U")) return is_doa2u_fighter_theme(file);
    if (same_name(album->tab, "DOA1U")) {
        if (strlen(file) == 10u && file[2] == '_' &&
            tolower((unsigned char)file[3]) == 's' && tolower((unsigned char)file[4]) == 'n' &&
            tolower((unsigned char)file[5]) == 'g' && has_adx_ext(file + 6))
            return is_code_in(file, 2u, DOA1U_FIGHTERS, sizeof DOA1U_FIGHTERS / sizeof DOA1U_FIGHTERS[0]);
        return false;
    }
    if (same_name(album->tab, "DOA3")) {
        if (strlen(file) == 6u && isdigit((unsigned char)file[0]) && isdigit((unsigned char)file[1]) &&
            has_adx_ext(file + 2)) {
            const unsigned n = (unsigned)(file[0] - '0') * 10u + (unsigned)(file[1] - '0');
            return n >= 1u && n <= 17u;
        }
        return false;
    }
    if (same_name(album->tab, "DOA4")) {
        const char *p = file;
        while (isdigit((unsigned char)*p)) ++p;
        if (p == file || *p != '_') return false;
        ++p;
        const bool is_bgm = tolower((unsigned char)p[0]) == 'b' && tolower((unsigned char)p[1]) == 'g' &&
            tolower((unsigned char)p[2]) == 'm' && p[3] == '_';
        const bool is_rmx = tolower((unsigned char)p[0]) == 'r' && tolower((unsigned char)p[1]) == 'm' &&
            tolower((unsigned char)p[2]) == 'x' && p[3] == '_';
        if (!is_bgm && !is_rmx) return false;
        p += 4;
        const size_t rest = strlen(p);
        if (rest < 7u || !has_adx_ext(p + rest - 4u)) return false;
        if (p[3] != '_' && rest != 7u) return false;
        return is_code_in(p, 3u, DOA4_FIGHTERS, sizeof DOA4_FIGHTERS / sizeof DOA4_FIGHTERS[0]);
    }
    return false;
}

static uint32_t versus_rand(void)
{
    if (!versus_pool.seeded) {
        versus_pool.seeded = true;
        random_state ^= (uint32_t)now_ms() * 2654435761u;
    }
    random_state = random_state * 1664525u + 1013904223u;
    return random_state >> 8;
}

/* Stage Music Random plays stage/battle themes from every imported album and
   every track in the player's user_music folder. */
static bool is_stage_music(const Album *album, const Track *track)
{
    if (same_name(album->tab, "USER")) return true;
    if (same_name(album->tab, "DOA2U")) return is_doa2u_stage_file(track->file);
    if (same_name(album->tab, "DOAX")) return true;
    return is_battle_theme(album, track);
}

static uint32_t stage_rand(void)
{
    if (!stage_pool.seeded) {
        stage_pool.seeded = true;
        stage_random_state ^= (uint32_t)now_ms() * 2654435761u;
    }
    stage_random_state = stage_random_state * 1664525u + 1013904223u;
    return stage_random_state >> 8;
}

static void rebuild_stage_pool(void)
{
    /* Opening the page reloads the library. Keep the current shuffle when
       the eligible tracks still occupy the same slots. */
    unsigned total = 0u;
    bool unchanged = true;
    for (unsigned a = 0u; a < album_count; ++a) {
        for (unsigned t = 0u; t < albums[a].count; ++t) {
            if (!is_stage_music(&albums[a], &albums[a].tracks[t])) continue;
            if (total >= stage_pool.total || stage_pool.tracks[total].album != a ||
                stage_pool.tracks[total].track != t) unchanged = false;
            ++total;
        }
    }
    if (unchanged && total == stage_pool.total) return;
    free(stage_pool.tracks);
    free(stage_pool.deck);
    const bool seeded = stage_pool.seeded;
    memset(&stage_pool, 0, sizeof stage_pool);
    stage_pool.seeded = seeded;
    if (total == 0u) return;
    stage_pool.tracks = malloc(total * sizeof *stage_pool.tracks);
    stage_pool.deck = malloc(total * sizeof *stage_pool.deck);
    if (stage_pool.tracks == NULL || stage_pool.deck == NULL) {
        free(stage_pool.tracks);
        free(stage_pool.deck);
        stage_pool.tracks = stage_pool.deck = NULL;
        return;
    }
    unsigned at = 0u;
    for (unsigned a = 0u; a < album_count; ++a)
        for (unsigned t = 0u; t < albums[a].count; ++t)
            if (is_stage_music(&albums[a], &albums[a].tracks[t]))
                stage_pool.tracks[at++] = (TrackRef){a, t};
    stage_pool.total = at;
}

static bool pick_stage_track(unsigned *album_out, unsigned *track_out)
{
    if (stage_pool.total == 0u) return false;
    if (stage_pool.deck_at >= stage_pool.deck_count) {
        memcpy(stage_pool.deck, stage_pool.tracks, stage_pool.total * sizeof *stage_pool.deck);
        stage_pool.deck_count = stage_pool.total;
        for (unsigned i = stage_pool.deck_count - 1u; i > 0u; --i) {
            const unsigned j = stage_rand() % (i + 1u);
            const TrackRef tmp = stage_pool.deck[i];
            stage_pool.deck[i] = stage_pool.deck[j];
            stage_pool.deck[j] = tmp;
        }
        if (stage_pool.has_last && stage_pool.deck_count > 1u &&
            stage_pool.deck[0].album == stage_pool.last.album &&
            stage_pool.deck[0].track == stage_pool.last.track) {
            const unsigned swap = 1u + stage_rand() % (stage_pool.deck_count - 1u);
            const TrackRef tmp = stage_pool.deck[0];
            stage_pool.deck[0] = stage_pool.deck[swap];
            stage_pool.deck[swap] = tmp;
        }
        stage_pool.deck_at = 0u;
    }
    const TrackRef pick = stage_pool.deck[stage_pool.deck_at++];
    stage_pool.has_last = true;
    stage_pool.last = pick;
    *album_out = pick.album;
    *track_out = pick.track;
    return true;
}

static void rebuild_versus_pool(void)
{
    rebuild_stage_pool();
    free(versus_pool.tracks);
    free(versus_pool.deck);
    const bool seeded = versus_pool.seeded;
    memset(&versus_pool, 0, sizeof versus_pool);
    versus_pool.seeded = seeded;
    unsigned total = 0u;
    for (unsigned a = 0u; a < album_count; ++a)
        for (unsigned t = 0u; t < albums[a].count; ++t)
            if (is_battle_theme(&albums[a], &albums[a].tracks[t])) ++total;
    if (total == 0u) return;
    versus_pool.tracks = malloc(total * sizeof *versus_pool.tracks);
    versus_pool.deck = malloc(total * sizeof *versus_pool.deck);
    if (versus_pool.tracks == NULL || versus_pool.deck == NULL) {
        free(versus_pool.tracks);
        free(versus_pool.deck);
        versus_pool.tracks = versus_pool.deck = NULL;
        return;
    }
    unsigned at = 0u;
    for (unsigned a = 0u; a < album_count; ++a) {
        const unsigned start = at;
        for (unsigned t = 0u; t < albums[a].count; ++t)
            if (is_battle_theme(&albums[a], &albums[a].tracks[t]))
                versus_pool.tracks[at++] = (TrackRef){a, t};
        if (at > start) {
            const unsigned slot = versus_pool.active_albums++;
            versus_pool.album_order[slot] = a;
            versus_pool.album_offset[slot] = start;
            versus_pool.album_count[slot] = at - start;
        }
    }
    versus_pool.total = at;
}

static bool pick_versus_track(unsigned *album_out, unsigned *track_out)
{
    if (versus_pool.total == 0u || versus_pool.active_albums == 0u) return false;
    TrackRef pick = {0u, 0u};
    if (versus_mode == VERSUS_ROTATE) {
        const unsigned slot = versus_pool.album_cursor % versus_pool.active_albums;
        const unsigned within = versus_pool.track_cursor[slot] % versus_pool.album_count[slot];
        pick = versus_pool.tracks[versus_pool.album_offset[slot] + within];
        ++versus_pool.track_cursor[slot];
        ++versus_pool.album_cursor;
    } else if (versus_mode == VERSUS_SHUFFLE) {
        if (versus_pool.deck_at >= versus_pool.deck_count) {
            memcpy(versus_pool.deck, versus_pool.tracks, versus_pool.total * sizeof *versus_pool.deck);
            versus_pool.deck_count = versus_pool.total;
            for (unsigned i = versus_pool.deck_count - 1u; i > 0u; --i) {
                const unsigned j = versus_rand() % (i + 1u);
                const TrackRef tmp = versus_pool.deck[i];
                versus_pool.deck[i] = versus_pool.deck[j];
                versus_pool.deck[j] = tmp;
            }
            if (versus_pool.has_last && versus_pool.deck_count > 1u &&
                versus_pool.deck[0].album == versus_pool.last.album &&
                versus_pool.deck[0].track == versus_pool.last.track) {
                const unsigned swap = 1u + versus_rand() % (versus_pool.deck_count - 1u);
                const TrackRef tmp = versus_pool.deck[0];
                versus_pool.deck[0] = versus_pool.deck[swap];
                versus_pool.deck[swap] = tmp;
            }
            versus_pool.deck_at = 0u;
        }
        pick = versus_pool.deck[versus_pool.deck_at++];
    } else {
        return false;
    }
    versus_pool.has_last = true;
    versus_pool.last = pick;
    *album_out = pick.album;
    *track_out = pick.track;
    return true;
}

/* True while a host music override (Stage Music Random, Versus rotation,
   Christie's CPU theme, or a host-played assignment) owns the muted game BGM
   buffer; guarded by library_lock so entry_start does not overwrite its toast
   with the underlying bgm.afs slot's manual assignment. */
static bool host_override;

/* Ends the track but leaves the game's sound as it is. */
static void release(void)
{
    if (player.playing) recomp_audio_output_reset_voice(RECOMP_AUDIO_OUTPUT_JUKEBOX_SLOT);
    if (player.user_decoder != NULL) recomp_user_music_close(player.user_decoder);
    free(player.data);
    memset(&player, 0, sizeof player);
    lock_library();
    host_override = false;
    unlock_library();
}

static void stop(void)
{
    const bool was_playing = player.playing;
    const bool was_versus = player.versus;
    release();
    if (was_versus) recomp_dsound_buffer_set_music_mute(0u);
    else if (was_playing) recomp_dsound_buffer_set_output_muted(false);
}

static bool load(const Track *track)
{
    if (track->user_id != 0u) {
        RecompUserMusicDecoder *decoder = recomp_user_music_open(track->user_id);
        if (decoder == NULL) {
            fprintf(stderr, "recomp jukebox: cannot open user_music track %s\n", track->name);
            return false;
        }
        const int got = recomp_user_music_read(decoder, player.user_pcm, sizeof player.user_pcm);
        if (got <= 0 || got % RECOMP_USER_MUSIC_FRAME_BYTES != 0) {
            fprintf(stderr, "recomp jukebox: %s has no playable audio\n", track->name);
            recomp_user_music_close(decoder);
            return false;
        }
        player.user = true;
        player.user_decoder = decoder;
        player.decoder.sample_rate = RECOMP_USER_MUSIC_RATE;
        player.decoder.channels = 2u;
        player.decoder.total_samples = (uint32_t)((uint64_t)track->duration_ms * RECOMP_USER_MUSIC_RATE / 1000u);
        player.loop_start = player.loop_end = 0;
        player.user_frames = (uint32_t)got / RECOMP_USER_MUSIC_FRAME_BYTES;
        player.user_at = 0u;
        player.user_failed = false;
        return true;
    }
    FILE *file = fopen(track->path, "rb");
    if (file == NULL) return false;
    uint32_t size = track->size;
    if (size == 0u) {
        fseek(file, 0, SEEK_END);
        size = (uint32_t)ftell(file);
    }
    uint8_t *data = size > 0u ? malloc(size) : NULL;
    const bool ok = data != NULL && fseek(file, (long)track->offset, SEEK_SET) == 0 && fread(data, 1u, size, file) == size;
    fclose(file);
    if (!ok) { free(data); return false; }
    RecompAdxDecoder decoder;
    const uint32_t data_start = recomp_adx_open(&decoder, data, size);
    const uint32_t block = data_start != 0u ? RECOMP_ADX_FRAME_BYTES * decoder.channels : 0u;
    if (data_start == 0u || decoder.total_samples == 0u || block > size - data_start ||
        (data[data_start] == 0x80u && data[data_start + 1u] == 0x01u)) {
        fprintf(stderr, "recomp jukebox: %s is not an ADX the Jukebox plays\n", track->name);
        free(data);
        return false;
    }
    player.data = data;
    player.size = size;
    player.data_start = player.at = data_start;
    player.decoder = decoder;
    player.loop_start = player.loop_end = 0;
    if (track->loop_start >= 0 && track->loop_end > track->loop_start) {
        player.loop_start = track->loop_start;
        player.loop_end = track->loop_end;
    } else if (track->loop_start == -1) {
        /* The header's loop: version 3 at 0x18, version 4 at 0x24. */
        const uint32_t at = data[0x12] == 3u ? 0x18u : data[0x12] == 4u ? 0x24u : 0u;
        if (at != 0u && at + 0x14u <= data_start && be32(data + at) != 0u) {
            player.loop_start = be32(data + at + 4u);
            player.loop_end = be32(data + at + 12u);
            if (player.loop_end <= player.loop_start || player.loop_end > decoder.total_samples) player.loop_end = 0;
        }
    }
    return true;
}

/* The music the loader reported starting last: its entry and the album and
   track assigned to it (-1 for none). Cleared once anything else sounded (a
   preview, going online or off), so the next start names its track. */
static struct { int entry, album, track; } last_start = {-1, -1, -1};

static void play(unsigned album, unsigned track)
{
    /* The game stays muted while the next track loads, so it never plays in between. */
    const bool was_playing = player.playing;
    const bool was_versus = player.versus;
    release();
    if (was_versus) recomp_dsound_buffer_set_music_mute(0u);
    if (album >= album_count || track >= albums[album].count || !load(&albums[album].tracks[track])) {
        if (was_playing && !was_versus) recomp_dsound_buffer_set_output_muted(false);
        return;
    }
    player.playing = true;
    player.album = album;
    player.track = track;
    player.start_ms = now_ms();
    player.fade_from = -1.0;
    /* The game's own sound waits while a track plays. */
    recomp_dsound_buffer_set_output_muted(true);
    fprintf(stderr, "recomp jukebox: playing %s / %s\n", albums[album].tab, albums[album].tracks[track].name);
    recomp_jukebox_toast_show(albums[album].tab, albums[album].tracks[track].name);
    lock_library();
    last_start.entry = -1;
    unlock_library();
}

/* Starts a music override on the host voice while muting only
   the game's active BGM DirectSound buffer (leaving SFX, voices and guest RAM
   untouched, so it works identically offline and in online rollback). */
static bool play_versus(unsigned album, unsigned track, uint32_t dsb_handle)
{
    stop();
    if (dsb_handle == 0u || album >= album_count || track >= albums[album].count ||
        !load(&albums[album].tracks[track]))
        return false;
    player.playing = true;
    player.versus = true;
    player.versus_volume = -1590;
    player.album = album;
    player.track = track;
    player.start_ms = now_ms();
    player.fade_from = -1.0;
    recomp_dsound_buffer_set_music_mute(dsb_handle);
    lock_library();
    host_override = true;
    last_start.entry = -1;
    unlock_library();
    fprintf(stderr, "recomp jukebox: versus playing %s / %s\n", albums[album].tab, albums[album].tracks[track].name);
    recomp_jukebox_toast_show(albums[album].tab, albums[album].tracks[track].name);
    return true;
}

/* The next sample frame (stereo) into out; false at the end. */
static bool next_sample(int16_t out[2])
{
    Player *p = &player;
    if (p->user) {
        if (p->user_at >= p->user_frames) {
            const int got = recomp_user_music_read(p->user_decoder, p->user_pcm, sizeof p->user_pcm);
            if (got <= 0 || got % RECOMP_USER_MUSIC_FRAME_BYTES != 0) {
                p->user_failed = got != 0;
                return false;
            }
            p->user_frames = (uint32_t)got / RECOMP_USER_MUSIC_FRAME_BYTES;
            p->user_at = 0u;
        }
        const uint32_t at = p->user_at++;
        out[0] = p->user_pcm[2u * at];
        out[1] = p->user_pcm[2u * at + 1u];
        return true;
    }
    const uint32_t channels = p->decoder.channels, block = RECOMP_ADX_FRAME_BYTES * channels;
    while (p->carry_used >= p->carry_count) {
        if (p->loop_end > 0 && (int64_t)p->decoder.decoded >= p->loop_end) {
            /* Back to the frame holding the loop's start, keeping the history. */
            const uint64_t frame = (uint64_t)p->loop_start / RECOMP_ADX_FRAME_SAMPLES;
            p->at = p->data_start + (uint32_t)(frame * block);
            p->decoder.decoded = (uint32_t)(frame * RECOMP_ADX_FRAME_SAMPLES);
            p->decoder.ended = false;
            p->skip = (uint32_t)(p->loop_start % RECOMP_ADX_FRAME_SAMPLES);
            ++p->passes;
        }
        if (p->at + block > p->size) return false;
        const uint32_t before = p->decoder.decoded;
        uint32_t n = recomp_adx_decode(&p->decoder, p->data + p->at, p->carry);
        if (n == 0u) return false;
        p->at += block;
        /* A loop ends mid-frame: keep only the samples before it. */
        if (p->loop_end > 0 && (int64_t)before + n > p->loop_end) {
            n = (uint32_t)(p->loop_end - before);
            p->decoder.decoded = (uint32_t)p->loop_end;
        }
        p->carry_count = n;
        p->carry_used = p->skip < n ? p->skip : n;
        p->skip = 0u;
    }
    const uint32_t i = p->carry_used++;
    out[0] = p->carry[i * channels];
    out[1] = p->carry[i * channels + (channels > 1u ? 1u : 0u)];
    return true;
}

static void advance(void)
{
    if (player.album >= album_count || albums[player.album].count == 0u) {
        stop();
        return;
    }
    const Album *album = &albums[player.album];
    unsigned next = player.track + 1u;
    if (mode == MODE_SHUFFLE && album->count > 1u) {
        random_state = random_state * 1664525u + 1013904223u;
        next = (player.track + 1u + (random_state >> 8) % (album->count - 1u)) % album->count;
    }
    play(player.album, next % album->count);
}

static void feed(void)
{
    if (!player.playing || (!player.user && player.data == NULL)) return;
    int32_t submit_volume = -1590;
    if (player.versus) {
        if (rollback_replaying) {
            if (!player.versus_seen_playing || player.versus_paused) return;
            submit_volume = player.versus_volume;
        } else {
            const bool bgm_playing = recomp_dsound_buffer_music_mute_status(&submit_volume);
            if (submit_volume < -10000) submit_volume = -10000;
            if (submit_volume > 0) submit_volume = 0;
            player.versus_volume = submit_volume;
            if (!player.versus_seen_playing) {
                if (!bgm_playing) return;
                player.versus_seen_playing = true;
                player.start_ms = now_ms();
            } else if (!bgm_playing) {
                if (!player.versus_paused) {
                    player.versus_paused = true;
                    recomp_audio_output_reset_voice(RECOMP_AUDIO_OUTPUT_JUKEBOX_SLOT);
                }
                return;
            } else if (player.versus_paused) {
                player.versus_paused = false;
                player.start_ms = now_ms() - (double)player.sent * 1000.0 / player.decoder.sample_rate;
            }
        }
    }
    const uint32_t rate = player.decoder.sample_rate;
    const double now = now_ms();
    const double played = (now - player.start_ms) * rate / 1000.0;
    uint64_t target = (uint64_t)(played > 0.0 ? played : 0.0) + (uint64_t)rate * LEAD_MS / 1000u;
    /* Fell far behind (a stall): start the clock again rather than flood. */
    if (target > player.sent + (uint64_t)rate) {
        player.start_ms = now - (double)player.sent * 1000.0 / rate;
        target = player.sent + (uint64_t)rate * LEAD_MS / 1000u;
    }
    if (player.finished) {
        if (played > (double)player.sent + rate / 4.0) {
            if (player.user_failed) { stop(); return; }
            if (player.versus) {
                /* Looping host track over a stage/Versus BGM: restart from sample 0. */
                if (player.user) {
                    if (!recomp_user_music_rewind(player.user_decoder)) { stop(); return; }
                    player.user_frames = player.user_at = 0u;
                } else {
                    player.at = player.data_start;
                    player.decoder.decoded = 0u;
                    player.decoder.ended = false;
                    memset(player.decoder.history, 0, sizeof player.decoder.history);
                    player.skip = 0u;
                    player.carry_count = player.carry_used = 0u;
                }
                player.finished = false;
                player.start_ms = now;
                player.sent = 0u;
            } else if (mode == MODE_REPEAT) play(player.album, player.track);
            else advance();
        }
        return;
    }
    if (target < player.sent + (uint64_t)rate * CHUNK_MS / 1000u) return;
    /* 40,000 stereo 16-bit frames = 160,000 bytes, matching audio_output's kMaxBufferBytes. */
    static int16_t pcm[2 * 40000];
    uint32_t frames = 0u;
    const uint32_t want = (uint32_t)(target - player.sent) < 40000u ? (uint32_t)(target - player.sent) : 40000u;
    /* Play All and Shuffle move on after two passes of a loop, fading out; Versus loops indefinitely. */
    if (!player.versus && mode != MODE_REPEAT && player.loop_end > 0 && player.passes >= PASSES && player.fade_from < 0.0)
        player.fade_from = (double)player.sent;
    const double fade_length = (double)rate * FADE_MS / 1000.0;
    while (frames < want) {
        int16_t s[2];
        if (!next_sample(s)) { player.finished = true; break; }
        if (player.fade_from >= 0.0) {
            const double left = 1.0 - ((double)(player.sent + frames) - player.fade_from) / fade_length;
            if (left <= 0.0) { player.finished = true; break; }
            s[0] = (int16_t)(s[0] * left);
            s[1] = (int16_t)(s[1] * left);
        }
        pcm[2u * frames] = s[0];
        pcm[2u * frames + 1u] = s[1];
        meter_ring[(player.sent + frames) % METER_RING] = (int16_t)((s[0] + s[1]) / 2);
        ++frames;
    }
    /* The game's own music: its two 44.1 kHz stereo stream buffers play at
       -15.9 dB (the buffer headroom's 6 and the game's 9.9), and every album
       is levelled to DOA2U's music files, so a preview at that volume matches
       it. Versus rotation tracks follow the muted BGM buffer's live volume. */
    if (frames > 0u)
        recomp_audio_output_submit(RECOMP_AUDIO_OUTPUT_JUKEBOX_SLOT, (const uint8_t *)pcm, frames * 4u, rate, 2u, 16u,
            submit_volume);
    player.sent += frames;
}

/* ---- Assignments ----------------------------------------------------------- */

/* What a player can give a track to: an entry of the game's music table,
   or a virtual host-side slot (Christie, with entry -1 and default_track -1). */
typedef struct Target {
    char file[64], name[NAME_SIZE]; /* the album's, copied: its tracks reload */
    int entry;                  /* in bgm.afs; -1 without the mod loader's slots */
    /* A later bgm.afs entry holding the same file, or -1: the music table
       plays End_Leifang (27) and End_Helena (34) from two copies of one
       file, which the album lists once, so the one target gives both. */
    int twin;
    int album, track;           /* assigned, or -1 */
    int default_track;          /* index in albums[0] (DOA2U), or -1 for a virtual slot */
} Target;

static bool find_christie_theme(unsigned *album_out, unsigned *track_out);

static bool is_christie_target(const Target *target)
{
    return target != NULL && same_name(target->file, CHRISTIE_SLOT_ID);
}

/* Every music table entry, plus Christie's virtual slot. */
enum { MAX_TARGETS = MAX_MUSIC_ENTRIES + 1 };
static Target targets[MAX_TARGETS];
static unsigned target_count;
static bool assigning;          /* bgm.afs has slots: assignments work */
static bool assignments_loaded; /* load_assignments() populated targets[]; otherwise keep file lines */
static bool slots_stale;        /* page opened while assigning was off; reload on logoff */
static bool installed_online;   /* this boot was online from the start: its slots stay off */
static bool online_now;         /* no previews over the game */

static int find_album(const char *tab)
{
    for (unsigned a = 0u; a < album_count; ++a)
        if (same_name(albums[a].tab, tab)) return (int)a;
    return -1;
}

static int find_track(unsigned album, const char *file)
{
    for (unsigned t = 0u; t < albums[album].count; ++t)
        if (same_name(albums[album].tracks[t].file, file)) return (int)t;
    return -1;
}

static int find_target(const char *file)
{
    for (unsigned i = 0u; i < target_count; ++i)
        if (same_name(targets[i].file, file)) return (int)i;
    return -1;
}

/* The target whose bgm.afs entry (or duplicate twin) the game started. */
static int target_for_bgm(int32_t bgm_id)
{
    if (bgm_id < 0) return -1;
    for (unsigned i = 0u; i < target_count; ++i)
        if ((targets[i].entry >= 0 && (uint32_t)targets[i].entry == (uint32_t)bgm_id) ||
            (targets[i].twin >= 0 && (uint32_t)targets[i].twin == (uint32_t)bgm_id))
            return (int)i;
    return -1;
}

/* The Online theme (music table and archive entry 64) can start before
   logon disables slots. Keep its original ADX in the game from the first
   read so the decoder never switches files partway through the stream. */
enum { ONLINE_THEME = 64 };

static bool host_assignment(const Target *target, unsigned album, unsigned track)
{
    const Track *song = &albums[album].tracks[track];
    return is_christie_target(target) || song->user_id != 0u ||
        (target->entry == ONLINE_THEME && (album != 0u || !same_name(song->file, target->file)));
}

/* The target's slot and its twin's take source (NULL: their own tracks). */
static bool assign_target(const Target *target, const RecompModSource *source)
{
    if (target->entry < 0) return false;
    bool fits = recomp_mod_assign(BGM, (unsigned)target->entry, source);
    if (target->twin >= 0) fits = recomp_mod_assign(BGM, (unsigned)target->twin, source) && fits;
    return fits;
}

/* Gives the target's assignment to its slot; false, the slot back on its own
   track, when it does not fit. The target itself is the caller's to change. */
static bool apply(Target *target)
{
    if (is_christie_target(target)) return true;
    if (target->entry < 0) return false;
    const RecompModSource *source = NULL;
    if (target->album >= 0) {
        const Track *track = &albums[target->album].tracks[target->track];
        if (host_assignment(target, (unsigned)target->album, (unsigned)target->track)) {
            assign_target(target, NULL);
            return true;
        }
        source = recomp_mod_source(track->path, track->offset, track->size);
        if (source == NULL) {
            fprintf(stderr, "recomp jukebox: cannot read %s for %s\n", track->name, target->name);
            assign_target(target, NULL);
            return false;
        }
    }
    if (!assign_target(target, source)) {
        fprintf(stderr, "recomp jukebox: that track does not fit %s's slot\n", target->name);
        assign_target(target, NULL);
        return false;
    }
    return true;
}

/* Where a saved line's album and track are now; false while the album is
   missing (one being imported again, say) or no longer holds that track. */
static bool find_saved(const char *album, const char *track, int *a, int *t)
{
    *a = find_album(album);
    *t = *a >= 0 ? find_track((unsigned)*a, track) : -1;
    return *t >= 0;
}

/* The mod loader calls this as a reserved entry's track starts (mod_loader.h):
   for an assigned entry, name the track the player gave that music. The
   assigned track plays as usual, so a preview request is never made here. */
static const RecompModSource *entry_start(const char *key, unsigned index, const RecompModSource *wanted)
{
    (void)wanted;
    if (strcmp(key, BGM) != 0 || !try_lock_library()) return NULL;
    if (host_override) {
        unlock_library();
        return NULL;
    }
    const Target *named = NULL;
    int album = -1, track = -1;
    for (unsigned i = 0u; i < target_count && named == NULL; ++i) {
        const Target *target = &targets[i];
        const int a = target->album, t = target->track;
        const bool playing = target->entry >= 0 && ((unsigned)target->entry == index ||
            (target->twin >= 0 && (unsigned)target->twin == index));
        if (playing && a >= 0 && (unsigned)a < album_count &&
            t >= 0 && (unsigned)t < albums[a].count && !host_assignment(target, (unsigned)a, (unsigned)t)) {
            named = target;
            album = a;
            track = t;
        }
    }
    /* The same music again (a loop or a reopened stream) is no new track:
       no second toast. */
    const bool again = (int)index == last_start.entry && album == last_start.album && track == last_start.track;
    last_start.entry = (int)index;
    last_start.album = album;
    last_start.track = track;
    if (named != NULL) {
        fprintf(stderr, "recomp jukebox: %s starts %s / %s%s\n", named->name, albums[album].tab,
            albums[album].tracks[track].name, again ? " (again, no toast)" : "");
        if (!again) recomp_jukebox_toast_show(albums[album].tab, albums[album].tracks[track].name);
    }
    unlock_library();
    return NULL;
}

/* The one line a save writes itself; the player's own comments stay. */
static const char ASSIGNMENT_HEADER[] =
    "# The Jukebox's assignments: the game's music<TAB>album<TAB>track file. Set in game.\n";

static const char *versus_mode_token(VersusMode m)
{
    return m == VERSUS_ROTATE ? "rotate" : m == VERSUS_SHUFFLE ? "shuffle" : "original";
}

static bool parse_versus_line(const char *line, VersusMode *out)
{
    if (strncmp(line, "@versus\t", 8u) != 0) return false;
    const char *val = line + 8;
    char buf[32];
    snprintf(buf, sizeof buf, "%s", val);
    buf[strcspn(buf, "\r\n")] = '\0';
    if (same_name(buf, "rotate")) *out = VERSUS_ROTATE;
    else if (same_name(buf, "shuffle")) *out = VERSUS_SHUFFLE;
    else *out = VERSUS_ORIGINAL;
    return true;
}

static const char *stage_mode_token(StageMode m) { return m == STAGE_RANDOM ? "random" : "original"; }

static bool parse_stage_line(const char *line, StageMode *out)
{
    if (strncmp(line, "@stages\t", 8u) != 0) return false;
    const char *val = line + 8;
    char buf[32];
    snprintf(buf, sizeof buf, "%s", val);
    buf[strcspn(buf, "\r\n")] = '\0';
    *out = same_name(buf, "random") ? STAGE_RANDOM : STAGE_ORIGINAL;
    return true;
}

/* A save rewrites the assignments it holds and keeps every line it does not:
   an album that is missing for now, a music entry this build does not list,
   a track the game's table has yet to name, or a player's own comment.
   Names.txt behaves the same. */
static void save_assignments(void)
{
    char path[PATH_SIZE], temporary[PATH_SIZE + 64];
    snprintf(path, sizeof path, "%s/assignments.txt", jukebox_root);
    Lines lines;
    lines_open(&lines, path);
    while (lines_next(&lines) && lines_keep(&lines)) {
        /* Only the header is the save's: every other '#' line is the player's. */
        if (strncmp(lines.text, ASSIGNMENT_HEADER, sizeof ASSIGNMENT_HEADER - 1u) == 0) { lines_drop(&lines); continue; }
        if (strncmp(lines.text, "@versus\t", 8u) == 0 || strncmp(lines.text, "@stages\t", 8u) == 0) {
            lines_drop(&lines);
            continue;
        }
        char *album = strchr(lines.text, '\t'), *track = album != NULL ? strchr(album + 1, '\t') : NULL;
        if (lines.text[0] == '#' || track == NULL) continue;
        *album++ = '\0';
        *track++ = '\0';
        track[strcspn(track, "\r\n")] = '\0';
        if (assignments_loaded) {
            const int i = find_target(lines.text);
            int a, t;
            /* An assignment this build places: the save writes that one again itself. */
            if (i >= 0 && (targets[i].album >= 0 || find_saved(album, track, &a, &t))) lines_drop(&lines);
        }
    }
    FILE *file = lines.intact ? recomp_atomic_open(path, temporary, sizeof temporary) : NULL;
    if (lines.intact && file == NULL) fprintf(stderr, "recomp jukebox: cannot write %s\n", path);
    if (file != NULL) {
        bool written = fprintf(file, "%s", ASSIGNMENT_HEADER) > 0;
        if (written && versus_mode != VERSUS_ORIGINAL)
            written = fprintf(file, "@versus\t%s\n", versus_mode_token(versus_mode)) > 0;
        if (written && stage_mode != STAGE_ORIGINAL)
            written = fprintf(file, "@stages\t%s\n", stage_mode_token(stage_mode)) > 0;
        for (unsigned i = 0u; written && assignments_loaded && i < target_count; ++i) {
            if (targets[i].album < 0) continue;
            written = fprintf(file, "%s\t%s\t%s\n", targets[i].file, albums[targets[i].album].tab,
                albums[targets[i].album].tracks[targets[i].track].file) > 0;
        }
        if (written && lines.kept_size > 0u) written = fwrite(lines.kept, 1u, lines.kept_size, file) == lines.kept_size;
        if (!recomp_atomic_commit(file, temporary, path, written))
            fprintf(stderr, "recomp jukebox: cannot save assignments; previous file kept\n");
    }
    lines_close(&lines);
}

static void load_assignments(bool include_slots)
{
    char path[PATH_SIZE];
    snprintf(path, sizeof path, "%s/assignments.txt", jukebox_root);
    Lines lines;
    lines_open(&lines, path);
    if (!lines.intact) {
        assignments_loaded = false;
        lines_close(&lines);
        return;
    }
    versus_mode = VERSUS_ORIGINAL;
    stage_mode = STAGE_ORIGINAL;
    while (lines_next(&lines)) {
        if (lines.text[0] == '#') continue;
        if (parse_versus_line(lines.text, &versus_mode)) continue;
        if (parse_stage_line(lines.text, &stage_mode)) continue;
        char *album = strchr(lines.text, '\t'), *track = album != NULL ? strchr(album + 1, '\t') : NULL;
        if (track == NULL) continue;
        *album++ = '\0';
        *track++ = '\0';
        track[strcspn(track, "\r\n")] = '\0';
        const int i = find_target(lines.text);
        if (i < 0) continue;
        int a, t;
        if (!find_saved(album, track, &a, &t)) {
            fprintf(stderr, "recomp jukebox: %s's track %s/%s is gone\n", targets[i].name, album, track);
            continue;
        }
        if (!include_slots && !host_assignment(&targets[i], (unsigned)a, (unsigned)t)) continue;
        targets[i].album = a;
        targets[i].track = t;
        if (apply(&targets[i]))
            fprintf(stderr, "recomp jukebox: %s plays %s / %s\n", targets[i].name, album, albums[a].tracks[t].name);
        else
            targets[i].album = targets[i].track = -1;
    }
    assignments_loaded = include_slots && lines.intact;
    if (include_slots && lines.intact) slots_stale = false;
    lines_close(&lines);
}

/* ---- The page -------------------------------------------------------------- */

static RecompJukeboxImport import_state;
static char import_line[160];  /* the importer's last line */
/* How the last import ended, shown on its row until the next one starts:
   it may end while the player is off the page. */
static char import_result[192];
static bool import_ok;

static struct {
    unsigned album, track, target;
    bool requested;
    char value[RECOMP_JUKEBOX_ROWS][96];
    char note[96];              /* the last action, on the help line */
} page;

uint64_t recomp_jukebox_prepare(const char *disc, const char *private_dir)
{
    const char *base = private_dir != NULL && *private_dir ? private_dir : "private";
    snprintf(disc_root, sizeof disc_root, "%s", disc != NULL ? disc : ".");
    /* The library sits beside mods\ in the game's folder, where players can
       find it; older builds kept it in private\jukebox. */
    char root[PATH_SIZE];
    snprintf(root, sizeof root, "%s", base);
    size_t cut = strlen(root);
    while (cut > 0u && (root[cut - 1u] == '/' || root[cut - 1u] == '\\')) root[--cut] = '\0';
    while (cut > 0u && root[cut - 1u] != '/' && root[cut - 1u] != '\\') --cut;
    if (cut > 0u) root[cut - 1u] = '\0';
    else snprintf(root, sizeof root, ".");
    snprintf(jukebox_root, sizeof jukebox_root, "%s/jukebox", root);
    char old_root[PATH_SIZE];
    snprintf(old_root, sizeof old_root, "%s/jukebox", base);
    struct stat info;
    if (stat(jukebox_root, &info) != 0 && stat(old_root, &info) == 0) {
        if (rename(old_root, jukebox_root) == 0) fprintf(stderr, "recomp jukebox: moved %s to %s\n", old_root, jukebox_root);
        else snprintf(jukebox_root, sizeof jukebox_root, "%s", old_root);
    }
    const char *custom_music = getenv("RECOMP_USER_MUSIC");
    if (custom_music != NULL && *custom_music != '\0')
        snprintf(user_music_root, sizeof user_music_root, "%s", custom_music);
    else
        snprintf(user_music_root, sizeof user_music_root, "%s/user_music", root);
    recomp_user_music_initialize(user_music_root);
    load_library();
    rebuild_versus_pool();
    uint64_t largest = 0u;
    for (unsigned a = 0u; a < album_count; ++a)
        for (unsigned t = 0u; t < albums[a].count; ++t) {
            const uint64_t size = track_size(&albums[a].tracks[t]);
            if (size > largest) largest = size;
        }
    return largest;
}

void recomp_jukebox_install(bool online)
{
    stop();
    versus_pending = false;
    cpu_opponent_pending = false;
    recomp_jukebox_toast_reset();
    installed_online = online_now = online;
    const unsigned album = page.album, track = page.track, target = page.target;
    memset(&page, 0, sizeof page);
    page.album = album;
    page.track = track;
    page.target = target;
    target_count = 0u;
    /* The music table's entries are the album's own tracks: what can replace them. */
    const Album *music = &albums[0];
    for (unsigned t = 0u; t < music->count && t < MAX_MUSIC_ENTRIES; ++t) {
        Target *target = &targets[target_count++];
        snprintf(target->file, sizeof target->file, "%s", music->tracks[t].file);
        snprintf(target->name, sizeof target->name, "%s", music->tracks[t].name);
        target->entry = recomp_mod_entry_index(BGM, target->file);
        target->twin = -1;
        for (unsigned e = (unsigned)target->entry + 1u; target->entry >= 0 && target->twin < 0; ++e) {
            const char *name = recomp_mod_entry_name(BGM, e);
            if (name == NULL) break;
            if (same_name(name, target->file)) target->twin = (int)e;
        }
        target->album = target->track = -1;
        target->default_track = (int)t;
        if (same_name(target->file, HITOMI_BGM_FILE) && target_count < MAX_TARGETS) {
            Target *christie = &targets[target_count++];
            snprintf(christie->file, sizeof christie->file, "%s", CHRISTIE_SLOT_ID);
            snprintf(christie->name, sizeof christie->name, "Christie");
            christie->entry = christie->twin = -1;
            christie->album = christie->track = -1;
            christie->default_track = -1;
        }
    }
    if (music->count > MAX_MUSIC_ENTRIES)
        fprintf(stderr, "recomp jukebox: only the first %d of %u music can be assigned\n",
            MAX_MUSIC_ENTRIES, music->count);
    recomp_mod_loader_enable_slots(!online);
    assignments_loaded = false;
    slots_stale = false;
    assigning = target_count > 0u && targets[0].entry >= 0;
    /* A toast names the assigned track as the game starts its entry. */
    recomp_mod_entry_start = assigning ? entry_start : NULL;
    if (!assigning) {
        fprintf(stderr, "recomp jukebox: bgm.afs has no slots; tracks cannot be assigned\n");
        load_assignments(false);
        return;
    }
    /* Online both games read the same music in guest memory. Host overrides
       still honour their saved settings with the slots off. */
    if (!online) load_assignments(true);
    else {
        for (unsigned i = 0u; i < target_count; ++i) assign_target(&targets[i], NULL);
        load_assignments(false);
    }
    if (online) assigning = false;
}

static bool assignment_file_readable(void)
{
    char path[PATH_SIZE];
    snprintf(path, sizeof path, "%s/assignments.txt", jukebox_root);
    Lines probe;
    lines_open(&probe, path);
    const bool readable = probe.intact;
    lines_close(&probe);
    return readable;
}

void recomp_jukebox_set_online(bool online)
{
    /* Logoff restores the slots unless the game opened the original archive
       at boot. The Online theme already plays over the original stream. */
    online_now = online;
    lock_library();
    last_start.entry = -1; /* the tracks change with it: the next start is a new one */
    unlock_library();
    if (online && !player.online_theme) stop();
    const bool slots_off = online || installed_online;
    assigning = !slots_off && target_count > 0u && targets[0].entry >= 0;
    if (assigning && slots_stale && assignment_file_readable()) {
        lock_library();
        for (unsigned i = 0u; i < target_count; ++i)
            targets[i].album = targets[i].track = -1;
        load_assignments(true);
        for (unsigned i = 0u; i < target_count; ++i)
            if (targets[i].album < 0 && targets[i].entry >= 0) assign_target(&targets[i], NULL);
        unlock_library();
    }
    recomp_mod_loader_enable_slots(!slots_off);
}

void recomp_jukebox_request_page(void) { page.requested = true; }

bool recomp_jukebox_take_request(void)
{
    const bool requested = page.requested;
    page.requested = false;
    return requested;
}

static void restore_slots(const bool *was_assigned)
{
    for (unsigned i = 0u; i < target_count; ++i)
        if (was_assigned[i] && targets[i].album < 0 && targets[i].entry >= 0)
            assign_target(&targets[i], NULL);
}

void recomp_jukebox_page_opened(void)
{
    stop(); /* Album indexes can change while the library is reloaded. */
    lock_library();
    load_library(); /* an album imported since shows */
    rebuild_versus_pool();
    bool was_assigned[sizeof targets / sizeof targets[0]];
    for (unsigned i = 0u; i < target_count; ++i) {
        was_assigned[i] = targets[i].album >= 0;
        targets[i].album = targets[i].track = -1;
    }
    if (assigning) {
        load_assignments(true);
        /* A target the file no longer names plays its own music again. */
        restore_slots(was_assigned);
    } else {
        slots_stale = true;
        load_assignments(false);
    }
    unlock_library();
    if (page.album >= album_count) page.album = 0u;
    if (page.track >= albums[page.album].count) page.track = 0u;
    if (page.target >= target_count) page.target = 0u;
    page.note[0] = '\0';
    fprintf(stderr, "recomp jukebox: page opened\n");
}

void recomp_jukebox_page_closed(void)
{
    stop();
    fprintf(stderr, "recomp jukebox: page closed\n");
}

unsigned recomp_jukebox_choices(unsigned row)
{
    switch (row) {
    case ROW_ALBUM: return album_count > 0u ? album_count : 1u;
    case ROW_TRACK: return albums[page.album].count > 0u ? albums[page.album].count : 1u;
    case ROW_MODE: return MODES;
    case ROW_TARGET: return target_count > 0u ? target_count : 1u;
    case ROW_VERSUS: return VERSUS_MODES;
    case ROW_STAGES: return STAGE_MODES;
    default: return 1u;
    }
}

unsigned recomp_jukebox_choice(unsigned row)
{
    switch (row) {
    case ROW_ALBUM: return page.album;
    case ROW_TRACK: return page.track;
    case ROW_MODE: return (unsigned)mode;
    case ROW_TARGET: return page.target;
    case ROW_VERSUS: return (unsigned)versus_mode;
    case ROW_STAGES: return (unsigned)stage_mode;
    default: return 0u;
    }
}

void recomp_jukebox_choose(unsigned row, unsigned choice)
{
    page.note[0] = '\0';
    if (choice >= recomp_jukebox_choices(row)) choice = 0u;
    switch (row) {
    case ROW_ALBUM:
        if (choice < album_count && choice != page.album) {
            page.album = choice;
            page.track = player.playing && player.album == choice ? player.track : 0u;
        }
        break;
    case ROW_TRACK: page.track = choice; break;
    case ROW_MODE: mode = (Mode)choice; break;
    case ROW_TARGET: page.target = choice; break;
    case ROW_VERSUS:
        if ((VersusMode)choice != versus_mode) {
            versus_mode = (VersusMode)choice;
            versus_pool.album_cursor = 0u;
            memset(versus_pool.track_cursor, 0, sizeof versus_pool.track_cursor);
            versus_pool.deck_count = versus_pool.deck_at = 0u;
            make_folder(jukebox_root);
            save_assignments();
            snprintf(page.note, sizeof page.note, "%s",
                versus_mode == VERSUS_ROTATE ? "Versus and Online rotate character themes across all imported games."
                : versus_mode == VERSUS_SHUFFLE ? "Versus and Online shuffle character themes from all imported games."
                : "Versus and Online use DOA2U's normal music order.");
        }
        break;
    case ROW_STAGES:
        if ((StageMode)choice != stage_mode) {
            stage_mode = (StageMode)choice;
            stage_pool.deck_count = stage_pool.deck_at = 0u;
            make_folder(jukebox_root);
            save_assignments();
            snprintf(page.note, sizeof page.note, "%s",
                stage_mode == STAGE_RANDOM ? "Every stage picks a random imported stage theme or user_music track."
                : "Stages use their normal or assigned music.");
        }
        break;
    default: break;
    }
}

void recomp_jukebox_confirm(unsigned row)
{
    const Album *album = &albums[page.album];
    switch (row) {
    case ROW_ALBUM:
    case ROW_TRACK:
        if (album->count == 0u) break;
        if (online_now) {
            snprintf(page.note, sizeof page.note, "Music is off while online.");
            break;
        }
        if (player.playing && player.album == page.album && player.track == page.track) stop();
        else play(page.album, page.track);
        break;
    case ROW_TARGET: {
        if (!assigning || album->count == 0u || page.target >= target_count) {
            snprintf(page.note, sizeof page.note, "Tracks cannot be assigned here.");
            break;
        }
        if (!assignments_loaded) {
            lock_library();
            load_assignments(true);
            unlock_library();
            if (!assignments_loaded) {
                snprintf(page.note, sizeof page.note, "Could not read assignments; try again.");
                break;
            }
        }
        Target *target = &targets[page.target];
        const int previous_album = target->album, previous_track = target->track;
        lock_library();
        target->album = (int)page.album;
        target->track = (int)page.track;
        const bool applied = apply(target);
        if (!applied) {
            /* A track that does not fit leaves the one that worked playing. */
            target->album = previous_album;
            target->track = previous_track;
            if (previous_album >= 0) apply(target);
        }
        unlock_library();
        if (applied) {
            save_assignments();
            snprintf(page.note, sizeof page.note, "%s's music is now %s: %s.", target->name, album->tab,
                album->tracks[page.track].name);
        } else {
            snprintf(page.note, sizeof page.note, "That track does not fit; restart the game to make room.");
        }
        break;
    }
    case ROW_IMPORT:
        if (!recomp_jukebox_import_available())
            snprintf(page.note, sizeof page.note, "Start the game from the launcher to import a disc here.");
        else if (recomp_jukebox_import_start(jukebox_root)) {
            import_result[0] = '\0';
            snprintf(page.note, sizeof page.note, "Choose your DOA3, DOA4, DOAX or DOA Dimensions disc image.");
        } else
            snprintf(page.note, sizeof page.note, "Wait for the import to finish.");
        break;
    case ROW_ASSIGNED:
        if (page.target < target_count && targets[page.target].album >= 0) {
            if (!assigning) {
                snprintf(page.note, sizeof page.note, "Tracks cannot be assigned here.");
                break;
            }
            if (!assignments_loaded) {
                lock_library();
                load_assignments(true);
                unlock_library();
                if (!assignments_loaded) {
                    snprintf(page.note, sizeof page.note, "Could not read assignments; try again.");
                    break;
                }
            }
            if (targets[page.target].album < 0) break;
            lock_library();
            targets[page.target].album = targets[page.target].track = -1;
            apply(&targets[page.target]);
            unlock_library();
            save_assignments();
            snprintf(page.note, sizeof page.note, "%s plays its own music again.", targets[page.target].name);
        }
        break;
    default: break;
    }
}

/* Long names are cut to fit the value column. */
static const char *fit(char *out, size_t size, const char *text)
{
    enum { MAX = 26 };
    if (size == 0u) return out;
    const char *end = text;
    unsigned count = 0u;
    while (*end != '\0' && count < MAX) { recomp_utf8_next(&end); ++count; }
    const bool shortened = *end != '\0' || (size_t)(end - text) >= size;
    end = text;
    count = 0u;
    const size_t room = shortened && size >= 4u ? size - 4u : size - 1u;
    while (*end != '\0' && count < (shortened ? MAX - 3u : MAX)) {
        const char *next = end;
        recomp_utf8_next(&next);
        if ((size_t)(next - text) > room) break;
        end = next;
        ++count;
    }
    const size_t bytes = (size_t)(end - text);
    memcpy(out, text, bytes);
    out[bytes] = '\0';
    if (shortened && size >= 4u) memcpy(out + bytes, "...", 4u);
    return out;
}

const char *recomp_jukebox_value(unsigned row)
{
    char *out = page.value[row < RECOMP_JUKEBOX_ROWS ? row : 0u];
    const size_t size = sizeof page.value[0];
    const Album *album = &albums[page.album];
    char text[160];
    switch (row) {
    case ROW_ALBUM: return fit(out, size, album->tab);
    case ROW_TRACK:
        if (album->count == 0u) return fit(out, size, album->missing);
        snprintf(text, sizeof text, "%s%s", player.playing && player.album == page.album && player.track == page.track ? "> " : "",
            album->tracks[page.track].name);
        return fit(out, size, text);
    case ROW_MODE: return fit(out, size, MODE_NAMES[mode]);
    case ROW_TARGET: return fit(out, size, page.target < target_count ? targets[page.target].name : "-");
    case ROW_ASSIGNED: {
        const Target *t = page.target < target_count ? &targets[page.target] : NULL;
        if (t == NULL || t->album < 0) return fit(out, size, "Original");
        snprintf(text, sizeof text, "%s: %s", albums[t->album].tab, albums[t->album].tracks[t->track].name);
        return fit(out, size, text);
    }
    case ROW_IMPORT:
        if (import_state == RECOMP_JUKEBOX_IMPORT_PICKING) return fit(out, size, "Choosing a disc...");
        if (import_state == RECOMP_JUKEBOX_IMPORT_RUNNING) return fit(out, size, import_line[0] ? import_line : "Importing...");
        if (import_result[0] != '\0') return fit(out, size, import_ok ? "Imported" : "Not imported");
        return fit(out, size, "Import Disc");
    case ROW_VERSUS: return fit(out, size, VERSUS_NAMES[versus_mode]);
    case ROW_STAGES: return fit(out, size, STAGE_NAMES[stage_mode]);
    default: return "";
    }
}

const char *recomp_jukebox_slot_name(unsigned slot)
{
    return slot < target_count ? targets[slot].name : NULL;
}

const char *recomp_jukebox_track_name(unsigned track)
{
    const Album *album = &albums[page.album];
    if (album->count == 0u) return track == 0u ? album->missing : NULL;
    return track < album->count ? album->tracks[track].name : NULL;
}

bool recomp_jukebox_slot_song(unsigned slot, unsigned *album, unsigned *track)
{
    if (slot < target_count && targets[slot].album >= 0) {
        *album = (unsigned)targets[slot].album;
        *track = (unsigned)targets[slot].track;
        return true;
    }
    if (slot < target_count && targets[slot].default_track >= 0) {
        *album = 0u;
        *track = (unsigned)targets[slot].default_track;
        return false;
    }
    if (slot < target_count && is_christie_target(&targets[slot]) && find_christie_theme(album, track))
        return false;
    *album = album_count;
    *track = slot;
    return false;
}

bool recomp_jukebox_previewing(unsigned track)
{
    return player.playing && player.album == page.album && player.track == track;
}

const char *recomp_jukebox_playing(void)
{
    static char text[160];
    if (!player.playing) return NULL;
    snprintf(text, sizeof text, "%s - %s", albums[player.album].tab, albums[player.album].tracks[player.track].name);
    return text;
}

const char *recomp_jukebox_album_name(unsigned album, unsigned *tracks)
{
    if (album >= album_count) return NULL;
    *tracks = albums[album].count;
    return albums[album].tab;
}

/* The output sample being heard: the clock's, never past what was sent. */
static uint64_t heard(void)
{
    const double played = (now_ms() - player.start_ms) * player.decoder.sample_rate / 1000.0;
    return played <= 0.0 ? 0u : played < (double)player.sent ? (uint64_t)played : player.sent;
}

bool recomp_jukebox_progress(unsigned *seconds, unsigned *length, unsigned *loops)
{
    if (!player.playing || (!player.user && player.data == NULL) || player.decoder.sample_rate == 0u) return false;
    const uint32_t rate = player.decoder.sample_rate;
    uint64_t sample = heard();
    unsigned completed = 0u;
    if (player.loop_end > 0 && player.loop_end > player.loop_start && sample >= (uint64_t)player.loop_end) {
        const uint64_t span = (uint64_t)(player.loop_end - player.loop_start);
        const uint64_t past = sample - (uint64_t)player.loop_end;
        completed = (unsigned)(1u + past / span);
        sample = (uint64_t)player.loop_start + past % span;
    }
    *seconds = (unsigned)(sample / rate);
    *length = (unsigned)((player.loop_end > 0 ? (uint64_t)player.loop_end : player.decoder.total_samples) / rate);
    *loops = completed;
    return true;
}

/* The level of each of `bands` tones, 60 Hz to 12 kHz, in the samples before
   `end` of a ring: 0 at -54 dB and below, 1 at -6 dB, with the 2 dB a band
   that music loses towards the top given back.
   shortcut: one Goertzel bin a band, not the band's whole energy; sum an
   FFT's bins if a meter must be measured against. */
static void band_levels(const int16_t *ring, uint64_t end, double rate, float *levels, unsigned bands)
{
    for (unsigned b = 0u; b < bands; ++b) {
        const double hz = 60.0 * pow(200.0, bands > 1u ? (double)b / (bands - 1u) : 0.0);
        const double coefficient = 2.0 * cos(2.0 * 3.14159265358979 * hz / rate);
        double s1 = 0.0, s2 = 0.0;
        for (uint64_t at = end - METER_SAMPLES; at < end; ++at) {
            const double s0 = ring[at % METER_RING] + coefficient * s1 - s2;
            s2 = s1;
            s1 = s0;
        }
        const double power = s1 * s1 + s2 * s2 - coefficient * s1 * s2;
        const double amplitude = sqrt(power > 0.0 ? power : 0.0) / (METER_SAMPLES / 2) / 32768.0;
        const double level = (20.0 * log10(amplitude + 1e-9) + 2.0 * b + 54.0) / 48.0;
        levels[b] = (float)(level < 0.0 ? 0.0 : level > 1.0 ? 1.0 : level);
    }
}

void recomp_jukebox_levels(float *levels, unsigned bands)
{
    if (bands > METER_BANDS) bands = METER_BANDS;
    const uint32_t rate = player.decoder.sample_rate;
    const uint64_t end = player.playing && (player.user || player.data != NULL) && rate > 0u ? heard() : 0u;
    if (end >= METER_SAMPLES) band_levels(meter_ring, end, rate, levels, bands);
    for (unsigned b = 0u; b < bands; ++b) {
        if (end < METER_SAMPLES) levels[b] = 0.0f;
        /* Each bar falls a little a frame, as a meter's does. */
        if (levels[b] < meter_held[b] - 0.05f) levels[b] = meter_held[b] - 0.05f;
        meter_held[b] = levels[b];
    }
}

const char *recomp_jukebox_slot_text(unsigned slot)
{
    static char text[160];
    if (slot >= target_count || targets[slot].album < 0) return NULL;
    snprintf(text, sizeof text, "%s - %s", albums[targets[slot].album].tab,
        albums[targets[slot].album].tracks[targets[slot].track].name);
    return text;
}

const char *recomp_jukebox_status(void)
{
    static char status[192];
    if (page.note[0] != '\0') return page.note;
    if (page.target >= target_count) return "";
    const char *song = recomp_jukebox_slot_text(page.target);
    snprintf(status, sizeof status, "%s: %s", targets[page.target].name, song != NULL ? song : "Default");
    return status;
}

/* An import ended: the albums are read again, the page stays on its album,
   and each assignment finds its track again by album and file (a new album
   can move the others). A new track too big for its slot is refused when
   assigned, until the next start. */
static void reload_albums(void)
{
    static struct { char tab[sizeof albums[0].tab], file[sizeof albums[0].tracks[0].file]; } kept[MAX_TARGETS];
    char tab[sizeof albums[0].tab];
    snprintf(tab, sizeof tab, "%s", albums[page.album].tab);
    for (unsigned i = 0u; i < target_count; ++i) {
        kept[i].tab[0] = kept[i].file[0] = '\0';
        if (targets[i].album < 0) continue;
        snprintf(kept[i].tab, sizeof kept[i].tab, "%s", albums[targets[i].album].tab);
        snprintf(kept[i].file, sizeof kept[i].file, "%s", albums[targets[i].album].tracks[targets[i].track].file);
    }
    stop();
    lock_library();
    load_library();
    rebuild_versus_pool();
    const int album = find_album(tab);
    page.album = album >= 0 ? (unsigned)album : 0u;
    if (page.track >= albums[page.album].count) page.track = 0u;
    for (unsigned i = 0u; i < target_count; ++i) {
        int a = -1, t = -1;
        if (kept[i].tab[0] != '\0' && !find_saved(kept[i].tab, kept[i].file, &a, &t)) a = t = -1;
        targets[i].album = a;
        targets[i].track = t;
        /* Online the slots are off; logoff gives them these again. */
        if (assigning && !apply(&targets[i])) targets[i].album = targets[i].track = -1;
    }
    unlock_library();
}

/* Once a frame, with no developer probes in the release path. */
void recomp_jukebox_pump(void)
{
    /* The page stays on the track it plays as Play All and Shuffle move on. */
    const bool shown = player.playing && player.album == page.album && player.track == page.track;
    feed();
    if (shown && player.playing && player.album == page.album) page.track = player.track;
    import_state = recomp_jukebox_import_poll(import_line, sizeof import_line);
    if (import_state != RECOMP_JUKEBOX_IMPORT_DONE && import_state != RECOMP_JUKEBOX_IMPORT_FAILED) return;
    import_ok = import_state == RECOMP_JUKEBOX_IMPORT_DONE;
    if (import_ok) reload_albums();
    snprintf(import_result, sizeof import_result, import_ok ? "Imported. %s" : "Not imported: %s", import_line);
    snprintf(page.note, sizeof page.note, "%s", import_result);
}

void recomp_jukebox_set_rollback_replaying(bool replaying)
{
    rollback_replaying = replaying;
}

void recomp_jukebox_shutdown(void)
{
    stop();
    recomp_user_music_shutdown();
}

/* Christie has no bgm.afs slot in DOA2U; match Hitomi and Bayman's CPU
   opponent behavior by using her imported DOA3 theme (jukebox/doa3/16.adx)
   when the player has imported DOA3's soundtrack. */
static bool find_christie_theme(unsigned *album_out, unsigned *track_out)
{
    const int doa3 = find_album("DOA3");
    if (doa3 < 0) return false;
    const int track = find_track((unsigned)doa3, "16.adx");
    if (track < 0) return false;
    *album_out = (unsigned)doa3;
    *track_out = (unsigned)track;
    return true;
}

void recomp_jukebox_versus_select_bgm(uint8_t bgm_id)
{
    if (rollback_replaying) return;
    versus_pending = true;
    versus_pending_bgm = bgm_id;
    cpu_opponent_pending = false;
}

void recomp_jukebox_cpu_opponent_select_bgm(uint8_t bgm_id, uint8_t character)
{
    if (rollback_replaying) return;
    if (character == 0xffu) {
        cpu_opponent_pending = false;
        return;
    }
    versus_pending = false;
    cpu_opponent_pending = character == CHRISTIE_CHARACTER;
    cpu_opponent_pending_bgm = bgm_id;
    cpu_opponent_char = character;
}

void recomp_jukebox_music_start(int32_t bgm_id, uint32_t dsb_handle)
{
    if (rollback_replaying) return;
    const bool is_versus = versus_pending && bgm_id >= 0 && (uint32_t)bgm_id == versus_pending_bgm;
    const bool is_cpu_christie = !is_versus && cpu_opponent_pending &&
        cpu_opponent_char == CHRISTIE_CHARACTER && bgm_id >= 0 && (uint32_t)bgm_id == cpu_opponent_pending_bgm;
    versus_pending = false;
    cpu_opponent_pending = false;
    const int target_index = target_for_bgm(bgm_id);
    if (is_versus && versus_mode != VERSUS_ORIGINAL) {
        unsigned album = 0u, track = 0u;
        if (dsb_handle == 0u || !pick_versus_track(&album, &track)) {
            if (player.versus) stop();
            return;
        }
        play_versus(album, track, dsb_handle);
        return;
    }
    if (dsb_handle == 0u) {
        if (player.versus) stop();
        return;
    }
    if (!is_versus && target_index >= 0 && stage_mode != STAGE_ORIGINAL &&
        is_doa2u_stage_file(targets[target_index].file)) {
        unsigned album = 0u, track = 0u;
        if (pick_stage_track(&album, &track)) {
            play_versus(album, track, dsb_handle);
            return;
        }
    }
    if (is_cpu_christie) {
        const int christie_target = find_target(CHRISTIE_SLOT_ID);
        if (christie_target >= 0 && targets[christie_target].album >= 0 && targets[christie_target].track >= 0) {
            const unsigned a = (unsigned)targets[christie_target].album;
            const unsigned t = (unsigned)targets[christie_target].track;
            if (a < album_count && t < albums[a].count && play_versus(a, t, dsb_handle))
                return;
        }
        unsigned album = 0u, track = 0u;
        if (find_christie_theme(&album, &track) && play_versus(album, track, dsb_handle))
            return;
    }
    if (target_index >= 0 && targets[target_index].album >= 0 && targets[target_index].track >= 0) {
        const unsigned a = (unsigned)targets[target_index].album;
        const unsigned t = (unsigned)targets[target_index].track;
        if (a < album_count && t < albums[a].count && host_assignment(&targets[target_index], a, t)) {
            play_versus(a, t, dsb_handle);
            player.online_theme = player.playing && bgm_id == ONLINE_THEME;
            return;
        }
    }
    if (player.versus) stop();
}
