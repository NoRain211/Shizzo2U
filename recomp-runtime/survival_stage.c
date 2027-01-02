/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "survival_stage.h"
#include "kernel_abi.h"
#include "xbox_memory_layout.h"

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* Offline Survival selectable stages.

   Retail Survival forces stage 9 (The Danger Zone) for three reasons:
   1. Frontend transition 0x136280 skips Stage Select (returns 0xff) for
      Survival (mode 2).
   2. Battle setup hardcodes stage 9 in opponent stages (0xcced0 -> 0xc7b40),
      next stage (0xc7c80, handled in stage_select.c), spawn points (0xccdd0),
      and environmental SFX bank loading (0xce050 -> 0xd6a40).
   3. Stage 2 (the Survival item 3D models/textures and SFX bank 7) is loaded
      into stage slot (g_stage_slot ^ 1) via 0xc8fb0(stage, 2), and the item
      system itself is only called from stage09_init (0x269290) and
      stage09_update (0x269870), assuming a flat y = 1.0 floor and stage 9's
      private +0x28 PRNG table. Survival's results screen (0xc0180) also calls
      stage_preview_begin_render (0x268de0) with (g_stage_slot ^ 1) to draw
      collected items.

   Hosting Stage 2 in XBOX_SURVIVAL_ITEMS_BASE (4 MiB) leaves both retail stage
   slots free for two-tier stages, runs item init/update/draw on every stage,
   restores the dedicated model table on the results screen, and queries
   stage_floor_height_at (0x146e90) for item landing and pickup heights. Online
   Survival stays on retail stage 9 to preserve lobby protocol and spectator
   compatibility. */
enum {
    FRONTEND_SELECTED_MODE = 0x00df57b4u,
    FRONTEND_ONLINE_MODE = 0x12u,
    FRONTEND_SURVIVAL_MODE = 2u,
    ONLINE_SELECT_FLAG = 0x00f252a4u,

    GAME_MODE = 0x00878392u,
    GAME_MODE_STATE_CURRENT = 0x0087ab48u, /* 5 = in-battle */
    BATTLE_PLAYERS = 0x008783a8u,
    BATTLE_MODE = 0x0087cfa0u,
    BATTLE_MODE_SURVIVAL = 6u,

    STAGE_SLOT = 0x008783a9u,
    STAGE_IDS = 0x0087cfa4u,
    STAGE_PARTNERS = 0x00695978u,
    STAGE_PARTNER_COUNT = 70u,
    STAGE_XPR_FILE_IDS = 0x00693c30u, /* 2 x int16 per stage: xpr, bin */
    STAGE_BIN_PTRS = 0x0087d08cu,     /* stride 0x14 per slot */
    STAGE_CONTEXT = 0x006e3098u,
    STAGE_GROUND = 0x00e0d690u,

    OPPONENT_COUNT = 0x008a3824u,
    OPPONENT_STAGES = 0x008a3a30u,

    MATCH_SIDE_SETUP = 0x0087ae30u,
    FIGHTER_POSITION = 0x0087ae34u,
    FIGHTER_DAMAGE_P0 = 0x0087ae56u, /* u16 g_fighter_damage */
    FIGHTER_DAMAGE_P1 = 0x0087aeeau, /* u16 DAT_0087aeea */

    MATRIX_CURRENT = 0x00ea6080u,
    SFX_BANK7_PTR = 0x006a2544u, /* PTR_DAT_006a2544 */
    SFX_SLOT7_ID = 0x00cda060u,  /* DAT_00cda060 */

    ITEM_PRNG_PTR = 0x00e57210u,
    ITEM_MOTION_PREV = 0x00e57214u,
    ITEM_STREAM_IDX = 0x00e57218u,
    ITEM_SLOTS_BASE = 0x00e57220u,
    ITEM_SLOT_STRIDE = 0x3cu,
    ITEM_SLOT_COUNT = 5u,
    ITEM_SPAWN_X = 0x00e57354u,
    ITEM_SPAWN_Y = 0x00e57358u,
    ITEM_SPAWN_Z = 0x00e5735cu,
    ITEM_SYNC_MASK = 0x00e57364u,
    ITEM_KO_COUNT = 0x00e57370u,
    ITEM_DAMAGE_SNAP = 0x00e57374u,
    ITEM_MODEL_TABLE_PTR = 0x00e57378u,
    ITEM_STAGE_CTX_PTR = 0x00e5737cu,
    ITEM_DAMAGE_PREV = 0x00e57380u,
    ITEM_PRNG_CURSOR = 0x00e57384u,
    ITEM_COLLECTION_SPIN = 0x00e57388u,
    ITEM_COLLECTION_SPIN_END = 0x00e575b0u, /* 0x45 entries x 8 bytes */
    ITEM_LAST_TYPE = 0x00e576d0u,
    ITEM_NEXT_SLOT = 0x00e576d4u,

