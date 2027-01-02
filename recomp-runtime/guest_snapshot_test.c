#ifdef __linux__
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#elif defined(__APPLE__)
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#endif

#include "guest_snapshot.h"
#include "platform_random.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdatomic.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#ifndef MAP_ANON
#define MAP_ANON MAP_ANONYMOUS
#endif
extern void recomp_guest_ram_force_mprotect_for_test(bool force);
#endif

enum { PAGE = RECOMP_SNAPSHOT_PAGE_SIZE, PAGES = 256, RAM_SIZE = PAGES * PAGE };

static uint8_t initial[RAM_SIZE];
static uint8_t first[RAM_SIZE];
static uint8_t second[RAM_SIZE];

static int fail(const char *mode, const char *what)
{
    fprintf(stderr, "guest snapshot (%s): %s\n", mode, what);
    return 1;
}

static void fill(uint8_t *ram, size_t page, uint8_t value)
{
    memset(ram + page * PAGE, value, PAGE);
}

/* What a fresh snapshot of ram hashes to, against which the incremental one is checked. */
static uint64_t fresh_hash(uint8_t *ram, const RecompRamRange *ignored, size_t count)
{
    RecompGuestSnapshots t;
    uint64_t hash = 0u;
    if (recomp_snapshots_init(&t, ram, RAM_SIZE, false, 1u)) (void)recomp_snapshots_hash(&t, ignored, count, &hash);
    recomp_snapshots_free(&t);
    return hash;
}

#ifdef _WIN32
/* Host read workers fill guest RAM with ReadFile; write watch must see it. */
static bool read_file_into(uint8_t *target)
{
    char directory[MAX_PATH];
    char path[MAX_PATH];
    uint8_t bytes[PAGE];
    DWORD done = 0u;
    if (GetTempPathA(MAX_PATH, directory) == 0u ||
        GetTempFileNameA(directory, "rgs", 0u, path) == 0u) {
        return false;
    }
    HANDLE file = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0u, NULL, CREATE_ALWAYS,
        FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, NULL);
    if (file == INVALID_HANDLE_VALUE) return false;
    memset(bytes, 0x5a, sizeof bytes);
    const bool ok = WriteFile(file, bytes, PAGE, &done, NULL) && done == PAGE &&
        SetFilePointer(file, 0, NULL, FILE_BEGIN) == 0u &&
        ReadFile(file, target, PAGE, &done, NULL) && done == PAGE && target[0] == 0x5au;
    CloseHandle(file);
    return ok;
}
#endif

