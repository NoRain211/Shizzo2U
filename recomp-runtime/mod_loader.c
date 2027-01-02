/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#ifdef __APPLE__
#define _DARWIN_C_SOURCE /* _SC_NPROCESSORS_ONLN */
#endif
#include "mod_loader.h"
#include "adx_encoder.h"
#include "adx_decoder.h"
#include "atomic_file.h"
#include "big_xpr.h"
#include "costume_manifest.h"
#include "costume_pair.h"
#include "extra_costumes.h"
#include "host_spinlock.h"
#include "xbe_file.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <direct.h>
#else
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <strings.h>
#include <unistd.h>
#endif

enum { PATH_SIZE = 1024, AFS_ALIGN = 2048, NAME_RECORD = 48 };

/* ---- Host files ------------------------------------------------------------ */

typedef struct HostFile {
    char path[PATH_SIZE];
    uint64_t size;
#ifdef _WIN32
    HANDLE handle;
#else
    int fd;
#endif
} HostFile;

static bool host_open(HostFile *file, const char *path)
{
    snprintf(file->path, sizeof file->path, "%s", path);
#ifdef _WIN32
    file->handle = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    LARGE_INTEGER size;
    if (file->handle == INVALID_HANDLE_VALUE) return false;
    if (!GetFileSizeEx(file->handle, &size)) { CloseHandle(file->handle); return false; }
    file->size = (uint64_t)size.QuadPart;
#else
    file->fd = open(path, O_RDONLY);
    struct stat info;
    if (file->fd < 0) return false;
    if (fstat(file->fd, &info) != 0) { close(file->fd); return false; }
    file->size = (uint64_t)info.st_size;
#endif
    return true;
}

static void host_close(HostFile *file)
{
#ifdef _WIN32
    if (file->handle != NULL && file->handle != INVALID_HANDLE_VALUE) CloseHandle(file->handle);
    file->handle = INVALID_HANDLE_VALUE;
#else
    if (file->fd >= 0) close(file->fd);
    file->fd = -1;
#endif
}

/* Reads at an offset without moving a shared position: safe from the
   kernel's read worker and the game thread at once. */
static bool host_read(const HostFile *file, uint64_t offset, void *buffer, uint32_t length, uint32_t *read)
{
    *read = 0u;
    if (offset >= file->size) return true;
    if (length > file->size - offset) length = (uint32_t)(file->size - offset);
#ifdef _WIN32
    OVERLAPPED at = {0};
    DWORD got = 0;
    at.Offset = (DWORD)offset;
    at.OffsetHigh = (DWORD)(offset >> 32);
    if (!ReadFile(file->handle, buffer, length, &got, &at) && GetLastError() != ERROR_HANDLE_EOF) return false;
    *read = got;
#else
    uint8_t bounce[16384];
    while (*read < length) {
        uint32_t step = length - *read;
        if (step > (uint32_t)sizeof bounce) step = (uint32_t)sizeof bounce;
        const ssize_t got = pread(file->fd, bounce, step, (off_t)(offset + *read));
        if (got < 0 && errno == EINTR) continue;
        if (got < 0) return false;
        if (got == 0) break;
        /* Copy in user space so mprotect write-tracking faults instead of EFAULT. */
        memcpy((uint8_t *)buffer + *read, bounce, (size_t)got);
        *read += (uint32_t)got;
    }
#endif
    return true;
}

static uint8_t *read_whole(const char *path, size_t *size)
{
    FILE *file = fopen(path, "rb");
    if (file == NULL) return NULL;
    fseek(file, 0, SEEK_END);
    const long length = ftell(file);
    fseek(file, 0, SEEK_SET);
    uint8_t *data = length >= 0 ? malloc((size_t)length + 1u) : NULL;
    if (data != NULL && fread(data, 1u, (size_t)length, file) != (size_t)length) {
        free(data);
        data = NULL;
    }
    fclose(file);
    *size = data != NULL ? (size_t)length : 0u;
    return data;
}

static bool is_file(const char *path, uint64_t *size, long long *modified)
{
    struct stat info;
    if (stat(path, &info) != 0 || (info.st_mode & S_IFMT) != S_IFREG) return false;
    if (size != NULL) *size = (uint64_t)info.st_size;
    if (modified != NULL) *modified = (long long)info.st_mtime;
    return true;
}

static void make_directory(const char *path)
{
#ifdef _WIN32
    _mkdir(path);
#else
    mkdir(path, 0777);
#endif
}

static char *copy_string(const char *s)
{
    char *out = malloc(strlen(s) + 1u);
    if (out != NULL) strcpy(out, s);
    return out;
}

/* Case-folded comparison; with tie_break, falls back to byte order so names
   differing only in case still have one deterministic order on every host. */
static int compare_name_ci(const char *x, const char *y, bool tie_break)
{
    for (size_t i = 0u;; ++i) {
        const int cx = tolower((unsigned char)x[i]), cy = tolower((unsigned char)y[i]);
        if (cx != cy) return cx - cy;
        if (cx == 0) return tie_break ? strcmp(x, y) : 0;
    }
}

typedef struct Listed { char *name; bool directory; } Listed;
typedef struct Listing { Listed *entries; size_t count; bool failed; } Listing;

static void listed(Listing *list, const char *name, bool directory)
{
    char *copy = copy_string(name);
    Listed *grown = copy != NULL ? realloc(list->entries, (list->count + 1u) * sizeof *grown) : NULL;
    if (grown == NULL) { free(copy); list->failed = true; return; }
    list->entries = grown;
    list->entries[list->count++] = (Listed){copy, directory};
}

static int by_listed_name(const void *a, const void *b)
{
    return compare_name_ci(((const Listed *)a)->name, ((const Listed *)b)->name, true);
}

/* Calls back for each entry of a directory: its name and whether it is one.
   By name, not the file system's order (NTFS, APFS and ext4 differ), so the
   mods' last-wins choices and their digest are the same on every host.
   Returns false if memory ran out while buffering entries. */
typedef void (*ListEntry)(void *context, const char *name, bool directory);
static bool list_directory(const char *path, ListEntry each, void *context)
{
    Listing list = {0};
#ifdef _WIN32
    char pattern[PATH_SIZE];
    WIN32_FIND_DATAA data;
    snprintf(pattern, sizeof pattern, "%s\\*", path);
    HANDLE find = FindFirstFileA(pattern, &data);
    if (find == INVALID_HANDLE_VALUE) return true;
    do {
        if (strcmp(data.cFileName, ".") == 0 || strcmp(data.cFileName, "..") == 0) continue;
        listed(&list, data.cFileName, (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0);
    } while (FindNextFileA(find, &data));
    FindClose(find);
#else
    DIR *dir = opendir(path);
    if (dir == NULL) return true;
    for (struct dirent *entry; (entry = readdir(dir)) != NULL;) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) continue;
        char full[PATH_SIZE];
        struct stat info;
        snprintf(full, sizeof full, "%s/%s", path, entry->d_name);
        listed(&list, entry->d_name, stat(full, &info) == 0 && (info.st_mode & S_IFMT) == S_IFDIR);
    }
    closedir(dir);
#endif
    if (list.failed) fprintf(stderr, "recomp mods: out of memory listing %s\n", path);
    if (!list.failed && list.count > 1u) qsort(list.entries, list.count, sizeof *list.entries, by_listed_name);
    for (size_t i = 0u; i < list.count; ++i) {
        if (!list.failed) each(context, list.entries[i].name, list.entries[i].directory);
        free(list.entries[i].name);
    }
    free(list.entries);
    return !list.failed;
}

/* ---- Small helpers ---------------------------------------------------------- */

static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static void put_le32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static uint64_t align_up(uint64_t v) { return (v + AFS_ALIGN - 1u) & ~(uint64_t)(AFS_ALIGN - 1u); }

static void lower(char *s)
{
    for (; *s != '\0'; ++s) *s = (char)tolower((unsigned char)*s);
}

static bool ends_with(const char *s, const char *tail)
{
    const size_t a = strlen(s), b = strlen(tail);
    return a >= b && strcmp(s + a - b, tail) == 0;
}

static uint64_t fnv(uint64_t hash, const void *data, size_t size)
{
    const uint8_t *p = data;
    for (size_t i = 0u; i < size; ++i) hash = (hash ^ p[i]) * 0x100000001b3ull;
    return hash;
}

static void join(char *out, size_t size, const char *a, const char *b)
{
#ifdef _WIN32
    snprintf(out, size, "%s\\%s", a, b);
#else
    snprintf(out, size, "%s/%s", a, b);
#endif
}

/* ---- State ---------------------------------------------------------------- */

typedef enum PieceKind { PIECE_BASE, PIECE_BYTES, PIECE_FILE, PIECE_ZERO, PIECE_SLOT } PieceKind;

/* What an entry slot plays: part of a file, or of the archive itself (file NULL). */
struct RecompModSource {
    const HostFile *file;
    uint64_t offset, size;
};

/* An entry in a reserved archive: a fixed span the TOC gives in full, whose
   source can change while the game runs. A change waits for the next read
   of the slot's first byte (a track starting), so a playing track is never
   cut into another. */
typedef struct Slot {
    const RecompModSource *original;
    const RecompModSource *volatile wanted;   /* what plays from the next start */
    const RecompModSource *volatile playing;
} Slot;

typedef struct Piece {
    uint64_t start, length;   /* in the overlay */
    PieceKind kind;
    uint64_t source;          /* offset in the base or the file */
    const uint8_t *bytes;
    const HostFile *file;
} Piece;  /* PIECE_SLOT: source is the entry's index */

