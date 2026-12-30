/* SPDX-License-Identifier: GPL-3.0-or-later */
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
#include "guest_snapshot.h"
#include "hit_voice.h"
#include "hold_feedback.h"
#include "input_adapter.h"
#include "kernel_abi.h"
#include "multi_cloth.h"
#include "runtime.h"
#include "save_transaction.h"
#include "synctest.h"
#include "xapi_time_adapter.h"
#include "xbox_memory_layout.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include "win32_compat.h"
#endif

static int failures;

static void check(const char *name, bool ok)
{
    if (!ok) {
        fprintf(stderr, "FAIL synctest_modules: %s\n", name);
        ++failures;
    }
}

/* Tracking stubs for the 13 modules outside recomp_kernel so this test links
   the real synctest_modules.c and synctest.c without pulling in presenters or
   audio backends. Each stub owns a 32-bit value and logs save/restore order. */
enum StubModule {
    STUB_VBLANK,
    STUB_INPUT,
    STUB_D3D8,
    STUB_D3D8_RESOURCES,
    STUB_DSOUND_API,
    STUB_DSOUND_BUFFERS,
    STUB_DSOUND_EFFECTS,
    STUB_FRAME_DATA,
    STUB_COMBO_HUD,
    STUB_HIT_VOICE,
    STUB_HOLD_FEEDBACK,
    STUB_BIG_XPR,
    STUB_MULTI_CLOTH,
    STUB_COUNT
};

static uint32_t stub_live[STUB_COUNT];
static unsigned stub_saves[STUB_COUNT];
static unsigned stub_restores[STUB_COUNT];
static unsigned stub_releases[STUB_COUNT];
static unsigned restore_order[STUB_COUNT];
static unsigned restore_order_count;
static bool dsound_effects_ok = true;
static bool multi_cloth_ok = true;
static size_t big_xpr_end = XBOX_MOD_RAM_BASE;
static uint32_t swap_caller_val;

static void record_restore(unsigned id)
{
    ++stub_restores[id];
    if (restore_order_count < STUB_COUNT) restore_order[restore_order_count++] = id;
}

static void stub_save(unsigned id, void *state)
{
    ++stub_saves[id];
    memcpy(state, &stub_live[id], sizeof(uint32_t));
}

static void stub_restore(unsigned id, const void *state)
{
    memcpy(&stub_live[id], state, sizeof(uint32_t));
    record_restore(id);
}

static bool stub_equal(const void *left, const void *right, size_t size)
{
    return size == sizeof(uint32_t) && memcmp(left, right, size) == 0;
}

void recomp_d3d_vblank_state_save(uint64_t words[RECOMP_D3D_VBLANK_STATE_WORDS])
{
    ++stub_saves[STUB_VBLANK];
    memset(words, 0, RECOMP_D3D_VBLANK_STATE_WORDS * sizeof *words);
    words[0] = stub_live[STUB_VBLANK];
}

void recomp_d3d_vblank_state_restore(const uint64_t words[RECOMP_D3D_VBLANK_STATE_WORDS])
{
    stub_live[STUB_VBLANK] = (uint32_t)words[0];
    record_restore(STUB_VBLANK);
}

uint32_t recomp_d3d8_swap_caller(void) { return swap_caller_val; }

size_t recomp_input_adapter_state_size(void) { return sizeof(uint32_t); }
void recomp_input_adapter_state_save(void *s) { stub_save(STUB_INPUT, s); }
void recomp_input_adapter_state_restore(const void *s) { stub_restore(STUB_INPUT, s); }

size_t recomp_d3d8_state_size(void) { return sizeof(uint32_t); }
void recomp_d3d8_state_save(void *s) { stub_save(STUB_D3D8, s); }
void recomp_d3d8_state_restore(const void *s) { stub_restore(STUB_D3D8, s); }
bool recomp_d3d8_state_equal(const void *l, const void *r, size_t n) { return stub_equal(l, r, n); }

size_t recomp_d3d8_resource_state_size(void) { return sizeof(uint32_t); }
void recomp_d3d8_resource_state_save(void *s) { stub_save(STUB_D3D8_RESOURCES, s); }
void recomp_d3d8_resource_state_restore(const void *s) { stub_restore(STUB_D3D8_RESOURCES, s); }
bool recomp_d3d8_resource_state_equal(const void *l, const void *r, size_t n) { return stub_equal(l, r, n); }