static int run(uint8_t *ram, bool write_watch, const char *mode)
{
    RecompGuestSnapshots s;
    for (size_t i = 0u; i < RAM_SIZE; ++i) ram[i] = (uint8_t)(i * 7u);
    memcpy(initial, ram, RAM_SIZE);
    if (!recomp_snapshots_init(&s, ram, RAM_SIZE, write_watch, 2u)) return fail(mode, "init");

    ram[3 * PAGE + 5] = 0xaau;
    if (!recomp_snapshots_save(&s)) return fail(mode, "first save");
    memcpy(first, ram, RAM_SIZE);
    fill(ram, 3, 0xbb);
    fill(ram, 10, 0xcc);
    if (!recomp_snapshots_save(&s)) return fail(mode, "second save");
    memcpy(second, ram, RAM_SIZE);

    fill(ram, 20, 0xdd);
    if (!recomp_snapshots_load(&s, 0u) || memcmp(ram, second, RAM_SIZE) != 0) {
        return fail(mode, "load did not undo unsaved writes");
    }
#ifdef _WIN32
    if (write_watch) {
        if (!read_file_into(ram + 30 * PAGE)) return fail(mode, "ReadFile into guest RAM");
        if (!recomp_snapshots_load(&s, 0u) || memcmp(ram, second, RAM_SIZE) != 0) {
            return fail(mode, "write watch missed a ReadFile write");
        }
    }
#endif
    fill(ram, 5, 0xee);
    if (!recomp_snapshots_load(&s, 1u) || memcmp(ram, first, RAM_SIZE) != 0) {
        return fail(mode, "load one back");
    }
    if (!recomp_snapshots_load(&s, 1u) || memcmp(ram, initial, RAM_SIZE) != 0) {
        return fail(mode, "load back to init");
    }
    if (recomp_snapshots_load(&s, 1u) || memcmp(ram, initial, RAM_SIZE) != 0) {
        return fail(mode, "load past the history changed RAM");
    }

    /* A third save drops the oldest: two saves back is the limit. */
    ram[0] ^= 1u;
    if (!recomp_snapshots_save(&s)) return fail(mode, "ring save 1");
    memcpy(first, ram, RAM_SIZE);
    ram[PAGE] ^= 1u;
    if (!recomp_snapshots_save(&s)) return fail(mode, "ring save 2");
    ram[2 * PAGE] ^= 1u;
    if (!recomp_snapshots_save(&s)) return fail(mode, "ring save 3");
    if (recomp_snapshots_load(&s, 3u)) return fail(mode, "load past a full ring");
    if (!recomp_snapshots_load(&s, 2u) || memcmp(ram, first, RAM_SIZE) != 0) {
        return fail(mode, "load across the ring");
    }
    /* A page in both undone records takes the older value, and unsaved writes go. */
    memcpy(first, ram, RAM_SIZE);
    fill(ram, 7, 0x11);
    if (!recomp_snapshots_save(&s)) return fail(mode, "overlap save 1");
    fill(ram, 7, 0x22);
    fill(ram, 8, 0x22);
    if (!recomp_snapshots_save(&s)) return fail(mode, "overlap save 2");
    fill(ram, 7, 0x33);
    fill(ram, 9, 0x33);
    if (!recomp_snapshots_load(&s, 2u) || memcmp(ram, first, RAM_SIZE) != 0) {
        return fail(mode, "load through a page saved twice");
    }

    /* A page written with the bytes it held is no change. */
    ram[12 * PAGE] = first[12 * PAGE];
    if (!recomp_snapshots_save(&s) || s.records[s.newest].count != 0u) {
        return fail(mode, "an unchanged page was saved");
    }
    /* Tracking starts again once most of its pages have stopped changing, and
       still sees every later write. */
    for (size_t page = 100u; page < 250u; ++page) fill(ram, page, 0x44);
    if (!recomp_snapshots_save(&s)) return fail(mode, "wide save");
    memcpy(first, ram, RAM_SIZE);
    ram[100 * PAGE] ^= 1u;
    if (!recomp_snapshots_save(&s)) return fail(mode, "narrow save");
    memcpy(second, ram, RAM_SIZE);
    ram[101 * PAGE] ^= 1u;
    ram[200 * PAGE] ^= 1u;
    if (!recomp_snapshots_load(&s, 0u) || memcmp(ram, second, RAM_SIZE) != 0) {
        return fail(mode, "a write after tracking started again");
    }
    ram[102 * PAGE] ^= 1u;
    if (!recomp_snapshots_load(&s, 1u) || memcmp(ram, first, RAM_SIZE) != 0) {
        return fail(mode, "load after tracking started again");
    }

    /* The hash follows saves, loads and moved ranges as a fresh pass would. */
    const RecompRamRange ignored[] = {{3 * PAGE + 4, 3 * PAGE + 8}, {40 * PAGE, 42 * PAGE}};
    uint64_t hash = 0u, again = 0u;
    if (!recomp_snapshots_hash(&s, ignored, 2u, &hash) || hash != fresh_hash(ram, ignored, 2u)) {
        return fail(mode, "first hash");
    }
    ram[3 * PAGE + 5] ^= 0x10u;
    ram[41 * PAGE + 7] ^= 1u;
    if (!recomp_snapshots_save(&s) || !recomp_snapshots_hash(&s, ignored, 2u, &again) || again != hash) {
        return fail(mode, "an ignored byte changed the hash");
    }
    ram[3 * PAGE + 9] ^= 1u;
    if (!recomp_snapshots_save(&s) || !recomp_snapshots_hash(&s, ignored, 2u, &again) || again == hash ||
        again != fresh_hash(ram, ignored, 2u)) {
        return fail(mode, "hash after a save");
    }
    if (!recomp_snapshots_load(&s, 1u) || !recomp_snapshots_hash(&s, ignored, 2u, &again) || again != hash) {
        return fail(mode, "hash after a load");
    }
    if (!recomp_snapshots_hash(&s, NULL, 0u, &again) || again == hash || again != fresh_hash(ram, NULL, 0u)) {
        return fail(mode, "hash after the ranges moved");
    }
    /* Pages changed by several saves and a load are hashed at the next call. */
    ram[50 * PAGE] ^= 1u;
    if (!recomp_snapshots_save(&s)) return fail(mode, "hash save 1");
    ram[50 * PAGE] ^= 2u;
    ram[51 * PAGE] ^= 1u;
    if (!recomp_snapshots_save(&s) || !recomp_snapshots_load(&s, 1u)) return fail(mode, "hash save 2 and load");
    ram[52 * PAGE] ^= 1u;
    if (!recomp_snapshots_save(&s) || !recomp_snapshots_hash(&s, NULL, 0u, &hash) ||
        hash == again || hash != fresh_hash(ram, NULL, 0u)) {
        return fail(mode, "hash after saves and a load without one between");
    }
    recomp_snapshots_free(&s);
    return 0;
}

/* A save grows its record as pages are found, and a load takes pages an undone
   record holds from it, not from the shadow, whatever the live RAM holds. */
