/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "survival_stage.h"
#include "kernel_abi.h"
#include "xbox_memory_layout.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(test) do { if (!(test)) { fprintf(stderr, "survival stage line %d: %s\n", __LINE__, #test); return 1; } } while (0)

RecompRuntime recomp_runtime;
uint8_t *recomp_fast_ram;
static uint8_t guest_ram[0x1000000];
static uint8_t survival_ram[XBOX_SURVIVAL_ITEMS_SIZE];

uint8_t *recomp_memory(uint32_t address, size_t width)
{
    if (xbox_survival_items(address)) {
        const uint32_t off = address - XBOX_SURVIVAL_ITEMS_BASE;
        if (width > XBOX_SURVIVAL_ITEMS_SIZE - off) abort();
        return survival_ram + off;
    }
    if ((uint64_t)address + width > sizeof guest_ram) abort();
    return guest_ram + address;
}

uint32_t *recomp_memory_u32_checked(uint32_t address)
{
    return (uint32_t *)(void *)recomp_memory(address, 4u);
}

void recomp_fpu_context_save(RecompFpuContext *context)
{
    memcpy(context->mmx, recomp_runtime.mmx, sizeof context->mmx);
    context->fpu_status_cc = recomp_runtime.fpu_status_cc;
    context->direction_flag = recomp_runtime.direction_flag;
    context->arithmetic_flags = recomp_runtime.arithmetic_flags;
    memcpy(context->xmm, recomp_runtime.xmm, sizeof context->xmm);
    memcpy(context->fpu_stack, recomp_runtime.fpu_stack, sizeof context->fpu_stack);
    context->fpu_top = recomp_runtime.fpu_top;
    context->fpu_control_word = recomp_runtime.fpu_control_word;
    context->fpu_compare = recomp_runtime.fpu_compare;
}

void recomp_fpu_context_restore(const RecompFpuContext *context)
{
    memcpy(recomp_runtime.mmx, context->mmx, sizeof recomp_runtime.mmx);
    recomp_runtime.fpu_status_cc = context->fpu_status_cc;
    recomp_runtime.direction_flag = context->direction_flag;
    recomp_runtime.arithmetic_flags = context->arithmetic_flags;
    memcpy(recomp_runtime.xmm, context->xmm, sizeof recomp_runtime.xmm);
    memcpy(recomp_runtime.fpu_stack, context->fpu_stack, sizeof recomp_runtime.fpu_stack);
    recomp_runtime.fpu_top = context->fpu_top;
    recomp_runtime.fpu_control_word = context->fpu_control_word;
    recomp_runtime.fpu_compare = context->fpu_compare;
}

static float read_f32(uint32_t address)
{
    float v;
    memcpy(&v, recomp_memory(address, sizeof v), sizeof v);
    return v;
}

static void write_f32(uint32_t address, float v)
{
    memcpy(recomp_memory(address, sizeof v), &v, sizeof v);
}

static uint32_t call_cdecl_from(uint32_t address, uint32_t ret, uint32_t a, uint32_t b)
{
    recomp_runtime.registers.esp = 0x4000u;
    *recomp_memory_u32(0x4000u) = ret;
    *recomp_memory_u32(0x4004u) = a;
    *recomp_memory_u32(0x4008u) = b;
    recomp_survival_stage_lookup_manual(address)();
    if (recomp_runtime.registers.esp != 0x4004u) abort();
    return recomp_runtime.registers.eax;
}

static uint32_t call_cdecl(uint32_t address, uint32_t a, uint32_t b)
{
    return call_cdecl_from(address, 0x000ce495u, a, b);
}

static uint32_t next_scene_orig_calls, load_pair_calls, place_random_calls;
static uint32_t place_mode_orig_calls, env_sfx_calls, activate_calls, post_update_calls;
static uint32_t items_init_orig_calls, items_update_calls, fall_orig_calls, rise_orig_calls;
static uint32_t preview_begin_calls, xpr_load_calls, yield_calls;
static uint32_t load_pair_stage, load_pair_partner, place_random_stage, place_random_area;
static uint32_t env_sfx_stage, items_update_ctx;
static int16_t requested_xpr_id, requested_bin_id;
static uint32_t requested_xpr_buf, requested_bin_buf;
static int queue_rejects_remaining, loads_remaining;
static uint32_t mock_xpr_load_result = 1u;
static float mock_floor_y = 1.0f;
static uint32_t mock_wall_hit;
static uint32_t test_model_addr;

