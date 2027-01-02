#ifndef DOA2U_RECOMP_SYNCTEST_H
#define DOA2U_RECOMP_SYNCTEST_H

#include "guest_snapshot.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* One piece of host or guest state copied at a frame boundary. save writes
   size bytes; restore reads them back. */
typedef struct RecompSyncTestModule {
    const char *name;
    size_t size;
    void (*save)(void *state);
    void (*restore)(const void *state);
    /* Optional comparison; NULL means memcmp. */
    bool (*equal)(const void *left, const void *right, size_t size);
    /* Optional: false when this saved state cannot be rewound faithfully. */
    bool (*restorable)(const void *saved, size_t size);
    /* Host-scheduled state that is not part of the simulation. */
    bool ignore;
    /* Optional cleanup before a saved block is reused or discarded. */
    void (*release)(void *state);
    /* Optional: release state prepared by restorable when a rewind is refused
       before restore consumes it. Safe when nothing is prepared. */
    void (*abort)(void);
} RecompSyncTestModule;

typedef enum RecompSyncTestResult {
    RECOMP_SYNCTEST_RUNNING,
    RECOMP_SYNCTEST_MATCH,
    RECOMP_SYNCTEST_MISMATCH,
    RECOMP_SYNCTEST_SKIP,
} RecompSyncTestResult;

enum { RECOMP_SYNCTEST_MAX_MODULES = 32u };

/* More than RECOMP_SYNCTEST_MAX_MODULES modules is fatal. */
void recomp_synctest_set_modules(const RecompSyncTestModule *modules, size_t count);
/* Installs the shared runtime's state table, then a title's own modules. */
void recomp_synctest_install_core_modules(const RecompSyncTestModule *extra, size_t extra_count);
/* DOA2U's table: the core one and its overlays, costumes and cloth (synctest_modules_doa2u.c). */
void recomp_synctest_install_default_modules(void);
size_t recomp_synctest_module_count(void);
/* Extra state the runner owns (its scripted input schedule). */
void recomp_synctest_set_extra_state(
    size_t size, void (*save)(void *), void (*restore)(const void *));
/* Guest RAM rewinds through page snapshots (guest_snapshot.h) rather than a
   module copy. equal, when set, skips host-scheduled ranges in the compare. */
void recomp_synctest_set_guest_ram(uint8_t *ram, size_t size, bool write_watch);
void recomp_synctest_set_ram_equal(bool (*equal)(const void *left, const void *right, size_t size));

/* RECOMP_SYNCTEST=1 checks one frame, =loop keeps checking, and
   RECOMP_SYNCTEST_FRAMES sets the replay length. */
bool recomp_synctest_enabled(void);
bool recomp_synctest_loop(void);
/* True while SyncTest is replaying a rewound window to check determinism. */
bool recomp_synctest_replaying(void);
void recomp_synctest_configure(bool enabled, unsigned frames, bool loop);
/* Call at each Swap after the frame-locked clock advances. */
RecompSyncTestResult recomp_synctest_frame(uint32_t swap_counter);

/* Rollback save points of the same modules and guest RAM, for chosen frames.
   SyncTest and the ring share the RAM write tracking, so only one of them
   may run. */
bool recomp_rollback_ring_init(size_t frames);
/* Saves the state as `frame` starts. Frames between saves need none; their
   changes fold into the next save. False drops the history; treat it as fatal. */
bool recomp_rollback_ring_save(uint32_t frame);
/* Restores the save made for `frame` and discards later ones. False, with
   nothing changed, when no kept save has that frame or it cannot be rewound;
   a guest RAM rewind that fails after the modules were restored is false too. */
bool recomp_rollback_ring_load(uint32_t frame);
/* Turns off active guest RAM write tracking when a rollback session ends,
   keeping the ring and shadow buffers allocated for a rematch. */
void recomp_rollback_ring_end(void);
/* Zeroes the guest RAM ranges SyncTest ignores (host-scheduled state). */
void recomp_synctest_mask_ignored(uint8_t *ram, size_t size);

#ifdef __cplusplus
}
#endif

#endif
