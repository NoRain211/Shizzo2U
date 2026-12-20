/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "tag_stage.h"
#include "kernel_abi.h"
#include "xbox_memory_layout.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(test) do { if (!(test)) { fprintf(stderr, "tag stage line %d: %s\n", __LINE__, #test); return 1; } } while (0)

RecompRuntime recomp_runtime;
uint8_t *recomp_fast_ram;
static uint8_t memory[0xf00000];
static uint32_t reloads, interpolation, received, tag_calls, wall_found;
static uint8_t tag_data[12], applied[12], reserve_character;
static const uint32_t packed = 0x82fe29u;

uint8_t *recomp_memory(uint32_t address, size_t width)
{
    if ((uint64_t)address + width > sizeof memory) abort();
    return memory + address;
}

uint32_t *recomp_memory_u32_checked(uint32_t address)
{
    return (uint32_t *)(void *)recomp_memory(address, 4u);
}

static uint32_t call(uint32_t address, uint32_t a, uint32_t b)
{
    recomp_runtime.registers.esp = 0x4000u;
    *recomp_memory_u32(0x4004u) = a;
    *recomp_memory_u32(0x4008u) = b;
    recomp_tag_stage_lookup_manual(address)();
    if (recomp_runtime.registers.esp != 0x4004u) abort();
    return recomp_runtime.registers.eax;
}

static uint32_t stage24_actor_calls, stage57_actor_calls;

void sub_001747F0(void)
{
    ++stage24_actor_calls;
    *recomp_memory_u32(0x8a8c78u) = 0u;
    memory[0x8a8c7cu] = 0u;
    kernel_return(0u, 0u);
}

void sub_0021F220(void)
{
    ++stage57_actor_calls;
    *recomp_memory_u32(0x8a8c78u) = 0u;
    memory[0x8a8c7cu] = 0u;
    kernel_return(0u, 0u);
}

void sub_000C5650(void)
{
    reserve_character = 27u; /* The lab's background fighter takes the reserve bank. */
    kernel_return(0u, 1u);
}
void sub_000C5D40(void) { kernel_return(0u, 0x1234u); }
void sub_0010BC40(void)
{
    /* The wall query overwrites argument 3 with the wall angle. */
    *recomp_memory_u32(recomp_runtime.registers.esp + 12u) = 0x8000u;
    kernel_return(0u, wall_found);
}
void sub_00144F70(void) { ++reloads; kernel_return(0u, 0u); }
void sub_000E6AF0(void)
{
    if (memory[0x87d49d]) ++tag_calls;
    interpolation = kernel_arg(1u);
    kernel_return(0u, interpolation);
}

static void set_position(uint32_t address, float x, float y, float z)
{
    const float p[] = {x, y, z};
    memcpy(memory + address, p, sizeof p);
}

static int at(uint32_t address, float x, float y, float z)
{
    const float p[] = {x, y, z};
    return memcmp(memory + address, p, sizeof p) == 0;
}

void sub_00102DC0(void)
{
    set_position(0x87ae34u, 4, -8, 6);
    *recomp_memory_u16(0x87ae44u) = 0x4000u;
    kernel_return(0u, 11u);
}

void sub_000FF5E0(void)
{
    memcpy(memory + kernel_arg(1u), tag_data, sizeof tag_data);
    kernel_return(0u, 12u);
}

void sub_001000B0(void)
{
    memcpy(applied, memory + kernel_arg(1u), sizeof applied);
    applied[11] &= 63u;
    kernel_return(0u, 13u);
}

void sub_00100230(void)
{
    memcpy(memory + kernel_arg(1u), &packed, 3u);
    kernel_return(0u, 0u);
}

void sub_00100310(void)
{
    received = *recomp_memory_u32(kernel_arg(1u));
    kernel_return(0u, 0u);
}