void sub_00136280(void) { ++next_scene_orig_calls; kernel_return(0u, 0xffu); }

void sub_000C8FB0(void)
{
    ++load_pair_calls;
    load_pair_stage = kernel_arg(1u);
    load_pair_partner = kernel_arg(2u);
    kernel_return(0u, 1u);
}

void sub_000C9F80(void)
{
    ++place_random_calls;
    place_random_stage = kernel_arg(1u);
    place_random_area = kernel_arg(2u);
    kernel_return(0u, 0u);
}

void sub_000CCDD0(void) { ++place_mode_orig_calls; kernel_return(0u, 0u); }

void sub_000D6A40(void)
{
    ++env_sfx_calls;
    env_sfx_stage = kernel_arg(1u);
    kernel_return(0u, 0u);
}

void sub_000D75F0(void)
{
    if (queue_rejects_remaining > 0) {
        --queue_rejects_remaining;
        kernel_return(0u, 0xffffffffu);
        return;
    }
    const int16_t id = (int16_t)(kernel_arg(1u) & 0xffffu);
    const uint32_t buf = kernel_arg(2u);
    if (buf == XBOX_SURVIVAL_ITEMS_BASE) {
        requested_xpr_id = id;
        requested_xpr_buf = buf;
    } else {
        requested_bin_id = id;
        requested_bin_buf = buf;
    }
    kernel_return(0u, 0u);
}

void sub_000D6D80(void)
{
    const uint32_t buf = kernel_arg(1u);
    if (loads_remaining > 0) {
        kernel_return(0u, 0xffffu);
        return;
    }
    if (buf == requested_xpr_buf) {
        kernel_return(0u, (uint32_t)(uint16_t)requested_xpr_id);
        return;
    }
    if (buf == requested_bin_buf) {
        kernel_return(0u, (uint32_t)(uint16_t)requested_bin_id);
        return;
    }
    kernel_return(0u, 0xffffu);
}

void sub_000FA3D0(void)
{
    ++yield_calls;
    if (requested_bin_buf != 0u && loads_remaining > 0) --loads_remaining;
    kernel_return(0u, 0u);
}

void sub_000FC340(void)
{
    *recomp_memory_u32(0x00cda060u) = 0xffffffffu;
    kernel_return(0u, 0u);
}

void sub_0028A080(void)
{
    ++xpr_load_calls;
    if (mock_xpr_load_result != 0u) {
        const uint32_t bank = kernel_arg(1u);
        const uint32_t models = *recomp_memory_u32(bank + 0x34u);
        *recomp_memory_u32(models + 5u * 4u) = test_model_addr;
    }
    kernel_return(0u, mock_xpr_load_result);
}

void sub_0014C4A0(void)
{
    ++activate_calls;
    const uint32_t ctx = kernel_arg(1u);
    const uint8_t slot = guest_ram[0x008783a9u];
    guest_ram[ctx + 0x84u] = slot;
    guest_ram[ctx + 0x85u] = guest_ram[0x0087cfa4u + slot];
    kernel_return(0u, 0u);
}

void sub_00268DE0(void)
{
    ++preview_begin_calls;
    const uint32_t slot = kernel_arg(1u);
    *recomp_memory_u32(0x00e57378u) = 0x00eabda0u + slot * 0xa00u;
    kernel_return(0u, 0u);
}

void sub_00269290(void) { ++items_init_orig_calls; kernel_return(0u, 0u); }

void sub_00269870(void)
{
    ++items_update_calls;
    items_update_ctx = kernel_arg(1u);
    memset(recomp_memory(0x00ea6080u, 64u), 0xaa, 64u);
    kernel_return(0u, 0u);
}

void sub_0026B0C0(void) { ++post_update_calls; kernel_return(0u, 0u); }
void sub_00268780(void) { ++fall_orig_calls; kernel_return(0u, 0u); }
void sub_00268090(void) { ++rise_orig_calls; kernel_return(0u, 0u); }

void sub_00146A60(void) { kernel_return(0u, mock_wall_hit); }