    ITEM_MODEL_INDEX_TABLE = 0x007918f0u,
    ITEM_MODEL_INDEX_END = 0x00791a04u,
    ITEM_PHYSICS_TABLE = 0x00791be8u, /* 12 entries x 0x14: rest_y at +0 */
    ITEM_SHRINK_SCALE_TABLE = 0x00791cb8u,

    BATTLE_START_ENV_SFX_RET = 0x000ce495u,
    LOAD_QUEUE_MAX_RETRIES = 600u,
    LOAD_WAIT_MAX_YIELDS = 1800u,
};

/* Sub-layout inside XBOX_SURVIVAL_ITEMS_BASE (4 MiB):
   +0x000000 (3 MiB):  Stage 2 XPR (file 722, ~2.23 MiB)
   +0x300000 (512 KiB): Stage 2 BIN / SFX bank 7 (file 723, ~324 KiB)
   +0x380000 (64 KiB):  XPR bank descriptor + tex/vb/extra/model tables
   +0x390000 (128 KiB): 32,768-entry deterministic PRNG table for DAT_00e57210 */
#define SURVIVAL_XPR_BUF   (XBOX_SURVIVAL_ITEMS_BASE + 0x000000u)
#define SURVIVAL_BIN_BUF   (XBOX_SURVIVAL_ITEMS_BASE + 0x300000u)
#define SURVIVAL_META_BASE (XBOX_SURVIVAL_ITEMS_BASE + 0x380000u)
#define SURVIVAL_XPR_BANK  (SURVIVAL_META_BASE + 0x0000u)
#define SURVIVAL_TEX_PTRS  (SURVIVAL_META_BASE + 0x0100u)
#define SURVIVAL_VB_PTRS   (SURVIVAL_META_BASE + 0x1100u)
#define SURVIVAL_EXTRA_TEX (SURVIVAL_META_BASE + 0x4100u)
#define SURVIVAL_MODELS    (SURVIVAL_META_BASE + 0x4800u)
#define SURVIVAL_META_SIZE 0x5200u
#define SURVIVAL_PRNG_BUF  (XBOX_SURVIVAL_ITEMS_BASE + 0x390000u)
#define SURVIVAL_PRNG_COUNT 0x8000u

_Static_assert(XBOX_SURVIVAL_ITEMS_BASE >= XBOX_STAGE_SCRATCH_BASE + XBOX_STAGE_SCRATCH_SIZE,
    "Survival item buffer must not overlap stage scratch");
_Static_assert(SURVIVAL_META_BASE + SURVIVAL_META_SIZE <= SURVIVAL_PRNG_BUF,
    "Survival metadata must fit before PRNG table");
_Static_assert(SURVIVAL_PRNG_BUF + SURVIVAL_PRNG_COUNT * 4u <=
    XBOX_SURVIVAL_ITEMS_BASE + XBOX_SURVIVAL_ITEMS_SIZE,
    "Survival PRNG table must fit inside XBOX_SURVIVAL_ITEMS_SIZE");
_Static_assert(ITEM_COLLECTION_SPIN_END - ITEM_COLLECTION_SPIN == 0x45u * 8u,
    "Item collection spin table holds 69 (angle, frame) pairs");

extern void sub_00136280(void);
extern void sub_000C8FB0(void);
extern void sub_000C9F80(void); /* battle_place_fighters_random(stage, area) */
extern void sub_000CCDD0(void);
extern void sub_000D6A40(void);
extern void sub_000D6D80(void); /* file_loaded_id_for_buffer(buf) */
extern void sub_000D75F0(void); /* file_load_request(id, buf, prio) */
extern void sub_000FA3D0(void); /* task_yield(frames) */
extern void sub_000FC340(void); /* sfx_slot_release(slot) */
extern void sub_00146A60(void); /* stage_zone_wall_at(mode, hit, dist, x, z) */
extern void sub_00146E90(void); /* stage_floor_height_at(grid, x, z) -> ST(0) */
extern void sub_0014C4A0(void);
extern void sub_00268090(void);
extern void sub_00268780(void);
extern void sub_00268DE0(void); /* stage_preview_begin_render(slot) */
extern void sub_00269290(void);
extern void sub_00269870(void);
extern void sub_0026B0C0(void);
extern void sub_0028A080(void); /* xpr_bank_load(bank, xpr_buf) */

