#include "synctest.h"

#include "big_xpr.h"
#include "combo_hud.h"
#include "costume_inject.h"
#include "d3d8_adapter.h"
#include "d3d8_resource_adapter.h"
#include "d3d_vblank.h"
#include "dsound_api_adapter.h"
#include "dsound_buffer_adapter.h"
#include "dsound_effects_adapter.h"
#include "fiber_adapter.h"
#include "hit_voice.h"
#include "hold_feedback.h"
#include "input_adapter.h"
#include "kernel_abi.h"
#include "multi_cloth.h"
#include "runtime.h"
#include "save_transaction.h"
#include "xapi_time_adapter.h"
#include "xbox_memory_layout.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Minimal stubs for synctest_modules.c's default module table. */
static size_t stub_size(void) { return 4u; }
static void stub_save(void *state) { memset(state, 0, 4u); }
static void stub_restore(const void *state) { (void)state; }
static bool stub_equal(const void *left, const void *right, size_t size)
{
    return memcmp(left, right, size) == 0;
}
static bool stub_restorable(const void *state) { (void)state; return true; }
static void stub_release(void *state) { (void)state; }
static void stub_abort(void) {}

size_t recomp_fiber_adapter_stack_ranges(RecompFiberStackRange *ranges, size_t capacity)
{
    (void)ranges; (void)capacity; return 0u;
}
size_t recomp_kernel_thread_stack_ranges(RecompGuestStackRange *ranges, size_t capacity)
{
    (void)ranges; (void)capacity; return 0u;
}
size_t recomp_kernel_memory_stack_ranges(RecompGuestStackRange *ranges, size_t capacity)
{
    (void)ranges; (void)capacity; return 0u;
}
void recomp_xapi_frame_clock_save(RecompFrameClockState *state) { memset(state, 0, sizeof *state); }
void recomp_xapi_frame_clock_restore(const RecompFrameClockState *state) { (void)state; }
void recomp_d3d_vblank_state_save(uint64_t *state)
{
    memset(state, 0, RECOMP_D3D_VBLANK_STATE_WORDS * sizeof *state);
}
void recomp_d3d_vblank_state_restore(const uint64_t *state) { (void)state; }
void xbox_HeapStateSave(XboxHeapState *state) { memset(state, 0, sizeof *state); }
void xbox_HeapStateRestore(const XboxHeapState *state) { (void)state; }
bool recomp_save_pending(void) { return false; }
uint32_t recomp_kernel_profile_mutations(void) { return 0u; }
unsigned recomp_kernel_host_waits(void) { return 0u; }

size_t recomp_runtime_state_size(void) { return stub_size(); }
void recomp_runtime_state_save(void *state) { stub_save(state); }
void recomp_runtime_state_restore(const void *state) { stub_restore(state); }
bool recomp_runtime_state_equal(const void *l, const void *r, size_t s) { return stub_equal(l, r, s); }
size_t recomp_fiber_adapter_state_size(void) { return stub_size(); }
void recomp_fiber_adapter_state_save(void *state) { stub_save(state); }
void recomp_fiber_adapter_state_restore(const void *state) { stub_restore(state); }
bool recomp_fiber_adapter_state_equal(const void *l, const void *r, size_t s) { return stub_equal(l, r, s); }
bool recomp_fiber_adapter_state_restorable(const void *state) { return stub_restorable(state); }
size_t recomp_kernel_thread_state_size(void) { return stub_size(); }
void recomp_kernel_thread_state_save(void *state) { stub_save(state); }
void recomp_kernel_thread_state_restore(const void *state) { stub_restore(state); }
bool recomp_kernel_thread_state_equal(const void *l, const void *r, size_t s) { return stub_equal(l, r, s); }
bool recomp_kernel_thread_state_restorable(const void *state) { return stub_restorable(state); }
size_t recomp_kernel_thread_fiber_state_size(void) { return stub_size(); }
void recomp_kernel_thread_fiber_state_save(void *state) { stub_save(state); }
void recomp_kernel_thread_fiber_state_restore(const void *state) { stub_restore(state); }
bool recomp_kernel_thread_fiber_state_restorable(const void *state) { return stub_restorable(state); }
size_t recomp_kernel_file_state_size(void) { return stub_size(); }
void recomp_kernel_file_state_save(void *state) { stub_save(state); }
void recomp_kernel_file_state_restore(const void *state) { stub_restore(state); }
bool recomp_kernel_file_state_equal(const void *l, const void *r, size_t s) { return stub_equal(l, r, s); }
bool recomp_kernel_file_state_restorable(const void *state) { return stub_restorable(state); }
void recomp_kernel_file_state_abort(void) { stub_abort(); }
size_t recomp_kernel_memory_state_size(void) { return stub_size(); }
void recomp_kernel_memory_state_save(void *state) { stub_save(state); }
void recomp_kernel_memory_state_restore(const void *state) { stub_restore(state); }
bool recomp_kernel_memory_state_equal(const void *l, const void *r, size_t s) { return stub_equal(l, r, s); }
size_t recomp_input_adapter_state_size(void) { return stub_size(); }
void recomp_input_adapter_state_save(void *state) { stub_save(state); }
void recomp_input_adapter_state_restore(const void *state) { stub_restore(state); }
static unsigned costume_cache_resets;
void recomp_costume_inject_reset_present_cache(void) { ++costume_cache_resets; }