struct RecompModOverlay {
    char key[PATH_SIZE];
    uint64_t base_size, size;
    Piece *pieces;
    unsigned count;
    uint8_t *header, *names;
    Slot *slots;             /* per entry, for a reserved archive; else NULL */
    uint32_t entries;
    unsigned replaced;       /* entries a mod replaces */
    RecompModOverlay *online; /* a reserved archive mods change, without its slots; else NULL */
};

typedef struct Change {     /* one file a mod gives */
    char key[PATH_SIZE];    /* the whole file's key, or the archive's */
    char entry[256];        /* the archive entry's name or index; "" for a whole file */
    char path[PATH_SIZE];   /* the mod's file */
    unsigned mod_index;     /* index into the ordered mod list */
} Change;

static Change *changes;
static unsigned change_count, change_capacity;
static HostFile **files;
static unsigned file_count;
static RecompModOverlay **overlays;
static unsigned overlay_count;
static struct { char key[PATH_SIZE]; char path[PATH_SIZE]; unsigned mod_index; uint64_t hash; } *replacements;
static unsigned replacement_count;
/* A mod file served as its header alone, with its sizes. Its place in the
   registry is the identity a loaded model keeps in its rollback state. */
typedef struct BigXpr { const char *path; uint32_t total, header; } BigXpr;
static BigXpr *big_xprs;
static unsigned big_xpr_count;
/* The mods' materials/ folders, in load order; texture_pack.cpp indexes them. */
static char **material_folders;
static unsigned material_folder_count;
/* The mod file whose first bytes the game last read into each guest buffer.
   Its load names the file only by those header bytes, and two recolors of one
   model can share them, so the read that filled the buffer says which file. */
enum { READ_NOTES = 8 };
typedef struct ReadNotes {
    struct { uint32_t address; int xpr; } entries[READ_NOTES];
    uint32_t next;
} ReadNotes;
static ReadNotes read_notes;
static unsigned mods_on;
static uint64_t digest;
static char cache_root[PATH_SIZE];
static struct { char key[PATH_SIZE]; uint64_t slot; } reserved[4];
static unsigned reserved_count;
static bool slots_enabled = true; /* guarded by slot_lock; read on the read worker too */
static RecompHostSpinlock slot_lock = RECOMP_HOST_SPINLOCK_INIT;
static RecompModSource **sources;
static unsigned source_count;
const RecompModSource *(*recomp_mod_entry_start)(const char *key, unsigned index, const RecompModSource *wanted);

static uint64_t reserved_slot(const char *key)
{
    for (unsigned i = 0u; i < reserved_count; ++i)
        if (strcmp(reserved[i].key, key) == 0) return reserved[i].slot;
    return 0u;
}

static RecompModSource *new_source(const HostFile *file, uint64_t offset, uint64_t size)
{
    RecompModSource *source = calloc(1u, sizeof *source);
    RecompModSource **grown = source != NULL ? realloc(sources, (source_count + 1u) * sizeof *grown) : NULL;
    if (grown == NULL) { free(source); return NULL; }
    sources = grown;
    *source = (RecompModSource){file, offset, size};
    sources[source_count++] = source;
    return source;
}

static void add_change(const char *key, const char *entry, const char *path, unsigned mod_index)
{
    if (change_count == change_capacity) {
        const unsigned capacity = change_capacity == 0u ? 64u : change_capacity * 2u;
        Change *grown = realloc(changes, capacity * sizeof *grown);
        if (grown == NULL) return;
        changes = grown;
        change_capacity = capacity;
    }
    Change *c = &changes[change_count++];
    snprintf(c->key, sizeof c->key, "%s", key);
    snprintf(c->entry, sizeof c->entry, "%s", entry);
    snprintf(c->path, sizeof c->path, "%s", path);
    c->mod_index = mod_index;
}

static const HostFile *open_file(const char *path)
{
    HostFile *file = calloc(1u, sizeof *file);
    HostFile **grown = realloc(files, (file_count + 1u) * sizeof *grown);
    if (file == NULL || grown == NULL) { free(file); if (grown != NULL) files = grown; return NULL; }
    files = grown;
    if (!host_open(file, path)) { free(file); return NULL; }
    files[file_count++] = file;
    return file;
}

/* ---- Reading the mods --------------------------------------------------------- */

typedef struct Walk {
    const char *disc_root;
    unsigned mod_index;
    bool *failed;
    char folder[PATH_SIZE];   /* host path of the folder being walked */
    char relative[PATH_SIZE]; /* its key */
    const RecompCostumeClaims *hidden; /* costumes left out below costumes/, or NULL */
} Walk;

/* A fighter model larger than the game's 2 MiB load slot is served as its
   header alone, which holds everything but the vertices and textures;
   big_xpr.c gives the game those when it opens the file. */
static bool big_xpr_header(const HostFile *file, uint32_t *header_size)
{
    uint8_t head[12];
    uint32_t got;
    if (file->size <= RECOMP_BIG_XPR_SLOT_BYTES || file->size > UINT32_MAX ||
        !host_read(file, 0u, head, sizeof head, &got) || got != sizeof head ||
        memcmp(head, "XPR0", 4u) != 0 || le32(head + 4) != file->size) return false;
    *header_size = le32(head + 8);
    return *header_size >= 20u && *header_size <= RECOMP_BIG_XPR_SLOT_BYTES;
}

/* Registers an oversized model's file and returns false only if the registry
   has no room for it: a file left unregistered but served as its header alone
   would fail to load. */
static bool add_big_xpr(const char *path, uint32_t total, uint32_t header)
{
    for (unsigned i = 0u; i < big_xpr_count; ++i)
        if (strcmp(big_xprs[i].path, path) == 0) return true;
    void *grown = realloc(big_xprs, (big_xpr_count + 1u) * sizeof *big_xprs);
    if (grown == NULL) return false;
    big_xprs = grown;
    big_xprs[big_xpr_count].path = path;
    big_xprs[big_xpr_count].total = total;
    big_xprs[big_xpr_count].header = header;
    ++big_xpr_count;
    return true;
}

/* A guest address without its cached alias, so 0x80xxxxxx and 0x00xxxxxx
   name one buffer. */
static uint32_t buffer_of(uint32_t address) { return address & 0x1fffffffu; }

/* The registry entry for a path, or -1. */
static int big_xpr_index(const char *path)
{
    for (unsigned i = 0u; path != NULL && i < big_xpr_count; ++i)
        if (strcmp(big_xprs[i].path, path) == 0) return (int)i;
    return -1;
}

/* The name a folder stores for one of a key's parts: that name if it is
   there, else the one that differs only in case, as the kernel finds guest
   paths on a case-sensitive host. */
#ifndef _WIN32
static bool child_name(const char *folder, const char *name, char *out, size_t out_size)
{
    DIR *dir = opendir(folder);
    if (dir == NULL) return false;
    char found[256] = {0};
    bool any = false;
    for (struct dirent *entry; (entry = readdir(dir)) != NULL; ) {
        if (strcasecmp(entry->d_name, name) != 0) continue;
        const bool exact = strcmp(entry->d_name, name) == 0;
        /* Several case variants: the lowest by byte order, whatever readdir's order. */
        if (exact || !any || strcmp(entry->d_name, found) < 0) snprintf(found, sizeof found, "%s", entry->d_name);
        any = true;
        if (exact) break;
    }
    closedir(dir);
    if (any) snprintf(out, out_size, "%s", found);
    return any;
}
#endif

/* The host path a key names under the disc root, in the case the disc stores
   it: keys are lower case, while POSIX hosts are case-sensitive. */
static bool disc_path(const char *disc_root, const char *key, char *out, size_t out_size)
{
#ifdef _WIN32
    join(out, out_size, disc_root, key);
    for (char *p = out; *p != '\0'; ++p) if (*p == '/') *p = '\\';
    return true;
#else
    snprintf(out, out_size, "%s", disc_root);
    for (const char *at = key; *at != '\0'; ) {
        const char *slash = strchr(at, '/');
        const size_t length = slash != NULL ? (size_t)(slash - at) : strlen(at);
        char name[256], stored[256], next[PATH_SIZE];
        if (length == 0u || length >= sizeof name) return false;
        memcpy(name, at, length);
        name[length] = '\0';
        if (!child_name(out, name, stored, sizeof stored)) return false;
        join(next, sizeof next, out, stored);
        snprintf(out, out_size, "%s", next);
        at = slash != NULL ? slash + 1 : at + length;
    }
    return true;
#endif
}

static bool disc_has_file(const char *disc_root, const char *key)
{
    char path[PATH_SIZE];
    return disc_path(disc_root, key, path, sizeof path) && is_file(path, NULL, NULL);
}

/* The launchers' Added Costumes: Off (RECOMP_ADDED_COSTUMES=0) leaves out the costumes an
   importer owns, not the player's own, even beside them. */
static bool added_costumes_off(void)
{
    const char *setting = getenv("RECOMP_ADDED_COSTUMES");
    return setting != NULL && strcmp(setting, "0") == 0;
}

/* Only costumes/<cc>/<stem>.<ext> is a costume file. */
static bool hidden_costume(const Walk *w, const char *key)
{
    if (w->hidden == NULL) return false;
    char stem[PATH_SIZE];
    snprintf(stem, sizeof stem, "%s", key);
    char *file = strchr(stem + strlen("costumes/"), '/');
    char *extension = file != NULL && strchr(file + 1, '/') == NULL ? strrchr(file, '.') : NULL;
    if (extension == NULL) return false;
    *extension = '\0';
    return recomp_costume_claims_has(w->hidden, stem);
}

static void walk_entry(void *context, const char *name, bool directory);

static void walk(Walk *w)
{
    if (!list_directory(w->folder, walk_entry, w) && w->failed != NULL) *w->failed = true;
}

