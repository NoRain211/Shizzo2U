/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The lifted-vs-C harness on a bound game_math function, and on synthetic
   pairs that each differ in one thing. */
#include "game_decomp_test_harness.h"

#include "decomp_diff_harness.h"
#include "game_guest_structs.h"
#include "game_rollback_config.h"

/* RAM_USED covers the highest address here, the sine table's end; copying all 128 MB is slow. */
enum { RAM_USED = 0x00f00000u, SIN_TABLE = 0x00e65f68u, SCRAP = TEST_FIX_ESP - 8u, LIFE = 0x0087ae54u };

void recomp_dispatch_indirect_site(uint32_t address, uint32_t saved_esp, const char *member, int line)
{
    (void)saved_esp, (void)member, (void)line;
    fprintf(stderr, "unexpected guest call 0x%08x\n", address);
    abort();
}

static void ret(void) { recomp_runtime.registers.esp += 4u; }

/* 0x2835c0 as register-level steps: the table cosine of a 16-bit angle on ST(0). */
static void cos_reference(void)
{
    RecompRegisters *r = &recomp_runtime.registers;
    r->eax = test_read_u32(r->esp + 4u);
    r->eax += 0x4000u;
    r->ecx = r->eax & 0xffffu;
    recomp_runtime.arithmetic_flags = 0x4u; /* hand-written replacements do not model flags */
    test_x87_push((double)test_read_f32(SIN_TABLE + r->ecx * 4u));
    ret();
}

static void cos_wrong_quarter(void)
{
    RecompRegisters *r = &recomp_runtime.registers;
    r->eax = test_read_u32(r->esp + 4u) + 0x4000u;
    r->ecx = r->eax & 0xffffu;
    test_x87_push((double)test_read_f32(SIN_TABLE + ((r->ecx + 1u) & 0xffffu) * 4u));
    ret();
}

/* Take 10 life from side 0, spilling a value below ESP as a compiled frame does. */
static void hit_with(uint32_t scrap, uint16_t damage)
{
    test_write_u32(SCRAP, scrap);
    uint16_t life;
    memcpy(&life, recomp_memory(LIFE, 2u), 2u);
    life = (uint16_t)(life - damage);
    memcpy(recomp_memory(LIFE, 2u), &life, 2u);
    ret();
}
static void hit_reference(void) { hit_with(0x11111111u, 10u); }
static void hit_other_scrap(void) { hit_with(0x22222222u, 10u); }
static void hit_wrong_damage(void) { hit_with(0x11111111u, 11u); }

static void push_plus_zero(void) { test_x87_push(0.0); ret(); }
static void push_minus_zero(void) { test_x87_push(-0.0); ret(); }
static void leave_popped_value(void) { recomp_runtime.fpu_stack[7] = 3.0; ret(); }
static void change_control_word(void) { recomp_runtime.fpu_control_word = 0x007fu; ret(); }
static void set_status(void) { recomp_runtime.fpu_status_cc = 0x4000u; ret(); }
static void set_eflags(void) { recomp_runtime.arithmetic_flags = 0x40u; ret(); }
static void set_xmm(void) { recomp_runtime.xmm[3].u[2] = 1u; ret(); }
static void set_mmx(void) { recomp_runtime.mmx[2].ud[1] = 1u; ret(); }
static void clobber_ebx(void) { recomp_runtime.registers.ebx = 0u; ret(); }
static void pop_one_too_many(void) { recomp_runtime.registers.esp += 8u; }

static RecompDecompDiff diff;