static int test_loading(void)
{
    CHECK(recomp_tag_stage_lookup_manual(0xc5650u) != NULL);
    CHECK(recomp_tag_stage_lookup_manual(0x1747f0u) != NULL);
    CHECK(recomp_tag_stage_lookup_manual(0x21f220u) != NULL);
    reserve_character = 7u;
    *recomp_memory_u32(0x8a8c78u) = 0x21u;
    memory[0x8a8c7cu] = 1u;
    memory[0x87d49d] = 1u;
    CHECK(call(0xc5650u, 24u, 0u) == 0u && reserve_character == 7u);
    CHECK(call(0x1747f0u, 0u, 0u) == 0u && stage24_actor_calls == 0u);
    CHECK(call(0x21f220u, 0u, 0u) == 0u && stage57_actor_calls == 0u);
    CHECK(*recomp_memory_u32(0x8a8c78u) == 0x21u && memory[0x8a8c7cu] == 1u);
    memory[0x87d49d] = 0u;
    memory[0x87cfa0] = 8u;
    CHECK(call(0xc5650u, 24u, 0u) == 0u && reserve_character == 7u);
    CHECK(call(0x1747f0u, 0u, 0u) == 0u && stage24_actor_calls == 0u);
    CHECK(call(0x21f220u, 0u, 0u) == 0u && stage57_actor_calls == 0u);
    CHECK(*recomp_memory_u32(0x8a8c78u) == 0x21u && memory[0x8a8c7cu] == 1u);
    memory[0x87cfa0] = 5u;
    CHECK(call(0xc5650u, 24u, 0u) == 1u && reserve_character == 27u);
    CHECK(call(0x1747f0u, 0u, 0u) == 0u && stage24_actor_calls == 1u);
    *recomp_memory_u32(0x8a8c78u) = 0x21u;
    memory[0x8a8c7cu] = 1u;
    CHECK(call(0x21f220u, 0u, 0u) == 0u && stage57_actor_calls == 1u);
    CHECK(*recomp_memory_u32(0x8a8c78u) == 0u && memory[0x8a8c7cu] == 0u);

    memory[0x87cfa4] = 15u;
    memory[0x695978 + 15] = 16u;
    memory[0x695978 + 16] = 0xfeu;
    memory[0x695978 + 51] = 0xffu;
    CHECK(call(0xc5d40u, 1u, 0u) == 0x1234u);
    memory[0x87cfa0] = 7u;
    CHECK(call(0xc5d40u, 1u, 0u) == 0x1234u);
    memory[0x87cfa0] = 8u;
    CHECK(call(0xc5d40u, 1u, 0x2000u) == XBOX_STAGE_SCRATCH_BASE);
    CHECK(*recomp_memory_u32(0x2000u) == XBOX_STAGE_SCRATCH_SIZE);
    memory[0x87cfa0] = 5u;
    memory[0x87d49d] = 1u;
    memory[0x8783a9] = 1u;
    memory[0x87cfa5] = 16u;
    CHECK(call(0xc5d40u, 1u, 0u) == XBOX_STAGE_SCRATCH_BASE);
    memory[0x87cfa5] = 51u;
    CHECK(call(0xc5d40u, 1u, 0u) == 0x1234u);
    return 0;
}

static uint32_t tag_entry(uint32_t side)
{
    *recomp_memory_u32(0x400cu) = 0x2010u;
    return call(0x10bc40u, 0x2000u, side);
}

static int test_tag_entry(void)
{
    const uint32_t entry = 0x2000u, landing = 0x2010u;
    memory[0x8783a9] = 1u;
    memory[0x87cfa5] = 16u;
    memory[0x87d49d] = 1u;
    set_position(landing, 10, -8, 3);
    set_position(0x87ae34u, 10, -8, 5);
    set_position(0x87aec8u, 8, -8, 3);
    wall_found = 1u;
    set_position(entry, 13, -4, 2);
    CHECK(tag_entry(0u) == 1u && at(entry, 13, -4, 2));
    /* Outside the floor grid, the height can be a sentinel. */
    set_position(entry, 13, 10003, 2);
    CHECK(tag_entry(0u) == 1u && at(entry, 12, -5, 3));
    set_position(entry, 9, -10, 4);
    CHECK(tag_entry(1u) == 1u && at(entry, 10, -5, 1));
    wall_found = 0u;
    CHECK(tag_entry(0u) == 1u && at(entry, 12, -5, 3));
    CHECK(tag_entry(1u) == 1u && at(entry, 10, -5, 1));
    CHECK(at(landing, 10, -8, 3));
    set_position(0x87aec8u, 10, -8, 3);
    CHECK(tag_entry(0u) == 1u && at(entry, 8, -5, 3));
    memory[0x87d49d] = 0u;
    memory[0x87cfa0] = 5u;
    CHECK(tag_entry(0u) == 0u);
    memory[0x87cfa0] = 8u;
    CHECK(tag_entry(1u) == 1u);
    memory[0x87d49d] = 1u;
    memory[0x87cfa5] = 51u;
    CHECK(tag_entry(0u) == 0u);
    return 0;
}