static bool stage2_loaded;
static bool match_items_initialized;
static bool tier_shift_pending;

void recomp_survival_stage_reset(void)
{
    stage2_loaded = false;
    match_items_initialized = false;
    tier_shift_pending = false;
}

static uint8_t guest_byte(uint32_t address) { return *recomp_memory(address, 1u); }

static uint8_t current_stage(void)
{
    return guest_byte(STAGE_IDS + guest_byte(STAGE_SLOT));
}

static bool online_select_enabled(void)
{
    return *recomp_memory_u32(FRONTEND_SELECTED_MODE) == FRONTEND_ONLINE_MODE &&
        guest_byte(ONLINE_SELECT_FLAG) != 0u;
}

static bool offline_survival(void)
{
    return guest_byte(BATTLE_MODE) == BATTLE_MODE_SURVIVAL && !online_select_enabled();
}

static bool offline_survival_fight(void)
{
    return offline_survival() && guest_byte(GAME_MODE_STATE_CURRENT) == 5u;
}

static float read_f32(uint32_t address)
{
    float value;
    memcpy(&value, recomp_memory(address, sizeof value), sizeof value);
    return value;
}

static void write_f32(uint32_t address, float value)
{
    memcpy(recomp_memory(address, sizeof value), &value, sizeof value);
}

static uint32_t f32_bits(float value)
{
    uint32_t bits;
    memcpy(&bits, &value, sizeof bits);
    return bits;
}

typedef struct SavedCpu {
    RecompRegisters registers;
    RecompFpuContext fpu;
} SavedCpu;

static SavedCpu save_cpu(void)
{
    SavedCpu s;
    s.registers = recomp_runtime.registers;
    recomp_fpu_context_save(&s.fpu);
    return s;
}

static void restore_cpu(const SavedCpu *s)
{
    recomp_runtime.registers = s->registers;
    recomp_fpu_context_restore(&s->fpu);
}

static void fill_prng_table(void)
{
    uint32_t state = 0x55a39c1du;
    uint32_t *dst = (uint32_t *)(void *)recomp_memory(SURVIVAL_PRNG_BUF, SURVIVAL_PRNG_COUNT * 4u);
    for (uint32_t i = 0u; i < SURVIVAL_PRNG_COUNT; ++i) {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        dst[i] = state;
    }
}

/* Mirrors model_set_depth_and_list_mode(model, 2, 1) (0x2864d0) and the
   shader-type 4 -> 0x15 pass (0x267a20) on our dedicated Stage 2 models,
   without touching stage_slot ^ 1's partner stage models. */
static void patch_stage2_models(void)
{
    for (uint32_t entry = ITEM_MODEL_INDEX_TABLE; entry < ITEM_MODEL_INDEX_END; entry += 4u) {
        const uint32_t idx = *recomp_memory_u32(entry);
        if (idx >= 0x280u) continue;
        const uint32_t model = *recomp_memory_u32(SURVIVAL_MODELS + idx * 4u);
        if (model == 0u) continue;
        uint32_t obj = model + 0x20u + *recomp_memory_u32(model + 8u) * 0x20u;
        while (*recomp_memory_u32(obj) != 0u) {
            *recomp_memory_u32(obj) = (*recomp_memory_u32(obj) & ~0xffu) | 3u;
            *recomp_memory_u32(obj + 12u) &= ~8u;
            const int32_t mat_count = (int32_t)*recomp_memory_u32(obj + 0x64u);
            for (int32_t m = 0; m < mat_count; ++m) {
                uint32_t *shader = recomp_memory_u32(obj + 0x78u + (uint32_t)m * 16u);
                if (*shader == 4u) *shader = 0x15u;
            }
            const uint32_t stride = *recomp_memory_u32(obj + 4u);
            if (stride == 0u) break;
            obj += stride;
        }
    }
}

