/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "runtime.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int recomp_kernel_device_test(void);
int recomp_kernel_crypto_test(void);
int recomp_kernel_file_test(void);
int recomp_kernel_memory_test(void);
int recomp_kernel_rtl_test(void);
int recomp_kernel_thread_test(void);
int recomp_kernel_video_test(void);
int recomp_flag_macro_test(void);
int recomp_sse_semantics_test(void);

static int check_runtime(const char *name, bool ok)
{
    if (!ok) fprintf(stderr, "runtime state: %s\n", name);
    return ok ? 1 : 0;
}

/* Save, scramble every CPU/FPU/SSE/flag/dispatch field, restore, and compare. */
static int test_runtime_state_round_trip(void)
{
    const size_t size = recomp_runtime_state_size();
    uint8_t *saved = malloc(size), *other = malloc(size), *backup = malloc(size);
    int passed = check_runtime("alloc", saved != NULL && other != NULL && backup != NULL);
    if (!passed) goto done;
    recomp_runtime_state_save(backup);

    recomp_runtime.registers = (RecompRegisters){
        0x11111111u, 0x22222222u, 0x33333333u, 0x44444444u,
        0x55555555u, 0x66666666u, 0x77777777u, 0x88888888u,
    };
    for (unsigned i = 0u; i < 8u; ++i) {
        for (unsigned j = 0u; j < 4u; ++j) recomp_runtime.xmm[i].u[j] = 0x1000u + i * 16u + j;
        recomp_runtime.mmx[i].q = 0xfeedface00000000ull | i;
        recomp_runtime.fpu_stack[i] = 1.25 + (double)i;
    }
    recomp_runtime.fpu_top = 5u;
    recomp_runtime.fpu_control_word = 0x027fu;
    recomp_runtime.fpu_compare = -1;
    recomp_runtime.fpu_status_cc = 0x4100u;
    recomp_runtime.direction_flag = 1;
    recomp_runtime.arithmetic_flags = 0x000008c5u;
    recomp_last_dispatch_address = 0x00123456u;

    memset(saved, 0xaa, size);
    memset(other, 0x55, size);
    recomp_runtime_state_save(saved);
    recomp_runtime_state_save(other);
    passed &= check_runtime("dirty buffers compare equal", recomp_runtime_state_equal(saved, other, size));
    passed &= check_runtime("wrong size rejected", !recomp_runtime_state_equal(saved, other, size - 1u));

    /* Single-field changes in non-eax/esp fields must break equal. */
    recomp_runtime.registers.ebx ^= 1u;
    recomp_runtime_state_save(other);
    passed &= check_runtime("equal detects ebx", !recomp_runtime_state_equal(saved, other, size));
    recomp_runtime.registers.ebx ^= 1u;

    recomp_runtime.xmm[3].u[2] ^= 1u;
    recomp_runtime_state_save(other);
    passed &= check_runtime("equal detects xmm", !recomp_runtime_state_equal(saved, other, size));
    recomp_runtime.xmm[3].u[2] ^= 1u;

    recomp_runtime.fpu_stack[4] += 1.0; /* popped */
    recomp_runtime_state_save(other);
    passed &= check_runtime("equal ignores popped x87", recomp_runtime_state_equal(saved, other, size));
    recomp_runtime.fpu_stack[4] -= 1.0;

    recomp_runtime.fpu_stack[5] += 1.0;
    recomp_runtime_state_save(other);
    passed &= check_runtime("equal detects live x87", !recomp_runtime_state_equal(saved, other, size));
    recomp_runtime.fpu_stack[5] -= 1.0;

    recomp_runtime.fpu_top = 2u;
    recomp_runtime_state_save(other);
    passed &= check_runtime("equal detects fpu_top", !recomp_runtime_state_equal(saved, other, size));
    recomp_runtime.fpu_top = 5u;

    recomp_runtime.arithmetic_flags ^= 0x40u;
    recomp_runtime_state_save(other);
    passed &= check_runtime("equal detects arithmetic_flags", !recomp_runtime_state_equal(saved, other, size));
    recomp_runtime.arithmetic_flags ^= 0x40u;

    recomp_last_dispatch_address = 0x00654321u;
    recomp_runtime_state_save(other);
    passed &= check_runtime("equal detects last_dispatch_address", !recomp_runtime_state_equal(saved, other, size));

    /* Scramble every live field, then restore saved. */
    recomp_runtime.registers = (RecompRegisters){
        0x99999999u, 0xaaaaaaaau, 0xbbbbbbbbu, 0xccccccccu,
        0xddddddddu, 0xeeeeeeeeu, 0xffffffffu, 0x01020304u,
    };
    for (unsigned i = 0u; i < 8u; ++i) {
        for (unsigned j = 0u; j < 4u; ++j) recomp_runtime.xmm[i].u[j] = 0xdead0000u + i * 16u + j;
        recomp_runtime.mmx[i].q = 0x0102030405060708ull ^ i;
        recomp_runtime.fpu_stack[i] = -99.5 - (double)i;
    }
    recomp_runtime.fpu_top = 1u;
    recomp_runtime.fpu_control_word = 0x0c7fu;
    recomp_runtime.fpu_compare = 1;
    recomp_runtime.fpu_status_cc = 0x0100u;
    recomp_runtime.direction_flag = 0;
    recomp_runtime.arithmetic_flags = 0x00000001u;
    recomp_last_dispatch_address = 0x00fedcbau;

    recomp_runtime_state_restore(saved);
    passed &= check_runtime("eax..esp restored",
        recomp_runtime.registers.eax == 0x11111111u &&
        recomp_runtime.registers.ecx == 0x22222222u &&
        recomp_runtime.registers.edx == 0x33333333u &&
        recomp_runtime.registers.ebx == 0x44444444u &&
        recomp_runtime.registers.esi == 0x55555555u &&
        recomp_runtime.registers.edi == 0x66666666u &&
        recomp_runtime.registers.ebp == 0x77777777u &&
        recomp_runtime.registers.esp == 0x88888888u);
    for (unsigned i = 0u; i < 8u; ++i) {
        for (unsigned j = 0u; j < 4u; ++j)
            passed &= check_runtime("xmm restored", recomp_runtime.xmm[i].u[j] == 0x1000u + i * 16u + j);
        passed &= check_runtime("mmx restored", recomp_runtime.mmx[i].q == (0xfeedface00000000ull | i));
        passed &= check_runtime("fpu_stack restored", recomp_runtime.fpu_stack[i] == 1.25 + (double)i);
    }
    passed &= check_runtime("fpu_top restored", recomp_runtime.fpu_top == 5u);
    passed &= check_runtime("fpu_control_word restored", recomp_runtime.fpu_control_word == 0x027fu);
    passed &= check_runtime("fpu_compare restored", recomp_runtime.fpu_compare == -1);
    passed &= check_runtime("fpu_status_cc restored", recomp_runtime.fpu_status_cc == 0x4100u);
    passed &= check_runtime("direction_flag restored", recomp_runtime.direction_flag == 1);
    passed &= check_runtime("arithmetic_flags restored", recomp_runtime.arithmetic_flags == 0x000008c5u);
    passed &= check_runtime("last_dispatch_address restored", recomp_last_dispatch_address == 0x00123456u);

    recomp_runtime_state_save(other);
    passed &= check_runtime("restored saves equal", recomp_runtime_state_equal(saved, other, size));
    recomp_runtime_state_restore(backup);
done:
    free(saved);
    free(other);
    free(backup);
    return passed;
}

int main(void)
{
    int passed = recomp_kernel_device_test();
    passed &= recomp_kernel_crypto_test();
    passed &= recomp_kernel_file_test();
    passed &= recomp_kernel_memory_test();
    passed &= recomp_kernel_rtl_test();
    passed &= recomp_kernel_thread_test();
    passed &= recomp_kernel_video_test();
    passed &= recomp_flag_macro_test();
    passed &= recomp_sse_semantics_test();
    passed &= test_runtime_state_round_trip();
    return passed ? 0 : 1;
}