static void walk_entry(void *context, const char *name, bool directory)
{
    Walk *w = context;
    char lower_name[256];
    snprintf(lower_name, sizeof lower_name, "%s", name);
    lower(lower_name);
    /* Finder, macOS zips and Explorer leave these in folders; they are no part of a mod. */
    if (strcmp(lower_name, ".ds_store") == 0 || strncmp(lower_name, "._", 2u) == 0 ||
        strcmp(lower_name, "desktop.ini") == 0 || strcmp(lower_name, "thumbs.db") == 0 ||
        strcmp(lower_name, "__macosx") == 0)
        return;
    if (w->relative[0] == '\0' && (strcmp(lower_name, "mod.ini") == 0 || strncmp(lower_name, "readme", 6u) == 0))
        return;
    char key[PATH_SIZE], path[PATH_SIZE];
    join(path, sizeof path, w->folder, name);
    /* Material maps are the presenter's, not the disc's: no file to serve, nor part of the digest. */
    if (w->relative[0] == '\0' && directory && strcmp(lower_name, "materials") == 0) {
        char *copy = copy_string(path);
        char **grown = copy != NULL ? realloc(material_folders, (material_folder_count + 1u) * sizeof *grown) : NULL;
        if (grown == NULL) {
            free(copy);
            if (w->failed != NULL) *w->failed = true;
            return;
        }
        material_folders = grown;
        material_folders[material_folder_count++] = copy;
        return;
    }
    if (w->relative[0] == '\0') snprintf(key, sizeof key, "%s", lower_name);
    else snprintf(key, sizeof key, "%s/%s", w->relative, lower_name);
    if (directory) {
        /* A folder named after one of the disc's archives holds its entries. */
        if (ends_with(lower_name, ".afs") && disc_has_file(w->disc_root, key)) {
            Walk inner = *w;
            snprintf(inner.folder, sizeof inner.folder, "%s", path);
            snprintf(inner.relative, sizeof inner.relative, "%s", key);
            if (!list_directory(path, walk_entry, &inner) && w->failed != NULL) *w->failed = true;
            return;
        }
        Walk inner = *w;
        snprintf(inner.folder, sizeof inner.folder, "%s", path);
        snprintf(inner.relative, sizeof inner.relative, "%s", key);
        if (strcmp(key, "costumes") == 0 && added_costumes_off()) {
            RecompCostumeClaims claims;
            if (!recomp_costume_claims_load(path, &claims) && w->failed != NULL) *w->failed = true;
            inner.hidden = &claims;
            walk(&inner);
            recomp_costume_claims_free(&claims);
            return;
        }
        walk(&inner);
        return;
    }
    if (w->relative[0] != '\0' && ends_with(w->relative, ".afs") && disc_has_file(w->disc_root, w->relative)) {
        add_change(w->relative, lower_name, path, w->mod_index);
        return;
    }
    if (!hidden_costume(w, key)) add_change(key, "", path, w->mod_index);
}

typedef struct ModList { char **names; unsigned count; bool failed; } ModList;

static void add_mod(void *context, const char *name, bool directory)
{
    ModList *list = context;
    if (!directory || name[0] == '.' || name[0] == '_') return;
    char *copy = copy_string(name);
    char **grown = copy != NULL ? realloc(list->names, (list->count + 1u) * sizeof *grown) : NULL;
    if (grown == NULL) {
        free(copy);
        list->failed = true;
        return;
    }
    list->names = grown;
    list->names[list->count++] = copy;
}

/* order.txt's folders first, in its order, then the rest by name
   (list_directory already delivered them in compare_name_ci order). */
static void order_mods(const char *mods_root, ModList *list)
{
    char path[PATH_SIZE];
    join(path, sizeof path, mods_root, "order.txt");
    FILE *file = fopen(path, "r");
    if (file == NULL) return;
    unsigned placed = 0u;
    char line[512];
    while (fgets(line, sizeof line, file) != NULL) {
        line[strcspn(line, "\r\n")] = '\0';
        for (unsigned i = placed; i < list->count; ++i) {
            if (compare_name_ci(list->names[i], line, false) != 0) continue;
            char *name = list->names[i];
            memmove(list->names + placed + 1u, list->names + placed, (i - placed) * sizeof *list->names);
            list->names[placed++] = name;
            break;
        }
    }
    fclose(file);
}

/* ---- WAV entries ------------------------------------------------------------------ */

/* The ADX of a WAV, encoded once into mods/.cache under a name that changes
   with the WAV; "" when it cannot be read. */
static void converted(const char *wav, bool loop_whole, char *out, size_t out_size)
{
    uint64_t size = 0u;
    long long modified = 0;
    out[0] = '\0';
    if (!is_file(wav, &size, &modified)) return;
    uint64_t hash = fnv(0xcbf29ce484222325ull, wav, strlen(wav));
    hash = fnv(hash, &size, sizeof size);
    hash = fnv(hash, &modified, sizeof modified);
    hash = fnv(hash, &loop_whole, sizeof loop_whole);
    char name[64];
    snprintf(name, sizeof name, "%016llx.adx", (unsigned long long)hash);
    make_directory(cache_root);
    join(out, out_size, cache_root, name);
    HostFile cached;
    if (host_open(&cached, out)) {
        uint8_t header[4096];
        uint32_t got = 0u;
        RecompAdxDecoder decoder;
        const bool read = host_read(&cached, 0u, header, sizeof header, &got);
        const uint32_t start = read ? recomp_adx_open(&decoder, header, got) : 0u;
        const uint64_t frames = start != 0u ? ((uint64_t)decoder.total_samples + 31u) / 32u : 0u;
        const bool complete = start != 0u && frames > 0u &&
            start + frames * 18u * decoder.channels <= cached.size;
        host_close(&cached);
        if (complete) return;
    }
    size_t bytes;
    uint8_t *data = read_whole(wav, &bytes);
    uint32_t frames, channels, rate;
    int64_t loop_start, loop_end;
    int16_t *pcm = data != NULL ? recomp_wav_read(data, bytes, &frames, &channels, &rate, &loop_start, &loop_end) : NULL;
    free(data);
    if (pcm == NULL) {
        fprintf(stderr, "recomp mods: %s is not a PCM WAV; skipped\n", wav);
        out[0] = '\0';
        return;
    }
    if (loop_start < 0 && loop_whole) { loop_start = 0; loop_end = frames; }
    size_t adx_size = 0u;
    uint8_t *adx = recomp_adx_encode(pcm, frames, channels, rate, loop_start, loop_end, &adx_size);
    free(pcm);
    char temporary[PATH_SIZE + 64];
    FILE *file = adx != NULL ? recomp_atomic_open(out, temporary, sizeof temporary) : NULL;
    const bool written = file != NULL && fwrite(adx, 1u, adx_size, file) == adx_size;
    const bool committed = file != NULL && recomp_atomic_commit(file, temporary, out, written);
    free(adx);
    if (!committed) {
        out[0] = '\0';
        return;
    }
    fprintf(stderr, "recomp mods: encoded %s as ADX (%u Hz, %u ch%s)\n", wav, (unsigned)rate, (unsigned)channels,
        loop_start >= 0 ? ", looping" : "");
}

/* ---- Archives ----------------------------------------------------------------- */

/* The entry a mod file names: an index (10, 10.adx, 10_title.wav) or the
   entry's full name. A name without an extension names the entries of that
   name with any extension; a .wav names only an .adx entry of that name.
   Entries can share a name (a.xpr and a.cat). */
static bool names_entry(const char *token, unsigned index, const char *entry_name)
{
    char *end;
    const unsigned long n = strtoul(token, &end, 10);
    if (end != token && (*end == '\0' || *end == '.' || *end == '_')) return n == index;
    if (entry_name == NULL || entry_name[0] == '\0') return false;
    char a[256], b[256];
    snprintf(a, sizeof a, "%s", token);
    snprintf(b, sizeof b, "%s", entry_name);
    lower(b);
    char *dot = strrchr(a, '.');
    if (dot != NULL && strcmp(dot, ".wav") != 0) return strcmp(a, b) == 0;
    const bool wav = dot != NULL;
    if (dot != NULL) *dot = '\0';
    dot = strrchr(b, '.');
    if (wav && (dot == NULL || strcmp(dot, ".adx") != 0)) return false;
    if (dot != NULL) *dot = '\0';
    return strcmp(a, b) == 0;
}

static bool add_piece(RecompModOverlay *o, uint64_t length, PieceKind kind, uint64_t source, const uint8_t *bytes,
    const HostFile *file)
{
    if (length == 0u) return true;
    Piece *grown = realloc(o->pieces, (o->count + 1u) * sizeof *grown);
    if (grown == NULL) return false;
    o->pieces = grown;
    o->pieces[o->count++] = (Piece){o->size, length, kind, source, bytes, file};
    o->size += length;
    return true;
}

typedef struct Entry { uint32_t offset, size, index; } Entry;
static int by_offset(const void *a, const void *b)
{
    const Entry *x = a, *y = b;
    return x->offset < y->offset ? -1 : x->offset > y->offset ? 1 : (int)x->index - (int)y->index;
}

static void free_overlay(RecompModOverlay *o)
{
    if (o == NULL) return;
    free_overlay(o->online);
    free(o->pieces);
    free(o->header);
    free(o->names);
    free(o->slots);
    free(o);
}

typedef struct Chosen { const HostFile *file; unsigned mod_index; } Chosen;

typedef struct ArchiveSpec {
    const char *key;
    uint64_t base_size;
    const uint8_t *head;
    uint32_t count;
    const Entry *entries;
    const Chosen *chosen;
    unsigned replaced;
    const uint8_t *names;
    uint32_t names_size;
    uint32_t data_start;
} ArchiveSpec;