static int fused(uint8_t *ram, bool write_watch, const char *mode)
{
    RecompGuestSnapshots s;
    memset(ram, 0, RAM_SIZE);
    if (!recomp_snapshots_init(&s, ram, RAM_SIZE, write_watch, 3u)) return fail(mode, "fused init");
    for (size_t page = 0u; page < 200u; ++page) fill(ram, page, (uint8_t)(page + 1u));
    if (!recomp_snapshots_save(&s) || s.records[s.newest].count != 200u || s.records[s.newest].capacity < 200u) {
        return fail(mode, "a save of 200 pages did not grow its record");
    }
    memcpy(first, ram, RAM_SIZE);
    for (size_t page = 50u; page < 120u; ++page) fill(ram, page, 0xa1);
    if (!recomp_snapshots_save(&s) || s.records[s.newest].count != 70u) return fail(mode, "narrow fused save");
    memcpy(second, ram, RAM_SIZE);
    for (size_t page = 100u; page < 130u; ++page) fill(ram, page, 0xa2);
    if (!recomp_snapshots_save(&s)) return fail(mode, "third fused save");
    /* Pages 100..129 are in an undone record and written since; 220 is only written since. */
    fill(ram, 110, 0xff);
    fill(ram, 220, 0xff);
    if (!recomp_snapshots_load(&s, 1u) || memcmp(ram, second, RAM_SIZE) != 0) {
        return fail(mode, "load over pages an undone record holds");
    }
    fill(ram, 60, 0xee);
    fill(ram, 220, 0xee);
    if (!recomp_snapshots_load(&s, 1u) || memcmp(ram, first, RAM_SIZE) != 0) {
        return fail(mode, "load one back after a load");
    }
    ram[130 * PAGE] ^= 1u;
    if (!recomp_snapshots_save(&s) || s.records[s.newest].count != 1u) {
        return fail(mode, "a save after a load kept the load's own writes");
    }
    recomp_snapshots_free(&s);
    return 0;
}

#ifdef _WIN32
/* A failed save marks every page for hashing; with fewer pages than its
   bitmap has bits, only real pages are hashed. GetWriteWatch fails on RAM
   allocated without MEM_WRITE_WATCH, which fails the save. */
static int failed_save_hash(void)
{
    enum { SMALL_SIZE = 3 * PAGE };
    static uint8_t ram[SMALL_SIZE];
    RecompGuestSnapshots s = {0}, t = {0};
    uint64_t hash = 0u, fresh = 1u;
    bool ok = recomp_snapshots_init(&s, ram, SMALL_SIZE, true, 1u) && recomp_snapshots_hash(&s, NULL, 0u, &hash);
    ram[PAGE] = 1u;
    ok = ok && !recomp_snapshots_save(&s) && recomp_snapshots_hash(&s, NULL, 0u, &hash) &&
        recomp_snapshots_init(&t, ram, SMALL_SIZE, false, 1u) && recomp_snapshots_hash(&t, NULL, 0u, &fresh) &&
        hash == fresh;
    recomp_snapshots_free(&s);
    recomp_snapshots_free(&t);
    return ok ? 0 : fail("failed save", "hash after a failed save of three pages");
}
#endif

/* The hash of the kept spans alone is the whole-RAM hash with the rest read as zero, bit for bit. */
static int hash_ranges(void)
{
    static uint8_t ram[PAGES * PAGE];
    for (size_t i = 0u; i < sizeof ram; ++i) ram[i] = (uint8_t)(i * 2654435761u >> 13);
    /* Sorted: two spans in one page, a whole page, one wholly inside an ignored span,
       and one whose bytes all go. */
    const RecompRamRange kept[] = {{3 * PAGE + 100, 5 * PAGE + 50}, {5 * PAGE + 60, 5 * PAGE + 200},
        {9 * PAGE, 10 * PAGE}, {20 * PAGE + 8, 20 * PAGE + 16}, {30 * PAGE, 31 * PAGE}};
    const RecompRamRange own[] = {{3 * PAGE + 300, 3 * PAGE + 400}, {4 * PAGE, 5 * PAGE},
        {9 * PAGE + 4, 9 * PAGE + 8}, {20 * PAGE + 8, 20 * PAGE + 16}, {30 * PAGE, 31 * PAGE}};
    RecompRamRange ignored[16];
    size_t count = 0u, from = 0u, next_own = 0u;
    for (size_t i = 0u; i < sizeof kept / sizeof *kept; ++i) {
        if (kept[i].start > from) ignored[count++] = (RecompRamRange){from, kept[i].start};
        while (next_own < sizeof own / sizeof *own && own[next_own].start < kept[i].stop)
            ignored[count++] = own[next_own++];
        from = kept[i].stop;
    }
    ignored[count++] = (RecompRamRange){from, RAM_SIZE};
    uint64_t direct = 0u;
    if (!recomp_snapshots_hash_ranges(ram, RAM_SIZE, kept, sizeof kept / sizeof *kept, own,
            sizeof own / sizeof *own, &direct)) {
        return fail("hash ranges", "kept spans");
    }
    if (direct != fresh_hash(ram, ignored, count)) return fail("hash ranges", "differs from the whole-RAM hash");
    ram[3 * PAGE + 350] ^= 1u; /* ignored */
    ram[100 * PAGE] ^= 1u;     /* outside */
    uint64_t again = 0u;
    if (!recomp_snapshots_hash_ranges(ram, RAM_SIZE, kept, sizeof kept / sizeof *kept, own,
            sizeof own / sizeof *own, &again) || again != direct) {
        return fail("hash ranges", "a byte that is not kept changed the hash");
    }
    ram[3 * PAGE + 101] ^= 1u;
    if (!recomp_snapshots_hash_ranges(ram, RAM_SIZE, kept, sizeof kept / sizeof *kept, own,
            sizeof own / sizeof *own, &again) || again == direct) {
        return fail("hash ranges", "a kept byte did not change the hash");
    }
    const RecompRamRange past = {RAM_SIZE - 8u, RAM_SIZE + 8u};
    return recomp_snapshots_hash_ranges(ram, RAM_SIZE, &past, 1u, NULL, 0u, &again)
        ? fail("hash ranges", "a span past the end was hashed") : 0;
}

