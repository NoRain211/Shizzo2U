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
static uint32_t ready_calls, follow_calls, enter_calls, root_motion_calls, swap_calls, swap_seen_flags;
static uint8_t tag_data[12], applied[12], reserve_character, enter_seen_hold[2];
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

static uint32_t stage24_actor_calls, stage57_actor_calls, survival_shift_calls;

void recomp_survival_stage_on_tier_shift(void)
{
    ++survival_shift_calls;
}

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

void sub_0010A9C0(void)
{
    ++ready_calls;
    kernel_return(0u, 1u);
}

void sub_001027B0(void)
{
    ++follow_calls;
    kernel_return(0u, 0u);
}

void sub_0010E830(void)
{
    ++enter_calls;
    enter_seen_hold[0] = memory[0xdf3c6cu];
    enter_seen_hold[1] = memory[0xdf3c6du];
    kernel_return(0u, 0u);
}

void sub_000F0740(void)
{
    ++root_motion_calls;
    const uint32_t actor = kernel_arg(1u);
    const float snapped = -20.0f;
    memcpy(memory + actor + 0x14u, &snapped, sizeof snapped);
    kernel_return(0u, 0u);
}

void sub_000F1C00(void)
{
    ++swap_calls;
    const uint32_t actor = *recomp_memory_u32(0x8a9730u) == 1u ? 0x8a8498u : 0x8a8c78u;
    swap_seen_flags = *recomp_memory_u32(actor);
    *recomp_memory_u32(actor) |= 3u;
    memory[actor + 4u] = 1u;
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
    memory[0x87cfa0] = 6u;
    CHECK(call(0xc5650u, 24u, 0u) == 0u && reserve_character == 7u);
    CHECK(call(0x1747f0u, 0u, 0u) == 0u && stage24_actor_calls == 0u);
    CHECK(call(0x21f220u, 0u, 0u) == 0u && stage57_actor_calls == 0u);
    CHECK(*recomp_memory_u32(0x8a8c78u) == 0x21u && memory[0x8a8c7cu] == 1u);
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
    memory[0x87cfa0] = 6u;
    CHECK(call(0xc5d40u, 1u, 0x2000u) == XBOX_STAGE_SCRATCH_BASE);
    CHECK(*recomp_memory_u32(0x2000u) == XBOX_STAGE_SCRATCH_SIZE);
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
    memory[0x87cfa0] = 6u;
    CHECK(tag_entry(1u) == 1u);
    memory[0x87cfa0] = 8u;
    CHECK(tag_entry(1u) == 1u);
    memory[0x87d49d] = 1u;
    memory[0x87cfa5] = 51u;
    CHECK(tag_entry(0u) == 0u);
    return 0;
}

