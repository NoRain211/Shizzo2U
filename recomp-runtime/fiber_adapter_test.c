/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "fiber_adapter.h"
#include "native_fiber.h"
#include "xbox_memory_layout.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    TLS_INDEX = 0x00f2a4c0u,
    TLS_SLOTS = 0x00f30000u,
    TLS_BLOCK = 0x00f30100u,
    ENTRY_ESP = 0x00f31000u,
    FIBER_ENTRY = 0x000b5570u,
    STACK_SIZE = 0x3000u,
};

static uint8_t memory[RECOMP_XBOX_RAM_SIZE];
static int passed = 1;
static uint32_t entry_count;
static uint32_t task_passes; /* a count the task keeps on its native stack */

static void check(const char *field, uint32_t actual, uint32_t expected)
{
    if (actual == expected) return;
    fprintf(stderr, "fiber adapter: %s was 0x%08x, expected 0x%08x\n", field, actual, expected);
    passed = 0;
}

static uint32_t call(uint32_t address, uint32_t count, const uint32_t *arguments)
{
    uint32_t *stack = recomp_memory_u32(ENTRY_ESP);
    stack[0] = 0x0010abcdu;
    for (uint32_t i = 0u; i < count; ++i) stack[i + 1u] = arguments[i];
    recomp_runtime.registers.esp = ENTRY_ESP;
    recomp_fiber_lookup_manual(address)();
    check("caller ESP", recomp_runtime.registers.esp, ENTRY_ESP + 4u + count * 4u);
    return recomp_runtime.registers.eax;
}

/* A guest task: checks its parameter and TLS publication, then yields back. */
static void test_fiber_entry(void)
{
    const uint32_t esp = recomp_runtime.registers.esp;
    const uint32_t handle = recomp_fiber_adapter_model()->current_handle;
    check("entry parameter", *recomp_memory_u32(esp + 4u), 0x22222222u);
    volatile uint32_t passes = 0u;
    for (;;) {
        ++entry_count;
        task_passes = ++passes;
        check("task TLS fiber", *recomp_memory_u32(TLS_BLOCK + 0xcu), handle);
        recomp_runtime.registers.ebx = 0x12345678u;
        *recomp_memory_u32(XBOX_PCR_BASE) = 0x87654321u;
        recomp_runtime.registers.esp = esp - 8u;
        *recomp_memory_u32(esp - 4u) = TLS_BLOCK + 0x10u;
        recomp_fiber_lookup_manual(RECOMP_XAPI_SWITCH_TO_FIBER)();
        check("task resumed ESP", recomp_runtime.registers.esp, esp);
        check("task resumed EBX", recomp_runtime.registers.ebx, 0x12345678u);
        check("task resumed SEH", *recomp_memory_u32(XBOX_PCR_BASE), 0x87654321u);
    }
}

