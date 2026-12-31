/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "custom_stage_vault.h"
#include "custom_stage_bundle.h"
#include "kernel_abi.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

enum {
    WORK = 0x00400000u, BIN = 0x00500000u, SIDES = 0x0087ae30u, STRIDE = 0x94u, STAGE = 66u, BIN_SIZE = 512u,
    RECORD = 16u, CHANNEL = 200u, SCRIPT = 208u, WEST = 0xc000u - 0x4000u, EAST = 0x0000u,
};

RecompRuntime recomp_runtime;
uint8_t *recomp_fast_ram;
static uint8_t guest_ram[0x01000000u], kept[0x01000000u];
static unsigned started;

uint8_t *recomp_memory(uint32_t address, size_t size)
{
    (void)size;
    return guest_ram + address;
}
uint32_t *recomp_memory_u32_checked(uint32_t address) { return (uint32_t *)(void *)(guest_ram + address); }
uint32_t custom_stage_le32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static void set_move(uint32_t side, uint16_t move) { memcpy(guest_ram + SIDES + side * STRIDE + 0x32u, &move, 2u); }

/* fighter_move_start is all that the module calls. */
void recomp_dispatch_indirect_site(uint32_t address, uint32_t saved_esp, const char *member, int line)
{
    (void)saved_esp; (void)member; (void)line;
    if (address != 0x0010cce0u) return;
    const uint32_t *args = recomp_memory_u32(recomp_runtime.registers.esp + 4u);
    set_move(args[1], (uint16_t)args[0]);
    ++started;
}

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        if (!(cond)) {                                                                   \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);              \
            return 1;                                                                    \
        }                                                                                \
    } while (0)

static const CustomVault vault = {
    .rails = {{-0.24f, 0.24f, -8.0f, -1.0f}, {-0.24f, 0.24f, 4.0f, 9.0f}}, .rail_count = 2u,
    .fighters = {{5u, {{RECORD, SCRIPT}, {RECORD, SCRIPT}}}}, .fighter_count = 1u,
};
static uint8_t bin[BIN_SIZE];

static float *place(uint32_t side) { return (float *)(void *)(guest_ram + SIDES + side * STRIDE + 4u); }

static void stand(uint32_t side, float x, float z, uint32_t yaw, uint16_t move)
{
    place(side)[0] = x;
    place(side)[2] = z;
    *recomp_memory_u32(SIDES + side * STRIDE + 0x14u) = yaw;
    set_move(side, move);
}

static void fresh(void)
{
    memset(guest_ram, 0, sizeof guest_ram);
    recomp_runtime.registers.esp = 0x1000u;
    *recomp_memory_u32(0x0087d08cu) = BIN;
    *recomp_memory_u32(0x0087d094u) = WORK;
    *recomp_memory(0x00878394u, 1u) = 2u;
    memset(bin, 0, sizeof bin);
    bin[RECORD] = CHANNEL;
    memset(bin + SCRIPT + 6u, 0xff, 2u);
    memcpy(guest_ram + BIN, bin, sizeof bin);
    custom_stage_vault_reset(&vault, STAGE, 0u, bin);
    stand(0u, 3.0f, -4.0f, WEST, 0u);
    stand(1u, 3.0f, 2.0f, WEST, 0u);
    started = 0u;
}

static int test_reach(void)
{
    unsigned rail = 9u;
    const float at[3] = {1.24f, 0.0f, -4.0f}, open[3] = {1.24f, 0.0f, 2.0f}, over[3] = {-1.24f, 0.0f, 5.0f};
    CHECK(fabsf(custom_vault_reach(&vault, at, WEST, &rail) - 1.0f) < 0.001f && rail == 0u);
    CHECK(custom_vault_reach(&vault, at, EAST, &rail) < 0.0f);          /* away from it */
    CHECK(custom_vault_reach(&vault, at, WEST + 0x2a00u, &rail) > 1.9f); /* 59 degrees, 61 */
    CHECK(custom_vault_reach(&vault, at, WEST + 0x2b60u, &rail) < 0.0f);
    CHECK(custom_vault_reach(&vault, open, WEST, &rail) < 0.0f);        /* through the crosswalk */
    CHECK(fabsf(custom_vault_reach(&vault, over, EAST, &rail) - 1.0f) < 0.001f && rail == 1u);
    fresh();
    CHECK(custom_vault_valid(&vault, bin, sizeof bin));
    CHECK(!custom_vault_valid(&vault, bin, SCRIPT + 6u)); /* the script has no end */
    bin[RECORD + 5u] = 0x7fu;
    CHECK(!custom_vault_valid(&vault, bin, sizeof bin));
    return 0;
}