static void bind_survival_sfx_bank(void)
{
    if (*recomp_memory_u32(SFX_BANK7_PTR) == SURVIVAL_BIN_BUF &&
        *recomp_memory_u32(SFX_SLOT7_ID) == 0x5000u) {
        return;
    }
    *recomp_memory_u32(SFX_BANK7_PTR) = SURVIVAL_BIN_BUF;
    if (*recomp_memory_u32(SFX_SLOT7_ID) != 0xffffffffu) {
        const SavedCpu saved = save_cpu();
        const uint32_t slot = 7u;
        kernel_call_lifted(sub_000FC340, &slot, 1u);
        restore_cpu(&saved);
    }
    *recomp_memory_u32(SFX_SLOT7_ID) = 0x5000u;
}

static bool request_stage2_file(int16_t id, uint32_t dst)
{
    if (id <= 0) return true;
    const uint32_t req[3] = {(uint32_t)(uint16_t)id, dst, 0u};
    const uint32_t yield_one = 1u;
    for (uint32_t tries = 0u; tries < LOAD_QUEUE_MAX_RETRIES; ++tries) {
        if (kernel_call_lifted(sub_000D75F0, req, 3u) != 0xffffffffu) return true;
        kernel_call_lifted(sub_000FA3D0, &yield_one, 1u);
    }
    return false;
}

static bool ensure_stage2_loaded(void)
{
    if (!stage2_loaded) {
        const SavedCpu saved = save_cpu();
        const int16_t xpr_id = (int16_t)*recomp_memory_u16(STAGE_XPR_FILE_IDS + 2u * 4u);
        const int16_t bin_id = (int16_t)*recomp_memory_u16(STAGE_XPR_FILE_IDS + 2u * 4u + 2u);
        if (!request_stage2_file(xpr_id, SURVIVAL_XPR_BUF) ||
            !request_stage2_file(bin_id, SURVIVAL_BIN_BUF)) {
            restore_cpu(&saved);
            fprintf(stderr, "recomp survival: failed to enqueue Stage 2 item pack\n");
            return false;
        }
        const uint32_t xpr_arg = SURVIVAL_XPR_BUF;
        const uint32_t bin_arg = SURVIVAL_BIN_BUF;
        const uint32_t yield_one = 1u;
        uint32_t waited = 0u;
        while ((xpr_id > 0 && (int16_t)(kernel_call_lifted(sub_000D6D80, &xpr_arg, 1u) & 0xffffu) != xpr_id) ||
               (bin_id > 0 && (int16_t)(kernel_call_lifted(sub_000D6D80, &bin_arg, 1u) & 0xffffu) != bin_id)) {
            if (++waited > LOAD_WAIT_MAX_YIELDS) {
                restore_cpu(&saved);
                fprintf(stderr, "recomp survival: timed out waiting for Stage 2 item pack\n");
                return false;
            }
            kernel_call_lifted(sub_000FA3D0, &yield_one, 1u);
        }

        memset(recomp_memory(SURVIVAL_META_BASE, SURVIVAL_META_SIZE), 0, SURVIVAL_META_SIZE);
        *recomp_memory_u32(SURVIVAL_XPR_BANK + 0x00u) = SURVIVAL_TEX_PTRS;
        *recomp_memory_u32(SURVIVAL_XPR_BANK + 0x04u) = 0x400u;
        *recomp_memory_u32(SURVIVAL_XPR_BANK + 0x0cu) = SURVIVAL_VB_PTRS;
        *recomp_memory_u32(SURVIVAL_XPR_BANK + 0x10u) = 0x400u;
        *recomp_memory_u32(SURVIVAL_XPR_BANK + 0x18u) = SURVIVAL_EXTRA_TEX;
        *recomp_memory_u32(SURVIVAL_XPR_BANK + 0x1cu) = 400u;
        *recomp_memory_u32(SURVIVAL_XPR_BANK + 0x34u) = SURVIVAL_MODELS;
        *recomp_memory_u32(SURVIVAL_XPR_BANK + 0x38u) = 0x280u;
        *recomp_memory_u32(SURVIVAL_XPR_BANK + 0x40u) = 0u;

        const uint32_t bank_args[2] = {SURVIVAL_XPR_BANK, SURVIVAL_XPR_BUF};
        const uint32_t loaded = kernel_call_lifted(sub_0028A080, bank_args, 2u);
        if (loaded == 0u) {
            restore_cpu(&saved);
            fprintf(stderr, "recomp survival: Stage 2 xpr_bank_load failed\n");
            return false;
        }
        fill_prng_table();
        patch_stage2_models();
        stage2_loaded = true;
        restore_cpu(&saved);
    }
    bind_survival_sfx_bank();
    return true;
}