void sub_00146E90(void)
{
    recomp_runtime.fpu_top = (recomp_runtime.fpu_top - 1u) & 7u;
    recomp_runtime.fpu_stack[recomp_runtime.fpu_top] = (double)mock_floor_y;
    kernel_return(0u, 0u);
}

static void reset_env(void)
{
    memset(guest_ram, 0, sizeof guest_ram);
    memset(survival_ram, 0, sizeof survival_ram);
    memset(&recomp_runtime, 0, sizeof recomp_runtime);
    recomp_survival_stage_reset();
    next_scene_orig_calls = load_pair_calls = place_random_calls = 0u;
    place_mode_orig_calls = env_sfx_calls = activate_calls = post_update_calls = 0u;
    items_init_orig_calls = items_update_calls = fall_orig_calls = rise_orig_calls = 0u;
    preview_begin_calls = xpr_load_calls = yield_calls = 0u;
    load_pair_stage = load_pair_partner = place_random_stage = place_random_area = 0u;
    env_sfx_stage = items_update_ctx = 0u;
    requested_xpr_id = requested_bin_id = 0;
    requested_xpr_buf = requested_bin_buf = 0u;
    queue_rejects_remaining = loads_remaining = 0;
    mock_xpr_load_result = 1u;
    mock_floor_y = 1.0f;
    mock_wall_hit = 0u;
    *recomp_memory_u16(0x00693c30u + 2u * 4u) = 722u;
    *recomp_memory_u16(0x00693c30u + 2u * 4u + 2u) = 723u;
    memset(guest_ram + 0x00695978u, 0xff, 70u);
    guest_ram[0x00695978u + 12u] = 13u;
    *recomp_memory_u32(0x007918f0u) = 5u;
    test_model_addr = XBOX_SURVIVAL_ITEMS_BASE + 0x1000u;
    *recomp_memory_u32(test_model_addr + 8u) = 0u;
    *recomp_memory_u32(test_model_addr + 0x20u) = 0x12340001u;
    *recomp_memory_u32(test_model_addr + 0x24u) = 0u;
    *recomp_memory_u32(test_model_addr + 0x2cu) = 0x00000008u;
    *recomp_memory_u32(test_model_addr + 0x84u) = 1u;
    *recomp_memory_u32(test_model_addr + 0x98u) = 4u;
    for (uint32_t i = 0u; i < 12u; ++i) write_f32(0x00791be8u + i * 0x14u, 1.4f);
    write_f32(0x00791cb8u + 8u * 4u, 0.75f);
    *recomp_memory_u32(0x00cda060u) = 0xffffffffu;
}

static int test_frontend_and_setup(void)
{
    reset_env();
    const uint32_t menu_state = 0x10000u;
    *recomp_memory_u32(menu_state + 0x11cu) = 2u;
    CHECK(call_cdecl(0x00136280u, menu_state, 0u) == 4u && next_scene_orig_calls == 0u);
    *recomp_memory_u32(menu_state + 0x11cu) = 0u;
    CHECK(call_cdecl(0x00136280u, menu_state, 0u) == 0xffu && next_scene_orig_calls == 1u);
    *recomp_memory_u32(menu_state + 0x11cu) = 2u;
    *recomp_memory_u32(0x00df57b4u) = 0x12u;
    guest_ram[0x00f252a4u] = 1u;
    CHECK(call_cdecl(0x00136280u, menu_state, 0u) == 0xffu && next_scene_orig_calls == 2u);
    *recomp_memory_u32(0x00df57b4u) = 0u;
    guest_ram[0x00f252a4u] = 0u;

    /* Battle fighter placement and battle_start_fight env SFX override. */
    guest_ram[0x0087cfa0u] = 6u;
    guest_ram[0x008783a8u] = 0u;
    guest_ram[0x008783a9u] = 0u;
    guest_ram[0x0087cfa4u] = 12u;

    call_cdecl(0x000ccdd0u, 0u, 0u);
    CHECK(place_random_calls == 1u && place_random_stage == 12u && place_random_area == 0u);
    CHECK(place_mode_orig_calls == 0u);

    call_cdecl_from(0x000d6a40u, 0x000ce495u, 9u, 0u);
    CHECK(env_sfx_calls == 1u && env_sfx_stage == 12u);
    /* Other 0xd6a40 callers (e.g. 0x67856) keep their requested stage even if BATTLE_MODE == 6. */
    call_cdecl_from(0x000d6a40u, 0x00067856u, 9u, 0u);
    CHECK(env_sfx_calls == 2u && env_sfx_stage == 9u);
    guest_ram[0x0087cfa4u] = 9u;
    call_cdecl_from(0x000d6a40u, 0x000ce495u, 9u, 0u);
    CHECK(env_sfx_calls == 3u && env_sfx_stage == 9u);
    return 0;
}