static int test_vault(void)
{
    uint32_t script = 0u, record = 0u;
    fresh();
    CHECK(*recomp_memory_u32(BIN + RECORD) == BIN + CHANNEL && *recomp_memory_u32(BIN + RECORD + 4u) == 0u);
    stand(0u, 1.5f, -4.0f, WEST, 3u); /* a dash goes over from close by only, a run from further off */
    custom_stage_vault_update(&vault, STAGE, 0u);
    CHECK(started == 0u && !custom_stage_vault_crossing(&vault, STAGE, 0u, 0u));
    set_move(0u, 5u);
    custom_stage_vault_update(&vault, STAGE, 0u);
    CHECK(started == 1u && custom_stage_vault_crossing(&vault, STAGE, 0u, 0u) && !custom_stage_vault_crossing(&vault, STAGE, 0u, 1u));
    CHECK(custom_stage_vault_motion(&vault, STAGE, 0u, 0u, &script, &record) && script == BIN + SCRIPT + 6u && record == BIN + RECORD);
    CHECK(!custom_stage_vault_motion(&vault, STAGE, 0u, 1u, &script, &record));
    /* The other fighter waits until this one is over. */
    stand(1u, 0.8f, 5.0f, WEST, 3u);
    while (place(0u)[0] > -0.6f) {
        custom_stage_vault_update(&vault, STAGE, 0u);
        CHECK(custom_stage_vault_crossing(&vault, STAGE, 0u, 0u) && started == 1u);
        place(0u)[0] -= 0.1f;
    }
    place(0u)[0] = -0.75f;
    custom_stage_vault_update(&vault, STAGE, 0u);
    CHECK(!custom_stage_vault_crossing(&vault, STAGE, 0u, 0u) && started == 2u);
    CHECK(custom_stage_vault_crossing(&vault, STAGE, 0u, 1u));
    /* Hit on top of it: put down on the nearer side. */
    place(1u)[0] = -0.1f;
    set_move(1u, 0x200u);
    for (unsigned i = 0u; i < 20u; ++i) custom_stage_vault_update(&vault, STAGE, 0u);
    CHECK(place(1u)[0] < -0.68f && place(1u)[0] > -0.8f && !custom_stage_vault_crossing(&vault, STAGE, 0u, 1u));
    /* Not between rounds. */
    stand(0u, 0.8f, -4.0f, WEST, 3u);
    *recomp_memory(0x00878394u, 1u) = 3u;
    custom_stage_vault_update(&vault, STAGE, 0u);
    CHECK(started == 2u);
    return 0;
}

static int test_flip_and_rewind(void)
{
    fresh();
    float *aimed = (float *)(void *)(guest_ram + 0x00df3bc8u + 16u);
    aimed[0] = 0.24f;
    aimed[2] = 2.0f;
    unsigned rail = 9u;
    CHECK(!custom_stage_vault_flips(&vault, STAGE, 0u, 1u) && !custom_stage_vault_aimed(&vault, 1u, &rail)); /* the crosswalk */
    aimed[2] = -3.0f;
    /* A throw that only starts aimed at the rail does not yet pass it. */
    CHECK(custom_stage_vault_aimed(&vault, 1u, &rail) && rail == 0u && !custom_stage_vault_aimed(&vault, 2u, &rail));
    CHECK(!custom_stage_vault_crossing(&vault, STAGE, 0u, 1u));
    CHECK(!custom_stage_vault_flips(&vault, STAGE + 1u, 0u, 1u)); /* another stage's state */
    CHECK(custom_stage_vault_flips(&vault, STAGE, 0u, 1u));
    stand(1u, 0.24f, -3.0f, WEST, 0x277u);
    memcpy(kept, guest_ram, sizeof kept);
    unsigned first = 0u, second = 0u;
    for (unsigned pass = 0u; pass < 2u; ++pass) {
        unsigned *updates = pass == 0u ? &first : &second;
        while (custom_stage_vault_crossing(&vault, STAGE, 0u, 1u) && *updates < 100u) {
            place(1u)[0] -= 0.05f;
            custom_stage_vault_update(&vault, STAGE, 0u);
            ++*updates;
        }
        CHECK(place(1u)[0] < -0.68f);
        if (pass == 0u) memcpy(guest_ram, kept, sizeof kept); /* a rollback */
    }
    CHECK(first == second && first > 10u && first < 30u);
    return 0;
}

int main(void)
{
    if (test_reach() || test_vault() || test_flip_and_rewind()) return 1;
    puts("custom stage vault: ok");
    return 0;
}