size_t recomp_dsound_api_state_size(void) { return sizeof(uint32_t); }
void recomp_dsound_api_state_save(void *s) { stub_save(STUB_DSOUND_API, s); }
void recomp_dsound_api_state_restore(const void *s) { stub_restore(STUB_DSOUND_API, s); }

size_t recomp_dsound_buffer_state_size(void) { return sizeof(uint32_t); }
void recomp_dsound_buffer_state_save(void *s) { stub_save(STUB_DSOUND_BUFFERS, s); }
void recomp_dsound_buffer_state_restore(const void *s) { stub_restore(STUB_DSOUND_BUFFERS, s); }
bool recomp_dsound_buffer_state_equal(const void *l, const void *r, size_t n) { return stub_equal(l, r, n); }

size_t recomp_dsound_effects_state_size(void) { return sizeof(uint32_t); }
void recomp_dsound_effects_state_save(void *s) { stub_save(STUB_DSOUND_EFFECTS, s); }
void recomp_dsound_effects_state_restore(const void *s) { stub_restore(STUB_DSOUND_EFFECTS, s); }
bool recomp_dsound_effects_state_equal(const void *l, const void *r, size_t n) { return stub_equal(l, r, n); }
bool recomp_dsound_effects_state_restorable(const void *s) { (void)s; return dsound_effects_ok; }

size_t recomp_combo_hud_frame_state_size(void) { return sizeof(uint32_t); }
void recomp_combo_hud_frame_state_save(void *s) { stub_save(STUB_FRAME_DATA, s); }
void recomp_combo_hud_frame_state_restore(const void *s) { stub_restore(STUB_FRAME_DATA, s); }

size_t recomp_combo_hud_state_size(void) { return sizeof(uint32_t); }
void recomp_combo_hud_state_save(void *s) { stub_save(STUB_COMBO_HUD, s); }
void recomp_combo_hud_state_restore(const void *s) { stub_restore(STUB_COMBO_HUD, s); }

size_t recomp_hit_voice_state_size(void) { return sizeof(uint32_t); }
void recomp_hit_voice_state_save(void *s) { stub_save(STUB_HIT_VOICE, s); }
void recomp_hit_voice_state_restore(const void *s) { stub_restore(STUB_HIT_VOICE, s); }

void recomp_costume_inject_reset_present_cache(void) {}

size_t recomp_hold_feedback_state_size(void) { return sizeof(uint32_t); }
void recomp_hold_feedback_state_save(void *s) { stub_save(STUB_HOLD_FEEDBACK, s); }
void recomp_hold_feedback_state_restore(const void *s) { stub_restore(STUB_HOLD_FEEDBACK, s); }

size_t recomp_big_xpr_ram_end(void) { return big_xpr_end; }
size_t recomp_big_xpr_state_size(void) { return sizeof(uint32_t); }
void recomp_big_xpr_state_save(void *s) { stub_save(STUB_BIG_XPR, s); }
void recomp_big_xpr_state_restore(const void *s) { stub_restore(STUB_BIG_XPR, s); }

size_t recomp_multi_cloth_state_size(void) { return sizeof(uint32_t); }
void recomp_multi_cloth_state_save(void *s) { stub_save(STUB_MULTI_CLOTH, s); }
void recomp_multi_cloth_state_restore(const void *s) { stub_restore(STUB_MULTI_CLOTH, s); }
bool recomp_multi_cloth_state_equal(const void *l, const void *r, size_t n) { return stub_equal(l, r, n); }
bool recomp_multi_cloth_state_restorable(const void *s, size_t n) { (void)s; (void)n; return multi_cloth_ok; }
void recomp_multi_cloth_state_release(void *s) { (void)s; ++stub_releases[STUB_MULTI_CLOTH]; }