static int test_stage2_loader_results_and_errors(void)
{
    reset_env();
    guest_ram[0x0087cfa0u] = 6u;
    guest_ram[0x0087ab48u] = 5u;
    guest_ram[0x008783a9u] = 0u;
    guest_ram[0x0087cfa4u] = 12u;
    guest_ram[0x008a3824u] = 4u;

    /* Failed xpr_bank_load keeps Crimson's real partner (13) so tier drops never hang,
       keeps retail (9, 2) only for Stage 9, and does not retry during stage_activate. */
    mock_xpr_load_result = 0u;
    CHECK(call_cdecl(0x000c8fb0u, 12u, 2u) == 1u);
    CHECK(xpr_load_calls == 1u && load_pair_stage == 12u && load_pair_partner == 13u);
    call_cdecl(0x0014c4a0u, 0x006e3098u, 0u);
    CHECK(xpr_load_calls == 1u);
    call_cdecl(0x0026b0c0u, 0u, 0u);
    CHECK(items_update_calls == 0u);
    CHECK(call_cdecl(0x000c8fb0u, 9u, 2u) == 1u);
    CHECK(xpr_load_calls == 2u && load_pair_stage == 9u && load_pair_partner == 2u);

    /* Retrying after queue-full (-1) succeeds and marks Stage 2 resident. */
    mock_xpr_load_result = 1u;
    requested_xpr_buf = requested_bin_buf = 0u;
    queue_rejects_remaining = 2;
    loads_remaining = 2;
    CHECK(call_cdecl(0x000c8fb0u, 12u, 2u) == 1u);
    CHECK(requested_xpr_id == 722 && requested_xpr_buf == XBOX_SURVIVAL_ITEMS_BASE);
    CHECK(requested_bin_id == 723 && requested_bin_buf == XBOX_SURVIVAL_ITEMS_BASE + 0x300000u);
    CHECK(yield_calls == 4u && xpr_load_calls == 3u);
    CHECK(load_pair_stage == 12u && load_pair_partner == 13u);
    for (uint32_t i = 0u; i < 4u; ++i) CHECK(guest_ram[0x008a3a30u + i] == 12u);
    CHECK(*recomp_memory_u32(0x006a2544u) == XBOX_SURVIVAL_ITEMS_BASE + 0x300000u);
    CHECK(*recomp_memory_u32(0x00cda060u) == 0x5000u);
    CHECK((*recomp_memory_u32(test_model_addr + 0x20u) & 0xffu) == 3u);
    CHECK((*recomp_memory_u32(test_model_addr + 0x2cu) & 8u) == 0u);
    CHECK(*recomp_memory_u32(test_model_addr + 0x98u) == 0x15u);
    CHECK(*recomp_memory_u32(XBOX_SURVIVAL_ITEMS_BASE + 0x390000u) != 0u);

    /* Play Again onto Miyama (18) reuses Stage 2 and updates opponent stages. */
    CHECK(call_cdecl(0x000c8fb0u, 18u, 2u) == 1u);
    CHECK(xpr_load_calls == 3u && load_pair_stage == 18u && (int8_t)load_pair_partner == -1);
    for (uint32_t i = 0u; i < 4u; ++i) CHECK(guest_ram[0x008a3a30u + i] == 18u);

    /* Initial stage_activate initializes items without touching 0xe575b0. */
    *recomp_memory_u32(0x00e575b0u) = 0xdeadbeefu;
    guest_ram[0x0087cfa4u] = 12u;
    call_cdecl(0x0014c4a0u, 0x006e3098u, 0u);
    CHECK(activate_calls == 2u && items_init_orig_calls == 0u);
    CHECK(*recomp_memory_u32(0x00e57378u) == XBOX_SURVIVAL_ITEMS_BASE + 0x384800u);
    CHECK(*recomp_memory_u32(0x00e57210u) == XBOX_SURVIVAL_ITEMS_BASE + 0x390000u);
    CHECK(*recomp_memory_u32(0x00e575b0u) == 0xdeadbeefu);

    /* Results screen (0x268de0): restores dedicated model table in offline Survival,
       leaves retail slot intact in Bonus Item Collection (0x11) and Online Survival. */
    guest_ram[0x00878392u] = 6u;
    call_cdecl(0x00268de0u, 1u, 0u);
    CHECK(preview_begin_calls == 1u);
    CHECK(*recomp_memory_u32(0x00e57378u) == XBOX_SURVIVAL_ITEMS_BASE + 0x384800u);
    guest_ram[0x00878392u] = 0x11u;
    call_cdecl(0x00268de0u, 1u, 0u);
    CHECK(*recomp_memory_u32(0x00e57378u) == 0x00eabda0u + 0xa00u);
    guest_ram[0x00878392u] = 6u;
    *recomp_memory_u32(0x00df57b4u) = 0x12u;
    guest_ram[0x00f252a4u] = 1u;
    call_cdecl(0x00268de0u, 1u, 0u);
    CHECK(*recomp_memory_u32(0x00e57378u) == 0x00eabda0u + 0xa00u);
    *recomp_memory_u32(0x00df57b4u) = 0u;
    guest_ram[0x00f252a4u] = 0u;

    /* stage_post_update drives 0x269870 on Crimson and preserves g_matrix_current. */
    memset(recomp_memory(0x00ea6080u, 64u), 0x55, 64u);
    call_cdecl(0x0026b0c0u, 0u, 0u);
    CHECK(items_update_calls == 1u && items_update_ctx == 0x006e3098u);
    for (uint32_t i = 0u; i < 64u; ++i) CHECK(guest_ram[0x00ea6080u + i] == 0x55u);

    /* Stage 9 uses stage 9's +0x28 PRNG and does not double-update in 0x26b0c0. */
    guest_ram[0x0087cfa4u] = 9u;
    const uint32_t st9_bin = 0x00200000u;
    *recomp_memory_u32(0x0087d08cu) = st9_bin;
    *recomp_memory_u32(st9_bin + 0x28u) = 0x423e0u;
    call_cdecl(0x00269290u, 0x006e3098u, 0u);
    CHECK(*recomp_memory_u32(0x00e57378u) == XBOX_SURVIVAL_ITEMS_BASE + 0x384800u);
    CHECK(*recomp_memory_u32(0x00e57210u) == st9_bin + 0x423e0u);
    call_cdecl(0x0026b0c0u, 0u, 0u);
    CHECK(items_update_calls == 1u);
    return 0;
}