static void sync_opponent_stages(uint8_t stage)
{
    const uint8_t count = guest_byte(OPPONENT_COUNT);
    if (count > 0u) {
        memset(recomp_memory(OPPONENT_STAGES, count), stage, count);
    }
}

static float query_floor_height(float x, float z)
{
    const SavedCpu saved = save_cpu();
    const uint32_t args[3] = {STAGE_GROUND, f32_bits(x), f32_bits(z)};
    kernel_call_lifted(sub_00146E90, args, 3u);
    const float result = (float)recomp_runtime.fpu_stack[recomp_runtime.fpu_top & 7u];
    restore_cpu(&saved);
    return result;
}

static uint32_t query_wall_at(float x, float z)
{
    const SavedCpu saved = save_cpu();
    recomp_runtime.registers.esp -= 8u;
    const uint32_t scratch = recomp_runtime.registers.esp;
    *recomp_memory_u32(scratch) = 0u;
    *recomp_memory_u32(scratch + 4u) = 0u;
    const uint32_t args[5] = {0u, scratch, scratch + 4u, f32_bits(x), f32_bits(z)};
    const uint32_t hit = kernel_call_lifted(sub_00146A60, args, 5u);
    restore_cpu(&saved);
    return hit;
}

/* 0x136280(menu_state): picks the next scene after Character Select from mode,
   pads and menu state. Retail skips Stage Select (returns 0xff) for Survival
   (frontend mode 2); route offline Survival to scene 4 (Stage Select). */
static void frontend_next_scene_after_character_select(void)
{
    const uint32_t state = kernel_arg(1u);
    if (!online_select_enabled() && *recomp_memory_u32(state + 0x11cu) == FRONTEND_SURVIVAL_MODE) {
        kernel_return(0u, 4u);
        return;
    }
    sub_00136280();
}

/* 0xc8fb0(stage, partner): retail Survival (0xcb3e0) passes partner = 2 to
   load the Stage 2 item pack into (g_stage_slot ^ 1). For offline Survival,
   load Stage 2 into XBOX_SURVIVAL_ITEMS_BASE instead and pass the stage's
   true two-tier partner (or -1) to retail so two-tier stages load both tiers. */
static void stage_load_pair_hook(void)
{
    const uint32_t stage_arg = kernel_arg(1u);
    const int8_t partner_arg = (int8_t)(kernel_arg(2u) & 0xffu);
    if (offline_survival() && partner_arg == 2) {
        match_items_initialized = false;
        tier_shift_pending = false;
        const uint8_t stage = (uint8_t)(stage_arg & 0xffu);
        sync_opponent_stages(stage);
        if (!ensure_stage2_loaded() && stage == 9u) {
            sub_000C8FB0();
            return;
        }
        const int8_t real_partner = stage < STAGE_PARTNER_COUNT
            ? (int8_t)guest_byte(STAGE_PARTNERS + stage) : (int8_t)-1;
        const uint32_t args[2] = {stage, (uint32_t)(uint8_t)real_partner};
        kernel_return(0u, kernel_call_lifted(sub_000C8FB0, args, 2u));
        return;
    }
    sub_000C8FB0();
}

/* 0xccdd0(void): battle_place_fighters_for_mode hardcodes stage 9 spawns for
   offline Survival. Use the active stage's spawn table instead. */
static void battle_place_fighters_for_mode_hook(void)
{
    if (offline_survival() && guest_byte(BATTLE_PLAYERS) == 0u) {
        const uint32_t args[2] = {current_stage(), 0u};
        kernel_call_lifted(sub_000C9F80, args, 2u);
        kernel_return(0u, 0u);
        return;
    }
    sub_000CCDD0();
}

/* 0xd6a40(stage): battle_start_fight (0xce490 -> ret 0xce495) overrides stage
   to 9 before loading the stage's environmental SFX bank. Restore the active
   stage for offline Survival at that call site only, leaving other callers
   untouched even if BATTLE_MODE still holds 6 afterwards. */