int main(void)
{
    const RecompMemoryRegion region = {0u, sizeof memory, memory};
    const RecompFunctionEntry functions[] = {{FIBER_ENTRY, test_fiber_entry}};
    recomp_runtime_init(&region, 1u, NULL, 0u, functions, 1u);
    check("heap", xbox_HeapSetImageEnd(0x01000000u), 1u);
    recomp_fiber_adapter_reset();
    *recomp_memory_u32(XBOX_PCR_BASE) = 0xffffffffu;
    *recomp_memory_u32(XBOX_PCR_BASE + 4u) = TLS_SLOTS;
    *recomp_memory_u32(TLS_INDEX) = 1u;
    *recomp_memory_u32(TLS_SLOTS + 4u) = TLS_BLOCK;
    *recomp_memory_u32(0x00010130u) = 0x5000u;

    /* Save before ConvertThreadToFiber (converted_thread == false) so we can
       verify restore clears converted_thread (allowing ConvertThreadToFiber
       again) and save preserves converted_thread == true (allowing CreateFiber). */
    const size_t state_size = recomp_fiber_adapter_state_size();
    void *unconverted = calloc(1u, state_size);
    void *converted = calloc(1u, state_size);
    if (unconverted == NULL || converted == NULL) return 1;
    recomp_fiber_adapter_state_save(unconverted);

    uint32_t arguments[3] = {0xabcdef01u};
    const uint32_t main_fiber = call(RECOMP_XAPI_CONVERT_THREAD_TO_FIBER, 1u, arguments);
    check("main fiber is TLS block +0x10", main_fiber, TLS_BLOCK + 0x10u);
    check("main fiber data", *recomp_memory_u32(main_fiber), 0xabcdef01u);
    check("main fiber published", *recomp_memory_u32(TLS_BLOCK + 0xcu), main_fiber);

    /* Save after conversion and restore into the live converted state: if save
       dropped converted_thread, CreateFiber below stops with create-context. */
    recomp_fiber_adapter_state_save(converted);
    recomp_fiber_adapter_state_restore(converted);
    free(converted);

    arguments[0] = 0u; arguments[1] = FIBER_ENTRY; arguments[2] = 0x11111111u;
    const uint32_t first = call(RECOMP_XAPI_CREATE_FIBER, 3u, arguments);
    check("XBE default stack size", *recomp_memory_u32(first + 4u) - *recomp_memory_u32(first + 8u), 0x5000u);
    const uint32_t checkpoint = xbox_HeapCheckpoint();
    arguments[0] = first;
    call(RECOMP_XAPI_DELETE_FIBER, 1u, arguments);
    *recomp_memory_u32(*recomp_memory_u32(first + 8u) + 0x100u) = 0xdeadbeefu;

    arguments[0] = STACK_SIZE; arguments[1] = FIBER_ENTRY; arguments[2] = 0x22222222u;
    const uint32_t second = call(RECOMP_XAPI_CREATE_FIBER, 3u, arguments);
    check("stack slot reused", second, first);
    check("guest heap unchanged", xbox_HeapCheckpoint(), checkpoint);
    check("reused stack cleared", *recomp_memory_u32(*recomp_memory_u32(second + 8u) + 0x100u), 0u);
    check("object parameter", *recomp_memory_u32(second), 0x22222222u);

    for (uint32_t i = 1u; i <= 2u; ++i) {
        arguments[0] = second;
        recomp_runtime.registers.ebx = 0xabcdef12u;
        call(RECOMP_XAPI_SWITCH_TO_FIBER, 1u, arguments);
        check("task ran and yielded", entry_count, i);
        check("main EBX", recomp_runtime.registers.ebx, 0xabcdef12u);
        check("main SEH", *recomp_memory_u32(XBOX_PCR_BASE), 0xffffffffu);
        check("main TLS fiber", *recomp_memory_u32(TLS_BLOCK + 0xcu), main_fiber);
    }
    check("thread context", recomp_fiber_thread_context(), main_fiber);
    /* A snapshot rewinds a delete; the parked context resumes in place. */
    void *saved = malloc(recomp_fiber_adapter_state_size());
    if (saved == NULL) return 1;
    recomp_fiber_adapter_state_save(saved);
    arguments[0] = second;
    call(RECOMP_XAPI_DELETE_FIBER, 1u, arguments);
    recomp_fiber_adapter_state_restore(saved);
    free(saved);
    arguments[0] = second;
    call(RECOMP_XAPI_SWITCH_TO_FIBER, 1u, arguments);
    check("task resumed after rewind", entry_count, 3u);
    check("main after rewind", *recomp_memory_u32(TLS_BLOCK + 0xcu), main_fiber);

    /* A snapshot also takes back what the task ran since: its native stack rewinds with it. */
    saved = malloc(recomp_fiber_adapter_state_size());
    if (saved == NULL) return 1;
    recomp_fiber_adapter_state_save(saved);
    check("state is restorable", recomp_fiber_adapter_state_restorable(saved), 1u);
    arguments[0] = second;
    call(RECOMP_XAPI_SWITCH_TO_FIBER, 1u, arguments);
    check("task ran on", task_passes, 4u);
    recomp_fiber_adapter_state_restore(saved);
    free(saved);
    arguments[0] = second;
    call(RECOMP_XAPI_SWITCH_TO_FIBER, 1u, arguments);
    check("task's stack rewound", task_passes, 4u);

    /* SyncTest compares the x87 slots a parked fiber still uses, not popped ones. */
    static const struct { double popped, live; uint32_t equal; } x87[] = {
        {1.0, 2.0, 1u}, {3.0, 2.0, 1u}, {1.0, 4.0, 0u}};
    void *states[2] = {calloc(1u, state_size), calloc(1u, state_size)};
    if (states[0] == NULL || states[1] == NULL) return 1;
    for (uint32_t i = 0u; i < 3u; ++i) {
        recomp_runtime.fpu_top = 7u;
        recomp_runtime.fpu_stack[6] = x87[i].popped;
        recomp_runtime.fpu_stack[7] = x87[i].live;
        arguments[0] = second;
        call(RECOMP_XAPI_SWITCH_TO_FIBER, 1u, arguments);
        recomp_fiber_adapter_state_save(states[i != 0u]);
        if (i == 0u) recomp_fiber_adapter_state_save(states[1]);
        check("x87 compare", recomp_fiber_adapter_state_equal(states[0], states[1], state_size), x87[i].equal);
    }
    free(states[0]);
    free(states[1]);

    arguments[0] = second;
    call(RECOMP_XAPI_DELETE_FIBER, 1u, arguments);
    /* Switch off the fiber thread context (current_host_fiber == NULL) and
       restore the pre-conversion snapshot: converted_thread must return to
       false so ConvertThreadToFiber succeeds again. */
    recomp_fiber_thread_restore(0u);
    recomp_fiber_adapter_state_restore(unconverted);
    free(unconverted);
    arguments[0] = 0x13579bdfu;
    check("reconvert after restoring unconverted state",
        call(RECOMP_XAPI_CONVERT_THREAD_TO_FIBER, 1u, arguments), TLS_BLOCK + 0x10u);
    recomp_fiber_adapter_reset();
    if (passed) puts("PASS XAPI 5849 fibers: create, delete reuse, switch/yield, TLS and SEH");
    return passed ? 0 : 1;
}