/* A reset keeps the buffers and starts the history from the current RAM. */
static int reset(void)
{
    static uint8_t ram[PAGES * PAGE];
    RecompGuestSnapshots s;
    uint64_t hash = 0u;
    if (!recomp_snapshots_init(&s, ram, sizeof ram, false, 2u)) return fail("reset", "init");
    ram[PAGE] = 1u;
    if (!recomp_snapshots_save(&s) || !recomp_snapshots_hash(&s, NULL, 0u, &hash)) return fail("reset", "save");
    uint8_t *shadow = s.shadow;
    ram[2 * PAGE] = 2u;
    recomp_snapshots_reset(&s);
    if (s.shadow != shadow || s.depth != 0u || recomp_snapshots_load(&s, 1u)) return fail("reset", "history kept");
    ram[3 * PAGE] = 3u;
    if (!recomp_snapshots_load(&s, 0u) || ram[3 * PAGE] != 0u || ram[2 * PAGE] != 2u) {
        return fail("reset", "load did not return to the reset RAM");
    }
    ram[4 * PAGE] = 4u;
    uint64_t later = 0u;
    if (!recomp_snapshots_save(&s) || !recomp_snapshots_load(&s, 1u) || ram[4 * PAGE] != 0u ||
        !recomp_snapshots_hash(&s, NULL, 0u, &later) || later != fresh_hash(ram, NULL, 0u)) {
        return fail("reset", "save and load after a reset");
    }
    recomp_snapshots_free(&s);
    return 0;
}

static size_t used_end;
static size_t test_ram_end(void) { return used_end; }

/* The shadow must equal RAM after every init and reset, though write watch lets
   them copy only listed pages, and RAM past the end in use joins when it grows. */
static int tracked_reset(void)
{
    bool write_watch = false;
    uint8_t *ram = recomp_guest_ram_allocate(RAM_SIZE, &write_watch);
    RecompGuestSnapshots s, other;
    int result = 0;
    if (ram == NULL) return fail("tracked reset", "allocate");
    fill(ram, 1u, 1u);
    used_end = RAM_SIZE / 2u;
    recomp_guest_ram_set_end(test_ram_end);
    if (!recomp_snapshots_init(&s, ram, RAM_SIZE, write_watch, 2u)) return fail("tracked reset", "init");
    if (memcmp(s.shadow, ram, RAM_SIZE) != 0) result = fail("tracked reset", "shadow after init");
    fill(ram, 2u, 2u);
    if (!recomp_snapshots_save(&s)) result = fail("tracked reset", "save");
    recomp_snapshots_pause(&s);
    fill(ram, 2u, 3u); /* listed already */
    fill(ram, 5u, 4u); /* first written between sessions */
    recomp_snapshots_reset(&s);
    if (memcmp(s.shadow, ram, RAM_SIZE) != 0) result = fail("tracked reset", "shadow after a reset");
    /* Another snapshot restarts the block's tracking, so its list misses page 6. */
    recomp_snapshots_pause(&s);
    fill(ram, 6u, 5u);
    if (!recomp_snapshots_init(&other, ram, RAM_SIZE, write_watch, 1u)) return fail("tracked reset", "other init");
    recomp_snapshots_free(&other);
    recomp_snapshots_reset(&s);
    if (memcmp(s.shadow, ram, RAM_SIZE) != 0) result = fail("tracked reset", "shadow after another's tracking");
    /* A model placed past the old end: undone to zeroes, then kept. */
    fill(ram, PAGES - 1u, 9u);
    used_end = RAM_SIZE;
    if (!recomp_snapshots_save(&s) || !recomp_snapshots_load(&s, 1u) || ram[RAM_SIZE - 1u] != 0u) {
        result = fail("tracked reset", "rewind across a grown end");
    }
    fill(ram, PAGES - 1u, 9u);
    if (!recomp_snapshots_save(&s)) result = fail("tracked reset", "save past the old end");
    ram[RAM_SIZE - 1u] = 1u;
    if (!recomp_snapshots_load(&s, 0u) || ram[RAM_SIZE - 1u] != 9u) {
        result = fail("tracked reset", "load past the old end");
    }
    recomp_guest_ram_set_end(NULL);
    recomp_snapshots_free(&s);
    recomp_guest_ram_free(ram);
    return result;
}

/* Allocate, snapshot, undo and free twice over: a freed block's tracking must
   not leak into the next, and a failed or absent tracker only costs speed. */