static uint32_t guest_create_file(const char *path, uint32_t access, uint32_t disposition)
{
    const uint32_t stack = 0x20000u, str = 0x20100u, ansi = 0x20200u;
    const uint32_t attrs = 0x20220u, iosb = 0x20240u, out = 0x20260u;
    const uint32_t len = (uint32_t)strlen(path);
    memcpy(recomp_memory(str, len + 1u), path, len + 1u);
    *recomp_memory_u32(ansi) = len | (len << 16u);
    *recomp_memory_u32(ansi + 4u) = str;
    *recomp_memory_u32(attrs + 4u) = ansi;
    const uint32_t args[] = {0u, out, access, attrs, iosb, 0u, 0u, 3u, disposition, 0u};
    memcpy(recomp_memory(stack, sizeof args), args, sizeof args);
    recomp_runtime.registers.esp = stack;
    recomp_kernel_file(190u)(); /* NtCreateFile */
    return recomp_runtime.registers.eax == 0u ? *recomp_memory_u32(out) : 0u;
}

static void test_default_table_and_profile_guard(void)
{
    /* The game's 64 MiB plus the models big_xpr.c keeps above them. */
    const size_t ram_size = RECOMP_XBOX_RAM_SIZE;
    bool ww = false;
    uint8_t *ram = recomp_guest_ram_allocate(ram_size, &ww);
    check("alloc ram", ram != NULL);
    if (ram == NULL) return;
    memset(ram, 0, ram_size);

    const RecompMemoryRegion region = {0u, ram_size, ram};
    recomp_runtime_init(&region, 1u, NULL, 0u, NULL, 0u);
    check("heap init", xbox_HeapSetImageEnd(0x100000u));
    recomp_fiber_adapter_reset();
    recomp_kernel_file_reset();
    recomp_xapi_frame_clock_set_enabled(true);

    recomp_synctest_install_default_modules();
    recomp_synctest_set_guest_ram(ram, ram_size, ww);
    check("ring init default modules", recomp_rollback_ring_init(4u));

    /* Seed real kernel/runtime state and all 13 external stub modules. */
    recomp_runtime.registers.ebx = 0x12345678u;
    recomp_runtime.xmm[2].u[1] = 0x9abcdef0u;
    const uint64_t saved_qpc = recomp_xapi_performance_counter();
    const uint32_t kept_pool = recomp_kernel_allocate_pool(0x1000u);
    check("kept pool alloc", kept_pool != 0u);
    const uint32_t saved_heap = xbox_HeapCheckpoint();
    for (unsigned i = 0u; i < STUB_COUNT; ++i) {
        stub_live[i] = 0x1000u + i;
        stub_saves[i] = stub_restores[i] = stub_releases[i] = 0u;
    }

    check("default ring save 0", recomp_rollback_ring_save(0u));
    for (unsigned i = 0u; i < STUB_COUNT; ++i)
        check("stub saved in default table", stub_saves[i] == 1u);

    /* Scramble live state across real modules and every stub module. */
    recomp_runtime.registers.ebx = 0xdeadbeefu;
    recomp_runtime.xmm[2].u[1] = 0x0badf00du;
    recomp_xapi_frame_clock_advance();
    check("clock advanced", recomp_xapi_performance_counter() != saved_qpc);
    const uint32_t extra_heap = xbox_HeapAlloc(0x2000u, 0x1000u);
    check("heap advanced", extra_heap != 0u && xbox_HeapCheckpoint() != saved_heap);
    const uint32_t extra_pool = recomp_kernel_allocate_pool(0x2000u);
    check("extra pool alloc", extra_pool != 0u);
    for (unsigned i = 0u; i < STUB_COUNT; ++i) stub_live[i] = 0x99990000u + i;

    restore_order_count = 0u;
    check("default ring load 0", recomp_rollback_ring_load(0u));
    check("cpu rewound", recomp_runtime.registers.ebx == 0x12345678u &&
        recomp_runtime.xmm[2].u[1] == 0x9abcdef0u);
    check("clock rewound", recomp_xapi_performance_counter() == saved_qpc);
    check("heap rewound (G01)", xbox_HeapCheckpoint() == saved_heap);
    for (unsigned i = 0u; i < STUB_COUNT; ++i) {
        check("stub restored (G02/G03/all)", stub_restores[i] == 1u && stub_live[i] == 0x1000u + i);
    }
    check("all stubs in restore order", restore_order_count == STUB_COUNT);
    for (unsigned i = 0u; i < STUB_COUNT && restore_order_count == STUB_COUNT; ++i)
        check("restore follows forward table order (G06)", restore_order[i] == i);

    /* A model block above the retail 64 MiB rewinds page by page once a frame
       has loaded one: strand vertices written in place, and a load that takes
       the whole block over. */
    big_xpr_end = XBOX_MOD_RAM_BASE + 2u * RECOMP_BIG_XPR_MAX_DATA;
    uint8_t *const block = ram + XBOX_MOD_RAM_BASE + RECOMP_BIG_XPR_MAX_DATA;
    memset(block, 0x5a, 0x300000u);
    check("save over a loaded model", recomp_rollback_ring_save(1u));
    block[0x123456] = 0x77u;
    check("save over moved vertices", recomp_rollback_ring_save(2u));
    memset(block, 0xa5, 0x300000u);
    check("rewind to moved vertices", recomp_rollback_ring_load(2u) && block[0] == 0x5au &&
        block[0x123456] == 0x77u && block[0x2fffff] == 0x5au);
    check("rewind to the loaded model", recomp_rollback_ring_load(1u) && block[0x123456] == 0x5au);

    /* Module restorable hooks refuse unsafe rewinds. */
    dsound_effects_ok = false;
    check("dsound_effects refuses rewind", !recomp_rollback_ring_load(0u));
    dsound_effects_ok = true;
    multi_cloth_ok = false;
    check("multi_cloth refuses rewind", !recomp_rollback_ring_load(0u));
    multi_cloth_ok = true;

    /* G05: a rewind across a profile write must be refused by save_storage. */
    char temp[MAX_PATH], root[MAX_PATH], path[MAX_PATH + 96];
    const DWORD tlen = GetTempPathA(MAX_PATH, temp);
    if (tlen != 0u && tlen < MAX_PATH && GetTempFileNameA(temp, "rsm", 0u, root) &&
        remove(root) == 0 && CreateDirectoryA(root, NULL)) {
        const char *saved_root = recomp_disc_root_path;
        recomp_disc_root_path = root;
        /* Profile creates need an existing parent, as on the console. */
        static const char *const dirs[] = {"", "/partition1", "/partition1/UDATA",
            "/partition1/UDATA/54430006"};
        for (unsigned i = 0u; i < sizeof dirs / sizeof *dirs; ++i) {
            snprintf(path, sizeof path, "%s/.recomp-storage%s", root, dirs[i]);
            check("profile folder created", CreateDirectoryA(path, NULL) != 0);
        }
        check("save before profile write", recomp_rollback_ring_save(1u));
        const uint32_t prof = guest_create_file(
            "\\Device\\Harddisk0\\partition1\\UDATA\\54430006\\prof.bin",
            GENERIC_READ | GENERIC_WRITE, 0u /* FILE_SUPERSEDE */);
        check("profile file created", prof != 0u);
        if (prof != 0u) check("profile file closed", recomp_kernel_close_file(prof, 0u) == 0u);
        check("rewind over profile write refused (G05)", !recomp_rollback_ring_load(1u));

        /* A snapshot taken while a save transaction is pending is also unrestorable. */
        check("save journal initializes", recomp_save_initialize(root));
        check("save transaction begins", recomp_save_begin(1u));
        check("save during pending transaction", recomp_rollback_ring_save(2u));
        check("save transaction commits", recomp_save_end(1u, true));
        check("rewind into pending save transaction refused (G05)", !recomp_rollback_ring_load(2u));

        recomp_kernel_file_reset();
        recomp_disc_root_path = saved_root;
        snprintf(path, sizeof path, "%s/.recomp-storage/partition1/UDATA/54430006/prof.bin", root);
        remove(path);
        snprintf(path, sizeof path, "%s/.recomp-storage/partition1/UDATA/54430006", root);
        RemoveDirectoryA(path);
        snprintf(path, sizeof path, "%s/.recomp-storage/partition1/UDATA", root);
        RemoveDirectoryA(path);
        snprintf(path, sizeof path, "%s/.recomp-storage/partition1", root);
        RemoveDirectoryA(path);
        snprintf(path, sizeof path, "%s/.recomp-storage/save-undo-v1/lock", root);
        remove(path);
        snprintf(path, sizeof path, "%s/.recomp-storage/save-undo-v1", root);
        RemoveDirectoryA(path);
        snprintf(path, sizeof path, "%s/.recomp-storage", root);
        RemoveDirectoryA(path);
        RemoveDirectoryA(root);
    } else {
        check("temp root for profile write guard", false);
    }

    /* G04: QPC bookkeeping ranges must be masked and ignored by SyncTest ram_equal. */
    memset(ram + 0xdf378fu, 0x5a, 0x32u);
    memset(ram + 0xa9480fu, 0x5a, 0x62u);
    recomp_synctest_mask_ignored(ram, ram_size);
    bool qpc_zeroed = ram[0xdf378fu] == 0x5au && ram[0xdf37c0u] == 0x5au &&
        ram[0xa9480fu] == 0x5au && ram[0xa94870u] == 0x5au;
    for (uint32_t a = 0xdf3790u; a < 0xdf37c0u; ++a) qpc_zeroed &= ram[a] == 0u;
    for (uint32_t a = 0xa94810u; a < 0xa94870u; ++a) qpc_zeroed &= ram[a] == 0u;
    check("mask_ignored zeroes QPC bookkeeping ranges only (G04)", qpc_zeroed);

    /* Exercise ram_equal through recomp_synctest_frame: differing QPC bytes match,
       while a differing byte right outside the QPC range mismatches. */
    recomp_synctest_configure(true, 1u, false);
    check("synctest qpc baseline", recomp_synctest_frame(1u) == RECOMP_SYNCTEST_RUNNING);
    ram[0xdf3790u] = 0x11u;
    ram[0xa94810u] = 0x33u;
    check("synctest qpc replay starts", recomp_synctest_frame(2u) == RECOMP_SYNCTEST_RUNNING);
    ram[0xdf3790u] = 0x22u;
    ram[0xa94810u] = 0x44u;
    check("synctest ignores QPC bookkeeping differences (G04)",
        recomp_synctest_frame(3u) == RECOMP_SYNCTEST_MATCH);

    recomp_synctest_configure(true, 1u, false);
    check("synctest non-qpc baseline", recomp_synctest_frame(4u) == RECOMP_SYNCTEST_RUNNING);
    ram[0xdf378fu] = 0x11u;
    check("synctest non-qpc replay starts", recomp_synctest_frame(5u) == RECOMP_SYNCTEST_RUNNING);
    ram[0xdf378fu] = 0x22u;
    check("synctest catches byte beside QPC range",
        recomp_synctest_frame(6u) == RECOMP_SYNCTEST_MISMATCH);

    /* Release callbacks fire on ring reinit. */
    check("ring reinit releases owned snapshots", recomp_rollback_ring_init(4u) &&
        stub_releases[STUB_MULTI_CLOTH] > 0u);

    recomp_synctest_configure(false, 1u, false);
    recomp_synctest_set_guest_ram(NULL, 0u, false);
    recomp_xapi_frame_clock_set_enabled(false);
    recomp_guest_ram_free(ram);
}