static int test_item_physics_and_tier_shift(void)
{
    reset_env();
    guest_ram[0x0087cfa0u] = 6u;
    guest_ram[0x0087ab48u] = 5u;
    guest_ram[0x008783a9u] = 0u;
    guest_ram[0x0087cfa4u] = 12u;
    guest_ram[0x0087cfa5u] = 13u;
    CHECK(call_cdecl(0x000c8fb0u, 12u, 2u) == 1u);
    call_cdecl(0x0014c4a0u, 0x006e3098u, 0u);

    /* Mid-fight tier shift clears active items, updates spawn origin, and
       survives the next tick's stage_activate without wiping ongoing state. */
    guest_ram[0x0087ae30u] = 1u;
    *recomp_memory_u16(0x00e57220u + 0x34u) = 500u;
    *recomp_memory_u32(0x00e57370u) = 3u; /* KO count */
    guest_ram[0x00e57215u] = 0x0fu;        /* opponent motion prev */
    write_f32(0x0087ae34u + 0x94u + 0x00u, 4.5f);
    write_f32(0x0087ae34u + 0x94u + 0x04u, -8.0f);
    write_f32(0x0087ae34u + 0x94u + 0x08u, -2.5f);
    guest_ram[0x008783a9u] = 1u; /* slot flipped to lower tier 13 */
    recomp_survival_stage_on_tier_shift();
    call_cdecl(0x0014c4a0u, 0x006e3098u, 0u);
    CHECK(*recomp_memory_u16(0x00e57220u + 0x34u) == 0u);
    CHECK(*recomp_memory_u32(0x00e57370u) == 3u);
    CHECK(guest_ram[0x00e57215u] == 0x0fu);
    CHECK(fabsf(read_f32(0x00e57354u) - 4.5f) < 1e-4f);
    CHECK(fabsf(read_f32(0x00e57358u) - (-7.0f)) < 1e-4f);
    CHECK(fabsf(read_f32(0x00e5735cu) - (-2.5f)) < 1e-4f);

    /* Play Again (0xc8fb0) resets match_items_initialized so stage_activate does a full reset. */
    guest_ram[0x008783a9u] = 0u;
    CHECK(call_cdecl(0x000c8fb0u, 12u, 2u) == 1u);
    call_cdecl(0x0014c4a0u, 0x006e3098u, 0u);
    CHECK(*recomp_memory_u32(0x00e57370u) == 0u);
    CHECK(guest_ram[0x00e57215u] == 0u);

    /* Item falling onto depressed floor at y = -8.0 lands at -7.6 (floor + 0.4). */
    guest_ram[0x008783a9u] = 1u;
    mock_floor_y = -8.0f;
    const uint32_t item = 0x00e57220u;
    write_f32(item + 0x00u, 2.0f);
    write_f32(item + 0x04u, -7.5f);
    write_f32(item + 0x08u, 3.0f);
    write_f32(item + 0x0cu, 0.1f);
    write_f32(item + 0x10u, -0.2f);
    write_f32(item + 0x14u, 0.0f);
    *recomp_memory_u32(item + 0x30u) = 1u;
    *recomp_memory_u16(item + 0x34u) = 200u;
    guest_ram[item + 0x36u] = 0u;
    recomp_runtime.registers.esi = item;
    recomp_runtime.registers.esp = 0x4000u;
    recomp_survival_stage_lookup_manual(0x00268780u)();
    CHECK(recomp_runtime.registers.esp == 0x4004u);
    CHECK(fabsf(read_f32(item + 0x04u) - (-7.6f)) < 1e-4f);
    CHECK(guest_ram[item + 0x36u] == 1u);

    /* Wall collision stops horizontal travel. */
    mock_wall_hit = 1u;
    write_f32(item + 0x00u, 2.0f);
    write_f32(item + 0x04u, -5.0f);
    write_f32(item + 0x0cu, 0.5f);
    write_f32(item + 0x10u, 0.1f);
    guest_ram[item + 0x36u] = 0u;
    recomp_runtime.registers.esi = item;
    recomp_runtime.registers.esp = 0x4000u;
    recomp_survival_stage_lookup_manual(0x00268780u)();
    CHECK(fabsf(read_f32(item + 0x00u) - 2.0f) < 1e-4f && read_f32(item + 0x0cu) == 0.0f);

    /* Pickup float-up clamps at floor + 1.5 (-6.5f) and matches retail EAX = timer / 11. */
    write_f32(item + 0x04u, -6.45f);
    *recomp_memory_u16(item + 0x34u) = 19u;
    recomp_runtime.registers.ecx = item;
    recomp_runtime.registers.esp = 0x4000u;
    recomp_survival_stage_lookup_manual(0x00268090u)();
    CHECK(recomp_runtime.registers.esp == 0x4004u);
    CHECK(recomp_runtime.registers.eax == 1u);
    CHECK(fabsf(read_f32(item + 0x04u) - (-6.5f)) < 1e-4f);
    CHECK(fabsf(read_f32(item + 0x1cu) - 0.75f) < 1e-4f);

    /* Stage 9 delegates directly to retail item physics. */
    guest_ram[0x008783a9u] = 0u;
    guest_ram[0x0087cfa4u] = 9u;
    recomp_runtime.registers.esp = 0x4000u;
    recomp_survival_stage_lookup_manual(0x00268780u)();
    recomp_runtime.registers.esp = 0x4000u;
    recomp_survival_stage_lookup_manual(0x00268090u)();
    CHECK(fall_orig_calls == 1u && rise_orig_calls == 1u);
    return 0;
}

int main(void)
{
    if (test_frontend_and_setup() || test_stage2_loader_results_and_errors() ||
        test_item_physics_and_tier_shift()) {
        return 1;
    }
    puts("PASS survival_stage_test");
    return 0;
}