static void stage_load_env_sfx_hook(void)
{
    const uint32_t ret = *recomp_memory_u32(recomp_runtime.registers.esp);
    if (ret == BATTLE_START_ENV_SFX_RET && offline_survival() &&
        (kernel_arg(1u) & 0xffu) == 9u && current_stage() != 9u) {
        const uint32_t stage = current_stage();
        kernel_return(0u, kernel_call_lifted(sub_000D6A40, &stage, 1u));
        return;
    }
    sub_000D6A40();
}

static void init_survival_items_dedicated(uint32_t stage_ctx)
{
    if (!stage2_loaded) return;
    bind_survival_sfx_bank();
    *recomp_memory_u32(ITEM_STAGE_CTX_PTR) = stage_ctx;
    *recomp_memory_u32(ITEM_MODEL_TABLE_PTR) = SURVIVAL_MODELS;
    *recomp_memory_u32(ITEM_LAST_TYPE) = 0xffffu;

    uint32_t prng = SURVIVAL_PRNG_BUF;
    if (current_stage() == 9u) {
        const uint32_t slot = guest_byte(STAGE_SLOT);
        const uint32_t bin = *recomp_memory_u32(STAGE_BIN_PTRS + slot * 0x14u);
        if (bin != 0u) prng = bin + *recomp_memory_u32(bin + 0x28u);
    }
    *recomp_memory_u32(ITEM_PRNG_PTR) = prng;
    *recomp_memory_u16(ITEM_PRNG_CURSOR) = 0xffffu;

    for (uint32_t i = 0u; i < ITEM_SLOT_COUNT; ++i) {
        const uint32_t slot = ITEM_SLOTS_BASE + i * ITEM_SLOT_STRIDE;
        *recomp_memory_u16(slot + 0x34u) = 0u;
        *recomp_memory(slot + 0x36u, 1u) = 0u;
    }
    *recomp_memory(ITEM_NEXT_SLOT, 1u) = 0u;
    *recomp_memory(ITEM_DAMAGE_PREV, 1u) = 0u;
    *recomp_memory(ITEM_DAMAGE_PREV + 1u, 1u) = 0u;
    const uint16_t d0 = *recomp_memory_u16(FIGHTER_DAMAGE_P0);
    const uint16_t d1 = *recomp_memory_u16(FIGHTER_DAMAGE_P1);
    *recomp_memory(ITEM_DAMAGE_SNAP, 1u) = d0 < 0x100u ? (uint8_t)d0 : 0xffu;
    *recomp_memory(ITEM_DAMAGE_SNAP + 1u, 1u) = d1 < 0x100u ? (uint8_t)d1 : 0xffu;
    *recomp_memory(ITEM_MOTION_PREV, 1u) = 0u;
    *recomp_memory(ITEM_MOTION_PREV + 1u, 1u) = 0u;
    *recomp_memory_u32(ITEM_SPAWN_X) = 0u;
    *recomp_memory_u32(ITEM_SPAWN_Y) = 0u;
    *recomp_memory_u32(ITEM_SPAWN_Z) = 0u;
    *recomp_memory_u32(ITEM_KO_COUNT) = 0u;
    *recomp_memory_u32(ITEM_STREAM_IDX) = 0u;
    *recomp_memory_u32(ITEM_SYNC_MASK) = 0u;
    if (guest_byte(GAME_MODE) != 0x11u) {
        memset(recomp_memory(ITEM_COLLECTION_SPIN, ITEM_COLLECTION_SPIN_END - ITEM_COLLECTION_SPIN),
            0, ITEM_COLLECTION_SPIN_END - ITEM_COLLECTION_SPIN);
    }
    match_items_initialized = true;
}

/* 0x268de0(slot): stage_preview_begin_render points DAT_00e57378 at
   g_stage_model_table[slot]. Survival's results screen (0xc0180) calls this
   with g_stage_slot ^ 1 to draw collected items; restore our dedicated Stage 2
   model table in offline Survival while leaving Bonus Item Collection (0x11)
   and Online Survival on retail. */
static void stage_preview_begin_render_hook(void)
{
    sub_00268DE0();
    if (offline_survival() && stage2_loaded && guest_byte(GAME_MODE) != 0x11u) {
        *recomp_memory_u32(ITEM_MODEL_TABLE_PTR) = SURVIVAL_MODELS;
    }
}

/* 0x269290(stage_ctx): Survival item system init. When offline Survival uses
   our dedicated Stage 2 buffer, point DAT_00e57378 and DAT_00e57210 there
   directly so retail's body never mutates stage_slot ^ 1's partner stage. */