static int allocated(void)
{
    for (int round = 0; round < 2; ++round) {
        bool write_watch = false;
        uint8_t *ram = recomp_guest_ram_allocate(RAM_SIZE, &write_watch);
        RecompGuestSnapshots s;
        if (ram == NULL || !recomp_snapshots_init(&s, ram, RAM_SIZE, write_watch, 2u)) {
            return fail("allocated", "allocate and init");
        }
#ifdef _WIN32
        if (!s.write_watch) return fail("allocated", "Windows RAM is not watched");
#else
        if (!write_watch || !s.write_watch) return fail("allocated", "POSIX RAM is not watched");
#endif
        if (s.write_watch != write_watch) return fail("allocated", "init dropped write watch");
        fill(ram, 40, 0x41);
        fill(ram, 41, 0x42);
        if (!recomp_snapshots_save(&s) || s.records[s.newest].count != 2u) return fail("allocated", "save");
        fill(ram, 42, 0x43);
        if (!recomp_snapshots_load(&s, 1u) || ram[40 * PAGE] != 0u || ram[42 * PAGE] != 0u) {
            return fail("allocated", "load");
        }
        recomp_snapshots_free(&s);
        recomp_guest_ram_free(ram);
    }
    return 0;
}

#ifndef _WIN32
static sigjmp_buf chain_jmp;
static volatile sig_atomic_t chain_hits;
static volatile uintptr_t chain_last_addr;

static void chain_prev_handler(int sig, siginfo_t *info, void *ucontext)
{
    (void)sig;
    (void)ucontext;
    chain_hits = chain_hits + 1;
    chain_last_addr = info != NULL ? (uintptr_t)info->si_addr : 0u;
    siglongjmp(chain_jmp, 1);
}

typedef struct SimpleBarrier {
    pthread_mutex_t lock;
    pthread_cond_t cond;
    unsigned target;
    unsigned waiting;
    unsigned generation;
} SimpleBarrier;

static void barrier_init(SimpleBarrier *b, unsigned count)
{
    pthread_mutex_init(&b->lock, NULL);
    pthread_cond_init(&b->cond, NULL);
    b->target = count;
    b->waiting = 0u;
    b->generation = 0u;
}

static void barrier_destroy(SimpleBarrier *b)
{
    pthread_cond_destroy(&b->cond);
    pthread_mutex_destroy(&b->lock);
}

static void barrier_wait(SimpleBarrier *b)
{
    pthread_mutex_lock(&b->lock);
    const unsigned gen = b->generation;
    if (++b->waiting == b->target) {
        b->waiting = 0u;
        ++b->generation;
        pthread_cond_broadcast(&b->cond);
    } else {
        while (b->generation == gen) pthread_cond_wait(&b->cond, &b->lock);
    }
    pthread_mutex_unlock(&b->lock);
}

typedef struct ThreadWriter {
    uint8_t *ram;
    unsigned id;
    SimpleBarrier *barrier;
} ThreadWriter;

static void *concurrent_writer(void *arg)
{
    const ThreadWriter *w = (const ThreadWriter *)arg;
    for (unsigned round = 0u; round < 32u; ++round) {
        barrier_wait(w->barrier);
        /* Shared page: all threads race to fault on the exact same protected page. */
        const size_t shared_page = 16u + round;
        w->ram[shared_page * PAGE + w->id * 64u] = (uint8_t)(0xa0u + w->id + round);
        /* Disjoint pages per thread. */
        const size_t own_page = 64u + round * 4u + w->id;
        w->ram[own_page * PAGE + 17u] = (uint8_t)(0x40u + w->id + round);
        barrier_wait(w->barrier);
    }
    return NULL;
}

typedef struct StressWriter {
    uint8_t *ram;
    _Atomic int *stop;
    _Atomic unsigned *ready;
    uint32_t lane;
    uint32_t seed;
} StressWriter;

static void *stress_writer(void *arg)
{
    StressWriter *w = (StressWriter *)arg;
    uint32_t rng = w->seed;
    const size_t lane_pages = PAGES / 3u;
    bool signaled = false;
    while (atomic_load_explicit(w->stop, memory_order_relaxed) == 0) {
        rng = rng * 1664525u + 1013904223u;
        const size_t page = w->lane + ((rng >> 16) % lane_pages) * 3u;
        w->ram[page * PAGE + (rng & 0xfffu)] = (uint8_t)(rng ^ (rng >> 8));
        if (!signaled) {
            atomic_fetch_add_explicit(w->ready, 1u, memory_order_release);
            signaled = true;
        }
    }
    return NULL;
}