/* Minimal two-module order probe plus ring edge cases through synctest.h (G06, G07, G10, G16, G17). */
static uint32_t pair_val[2];
static unsigned pair_restore_seq[2];
static unsigned pair_restore_len;

static void pair_save_0(void *s) { memcpy(s, &pair_val[0], 4u); }
static void pair_save_1(void *s) { memcpy(s, &pair_val[1], 4u); }
static void pair_restore_0(const void *s)
{
    memcpy(&pair_val[0], s, 4u);
    if (pair_restore_len < 2u) pair_restore_seq[pair_restore_len++] = 0u;
}
static void pair_restore_1(const void *s)
{
    memcpy(&pair_val[1], s, 4u);
    if (pair_restore_len < 2u) pair_restore_seq[pair_restore_len++] = 1u;
}

static void test_ring_edge_cases(void)
{
    const RecompSyncTestModule pair[2] = {
        {"first", 4u, pair_save_0, pair_restore_0},
        {"second", 4u, pair_save_1, pair_restore_1},
    };
    const size_t size = 4u * RECOMP_SNAPSHOT_PAGE_SIZE;
    bool ww = false;
    uint8_t *ram = recomp_guest_ram_allocate(size, &ww);
    check("ring edge ram alloc", ram != NULL);
    if (ram == NULL) return;
    memset(ram, 0, size);

    recomp_synctest_configure(false, 1u, false);
    recomp_synctest_set_modules(pair, 2u);
    recomp_synctest_set_guest_ram(ram, size, ww);
    check("ring edge init", recomp_rollback_ring_init(2u));

    /* G06: forward restore order for custom module table too. */
    pair_val[0] = 10u; pair_val[1] = 20u;
    ram[0] = 0x11u;
    check("g06 save 0", recomp_rollback_ring_save(0u));
    pair_val[0] = 99u; pair_val[1] = 88u;
    ram[0] = 0x12u;
    check("g06 save 1", recomp_rollback_ring_save(1u));
    pair_restore_len = 0u;
    check("g06 load 0", recomp_rollback_ring_load(0u));
    check("g06 forward order", pair_restore_len == 2u &&
        pair_restore_seq[0] == 0u && pair_restore_seq[1] == 1u &&
        pair_val[0] == 10u && pair_val[1] == 20u && ram[0] == 0x11u);

    /* G07: reusing the ring across sessions must reset RAM tracking/shadow.
       Write a new baseline between sessions and clear write-watch tracking
       (as SyncTest does when sharing the RAM block); without ring_ram_reset_due,
       session 2's first save skips the unwatched page and restores session 1's byte. */
    ram[0] = 0x22u;
    RecompGuestSnapshots clear_watch;
    check("reset tracking probe init", recomp_snapshots_init(&clear_watch, ram, size, ww, 1u));
    recomp_snapshots_free(&clear_watch);
    check("g07 ring reinit", recomp_rollback_ring_init(2u));
    check("g07 session 2 save 0", recomp_rollback_ring_save(0u));
    ram[0] = 0x33u;
    check("g07 session 2 load 0", recomp_rollback_ring_load(0u));
    check("g07 restored session 2 baseline (not stale session 1 shadow)", ram[0] == 0x22u);

    /* G10: ring holds frames + 1 saves (max rewind back == frames). */
    check("g10 reinit(2)", recomp_rollback_ring_init(2u));
    for (uint32_t f = 0u; f <= 2u; ++f) {
        ram[0] = (uint8_t)(0x40u + f);
        check("g10 save", recomp_rollback_ring_save(f));
    }
    ram[0] = 0xffu;
    check("g10 load at max depth back==2", recomp_rollback_ring_load(0u) && ram[0] == 0x40u);
    for (uint32_t f = 1u; f <= 3u; ++f) {
        ram[0] = (uint8_t)(0x50u + f);
        check("g10 fill past capacity", recomp_rollback_ring_save(f));
    }
    check("g10 evicted frame rejected", !recomp_rollback_ring_load(0u));
    check("g10 oldest kept frame loads", recomp_rollback_ring_load(1u) && ram[0] == 0x51u);

    /* G16: zero-depth load (loading newest saved frame) must keep ring_count exact:
       older kept frames remain loadable and previously discarded future frames stay gone. */
    check("g16 init(3)", recomp_rollback_ring_init(3u));
    for (uint32_t f = 10u; f <= 14u; ++f) {
        ram[0] = (uint8_t)f;
        check("g16 save", recomp_rollback_ring_save(f));
    }
    check("g16 step back to 13", recomp_rollback_ring_load(13u) && ram[0] == 13u);
    ram[0] = 0xeeu;
    check("g16 zero-depth load 13", recomp_rollback_ring_load(13u) && ram[0] == 13u);
    check("g16 discarded frame 14 stays gone", !recomp_rollback_ring_load(14u));
    check("g16 oldest kept frame 11 still loadable", recomp_rollback_ring_load(11u) && ram[0] == 11u);

    /* G17: a failed RAM save drops prior history (ring_count == 1), so an older
       slot cannot be loaded even if RAM checks are later bypassed. */
    uint8_t unaligned[100] = {0};
    recomp_synctest_set_guest_ram(unaligned, sizeof unaligned, false);
    check("g17 init(3)", recomp_rollback_ring_init(3u));
    check("g17 first failed save", !recomp_rollback_ring_save(20u));
    check("g17 second failed save", !recomp_rollback_ring_save(21u));
    recomp_synctest_set_guest_ram(NULL, 0u, false);
    check("g17 stale slot 20 rejected", !recomp_rollback_ring_load(20u));
    check("g17 newest baseline 21 loadable", recomp_rollback_ring_load(21u));

    recomp_guest_ram_free(ram);
}

int main(void)
{
    test_default_table_and_profile_guard();
    test_ring_edge_cases();
    if (failures != 0) return 1;
    puts("PASS SyncTest default module table, profile guard and ring edge cases");
    return 0;
}