static void survival_items_init_hook(void)
{
    if (offline_survival_fight() && stage2_loaded) {
        init_survival_items_dedicated(kernel_arg(1u));
        kernel_return(0u, 0u);
        return;
    }
    sub_00269290();
}

/* 0x14c4a0(stage_ctx): stage_activate runs the active stage's init callback.
   Stage 9 calls 0x269290 itself; initialize Survival items here on initial
   match entry for every other stage, while preserving ongoing item and spawn
   state across mid-fight two-tier stage transitions. */
static void stage_activate_hook(void)
{
    const uint32_t stage_ctx = kernel_arg(1u);
    const uint8_t prev_slot = guest_byte(stage_ctx + 0x84u);
    const uint8_t prev_stage = guest_byte(stage_ctx + 0x85u);
    sub_0014C4A0();
    if (offline_survival_fight() && current_stage() != 9u && stage2_loaded) {
        const SavedCpu saved = save_cpu();
        const bool tier_change = tier_shift_pending ||
            (match_items_initialized && prev_slot != guest_byte(STAGE_SLOT) &&
             prev_stage < STAGE_PARTNER_COUNT &&
             guest_byte(STAGE_PARTNERS + prev_stage) == current_stage());
        tier_shift_pending = false;
        if (tier_change) {
            *recomp_memory_u32(ITEM_STAGE_CTX_PTR) = stage_ctx;
            *recomp_memory_u32(ITEM_MODEL_TABLE_PTR) = SURVIVAL_MODELS;
            bind_survival_sfx_bank();
        } else {
            init_survival_items_dedicated(stage_ctx);
        }
        restore_cpu(&saved);
    }
}

/* 0x26b0c0(void): runs every frame in stage_task right after the active
   stage's update callback. Drive Survival item spawning, physics, pickup and
   rendering (0x269870) on non-Stage-9 stages, preserving g_matrix_current. */
static void stage_post_update_hook(void)
{
    if (offline_survival_fight() && current_stage() != 9u && stage2_loaded) {
        const SavedCpu saved = save_cpu();
        uint8_t saved_matrix[64];
        memcpy(saved_matrix, recomp_memory(MATRIX_CURRENT, sizeof saved_matrix), sizeof saved_matrix);
        const uint32_t ctx = STAGE_CONTEXT;
        kernel_call_lifted(sub_00269870, &ctx, 1u);
        memcpy(recomp_memory(MATRIX_CURRENT, sizeof saved_matrix), saved_matrix, sizeof saved_matrix);
        restore_cpu(&saved);
    }
    sub_0026B0C0();
}

/* 0x268780(ESI = item): item drop/arc physics. Retail lands at a fixed
   table height (1.4 = 1.0 + 0.4) assuming stage 9's flat y = 1.0 floor.
   Query stage_floor_height_at(x, z) on other stages so items rest cleanly
   on slopes, elevated areas and lower tiers. */
static void survival_item_fall_step_hook(void)
{
    if (!offline_survival_fight() || current_stage() == 9u) {
        sub_00268780();
        return;
    }
    const uint32_t item = recomp_runtime.registers.esi;
    float x = read_f32(item + 0x00u);
    float y = read_f32(item + 0x04u);
    float z = read_f32(item + 0x08u);
    float vx = read_f32(item + 0x0cu);
    float vy = read_f32(item + 0x10u);
    float vz = read_f32(item + 0x14u);

    x += vx;
    y += vy;
    z += vz;
    if (vx != 0.0f || vz != 0.0f) {
        const float len = sqrtf(vx * vx + vz * vz);
        const float test_x = len > 0.0f ? x + (vx / len) * 0.5f : x;
        const float test_z = len > 0.0f ? z + (vz / len) * 0.5f : z;
        if (query_wall_at(test_x, test_z) != 0u) {
            x -= vx;
            z -= vz;
            vx = 0.0f;
            vz = 0.0f;
        }
    }
    vy -= 0.015f;
    const uint32_t item_type = *recomp_memory_u32(item + 0x30u);
    const float table_rest_y = item_type < 12u
        ? read_f32(ITEM_PHYSICS_TABLE + item_type * 0x14u) : 1.4f;
    const float rest_y = query_floor_height(x, z) + (table_rest_y - 1.0f);
    if (y <= rest_y && vy < 0.0f) {
        y = rest_y;
        vx = 0.0f;
        vy = 0.0f;
        vz = 0.0f;
        *recomp_memory(item + 0x36u, 1u) = 1u;
    }
    const uint16_t timer = *recomp_memory_u16(item + 0x34u);
    const float alpha = timer < 0x78u ? ((float)(timer & 1u) * 0.3f + 0.5f) : 0.999f;

    write_f32(item + 0x00u, x);
    write_f32(item + 0x04u, y);
    write_f32(item + 0x08u, z);
    write_f32(item + 0x0cu, vx);
    write_f32(item + 0x10u, vy);
    write_f32(item + 0x14u, vz);
    write_f32(item + 0x18u, alpha);
    kernel_return_caller_cleanup(recomp_runtime.registers.eax);
}