static int test_mprotect_stress(void)
{
    int result = 0;
    bool watch = false;
    uint8_t *ram = recomp_guest_ram_allocate(RAM_SIZE, &watch);
    RecompGuestSnapshots s = {0};
    if (ram == NULL || !watch || !recomp_snapshots_init(&s, ram, RAM_SIZE, watch, 2u)) {
        recomp_snapshots_free(&s);
        recomp_guest_ram_free(ram);
        return fail("mprotect", "stress init");
    }
    for (unsigned batch = 0u; result == 0 && batch < 50u; ++batch) {
        /* Writers are stopped around reset/save (guest_snapshot.h); odd batches exercise
           concurrent disarm/drain via pause() while three disjoint-lane writers fault. */
        recomp_snapshots_reset(&s);
        if (!s.mprotect_armed) {
            result = fail("mprotect", "stress reset left tracking unarmed");
            break;
        }
        _Atomic int stop = 0;
        _Atomic unsigned ready = 0u;
        StressWriter sw[3];
        pthread_t writers[3];
        unsigned started = 0u;
        for (unsigned i = 0u; i < 3u; ++i) {
            sw[i] = (StressWriter){ram, &stop, &ready, i, 0x12345678u ^ (i * 0x9e3779b9u) ^ (batch * 0x85ebca6bu)};
            if (pthread_create(&writers[i], NULL, stress_writer, &sw[i]) == 0) ++started;
            else break;
        }
        if (started < 3u) result = fail("mprotect", "stress pthread_create");
        else {
            struct timespec poll = {0, 100000}; /* 0.1 ms */
            unsigned waited = 0u;
            while (atomic_load_explicit(&ready, memory_order_acquire) < 3u && waited < 20000u) {
                nanosleep(&poll, NULL);
                ++waited;
            }
            if (atomic_load_explicit(&ready, memory_order_acquire) < 3u) {
                recomp_snapshots_pause(&s);
                result = fail("mprotect", "stress writers did not fault in time");
            } else {
                struct timespec brief = {0, 200000}; /* 0.2 ms for concurrent faults */
                nanosleep(&brief, NULL);
                if ((batch & 1u) != 0u) recomp_snapshots_pause(&s);
            }
        }
        atomic_store_explicit(&stop, 1, memory_order_release);
        while (started > 0u) pthread_join(writers[--started], NULL);
        if (result == 0 && (!recomp_snapshots_save(&s) || memcmp(s.shadow, ram, RAM_SIZE) != 0)) {
            result = fail("mprotect", "a concurrent write was never tracked");
        }
    }

    /* After stopping the writers: reset, write, save, and load must give the right bytes. */
    memset(ram, 0x22, RAM_SIZE);
    recomp_snapshots_reset(&s);
    ram[10 * PAGE + 3] = 0x99u;
    ram[200 * PAGE + 7] = 0x88u;
    if (result == 0 && !recomp_snapshots_save(&s)) result = fail("mprotect", "stress post-save");
    ram[10 * PAGE + 3] = 0x11u;
    ram[200 * PAGE + 7] = 0x22u;
    ram[50 * PAGE] = 0x33u;
    if (result == 0 && (!recomp_snapshots_load(&s, 0u) ||
        ram[10 * PAGE + 3] != 0x99u || ram[200 * PAGE + 7] != 0x88u || ram[50 * PAGE] != 0x22u)) {
        result = fail("mprotect", "stress post-load 0");
    }
    if (result == 0 && (!recomp_snapshots_load(&s, 1u) ||
        ram[10 * PAGE + 3] != 0x22u || ram[200 * PAGE + 7] != 0x22u)) {
        result = fail("mprotect", "stress post-load 1");
    }
    recomp_snapshots_free(&s);
    recomp_guest_ram_free(ram);
    return result;
}

/* Run in a fresh forked child before any test installs guest_snapshot's handler
   so the prior handler is genuinely captured at first install. */