static int test_shift(void)
{
    survival_shift_calls = 0u;
    memory[0x87cfa0] = 5u;
    set_position(0x8a8c88u, 12, 5, 23);
    CHECK(call(0x102dc0u, 1u, 0u) == 11u);
    CHECK(survival_shift_calls == 0u);
    CHECK(at(0x8a8c88u, 12, 5, 23));
    *recomp_memory_u32(0x8a8c78u) = 1u;
    set_position(0x87ae34u, 10, 4, 20);
    *recomp_memory_u16(0x87ae44u) = 0u;
    const float one = 1.0f;
    memcpy(memory + 0xe65f68u + 0x4000u * 4u, &one, 4u);
    memory[0x8a9464] = 2u;
    set_position(0x8a9454u, 9, 4, 20);
    memory[0x87cfa0] = 6u;
    CHECK(call(0x102dc0u, 0u, 0u) == 11u);
    CHECK(survival_shift_calls == 1u);
    memory[0x87cfa0] = 5u;
    CHECK(at(0x8a8c88u, 7, -7, 4) && at(0x8a9454u, 4, -8, 7));
    CHECK(*recomp_memory_u16(0x8a8cb2u) == 0x4000u && *recomp_memory_u16(0x8a9460u) == 0x4000u);
    set_position(0x87ae34u, 4, 0, 6);
    call(0x102dc0u, 0u, 0u);
    CHECK(at(0x8a8c88u, 7, -15, 4));

    /* TAG_ACTOR_ALT active alone (TAG_ACTOR == 0) shifts both TAG_ACTOR_ALT
       and TAG_POSE, without touching inactive TAG_ACTOR. */
    *recomp_memory_u32(0x8a8c78u) = 0u;
    set_position(0x8a8c88u, 1, 2, 3);
    *recomp_memory_u32(0x8a8498u) = 1u;
    set_position(0x8a84a8u, 12, 5, 23);
    *recomp_memory_u16(0x8a84d0u) = 0u;
    *recomp_memory_u16(0x8a84d2u) = 0u;
    memory[0x8a9464] = 2u;
    set_position(0x8a9454u, 9, 4, 20);
    *recomp_memory_u16(0x8a9460u) = 0u;
    set_position(0x87ae34u, 10, 4, 20);
    *recomp_memory_u16(0x87ae44u) = 0u;
    CHECK(call(0x102dc0u, 0u, 0u) == 11u);
    CHECK(at(0x8a8c88u, 1, 2, 3));
    CHECK(at(0x8a84a8u, 7, -7, 4) && at(0x8a9454u, 4, -8, 7));
    CHECK(*recomp_memory_u16(0x8a84d0u) == 0x4000u && *recomp_memory_u16(0x8a84d2u) == 0x4000u);
    CHECK(*recomp_memory_u16(0x8a9460u) == 0x4000u);

    /* TAG_POSE active alone (both actors inactive) shifts only TAG_POSE. */
    *recomp_memory_u32(0x8a8498u) = 0u;
    set_position(0x8a84a8u, 5, 6, 7);
    memory[0x8a9464] = 2u;
    set_position(0x8a9454u, 9, 4, 20);
    *recomp_memory_u16(0x8a9460u) = 0u;
    set_position(0x87ae34u, 10, 4, 20);
    *recomp_memory_u16(0x87ae44u) = 0u;
    CHECK(call(0x102dc0u, 0u, 0u) == 11u);
    CHECK(at(0x8a8c88u, 1, 2, 3) && at(0x8a84a8u, 5, 6, 7));
    CHECK(at(0x8a9454u, 4, -8, 7) && *recomp_memory_u16(0x8a9460u) == 0x4000u);

    /* Both TAG_ACTOR and TAG_ACTOR_ALT active simultaneously shift once; an
       immediate no-op call (before == after, turn == 0) does not double-shift. */
    *recomp_memory_u32(0x8a8c78u) = 1u;
    *recomp_memory_u32(0x8a8498u) = 1u;
    set_position(0x8a8c88u, 12, 5, 23);
    *recomp_memory_u16(0x8a8cb0u) = 0u;
    *recomp_memory_u16(0x8a8cb2u) = 0u;
    set_position(0x8a84a8u, 12, 5, 23);
    *recomp_memory_u16(0x8a84d0u) = 0u;
    *recomp_memory_u16(0x8a84d2u) = 0u;
    memory[0x8a9464] = 2u;
    set_position(0x8a9454u, 9, 4, 20);
    *recomp_memory_u16(0x8a9460u) = 0u;
    set_position(0x87ae34u, 10, 4, 20);
    *recomp_memory_u16(0x87ae44u) = 0u;
    CHECK(call(0x102dc0u, 0u, 0u) == 11u);
    CHECK(at(0x8a8c88u, 7, -7, 4) && at(0x8a84a8u, 7, -7, 4) && at(0x8a9454u, 4, -8, 7));
    CHECK(*recomp_memory_u16(0x8a8cb0u) == 0x4000u && *recomp_memory_u16(0x8a84d0u) == 0x4000u);
    CHECK(*recomp_memory_u16(0x8a9460u) == 0x4000u);
    CHECK(call(0x102dc0u, 0u, 0u) == 11u);
    CHECK(at(0x8a8c88u, 7, -7, 4) && at(0x8a84a8u, 7, -7, 4) && at(0x8a9454u, 4, -8, 7));
    CHECK(*recomp_memory_u16(0x8a8cb0u) == 0x4000u && *recomp_memory_u16(0x8a84d0u) == 0x4000u);
    CHECK(*recomp_memory_u16(0x8a9460u) == 0x4000u);

    /* Non-Tag match leaves TAG_ACTOR_ALT and TAG_POSE untouched. */
    memory[0x87d49d] = 0u;
    set_position(0x87ae34u, 10, 4, 20);
    *recomp_memory_u16(0x87ae44u) = 0u;
    CHECK(call(0x102dc0u, 0u, 0u) == 11u);
    CHECK(at(0x8a84a8u, 7, -7, 4) && at(0x8a9454u, 4, -8, 7));
    memory[0x87d49d] = 1u;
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

static int test_ko_fall_softlock(void)
{
    /* KO'd fighter knocked off a slope/cliff before partner entry in Tag or
       Team Battle must finish the fall before partner swap fires. */
    memset(memory, 0, sizeof memory);
    ready_calls = follow_calls = enter_calls = 0u;
    memory[0x8783a9u] = 0u;
    memory[0x87cfa4u] = 0x1fu; /* Forest (non-original tag stage) */
    memory[0x87d570u] = 4u;    /* Forest slope area */
    memory[0x87d49du] = 1u;    /* Tag match */
    memory[0x878394u] = 3u;    /* battle phase 3: partner entry wait */
    *recomp_memory_u32(0xdf38c4u) = 0xffffffffu;

    /* Clean flat ground: passes through to retail tag_swap_fighters_ready. */
    CHECK(call(0x10a9c0u, 0u, 0u) == 1u && ready_calls == 1u);

    /* Active fall state / fall phase / airborne flag all defer swap. */
    memory[0x87d225u] = 1u;
    CHECK(call(0x10a9c0u, 0u, 0u) == 0u && ready_calls == 1u);
    memory[0x87d225u] = 0u;
    *recomp_memory_u32(0xdf38c4u) = 3u;
    CHECK(call(0x10a9c0u, 0u, 0u) == 0u && ready_calls == 1u);
    *recomp_memory_u32(0xdf38c4u) = 0xffffffffu;
    memory[0x87af18u] = 1u; /* side 1 fall airborne flag */
    CHECK(call(0x10a9c0u, 0u, 0u) == 0u && ready_calls == 1u);
    memory[0x87af18u] = 0u;

    /* Non-fall danger-wall KO (FIGHTER_DANGER set, no fall state/phase/air)
       must NOT stall partner entry. */
    memory[0xdf3bf1u] = 1u;
    CHECK(call(0x10a9c0u, 0u, 0u) == 1u && ready_calls == 2u);
    memory[0xdf3bf1u] = 0u;

    /* Team Battle (mode 8, tag flag 0) defers during fall too. */
    memory[0x87d49du] = 0u;
    memory[0x87cfa0u] = 8u;
    memory[0x87d225u] = 1u;
    CHECK(call(0x10a9c0u, 0u, 0u) == 0u && ready_calls == 2u);

    /* Retail tag stages pass through untouched. */
    memory[0x87cfa4u] = 9u;
    CHECK(call(0x10a9c0u, 0u, 0u) == 1u && ready_calls == 3u);

    /* Reverse-KO / double-KO: winner fell (side 0 danger=2) while KO'd side 1
       (life=0) stayed on the upper tier in phase 3. Settle side 1 so 0x1018e0
       can clear FALL_STATE, then clear side 1's floor hold on partner entry. */
    memory[0x87cfa4u] = 0x39u; /* Great Wall */
    memory[0x87d570u] = 0u;
    memory[0x87d49du] = 1u;
    memory[0x87cfa0u] = 5u;
    memory[0x878394u] = 3u;
    memory[0x87d225u] = 1u;
    *recomp_memory_u32(0xdf38c4u) = 3u;
    *recomp_memory_u16(0x87ae54u) = 120u; /* side 0 alive */
    *recomp_memory_u16(0x87aee8u) = 0u;   /* side 1 KO'd */
    memory[0xdf3bf0u] = 2u; /* side 0 landed */
    memory[0xdf3bf1u] = 0u; /* side 1 still above */
    memory[0x87af18u] = 0u;
    *recomp_memory_u16(0x87aef8u) = 0x12u;
    memory[0x87af22u] = 1u;
    CHECK(call(0x1027b0u, 1u, 0u) == 0u && follow_calls == 0u);
    CHECK(memory[0xdf3bf1u] == 2u && memory[0xdf3c6du] == 1u);
    CHECK(*recomp_memory_u16(0x87aef8u) == 0xffffu && memory[0x87af22u] == 0u);

    /* Alive side 0 still passes through to retail follow check. */
    memory[0xdf3bf0u] = 0u;
    CHECK(call(0x1027b0u, 0u, 0u) == 0u && follow_calls == 1u);

    /* Stage-readiness and round-phase gates on upper-tier KO settlement. */
    memory[0xdf3bf0u] = 2u;
    memory[0xdf3bf1u] = 0u;
    memory[0xdf3c6du] = 0u;
    *recomp_memory_u32(0xdf38c4u) = 1u; /* FALL_PHASE < 2: not ready */
    CHECK(call(0x1027b0u, 1u, 0u) == 0u && follow_calls == 2u);
    CHECK(memory[0xdf3bf1u] == 0u && memory[0xdf3c6du] == 0u);
    memory[0x87cfa4u] = 0x21u; /* Stage 0x21 area 3 requires FALL_PHASE >= 4 */
    memory[0x87d570u] = 3u;
    *recomp_memory_u32(0xdf38c4u) = 3u;
    CHECK(call(0x1027b0u, 1u, 0u) == 0u && follow_calls == 3u);
    CHECK(memory[0xdf3bf1u] == 0u && memory[0xdf3c6du] == 0u);
    *recomp_memory_u32(0xdf38c4u) = 4u;
    CHECK(call(0x1027b0u, 1u, 0u) == 0u && follow_calls == 3u);
    CHECK(memory[0xdf3bf1u] == 2u && memory[0xdf3c6du] == 1u);

    /* Phase 5 (round end) passes through to retail 0x102a60 handling. */
    memory[0x878394u] = 5u;
    memory[0xdf3bf1u] = 0u;
    memory[0xdf3c6du] = 0u;
    CHECK(call(0x1027b0u, 1u, 0u) == 0u && follow_calls == 4u);
    CHECK(memory[0xdf3bf1u] == 0u && memory[0xdf3c6du] == 0u);

    /* Double-KO in phase 3: both life == 0, side 0 fell, side 1 stayed above;
       settling side 1 and entering both partners clears both floor holds. */
    memory[0x878394u] = 3u;
    *recomp_memory_u16(0x87ae54u) = 0u;
    *recomp_memory_u16(0x87aee8u) = 0u;
    memory[0xdf3bf0u] = 2u;
    memory[0xdf3bf1u] = 0u;
    memory[0xdf3c6cu] = 1u;
    memory[0xdf3c6du] = 0u;
    CHECK(call(0x1027b0u, 1u, 0u) == 0u && follow_calls == 4u);
    CHECK(memory[0xdf3bf1u] == 2u && memory[0xdf3c6du] == 1u);

    /* Partner entry step clears 0xdf3c6c and stale edge/danger flags before
       sub_0010E830 queries floor height, leaving the non-entering side intact. */
    memory[0xdf3c6cu] = 1u;
    memory[0xdf3c6du] = 1u;
    memory[0xdf3bf0u] = 1u;
    memory[0xdf3bf1u] = 1u;
    memory[0x87ae74u] = 3u;
    memory[0x87af08u] = 3u;
    memory[0x87ae84u] = 1u;
    memory[0x87af18u] = 1u;
    memory[0xdf3c60u] = 1u;
    memory[0xdf3c61u] = 1u;
    memory[0xdf3a20u] = 5u;
    memory[0xdf3a21u] = 5u;
    memory[0xdf3a90u] = 3u;
    memory[0xdf3a91u] = 3u;
    memory[0x879bfdu] = 2u; /* only side 1 entering */
    CHECK(call(0x10e830u, 0u, 0u) == 0u && enter_calls == 1u);
    CHECK(enter_seen_hold[0] == 1u && enter_seen_hold[1] == 0u);
    CHECK(memory[0xdf3bf0u] == 1u && memory[0xdf3bf1u] == 0u);
    CHECK(memory[0x87ae74u] == 3u && memory[0x87af08u] == 0u);
    CHECK(memory[0x87ae84u] == 1u && memory[0x87af18u] == 0u);
    CHECK(memory[0xdf3c60u] == 1u && memory[0xdf3c61u] == 0u);
    CHECK(memory[0xdf3a20u] == 5u && memory[0xdf3a21u] == 0u);
    CHECK(memory[0xdf3a90u] == 3u && memory[0xdf3a91u] == 0u);
    memory[0xdf3c6cu] = 1u;
    memory[0xdf3c6du] = 1u;
    memory[0x879bfdu] = 3u; /* double-KO: both sides entering */
    CHECK(call(0x10e830u, 0u, 0u) == 0u && enter_calls == 2u);
    CHECK(enter_seen_hold[0] == 0u && enter_seen_hold[1] == 0u);
    CHECK(memory[0xdf3bf0u] == 0u && memory[0xdf3bf1u] == 0u);
    CHECK(memory[0x87ae74u] == 0u && memory[0x87af08u] == 0u);
    CHECK(memory[0xdf3a90u] == 0u && memory[0xdf3a91u] == 0u);
    return 0;
}

static int test_dual_kick_tag_drop(void)
{
    /* Dual-kick tag throw across a non-slope drop must not interrupt the
       active fighter into jump-down before the tag-throw swap finishes, must
       keep TAG_ACTOR on the upper tier until its side drops, and must not
       leave a jump-down move or stale 0x20 hold flag frozen in TAG_ACTOR. */
    memset(memory, 0, sizeof memory);
    follow_calls = root_motion_calls = swap_calls = 0u;
    memory[0x87d49du] = 1u;    /* Tag match */
    memory[0x8783a9u] = 0u;
    memory[0x87cfa4u] = 0x0bu; /* Great Opera (balcony area 0 = non-slope) */
    memory[0x87d570u] = 0u;
    memory[0x87d225u] = 1u;
    *recomp_memory_u32(0xdf38c4u) = 3u;
    memory[0xdf3c34u] = 1u;    /* side 0 tag throw pending */
    memory[0xdf3bf0u] = 0u;    /* side 0 still on upper tier */
    memory[0xdf3bf1u] = 2u;    /* opponent landed below */
    *recomp_memory_u16(0x87ae64u) = 0x55u;
    memory[0x87ae8eu] = 1u;

    /* Non-slope drop with pending tag throw: defer follow jump. */
    CHECK(call(0x1027b0u, 0u, 0u) == 0u && follow_calls == 0u);
    CHECK(*recomp_memory_u16(0x87ae64u) == 0xffffu && memory[0x87ae8eu] == 0u);

    /* Slope/stairs control (Great Opera area 1): passes through to retail. */
    memory[0x87d570u] = 1u;
    CHECK(call(0x1027b0u, 0u, 0u) == 0u && follow_calls == 1u);

    /* Once tag throw clears (0xdf3c34 == 0), non-slope follow jump runs. */
    memory[0x87d570u] = 0u;
    memory[0xdf3c34u] = 0u;
    CHECK(call(0x1027b0u, 0u, 0u) == 0u && follow_calls == 2u);

    /* TAG_ACTOR root motion preserves upper-tier Y while side hasn't landed. */
    memory[0x8a8c7du] = 0u; /* side 0 owns TAG_ACTOR */
    const float upper_y = 12.5f;
    memcpy(memory + 0x8a8c8cu, &upper_y, sizeof upper_y);
    CHECK(call(0xf0740u, 0x8a8c78u, 0u) == 0u && root_motion_calls == 1u);
    float after_y = 0.0f;
    memcpy(&after_y, memory + 0x8a8c8cu, sizeof after_y);
    CHECK(after_y == upper_y);

    /* Once side 0 lands (danger == 2), TAG_ACTOR snaps to lower floor normally. */
    memory[0xdf3bf0u] = 2u;
    CHECK(call(0xf0740u, 0x8a8c78u, 0u) == 0u && root_motion_calls == 2u);
    memcpy(&after_y, memory + 0x8a8c8cu, sizeof after_y);
    CHECK(after_y == -20.0f);

    /* TAG_ACTOR_ALT root motion also preserves upper-tier Y using its own
       side byte (TAG_ACTOR_ALT+5) until that side lands (danger == 2) or
       FALL_STATE clears. */
    memory[0x8a849du] = 1u; /* side 1 owns TAG_ACTOR_ALT */
    memory[0xdf3bf1u] = 0u; /* side 1 still on upper tier */
    memcpy(memory + 0x8a84acu, &upper_y, sizeof upper_y);
    CHECK(call(0xf0740u, 0x8a8498u, 0u) == 0u && root_motion_calls == 3u);
    memcpy(&after_y, memory + 0x8a84acu, sizeof after_y);
    CHECK(after_y == upper_y);
    memory[0x87d225u] = 0u; /* fall ended / round boundary: snaps normally */
    CHECK(call(0xf0740u, 0x8a8498u, 0u) == 0u && root_motion_calls == 4u);
    memcpy(&after_y, memory + 0x8a84acu, sizeof after_y);
    CHECK(after_y == -20.0f);
    memory[0x87d225u] = 1u;
    memory[0x8a849du] = 2u; /* invalid side byte passes through */
    memcpy(memory + 0x8a84acu, &upper_y, sizeof upper_y);
    CHECK(call(0xf0740u, 0x8a8498u, 0u) == 0u && root_motion_calls == 5u);
    memcpy(&after_y, memory + 0x8a84acu, sizeof after_y);
    CHECK(after_y == -20.0f);
    memory[0x8a849du] = 1u;
    memory[0xdf3bf1u] = 2u; /* side 1 landed */
    memcpy(memory + 0x8a84acu, &upper_y, sizeof upper_y);
    CHECK(call(0xf0740u, 0x8a8498u, 0u) == 0u && root_motion_calls == 6u);
    memcpy(&after_y, memory + 0x8a84acu, sizeof after_y);
    CHECK(after_y == -20.0f);

    /* Tag throw actor swap clears stale 0x20 hold flags on normal swaps. */
    memory[0xdf3bf0u] = 0u;
    memory[0x87ae67u] = 4u; /* throw class */
    *recomp_memory_u16(0x87ae62u) = 0x170u;
    *recomp_memory_u16(0x8a6d78u) = 15u; /* non-zero frame */
    *recomp_memory_u32(0x8a8c78u) = 0x20u; /* stale hold bit */
    CHECK(call(0xf1c00u, 0u, 0u) == 0u && swap_calls == 1u);
    CHECK(swap_seen_flags == 0u && *recomp_memory_u32(0x8a8c78u) == 3u && memory[0x8a8c7cu] == 1u);

    /* Jump-down move (0x33/0x34/0x37) is dropped instead of freezing in TAG_ACTOR,
       and mid-jump danger/airborne flags reset so the partner can follow down. */
    memory[0x87ae67u] = 1u;
    *recomp_memory_u16(0x87ae62u) = 0x34u;
    memory[0xdf3bf0u] = 1u;
    memory[0x87ae84u] = 1u;
    *recomp_memory_u32(0x8a8c78u) = 0x20u;
    CHECK(call(0xf1c00u, 0u, 0u) == 0u && swap_calls == 2u);
    CHECK(*recomp_memory_u32(0x8a8c78u) == 0u && memory[0x8a8c7cu] == 0u);
    CHECK(memory[0xdf3bf0u] == 0u && memory[0x87ae84u] == 0u);

    /* Frame-0 transition is also dropped cleanly instead of leaving a ghost. */
    memory[0x87ae67u] = 4u;
    *recomp_memory_u16(0x87ae62u) = 0x170u;
    *recomp_memory_u16(0x8a6d78u) = 0u;
    CHECK(call(0xf1c00u, 0u, 0u) == 0u && swap_calls == 3u);
    CHECK(*recomp_memory_u32(0x8a8c78u) == 0u && memory[0x8a8c7cu] == 0u);

    /* Non-fall danger-wall state (FALL_STATE == 0, FALL_PHASE == -1, FALL_AIR == 0)
       must NOT drop a valid outgoing tag-throw actor. */
    memory[0x87d225u] = 0u;
    *recomp_memory_u32(0xdf38c4u) = 0xffffffffu;
    memory[0x87ae84u] = memory[0x87af18u] = 0u;
    memory[0xdf3bf0u] = 1u;
    *recomp_memory_u16(0x8a6d78u) = 15u;
    *recomp_memory_u32(0x8a8c78u) = 0x20u;
    CHECK(call(0xf1c00u, 0u, 0u) == 0u && swap_calls == 4u);
    CHECK(swap_seen_flags == 0u && *recomp_memory_u32(0x8a8c78u) == 3u && memory[0x8a8c7cu] == 1u);

    /* Alternate actor slot (TAG_ACTOR_SLOT == 1) clears TAG_ACTOR_ALT using
       TAG_ACTOR+5 (0x8a8c7d), matching retail 0xf1c00. */
    *recomp_memory_u32(0x8a9730u) = 1u;
    memory[0x87d225u] = 1u;
    memory[0xdf3bf0u] = 1u;
    *recomp_memory_u32(0x8a8498u) = 0x20u;
    CHECK(call(0xf1c00u, 0u, 0u) == 0u && swap_calls == 5u);
    CHECK(*recomp_memory_u32(0x8a8498u) == 0u && memory[0x8a849cu] == 0u);
    CHECK(memory[0xdf3bf0u] == 0u);
    return 0;
}

int main(void)
{
    return test_loading() || test_tag_entry() || test_shift() || test_replay() || test_stream() ||
        test_ko_fall_softlock() || test_dual_kick_tag_drop();
}