static int expect(RecompFunction reference, RecompFunction candidate, const RecompDecompDiffConfig *config,
    RecompDecompDiffResult want, const char *text)
{
    const RecompRuntime saved = recomp_runtime;
    recomp_decomp_diff(reference, candidate, config, &diff);
    TEST_CHECK(diff.result == want && strstr(diff.text, text) != NULL,
        "result %d \"%s\", want %d \"%s\"", (int)diff.result, diff.text, (int)want, text);
    TEST_CHECK(recomp_runtime.registers.eax == saved.registers.eax &&
            recomp_runtime.registers.ecx == saved.registers.ecx &&
            recomp_runtime.registers.edx == saved.registers.edx &&
            recomp_runtime.registers.ebx == saved.registers.ebx &&
            recomp_runtime.registers.esi == saved.registers.esi &&
            recomp_runtime.registers.edi == saved.registers.edi &&
            recomp_runtime.registers.ebp == saved.registers.ebp &&
            recomp_runtime.registers.esp == saved.registers.esp &&
            recomp_runtime.fpu_top == saved.fpu_top &&
            recomp_runtime.fpu_control_word == saved.fpu_control_word &&
            recomp_runtime.fpu_status_cc == saved.fpu_status_cc &&
            recomp_runtime.fpu_compare == saved.fpu_compare &&
            recomp_runtime.direction_flag == saved.direction_flag &&
            recomp_runtime.arithmetic_flags == saved.arithmetic_flags &&
            memcmp(recomp_runtime.xmm, saved.xmm, sizeof saved.xmm) == 0 &&
            memcmp(recomp_runtime.mmx, saved.mmx, sizeof saved.mmx) == 0 &&
            memcmp(recomp_runtime.fpu_stack, saved.fpu_stack, sizeof saved.fpu_stack) == 0,
        "the registers were not put back");
    return 1;
}

static int test_bound_function(void)
{
    const RecompDecompDiffConfig config = {.ram = test_ram, .ram_size = RAM_USED,
        .skip = RECOMP_DIFF_SKIP_EFLAGS};
    const RecompFunction bound = test_bound_fn(recomp_game_math_lookup_manual(0x002835c0u), 0x002835c0u);
    static const uint32_t angles[] = {0u, 0x1234u, 0xbfffu, 0xc000u, 0xffffffffu};

    TEST_CHECK(bound != NULL, "0x2835c0 is not bound");
    test_reset_regs(0x037fu);
    for (uint32_t i = 0u; i < 0x10000u; ++i) test_write_f32(SIN_TABLE + i * 4u, (float)i * 0.25f);
    for (size_t i = 0u; i < sizeof angles / sizeof angles[0]; ++i) {
        test_write_u32(TEST_FIX_ESP + 4u, angles[i]);
        if (!expect(cos_reference, bound, &config, RECOMP_DECOMP_DIFF_MATCH, "")) return 0;
    }
    return expect(cos_reference, cos_wrong_quarter, &config, RECOMP_DECOMP_DIFF_REGISTER, "st(0) dword");
}

static int test_ram_compare(void)
{
    static const RecompDecompIgnore scrap = {SCRAP, SCRAP + 4u, "spill read by no caller"};
    static const RecompDecompIgnore no_reason = {SCRAP, SCRAP + 4u, NULL}, empty = {SCRAP, SCRAP, "empty"};
    RecompDecompDiffConfig config = {.ram = test_ram, .ram_size = RAM_USED};

    test_reset_regs(0x037fu);
    test_write_u32(LIFE, 300u);
    if (!expect(hit_reference, hit_reference, &config, RECOMP_DECOMP_DIFF_MATCH, "") ||
        !expect(hit_reference, hit_other_scrap, &config, RECOMP_DECOMP_DIFF_RAM, "reference 11, candidate 22"))
        return 0;
    TEST_CHECK(diff.address == SCRAP && diff.ram_bytes == 4u, "%08x, %zu bytes", diff.address, diff.ram_bytes);
    config.ignore = &scrap;
    config.ignore_count = 1u;
    if (!expect(hit_reference, hit_other_scrap, &config, RECOMP_DECOMP_DIFF_MATCH, "") ||
        !expect(hit_reference, hit_wrong_damage, &config, RECOMP_DECOMP_DIFF_RAM,
            "guest RAM 0x0087ae54: reference 22, candidate 21, before 2c (1 bytes differ)") ||
        !expect(hit_reference, hit_wrong_damage, &config, RECOMP_DECOMP_DIFF_RAM, "\n  candidate 0x0087ae50:"))
        return 0;
    TEST_CHECK(test_read_u32(LIFE) == 300u && test_read_u32(SCRAP) == 0xa5a5a5a5u, "guest RAM was not put back");
    config.ignore = &no_reason;
    if (!expect(hit_reference, hit_reference, &config, RECOMP_DECOMP_DIFF_ERROR, "no reason")) return 0;
    config.ignore = &empty;
    if (!expect(hit_reference, hit_reference, &config, RECOMP_DECOMP_DIFF_ERROR, "empty")) return 0;
    return expect(hit_reference, NULL, &config, RECOMP_DECOMP_DIFF_ERROR, "no function");
}