/* Builds one overlay layout from already-parsed entries and resolved mod files.
   slot_size != 0 reserves uniform Jukebox slots; slot_size == 0 builds the compact
   modded layout served online and hashed into the netplay digest. */
static RecompModOverlay *layout_archive(const ArchiveSpec *s, uint64_t slot_size)
{
    RecompModOverlay *o = calloc(1u, sizeof *o);
    if (o == NULL) return NULL;
    snprintf(o->key, sizeof o->key, "%s", s->key);
    o->base_size = s->base_size;
    o->replaced = s->replaced;
    if (s->names != NULL) {
        o->names = malloc(s->names_size);
        if (o->names == NULL) goto fail;
        memcpy(o->names, s->names, s->names_size);
    }
    if (slot_size != 0u) {
        o->slots = calloc(s->count, sizeof *o->slots);
        if (o->slots == NULL) goto fail;
        o->entries = s->count;
    }
    o->header = calloc(1u, s->data_start);
    if (o->header == NULL) goto fail;
    memcpy(o->header, s->head, 8u);
    if (!add_piece(o, s->data_start, PIECE_BYTES, 0u, o->header, NULL)) goto fail;
    for (uint32_t k = 0u; k < s->count; ++k) {
        const Entry *e = &s->entries[k];
        const HostFile *file = s->chosen[e->index].file;
        uint64_t size = file != NULL ? file->size : e->size;
        uint32_t header_size;
        if (file != NULL && o->slots == NULL && big_xpr_header(file, &header_size)) {
            /* Only a registered file may be shortened: the game would read its
               header and find no data section to load. */
            if (!add_big_xpr(file->path, (uint32_t)file->size, header_size)) goto fail;
            size = header_size;
        }
        if (e->size == 0u && file == NULL) { /* an empty slot keeps its zero offset */
            put_le32(o->header + 8u + 8u * e->index, e->offset);
            continue;
        }
        bool ok;
        if (o->slots != NULL) {
            /* A reserved archive gives every entry the same room, so any track fits any entry. */
            const RecompModSource *original = file != NULL ? new_source(file, 0u, file->size)
                                                           : new_source(NULL, e->offset, e->size);
            if (original == NULL) goto fail;
            o->slots[e->index] = (Slot){original, original, original};
            if (size < slot_size) size = slot_size;
            size = align_up(size);
            ok = add_piece(o, size, PIECE_SLOT, e->index, NULL, NULL);
        } else {
            ok = file != NULL ? add_piece(o, size, PIECE_FILE, 0u, NULL, file)
                              : add_piece(o, size, PIECE_BASE, e->offset, NULL, NULL);
        }
        put_le32(o->header + 8u + 8u * e->index, (uint32_t)(o->size - size));
        put_le32(o->header + 12u + 8u * e->index, (uint32_t)size);
        if (o->names != NULL) put_le32(o->names + (size_t)e->index * NAME_RECORD + 44u, (uint32_t)size);
        if (!ok || !add_piece(o, align_up(o->size) - o->size, PIECE_ZERO, 0u, NULL, NULL)) goto fail;
    }
    if (o->names != NULL) {
        put_le32(o->header + 8u + 8u * s->count, (uint32_t)o->size);
        put_le32(o->header + 12u + 8u * s->count, s->names_size);
        if (!add_piece(o, s->names_size, PIECE_BYTES, 0u, o->names, NULL) ||
            !add_piece(o, align_up(o->size) - o->size, PIECE_ZERO, 0u, NULL, NULL))
            goto fail;
    }
    if (o->size > 0xffffffffull) {
        fprintf(stderr, "recomp mods: %s would pass 4 GB; left as it is\n", s->key);
        goto fail;
    }
    return o;
fail:
    free_overlay(o);
    return NULL;
}

static void add_archive(const char *disc_root, const char *key, bool *mod_applied)
{
    char path[PATH_SIZE];
    if (!disc_path(disc_root, key, path, sizeof path)) return;
    HostFile base;
    if (!host_open(&base, path)) return;
    uint8_t head[8];
    uint32_t got;
    Entry *entries = NULL;
    uint8_t *table = NULL, *names = NULL;
    Chosen *chosen = NULL;
    RecompModOverlay *o = NULL;
    if (!host_read(&base, 0u, head, 8u, &got) || got != 8u || memcmp(head, "AFS", 3u) != 0) goto done;
    const uint32_t count = le32(head + 4);
    if (count == 0u || count > 0x100000u) goto done;
    const uint32_t table_size = 8u * (count + 1u);
    table = malloc(table_size);
    if (table == NULL || !host_read(&base, 8u, table, table_size, &got) || got != table_size) goto done;
    const uint32_t names_offset = le32(table + 8u * count), names_size = le32(table + 8u * count + 4u);
    const bool named = names_offset != 0u && names_size >= count * NAME_RECORD &&
        (uint64_t)names_offset + names_size <= base.size;

    entries = calloc(count, sizeof *entries);
    chosen = calloc(count, sizeof *chosen);
    if (entries == NULL || chosen == NULL) goto done;
    if (named) {
        names = malloc(names_size);
        if (names == NULL || !host_read(&base, names_offset, names, names_size, &got) || got != names_size) goto done;
    }

    uint32_t data_start = UINT32_MAX;
    for (uint32_t i = 0u; i < count; ++i) {
        entries[i] = (Entry){le32(table + 8u * i), le32(table + 8u * i + 4u), i};
        if (entries[i].size != 0u && entries[i].offset < data_start) data_start = entries[i].offset;
    }
    if (data_start == UINT32_MAX || data_start < 8u + table_size) data_start = (uint32_t)align_up(8u + table_size);
    if (data_start > base.size) goto done; /* a damaged table, not a 4 GiB header */

    /* Resolve every mod file once, opening each host file once (last mod wins). */
    unsigned replaced = 0u;
    for (unsigned c = 0u; c < change_count; ++c) {
        if (changes[c].entry[0] == '\0' || strcmp(changes[c].key, key) != 0) continue;
        bool found = false;
        for (uint32_t i = 0u; i < count; ++i) {
            char name[33] = {0};
            if (named) memcpy(name, names + (size_t)i * NAME_RECORD, 32u);
            if (!names_entry(changes[c].entry, i, named ? name : NULL)) continue;
            found = true;
            const char *source = changes[c].path;
            char adx[PATH_SIZE], lower_path[PATH_SIZE];
            snprintf(lower_path, sizeof lower_path, "%s", source);
            lower(lower_path);
            if (ends_with(lower_path, ".wav")) {
                /* Loop the whole track where the original looped. */
                uint8_t original[0x1c] = {0};
                bool looped = false;
                if (host_read(&base, entries[i].offset, original, sizeof original, &got) && got == sizeof original)
                    looped = original[0] == 0x80u && original[0x12] == 3u && le32(original + 0x18) != 0u;
                converted(source, looped, adx, sizeof adx);
                if (adx[0] == '\0') break;
                source = adx;
            }
            const HostFile *file = open_file(source);
            if (file == NULL) {
                fprintf(stderr, "recomp mods: cannot read %s; skipped\n", changes[c].path);
                break;
            }
            if (chosen[i].file == NULL) ++replaced;
            chosen[i] = (Chosen){file, changes[c].mod_index};
        }
        if (!found) fprintf(stderr, "recomp mods: %s names no entry of %s; skipped\n", changes[c].path, key);
    }
    const uint64_t slot_size = reserved_slot(key);
    if (replaced == 0u && slot_size == 0u) goto done;

    qsort(entries, count, sizeof *entries, by_offset);
    const ArchiveSpec spec = {key, base.size, head, count, entries, chosen, replaced, names, names_size, data_start};
    o = layout_archive(&spec, slot_size);
    if (o == NULL) goto done;
    /* Online both games read the mods' own compact layout, whatever room their
       Jukebox libraries reserve; the digest is taken from it. */
    if (slot_size != 0u && replaced != 0u) {
        o->online = layout_archive(&spec, 0u);
        if (o->online == NULL) { free_overlay(o); o = NULL; goto done; }
    }
    RecompModOverlay **grown = realloc(overlays, (overlay_count + 1u) * sizeof *grown);
    if (grown == NULL) { free_overlay(o); o = NULL; goto done; }
    overlays = grown;
    overlays[overlay_count++] = o;
    if (mod_applied != NULL)
        for (uint32_t i = 0u; i < count; ++i)
            if (chosen[i].file != NULL) mod_applied[chosen[i].mod_index] = true;
    fprintf(stderr, "recomp mods: %s: %u entries replaced (%llu -> %llu bytes)\n", key, replaced,
        (unsigned long long)o->base_size, (unsigned long long)o->size);
done:
    free(chosen);
    free(names);
    free(entries);
    free(table);
    host_close(&base);
}

static RecompModOverlay *overlay_of(const char *key)
{
    for (unsigned i = 0u; key != NULL && i < overlay_count; ++i)
        if (strcmp(overlays[i]->key, key) == 0) return overlays[i];
    return NULL;
}

static int by_key(const void *a, const void *b) { return strcmp((const char *)a, (const char *)b); }
static int by_overlay_key(const void *a, const void *b)
{
    return strcmp((*(RecompModOverlay *const *)a)->key, (*(RecompModOverlay *const *)b)->key);
}

/* Contents hashed on an earlier start, kept in mods/.cache by path, size and
   time, so only new and changed files are read again. */
typedef struct Digested { uint64_t id, content; } Digested;
typedef struct PendingDigest { uint64_t id, content; uint8_t state; } PendingDigest;
static struct { Digested *known, *used; size_t known_count, used_count; bool changed; } digested;
static PendingDigest *hash_pending;
static const uint64_t basis = 0xcbf29ce484222325ull;

