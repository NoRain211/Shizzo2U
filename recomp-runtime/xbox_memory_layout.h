#ifndef DOAXBV_XBOX_MEMORY_LAYOUT_H
#define DOAXBV_XBOX_MEMORY_LAYOUT_H

#include <stdbool.h>
#include <stdint.h>

/* Above the retail 64 MB: runtime-owned memory for mods. The game's
   allocators and memory statistics never reach it. */
#define XBOX_MOD_RAM_BASE 0x04000000u
/* The final MiB of the retail 64 MB is reserved for bootstrap state, outside both allocators. */
#define XBOX_GUEST_ALLOC_LIMIT 0x03f00000u
/* The runner's own guest data (menu text, layouts and sprites), which
   runner_assets.c hands out at each boot; the startup stack follows it. */
#define XBOX_RUNNER_ASSET_BASE XBOX_GUEST_ALLOC_LIMIT
/* 832 KB: the main menu's custom entries, XMB categories, DOA TV sprites
   (page-aligned), every menu's text in six languages, and optional Christie
   runtime tables. The startup stack keeps about 128 KB. */
#define XBOX_RUNNER_ASSET_SIZE 0xd0000u
#define XBOX_STARTUP_STACK_BASE (XBOX_RUNNER_ASSET_BASE + XBOX_RUNNER_ASSET_SIZE)
#define XBOX_KERNEL_DATA_BASE 0x03ff0000u
#define XBOX_KERNEL_DATA_SIZE 0x1000u
#define XBOX_STARTUP_STACK_TOP (XBOX_KERNEL_DATA_BASE - 0x10u)
#define XBOX_STARTUP_THREAD_OBJECT (XBOX_KERNEL_DATA_BASE + 0x500u)
#define XBOX_STARTUP_THREAD_STACK_SLOT (XBOX_KERNEL_DATA_BASE + XBOX_KERNEL_DATA_SIZE)
/* Physical page zero is guest-owned; keep FS state in the reserved kernel page. */
#define XBOX_PCR_BASE (XBOX_KERNEL_DATA_BASE + 0x800u)
#define XBOX_PCR_SIZE 0x400u

/* Loading banks 8/9 and opening Battle Record normally borrow a 6 MiB
   stage slot. Both slots are live on a two-tier Tag or Team stage.
   Keep it above the 128 MiB guest/mod RAM window and within the 28-bit
   D3DResource_Register physical address mask. */
#define XBOX_STAGE_SCRATCH_BASE 0x08000000u
#define XBOX_STAGE_SCRATCH_SIZE 0x00600000u

/* Dedicated 4 MiB host-backed slot for Stage 2 (Survival item models,
   textures, SFX bank 7 and PRNG table) so two-tier stages keep both
   retail stage slots during offline Survival. */
#define XBOX_SURVIVAL_ITEMS_BASE 0x08600000u
#define XBOX_SURVIVAL_ITEMS_SIZE 0x00400000u

/* The runners keep guest RAM at one host address, so generated code reaches it
   with a constant and a 28-bit mask instead of a loaded base and range checks
   (recomp_memory_ram in runtime.h). The mask folds the cached and physical
   aliases onto RAM and puts stage scratch and Survival items right after it.
   The rest of the window is reserved and never mapped, with a guard for an
   access that starts at its last byte, so a device address faults instead of
   touching host memory. The address lies between the stacks and heaps that
   hosts place low (Windows: anywhere under 1 TiB; Apple Silicon: the shared
   cache at 6 GiB) and the images and mappings they place high. */
#if defined(__linux__) && defined(__aarch64__)
#define XBOX_RAM_HOST_BASE 0x2000000000ull /* kernels with 39-bit addresses end at 512 GiB */
#else
#define XBOX_RAM_HOST_BASE 0x200000000000ull
#endif
#define XBOX_RAM_HOST_GUARD 0x10000u
#define XBOX_RAM_HOST_WINDOW (0x10000000u + XBOX_RAM_HOST_GUARD)

static inline bool xbox_stage_scratch(uint32_t address)
{
    return address - XBOX_STAGE_SCRATCH_BASE < XBOX_STAGE_SCRATCH_SIZE;
}

static inline bool xbox_survival_items(uint32_t address)
{
    return address - XBOX_SURVIVAL_ITEMS_BASE < XBOX_SURVIVAL_ITEMS_SIZE;
}

static inline bool xbox_extra_stage_ram(uint32_t address)
{
    return xbox_stage_scratch(address) || xbox_survival_items(address);
}

static inline uint32_t xbox_texture_remaining(uint32_t address)
{
    if (xbox_stage_scratch(address)) return XBOX_STAGE_SCRATCH_BASE + XBOX_STAGE_SCRATCH_SIZE - address;
    if (xbox_survival_items(address)) return XBOX_SURVIVAL_ITEMS_BASE + XBOX_SURVIVAL_ITEMS_SIZE - address;
    return address < 0x08000000u ? 0x08000000u - address : 0u;
}

#ifdef __cplusplus
extern "C" {
#endif

/* Call once before allocating, after validating the image range in 64-bit arithmetic. */
bool xbox_HeapSetImageEnd(uint32_t image_end);
uint32_t xbox_HeapAlloc(uint32_t size, uint32_t alignment);
void xbox_HeapFree(uint32_t guest_address);
uint32_t xbox_HeapCheckpoint(void);
bool xbox_HeapRestore(uint32_t checkpoint);
typedef struct XboxHeapSnapshot {
    uint32_t image_bytes;
    uint32_t available_pages;
} XboxHeapSnapshot;
XboxHeapSnapshot xbox_HeapSnapshot(void);
/* Both allocator cursors, for a frame snapshot. */
typedef struct XboxHeapState {
    uint32_t base;
    uint32_t cursor;
    uint32_t contiguous_cursor;
} XboxHeapState;
void xbox_HeapStateSave(XboxHeapState *state);
void xbox_HeapStateRestore(const XboxHeapState *state);
uint32_t xbox_ContiguousAlloc(
    uint32_t size,
    uint32_t lowest_address,
    uint32_t highest_address,
    uint32_t alignment);

#ifdef __cplusplus
}
#endif

#endif