static int test_shift(void)
{
    set_position(0x8a8c88u, 12, 5, 23);
    CHECK(call(0x102dc0u, 1u, 0u) == 11u);
    CHECK(at(0x8a8c88u, 12, 5, 23));
    *recomp_memory_u32(0x8a8c78u) = 1u;
    set_position(0x87ae34u, 10, 4, 20);
    *recomp_memory_u16(0x87ae44u) = 0u;
    const float one = 1.0f;
    memcpy(memory + 0xe65f68u + 0x4000u * 4u, &one, 4u);
    memory[0x8a9464] = 2u;
    set_position(0x8a9454u, 9, 4, 20);
    CHECK(call(0x102dc0u, 0u, 0u) == 11u);
    CHECK(at(0x8a8c88u, 7, -7, 4) && at(0x8a9454u, 4, -8, 7));
    CHECK(*recomp_memory_u16(0x8a8cb2u) == 0x4000u && *recomp_memory_u16(0x8a9460u) == 0x4000u);
    set_position(0x87ae34u, 4, 0, 6);
    call(0x102dc0u, 0u, 0u);
    CHECK(at(0x8a8c88u, 7, -15, 4));
    return 0;
}

static int test_replay(void)
{
    CHECK(call(0xe6af0u, 1u, 0u) == 1u && !reloads);
    *recomp_memory_u16(0x8a7f00u) = 2u;
    *recomp_memory_u32(0x8a7edcu) = 0x2000u;
    *recomp_memory_u32(0x8a7c98u) = 0x2010u;
    memory[0x2000] = memory[0x2010] = 0x10u;
    memory[0x2002] = memory[0x2012] = 3u;
    memory[0x2003] = 2u;
    CHECK(call(0xe6af0u, 1u, 0u) == 0u && reloads == 1u && tag_calls == 2u);
    CHECK(memory[0x8783a9] == 0u && memory[0x87d570] == 3u && memory[0x87d571] == 2u && memory[0x87d225] == 1u);
    CHECK(call(0xe6af0u, 1u, 0u) == 1u && reloads == 1u);
    memory[0x2012] = 4u;
    CHECK(call(0xe6af0u, 1u, 0u) == 0u && reloads == 1u);
    memory[0x87d49d] = 0u;
    CHECK(call(0xe6af0u, 1u, 0u) == 1u && reloads == 1u);
    return 0;
}

static int test_stream(void)
{
    memory[0x87d49d] = 1u;
    tag_data[11] = 0x3fu;
    tag_data[10] = 0xebu;
    for (unsigned active = 0u; active < 2u; ++active) {
        memset(memory + 0x3000u, 0xabu, 78u);
        tag_data[0] = (uint8_t)active;
        tag_data[3] = active ? 0x33u : 0u;
        received = 0u;
        CHECK(call(0xff5e0u, 0x3041u, 0u) == 12u);
        uint8_t wire[77];
        memcpy(wire, memory + 0x3000u, sizeof wire);
        CHECK(call(0x1000b0u, 0x3041u, 0u) == 13u && received == packed);
        CHECK(!memcmp(tag_data, applied, sizeof applied) && memory[0x304d] == 0xabu);
        CHECK(!memcmp(wire, memory + 0x3000u, sizeof wire));
    }
    memory[0x87cfa4] = 9u;
    received = 0u;
    call(0xff5e0u, 0x3041u, 0u);
    call(0x1000b0u, 0x3041u, 0u);
    CHECK(!received && !memcmp(tag_data, memory + 0x3041u, sizeof tag_data));
    return 0;
}

int main(void)
{
    return test_loading() || test_tag_entry() || test_shift() || test_replay() || test_stream();
}