static int by_digested_id(const void *a, const void *b)
{
    const uint64_t la = ((const Digested *)a)->id, lb = ((const Digested *)b)->id;
    return la < lb ? -1 : la > lb ? 1 : 0;
}

static void digested_open(char *path, size_t path_size)
{
    size_t bytes = 0u;
    join(path, path_size, cache_root, "digests");
    memset(&digested, 0, sizeof digested);
    digested.known = (Digested *)read_whole(path, &bytes);
    digested.known_count = bytes / sizeof *digested.known;
    if (digested.known_count > 1u)
        qsort(digested.known, digested.known_count, sizeof *digested.known, by_digested_id);
}

static void digested_close(const char *path)
{
    if (digested.changed || digested.used_count != digested.known_count) {
        char temporary[PATH_SIZE + 64];
        make_directory(cache_root);
        FILE *file = recomp_atomic_open(path, temporary, sizeof temporary);
        const bool written = file != NULL &&
            fwrite(digested.used, sizeof *digested.used, digested.used_count, file) == digested.used_count;
        if (file != NULL) recomp_atomic_commit(file, temporary, path, written);
    }
    free(digested.known);
    free(digested.used);
    memset(&digested, 0, sizeof digested);
}

static void digested_keep(uint64_t id, uint64_t content)
{
    if (digested.used_count % 256u == 0u) {
        Digested *grown = realloc(digested.used, (digested.used_count + 256u) * sizeof *grown);
        if (grown == NULL) return;
        digested.used = grown;
    }
    digested.used[digested.used_count++] = (Digested){id, content};
}

static bool digested_find(uint64_t id, uint64_t *content)
{
    if (digested.known_count == 0u) return false;
    const Digested key = {id, 0u};
    const Digested *hit = bsearch(&key, digested.known, digested.known_count, sizeof *digested.known, by_digested_id);
    if (hit == NULL) return false;
    *content = hit->content;
    return true;
}

/* Exact FNV-1a of size, bytes and read-whole flag. Thread-safe: only reads
   digested.known, and reports cache status through *state_out (0 none, 1 hit, 2 new). */
static uint64_t file_content_hash(const HostFile *file, uint64_t *id_out, uint8_t *state_out)
{
    uint8_t buffer[32768];
    uint64_t size = 0u, content = 0u;
    long long modified = 0;
    *id_out = 0u;
    *state_out = 0u;
    const bool dated = is_file(file->path, &size, &modified) && size == file->size;
    const uint64_t id = dated ? fnv(fnv(fnv(basis, file->path, strlen(file->path)),
        &size, sizeof size), &modified, sizeof modified) : 0u;
    if (dated && digested_find(id, &content)) {
        *id_out = id;
        *state_out = 1u;
        return content;
    }
    uint64_t hash = fnv(basis, &file->size, sizeof file->size);
    uint64_t at = 0u;
    while (at < file->size) {
        uint32_t got = 0u;
        if (!host_read(file, at, buffer, sizeof buffer, &got) || got == 0u) break;
        hash = fnv(hash, buffer, got);
        at += got;
    }
    const bool whole = at == file->size;
    hash = fnv(hash, &whole, sizeof whole);
    /* A file this new could change again within the same second. */
    if (whole && dated && modified + 2 < (long long)time(NULL)) {
        *id_out = id;
        *state_out = 2u;
    }
    return hash;
}

/* What a file adds to the digest: its key, size and every byte of it, so mod
   sets that differ anywhere pair apart. Main thread only. */
static uint64_t digest_file(uint64_t hash, const char *key, const char *entry, const HostFile *file)
{
    uint64_t id = 0u;
    uint8_t state = 0u;
    const uint64_t content = file_content_hash(file, &id, &state);
    if (state != 0u) {
        digested_keep(id, content);
        if (state == 2u) digested.changed = true;
    }
    hash = fnv(hash, key, strlen(key));
    hash = fnv(hash, entry, strlen(entry));
    return fnv(hash, &content, sizeof content);
}

/* Leaves the hash 0 if the file does not open. */
static void hash_costume(unsigned r)
{
    HostFile file;
    if (strncmp(replacements[r].key, "costumes/", 9u) != 0 || !host_open(&file, replacements[r].path)) return;
    uint64_t id = 0u;
    uint8_t state = 0u;
    const uint64_t h = file_content_hash(&file, &id, &state);
    replacements[r].hash = h;
    if (hash_pending != NULL) hash_pending[r] = (PendingDigest){id, h, state};
    host_close(&file);
}

/* Costume files are hashed on several host threads: each hash stands alone, and
   the mods can hold hundreds of megabytes of them. A worker takes the next
   replacement and writes only that one's hash. */
#ifdef _WIN32
static volatile LONG next_hash;
static DWORD WINAPI hash_costumes(LPVOID unused)
#else
static unsigned next_hash;
static void *hash_costumes(void *unused)
#endif
{
    (void)unused;
    for (;;) {
#ifdef _WIN32
        const unsigned r = (unsigned)InterlockedIncrement(&next_hash) - 1u;
#else
        const unsigned r = __atomic_fetch_add(&next_hash, 1u, __ATOMIC_RELAXED);
#endif
        if (r >= replacement_count) return 0;
        hash_costume(r);
    }
}

/* This thread works too, so a thread that fails to start only costs time. */
static void hash_all_costumes(void)
{
    enum { MAX_THREADS = 8 };
    unsigned started = 0u;
    next_hash = 0;
    hash_pending = replacement_count != 0u ? calloc(replacement_count, sizeof *hash_pending) : NULL;
#ifdef _WIN32
    HANDLE workers[MAX_THREADS];
    SYSTEM_INFO system;
    GetSystemInfo(&system);
    const unsigned cpus = system.dwNumberOfProcessors;
#else
    pthread_t workers[MAX_THREADS];
    const long online = sysconf(_SC_NPROCESSORS_ONLN);
    const unsigned cpus = online > 0 ? (unsigned)online : 1u;
#endif
    while (started + 1u < MAX_THREADS && started + 1u < cpus && started + 1u < replacement_count) {
#ifdef _WIN32
        workers[started] = CreateThread(NULL, 0, hash_costumes, NULL, 0, NULL);
        if (workers[started] == NULL) break;
#else
        if (pthread_create(&workers[started], NULL, hash_costumes, NULL) != 0) break;
#endif
        ++started;
    }
    (void)hash_costumes(NULL);
    for (unsigned i = 0u; i < started; ++i) {
#ifdef _WIN32
        WaitForSingleObject(workers[i], INFINITE);
        CloseHandle(workers[i]);
#else
        pthread_join(workers[i], NULL);
#endif
    }
    /* The workers' open files can use up the process's limit; theirs are closed now. */
    for (unsigned r = 0u; r < replacement_count; ++r)
        if (replacements[r].hash == 0u) hash_costume(r);
    if (hash_pending != NULL) {
        for (unsigned r = 0u; r < replacement_count; ++r) {
            if (hash_pending[r].state == 0u) continue;
            digested_keep(hash_pending[r].id, hash_pending[r].content);
            if (hash_pending[r].state == 2u) digested.changed = true;
        }
        free(hash_pending);
        hash_pending = NULL;
    }
}

/* A CAT's script section, 0 without one, and its i-th (value, tag) entry. */
static uint32_t cat_section(FILE *f)
{
    uint8_t head[8];
    return fread(head, 1u, sizeof head, f) == sizeof head ? le32(head + 4u) : 0u;
}

static bool cat_entry(FILE *f, uint32_t section, uint32_t i, uint32_t *value, uint32_t *tag)
{
    enum { MAX_TAGS = 64 };
    uint8_t entry[8];
    if (section == 0u || section > INT32_MAX - 8u * MAX_TAGS || i >= MAX_TAGS ||
        fseek(f, (long)(section + 8u * i), SEEK_SET) != 0 || fread(entry, 1u, sizeof entry, f) != sizeof entry) return false;
    *value = le32(entry);
    *tag = le32(entry + 4u);
    return *tag != 0u || *value != 0u;
}

uint32_t recomp_mod_cat_bones(const char *path)
{
    enum { TAG_BONES = 8, BONES_BYTES = 0x180 };
    FILE *f = path != NULL ? fopen(path, "rb") : NULL;
    if (f == NULL) return 0u;
    uint8_t block[BONES_BYTES];
    uint32_t hash = 0u, value, tag;
    const uint32_t section = cat_section(f);
    for (uint32_t i = 0u; cat_entry(f, section, i, &value, &tag); ++i) {
        if (tag != TAG_BONES || value > INT32_MAX - section) continue;
        if (fseek(f, (long)(section + value), SEEK_SET) != 0 ||
            fread(block, 1u, sizeof block, f) != sizeof block) break;
        hash = 2166136261u;
        for (unsigned b = 0u; b < sizeof block; ++b) hash = (hash ^ block[b]) * 16777619u;
        hash |= 1u; /* 0 is a CAT with no bones of its own */
        break;
    }
    fclose(f);
    return hash;
}

/* As fighter_cat_script_parse (0x5bb0a): bit 0 picks the pair, bits 8 and 16 start its two joints. */
static uint32_t add_blend(uint32_t blends, uint32_t value)
{
    const unsigned pair = 16u * (value & 1u);
    return (blends & ~(0xffffu << pair)) | ((value >> 8 & 0xfu) | (value >> 16 & 0xfu) << 8) << pair;
}

enum { TAG_BLEND = 10 };

uint32_t recomp_mod_cat_blends(const char *path)
{
    FILE *f = path != NULL ? fopen(path, "rb") : NULL;
    if (f == NULL) return 0u;
    uint32_t blends = 0u, value, tag;
    const uint32_t section = cat_section(f);
    for (uint32_t i = 0u; cat_entry(f, section, i, &value, &tag); ++i) {
        if (tag == TAG_BLEND) blends = add_blend(blends, value);
    }
    fclose(f);
    return blends;
}