size_t recomp_d3d8_state_size(void) { return stub_size(); }
void recomp_d3d8_state_save(void *state) { stub_save(state); }
void recomp_d3d8_state_restore(const void *state) { stub_restore(state); }
bool recomp_d3d8_state_equal(const void *l, const void *r, size_t s) { return stub_equal(l, r, s); }
size_t recomp_d3d8_resource_state_size(void) { return stub_size(); }
void recomp_d3d8_resource_state_save(void *state) { stub_save(state); }
void recomp_d3d8_resource_state_restore(const void *state) { stub_restore(state); }
bool recomp_d3d8_resource_state_equal(const void *l, const void *r, size_t s) { return stub_equal(l, r, s); }
size_t recomp_dsound_api_state_size(void) { return stub_size(); }
void recomp_dsound_api_state_save(void *state) { stub_save(state); }
void recomp_dsound_api_state_restore(const void *state) { stub_restore(state); }
size_t recomp_dsound_buffer_state_size(void) { return stub_size(); }
void recomp_dsound_buffer_state_save(void *state) { stub_save(state); }
void recomp_dsound_buffer_state_restore(const void *state) { stub_restore(state); }
bool recomp_dsound_buffer_state_equal(const void *l, const void *r, size_t s) { return stub_equal(l, r, s); }
size_t recomp_dsound_effects_state_size(void) { return stub_size(); }
void recomp_dsound_effects_state_save(void *state) { stub_save(state); }
void recomp_dsound_effects_state_restore(const void *state) { stub_restore(state); }
bool recomp_dsound_effects_state_equal(const void *l, const void *r, size_t s) { return stub_equal(l, r, s); }
bool recomp_dsound_effects_state_restorable(const void *state) { return stub_restorable(state); }
size_t recomp_combo_hud_frame_state_size(void) { return stub_size(); }
void recomp_combo_hud_frame_state_save(void *state) { stub_save(state); }
void recomp_combo_hud_frame_state_restore(const void *state) { stub_restore(state); }
size_t recomp_combo_hud_state_size(void) { return stub_size(); }
void recomp_combo_hud_state_save(void *state) { stub_save(state); }
void recomp_combo_hud_state_restore(const void *state) { stub_restore(state); }
size_t recomp_hit_voice_state_size(void) { return stub_size(); }
void recomp_hit_voice_state_save(void *state) { stub_save(state); }
void recomp_hit_voice_state_restore(const void *state) { stub_restore(state); }
size_t recomp_hold_feedback_state_size(void) { return stub_size(); }
void recomp_hold_feedback_state_save(void *state) { stub_save(state); }
void recomp_hold_feedback_state_restore(const void *state) { stub_restore(state); }
size_t recomp_big_xpr_state_size(void) { return stub_size(); }
void recomp_big_xpr_state_save(void *state) { stub_save(state); }
void recomp_big_xpr_state_restore(const void *state) { stub_restore(state); }
bool recomp_big_xpr_state_equal(const void *l, const void *r, size_t s) { return stub_equal(l, r, s); }
void recomp_big_xpr_state_release(void *state) { stub_release(state); }
bool recomp_big_xpr_state_restorable(const void *state, size_t size) { (void)size; return stub_restorable(state); }
size_t recomp_multi_cloth_state_size(void) { return stub_size(); }
void recomp_multi_cloth_state_save(void *state) { stub_save(state); }
void recomp_multi_cloth_state_restore(const void *state) { stub_restore(state); }
bool recomp_multi_cloth_state_equal(const void *l, const void *r, size_t s) { return stub_equal(l, r, s); }
bool recomp_multi_cloth_state_restorable(const void *state, size_t size)
{
    (void)state; (void)size; return true;
}
void recomp_multi_cloth_state_release(void *state) { stub_release(state); }