static int test_mprotect_chain(void)
{
    const pid_t pid = fork();
    if (pid < 0) return fail("mprotect", "fork for chain test");
    if (pid != 0) {
        int status = 0;
        if (waitpid(pid, &status, 0) < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
            return fail("mprotect", "chain test child failed");
        }
        return 0;
    }

    int result = 0;
    recomp_guest_ram_force_mprotect_for_test(true);
    const size_t hpage = (size_t)sysconf(_SC_PAGESIZE);
    uint8_t *outside_none = mmap(NULL, hpage, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    uint8_t *outside_ro = mmap(NULL, hpage, PROT_READ, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (outside_none == MAP_FAILED || outside_ro == MAP_FAILED) _exit(1);

    struct sigaction prev = {0};
    prev.sa_sigaction = chain_prev_handler;
    prev.sa_flags = SA_SIGINFO;
    sigemptyset(&prev.sa_mask);
    if (sigaction(SIGSEGV, &prev, NULL) != 0) _exit(1);
#ifdef __APPLE__
    if (sigaction(SIGBUS, &prev, NULL) != 0) _exit(1);
#endif
    chain_hits = 0;
    chain_last_addr = 0u;

    bool watch = false;
    uint8_t *ram = recomp_guest_ram_allocate(RAM_SIZE, &watch);
    RecompGuestSnapshots s = {0};
    if (ram == NULL || !watch || !recomp_snapshots_init(&s, ram, RAM_SIZE, watch, 2u)) {
        result = fail("mprotect", "chain test init");
    }
    if (result == 0) {
        /* Write inside tracked guest RAM must be handled, not forwarded. */
        ram[5 * PAGE] = 0x55u;
        if (chain_hits != 0 || ram[5 * PAGE] != 0x55u) result = fail("mprotect", "tracked write chained");
    }
    if (result == 0) {
        /* Fault on PROT_NONE outside guest RAM must chain to previous handler. */
        if (sigsetjmp(chain_jmp, 1) == 0) {
            *(volatile uint8_t *)outside_none = 1u;
            result = fail("mprotect", "PROT_NONE write did not fault");
        } else if (chain_hits != 1 || chain_last_addr != (uintptr_t)outside_none) {
            result = fail("mprotect", "PROT_NONE fault did not chain cleanly");
        }
    }
    if (result == 0) {
        /* Write fault on PROT_READ outside guest RAM must also chain. */
        if (sigsetjmp(chain_jmp, 1) == 0) {
            *(volatile uint8_t *)outside_ro = 1u;
            result = fail("mprotect", "outside PROT_READ write did not fault");
        } else if (chain_hits != 2 || chain_last_addr != (uintptr_t)outside_ro) {
            result = fail("mprotect", "outside PROT_READ fault did not chain cleanly");
        }
    }
    if (result == 0) {
        /* Guest RAM run as code is no write: the previous handler gets it, not an endless retry. */
        uint8_t *const page = ram + 8 * PAGE;
        void (*code)(void);
        memcpy(&code, &page, sizeof code);
        alarm(20u);
        if (sigsetjmp(chain_jmp, 1) == 0) {
            code();
            result = fail("mprotect", "guest RAM ran as code");
        } else if (chain_hits != 3 || chain_last_addr != (uintptr_t)page) {
            result = fail("mprotect", "guest RAM run as code did not chain");
        }
        alarm(0u);
        chain_hits = 2;
    }
    if (result == 0) {
        /* Pause turns tracking off; guest RAM writes succeed and outside faults still chain. */
        recomp_snapshots_pause(&s);
        if (s.mprotect_armed) result = fail("mprotect", "pause did not disarm tracking");
        ram[6 * PAGE] = 0x66u;
        if (result == 0 && (chain_hits != 2 || ram[6 * PAGE] != 0x66u)) {
            result = fail("mprotect", "write while paused chained");
        }
        if (result == 0) {
            if (sigsetjmp(chain_jmp, 1) == 0) {
                *(volatile uint8_t *)outside_ro = 1u;
                result = fail("mprotect", "outside fault while paused did not fault");
            } else if (chain_hits != 3 || chain_last_addr != (uintptr_t)outside_ro) {
                result = fail("mprotect", "outside fault while paused did not chain");
            }
        }
    }
    if (result == 0) {
        /* Reset (rematch) re-arms tracking and tracks later writes again. */
        recomp_snapshots_reset(&s);
        if (!s.mprotect_armed) result = fail("mprotect", "reset did not re-arm tracking");
        ram[7 * PAGE] = 0x77u;
        if (result == 0 && (!recomp_snapshots_load(&s, 0u) || ram[7 * PAGE] != 0u || ram[6 * PAGE] != 0x66u)) {
            result = fail("mprotect", "load after pause and reset failed");
        }
    }
    recomp_snapshots_free(&s);
    recomp_guest_ram_free(ram);
    munmap(outside_none, hpage);
    munmap(outside_ro, hpage);
    _exit(result != 0 ? 1 : 0);
}

static int test_mprotect_tracking(void)
{
    int result = 0;
    recomp_guest_ram_force_mprotect_for_test(true);

    /* 1. Full save/load/hash suite over mprotect tracking. */
    bool watch = false;
    uint8_t *ram = recomp_guest_ram_allocate(RAM_SIZE, &watch);
    if (ram == NULL || !watch) {
        recomp_guest_ram_force_mprotect_for_test(false);
        return fail("mprotect", "allocate did not enable mprotect tracking");
    }
    result = run(ram, watch, "mprotect");
    if (result == 0) result = fused(ram, watch, "mprotect");
    recomp_guest_ram_free(ram);
    if (result != 0) {
        recomp_guest_ram_force_mprotect_for_test(false);
        return result;
    }

    /* 2. Mod window above tracked range stays writable and untouched by load;
          platform_random_bytes into tracked RAM faults cleanly instead of EFAULT. */
    ram = recomp_guest_ram_allocate(2u * RAM_SIZE, &watch);
    RecompGuestSnapshots s = {0};
    if (ram == NULL || !watch || !recomp_snapshots_init(&s, ram, RAM_SIZE, watch, 2u) ||
        !s.mprotect_watch || !s.mprotect_armed) {
        recomp_snapshots_free(&s);
        recomp_guest_ram_free(ram);
        recomp_guest_ram_force_mprotect_for_test(false);
        return fail("mprotect", "init over 2x block with tracked prefix");
    }
    /* Upper half (mod window) is outside tracked_size and stays RW. */
    ram[RAM_SIZE + PAGE] = 0x77u;
    ram[30 * PAGE] = 0x11u;
    if (!recomp_snapshots_save(&s) || s.records[s.newest].count != 1u) {
        recomp_snapshots_free(&s);
        recomp_guest_ram_free(ram);
        recomp_guest_ram_force_mprotect_for_test(false);
        return fail("mprotect", "mod window write polluted tracked save");
    }
    /* getrandom / arc4random_buf into a protected guest page must not fail with EFAULT. */
    if (!recomp_platform_random_bytes(ram + 31 * PAGE, PAGE)) {
        recomp_snapshots_free(&s);
        recomp_guest_ram_free(ram);
        recomp_guest_ram_force_mprotect_for_test(false);
        return fail("mprotect", "platform_random_bytes into protected RAM failed");
    }
    if (!recomp_snapshots_load(&s, 0u) || ram[31 * PAGE] != 0u || ram[RAM_SIZE + PAGE] != 0x77u) {
        recomp_snapshots_free(&s);
        recomp_guest_ram_free(ram);
        recomp_guest_ram_force_mprotect_for_test(false);
        return fail("mprotect", "load did not undo random write or touched mod window");
    }

    /* 3. Concurrent multi-thread faults on shared and disjoint protected pages. */
    ram[30 * PAGE] = 0u;
    SimpleBarrier barrier;
    barrier_init(&barrier, 5u);
    pthread_t threads[4];
    ThreadWriter args[4];
    for (unsigned i = 0u; i < 4u; ++i) {
        args[i] = (ThreadWriter){ram, i, &barrier};
        if (pthread_create(&threads[i], NULL, concurrent_writer, &args[i]) != 0) {
            barrier_destroy(&barrier);
            recomp_snapshots_free(&s);
            recomp_guest_ram_free(ram);
            recomp_guest_ram_force_mprotect_for_test(false);
            return fail("mprotect", "pthread_create");
        }
    }
    for (unsigned round = 0u; round < 32u; ++round) {
        recomp_snapshots_reset(&s);
        barrier_wait(&barrier);
        barrier_wait(&barrier);
        const size_t shared_page = 16u + round;
        for (unsigned i = 0u; result == 0 && i < 4u; ++i) {
            const size_t own_page = 64u + round * 4u + i;
            if (ram[shared_page * PAGE + i * 64u] != (uint8_t)(0xa0u + i + round) ||
                ram[own_page * PAGE + 17u] != (uint8_t)(0x40u + i + round)) {
                result = fail("mprotect", "multithread write did not land");
            }
        }
        if (result == 0 && !recomp_snapshots_load(&s, 0u)) result = fail("mprotect", "multithread load");
        for (unsigned i = 0u; result == 0 && i < 4u; ++i) {
            const size_t own_page = 64u + round * 4u + i;
            if (ram[shared_page * PAGE + i * 64u] != 0u || ram[own_page * PAGE + 17u] != 0u) {
                result = fail("mprotect", "multithread write was missed");
            }
        }
    }
    for (unsigned i = 0u; i < 4u; ++i) pthread_join(threads[i], NULL);
    barrier_destroy(&barrier);
    recomp_snapshots_free(&s);
    recomp_guest_ram_free(ram);
    if (result == 0) result = test_mprotect_stress();
    recomp_guest_ram_force_mprotect_for_test(false);
    return result;
}
#endif

int main(void)
{
#ifndef _WIN32
    if (test_mprotect_chain() != 0) return 1;
#endif
    /* First: only a block whose write watch never restarted has all its writes listed. */
    if (tracked_reset() != 0) return 1;
    if (hash_ranges() != 0 || reset() != 0 || allocated() != 0) return 1;
#ifdef _WIN32
    if (failed_save_hash() != 0) return 1;
#else
    if (test_mprotect_tracking() != 0) return 1;
#endif
    bool write_watch = false;
    uint8_t *ram = recomp_guest_ram_allocate(RAM_SIZE, &write_watch);
    if (ram == NULL) return fail("allocate", "guest RAM");
    int result = run(ram, write_watch, write_watch ? "write watch" : "page compare");
    if (result == 0) result = fused(ram, write_watch, write_watch ? "write watch" : "page compare");
    recomp_guest_ram_free(ram);
    if (result != 0) return result;
    /* The page-compare path runs on every host. */
    uint8_t *plain = calloc(RAM_SIZE, 1u);
    if (plain == NULL) return fail("allocate", "plain RAM");
    result = run(plain, false, "page compare");
    if (result == 0) result = fused(plain, false, "page compare");
#ifndef _WIN32
    /* Hosts without write watch compare every page even when it is asked for. */
    if (result == 0) result = run(plain, true, "write watch asked, page compare");
#endif
    free(plain);
    /* Nine pages: the stale bitmap's last byte has bits past the last page. */
    static uint8_t odd[9 * PAGE];
    RecompGuestSnapshots o = {0}, t = {0};
    uint64_t hash = 0u, fresh = 1u;
    if (result == 0 && (!recomp_snapshots_init(&o, odd, sizeof odd, false, 2u) ||
        !recomp_snapshots_hash(&o, NULL, 0u, &hash))) result = fail("nine pages", "init");
    if (result == 0) {
        fill(odd, 8u, 7u);
        if (!recomp_snapshots_save(&o) || !recomp_snapshots_hash(&o, NULL, 0u, &hash) ||
            !recomp_snapshots_init(&t, odd, sizeof odd, false, 1u) ||
            !recomp_snapshots_hash(&t, NULL, 0u, &fresh) || hash != fresh) {
            result = fail("nine pages", "hash after a save of the last page");
        }
        recomp_snapshots_free(&t);
    }
    recomp_snapshots_free(&o);
    if (result == 0) printf("guest snapshot: write watch=%d ok\n", write_watch ? 1 : 0);
    return result;
}