/* The disc's CATs are XORed from byte 0x14 with MT19937 plus 0x31415926, seeded
   by the first word against a plain CAT's 0x20 (costume_format.py). */
static void unscramble_cat(uint8_t *cat, uint32_t size)
{
    enum { WORDS = 624, HEAD = 0x14 };
    if (size < HEAD || le32(cat) == 0x20u) return;
    uint32_t mt[WORDS], length = 0u;
    for (unsigned at = 16u; at != 0u && length == 0u; at -= 4u) length = le32(cat + at);
    if (length > size - HEAD) length = size - HEAD;
    mt[0] = le32(cat) ^ 0x20u;
    for (uint32_t i = 1u; i < WORDS; ++i) mt[i] = 1812433253u * (mt[i - 1u] ^ mt[i - 1u] >> 30) + i;
    for (uint32_t w = 0u; w < length / 4u; ++w) {
        const uint32_t i = w % WORDS;
        const uint32_t y = (mt[i] & 0x80000000u) | (mt[(i + 1u) % WORDS] & 0x7fffffffu);
        uint32_t v = mt[i] = mt[(i + 397u) % WORDS] ^ y >> 1 ^ ((y & 1u) != 0u ? 0x9908b0dfu : 0u);
        v ^= v >> 11;
        v ^= v << 7 & 0x9d2c5680u;
        v ^= v << 15 & 0xefc60000u;
        v ^= v >> 18;
        put_le32(cat + HEAD + 4u * w, le32(cat + HEAD + 4u * w) ^ (v + 0x31415926u));
    }
    put_le32(cat, 0x20u);
}

/* The joint blending of the disc's own CAT for a fighter's raw costume ID. The
   executable names the file: an ID of (XPR, CAT) files, then the archive and
   entry of each file. False when the disc has no such outfit. */
static bool disc_cat_blends(const char *disc_root, unsigned character, unsigned id, uint32_t *blends)
{
    enum { FILE_PAIRS = 0x00693b54, FILE_TABLE = 0x0069f120, HEAD = 0x14, MAX_TAGS = 64 };
    static const char *const ARCHIVES[] = {"doa2/datadvd.afs", "doa2/datahdd.afs", "doa2/datahdd2.afs"};
    char path[PATH_SIZE];
    uint8_t row[4], pair[4], file[4], entry[8];
    Xbe xbe;
    if (!disc_path(disc_root, "doa2.xbe", path, sizeof path) || !xbe_open(&xbe, path)) return false;
    const bool named = xbe_read(&xbe, FILE_PAIRS + 8u * character, row, sizeof row) &&
        xbe_read(&xbe, le32(row) + 4u * id, pair, sizeof pair) &&
        xbe_read(&xbe, FILE_TABLE + 4u * (le32(pair) >> 16), file, sizeof file);
    xbe_close(&xbe);
    HostFile archive;
    if (!named || file[0] >= sizeof ARCHIVES / sizeof ARCHIVES[0] ||
        !disc_path(disc_root, ARCHIVES[file[0]], path, sizeof path) || !host_open(&archive, path)) return false;
    const uint32_t index = le32(file) >> 16;
    uint32_t got = 0u;
    uint8_t *cat = NULL;
    bool ok = host_read(&archive, 0u, entry, sizeof entry, &got) && got == sizeof entry &&
        memcmp(entry, "AFS", 3u) == 0 && index < le32(entry + 4u) &&
        host_read(&archive, 8u + 8u * (uint64_t)index, entry, sizeof entry, &got) && got == sizeof entry;
    const uint32_t size = ok ? le32(entry + 4u) : 0u;
    ok = size >= HEAD && size <= COSTUME_CAT_MAX_BYTES && (cat = malloc(size)) != NULL &&
        host_read(&archive, le32(entry), cat, size, &got) && got == size;
    host_close(&archive);
    if (ok) {
        unscramble_cat(cat, size);
        *blends = 0u;
        const uint32_t section = le32(cat + 4u);
        for (uint64_t at = section; section != 0u && at < section + 8u * (uint64_t)MAX_TAGS && at + 8u <= size; at += 8u) {
            const uint32_t value = le32(cat + at), tag = le32(cat + at + 4u);
            if (tag == 0u && value == 0u) break;
            if (tag == TAG_BLEND) *blends = add_blend(*blends, value);
        }
    }
    free(cat);
    return ok;
}

/* costumes/ files only change how a fighter looks, and live_costumes.c settles
   who has which, so they do not split players. The exception replaces a stock
   outfit (r<id>.cat) and changes what the fight reads: its bone lengths (the
   disc's outfits set none, but each of Christie's does), or its joint blending
   when that is not the disc's own. Only a pair that installs changes anything. */
static bool pairs_players(const char *disc_root, const char *key, const char *path)
{
    if (strncmp(key, "costumes/", 9u) != 0) return true;
    enum { CHARACTERS = 25u, CHRISTIE = 20u };
    unsigned character, id;
    uint32_t stock;
    char stem[8], cat[32];
    CostumeFile pair[2];
    if (sscanf(key, "costumes/%2u/r%2u", &character, &id) != 2 || character >= CHARACTERS ||
        id >= RECOMP_EXTRA_COSTUME_FIRST) return false;
    snprintf(stem, sizeof stem, "r%02u", id % 100u);
    snprintf(cat, sizeof cat, "costumes/%02u/%s.cat", character, stem);
    if (strcmp(key, cat) != 0 || !costume_pair_inspect(character, stem, NULL, pair)) return false;
    if (recomp_mod_cat_bones(path) != 0u || character == CHRISTIE) return true;
    return !disc_cat_blends(disc_root, character, id, &stock) || recomp_mod_cat_blends(path) != stock;
}

bool recomp_mod_loader_install(const char *mods_root, const char *disc_root)
{
    recomp_mod_loader_shutdown();
    if (mods_root == NULL || disc_root == NULL || mods_root[0] == '\0') return false;
    snprintf(cache_root, sizeof cache_root, "%s", mods_root);
    join(cache_root, sizeof cache_root, mods_root, ".cache");
    ModList list = {0};
    bool list_failed = !list_directory(mods_root, add_mod, &list) || list.failed;
    if (list.failed) fprintf(stderr, "recomp mods: out of memory collecting mods in %s\n", mods_root);
    if (!list_failed && list.count == 0u && reserved_count == 0u) {
        free(list.names);
        return false;
    }
    if (!list_failed && list.count > 0u) order_mods(mods_root, &list);
    bool *mod_applied = !list_failed && list.count > 0u ? calloc(list.count, sizeof *mod_applied) : NULL;
    if (list_failed || (list.count > 0u && mod_applied == NULL)) {
        if (!list_failed) fprintf(stderr, "recomp mods: out of memory tracking %u mods\n", list.count);
        for (unsigned i = 0u; i < list.count; ++i) free(list.names[i]);
        free(list.names);
        return false;
    }
    for (unsigned i = 0u; i < list.count && !list_failed; ++i) {
        Walk w = {disc_root, i, &list_failed, "", "", NULL};
        join(w.folder, sizeof w.folder, mods_root, list.names[i]);
        const unsigned before = change_count;
        walk(&w);
        fprintf(stderr, "recomp mods: %s: %u files\n", list.names[i], change_count - before);
    }
    if (list_failed) {
        free(mod_applied);
        for (unsigned i = 0u; i < list.count; ++i) free(list.names[i]);
        free(list.names);
        recomp_mod_loader_shutdown();
        return false;
    }

    /* Whole files: the last mod's wins. */
    digest = basis;
    char digests_path[PATH_SIZE];
    digested_open(digests_path, sizeof digests_path);
    for (unsigned c = 0u; c < change_count; ++c) {
        if (changes[c].entry[0] != '\0') continue;
        unsigned r = 0u;
        while (r < replacement_count && strcmp(replacements[r].key, changes[c].key) != 0) ++r;
        if (r == replacement_count) {
            void *grown = realloc(replacements, (replacement_count + 1u) * sizeof *replacements);
            if (grown == NULL) continue;
            replacements = grown;
            ++replacement_count;
        }
        snprintf(replacements[r].key, sizeof replacements[r].key, "%s", changes[c].key);
        snprintf(replacements[r].path, sizeof replacements[r].path, "%s", changes[c].path);
        replacements[r].mod_index = changes[c].mod_index;
        replacements[r].hash = 0u;
    }
    /* By key, so the digest is what the mods change, not the order they load in. */
    if (replacement_count > 1u) qsort(replacements, replacement_count, sizeof *replacements, by_key);
    for (unsigned r = 0u; r < replacement_count; ) {
        HostFile file;
        if (!host_open(&file, replacements[r].path)) { ++r; continue; }
        uint32_t header_size;
        if (big_xpr_header(&file, &header_size) &&
            !add_big_xpr(replacements[r].path, (uint32_t)file.size, header_size)) {
            /* Served without its data section, the file would fail on load:
               leave the disc's own file in place instead. */
            fprintf(stderr, "recomp mods: no room to register %s; left as it is\n", replacements[r].key);
            host_close(&file);
            memmove(&replacements[r], &replacements[r + 1u],
                (replacement_count - r - 1u) * sizeof *replacements);
            --replacement_count;
            continue;
        }
        /* extra_costumes.c logs a per-fighter summary instead of one line per
           costume file, and offers each outfit online by its hash. */
        const bool costume_file = strncmp(replacements[r].key, "costumes/", 9u) == 0;
        host_close(&file);
        if (mod_applied != NULL) mod_applied[replacements[r].mod_index] = true;
        if (!costume_file) fprintf(stderr, "recomp mods: %s replaced\n", replacements[r].key);
        else if (getenv("RECOMP_MOD_VERBOSE") != NULL)
            fprintf(stderr, "recomp mods: %s hashed\n", replacements[r].key);
        ++r;
    }
    hash_all_costumes(); /* the list is final, so no entry moves under a worker */
    /* Once the list is final: a costume counts by whether its other file stayed. */
    for (unsigned r = 0u; r < replacement_count; ++r) {
        HostFile file;
        if (!pairs_players(disc_root, replacements[r].key, replacements[r].path) ||
            !host_open(&file, replacements[r].path)) continue;
        digest = digest_file(digest, replacements[r].key, "", &file);
        host_close(&file);
    }
    /* Archives, each once. */
    for (unsigned c = 0u; c < change_count; ++c) {
        if (changes[c].entry[0] == '\0') continue;
        bool done = false;
        for (unsigned d = 0u; d < c && !done; ++d) done = changes[d].entry[0] != '\0' && strcmp(changes[d].key, changes[c].key) == 0;
        if (!done) add_archive(disc_root, changes[c].key, mod_applied);
    }
    for (unsigned r = 0u; r < reserved_count; ++r)
        if (overlay_of(reserved[r].key) == NULL) add_archive(disc_root, reserved[r].key, mod_applied);
    if (overlay_count > 1u) qsort(overlays, overlay_count, sizeof *overlays, by_overlay_key);
    for (unsigned i = 0u; i < overlay_count; ++i) {
        /* What both games read online: the Jukebox's reserved room is local,
           and an archive reserved only for it is served as the disc's own. */
        const RecompModOverlay *o = overlays[i]->online != NULL ? overlays[i]->online : overlays[i];
        if (o->replaced == 0u) continue;
        /* The rebuilt table of contents says which entry each mod file landed
           in and where the game reads it. */
        if (o->count != 0u && o->pieces[0].kind == PIECE_BYTES)
            digest = fnv(digest, o->header, (size_t)o->pieces[0].length);
        for (unsigned p = 0u; p < o->count; ++p)
            if (o->pieces[p].kind == PIECE_FILE) digest = digest_file(digest, o->key, "entry", o->pieces[p].file);
    }
    digested_close(digests_path);
    mods_on = 0u;
    if (mod_applied != NULL) {
        for (unsigned i = 0u; i < list.count; ++i)
            if (mod_applied[i]) ++mods_on;
        free(mod_applied);
    }
    for (unsigned i = 0u; i < list.count; ++i) free(list.names[i]);
    free(list.names);
    free(changes);
    changes = NULL;
    change_count = change_capacity = 0u;
    if (replacement_count == 0u && overlay_count == 0u) {
        mods_on = 0u;
        digest = 0u;
        return false;
    }
    if (mods_on == 0u || digest == basis) digest = 0u; /* nothing a player must share */
    if (mods_on != 0u) fprintf(stderr, "recomp mods: %u mods on, digest %016llx\n", mods_on, (unsigned long long)digest);
    return true;
}