static int test_cpu(void)
{
    static const struct { RecompFunction reference, candidate; uint32_t skip; const char *text; } cases[] = {
        {ret, clobber_ebx, 0u, "register ebx: reference 0x0b0b0b0b, candidate 0x00000000"},
        {ret, pop_one_too_many, 0u, "register esp"},
        {ret, change_control_word, 0u, "x87 control word: reference 0x0000037f, candidate 0x0000007f"},
        {ret, push_plus_zero, 0u, "x87 top"},
        {push_plus_zero, push_minus_zero, 0u, "st(0) dword 1"},
        {ret, set_status, RECOMP_DIFF_SKIP_X87_STATUS, "x87 status"},
        {ret, leave_popped_value, RECOMP_DIFF_SKIP_X87_EMPTY, "st(7) empty dword 1"},
        {ret, set_eflags, RECOMP_DIFF_SKIP_EFLAGS, "eflags"},
        {ret, set_xmm, RECOMP_DIFF_SKIP_XMM, "xmm3 dword 2"},
        {ret, set_mmx, RECOMP_DIFF_SKIP_MMX, "mm2 dword 1"},
    };
    RecompDecompDiffConfig config = {.ram = test_ram, .ram_size = 0x00200000u};

    test_reset_regs(0x037fu);
    for (size_t i = 0u; i < sizeof cases / sizeof cases[0]; ++i) {
        config.skip = 0u;
        if (!expect(cases[i].reference, cases[i].candidate, &config, RECOMP_DECOMP_DIFF_REGISTER, cases[i].text))
            return 0;
        if (cases[i].skip == 0u) continue;
        config.skip = cases[i].skip;
        if (!expect(cases[i].reference, cases[i].candidate, &config, RECOMP_DECOMP_DIFF_MATCH, "")) return 0;
    }
    return 1;
}

/* The shared records agree with the addresses rollback already uses. */
static int test_guest_structs(void)
{
    const RecompGameRollbackConfig *cfg = &recomp_game_rollback_doa2u;
    TEST_CHECK(GUEST_FIELD_AT(GUEST_MATCH_SIDES, 0u, GuestMatchSide, life) == cfg->state.fighter_life_addr &&
            sizeof(GuestMatchSide) == cfg->state.fighter_life_stride, "fighter life");
    TEST_CHECK(GUEST_GAME_MODE_STATE == cfg->state.match_mode_addr &&
            GUEST_BATTLE_STATE == cfg->state.battle_state_addr &&
            GUEST_BATTLE_GAME_MODE == cfg->state.battle_game_mode_addr &&
            GUEST_PAUSE_MENU_OPEN == cfg->state.pause_menu_open_addr &&
            GUEST_ROUND_TIMER == cfg->state.round_timer_addr &&
            GUEST_TASKS_SUSPENDED == cfg->state.tasks_suspended_addr, "fight globals");
    return 1;
}

static int run_suite(void)
{
    return test_bound_function() && test_ram_compare() && test_cpu() && test_guest_structs();
}

int main(void)
{
    return test_run_ram_modes(run_suite, "decomp_diff_harness_test");
}