/* 0x268090(ECX = item): picked-up item float-up animation. Retail clamps at
   g_body_radius_limit (2.5 = 1.0 + 1.5). Clamp relative to the local floor
   height on other stages so picked-up items rise beside the fighter. */
static void survival_item_pickup_rise_hook(void)
{
    if (!offline_survival_fight() || current_stage() == 9u) {
        sub_00268090();
        return;
    }
    const uint32_t item = recomp_runtime.registers.ecx;
    const float x = read_f32(item + 0x00u);
    float y = read_f32(item + 0x04u) + 0.12f;
    const float z = read_f32(item + 0x08u);
    const uint16_t timer = *recomp_memory_u16(item + 0x34u);
    const float ceil_y = query_floor_height(x, z) + 1.5f;
    float alpha;
    if (y > ceil_y) {
        y = ceil_y;
        *recomp_memory_u32(item + 0x20u) = 0u;
        *recomp_memory_u32(item + 0x24u) = 0u;
        alpha = (float)(timer & 1u) * 0.3f + 0.5f;
    } else {
        alpha = 0.999f;
    }
    write_f32(item + 0x04u, y);
    write_f32(item + 0x18u, alpha);
    uint32_t ret = (uint32_t)timer;
    if (timer >= 0x1eu) {
        *recomp_memory_u32(item + 0x28u) += 0x1000u;
    } else {
        const uint32_t rem = timer % 11u;
        const float scale = rem < 8u ? 1.0f : read_f32(ITEM_SHRINK_SCALE_TABLE + rem * 4u);
        write_f32(item + 0x1cu, scale);
        *recomp_memory_u32(item + 0x28u) = 0u;
        ret = (uint32_t)(timer / 11u);
    }
    kernel_return_caller_cleanup(ret);
}

void recomp_survival_stage_on_tier_shift(void)
{
    if (!offline_survival_fight()) return;
    tier_shift_pending = true;
    for (uint32_t i = 0u; i < ITEM_SLOT_COUNT; ++i) {
        const uint32_t slot = ITEM_SLOTS_BASE + i * ITEM_SLOT_STRIDE;
        *recomp_memory_u16(slot + 0x34u) = 0u;
        *recomp_memory(slot + 0x36u, 1u) = 0u;
    }
    const uint32_t opp = guest_byte(MATCH_SIDE_SETUP) == 1u ? 1u : 0u;
    const uint32_t pos = FIGHTER_POSITION + opp * 0x94u;
    write_f32(ITEM_SPAWN_X, read_f32(pos + 0x00u));
    write_f32(ITEM_SPAWN_Y, read_f32(pos + 0x04u) + 1.0f);
    write_f32(ITEM_SPAWN_Z, read_f32(pos + 0x08u));
}

RecompFunction recomp_survival_stage_lookup_manual(uint32_t address)
{
    switch (address) {
    case 0x00136280u: return frontend_next_scene_after_character_select;
    case 0x000c8fb0u: return stage_load_pair_hook;
    case 0x000ccdd0u: return battle_place_fighters_for_mode_hook;
    case 0x000d6a40u: return stage_load_env_sfx_hook;
    case 0x0014c4a0u: return stage_activate_hook;
    case 0x00268090u: return survival_item_pickup_rise_hook;
    case 0x00268780u: return survival_item_fall_step_hook;
    case 0x00268de0u: return stage_preview_begin_render_hook;
    case 0x00269290u: return survival_items_init_hook;
    case 0x0026b0c0u: return stage_post_update_hook;
    default: return NULL;
    }
}
