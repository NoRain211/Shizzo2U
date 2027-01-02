/* Generated code's direct guest accessors (RECOMP_FIXED_RAM in runtime.h) over
   a real window: they must reach the bytes the checked host path reaches, keep
   write tracking, and stop the run on an address that has no memory. */
#include <stdio.h>

#include "guest_snapshot.h"
#include "host_diagnostics.h"
#include "recomp_types.h"
#include "stop_report.h"

enum { SNAPSHOT_SIZE = 0x04000000u };

void recomp_input_host_stop_vibration(void) {}

static int failures;

static void check(const char *what, bool ok)
{
    if (ok) return;
    fprintf(stderr, "fixed ram: %s\n", what);
    ++failures;
}

static void same_bytes(uint32_t address)
{
    /* recomp_memory is the checked path; it lives in runtime.c. */
    uint8_t *checked = recomp_memory(address, 16u);
    const RecompXmm value = {.u = {0x3f800000u, 0x80000001u, 0x7fc00000u, 0x12345678u}};

    check("one host byte", (uint8_t *)recomp_memory_u32(address) == checked);
    XMM_STORE(address, value);
    check("packed store", (memcmp)(checked, &value, 16u) == 0);
    check("float load", MEMF(address) == 1.0f && XMM_MEM(address).u[3] == 0x12345678u);
    MEM8(address + 1u) = 0xabu;
    MEM16(address + 2u) = 0xcdefu;
    check("narrow stores", *(uint32_t *)(void *)checked == 0xcdefab00u && SMEM16(address + 2u) == (int16_t)0xcdef);
    MEMD(address + 3u) = 2.5; /* guest doubles need no alignment */
    check("unaligned double", MEMD(address + 3u) == 2.5);
    MEM32(address) = 0x01020304u;
    memcpy((uintptr_t)address + 8u, (uintptr_t)address, 4u);
    memset((uintptr_t)address, 0x5a, 4u);
    check("string copies", *(uint32_t *)(void *)(checked + 8) == 0x01020304u &&
        *(uint32_t *)(void *)checked == 0x5a5a5a5au);
    memset((uintptr_t)address, 0x11, 4u);
    memset((uintptr_t)address + 4u, 0x22, 8u);
    memcpy((uintptr_t)address, (uintptr_t)address + 1u, 11u); /* overlapping, as rep movs may be */
    check("overlapping copy", MEM32(address) == 0x22111111u && MEM32(address + 8u) == 0x22222222u);
}

int main(void)
{
    static RecompMemoryRegion regions[2];
    RecompGuestSnapshots snapshots;
    bool watch = false, again = false;
    uint8_t *ram;

    recomp_install_host_diagnostics();
    for (int round = 0; round < 2; ++round) { /* free gives the whole window back */
        ram = recomp_guest_window_allocate(RECOMP_XBOX_RAM_SIZE + XBOX_STAGE_SCRATCH_SIZE, &watch);
        if (ram == NULL || (uintptr_t)ram != XBOX_RAM_HOST_BASE) {
            fprintf(stderr, "fixed ram: the window is not available\n");
            return 1;
        }
        if (round == 0) recomp_guest_ram_free(ram);
    }
    check("a used window is refused", recomp_guest_window_allocate(RECOMP_XBOX_RAM_SIZE, &again) == NULL);
    regions[0] = (RecompMemoryRegion){0u, RECOMP_XBOX_RAM_SIZE, ram};
    regions[1] = (RecompMemoryRegion){XBOX_STAGE_SCRATCH_BASE, XBOX_STAGE_SCRATCH_SIZE, ram + XBOX_STAGE_SCRATCH_BASE};
    recomp_runtime_init(regions, 2u, NULL, 0u, NULL, 0u);

    check("tracking", recomp_snapshots_init(&snapshots, ram, SNAPSHOT_SIZE, watch, 2u) && watch && snapshots.write_watch);
    MEM32(RECOMP_XBOX_CACHED_ALIAS + 0x5000u) = 1u;
    MEM32(XBOX_STAGE_SCRATCH_BASE) = 1u; /* outside the snapshot, like the mod RAM */
    check("a direct store is tracked",
        recomp_snapshots_save(&snapshots) && snapshots.records[snapshots.newest].count == 1u);
    MEM32(0x5000u) = 2u;
    check("a load undoes it", recomp_snapshots_load(&snapshots, 0u) && MEM32(0x5000u) == 1u);
    recomp_snapshots_free(&snapshots);

    same_bytes(0x1000u);
    same_bytes(RECOMP_XBOX_CACHED_ALIAS + 0x2ffcu); /* across a page */
    same_bytes(RECOMP_XBOX_PHYSICAL_ALIAS + 0x3000u);
    same_bytes(RECOMP_XBOX_RAM_SIZE - 16u);
    same_bytes(XBOX_STAGE_SCRATCH_BASE);
    same_bytes(XBOX_STAGE_SCRATCH_BASE + XBOX_STAGE_SCRATCH_SIZE - 16u);
    if (failures != 0) return 1;

    /* An APU register has no memory here. The fault stops the run under the guest address; the
       expectation turns that one stop into success. */
    recomp_stop_configure("memory:0x0e820010", NULL);
    (void)*(volatile uint32_t *)recomp_memory_u32(0xfe820010u);
    return 1;
}