static unsigned char world[64];
static unsigned char extra[4];
static int failures;

static void world_save(void *state) { memcpy(state, world, sizeof world); }
static void world_restore(const void *state) { memcpy(world, state, sizeof world); }
static unsigned releases;
static void world_release(void *state) { (void)state; ++releases; }
static void extra_save(void *state) { memcpy(state, extra, sizeof extra); }
static void extra_restore(const void *state) { memcpy(extra, state, sizeof extra); }

static const RecompSyncTestModule modules[] = {
    {"world", sizeof world, world_save, world_restore},
};

static uint32_t swap_caller_stub;
uint32_t recomp_d3d8_swap_caller(void) { return swap_caller_stub; }

static int restorable_now = 1;
static unsigned char guarded[8];
static void guarded_save(void *state) { memcpy(state, guarded, sizeof guarded); }
static void guarded_restore(const void *state) { memcpy(guarded, state, sizeof guarded); }
static bool guarded_restorable(const void *state, size_t size)
{
    (void)state; (void)size;
    return restorable_now != 0;
}

static const RecompSyncTestModule skip_modules[] = {
    {"world", sizeof world, world_save, world_restore},
    {"guarded", sizeof guarded, guarded_save, guarded_restore, NULL, guarded_restorable, false, NULL, NULL},
};

static unsigned char prepared_byte;
static int prepared_rewinds;
static int prepared_restores;
static int rewind_aborts;

static void prepared_save(void *state) { *(unsigned char *)state = prepared_byte; }
static void prepared_restore(const void *state)
{
    prepared_byte = *(const unsigned char *)state;
    ++prepared_restores;
}
static bool prepared_restorable(const void *state, size_t size)
{
    (void)state; (void)size;
    ++prepared_rewinds;
    return true;
}
static void prepared_abort(void) { ++rewind_aborts; }

static const RecompSyncTestModule reject_prepared_modules[] = {
    {.name = "prepared", .size = sizeof prepared_byte, .save = prepared_save,
     .restore = prepared_restore, .restorable = prepared_restorable, .abort = prepared_abort},
    {.name = "guarded", .size = sizeof guarded, .save = guarded_save,
     .restore = guarded_restore, .restorable = guarded_restorable},
};

static const RecompSyncTestModule prepared_modules[] = {
    {.name = "prepared", .size = sizeof prepared_byte, .save = prepared_save,
     .restore = prepared_restore, .restorable = prepared_restorable, .abort = prepared_abort},
};

static void check(const char *name, bool passed)
{
    if (!passed) {
        fprintf(stderr, "FAIL %s\n", name);
        ++failures;
    }
}

static void begin(bool loop)
{
    memset(world, 0, sizeof world);
    memset(extra, 0, sizeof extra);
    recomp_synctest_set_modules(modules, 1u);
    recomp_synctest_configure(true, 1u, loop);
}