void recomp_mod_loader_shutdown(void)
{
    for (unsigned i = 0u; i < overlay_count; ++i) free_overlay(overlays[i]);
    for (unsigned i = 0u; i < file_count; ++i) {
        host_close(files[i]);
        free(files[i]);
    }
    for (unsigned i = 0u; i < source_count; ++i) free(sources[i]);
    free(sources);
    sources = NULL;
    source_count = 0u;
    free(overlays);
    free(files);
    free(replacements);
    free(big_xprs);
    free(changes);
    for (unsigned i = 0u; i < material_folder_count; ++i) free(material_folders[i]);
    free(material_folders);
    material_folders = NULL;
    material_folder_count = 0u;
    overlays = NULL;
    files = NULL;
    replacements = NULL;
    big_xprs = NULL;
    changes = NULL;
    overlay_count = file_count = replacement_count = big_xpr_count = change_count = change_capacity = 0u;
    memset(&read_notes, 0, sizeof read_notes);
    mods_on = 0u;
    digest = 0u;
}

unsigned recomp_mod_loader_count(void) { return mods_on; }
unsigned recomp_mod_material_folder_count(void) { return material_folder_count; }
const char *recomp_mod_material_folder(unsigned index)
{
    return index < material_folder_count ? material_folders[index] : NULL;
}
bool recomp_mod_loader_active(void) { return overlay_count != 0u || replacement_count != 0u; }
uint64_t recomp_mod_loader_digest(void) { return digest; }

const char *recomp_mod_replacement(const char *key)
{
    for (unsigned r = 0u; key != NULL && r < replacement_count; ++r)
        if (strcmp(replacements[r].key, key) == 0) return replacements[r].path;
    return NULL;
}

uint64_t recomp_mod_replacement_hash(const char *key)
{
    for (unsigned r = 0u; key != NULL && r < replacement_count; ++r)
        if (strcmp(replacements[r].key, key) == 0) return replacements[r].hash;
    return 0u;
}

const RecompModOverlay *recomp_mod_overlay(const char *key, uint64_t real_size)
{
    const RecompModOverlay *base = overlay_of(key);
    if (base == NULL) return NULL;
    recomp_host_spinlock_lock(&slot_lock);
    const bool slots = slots_enabled;
    recomp_host_spinlock_unlock(&slot_lock);
    /* An archive reserved only for the Jukebox is the disc's own while slots are off (online). */
    if (!slots && base->slots != NULL && base->replaced == 0u) return NULL;
    const RecompModOverlay *o = !slots && base->online != NULL ? base->online : base;
    return o->base_size == real_size ? o : NULL;
}

void recomp_mod_loader_enable_slots(bool enabled)
{
    recomp_host_spinlock_lock(&slot_lock);
    slots_enabled = enabled;
    recomp_host_spinlock_unlock(&slot_lock);
}

bool recomp_mod_entry_offset(const char *key, uint64_t real_size, unsigned index, uint64_t *offset)
{
    const RecompModOverlay *o = recomp_mod_overlay(key, real_size);
    if (o == NULL || index >= le32(o->header + 4u)) return false;
    *offset = le32(o->header + 8u + 8u * index);
    return true;
}

uint64_t recomp_mod_overlay_size(const RecompModOverlay *overlay)
{
    return overlay != NULL ? overlay->size : 0u;
}

bool recomp_mod_overlay_read(const RecompModOverlay *o, RecompModBaseRead base, void *context,
    uint64_t offset, void *buffer, uint32_t length, uint32_t *read)
{
    *read = 0u;
    if (offset >= o->size) return true;
    if (length > o->size - offset) length = (uint32_t)(o->size - offset);
    /* The piece holding offset: pieces are in order and back to back. */
    unsigned lo = 0u, hi = o->count;
    while (hi - lo > 1u) {
        const unsigned mid = (lo + hi) / 2u;
        if (o->pieces[mid].start <= offset) lo = mid;
        else hi = mid;
    }
    uint8_t *out = buffer;
    for (unsigned p = lo; p < o->count && *read < length; ++p) {
        const Piece *piece = &o->pieces[p];
        const uint64_t at = offset + *read - piece->start;
        uint32_t want = length - *read, got = 0u;
        if (want > piece->length - at) want = (uint32_t)(piece->length - at);
        switch (piece->kind) {
        case PIECE_BYTES: memcpy(out + *read, piece->bytes + at, want); got = want; break;
        case PIECE_ZERO: memset(out + *read, 0, want); got = want; break;
        case PIECE_BASE:
            if (!base(context, piece->source + at, out + *read, want, &got)) return false;
            break;
        case PIECE_FILE:
            if (!host_read(piece->file, piece->source + at, out + *read, want, &got)) return false;
            break;
        case PIECE_SLOT: {
            Slot *slot = &o->slots[piece->source];
            recomp_host_spinlock_lock(&slot_lock);
            const bool slots = slots_enabled; /* one value for this piece's every decision */
            const RecompModSource *wanted = slots ? slot->wanted : slot->original;
            const RecompModSource *playing = slots ? slot->playing : slot->original;
            recomp_host_spinlock_unlock(&slot_lock);
            if (at == 0u) {
                /* A track starting: what plays now, or this once (the hook's
                   choice). Slots off (online) play the entry's own track, so
                   two games read the same bytes whatever their albums are. */
                const RecompModSource *next = wanted;
                if (slots && recomp_mod_entry_start != NULL) {
                    const RecompModSource *once = recomp_mod_entry_start(o->key, (unsigned)piece->source, next);
                    if (once != NULL && once->size <= piece->length) next = once;
                }
                recomp_host_spinlock_lock(&slot_lock);
                slot->playing = next;
                recomp_host_spinlock_unlock(&slot_lock);
                playing = next;
            }
            const RecompModSource *source = playing;
            uint32_t part = at < source->size ? (uint32_t)(source->size - at < want ? source->size - at : want) : 0u;
            got = 0u;
            if (part != 0u && !(source->file != NULL
                    ? host_read(source->file, source->offset + at, out + *read, part, &got)
                    : base(context, source->offset + at, out + *read, part, &got))) return false;
            if (got < want) memset(out + *read + got, 0, want - got);
            got = want;
            break;
        }
        }
        if (got < want) memset(out + *read + got, 0, want - got); /* a file that shrank reads as zeros */
        *read += want;
    }
    return true;
}

/* Reads one registered model's data section; header, when given, must be the
   file's own first bytes, so a stale note cannot stand in for another file. */
static int read_big_xpr(int index, const uint8_t *header, uint32_t header_size, uint32_t total_size,
    uint8_t *data)
{
    if (index < 0 || (unsigned)index >= big_xpr_count) return 0;
    const BigXpr *xpr = &big_xprs[index];
    if (xpr->total != total_size || xpr->header != header_size || total_size <= header_size) return 0;
    HostFile file;
    if (!host_open(&file, xpr->path)) return 0;
    uint8_t chunk[4096];
    uint32_t got, at = 0u;
    while (at < header_size) {
        const uint32_t length = header_size - at < sizeof chunk ? header_size - at : (uint32_t)sizeof chunk;
        if (!host_read(&file, at, chunk, length, &got) || got != length || memcmp(chunk, header + at, length) != 0) break;
        at += length;
    }
    int status = 0;
    if (at == header_size) {
        const uint32_t size = total_size - header_size;
        status = data == NULL || (host_read(&file, header_size, data, size, &got) && got == size) ? 1 : -1;
    }
    host_close(&file);
    return status;
}

const char *recomp_mod_big_xpr_path(const char *host_path)
{
    const int index = big_xpr_index(host_path);
    return index < 0 ? NULL : big_xprs[index].path;
}

const char *recomp_mod_overlay_big_xpr_at(const RecompModOverlay *overlay, uint64_t offset, bool *starts)
{
    *starts = false;
    if (overlay == NULL) return NULL;
    for (unsigned p = 0u; p < overlay->count; ++p) {
        const Piece *piece = &overlay->pieces[p];
        if (piece->start != offset) continue;
        *starts = true;
        if (piece->kind != PIECE_FILE || big_xpr_index(piece->file->path) < 0) return NULL;
        return piece->file->path;
    }
    return NULL;
}

void recomp_mod_note_xpr_read(uint32_t address, const char *path)
{
    const uint32_t key = buffer_of(address);
    if (key == 0u) return;
    const int xpr = big_xpr_index(path);
    for (unsigned i = 0u; i < READ_NOTES; ++i) {
        if (read_notes.entries[i].address != key) continue;
        if (xpr < 0) {
            read_notes.entries[i].address = 0u;
            read_notes.entries[i].xpr = 0;
        } else {
            read_notes.entries[i].xpr = xpr;
        }
        return;
    }
    if (xpr < 0) return;
    unsigned slot = READ_NOTES;
    for (unsigned i = 0u; i < READ_NOTES; ++i) {
        if (read_notes.entries[i].address == 0u) { slot = i; break; }
    }
    if (slot == READ_NOTES) slot = read_notes.next++ % READ_NOTES;
    read_notes.entries[slot].address = key;
    read_notes.entries[slot].xpr = xpr;
}

int recomp_mod_xpr_noted(uint32_t address)
{
    const uint32_t key = buffer_of(address);
    if (key == 0u) return -1;
    for (unsigned i = 0u; i < READ_NOTES; ++i)
        if (read_notes.entries[i].address == key) return read_notes.entries[i].xpr;
    return -1;
}

int recomp_mod_xpr_data(uint32_t address, const uint8_t *header, uint32_t header_size, uint32_t total_size,
    uint8_t *data, int *index)
{
    if (index != NULL) *index = -1;
    /* The file the game read into this buffer first; two mod files can carry
       one header, and only this says which of them the model came from. */
    const int noted = recomp_mod_xpr_noted(address);
    if (noted >= 0) {
        const int status = read_big_xpr(noted, header, header_size, total_size, data);
        if (status != 0) {
            if (index != NULL && status > 0) *index = noted;
            return status;
        }
    }
    for (unsigned i = 0u; i < big_xpr_count; ++i) {
        if ((int)i == noted) continue;
        const int status = read_big_xpr((int)i, header, header_size, total_size, data);
        if (status != 0) {
            if (index != NULL && status > 0) *index = (int)i;
            return status;
        }
    }
    return 0;
}

size_t recomp_mod_xpr_notes_state_size(void) { return sizeof read_notes; }
void recomp_mod_xpr_notes_state_save(void *state) { memcpy(state, &read_notes, sizeof read_notes); }
void recomp_mod_xpr_notes_state_restore(const void *state) { memcpy(&read_notes, state, sizeof read_notes); }

bool recomp_mod_open_writes(uint32_t desired_access, uint32_t create_disposition, uint32_t create_options)
{
    /* GENERIC_WRITE, GENERIC_ALL, FILE_WRITE_DATA, FILE_APPEND_DATA,
       FILE_WRITE_EA, FILE_WRITE_ATTRIBUTES, DELETE, WRITE_DAC, WRITE_OWNER. */
    const uint32_t writes = 0x40000000u | 0x10000000u | 0x00000002u | 0x00000004u |
        0x00000010u | 0x00000100u | 0x00010000u | 0x00040000u | 0x00080000u;
    if ((desired_access & writes) != 0u) return true;
    /* FILE_SUPERSEDE, FILE_CREATE, OVERWRITE, OVERWRITE_IF and FILE_DELETE_ON_CLOSE
       create, replace or remove a file; FILE_OPEN and FILE_OPEN_IF leave one
       untouched. */
    return create_disposition == 0u || create_disposition == 2u || create_disposition == 4u ||
        create_disposition == 5u || (create_options & 0x04000000u) != 0u;
}

bool recomp_mod_key(const char *disc_root, const char *host_path, char *key, size_t key_size)
{
    if (disc_root == NULL || host_path == NULL || key_size == 0u) return false;
    char root[PATH_SIZE], path[PATH_SIZE];
    snprintf(root, sizeof root, "%s", disc_root);
    snprintf(path, sizeof path, "%s", host_path);
    for (char *p = root; *p != '\0'; ++p) *p = *p == '\\' ? '/' : (char)tolower((unsigned char)*p);
    for (char *p = path; *p != '\0'; ++p) *p = *p == '\\' ? '/' : (char)tolower((unsigned char)*p);
    size_t n = strlen(root);
    while (n > 0u && root[n - 1u] == '/') root[--n] = '\0';
    /* The game's Z: cache holds copies of three archives from D:\DOA2. */
    const char *cache = strstr(path, "/.recomp-storage/partition5/");
    if (cache != NULL) {
        const char *name = cache + strlen("/.recomp-storage/partition5/");
        if (strchr(name, '/') != NULL || name[0] == '\0') return false;
        snprintf(key, key_size, "doa2/%s", name);
        return true;
    }
    if (strncmp(path, root, n) != 0 || path[n] != '/') return false;
    if (strncmp(path + n + 1u, ".recomp-storage", 15u) == 0) return false;
    snprintf(key, key_size, "%s", path + n + 1u);
    return true;
}

/* ---- Swappable entries (the Jukebox's assignments) ------------------------ */

void recomp_mod_loader_reserve(const char *key, uint64_t slot_size)
{
    if (key == NULL) { reserved_count = 0u; return; }
    for (unsigned i = 0u; i < reserved_count; ++i)
        if (strcmp(reserved[i].key, key) == 0) { if (slot_size > reserved[i].slot) reserved[i].slot = slot_size; return; }
    if (reserved_count == sizeof reserved / sizeof reserved[0]) return;
    snprintf(reserved[reserved_count].key, sizeof reserved[0].key, "%s", key);
    reserved[reserved_count++].slot = slot_size;
}

const RecompModSource *recomp_mod_source(const char *path, uint64_t offset, uint64_t size)
{
    for (unsigned i = 0u; i < source_count; ++i) {
        const RecompModSource *s = sources[i];
        if (s->file != NULL && strcmp(s->file->path, path) == 0 && s->offset == offset && (size == 0u || s->size == size))
            return s;
    }
    const HostFile *file = NULL;
    for (unsigned i = 0u; i < file_count && file == NULL; ++i)
        if (strcmp(files[i]->path, path) == 0) file = files[i];
    if (file == NULL) file = open_file(path);
    if (file == NULL || offset >= file->size) return NULL;
    if (size == 0u || size > file->size - offset) size = file->size - offset;
    return new_source(file, offset, size);
}

int recomp_mod_entry_index(const char *key, const char *name)
{
    const RecompModOverlay *o = overlay_of(key);
    if (o == NULL || o->names == NULL || name == NULL) return -1;
    for (uint32_t i = 0u; i < o->entries; ++i)
        if (strncmp((const char *)o->names + (size_t)i * NAME_RECORD, name, 32u) == 0) return (int)i;
    return -1;
}

const char *recomp_mod_entry_name(const char *key, unsigned index)
{
    const RecompModOverlay *o = overlay_of(key);
    static char name[33];
    if (o == NULL || o->names == NULL || index >= o->entries) return NULL;
    memcpy(name, o->names + (size_t)index * NAME_RECORD, 32u);
    name[32] = '\0';
    return name;
}

uint64_t recomp_mod_slot_size(const char *key, unsigned index)
{
    const RecompModOverlay *o = overlay_of(key);
    if (o == NULL || o->slots == NULL || index >= o->entries) return 0u;
    for (unsigned p = 0u; p < o->count; ++p)
        if (o->pieces[p].kind == PIECE_SLOT && o->pieces[p].source == index) return o->pieces[p].length;
    return 0u;
}

const RecompModSource *recomp_mod_original(const char *key, unsigned index)
{
    const RecompModOverlay *o = overlay_of(key);
    return o != NULL && o->slots != NULL && index < o->entries ? o->slots[index].original : NULL;
}

bool recomp_mod_assign(const char *key, unsigned index, const RecompModSource *source)
{
    RecompModOverlay *o = overlay_of(key);
    if (o == NULL || o->slots == NULL || index >= o->entries || o->slots[index].original == NULL) return false;
    if (source == NULL) source = o->slots[index].original;
    if (source->size > recomp_mod_slot_size(key, index)) return false;
    recomp_host_spinlock_lock(&slot_lock);
    o->slots[index].wanted = source;
    recomp_host_spinlock_unlock(&slot_lock);
    return true;
}