int main(void)
{
    recomp_synctest_configure(false, 1u, false);
    check("disabled", !recomp_synctest_enabled());
    check("disabled runs", recomp_synctest_frame(0u) == RECOMP_SYNCTEST_RUNNING);

    begin(false);
    world[0] = 1u;
    check("baseline", recomp_synctest_frame(1u) == RECOMP_SYNCTEST_RUNNING);
    world[0] = 2u;
    check("replay starts", recomp_synctest_frame(2u) == RECOMP_SYNCTEST_RUNNING);
    check("baseline loaded", world[0] == 1u);
    world[0] = 2u;
    check("match", recomp_synctest_frame(3u) == RECOMP_SYNCTEST_MATCH);

    begin(false);
    world[0] = 10u;
    check("baseline 2", recomp_synctest_frame(4u) == RECOMP_SYNCTEST_RUNNING);
    world[0] = 11u;
    check("replay 2", recomp_synctest_frame(5u) == RECOMP_SYNCTEST_RUNNING);
    check("baseline 2 loaded", world[0] == 10u);
    world[0] = 12u;
    check("mismatch", recomp_synctest_frame(6u) == RECOMP_SYNCTEST_MISMATCH);

    // Two-frame replay: the load rewinds both frames, then the same two run.
    memset(world, 0, sizeof world);
    recomp_synctest_set_modules(modules, 1u);
    recomp_synctest_configure(true, 2u, false);
    world[0] = 20u;
    check("two-frame baseline", recomp_synctest_frame(7u) == RECOMP_SYNCTEST_RUNNING);
    world[0] = 21u;
    check("two-frame first", recomp_synctest_frame(8u) == RECOMP_SYNCTEST_RUNNING);
    world[0] = 22u;
    check("two-frame reference", recomp_synctest_frame(9u) == RECOMP_SYNCTEST_RUNNING);
    check("two-frame rewound", world[0] == 20u);
    world[0] = 21u;
    check("two-frame replay first", recomp_synctest_frame(10u) == RECOMP_SYNCTEST_RUNNING);
    world[0] = 22u;
    check("two-frame match", recomp_synctest_frame(11u) == RECOMP_SYNCTEST_MATCH);

    // Loop mode re-arms from the matched state and keeps checking.
    begin(true);
    world[0] = 30u;
    check("loop baseline", recomp_synctest_frame(12u) == RECOMP_SYNCTEST_RUNNING);
    world[0] = 31u;
    check("loop replay", recomp_synctest_frame(13u) == RECOMP_SYNCTEST_RUNNING);
    world[0] = 31u;
    check("loop match", recomp_synctest_frame(14u) == RECOMP_SYNCTEST_MATCH);
    world[0] = 32u;
    check("loop re-armed", recomp_synctest_frame(15u) == RECOMP_SYNCTEST_RUNNING);

    // Runner-owned extra state is snapshotted with everything else.
    begin(false);
    recomp_synctest_set_extra_state(sizeof extra, extra_save, extra_restore);
    extra[0] = 0x5au;
    world[0] = 40u;
    check("extra baseline", recomp_synctest_frame(16u) == RECOMP_SYNCTEST_RUNNING);
    extra[0] = 0x77u;
    world[0] = 41u;
    check("extra replay", recomp_synctest_frame(17u) == RECOMP_SYNCTEST_RUNNING);
    check("extra rewound", extra[0] == 0x5au);
    extra[0] = 0x77u;
    world[0] = 41u;
    check("extra match", recomp_synctest_frame(18u) == RECOMP_SYNCTEST_MATCH);

    // A state that cannot be rewound is skipped, not reported as a mismatch.
    memset(world, 0, sizeof world);
    memset(guarded, 0, sizeof guarded);
    restorable_now = 1;
    recomp_synctest_set_modules(skip_modules, 2u);
    recomp_synctest_configure(true, 1u, false);
    world[0] = 50u;
    check("skip baseline", recomp_synctest_frame(19u) == RECOMP_SYNCTEST_RUNNING);
    restorable_now = 0;
    world[0] = 51u;
    check("skip detected", recomp_synctest_frame(20u) == RECOMP_SYNCTEST_SKIP);
    check("skip keeps live state", world[0] == 51u);

    // Loop mode waits out the transition, then re-arms from the live state.
    restorable_now = 1;
    recomp_synctest_configure(true, 1u, true);
    world[0] = 60u;
    check("skip loop baseline", recomp_synctest_frame(21u) == RECOMP_SYNCTEST_RUNNING);
    restorable_now = 0;
    world[0] = 61u;
    check("skip loop skip", recomp_synctest_frame(22u) == RECOMP_SYNCTEST_RUNNING);
    restorable_now = 1;
    for (uint32_t frame = 23u; frame < 82u; ++frame)
        check("skip loop waits", recomp_synctest_frame(frame) == RECOMP_SYNCTEST_RUNNING);
    check("skip loop re-armed", recomp_synctest_frame(82u) == RECOMP_SYNCTEST_RUNNING);
    check("skip loop replay", recomp_synctest_frame(83u) == RECOMP_SYNCTEST_RUNNING);
    check("skip loop match", recomp_synctest_frame(84u) == RECOMP_SYNCTEST_MATCH);

    // Present from another routine leaves a native continuation the rewind
    // cannot reach, so that frame is skipped rather than called a mismatch.
    begin(false);
    swap_caller_stub = 0x282947u;
    world[0] = 70u;
    check("caller baseline", recomp_synctest_frame(85u) == RECOMP_SYNCTEST_RUNNING);
    swap_caller_stub = 0x28284Fu;
    world[0] = 71u;
    check("caller moved skips", recomp_synctest_frame(86u) == RECOMP_SYNCTEST_SKIP);
    check("caller skip keeps live state", world[0] == 71u);

    // Guest RAM rewinds through page snapshots and is compared after the replay.
    static uint8_t guest[4u * 0x1000u];
    swap_caller_stub = 0u;
    begin(false);
    recomp_synctest_set_guest_ram(guest, sizeof guest, false);
    guest[0] = 1u;
    check("ram baseline", recomp_synctest_frame(87u) == RECOMP_SYNCTEST_RUNNING);
    guest[0x1000u] = 2u;
    check("ram replay starts", recomp_synctest_frame(88u) == RECOMP_SYNCTEST_RUNNING);
    check("ram rewound", guest[0] == 1u && guest[0x1000u] == 0u);
    guest[0x1000u] = 2u;
    check("ram match", recomp_synctest_frame(89u) == RECOMP_SYNCTEST_MATCH);
    begin(false);
    check("ram baseline 2", recomp_synctest_frame(90u) == RECOMP_SYNCTEST_RUNNING);
    guest[0x3000u] = 3u;
    check("ram replay 2", recomp_synctest_frame(91u) == RECOMP_SYNCTEST_RUNNING);
    guest[0x3000u] = 4u;
    check("ram mismatch", recomp_synctest_frame(92u) == RECOMP_SYNCTEST_MISMATCH);

    // The rollback ring keeps the newest saves, made only for some frames, and loads them by frame.
    recomp_synctest_configure(false, 1u, false);
    recomp_synctest_set_modules(modules, 1u);
    recomp_synctest_set_guest_ram(guest, sizeof guest, false);
    check("ring init", recomp_rollback_ring_init(3u));
    guest[0x3000u] = 0u;
    for (uint8_t frame = 0u; frame < 7u; ++frame) {
        world[0] = frame;
        guest[0x2000u] = frame;
        if (frame % 3u == 2u)
            guest[0x3000u] = frame; // an unsaved frame's write lands in the next save
        else
            check("ring save", recomp_rollback_ring_save(frame));
    }
    world[0] = guest[0x2000u] = 9u;
    check("ring too far back", !recomp_rollback_ring_load(0u));
    check("ring unsaved frame", !recomp_rollback_ring_load(5u) && world[0] == 9u);
    check("ring load", recomp_rollback_ring_load(4u));
    check("ring rewound", world[0] == 4u && guest[0x2000u] == 4u && guest[0x3000u] == 2u);
    check("ring dropped later saves", !recomp_rollback_ring_load(6u));
    check("ring across an unsaved frame", recomp_rollback_ring_load(1u) && world[0] == 1u &&
        guest[0x2000u] == 1u && guest[0x3000u] == 0u);
    swap_caller_stub = 0x28284Fu;
    check("ring keeps caller", !recomp_rollback_ring_load(1u) && world[0] == 1u);
    swap_caller_stub = 0u;

    // A rematch starts the ring again over the same blocks and shadow; nothing of the last session loads.
    check("ring reinit", recomp_rollback_ring_init(3u));
    check("ring reinit forgets saves", !recomp_rollback_ring_load(1u) && !recomp_rollback_ring_load(4u));
    world[0] = 50u;
    guest[0x2000u] = 50u;
    guest[0x3000u] = 9u;
    check("ring reinit first save", recomp_rollback_ring_save(10u));
    world[0] = guest[0x2000u] = 51u;
    check("ring reinit second save", recomp_rollback_ring_save(11u));
    world[0] = guest[0x2000u] = 52u;
    guest[0x3000u] = 0u;
    check("ring reinit load", recomp_rollback_ring_load(10u) && world[0] == 50u && guest[0x2000u] == 50u &&
        guest[0x3000u] == 9u);
    check("ring reinit dropped later saves", !recomp_rollback_ring_load(11u));

    // No memory for the saves: the ring refuses, and the next session with room works.
    RecompSyncTestModule huge = modules[0];
    huge.size = SIZE_MAX / 2u;
    recomp_synctest_set_modules(&huge, 1u);
    check("a ring without memory refuses", !recomp_rollback_ring_init(3u));
    recomp_synctest_set_modules(modules, 1u);
    check("a ring after a refused one", recomp_rollback_ring_init(3u) && recomp_rollback_ring_save(40u));

    const RecompSyncTestModule owned = {
        "owned", sizeof world, world_save, world_restore, NULL, NULL, false, world_release};
    recomp_synctest_set_modules(&owned, 1u);
    check("owned ring", recomp_rollback_ring_init(1u));
    for (uint32_t frame = 0u; frame < 3u; ++frame)
        check("owned save", recomp_rollback_ring_save(frame));
    check("release overwritten save", releases == 1u);
    check("release discarded future", recomp_rollback_ring_load(1u) && releases == 2u);
    check("release on rematch", recomp_rollback_ring_init(1u) && releases == 3u);
    check("save after rematch", recomp_rollback_ring_save(4u));
    recomp_synctest_set_modules(modules, 1u);
    check("release with original module", recomp_rollback_ring_init(1u) && releases == 4u);
    // A later module rejection and a refused RAM rewind release preparations.
    recomp_synctest_set_modules(reject_prepared_modules, 2u);
    recomp_synctest_configure(true, 1u, false);
    restorable_now = 1;
    prepared_rewinds = prepared_restores = rewind_aborts = 0;
    prepared_byte = guarded[0] = 80u;
    check("reject baseline", recomp_synctest_frame(93u) == RECOMP_SYNCTEST_RUNNING);
    restorable_now = 0;
    prepared_byte = guarded[0] = 81u;
    check("reject detected", recomp_synctest_frame(94u) == RECOMP_SYNCTEST_SKIP);
    check("reject keeps live state", prepared_byte == 81u && guarded[0] == 81u);
    check("reject aborts preparation", prepared_rewinds == 1 && prepared_restores == 0 &&
        rewind_aborts == 1);
    restorable_now = 1;

    // Session end pauses guest RAM tracking while keeping buffers for a rematch.
    bool alloc_watch = false;
    uint8_t *alloc_ram = recomp_guest_ram_allocate(sizeof guest, &alloc_watch);
    check("alloc ram for ring end", alloc_ram != NULL);
    if (alloc_ram != NULL) {
        recomp_synctest_set_modules(modules, 1u);
        recomp_synctest_set_guest_ram(alloc_ram, sizeof guest, alloc_watch);
        check("ring end init", recomp_rollback_ring_init(2u));
        alloc_ram[0x1000u] = 1u;
        check("ring end save 1", recomp_rollback_ring_save(0u));
        alloc_ram[0x1000u] = 2u;
        check("ring end save 2", recomp_rollback_ring_save(1u));
        recomp_rollback_ring_end();
        alloc_ram[0x2000u] = 0x5au;
        check("ring rematch init", recomp_rollback_ring_init(2u));
        check("ring rematch save 1", recomp_rollback_ring_save(0u));
        alloc_ram[0x2000u] = 0x77u;
        check("ring rematch load", recomp_rollback_ring_load(0u) && alloc_ram[0x2000u] == 0x5au);
        recomp_rollback_ring_end();
        recomp_synctest_set_guest_ram(NULL, 0u, false);
        recomp_guest_ram_free(alloc_ram);
    }

    // A successful rewind leaves the preparation for restore to consume.
    recomp_synctest_configure(false, 1u, false);
    recomp_synctest_set_modules(prepared_modules, 1u);
    recomp_synctest_set_guest_ram(guest, sizeof guest, false);
    prepared_rewinds = prepared_restores = rewind_aborts = 0;
    guest[0] = 10u;
    guest[0x1000u] = 0u;
    check("prepared ring init", recomp_rollback_ring_init(3u));
    check("prepared ring save", recomp_rollback_ring_save(20u));
    guest[0] = 11u;
    guest[0x1000u] = 20u;
    check("prepared ring save later", recomp_rollback_ring_save(21u));
    check("prepared ring load", recomp_rollback_ring_load(20u));
    check("prepared ring rewound", guest[0] == 10u && guest[0x1000u] == 0u);
    check("restore consumes preparation", prepared_rewinds == 1 && prepared_restores == 1 &&
        rewind_aborts == 0);

    // Guest RAM that cannot rewind also releases the module preparations.
    recomp_synctest_set_modules(prepared_modules, 1u);
    recomp_synctest_set_guest_ram(NULL, 0u, false);
    prepared_rewinds = prepared_restores = rewind_aborts = 0;
    check("ramless ring init", recomp_rollback_ring_init(3u));
    check("ramless ring save", recomp_rollback_ring_save(30u));
    recomp_synctest_set_guest_ram(guest, sizeof guest, false);
    check("ram refusal rejects", !recomp_rollback_ring_load(30u));
    check("ram refusal aborts preparation", prepared_rewinds == 1 && prepared_restores == 0 &&
        rewind_aborts == 1);

    // Default module table must fit with room left for future modules.
    recomp_synctest_install_default_modules();
    check("default modules leave headroom",
        recomp_synctest_module_count() > 0u &&
        recomp_synctest_module_count() < RECOMP_SYNCTEST_MAX_MODULES);

    // SyncTest-only: lens-flare visibility arrays (0xe5d728, 0xe5d748) are masked/ignored,
    // and SyncTest rewind resets costume_inject's present cache while rollback does not.
    {
        uint8_t *flare_ram = malloc(0x00e60000u);
        check("flare ram allocated", flare_ram != NULL);
        if (flare_ram != NULL) {
            memset(flare_ram, 0x5au, 0x00e60000u);
            recomp_synctest_mask_ignored(flare_ram, 0x00e60000u);
            check("flare array 0xe5d728 masked", flare_ram[0x00e5d728u] == 0u &&
                flare_ram[0x00e5d747u] == 0u);
            check("flare array 0xe5d748 masked", flare_ram[0x00e5d748u] == 0u &&
                flare_ram[0x00e5d767u] == 0u);
            check("flare neighbors kept", flare_ram[0x00e5d724u] == 0x5au &&
                flare_ram[0x00e5d768u] == 0x5au);
            free(flare_ram);
        }
        recomp_synctest_set_guest_ram(NULL, 0u, false);
        recomp_synctest_set_extra_state(0u, NULL, NULL);
        costume_cache_resets = 0u;
        recomp_synctest_configure(true, 1u, false);
        check("synctest default baseline", recomp_synctest_frame(100u) == RECOMP_SYNCTEST_RUNNING);
        check("synctest default rewind", recomp_synctest_frame(101u) == RECOMP_SYNCTEST_RUNNING);
        check("synctest rewind resets costume present cache", costume_cache_resets == 1u);

        costume_cache_resets = 0u;
        recomp_synctest_configure(false, 1u, false);
        check("rollback default ring init", recomp_rollback_ring_init(2u));
        check("rollback default ring save", recomp_rollback_ring_save(1u));
        check("rollback default ring load", recomp_rollback_ring_load(1u));
        check("rollback rewind does not reset costume present cache", costume_cache_resets == 0u);
    }

    if (failures != 0) return 1;
    puts("PASS SyncTest saves, replays and compares frame state");
    return 0;
}
