/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The parts of a Live fight's rollback session that need no game: the stop
   bit, the fight-only hash ranges, the player index, and the fight hooks over
   two fake guest pages. netplay_session.cpp and the guest's own bodies are
   stubbed here (live_fight_test_stubs, below); everything else is the real
   code the runner links. */
#include "game_state.h"
#include "kernel_abi.h"
#include "live_fight.h"
#include "live_fight_rules.h"
#include "live_match_setup.h"
#include "live_session.h"
#include "live_transport.h"
#include "netplay_wire.h"
#include "runtime.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            fprintf(stderr, "live_fight_test: %s:%d: %s\n", __FILE__, __LINE__, #condition); \
            ++failures; \
        } \
    } while (0)

/* --- fake guest pages --------------------------------------------------- */

/* 0xa94a70, g_pad_state: six 0x30-byte pads. */
static uint8_t pad_ram[0x10000];
/* 0xf0a540..0xf21ce4: the lockstep flags, the session player records, the
   logged-on users and the session key. */
static uint8_t session_ram[0x22000];
/* The guest stack kernel_call_guest pushes a return address onto. */
static uint8_t stack_ram[0x1000];
/* 0x875c00..0x87e000: the fight block the round start clears parts of. */
enum { FIGHT_BASE = 0x00875c00u };
static uint8_t fight_ram[0x8400];
/* 0xdf57bc: g_frontend_active_pad (0..3). */
static uint8_t frontend_active_pad;
/* 0x854de0: pending fighter stencil-shadow draw flag. */
static uint8_t stencil_shadow_flag;
/* 0x8a3a00..0x8a3d00: the match's ranking points and streak from before it. */
static uint8_t match_ram[0x300];
static bool shadow_active;
bool recomp_d3d_presenter_shadow_active(void) { return shadow_active; }
/* 0xe65a98: g_video_mode_flags (bit 0 = widescreen). */
static uint32_t video_mode_flags;
/* 0x87ae30, 0x87aec4: g_match_side_setup for sides 0 and 1. */
static uint8_t side_setup[2];
/* 0x8504ec: g_fighter_render_options. */
static uint32_t fighter_render_options;
/* 0x855bf4: g_player_picks. */
static uint8_t player_picks[14];
/* 0x80b7a8: the four fighters' cloth physics records. */
enum { CLOTH_BASE = 0x0080b7a8u, CLOTH_RECORD = 0xf994u };
static uint8_t cloth_ram[4u * CLOTH_RECORD];

RecompRuntime recomp_runtime;
uint8_t *recomp_fast_ram;

uint8_t *recomp_memory(uint32_t address, size_t width)
{
    if (address >= 0x00a90000u && address + width <= 0x00aa0000u) return pad_ram + (address - 0x00a90000u);
    if (address >= 0x00f00000u && address + width <= 0x00f22000u) return session_ram + (address - 0x00f00000u);
    if (address >= 0x00001000u && address + width <= 0x00002000u) return stack_ram + (address - 0x1000u);
    if (address == 0x0087ae30u && width == 1u) return &side_setup[0];
    if (address == 0x0087aec4u && width == 1u) return &side_setup[1];
    if (address >= FIGHT_BASE && address + width <= FIGHT_BASE + sizeof fight_ram) return fight_ram + (address - FIGHT_BASE);
    if (address >= CLOTH_BASE && address + width <= CLOTH_BASE + sizeof cloth_ram) return cloth_ram + (address - CLOTH_BASE);
    if (address >= 0x00855bf4u && address + width <= 0x00855c02u) return player_picks + (address - 0x00855bf4u);
    if (address >= 0x008a3a00u && address + width <= 0x008a3d00u) return match_ram + (address - 0x008a3a00u);
    if (address == 0x008504ecu && width == 4u) return (uint8_t *)&fighter_render_options;
    if (address == 0x00df57bcu && width == 1u) return &frontend_active_pad;
    if (address == 0x00854de0u && width == 1u) return &stencil_shadow_flag;
    if (address == 0x00e65a98u && width == 4u) return (uint8_t *)&video_mode_flags;
    fprintf(stderr, "live_fight_test: guest address %08x+%zu is not in the test's pages\n", address, width);
    abort();
}

uint32_t *recomp_memory_u32_checked(uint32_t address)
{
    return (uint32_t *)(void *)recomp_memory(address, sizeof(uint32_t));
}

/* --- netplay_session.cpp and the guest's own bodies --------------------- */

static bool live_on;
static bool session_enabled;
static bool session_active, session_hidden, skip_hidden_draw;
static uint32_t session_frame;
static unsigned round_starts, stop_requests;
static uint32_t started_opponent;
static bool bones_clear_at_start;

static bool fight_zero(uint32_t start, uint32_t stop)
{
    for (uint32_t a = start; a < stop; ++a)
        if (fight_ram[a - FIGHT_BASE] != 0u) return false;
    return true;
}
static unsigned original_lockstep_frames, original_round_starts, original_stop_calls;
static uint32_t round_start_eax;
static unsigned lockstep_resets;
static unsigned lockstep_stop_requests;
static unsigned unloaded_slots; /* one bit per slot fighter_bank_unload was called for */
static unsigned accessory_item_calls;
static uint32_t accessory_item_options_seen;
static bool fighter_render_invoke_item;
static unsigned original_seed_calls;
static uint32_t seed_batch_seen;
static unsigned original_crouch_calls;
static uint32_t crouch_return_eax;
static unsigned camera_pick_calls;
static uint32_t camera_pick_video_flags_seen;

bool recomp_netplay_session_live(void) { return live_on; }
bool recomp_netplay_session_enabled(void) { return session_enabled; }
bool recomp_live_rollback_active(void) { return session_active; }
bool recomp_live_rollback_hidden(void) { return session_hidden; }
bool recomp_live_skip_hidden_draw(void) { return skip_hidden_draw; }
static bool skips_hidden_draws;
bool recomp_live_skips_hidden_draws(void) { return skips_hidden_draws; }
uint32_t recomp_live_rollback_frame(void) { return session_frame; }
void recomp_live_round_started(uint32_t opponent_ina)
{
    ++round_starts;
    started_opponent = opponent_ina;
    bones_clear_at_start = fight_zero(0x00875c20u, 0x00877c20u);
}
void recomp_live_request_stop(void) { ++stop_requests; }
static unsigned match_starts, results_written;
static bool match_voided;
void recomp_live_match_started(void) { ++match_starts; }
void recomp_live_match_result_written(void) { ++results_written; }
bool recomp_live_match_voided(void) { return match_voided; }

static float view_cone_seen[3]; /* tan, sin and cos of the half width */
static unsigned view_test_calls;
static void read_view_cone(float cone[3])
{
    static const uint32_t addresses[3] = {0x00879bf4u, 0x00877c6cu, 0x0087d228u};
    for (unsigned i = 0u; i < 3u; ++i) memcpy(&cone[i], recomp_memory(addresses[i], 4u), 4u);
}
void sub_00286790(void)
{
    ++view_test_calls;
    read_view_cone(view_cone_seen);
    recomp_runtime.registers.eax = 1u;
    recomp_runtime.registers.esp += 4u;
}
static unsigned decomp_view_tests;
static void decomp_view_test(void)
{
    ++decomp_view_tests;
    sub_00286790();
}
static unsigned original_results, original_character_stats;
void sub_000D08E0(void) { ++original_results; recomp_runtime.registers.esp += 4u; }
void sub_00297870(void) { ++original_character_stats; recomp_runtime.registers.esp += 4u; }
/* The ranking calls a voided result makes, with their arguments. */
static uint32_t local_player_slot;
static unsigned grade_writes, streak_writes, type_writes, grade_broadcasts, profile_reads;
static uint32_t grade_args[2], streak_arg, type_args[3];

void sub_00298930(void) { ++original_lockstep_frames; }
void sub_000D1000(void)
{
    ++original_round_starts;
    recomp_runtime.registers.eax = round_start_eax;
}
static unsigned original_start_fights;
void sub_000D0CF0(void)
{
    ++original_start_fights;
    recomp_runtime.registers.esp += 4u;
}
static void setup_yield(void);
void sub_00293980(void) { ++original_stop_calls; }
void sub_00127A00(void)
{
    ++original_seed_calls;
    seed_batch_seen = *recomp_memory_u32(0x00f0a560u);
}
void sub_00011810(void)
{
    ++original_crouch_calls;
    kernel_return_caller_cleanup(crouch_return_eax);
}
void sub_000376D0(void)
{
    ++camera_pick_calls;
    camera_pick_video_flags_seen = *recomp_memory_u32(0x00e65a98u);
    recomp_runtime.registers.esp += 4u;
}
void sub_00294C90(void) { recomp_runtime.registers.esp += 4u; }
void sub_00295250(void) { recomp_runtime.registers.esp += 4u; }
void sub_00295720(void) { recomp_runtime.registers.esp += 4u; }
void sub_00053680(void)
{
    ++accessory_item_calls;
    accessory_item_options_seen = *recomp_memory_u32(0x008504ecu);
    recomp_runtime.registers.esp += 4u;
}
static unsigned decomp_item_calls;
static void decomp_accessory_item(void)
{
    ++decomp_item_calls;
    sub_00053680();
}

/* Stubs for the 39 hidden-draw hooks in live_fight.c. */
static unsigned hidden_draw_body_calls;
static uint32_t hidden_draw_last_body;
static uint32_t fighter_render_param3_seen;
static unsigned fighter_render_calls;
static uint8_t cloth_reset_seen, cloth_strands_seen;
static unsigned stencil_shadow_body_calls;

#define DEFINE_HIDDEN_DRAW_STUB(hex, addr, ret_bytes) \
    void sub_##hex(void) \
    { \
        ++hidden_draw_body_calls; \
        hidden_draw_last_body = (addr); \
        recomp_runtime.registers.esp += 4u + (ret_bytes); \
    }

DEFINE_HIDDEN_DRAW_STUB(00288C00, 0x00288c00u, 0u)
DEFINE_HIDDEN_DRAW_STUB(002890F0, 0x002890f0u, 4u)
DEFINE_HIDDEN_DRAW_STUB(00288540, 0x00288540u, 8u)
DEFINE_HIDDEN_DRAW_STUB(00288690, 0x00288690u, 8u)
DEFINE_HIDDEN_DRAW_STUB(002883D0, 0x002883d0u, 8u)
DEFINE_HIDDEN_DRAW_STUB(002880F0, 0x002880f0u, 8u)
DEFINE_HIDDEN_DRAW_STUB(002887D0, 0x002887d0u, 8u)
DEFINE_HIDDEN_DRAW_STUB(00288200, 0x00288200u, 12u)
DEFINE_HIDDEN_DRAW_STUB(00278720, 0x00278720u, 0u)
DEFINE_HIDDEN_DRAW_STUB(0026D3E0, 0x0026d3e0u, 0u)
DEFINE_HIDDEN_DRAW_STUB(002811E0, 0x002811e0u, 0u)
DEFINE_HIDDEN_DRAW_STUB(001FAAF0, 0x001faaf0u, 0u)
DEFINE_HIDDEN_DRAW_STUB(00193A10, 0x00193a10u, 0u)
DEFINE_HIDDEN_DRAW_STUB(001EE9C0, 0x001ee9c0u, 0u)
DEFINE_HIDDEN_DRAW_STUB(001AF520, 0x001af520u, 0u)
DEFINE_HIDDEN_DRAW_STUB(00276830, 0x00276830u, 0u)
DEFINE_HIDDEN_DRAW_STUB(002768A0, 0x002768a0u, 0u)
DEFINE_HIDDEN_DRAW_STUB(0027BE10, 0x0027be10u, 8u)
DEFINE_HIDDEN_DRAW_STUB(0027C400, 0x0027c400u, 4u)
DEFINE_HIDDEN_DRAW_STUB(0005AEF0, 0x0005aef0u, 0u)
DEFINE_HIDDEN_DRAW_STUB(00063940, 0x00063940u, 0u)
DEFINE_HIDDEN_DRAW_STUB(00063840, 0x00063840u, 0u)
DEFINE_HIDDEN_DRAW_STUB(00276D40, 0x00276d40u, 0u)
DEFINE_HIDDEN_DRAW_STUB(001A54A0, 0x001a54a0u, 0u)
DEFINE_HIDDEN_DRAW_STUB(001ED3A0, 0x001ed3a0u, 0u)
DEFINE_HIDDEN_DRAW_STUB(002660A0, 0x002660a0u, 0u)
DEFINE_HIDDEN_DRAW_STUB(0025AEE0, 0x0025aee0u, 0u)
DEFINE_HIDDEN_DRAW_STUB(002878B0, 0x002878b0u, 4u)
DEFINE_HIDDEN_DRAW_STUB(00287B20, 0x00287b20u, 4u)
DEFINE_HIDDEN_DRAW_STUB(00287C20, 0x00287c20u, 0u)
DEFINE_HIDDEN_DRAW_STUB(00287DD0, 0x00287dd0u, 4u)
DEFINE_HIDDEN_DRAW_STUB(00287F10, 0x00287f10u, 8u)
DEFINE_HIDDEN_DRAW_STUB(0026C980, 0x0026c980u, 0u)
DEFINE_HIDDEN_DRAW_STUB(002807F0, 0x002807f0u, 0u)
DEFINE_HIDDEN_DRAW_STUB(00234420, 0x00234420u, 0u)
DEFINE_HIDDEN_DRAW_STUB(001AA820, 0x001aa820u, 0u)
#undef DEFINE_HIDDEN_DRAW_STUB

void sub_0005A740(void)
{
    ++fighter_render_calls;
    uint8_t *const cloth = cloth_ram + CLOTH_RECORD; /* slot 1's: a step moves its strand's node */
    cloth_reset_seen = cloth[0];
    cloth_strands_seen = cloth[2];
    cloth[0] = 0u;
    if (cloth_strands_seen != 0u) ++cloth[0x2f18u];
    fighter_render_param3_seen = *recomp_memory_u32(recomp_runtime.registers.esp + 12u);
    *recomp_memory_u32(0x008504ecu) = fighter_render_param3_seen;
    if (fighter_render_invoke_item) {
        const RecompFunction item = recomp_live_fight_lookup(0x00053680u);
        if (item != NULL) {
            recomp_runtime.registers.esp -= 4u;
            item();
        } else {
            recomp_runtime.registers.esp -= 4u;
            sub_00053680();
        }
    }
    recomp_runtime.registers.esp += 4u;
}

void sub_000632E0(void)
{
    ++stencil_shadow_body_calls;
    *recomp_memory(0x00854de0u, 1u) = 0u;  /* the guest consumes it before drawing */
    recomp_runtime.registers.esp += 4u;
}

void recomp_dispatch_indirect_site(uint32_t address, uint32_t saved_esp, const char *member, int line)
{
    if (address == 0x000d3ac0u) { /* fighter_bank_unload: clears the flag and uses stack and registers */
        const uint32_t esp = recomp_runtime.registers.esp;
        const uint32_t slot = *recomp_memory_u32(esp + 4u);
        unloaded_slots |= 1u << slot;
        fight_ram[0x0087ad74u + slot - FIGHT_BASE] = 0u;
        memset(recomp_memory(esp - 0x100u, 0x100u), 0x5a, 0x100u);
        recomp_runtime.registers.eax = recomp_runtime.registers.ecx = 0xdeadu;
    }
    (void)saved_esp;
    (void)member;
    (void)line;
    if (address == 0x000fa3d0u) setup_yield(); /* task_yield */
    if (address == 0x002936a0u) { /* online_lockstep_reset, which restores the next start's shape */
        ++lockstep_resets;
        *recomp_memory_u32(0x00f0a734u) = 3u;
        *recomp_memory_u32(0x00f09a54u) = 1u;
    }
    const uint32_t args = recomp_runtime.registers.esp + 4u;
    switch (address) {
    case 0x00298f70u: recomp_runtime.registers.eax = local_player_slot; break;
    case 0x002980b0u: recomp_runtime.registers.eax = *recomp_memory_u32(args) / 1000u; break;
    case 0x00297550u: ++grade_writes; memcpy(grade_args, recomp_memory(args, 8u), 8u); break;
    case 0x0029b380u: ++streak_writes; streak_arg = *recomp_memory_u32(args); break;
    case 0x00297700u: ++type_writes; memcpy(type_args, recomp_memory(args, 12u), 12u); break;
    case 0x0029bde0u: ++grade_broadcasts; break;
    case 0x0029ba30u: ++profile_reads; break;
    default: break;
    }
    if (address == 0x00293980u) { /* online_lockstep_request_stop */
        ++lockstep_stop_requests;
    }
}

/* --- the rules --------------------------------------------------------- */

static void test_stop_bit(void)
{
    CHECK(RECOMP_LIVE_STOP_BUTTON == 0x8000u);
    CHECK(recomp_live_pad_add_stop(0x0001u) == 0x8001u);
    CHECK(recomp_live_pad_add_stop(0x8001u) == 0x8001u);
    CHECK(recomp_live_pad_mask_stop(0x8001u) == 0x0001u);
    CHECK(recomp_live_pad_mask_stop(0x7fffu) == 0x7fffu);
    /* Every other button and trigger bit survives both ways. */
    const uint16_t all = 0x7fffu;
    CHECK(recomp_live_pad_mask_stop(recomp_live_pad_add_stop(all)) == all);
    CHECK(recomp_live_pads_carry_stop(0x8000u, 0u));
    CHECK(recomp_live_pads_carry_stop(0u, 0x8000u));
    CHECK(recomp_live_pads_carry_stop(0x8000u, 0x8000u));
    CHECK(!recomp_live_pads_carry_stop(0x7fffu, 0x7fffu));
    CHECK(!recomp_live_pads_carry_stop(0u, 0u));
}

/* Virtual addresses are 10.x.y.z in network order, as guest memory holds them:
   the four octets in order. The comparison must order them as the octets
   spell, not as the host reads the word. */
static uint32_t ina(uint8_t a, uint8_t b, uint8_t c, uint8_t d)
{
    const uint8_t bytes[4] = {a, b, c, d};
    uint32_t value;
    memcpy(&value, bytes, sizeof value);
    return value;
}

static void test_player_index(void)
{
    const uint32_t ten_0_0_1 = ina(10u, 0u, 0u, 1u), ten_0_0_2 = ina(10u, 0u, 0u, 2u);
    CHECK(recomp_live_player_index(ten_0_0_1, ten_0_0_2) == 0u);
    CHECK(recomp_live_player_index(ten_0_0_2, ten_0_0_1) == 1u);
    /* The octet that decides is the third one here, which a host-order compare
       of the stored word would read before the first: 10.0.0.2 < 10.0.1.1. */
    const uint32_t ten_0_1_1 = ina(10u, 0u, 1u, 1u);
    CHECK(recomp_live_player_index(ten_0_0_2, ten_0_1_1) == 0u);
    CHECK(recomp_live_player_index(ten_0_1_1, ten_0_0_2) == 1u);
    /* Both sides of one fight pick different indices. */
    const uint32_t a = ina(10u, 1u, 2u, 3u), b = ina(10u, 1u, 2u, 4u);
    CHECK(recomp_live_player_index(a, b) != recomp_live_player_index(b, a));
}

static void test_hash_ranges(void)
{
    RecompRamRange ignored[RECOMP_SNAPSHOT_HASH_RANGES];
    const size_t count = recomp_live_hash_ignored(ignored, RECOMP_SNAPSHOT_HASH_RANGES);
    CHECK(count > 5u);
    const RecompRamRange kept[] = {
        {0x00875c10u, 0x0087d56cu},
        {0x0087d570u, 0x0087f53cu},
        {0x008a3968u, 0x008a396cu},
        {0x00f09b88u, 0x00f09b8cu},
        {0x00f0a560u, 0x00f0a564u},
        {0x00f21cdcu, 0x00f21ce4u},
    };
    const size_t kept_count = sizeof kept / sizeof *kept;
    size_t kept_bytes = 0u, outside = 0u;
    for (size_t i = 0u; i < kept_count; ++i) kept_bytes += kept[i].stop - kept[i].start;
    /* Sorted and disjoint; every byte outside the fight is ignored. */
    for (size_t i = 0u; i < count; ++i) {
        CHECK(ignored[i].stop > ignored[i].start);
        if (i > 0u) CHECK(ignored[i].start >= ignored[i - 1u].stop);
        bool inside = false;
        for (size_t k = 0u; k < kept_count; ++k)
            inside = inside || (ignored[i].start >= kept[k].start && ignored[i].stop <= kept[k].stop);
        if (!inside) outside += ignored[i].stop - ignored[i].start;
    }
    CHECK(outside + kept_bytes == RECOMP_XBOX_RAM_SIZE);
    /* Frames since boot, what a player's widescreen and 5.1 choices change,
       each side's own pause menu, the draw-variant byte and demo manager
       leftovers stay out; the fighters, their bones, attack/body collision
       state, camera side byte (0x87d49f), match winner, the round timer, and
       the lockstep's RNG reseed inputs stay in; the MT19937 state itself (0x8a5768-0x8a612c)
       stays out. */
    static const struct { uint32_t address; bool skipped; } probes[] = {
        {0x0087d56cu, true}, {0x00877c6cu, true}, {0x00879bf8u, true}, {0x00879c10u, true},
        {0x0087a93cu, true}, {0x0087d360u, true}, {0x0087d39cu, true}, {0x0087f538u, true},
        {0x00878390u, true}, {0x0087ae02u, true}, /* the pause menu's player and open flag */
        {0x00878391u, false}, {0x0087ae03u, false}, /* the bytes after them stay in */
        {0x00878392u, false}, {0x00878393u, true}, {0x00878394u, false}, /* g_game_mode stays, g_language skips */
        {0x008783a0u, true}, {0x008783a1u, true}, {0x008783a2u, false}, /* battle_round_end write-only */
        {0x00877c98u, true}, {0x00877c99u, true}, {0x00877c9au, false}, /* battle_round_end write-only */
        {0x00877c9fu, false}, {0x00877ca0u, true}, {0x00877ca3u, true}, /* g_fighter_draw_variant */
        {0x00877ca8u, true}, {0x00877cabu, true}, {0x00877cacu, false}, /* g_launch_info_result */
        {0x00877cb5u, true}, {0x00877cb4u, false}, /* offline 1P write-only */
        {0x00879c58u, true}, {0x00879c59u, false}, /* g_continue_countdown */
        {0x00879cf0u, true}, {0x0087a8efu, true}, {0x0087a8f0u, false}, /* g_launch_data */
        {0x0087cfc0u, true}, {0x0087d0c7u, true}, {0x0087d0c8u, false}, /* dynamic allocator/model pointers */
        {0x0087d0d4u, false}, {0x0087d0d8u, true}, {0x0087d107u, true}, {0x0087d108u, false}, /* ladder times */
        {0x0087d644u, false}, {0x0087d648u, true}, {0x0087f2afu, true}, {0x0087f51cu, true}, /* cut scenes */
        {0x0087d22cu, true}, {0x0087d22du, false}, /* g_hud_stage_flash */
        {0x0087d230u, true}, {0x0087d233u, true}, {0x0087d234u, false}, /* g_launch_data_type */
        {0x0087d3ecu, true}, {0x0087d3edu, false}, /* g_tag_stage_rotation_index */
        {0x0087d3f0u, true}, {0x0087d3ffu, true}, {0x0087d400u, false}, /* offline ladder/view-cone/scores */
        {0x0087d48cu, true}, {0x0087d48du, false}, /* g_team_stage_rotation_index */
        {0x0087d49bu, false}, {0x0087d49cu, true}, {0x0087d49du, false}, /* post-match count vs g_game_tag_match */
        {0x0087d49eu, true}, {0x0087d49fu, false}, /* 0x87d49f camera side byte stays hashed */
        {0x0087f534u, true}, {0x0087f537u, true}, {0x0087f53bu, true}, {0x0087f530u, false}, /* demo manager */
        {0x00863a8cu, true}, {0x00875c0fu, true}, {0x00875c10u, false}, {0x008a3968u, false}, /* draw matrix scratch out, g_spectator_view_mode in */
        {0x00877ea0u, true}, {0x00877ea3u, true}, /* g_back_buffer_width_over_height */
        {0x008783b8u, true}, {0x008783b9u, true}, {0x008783bau, false}, {0x008783bbu, false}, /* g_back_buffer_width vs fight bytes */
        {0x0087d3afu, false}, {0x0087d3b0u, true}, {0x0087d3b1u, true}, {0x0087d3b2u, false}, /* g_back_buffer_height */
        {0x0087cfb3u, false}, {0x0087cfb4u, true}, {0x0087cfb9u, true}, {0x0087cfbau, false}, /* g_match_result_counts vs g_match_kept_side */
        {0x008786ecu, true}, {0x008786efu, true}, {0x008786f0u, false}, /* unused bone .w floats included */
        {0x0087876cu, true}, {0x0087876fu, true}, {0x00878770u, false},
        {0x008787ecu, true}, {0x008787efu, true}, {0x008787f0u, false},
        {0x00878aecu, true}, {0x00878aefu, true}, {0x00878af0u, false},
        {0x00878b6cu, true}, {0x00878b6fu, true}, {0x00878b70u, false},
        {0x00878becu, true}, {0x00878befu, true}, {0x00878bf0u, false},
        {0x008795ecu, true}, {0x008795efu, true}, {0x008795f0u, false},
        {0x008a5768u, true}, {0x008a6128u, true}, /* MT19937 state and draw counter stay out */
        {0x00f09b88u, false}, {0x00f0a560u, false}, {0x00f21cdcu, false}, {0x00f21ce0u, false},
        {0x00f19a57u, true}, {0x00f19a5au, true}, /* g_online_match_seq: the host's moves first at the match end */
        {0x00876050u, false}, {0x00877c9cu, false}, {0x0087d498u, false}, {0x0087d49du, false},
        {0x0087d5a4u, false}, {0x0087d63cu, false}, {0x0087f51du, false}, {0x00877ca4u, true}, {0x00877ca6u, false},
        {0x008785f0u, true},
        /* Live fight state cleared at round start stays hashed. */
        {0x00877c78u, false}, {0x00877cd8u, false}, {0x0087af5cu, false}, {0x0087d128u, false},
        {0x0087d238u, false}, {0x0087d23au, false}, {0x0087d324u, false}, {0x0087d32eu, false},
        {0x0087d35au, false}, {0x0087d40cu, false}, {0x0087d44cu, false}, {0x0087d4e0u, false},
        {0x0087d3b5u, true}, {0x0087d3b7u, false}, {0x0087f450u, true},
        {0x0087d580u, true}, {0x0087f2b0u, true}, {0x0087f50cu, true}, {0x0087bfa0u, true},
        {0x00879bf0u, true}, {0x00879bf1u, true}, {0x00879bf2u, false}, /* music rotation, g_player_pick_side */
        {0x008783b5u, true}, {0x008783b6u, false},
        {0x0087d480u, false},
        {0x008783a9u, true}, {0x008783a8u, false}, {0x0087cfa4u, true}, {0x0087cfa5u, true}, {0x0087cfa6u, false},
        {0x00878392u, false}, {0x00878393u, true}, {0x00878394u, false}, /* g_language bounds */
        {0x0087af87u, false}, {0x0087af88u, true}, {0x0087af8fu, true}, {0x0087af90u, false}, /* slots 2, 3 scale */
        {0x0087ad73u, false}, {0x0087ad74u, true}, {0x0087ad75u, true}, /* g_fighter_bank_loaded */
        {0x0087ad76u, true}, {0x0087ad77u, true}, {0x0087ad78u, false},
        {0x0087ae50u, false}, {0x0087ae51u, true}, {0x0087ae52u, true}, {0x0087ae53u, false}, /* side 0's slots */
        {0x0087aee4u, false}, {0x0087aee5u, true}, {0x0087aee6u, true}, {0x0087aee7u, false}, /* side 1's slots */
        {0x00879cefu, false}, {0x00879cf0u, true}, {0x0087a8efu, true}, {0x0087a8f0u, false}, /* g_launch_data bounds */
    };
    for (size_t p = 0u; p < sizeof probes / sizeof *probes; ++p) {
        bool skipped = false;
        for (size_t i = 0u; i < count; ++i)
            skipped = skipped || (ignored[i].start <= probes[p].address && ignored[i].stop > probes[p].address);
        CHECK(skipped == probes[p].skipped);
    }
    /* A buffer that cannot hold the ranges says so instead of overflowing. */
    CHECK(recomp_live_hash_ignored(ignored, count - 1u) == 0u);
    CHECK(recomp_live_hash_ignored(NULL, RECOMP_SNAPSHOT_HASH_RANGES) == 0u);
}

/* The check hashes the fight's pages directly; it must equal the sum over a
   whole-RAM snapshot with the ignored ranges read as zero, bit for bit. */
static void test_hash_kept_matches_ignored(void)
{
    uint8_t *ram = malloc(RECOMP_XBOX_RAM_SIZE);
    CHECK(ram != NULL);
    if (ram == NULL) return;
    uint64_t x = 0x9e3779b97f4a7c15u;
    for (size_t i = 0u; i < RECOMP_XBOX_RAM_SIZE; i += 8u) {
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        memcpy(ram + i, &x, sizeof x);
    }
    RecompRamRange ignored[RECOMP_SNAPSHOT_HASH_RANGES];
    const size_t count = recomp_live_hash_ignored(ignored, RECOMP_SNAPSHOT_HASH_RANGES);
    const RecompRamRange *kept, *own;
    size_t kept_count, own_count;
    recomp_live_hash_spans(&kept, &kept_count, &own, &own_count);
    CHECK(kept_count == 6u && own_count + kept_count + 1u >= count);
    RecompGuestSnapshots snapshots;
    uint64_t slow = 0u, fast = 1u;
    CHECK(recomp_snapshots_init(&snapshots, ram, RECOMP_XBOX_RAM_SIZE, false, 1u));
    CHECK(recomp_snapshots_hash(&snapshots, ignored, count, &slow));
    CHECK(recomp_snapshots_hash_ranges(ram, RECOMP_XBOX_RAM_SIZE, kept, kept_count, own, own_count, &fast));
    CHECK(slow == fast);
    /* A byte in an ignored range or outside the fight changes neither; a kept byte changes both. */
    ram[0x00863a8cu] ^= 1u; /* draw-only matrix scratch before g_spectator_view_mode */
    ram[0x00877c24u] ^= 1u;
    ram[0x00877ca0u] ^= 1u; /* g_fighter_draw_variant */
    ram[0x00877ca3u] ^= 1u;
    ram[0x00877ea0u] ^= 1u; /* g_back_buffer_width_over_height */
    ram[0x00878393u] ^= 1u; /* g_language */
    ram[0x008783a0u] ^= 5u; /* battle_round_end write-only */
    ram[0x008783b8u] ^= 1u; /* g_back_buffer_width */
    ram[0x00878b6cu] ^= 1u; /* f1 bone 27 prv .w */
    ram[0x00878becu] ^= 1u; /* f1 bone 31 prv .w */
    ram[0x008795ecu] ^= 1u; /* f0 bone 31 posC .w */
    ram[0x00879bf1u] ^= 1u; /* g_player_pick_side */
    ram[0x00879cf0u] ^= 1u; /* g_launch_data */
    ram[0x0087cfb4u] ^= 1u; /* g_match_result_counts */
    ram[0x0087cfc0u] ^= 1u; /* dynamic allocator pointer table */
    ram[0x0087d22cu] ^= 1u; /* g_hud_stage_flash */
    ram[0x0087d3b0u] ^= 1u; /* g_back_buffer_height */
    ram[0x0087d49cu] ^= 1u; /* post-match counter */
    ram[0x0087f537u] ^= 1u; /* demo scene manager */
    ram[0x008a5768u] ^= 1u; /* MT19937 state */
    ram[0x008a6128u] ^= 1u; /* MT19937 draw counter */
    ram[0x00900000u] ^= 1u;
    CHECK(recomp_snapshots_hash_ranges(ram, RECOMP_XBOX_RAM_SIZE, kept, kept_count, own, own_count, &fast) &&
        fast == slow);
    /* Every kept fight range and RNG seed input changes the hash. */
    static const uint32_t hashed_probes[] = {
        0x00875c10u, 0x00877c78u, 0x00877cb8u, 0x008783bau, 0x0087af5cu, 0x0087cfbau,
        0x0087d128u, 0x0087d238u, 0x0087d23au, 0x0087d320u, 0x0087d342u, 0x0087d35bu,
        0x0087d408u, 0x0087d49du, 0x0087d49fu, 0x0087d4e0u,
        0x00f09b88u, 0x00f0a560u, 0x00f21cdcu, 0x00f21ce0u,
    };
    for (size_t i = 0u; i < sizeof hashed_probes / sizeof *hashed_probes; ++i) {
        ram[hashed_probes[i]] ^= 1u;
        CHECK(recomp_snapshots_hash_ranges(ram, RECOMP_XBOX_RAM_SIZE, kept, kept_count, own, own_count, &fast) &&
            fast != slow);
        ram[hashed_probes[i]] ^= 1u;
    }
    recomp_snapshots_free(&snapshots);
    free(ram);
}

static void test_window(void)
{
    CHECK(recomp_live_window(true, false, 0u) == 0u);
    CHECK(recomp_live_window(true, false, 9u) == 0u);
    CHECK(recomp_live_window(true, false, 10u) == RECOMP_ROLLBACK_WINDOW);
    CHECK(recomp_live_window(true, false, 11u) == RECOMP_ROLLBACK_WINDOW);
    CHECK(recomp_live_window(false, false, 10u) == 0u);
    CHECK(recomp_live_window(false, false, 600u) == 0u);
    /* A save-writing Live page over the fight closes the window at any frame,
       so the profile write runs on confirmed pads; it opens again when the page
       is gone. */
    CHECK(recomp_live_window(true, true, 10u) == 0u);
    CHECK(recomp_live_window(true, true, 600u) == 0u);
    CHECK(recomp_live_window(false, true, 600u) == 0u);
    CHECK(recomp_live_window(true, false, 601u) == RECOMP_ROLLBACK_WINDOW);
}

/* --- the session's ends ------------------------------------------------ */

/* A desync, the other player's timeout, a failed rewind or their goodbye: a Live
   fight hands the fight back to the game and keeps the runner alive, while every
   other session stops it, as before. */
static unsigned told_opponent, told_leaving, stopped, handed_back;
static char ended_stop[48];

static void end_tell(void *context, RecompLiveEnd end)
{
    (void)context;
    ++told_opponent;
    if (recomp_live_end_leaves(end)) ++told_leaving;
}

static void end_stop(void *context, const char *stop_id)
{
    (void)context;
    ++stopped;
    snprintf(ended_stop, sizeof ended_stop, "%s", stop_id);
}

static void end_hand_back(void *context, const char *stop_id)
{
    (void)context;
    ++handed_back;
    snprintf(ended_stop, sizeof ended_stop, "%s", stop_id);
}

static void reset_end(void)
{
    told_opponent = told_leaving = stopped = handed_back = 0u;
    ended_stop[0] = '\0';
}

static void test_session_ends(void)
{
    const RecompLiveEndOps ops = {NULL, end_tell, end_stop, end_hand_back};

    /* The stop ids stay netplay's own, so a failure is named the same either way. */
    CHECK(strcmp(recomp_live_end_stop_id(RECOMP_LIVE_END_DESYNC), "rollback:desync") == 0);
    CHECK(strcmp(recomp_live_end_stop_id(RECOMP_LIVE_END_TIMEOUT), "rollback:peer-timeout") == 0);
    CHECK(strcmp(recomp_live_end_stop_id(RECOMP_LIVE_END_REWIND), "rollback:unrestorable") == 0);
    CHECK(strcmp(recomp_live_end_stop_id(RECOMP_LIVE_END_PEER_LEFT), "rollback:peer-left") == 0);
    CHECK(strcmp(recomp_live_end_stop_id(RECOMP_LIVE_END_SAVE), "rollback:save-mispredicted") == 0);
    /* A failed session's goodbye names its end as 1 + the end; 0 is an older runner's. */
    CHECK(strcmp(recomp_live_end_reason_id(1u + RECOMP_LIVE_END_REWIND), "rollback:unrestorable") == 0);
    CHECK(strcmp(recomp_live_end_reason_id(1u + RECOMP_LIVE_END_SAVE), "rollback:save-mispredicted") == 0);
    CHECK(strcmp(recomp_live_end_reason_id(1u + RECOMP_LIVE_END_DESYNC), "rollback:desync") == 0);
    CHECK(strcmp(recomp_live_end_reason_id(0u), "reason unknown") == 0);
    CHECK(strcmp(recomp_live_end_reason_id(2u + RECOMP_LIVE_END_SAVE), "reason unknown") == 0);

    /* A Live timeout ends quietly with no runner stop: the opponent hears this side
       once, and the fight goes back to the game. */
    reset_end();
    CHECK(recomp_live_end_session(true, RECOMP_LIVE_END_TIMEOUT, &ops));
    CHECK(stopped == 0u && handed_back == 1u && told_opponent == 1u && told_leaving == 1u);
    CHECK(strcmp(ended_stop, "rollback:peer-timeout") == 0);

    /* A desync and a failed rewind end the same way, but tell the other runner that
       only the session failed: both games stay in the match on their own lockstep. */
    reset_end();
    CHECK(recomp_live_end_session(true, RECOMP_LIVE_END_DESYNC, &ops));
    CHECK(stopped == 0u && handed_back == 1u && told_opponent == 1u && told_leaving == 0u);
    CHECK(strcmp(ended_stop, "rollback:desync") == 0);
    reset_end();
    CHECK(recomp_live_end_session(true, RECOMP_LIVE_END_REWIND, &ops));
    CHECK(stopped == 0u && handed_back == 1u && told_opponent == 1u && told_leaving == 0u);
    CHECK(strcmp(ended_stop, "rollback:unrestorable") == 0);

    /* The runner that hears that failure ends the same way, with no answer. */
    reset_end();
    CHECK(recomp_live_end_session(true, RECOMP_LIVE_END_PEER_ENDED, &ops));
    CHECK(stopped == 0u && handed_back == 1u && told_opponent == 0u);
    CHECK(strcmp(ended_stop, "rollback:peer-ended") == 0);

    /* Only a lost player ends the game's own session, on both sides alike: a desync
       found by one runner alone must not drop the match from the other's game. */
    CHECK(recomp_live_end_leaves(RECOMP_LIVE_END_TIMEOUT));
    CHECK(recomp_live_end_leaves(RECOMP_LIVE_END_PEER_LEFT));
    CHECK(!recomp_live_end_leaves(RECOMP_LIVE_END_DESYNC));
    CHECK(!recomp_live_end_leaves(RECOMP_LIVE_END_REWIND));
    CHECK(!recomp_live_end_leaves(RECOMP_LIVE_END_PEER_ENDED));

    /* The other runner's goodbye (netplay.c sets peer_left; live_transport_test pins it
       crossing the route) ends a Live session at once, with no answer: they are gone. */
    reset_end();
    CHECK(recomp_live_end_session(true, RECOMP_LIVE_END_PEER_LEFT, &ops));
    CHECK(stopped == 0u && handed_back == 1u && told_opponent == 0u);
    CHECK(strcmp(ended_stop, "rollback:peer-left") == 0);

    /* Any other session still stops the runner, with the same stop id. */
    reset_end();
    CHECK(!recomp_live_end_session(false, RECOMP_LIVE_END_TIMEOUT, &ops));
    CHECK(stopped == 1u && handed_back == 0u && told_opponent == 0u);
    CHECK(strcmp(ended_stop, "rollback:peer-timeout") == 0);
    reset_end();
    CHECK(!recomp_live_end_session(false, RECOMP_LIVE_END_DESYNC, &ops));
    CHECK(stopped == 1u && handed_back == 0u);
    CHECK(strcmp(ended_stop, "rollback:desync") == 0);
    reset_end();
    CHECK(!recomp_live_end_session(false, RECOMP_LIVE_END_REWIND, &ops));
    CHECK(stopped == 1u && handed_back == 0u);
    CHECK(strcmp(ended_stop, "rollback:unrestorable") == 0);

    /* A profile write on a mispredicted frame cannot be taken back: a Live fight
       hands back to the game and keeps the runner alive; a Loopback session
       (not Live) still stops it. */
    reset_end();
    CHECK(recomp_live_end_session(true, RECOMP_LIVE_END_SAVE, &ops));
    CHECK(stopped == 0u && handed_back == 1u && told_opponent == 1u);
    CHECK(strcmp(ended_stop, "rollback:save-mispredicted") == 0);
    reset_end();
    CHECK(!recomp_live_end_session(false, RECOMP_LIVE_END_SAVE, &ops));
    CHECK(stopped == 1u && handed_back == 0u && told_opponent == 0u);
    CHECK(strcmp(ended_stop, "rollback:save-mispredicted") == 0);

    /* Missing ops end nothing and crash nothing. */
    CHECK(!recomp_live_end_session(false, RECOMP_LIVE_END_TIMEOUT, NULL));
    CHECK(recomp_live_end_session(true, RECOMP_LIVE_END_TIMEOUT, NULL));
}

/* --- the fight hooks --------------------------------------------------- */

static uint8_t *pad(uint32_t slot)
{
    return recomp_memory(0x00a94a70u + slot * 0x30u, 0x30u);
}

static void reset_guest(void)
{
    memset(pad_ram, 0, sizeof pad_ram);
    memset(session_ram, 0, sizeof session_ram);
    frontend_active_pad = 0u;
    memset(side_setup, 0, sizeof side_setup);
    recomp_runtime.registers.esp = 0x1004u;
}

static void test_lookup(void)
{
    /* Offline: neither Live lockstep nor hidden-draw skip hooks bind. */
    live_on = false;
    session_enabled = false;
    CHECK(recomp_live_fight_lookup(0x00298930u) == NULL);
    CHECK(recomp_live_fight_lookup(0x000d1000u) == NULL);
    CHECK(recomp_live_fight_lookup(0x00293980u) == NULL);
    CHECK(recomp_live_fight_lookup(0x00127a00u) == NULL);
    CHECK(recomp_live_fight_lookup(0x00011810u) == NULL);
    CHECK(recomp_live_fight_lookup(0x000376d0u) == NULL);
    CHECK(recomp_live_fight_lookup(0x00288c00u) == NULL);
    CHECK(recomp_live_fight_lookup(0x0005a740u) == NULL);
    CHECK(recomp_live_fight_lookup(0x00053680u) == NULL);

    /* Loopback (session enabled, Live off): Live lockstep stays NULL while
       hidden-draw hooks bind so RECOMP_ROLLBACK_SKIP_HIDDEN_DRAW=1 works. */
    session_enabled = true;
    CHECK(recomp_live_fight_lookup(0x00298930u) == NULL);
    CHECK(recomp_live_fight_lookup(0x000d1000u) == NULL);
    CHECK(recomp_live_fight_lookup(0x00293980u) == NULL);
    CHECK(recomp_live_fight_lookup(0x00293a60u) == NULL);
    CHECK(recomp_live_fight_lookup(0x00293a90u) == NULL);
    CHECK(recomp_live_fight_lookup(0x00127a00u) == NULL);
    CHECK(recomp_live_fight_lookup(0x00011810u) == NULL);
    CHECK(recomp_live_fight_lookup(0x000376d0u) == NULL);
    CHECK(recomp_live_fight_lookup(0x00288c00u) != NULL);
    CHECK(recomp_live_fight_lookup(0x0005a740u) != NULL);
    CHECK(recomp_live_fight_lookup(0x00053680u) != NULL);
    CHECK(recomp_live_fight_lookup(0x0005b9c0u) == NULL); /* secondary fighter draw stays unskipped */

    /* Live: both Live lockstep and hidden-draw hooks bind; do-not-skip
       boundaries stay unbound. */
    live_on = true;
    CHECK(recomp_live_fight_lookup(0x00298930u) != NULL);
    CHECK(recomp_live_fight_lookup(0x000d1000u) != NULL);
    CHECK(recomp_live_fight_lookup(0x00293980u) != NULL);
    CHECK(recomp_live_fight_lookup(0x00127a00u) != NULL);
    CHECK(recomp_live_fight_lookup(0x00011810u) != NULL);
    CHECK(recomp_live_fight_lookup(0x000376d0u) != NULL);
    CHECK(recomp_live_fight_lookup(0x00298931u) == NULL);
    CHECK(recomp_live_fight_lookup(0x00288a00u) == NULL);
    CHECK(recomp_live_fight_lookup(0x00288aa0u) == NULL);
    CHECK(recomp_live_fight_lookup(0x00288e40u) == NULL);
    CHECK(recomp_live_fight_lookup(0x0005b490u) == NULL);
    CHECK(recomp_live_fight_lookup(0x000ae300u) == NULL);
    CHECK(recomp_live_fight_lookup(0x00281e00u) == NULL);
    CHECK(recomp_live_fight_lookup(0x000b0600u) == NULL);
    CHECK(recomp_live_fight_lookup(0x00053680u) != NULL);
    CHECK(recomp_live_fight_lookup(0x0005b9c0u) == NULL);
    /* draw_mesh_chunk: the shared leaf under every model draw, bound by
       game_render_state.c, so its callers decide what skips. */
    CHECK(recomp_live_fight_lookup(0x00287000u) == NULL);
    /* fighter_strip_vertex_copy, called by fighter_render_task, which keeps
       simulating cloth/hair/strands on hidden frames; the copy may feed it. */
    CHECK(recomp_live_fight_lookup(0x0004e390u) == NULL);
}

static void test_hidden_draw_skips(void)
{
    static const struct {
        uint32_t address;
        uint32_t ret_bytes;
    } pure_skips[] = {
        {0x00288c00u, 0u},
        {0x002890f0u, 4u},
        {0x00288540u, 8u},
        {0x00288690u, 8u},
        {0x002883d0u, 8u},
        {0x002880f0u, 8u},
        {0x002887d0u, 8u},
        {0x00288200u, 12u},
        {0x00278720u, 0u},
        {0x0026d3e0u, 0u},
        {0x002811e0u, 0u},
        {0x001faaf0u, 0u},
        {0x00193a10u, 0u},
        {0x001ee9c0u, 0u},
        {0x001af520u, 0u},
        {0x00276830u, 0u},
        {0x002768a0u, 0u},
        {0x0027be10u, 8u},
        {0x0027c400u, 4u},
        {0x0005aef0u, 0u},
        {0x00063940u, 0u},
        {0x00063840u, 0u},
        {0x00276d40u, 0u},
        {0x001a54a0u, 0u},
        {0x001ed3a0u, 0u},
        {0x002660a0u, 0u},
        {0x0025aee0u, 0u},
        {0x002878b0u, 4u},
        {0x00287b20u, 4u},
        {0x00287c20u, 0u},
        {0x00287dd0u, 4u},
        {0x00287f10u, 8u},
        {0x0026c980u, 0u},
        {0x002807f0u, 0u},
        {0x00234420u, 0u},
        {0x001aa820u, 0u},
    };

    reset_guest();
    live_on = false;
    session_enabled = true;

    for (size_t i = 0u; i < sizeof pure_skips / sizeof pure_skips[0]; ++i) {
        const RecompFunction hook = recomp_live_fight_lookup(pure_skips[i].address);
        CHECK(hook != NULL);
        if (hook == NULL) continue;

        /* Passthrough when not skipping calls the lifted body. */
        skip_hidden_draw = false;
        hidden_draw_body_calls = 0u;
        hidden_draw_last_body = 0u;
        recomp_runtime.registers.esp = 0x1040u;
        hook();
        CHECK(hidden_draw_body_calls == 1u);
        CHECK(hidden_draw_last_body == pure_skips[i].address);
        CHECK(recomp_runtime.registers.esp == 0x1040u + 4u + pure_skips[i].ret_bytes);

        /* Skip when hidden bypasses the body and cleans exact RET N bytes. */
        skip_hidden_draw = true;
        recomp_runtime.registers = (RecompRegisters){1u, 2u, 3u, 4u, 5u, 6u, 7u, 0x1040u};
        hook();
        CHECK(hidden_draw_body_calls == 1u);
        CHECK(recomp_runtime.registers.esp == 0x1040u + 4u + pure_skips[i].ret_bytes);
        CHECK(recomp_runtime.registers.eax == 1u && recomp_runtime.registers.ecx == 2u &&
            recomp_runtime.registers.edx == 3u && recomp_runtime.registers.ebx == 4u &&
            recomp_runtime.registers.esi == 5u && recomp_runtime.registers.edi == 6u &&
            recomp_runtime.registers.ebp == 7u);
    }

    /* fighter_render_task (0x0005a740): Option A ORs 0x8000 into param_3 (esp + 12)
       during the call and restores the caller's stack slot afterward. Inside it,
       fighter_accessory_item_update (0x00053680) clears the hook-added 0x8000 so
       thrown-item movement (0x53ffb-0x54047) runs while model_draw still skips; a
       caller-supplied 0x8000 (the warmup loop) stays set. */
    {
        const RecompFunction render_task = recomp_live_fight_lookup(0x0005a740u);
        CHECK(render_task != NULL);
        if (render_task != NULL) {
            const uint32_t orig_options = 0x00000123u;
            fighter_render_invoke_item = true;
            skip_hidden_draw = false;
            fighter_render_calls = 0u;
            fighter_render_param3_seen = 0u;
            accessory_item_calls = 0u;
            accessory_item_options_seen = 0u;
            recomp_runtime.registers.esp = 0x1040u;
            *recomp_memory_u32(0x1040u + 12u) = orig_options;
            render_task();
            CHECK(fighter_render_calls == 1u);
            CHECK(fighter_render_param3_seen == orig_options);
            CHECK(accessory_item_calls == 1u && accessory_item_options_seen == orig_options);
            CHECK(*recomp_memory_u32(0x008504ecu) == orig_options);
            CHECK(*recomp_memory_u32(0x1040u + 12u) == orig_options);
            CHECK(recomp_runtime.registers.esp == 0x1044u);

            skip_hidden_draw = true;
            recomp_runtime.registers.esp = 0x1040u;
            *recomp_memory_u32(0x1040u + 12u) = orig_options;
            render_task();
            CHECK(fighter_render_calls == 2u);
            CHECK(fighter_render_param3_seen == (orig_options | 0x8000u));
            CHECK(accessory_item_calls == 2u && accessory_item_options_seen == orig_options);
            CHECK(*recomp_memory_u32(0x008504ecu) == (orig_options | 0x8000u));
            CHECK(*recomp_memory_u32(0x1040u + 12u) == orig_options);
            CHECK(recomp_runtime.registers.esp == 0x1044u);

            /* Caller already set 0x8000: item update keeps 0x8000 set. */
            const uint32_t caller_nodraw = orig_options | 0x8000u;
            recomp_runtime.registers.esp = 0x1040u;
            *recomp_memory_u32(0x1040u + 12u) = caller_nodraw;
            render_task();
            CHECK(fighter_render_calls == 3u);
            CHECK(accessory_item_calls == 3u && accessory_item_options_seen == caller_nodraw);
            /* The decompiled body runs in its place, with the same options. */
            recomp_live_set_accessory_item_body(decomp_accessory_item);
            recomp_runtime.registers.esp = 0x1040u;
            *recomp_memory_u32(0x1040u + 12u) = orig_options;
            render_task();
            CHECK(decomp_item_calls == 1u && accessory_item_options_seen == orig_options);
            recomp_live_set_accessory_item_body(NULL);
            recomp_runtime.registers.esp = 0x1040u;
            *recomp_memory_u32(0x1040u + 12u) = caller_nodraw;
            render_task();
            CHECK(decomp_item_calls == 1u && accessory_item_calls == 5u);
            CHECK(*recomp_memory_u32(0x1040u + 12u) == caller_nodraw);
            CHECK(recomp_runtime.registers.esp == 0x1044u);
            fighter_render_invoke_item = false;
        }
    }

    /* Cloth moves on shown frames only, from where the last one left it. */
    {
        const RecompFunction render_task = recomp_live_fight_lookup(0x0005a740u);
        uint8_t *const cloth = cloth_ram + CLOTH_RECORD, *const node = cloth + 0x2f18u;
        const uint32_t nodes = CLOTH_BASE + CLOTH_RECORD + 0x2f18u;
        cloth[2] = 1u;     /* one strand... */
        cloth[0x10u] = 1u; /* ...of one node */
        memcpy(cloth + 0x10u + 0x48u, &nodes, sizeof nodes);
        *node = 10u;
        #define RENDER_SLOT_1(hidden) do { \
            skip_hidden_draw = (hidden); \
            recomp_runtime.registers.esp = 0x1040u; \
            *recomp_memory_u32(0x1040u + 8u) = 1u; \
            *recomp_memory_u32(0x1040u + 12u) = 0u; \
            render_task(); \
        } while (0)
        skips_hidden_draws = true;
        RENDER_SLOT_1(false);
        CHECK(cloth_strands_seen == 1u && *node == 11u);

        *node = 5u;       /* a rewind */
        cloth[0] = 0x05u; /* strand and accessory resets */
        RENDER_SLOT_1(true);
        CHECK(cloth_reset_seen == 0x05u); /* accessories move the fight, so theirs is not held back */
        CHECK(cloth_strands_seen == 0u && cloth[2] == 1u && *node == 5u);
        RENDER_SLOT_1(true);
        RENDER_SLOT_1(false);
        CHECK(cloth_reset_seen == 0x01u && *node == 12u);
        RENDER_SLOT_1(false);
        CHECK(cloth_reset_seen == 0u && *node == 13u);

        /* Another costume loaded since: its nodes are not the held ones. */
        RENDER_SLOT_1(true);
        cloth[0x10u] = 2u;
        *node = 50u;
        RENDER_SLOT_1(false);
        CHECK(*node == 51u);
        #undef RENDER_SLOT_1
        skips_hidden_draws = false;
        memset(cloth_ram, 0, sizeof cloth_ram);
    }

    /* fighter_stencil_shadow_draw_hook (0x000632e0): clears u8[0x00854de0] = 0 on skip. */
    {
        skip_hidden_draw = false;
        stencil_shadow_body_calls = 0u;
        stencil_shadow_flag = 1u;
        recomp_runtime.registers.esp = 0x1040u;
        recomp_fighter_ground_shadow();
        CHECK(stencil_shadow_body_calls == 1u);
        CHECK(stencil_shadow_flag == 0u);
        CHECK(recomp_runtime.registers.esp == 0x1044u);

        skip_hidden_draw = true;
        stencil_shadow_flag = 1u;
        recomp_runtime.registers.esp = 0x1040u;
        recomp_fighter_ground_shadow();
        CHECK(stencil_shadow_body_calls == 1u);
        CHECK(stencil_shadow_flag == 0u);
        CHECK(recomp_runtime.registers.esp == 0x1044u);
    }

    skip_hidden_draw = false;
    session_enabled = false;
    /* Offline, losing a map must restore the original draw. */
    for (unsigned pass = 0; pass < 2; ++pass) {
        shadow_active = pass == 0u;
        stencil_shadow_flag = 1u;
        stencil_shadow_body_calls = 0;
        recomp_runtime.registers.esp = 0x1040u;
        recomp_fighter_ground_shadow();
        CHECK(stencil_shadow_body_calls == pass);
        CHECK(stencil_shadow_flag == 0u && recomp_runtime.registers.esp == 0x1044u);
    }
}

static void test_camera_pick_move_camera(void)
{
    reset_guest();
    live_on = true;
    const RecompFunction pick = recomp_live_fight_lookup(0x000376d0u);
    CHECK(pick != NULL);
    if (pick == NULL) return;
    camera_pick_calls = 0u;
    camera_pick_video_flags_seen = 0u;

    /* Outside an active Live rollback session, widescreen bit 0 stays untouched. */
    session_active = false;
    video_mode_flags = 0x00000011u;
    recomp_runtime.registers.esp = 0x1040u;
    pick();
    CHECK(camera_pick_calls == 1u);
    CHECK(camera_pick_video_flags_seen == 0x00000011u);
    CHECK(video_mode_flags == 0x00000011u);
    CHECK(recomp_runtime.registers.esp == 0x1044u);

    /* Inside an active Live rollback session, bit 0 is cleared for the pick so
       4:3 and 16:9 peers choose the same move camera, other bits stay set, and
       bit 0 is restored afterward. */
    session_active = true;
    video_mode_flags = 0x00000011u;
    recomp_runtime.registers.esp = 0x1040u;
    pick();
    CHECK(camera_pick_calls == 2u);
    CHECK(camera_pick_video_flags_seen == 0x00000010u);
    CHECK(video_mode_flags == 0x00000011u);
    CHECK(recomp_runtime.registers.esp == 0x1044u);

    /* A 4:3 player (bit 0 already clear) stays clear throughout. */
    video_mode_flags = 0x00000010u;
    recomp_runtime.registers.esp = 0x1040u;
    pick();
    CHECK(camera_pick_calls == 3u);
    CHECK(camera_pick_video_flags_seen == 0x00000010u);
    CHECK(video_mode_flags == 0x00000010u);
    session_active = false;

    /* A fight on the game's own lockstep (Survival, larger Team Battles) needs the same script too. */
    *recomp_memory_u32(0x00f191c8u) = 3u;
    video_mode_flags = 0x00000011u;
    recomp_runtime.registers.esp = 0x1040u;
    pick();
    CHECK(camera_pick_calls == 4u && camera_pick_video_flags_seen == 0x00000010u);
    CHECK(video_mode_flags == 0x00000011u);
}

static void set_view_cone(float tan_y, float aspect)
{
    const float tan_x = tan_y * aspect, cos_x = 1.0f / sqrtf(1.0f + tan_x * tan_x), sin_x = tan_x * cos_x;
    memcpy(recomp_memory(0x00877e9cu, 4u), &tan_y, 4u);
    memcpy(recomp_memory(0x00879bf4u, 4u), &tan_x, 4u);
    memcpy(recomp_memory(0x00877c6cu, 4u), &sin_x, 4u);
    memcpy(recomp_memory(0x0087d228u, 4u), &cos_x, 4u);
}

/* The thrown item's view test sees the same 4:3 cone on every picture shape; any other
   test, and one outside a Live fight, sees this PC's own. */
static void test_thrown_item_view(void)
{
    reset_guest();
    live_on = true;
    const RecompFunction test = recomp_live_fight_lookup(0x00286790u);
    CHECK(test != NULL);
    if (test == NULL) return;
    static const float aspects[] = {4.0f / 3.0f, 16.0f / 9.0f, 32.0f / 9.0f};
    float shared[3];
    for (unsigned i = 0u; i < 3u; ++i) {
        float own[3], after[3];
        set_view_cone(0.5f, aspects[i]);
        read_view_cone(own);
        for (unsigned call = 0u; call < 3u; ++call) {
            session_active = call != 1u;
            recomp_runtime.registers.esp = 0x1040u;
            *recomp_memory_u32(0x1040u) = call == 2u ? 0x00288aabu : 0x00053fbau; /* model_draw's, or the item's */
            test();
            CHECK(recomp_runtime.registers.eax == 1u && recomp_runtime.registers.esp == 0x1044u);
            read_view_cone(after);
            CHECK(memcmp(own, after, sizeof own) == 0);
            if (call != 0u) {
                CHECK(memcmp(view_cone_seen, own, sizeof own) == 0);
            } else if (i == 0u) {
                memcpy(shared, view_cone_seen, sizeof shared);
                CHECK(memcmp(shared, own, sizeof shared) == 0);
            } else {
                CHECK(memcmp(view_cone_seen, shared, sizeof shared) == 0);
            }
        }
    }
    /* The game's own lockstep needs it too, and the decompiled body runs in the original's place. */
    session_active = false;
    *recomp_memory_u32(0x00f191c8u) = 3u;
    recomp_live_set_view_test_body(decomp_view_test);
    recomp_runtime.registers.esp = 0x1040u;
    *recomp_memory_u32(0x1040u) = 0x00053fbau;
    test();
    CHECK(decomp_view_tests == 1u && memcmp(view_cone_seen, shared, sizeof shared) == 0);
    recomp_live_set_view_test_body(NULL);
    recomp_runtime.registers.esp = 0x1040u;
    test();
    CHECK(decomp_view_tests == 1u && view_test_calls == 11u);
    *recomp_memory_u32(0x00f191c8u) = 0u;
}

/* After a desync the match's result is not written: the record from before the match is,
   which also takes back the unfinished loss its start wrote. */
static void test_voided_match_result(void)
{
    reset_guest();
    live_on = true;
    const RecompFunction result = recomp_live_fight_lookup(0x000d08e0u);
    const RecompFunction character = recomp_live_fight_lookup(0x00297870u);
    CHECK(result != NULL && character != NULL);
    if (result == NULL || character == NULL) return;
    *recomp_memory_u32(0x008a3c9cu) = 4200u;
    *recomp_memory_u32(0x008a3ae8u) = 6u;

    match_voided = false;
    recomp_runtime.registers.esp = 0x1f00u;
    result();
    recomp_runtime.registers.esp = 0x1f00u;
    character();
    CHECK(original_results == 1u && original_character_stats == 1u && results_written == 1u && grade_writes == 0u);

    match_voided = true;
    local_player_slot = 1u;
    recomp_runtime.registers.esp = 0x1f00u;
    result();
    CHECK(recomp_runtime.registers.esp == 0x1f04u);
    CHECK(grade_writes == 1u && grade_args[0] == 4200u && grade_args[1] == 4u);
    CHECK(streak_writes == 1u && streak_arg == 6u);
    CHECK(type_writes == 1u && type_args[0] == 0u && type_args[1] == 0u && type_args[2] == UINT32_MAX);
    CHECK(grade_broadcasts == 1u && profile_reads == 1u);
    recomp_runtime.registers.esp = 0x1f00u;
    character();
    CHECK(recomp_runtime.registers.esp == 0x1f04u);
    CHECK(original_results == 1u && original_character_stats == 1u && results_written == 1u);

    /* Match types 2 and 3 keep no streak, and a spectator has no record. */
    *recomp_memory(0x00f19a4fu, 1u) = 2u;
    recomp_runtime.registers.esp = 0x1f00u;
    result();
    CHECK(grade_writes == 2u && streak_writes == 1u);
    local_player_slot = UINT32_MAX;
    recomp_runtime.registers.esp = 0x1f00u;
    result();
    CHECK(grade_writes == 2u && type_writes == 2u && original_results == 1u);
    match_voided = false;
}

static void test_should_crouch_after_move(void)
{
    reset_guest();
    live_on = true;
    const RecompFunction crouch = recomp_live_fight_lookup(0x00011810u);
    CHECK(crouch != NULL);
    if (crouch == NULL) return;
    original_crouch_calls = 0u;
    crouch_return_eax = 1u;

    /* Outside a Live rollback session the game's own body runs even when
       g_match_side_setup is 0 (CPU fighters in offline modes). */
    session_active = false;
    recomp_runtime.registers.esp = 0x1004u;
    *recomp_memory_u32(0x1008u) = 1u;
    crouch();
    CHECK(original_crouch_calls == 1u);
    CHECK(recomp_runtime.registers.eax == 1u);
    CHECK(recomp_runtime.registers.esp == 0x1008u);

    /* Inside a Live rollback session, a human side still runs the input-ring
       check in the original body. */
    session_active = true;
    side_setup[0] = 1u;
    side_setup[1] = 1u;
    recomp_runtime.registers.esp = 0x1004u;
    *recomp_memory_u32(0x1008u) = 0u;
    crouch();
    CHECK(original_crouch_calls == 2u);
    CHECK(recomp_runtime.registers.eax == 1u);
    CHECK(recomp_runtime.registers.esp == 0x1008u);

    /* Once battle_state_round_result clears g_match_side_setup at match end,
       both sides return 0 instead of falling into unsynced CRT _rand(). */
    side_setup[0] = 0u;
    side_setup[1] = 0u;
    for (uint32_t side = 0u; side < 2u; ++side) {
        recomp_runtime.registers.eax = 0xdeadbeefu;
        recomp_runtime.registers.esp = 0x1004u;
        *recomp_memory_u32(0x1008u) = side;
        crouch();
        CHECK(original_crouch_calls == 2u);
        CHECK(recomp_runtime.registers.eax == 0u);
        CHECK(recomp_runtime.registers.esp == 0x1008u);
    }

    /* The game's own lockstep (Survival, larger Team Battles) runs without a session. */
    session_active = false;
    *recomp_memory_u32(0x00f191c8u) = 3u;
    recomp_runtime.registers.esp = 0x1004u;
    *recomp_memory_u32(0x1008u) = 1u;
    crouch();
    CHECK(original_crouch_calls == 2u && recomp_runtime.registers.eax == 0u);
    *recomp_memory_u32(0x00f191c8u) = 0u;
    session_active = true;

    /* An out-of-range side index falls back safely without reading past the
       two side flags. */
    recomp_runtime.registers.esp = 0x1004u;
    *recomp_memory_u32(0x1008u) = 2u;
    crouch();
    CHECK(original_crouch_calls == 3u);
    CHECK(recomp_runtime.registers.eax == 1u);
    CHECK(recomp_runtime.registers.esp == 0x1008u);
}

/* The fight seed must not depend on how many lockstep batches this side had
   exchanged when the scene reached the seeding call: across two peers that
   count differs and every fight desyncs at its first check. */
static void test_seed_random(void)
{
    reset_guest();
    live_on = true;
    const RecompFunction seed = recomp_live_fight_lookup(0x00127a00u);
    CHECK(seed != NULL);
    if (seed == NULL) return;
    *recomp_memory_u32(0x00f0a560u) = 7u; /* g_lockstep_batch */
    seed_batch_seen = 0xffffffffu;
    seed();
    CHECK(original_seed_calls == 1u);
    CHECK(seed_batch_seen == 0u);
    CHECK(*recomp_memory_u32(0x00f0a560u) == 7u);
}

/* game_mode_match_update reseeds from these each frame from batch 10 on; a
   session starts both sides' batches at 0. */
static void test_seed_inputs_and_batch_reset(void)
{
    reset_guest();
    *recomp_memory_u32(0x00f21cdcu) = 0x11111111u; /* session key */
    *recomp_memory_u32(0x00f21ce0u) = 0x22222222u;
    *recomp_memory_u32(0x00f09b88u) = 0x33333333u; /* lockstep token */
    *recomp_memory_u32(0x00f0a560u) = 29u;         /* g_lockstep_batch */
    const uint32_t match_seq = 0x77665544u;
    memcpy(recomp_memory(0x00f19a57u, 4u), &match_seq, 4u); /* g_online_match_seq, unaligned */
    RecompLiveSeedInputs in = recomp_live_seed_inputs();
    CHECK(in.key0 == 0x11111111u && in.key1 == 0x22222222u && in.token == 0x33333333u);
    CHECK(in.batch == 29u && in.match_seq == 0x77665544u);
    recomp_live_reset_lockstep_batch();
    CHECK(*recomp_memory_u32(0x00f0a560u) == 0u);
    in = recomp_live_seed_inputs();
    CHECK(in.batch == 0u && in.key0 == 0x11111111u && in.match_seq == 0x77665544u);
}

static void test_lockstep_frame(void)
{
    reset_guest();
    live_on = true;
    const RecompFunction frame = recomp_live_fight_lookup(0x00298930u);
    CHECK(frame != NULL);
    if (frame == NULL) return;

    /* Outside a session the game's own lockstep runs. */
    session_active = false;
    frame();
    CHECK(original_lockstep_frames == 1u);
    CHECK(*(uint32_t *)recomp_memory(0x00f0a560u, 4u) == 0u);

    /* In one, both session pads become the virtual pad slots. */
    session_active = true;
    for (unsigned i = 0u; i < 0x30u; ++i) {
        pad(0u)[i] = (uint8_t)(0x10u + i);
        pad(1u)[i] = (uint8_t)(0x80u + i);
    }
    *(uint32_t *)recomp_memory(0x00f0a540u, 4u) = 7u; /* stalled */
    *(uint32_t *)recomp_memory(0x00f0a560u, 4u) = 41u; /* batch */
    recomp_runtime.registers.esp = 0x1004u;
    frame();
    CHECK(original_lockstep_frames == 1u);
    CHECK(memcmp(pad(5u), pad(0u), 0x30u) == 0);
    CHECK(memcmp(pad(6u), pad(1u), 0x30u) == 0);
    CHECK(*(uint32_t *)recomp_memory(0x00f0a540u, 4u) == 0u);
    CHECK(*(uint32_t *)recomp_memory(0x00f0a560u, 4u) == 42u);
    CHECK(recomp_runtime.registers.esp == 0x1008u); /* cdecl: the caller's arguments stay */

    /* Guest port 0 is this console's own controller and port 1 the opponent's on both
       sides (netplay_session.cpp): whichever fighter this is, nothing swaps. */
    CHECK(memcmp(pad(5u), pad(6u), 0x30u) != 0);
    /* The pause menu's port stays this console's own: the copy never writes ports 0 and 1. */
    for (unsigned i = 0u; i < 0x30u; ++i) {
        CHECK(pad(0u)[i] == (uint8_t)(0x10u + i));
        CHECK(pad(1u)[i] == (uint8_t)(0x80u + i));
    }

    /* A player who entered Live on another port (g_frontend_active_pad = 2) keeps their own
       controller on port 2 and gets the opponent on port 0. */
    frontend_active_pad = 2u;
    for (unsigned i = 0u; i < 0x30u; ++i) {
        pad(2u)[i] = (uint8_t)(0x40u + i);
        pad(0u)[i] = (uint8_t)(0xc0u + i);
    }
    memset(pad(5u), 0, 0x30u);
    memset(pad(6u), 0, 0x30u);
    recomp_runtime.registers.esp = 0x1004u;
    frame();
    CHECK(memcmp(pad(5u), pad(2u), 0x30u) == 0);
    CHECK(memcmp(pad(6u), pad(0u), 0x30u) == 0);
    frontend_active_pad = 0u;
}

/* Up to 7 frames the game's own shape stays; past that the frames per batch
   grow so the batches stay within what an older peer and the ring accept,
   and the first pad of a batch still has the frames asked for to arrive. */
static void test_lockstep_shape(void)
{
    static const struct { int32_t asked; uint32_t frames, delay; } cases[] = {
        {-1, 1u, 2u}, {1, 1u, 2u}, {2, 1u, 2u}, {3, 1u, 3u}, {7, 1u, 7u},
        {8, 2u, 5u}, {11, 2u, 6u}, {13, 2u, 7u}, {14, 3u, 6u}, {19, 3u, 7u},
        {20, 4u, 6u}, {25, 4u, 7u}, {40, 4u, 7u},
    };
    for (size_t i = 0u; i < sizeof cases / sizeof *cases; ++i) {
        uint32_t frames = 0u, delay = 0u;
        recomp_live_lockstep_shape(cases[i].asked, &frames, &delay);
        CHECK(frames == cases[i].frames);
        CHECK(delay == cases[i].delay);
    }
    for (int32_t asked = 2; asked <= 25; ++asked) {
        uint32_t frames = 0u, delay = 0u;
        recomp_live_lockstep_shape(asked, &frames, &delay);
        CHECK(frames >= 1u && frames <= 4u && delay >= 2u && delay <= 7u);
        CHECK((int32_t)(delay * frames - (frames - 1u)) >= asked);
    }

    /* The hooks store the shape for the next lockstep start, in the game's
       call order: the delay, then 1 frame a batch. 305 ms asks for 11. */
    reset_guest();
    live_on = true;
    const RecompFunction set_delay = recomp_live_fight_lookup(0x00293a60u);
    const RecompFunction set_frames = recomp_live_fight_lookup(0x00293a90u);
    CHECK(set_delay != NULL && set_frames != NULL);
    if (set_delay == NULL || set_frames == NULL) return;
    recomp_runtime.registers.esp = 0x1004u;
    *recomp_memory_u32(0x1008u) = 11u;
    set_delay();
    CHECK(recomp_runtime.registers.esp == 0x1008u);
    recomp_runtime.registers.esp = 0x1004u;
    *recomp_memory_u32(0x1008u) = 1u;
    set_frames();
    CHECK(recomp_runtime.registers.esp == 0x1008u);
    CHECK(*recomp_memory_u32(0x00f0a734u) == 6u);
    CHECK(*recomp_memory_u32(0x00f09a54u) == 2u);
    /* 50 ms asks for 3: the game's own shape. */
    recomp_runtime.registers.esp = 0x1004u;
    *recomp_memory_u32(0x1008u) = 3u;
    set_delay();
    recomp_runtime.registers.esp = 0x1004u;
    *recomp_memory_u32(0x1008u) = 1u;
    set_frames();
    CHECK(*recomp_memory_u32(0x00f0a734u) == 3u);
    CHECK(*recomp_memory_u32(0x00f09a54u) == 1u);
}

static void test_request_stop(void)
{
    reset_guest();
    live_on = true;
    const RecompFunction stop = recomp_live_fight_lookup(0x00293980u);
    CHECK(stop != NULL);
    if (stop == NULL) return;

    session_active = false;
    stop();
    CHECK(original_stop_calls == 1u);
    CHECK(stop_requests == 0u);

    session_active = true;
    session_hidden = false;
    recomp_runtime.registers.esp = 0x1004u;
    stop();
    CHECK(original_stop_calls == 1u);
    CHECK(stop_requests == 1u);
    CHECK(recomp_runtime.registers.esp == 0x1008u);

    /* netplay_session.cpp drops the request in a hidden frame; the hook still passes it on. */
    session_hidden = true;
    recomp_runtime.registers.esp = 0x1004u;
    stop();
    CHECK(stop_requests == 2u);

    /* recomp_live_send_lockstep_stop calls 0x293980 (never 0x2936a0). */
    lockstep_resets = 0u;
    lockstep_stop_requests = 0u;
    recomp_runtime.registers.esp = 0x1004u;
    recomp_live_send_lockstep_stop();
    CHECK(lockstep_stop_requests == 1u && lockstep_resets == 0u);
    CHECK(recomp_runtime.registers.esp == 0x1004u);
}

static void test_stop_lockstep(void)
{
    reset_guest();
    lockstep_resets = 0u;
    *recomp_memory_u32(0x00f0a734u) = 6u;
    *recomp_memory_u32(0x00f09a54u) = 2u;
    recomp_live_stop_lockstep();
    CHECK(lockstep_resets == 1u);
    /* The next start keeps the shape the last setter chose, as after the game's own stop. */
    CHECK(*recomp_memory_u32(0x00f0a734u) == 6u);
    CHECK(*recomp_memory_u32(0x00f09a54u) == 2u);
    CHECK(recomp_runtime.registers.esp == 0x1004u); /* kernel_call_guest restores ESP */
}

/* The session player records: g_session_player_record_ptrs 0xf192a8, records
   at g_session_player_records 0xf0a5a0, sockaddr sin_addr at +0x18, XUID at
   +0, the local mark at +0x2c. */
enum {
    RECORD_BYTES = 0x30,
    RECORD_A = 0x00f0a5a0u,
    RECORD_B = 0x00f0a5d0u,
    RECORD_C = 0x00f0a600u,
    RECORD_D = 0x00f0a630u,
    USERS = 0x00f1cba8u,
    PLAYER_COUNT = 0x00f099ecu,
    LOCAL_XUID = 0x00f191f4u,
    LOCKSTEP_FLAGS = 0x00f0a548u,
    LOCKSTEP_PLAYER0 = 0x00f1a190u,
    LOCKSTEP_PLAYER1 = 0x00f1a198u,
};

static void set_member(uint32_t record, uint64_t xuid, uint32_t ina, bool local_mark)
{
    memcpy(recomp_memory(record, 8u), &xuid, 8u);
    memcpy(recomp_memory(record + 0x18u, 4u), &ina, 4u);
    *recomp_memory(record + 0x2cu, 1u) = local_mark ? 1u : 0u;
}

static void set_slots(uint32_t first, uint32_t second)
{
    memcpy(recomp_memory(0x00f192a8u, 4u), &first, 4u);
    memcpy(recomp_memory(0x00f192acu, 4u), &second, 4u);
}

static void test_fight_pair(void)
{
    const uint64_t me = 0x0009000000000001ull, other = 0x0009000000000002ull;
    const uint32_t mine_ina = ina(10u, 0u, 0u, 2u), their_ina = ina(10u, 0u, 0u, 1u);
    uint32_t local = 0u, opponent = 0u;

    /* The logged-on XUID names the local fighter. */
    reset_guest();
    memcpy(recomp_memory(USERS, 8u), &me, 8u);
    set_member(RECORD_A, me, mine_ina, false);
    set_member(RECORD_B, other, their_ina, false);
    set_slots(RECORD_A, RECORD_B);
    CHECK(recomp_game_live_fight_pair(&local, &opponent));
    CHECK(local == mine_ina);
    CHECK(opponent == their_ina);
    CHECK(recomp_live_player_index(local, opponent) == 1u);
    /* The same pair from the other side's seat. */
    memcpy(recomp_memory(USERS, 8u), &other, 8u);
    CHECK(recomp_game_live_fight_pair(&local, &opponent));
    CHECK(local == their_ina);
    CHECK(opponent == mine_ina);
    CHECK(recomp_live_player_index(local, opponent) == 0u);

    /* Without a logged-on user the game's own local mark decides. */
    memset(recomp_memory(USERS, 8u), 0, 8u);
    set_member(RECORD_A, me, mine_ina, true);
    set_member(RECORD_B, other, their_ina, false);
    CHECK(recomp_game_live_fight_pair(&local, &opponent));
    CHECK(local == mine_ina);
    CHECK(opponent == their_ina);

    /* Both marked, or only one fighter in the table: no session. */
    set_member(RECORD_A, me, mine_ina, true);
    set_member(RECORD_B, other, their_ina, true);
    CHECK(!recomp_game_live_fight_pair(&local, &opponent));
    set_slots(RECORD_A, 0u);
    CHECK(!recomp_game_live_fight_pair(&local, &opponent));
    set_slots(0u, 0u);
    CHECK(!recomp_game_live_fight_pair(&local, &opponent));

    /* Two fighters at one address cannot be ordered into two players: both
       sides would pick the same index and swap the pads. */
    set_slots(RECORD_A, RECORD_B);
    set_member(RECORD_A, me, mine_ina, true);
    set_member(RECORD_B, other, mine_ina, false);
    CHECK(!recomp_game_live_fight_pair(&local, &opponent));
}

static void set_slot(uint32_t slot, uint32_t record)
{
    memcpy(recomp_memory(0x00f192a8u + 4u * slot, 4u), &record, 4u);
}

static void set_slot_count(uint32_t count)
{
    memcpy(recomp_memory(PLAYER_COUNT, 4u), &count, 4u);
}

static void set_local_xuid(uint64_t xuid)
{
    memcpy(recomp_memory(LOCAL_XUID, 8u), &xuid, 8u);
}

static void set_lockstep_pair(uint64_t first, uint64_t second)
{
    memcpy(recomp_memory(LOCKSTEP_PLAYER0, 8u), &first, 8u);
    memcpy(recomp_memory(LOCKSTEP_PLAYER1, 8u), &second, 8u);
    *recomp_memory(LOCKSTEP_FLAGS, 1u) = 1u;
}

/* In a 3+ player session the game's own lockstep participants (their XUIDs in
   g_lockstep_player0_id/player1_id, valid while bit 0 of
   g_online_lockstep_flags is set) name the fighters; session slots 0 and 1
   need not be them. */
static void test_fight_pair_lockstep(void)
{
    const uint64_t spectator = 0x0009000000000001ull, other = 0x0009000000000002ull;
    const uint64_t first = 0x0009000000000003ull, local_fighter = 0x0009000000000004ull;
    const uint32_t spectator_ina = ina(10u, 0u, 0u, 1u), other_ina = ina(10u, 0u, 0u, 2u);
    const uint32_t first_ina = ina(10u, 0u, 0u, 3u), local_ina = ina(10u, 0u, 0u, 4u);
    uint32_t local = 0u, opponent = 0u;

    reset_guest();
    set_slot_count(4u);
    set_slot(0u, RECORD_A);
    set_slot(1u, RECORD_B);
    set_slot(2u, RECORD_C);
    set_slot(3u, RECORD_D);
    /* Slot 0 carries the legacy local mark, but the flag names the pair, so
       slot 0 is not a fighter and the mark is ignored. */
    set_member(RECORD_A, spectator, spectator_ina, true);
    set_member(RECORD_B, other, other_ina, false);
    set_member(RECORD_C, first, first_ina, false);
    set_member(RECORD_D, local_fighter, local_ina, false);
    set_local_xuid(local_fighter);
    set_lockstep_pair(first, local_fighter);
    CHECK(recomp_game_live_fight_pair(&local, &opponent));
    CHECK(local == local_ina);
    CHECK(opponent == first_ina);

    /* From the other fighter's seat the two swap. */
    set_local_xuid(first);
    CHECK(recomp_game_live_fight_pair(&local, &opponent));
    CHECK(local == first_ina);
    CHECK(opponent == local_ina);

    /* A spectator is neither participant: no pair, and no fallback to the
       slots, even with the legacy local mark in slot 0. */
    set_local_xuid(spectator);
    CHECK(!recomp_game_live_fight_pair(&local, &opponent));

    /* Without the lockstep pair a 3+ player session uses slots 0 and 1, as
       online_get_local_player_slot does: from the fighter marked in slot 1 it
       pairs with slot 0, and from a spectator, marked in neither slot, it
       names no pair. */
    *recomp_memory(LOCKSTEP_FLAGS, 1u) = 0u;
    set_member(RECORD_A, first, first_ina, false);
    set_member(RECORD_B, local_fighter, local_ina, true);
    set_member(RECORD_C, spectator, spectator_ina, false);
    CHECK(recomp_game_live_fight_pair(&local, &opponent));
    CHECK(local == local_ina);
    CHECK(opponent == first_ina);
    set_member(RECORD_B, local_fighter, local_ina, false);
    set_member(RECORD_C, spectator, spectator_ina, true);
    CHECK(!recomp_game_live_fight_pair(&local, &opponent));

    /* A XUID on two records at different addresses names no one. */
    set_lockstep_pair(first, local_fighter);
    set_local_xuid(local_fighter);
    set_member(RECORD_C, first, ina(10u, 0u, 0u, 9u), false);
    CHECK(!recomp_game_live_fight_pair(&local, &opponent));
    set_member(RECORD_C, spectator, spectator_ina, false);

    /* One participant is no longer in the table: no pair either, even though
       the slots alone would pair (slot 1 is marked local). */
    set_member(RECORD_B, local_fighter, local_ina, true);
    set_member(RECORD_C, spectator, spectator_ina, false);
    *recomp_memory(LOCKSTEP_FLAGS, 1u) = 0u;
    CHECK(recomp_game_live_fight_pair(&local, &opponent));
    *recomp_memory(LOCKSTEP_FLAGS, 1u) = 1u;
    set_lockstep_pair(other, 0x0009000000000009ull);
    set_local_xuid(other);
    CHECK(!recomp_game_live_fight_pair(&local, &opponent));

    /* A two-player session with a usable lockstep pair resolves it the same
       way, and without one keeps the slot fallback. */
    reset_guest();
    set_slot_count(2u);
    set_member(RECORD_A, spectator, spectator_ina, false);
    set_member(RECORD_B, other, other_ina, false);
    set_slots(RECORD_A, RECORD_B);
    set_local_xuid(other);
    set_lockstep_pair(spectator, other);
    CHECK(recomp_game_live_fight_pair(&local, &opponent));
    CHECK(local == other_ina);
    CHECK(opponent == spectator_ina);
    *recomp_memory(LOCKSTEP_FLAGS, 1u) = 0u;
    set_member(RECORD_A, spectator, spectator_ina, true);
    set_member(RECORD_B, other, other_ina, false);
    CHECK(recomp_game_live_fight_pair(&local, &opponent));
    CHECK(local == spectator_ina);
    CHECK(opponent == other_ina);
}

/* A spectator's view of the same two. */
static void test_fighters(void)
{
    const uint64_t first = 0x0009000000000001ull, second = 0x0009000000000002ull;
    const uint32_t first_ina = ina(10u, 0u, 0u, 1u), second_ina = ina(10u, 0u, 0u, 2u);
    uint32_t pair[2] = {0u, 0u};

    reset_guest();
    set_member(RECORD_A, first, first_ina, false);
    set_member(RECORD_B, second, second_ina, false);
    set_slots(RECORD_A, RECORD_B);
    set_slot_count(2u);
    CHECK(recomp_game_live_fighters(pair) && pair[0] == first_ina && pair[1] == second_ina);
    /* Slot 1 keeps the record of a player who left. */
    set_slot_count(1u);
    CHECK(!recomp_game_live_fighters(pair));

    set_slot_count(2u);
    set_lockstep_pair(second, first);
    CHECK(recomp_game_live_fighters(pair) && pair[0] == first_ina && pair[1] == second_ina);
    /* Player 0's side: the lockstep's copy while it names the pair, else the session's. */
    uint32_t side[2] = {0u, 0u};
    *recomp_memory_u32(0x00f1a1a4u) = 1u;
    CHECK(recomp_game_live_sides(side) && side[0] == first_ina && side[1] == second_ina);
    *recomp_memory_u32(0x00f1a1a4u) = 0u;
    CHECK(recomp_game_live_sides(side) && side[0] == second_ina && side[1] == first_ina);
    *recomp_memory(LOCKSTEP_FLAGS, 1u) = 0u;
    *recomp_memory(0x00f09754u, 1u) = 8u;
    CHECK(recomp_game_live_sides(side) && side[0] == second_ina && side[1] == first_ina);
    *recomp_memory(0x00f09754u, 1u) = 0u;
    CHECK(recomp_game_live_sides(side) && side[0] == first_ina && side[1] == second_ina);
    CHECK(recomp_game_live_member(second_ina) && !recomp_game_live_member(second_ina + 100u));
    set_slot_count(1u);
    CHECK(!recomp_game_live_sides(side));
    set_slot_count(2u);
    /* No participant yet, though a record has no XUID either. */
    set_member(RECORD_B, 0u, second_ina, false);
    set_lockstep_pair(0u, first);
    CHECK(!recomp_game_live_fighters(pair));
    set_lockstep_pair(first, 0u);
    CHECK(!recomp_game_live_fighters(pair));
}

static void test_round_start(void)
{
    const uint64_t me = 0x0009000000000001ull, other = 0x0009000000000002ull;
    const uint32_t mine_ina = ina(10u, 0u, 0u, 2u), their_ina = ina(10u, 0u, 0u, 1u);

    reset_guest();
    live_on = true;
    memcpy(recomp_memory(USERS, 8u), &me, 8u);
    set_member(RECORD_A, me, mine_ina, true);
    set_member(RECORD_B, other, their_ina, false);
    set_slots(RECORD_A, RECORD_B);
    const RecompFunction round_start = recomp_live_fight_lookup(0x000d1000u);
    CHECK(round_start != NULL);
    if (round_start == NULL) return;

    /* The game's handshake runs first, then the leftovers are zeroed, and
       nothing beside them, and the session is asked for with the other
       fighter's address. */
    static const struct { uint32_t start, stop; } cleared[] = {
        {0x00875c20u, 0x00877c20u}, {0x00877c74u, 0x00877c94u}, {0x00877cb8u, 0x00877e98u},
        {0x00877f00u, 0x00878300u}, {0x00878310u, 0x00878390u}, {0x00878398u, 0x0087839au},
        {0x008783f0u, 0x00879bf0u}, {0x0087a948u, 0x0087ab48u},
        {0x0087ad3cu, 0x0087ad68u}, {0x0087ad80u, 0x0087ae00u}, {0x0087ae2cu, 0x0087ae2eu},
        {0x0087af5cu, 0x0087af7cu}, {0x0087bfa0u, 0x0087cfa0u}, {0x0087d0d4u, 0x0087d0d5u},
        {0x0087d108u, 0x0087d208u}, {0x0087d238u, 0x0087d23au}, {0x0087d23bu, 0x0087d23cu},
        {0x0087d25cu, 0x0087d260u}, {0x0087d320u, 0x0087d35cu}, {0x0087d3d0u, 0x0087d3ecu},
        {0x0087d408u, 0x0087d480u}, {0x0087d4e0u, 0x0087d560u},
        /* 0xa5 at 0x87d49d is a Tag match: places 2..6 of each side's lists */
        {0x0087ae0eu, 0x0087ae13u}, {0x0087ae15u, 0x0087ae1au}, {0x0087d24eu, 0x0087d253u},
        {0x0087d255u, 0x0087d25au}, {0x0087d3bau, 0x0087d3bfu}, {0x0087d3c1u, 0x0087d3c6u},
    };
    memset(fight_ram, 0xa5, sizeof fight_ram);
    round_start_eax = 0u;
    session_active = false;
    bones_clear_at_start = false;
    round_start();
    CHECK(original_round_starts == 1u);
    CHECK(round_starts == 1u);
    CHECK(started_opponent == their_ina);
    CHECK(bones_clear_at_start);
    CHECK(fight_ram[0x0087d23au - FIGHT_BASE] == 2u); /* g_match_winner_side = nobody */
    CHECK(fight_ram[0x0087d492u - FIGHT_BASE] == 0xffu);
    CHECK(fight_ram[0x0087d491u - FIGHT_BASE] == 0xa5u);
    CHECK(fight_ram[0x0087d493u - FIGHT_BASE] == 0xa5u);
    size_t zeroed = 0u, cleared_bytes = 0u;
    for (size_t i = 0u; i < sizeof cleared / sizeof *cleared; ++i) {
        CHECK(fight_zero(cleared[i].start, cleared[i].stop));
        if (cleared[i].start != 0x0087d23bu) CHECK(fight_ram[cleared[i].start - 1u - FIGHT_BASE] == 0xa5u);
        if (cleared[i].stop != 0x0087d23au) CHECK(fight_ram[cleared[i].stop - FIGHT_BASE] == 0xa5u);
        cleared_bytes += cleared[i].stop - cleared[i].start;
    }
    for (size_t i = 0u; i < sizeof fight_ram; ++i) zeroed += fight_ram[i] == 0u;
    CHECK(zeroed == cleared_bytes);

    /* Two-player Team Battle (mode 8, 1v1) keeps rollback, preserves active
       team member 0 entries, and clears unused team places (1..6) plus the
       frontend selection copy buffer (0x87d3d0-0x87d3eb). */
    memset(fight_ram, 0xa5, sizeof fight_ram);
    fight_ram[0x0087cfa0u - FIGHT_BASE] = 8u;
    fight_ram[0x0087ad3cu - FIGHT_BASE] = 1u; /* team 0 count */
    fight_ram[0x0087ad52u - FIGHT_BASE] = 1u; /* team 1 count */
    fight_ram[0x0087ae51u - FIGHT_BASE] = 0u; /* side 0 active bank */
    fight_ram[0x0087aee5u - FIGHT_BASE] = 1u; /* side 1 active bank */
    fight_ram[0x0087ad74u - FIGHT_BASE] = 1u;
    fight_ram[0x0087ad75u - FIGHT_BASE] = 1u;
    fight_ram[0x0087ad76u - FIGHT_BASE] = 0u;
    fight_ram[0x0087ad77u - FIGHT_BASE] = 0u;
    round_start_eax = 0u;
    round_start();
    CHECK(original_round_starts == 2u);
    CHECK(round_starts == 2u);
    CHECK(fight_ram[0x0087d492u - FIGHT_BASE] == 0xffu);
    CHECK(fight_ram[0x0087ad3cu - FIGHT_BASE] == 1u && fight_ram[0x0087ad52u - FIGHT_BASE] == 1u);
    /* Active member 0 entries stay intact. */
    CHECK(fight_ram[0x0087ad3du - FIGHT_BASE] == 0xa5u && fight_ram[0x0087ad44u - FIGHT_BASE] == 0xa5u);
    CHECK(fight_ram[0x0087ad4bu - FIGHT_BASE] == 0xa5u);
    CHECK(fight_ram[0x0087ad53u - FIGHT_BASE] == 0xa5u && fight_ram[0x0087ad5au - FIGHT_BASE] == 0xa5u);
    CHECK(fight_ram[0x0087ad61u - FIGHT_BASE] == 0xa5u);
    CHECK(fight_ram[0x0087ae0cu - FIGHT_BASE] == 0xa5u && fight_ram[0x0087ae13u - FIGHT_BASE] == 0xa5u);
    CHECK(fight_ram[0x0087d24cu - FIGHT_BASE] == 0xa5u && fight_ram[0x0087d253u - FIGHT_BASE] == 0xa5u);
    CHECK(fight_ram[0x0087d3b8u - FIGHT_BASE] == 0xa5u && fight_ram[0x0087d3bfu - FIGHT_BASE] == 0xa5u);
    /* Unused places 1..6 for both teams and 0x87d3d0-0x87d3eb are cleared. */
    CHECK(fight_zero(0x0087ad3eu, 0x0087ad44u) && fight_zero(0x0087ad45u, 0x0087ad4bu));
    CHECK(fight_zero(0x0087ad4cu, 0x0087ad52u));
    CHECK(fight_zero(0x0087ad54u, 0x0087ad5au) && fight_zero(0x0087ad5bu, 0x0087ad61u));
    CHECK(fight_zero(0x0087ad62u, 0x0087ad68u));
    CHECK(fight_zero(0x0087ae0du, 0x0087ae13u) && fight_zero(0x0087ae14u, 0x0087ae1au));
    CHECK(fight_zero(0x0087d24du, 0x0087d253u) && fight_zero(0x0087d254u, 0x0087d25au));
    CHECK(fight_zero(0x0087d3b9u, 0x0087d3bfu) && fight_zero(0x0087d3c0u, 0x0087d3c6u));
    CHECK(fight_zero(0x0087d3d0u, 0x0087d3ecu));

    /* Survival (mode 6) and Team Battle with >1 member on either team start no
       rollback session so fighter changes keep running on the game's lockstep. */
    static const struct { uint8_t mode, team0, team1; } no_rollback[] = {
        {6u, 1u, 1u}, {6u, 0u, 0u}, {8u, 2u, 1u}, {8u, 1u, 2u}, {8u, 3u, 3u},
    };
    for (size_t i = 0u; i < sizeof no_rollback / sizeof *no_rollback; ++i) {
        memset(fight_ram, 0xa5, sizeof fight_ram);
        fight_ram[0x0087cfa0u - FIGHT_BASE] = no_rollback[i].mode;
        fight_ram[0x0087ad3cu - FIGHT_BASE] = no_rollback[i].team0;
        fight_ram[0x0087ad52u - FIGHT_BASE] = no_rollback[i].team1;
        round_start_eax = 0u;
        round_start();
        CHECK(round_starts == 2u);
        /* Untouched leftovers: nothing cleared when no rollback session starts. */
        CHECK(fight_ram[0x00875c20u - FIGHT_BASE] == 0xa5u);
    }

    /* An aborted handshake starts nothing and leaves the bones. */
    memset(fight_ram, 0xa5, sizeof fight_ram);
    round_start_eax = 1u;
    round_start();
    CHECK(original_round_starts == 8u);
    CHECK(round_starts == 2u);
    size_t untouched = 0u;
    for (size_t i = 0u; i < sizeof fight_ram; ++i) untouched += fight_ram[i] == 0xa5u;
    CHECK(untouched == sizeof fight_ram);

    /* A Single match's fighter lists come out the same whichever bank slot each
       side is in: battle_start_fight wrote place active >> 1 and left an old
       value in the other. Places 0 and 1 take the side's own fighter, the rest
       clear. A Tag match keeps places 0 and 1, the fighter and the partner. */
    for (uint32_t tag = 0u; tag < 2u; ++tag) {
        for (uint32_t place = 0u; place < 2u; ++place) {
            memset(fight_ram, 0xa5, sizeof fight_ram);
            fight_ram[0x0087cfa0u - FIGHT_BASE] = 5u;
            fight_ram[0x0087d49du - FIGHT_BASE] = (uint8_t)tag;
            for (uint32_t side = 0u; side < 2u; ++side) {
                const uint8_t character = (uint8_t)(3u + side), costume = (uint8_t)(6u + side);
                fight_ram[0x0087ae51u + side * 0x94u - FIGHT_BASE] = (uint8_t)(side + place * 2u);
                fight_ram[0x0087ae31u + side * 0x94u - FIGHT_BASE] = character;
                fight_ram[0x0087ae32u + side * 0x94u - FIGHT_BASE] = costume;
                fight_ram[0x0087ae0cu + side * 7u + place - FIGHT_BASE] = character;
                fight_ram[0x0087d24cu + side * 7u + place - FIGHT_BASE] = costume;
            }
            round_start_eax = 0u;
            recomp_runtime.registers.esp = 0x1c00u;
            round_start();
            for (uint32_t side = 0u; side < 2u; ++side) {
                const uint32_t chars = 0x0087ae0cu + side * 7u, costumes = 0x0087d24cu + side * 7u;
                const uint32_t picks = 0x0087d3b8u + side * 7u;
                for (uint32_t i = 0u; i < 7u; ++i) {
                    const bool own = tag != 0u ? i == place : i < 2u;
                    const uint8_t other = tag != 0u && i < 2u ? 0xa5u : 0u;
                    CHECK(fight_ram[chars + i - FIGHT_BASE] == (own ? 3u + side : other));
                    CHECK(fight_ram[costumes + i - FIGHT_BASE] == (own ? 6u + side : other));
                    const uint8_t want_pick = tag != 0u ? (uint8_t)(own ? 6u + side : other)
                        : i == 0u ? (uint8_t)(6u + side) : 0u;
                    CHECK(fight_ram[picks + i - FIGHT_BASE] == want_pick);
                }
            }
            CHECK(fight_zero(0x0087d3d0u, 0x0087d3ecu));
            CHECK(fight_ram[0x0087ae0bu - FIGHT_BASE] == 0xa5u && fight_ram[0x0087ae1au - FIGHT_BASE] == 0xa5u);
            CHECK(fight_ram[0x0087d24bu - FIGHT_BASE] == 0xa5u && fight_ram[0x0087d25au - FIGHT_BASE] == 0xa5u);
            CHECK(fight_ram[0x0087d3b7u - FIGHT_BASE] == 0xa5u && fight_ram[0x0087d3c6u - FIGHT_BASE] == 0xa5u);
        }
    }

    /* A Single match or a 1v1 Team Battle unloads the bank left in each side's
       idle slot (active ^ 2; slot 3 for a former spectator, slot 0 or 1 when
       the side is in 2 or 3) through the game's own unload, keeps the active
       slots, and the call leaves the registers and the stack as they were. A
       Tag match (0x87d49d) keeps all 4 slots. */
    static const struct {
        uint8_t tag, mode, active0, active1, loaded[4];
        unsigned unloaded;
    } banks[] = {
        {0u, 5u, 0u, 1u, {1u, 1u, 0u, 1u}, 1u << 3},
        {0u, 5u, 2u, 1u, {1u, 1u, 1u, 0u}, 1u << 0},
        {0u, 5u, 0u, 3u, {1u, 1u, 0u, 1u}, 1u << 1},
        {0u, 5u, 2u, 3u, {1u, 1u, 1u, 1u}, (1u << 0) | (1u << 1)},
        {0u, 5u, 2u, 3u, {0u, 0u, 1u, 1u}, 0u},
        {1u, 5u, 0u, 1u, {1u, 1u, 0u, 1u}, 0u},
        {1u, 5u, 2u, 3u, {1u, 1u, 1u, 1u}, 0u},
        {0u, 8u, 0u, 3u, {1u, 1u, 0u, 1u}, 1u << 1},
        {0u, 8u, 2u, 1u, {1u, 1u, 1u, 0u}, 1u << 0},
        {0u, 8u, 0u, 1u, {1u, 1u, 1u, 1u}, (1u << 2) | (1u << 3)},
    };
    for (size_t i = 0u; i < sizeof banks / sizeof *banks; ++i) {
        memset(fight_ram, 0, sizeof fight_ram);
        memset(stack_ram, 0x11, sizeof stack_ram);
        fight_ram[0x0087d49du - FIGHT_BASE] = banks[i].tag;
        fight_ram[0x0087cfa0u - FIGHT_BASE] = banks[i].mode;
        fight_ram[0x0087ad3cu - FIGHT_BASE] = 1u;
        fight_ram[0x0087ad52u - FIGHT_BASE] = 1u;
        fight_ram[0x0087ae51u - FIGHT_BASE] = banks[i].active0;
        fight_ram[0x0087aee5u - FIGHT_BASE] = banks[i].active1;
        for (uint32_t s = 0u; s < 4u; ++s) fight_ram[0x0087ad74u + s - FIGHT_BASE] = banks[i].loaded[s];
        recomp_runtime.registers.esp = 0x1c00u;
        recomp_runtime.registers.ecx = 7u;
        unloaded_slots = 0u;
        round_start_eax = 0u;
        round_start();
        CHECK(unloaded_slots == banks[i].unloaded);
        for (uint32_t s = 0u; s < 4u; ++s) {
            const uint8_t want = (banks[i].unloaded & (1u << s)) != 0u ? 0u : banks[i].loaded[s];
            CHECK(fight_ram[0x0087ad74u + s - FIGHT_BASE] == want);
        }
        CHECK(recomp_runtime.registers.esp == 0x1c00u && recomp_runtime.registers.eax == 0u &&
            recomp_runtime.registers.ecx == 7u);
        size_t kept = 0u;
        for (size_t at = 0u; at < sizeof stack_ram; ++at) kept += stack_ram[at] == 0x11u;
        CHECK(kept == sizeof stack_ram);
    }
    recomp_runtime.registers.esp = 0x1004u;
}

/* --- the agreed match setup -------------------------------------------- */

/* Two consoles in one fight, each with its own guest RAM. The one under test
   runs the real hooks; the other's half of the exchange answers its yields. */
enum { TAG_FIGHT = 1u, TEAM_FIGHT = 2u, SINGLE_FIGHT = 0u, FIGHT_KINDS = 3u };
static uint32_t setup_ina[2];
static RecompLiveSetupExchange opposite;
static uint64_t clock_ms = 5000u;
static unsigned setup_sends, setup_yields, drop_sends;
static bool opposite_answers, lose_session;
static uint8_t outbox[4][RECOMP_LIVE_SETUP_BYTES];
static unsigned outbox_count;

uint64_t netplay_now_ms(void) { return clock_ms; }
bool recomp_live_transport_content_send(uint32_t virtual_ina, const uint8_t *data, size_t size)
{
    CHECK(virtual_ina == opposite.peer || opposite.peer == 0u || virtual_ina == setup_ina[opposite.side]);
    CHECK(size == RECOMP_LIVE_SETUP_BYTES);
    ++setup_sends;
    if (drop_sends != 0u) {
        --drop_sends;
        return true;
    }
    if (outbox_count < 4u && size == RECOMP_LIVE_SETUP_BYTES) memcpy(outbox[outbox_count++], data, size);
    return true;
}

static void deliver_setups(void)
{
    const unsigned count = outbox_count;
    uint8_t sent[4][RECOMP_LIVE_SETUP_BYTES], answer[RECOMP_LIVE_SETUP_BYTES];
    memcpy(sent, outbox, sizeof sent);
    outbox_count = 0u;
    if (!opposite_answers) return;
    for (unsigned i = 0u; i < count; ++i) {
        if (!recomp_live_setup_take(&opposite, opposite.peer, sent[i], sizeof sent[i])) continue;
        recomp_live_setup_write(&opposite, answer);
        recomp_live_match_setup_receive(setup_ina[opposite.side], answer, sizeof answer);
    }
}

static void setup_yield(void)
{
    ++setup_yields;
    clock_ms += 16u;
    if (lose_session) *recomp_memory_u32(0x00f0a548u) |= 0x80000000u;
    deliver_setups();
}

static void put_fight(uint32_t address, uint8_t value) { fight_ram[address - FIGHT_BASE] = value; }
static uint8_t get_fight(uint32_t address) { return fight_ram[address - FIGHT_BASE]; }

/* What both players picked: side, place, character and costume. */
static const uint8_t true_picks[2][2][2] = {{{5u, 0u}, {3u, 2u}}, {{12u, 80u}, {7u, 1u}}};
enum { TRUE_STAGE = 7u };

/* One console as Character Select leaves it. A dirty one has a former spectator's, Story's or
   demo's bytes: it read its opponent's costume, their partner and the stage
   wrong, and holds old values wherever a Live fight leaves them. */
static void set_up_console(unsigned self, unsigned kind, bool dirty)
{
    const uint64_t xuid[2] = {0x0009000000000001ull, 0x0009000000000002ull};
    reset_guest();
    memset(fight_ram, 0, sizeof fight_ram);
    memset(player_picks, 0, sizeof player_picks);
    *recomp_memory(0x008a3b00u, 1u) = 0u;
    side_setup[0] = side_setup[1] = 1u;
    setup_ina[0] = ina(10u, 0u, 0u, 1u);
    setup_ina[1] = ina(10u, 0u, 0u, 2u);
    set_member(RECORD_A, xuid[0], setup_ina[0], self == 0u);
    set_member(RECORD_B, xuid[1], setup_ina[1], self == 1u);
    set_slots(RECORD_A, RECORD_B);
    set_slot_count(2u);
    const unsigned count = kind == TAG_FIGHT ? 2u : 1u;
    const uint8_t old = (uint8_t)(0x11u + self);
    if (dirty) {
        for (uint32_t at = 0x00875c20u; at < 0x00877c20u; ++at) put_fight(at, old); /* a demo's bones */
        for (uint32_t at = 0x008783f0u; at < 0x00879bf0u; ++at) put_fight(at, old);
        for (uint32_t i = 0u; i < 14u; ++i) { /* Story's and Team Battle's lists */
            put_fight(0x0087ae0cu + i, old);
            put_fight(0x0087d24cu + i, old);
            put_fight(0x0087d3b8u + i, old);
            player_picks[i] = old;
        }
        for (uint32_t i = 0u; i < 28u; ++i) put_fight(0x0087d3d0u + i, old);
        for (uint32_t i = 0u; i < 44u; ++i) put_fight(0x0087ad3cu + i, old);
        for (uint32_t i = 0u; i < 7u; ++i) { /* battle_load_mode_settings clears the members' states */
            put_fight(0x0087ad4bu + i, 0u);
            put_fight(0x0087ad61u + i, 0u);
        }
        put_fight(0x00878398u, 1u);  /* two human pads, offline Tag */
        put_fight(0x0087d0d4u, 7u);  /* the CPU level */
        put_fight(0x0087d23au, self);
        put_fight(0x0087d25cu, 43u); /* the KO replay's position */
        put_fight(0x008783a9u, 1u);  /* the stage in the other slot */
        put_fight(0x0087ae51u, 2u);  /* and fighter 0, with a watched one's bank left in 3 */
        put_fight(0x0087ad76u, 1u);
        put_fight(0x0087ad77u, 1u);
    }
    put_fight(0x0087cfa0u, kind == TEAM_FIGHT ? 8u : 5u);
    put_fight(0x0087d49du, kind == TAG_FIGHT);
    put_fight(0x0087aee5u, 1u);
    put_fight(0x0087cfa4u + get_fight(0x008783a9u), dirty && self == 1u ? 9u : TRUE_STAGE);
    for (uint32_t side = 0u; side < 2u; ++side) {
        for (uint32_t place = 0u; place < count; ++place) {
            uint8_t character = true_picks[side][place][0], costume = true_picks[side][place][1];
            if (dirty && side != self) { /* #781: 80 for 0, and a partner another fighter */
                costume = place == 0u && costume == 0u ? 80u : 0u;
                if (place == 1u) character = 1u;
            }
            put_fight(0x0087ae0cu + side * 7u + place, character);
            put_fight(0x0087d24cu + side * 7u + place, costume);
            put_fight(0x0087d3b8u + side * 7u + place, costume);
            player_picks[side * 7u + place] = character;
            if (place != 0u) continue;
            put_fight(0x0087ae31u + side * 0x94u, character);
            put_fight(0x0087ae32u + side * 0x94u, costume);
            if (kind != TEAM_FIGHT) continue;
            put_fight(0x0087ad3cu + side * 0x16u, 1u);
            put_fight(0x0087ad3du + side * 0x16u, character);
            put_fight(0x0087ad44u + side * 0x16u, costume);
        }
    }
}

/* This console through the start of a fight against the other's setup, up to frame 0. */
static void start_fight(unsigned self, unsigned kind, bool dirty, bool other_dirty)
{
    RecompLiveMatchSetup theirs;
    set_up_console(1u - self, kind, other_dirty);
    recomp_live_match_setup_read(&theirs);
    recomp_live_setup_begin(&opposite, setup_ina[1u - self], setup_ina[self], (uint8_t)(1u - self), 77u, &theirs);
    set_up_console(self, kind, dirty);
    outbox_count = setup_sends = setup_yields = 0u;
    live_on = true;
    session_active = false;
    original_start_fights = 0u;
    recomp_runtime.registers.esp = 0x1c00u;
    const RecompFunction start = recomp_live_fight_lookup(0x000d0cf0u);
    CHECK(start != NULL);
    if (start == NULL) return;
    start();
    CHECK(original_start_fights == 1u && recomp_runtime.registers.esp == 0x1c04u);
    deliver_setups(); /* the last answer arrives while this side loads */
    /* battle_start_fight then loads them, and writes what it loaded to place slot >> 1. */
    for (uint32_t side = 0u; side < 2u && kind != TAG_FIGHT; ++side) {
        const uint32_t place = get_fight(0x0087ae51u + side * 0x94u) >> 1;
        put_fight(0x0087ae0cu + side * 7u + place, get_fight(0x0087ae31u + side * 0x94u));
        put_fight(0x0087d24cu + side * 7u + place, get_fight(0x0087ae32u + side * 0x94u));
    }
    round_start_eax = 0u;
    recomp_runtime.registers.esp = 0x1c00u;
    recomp_live_fight_lookup(0x000d1000u)();
}

/* The bytes of the fight block a desync check covers. */
static bool same_checked_fight(const uint8_t *a, const uint8_t *b)
{
    const RecompRamRange *kept, *own;
    size_t kept_count, own_count;
    recomp_live_hash_spans(&kept, &kept_count, &own, &own_count);
    bool same = true;
    for (uint32_t at = 0x00875c10u; at < FIGHT_BASE + sizeof fight_ram; ++at) {
        bool skip = false;
        for (size_t i = 0u; i < own_count; ++i) skip |= at >= own[i].start && at < own[i].stop;
        if (skip || a[at - FIGHT_BASE] == b[at - FIGHT_BASE]) continue;
        fprintf(stderr, "live_fight_test: %08x: %02x and %02x\n", at, a[at - FIGHT_BASE], b[at - FIGHT_BASE]);
        same = false;
    }
    return same;
}

/* A spectated fight, Story or a demo before a Live fight, on one side or on both: each kind of
   fight starts from the same checked bytes on both, with the fighters their own players picked. */
static void test_setup_dirty_history(void)
{
    static uint8_t first[sizeof fight_ram];
    for (unsigned kind = 0u; kind < FIGHT_KINDS; ++kind)
        for (unsigned dirt = 0u; dirt < 4u; ++dirt) {
            const bool dirty[2] = {(dirt & 1u) != 0u, (dirt & 2u) != 0u};
            uint32_t setups[2] = {0u, 0u}, raw[2];
            opposite_answers = true;
            for (unsigned self = 0u; self < 2u; ++self) {
                set_up_console(self, kind, dirty[self]);
                raw[self] = recomp_live_match_setup_hash();
                drop_sends = self; /* one lost message is sent again */
                start_fight(self, kind, dirty[self], dirty[1u - self]);
                CHECK(setup_yields >= 1u && opposite.done);
                for (uint32_t side = 0u; side < 2u; ++side) {
                    const uint8_t *pick = true_picks[side][0];
                    CHECK(get_fight(0x0087ae31u + side * 0x94u) == pick[0]);
                    CHECK(get_fight(0x0087ae32u + side * 0x94u) == pick[1]);
                    CHECK(get_fight(0x0087d3b8u + side * 7u) == pick[1]);
                    if (kind == TEAM_FIGHT) CHECK(get_fight(0x0087ad44u + side * 0x16u) == pick[1]);
                    if (kind != TAG_FIGHT) continue;
                    CHECK(get_fight(0x0087ae0du + side * 7u) == true_picks[side][1][0]);
                    CHECK(get_fight(0x0087d24du + side * 7u) == true_picks[side][1][1]);
                }
                CHECK(get_fight(0x0087cfa4u + get_fight(0x008783a9u)) == TRUE_STAGE);
                if (dirty[self]) { /* spectators are told what the fighters loaded */
                    const uint8_t *header = recomp_memory(kind == TAG_FIGHT ? 0x00f1abf8u : 0x00f09668u, 9u);
                    CHECK(memcmp(header, true_picks[0][0], 2u) == 0 && memcmp(header + 2u, true_picks[1][0], 2u) == 0);
                    if (kind == TAG_FIGHT)
                        CHECK(memcmp(header + 4u, true_picks[0][1], 2u) == 0 && memcmp(header + 6u, true_picks[1][1], 2u) == 0);
                    CHECK(header[kind == TAG_FIGHT ? 8u : 4u] == TRUE_STAGE);
                }
                setups[self] = recomp_live_seed_inputs().setup;
                if (self == 0u) memcpy(first, fight_ram, sizeof first);
            }
            CHECK(same_checked_fight(first, fight_ram));
            CHECK(setups[0] == setups[1]);
            /* Without the exchange a dirty side loads another fight, and the session id's hash tells. */
            CHECK((raw[0] == raw[1]) == (dirt == 0u));
        }
}

static void test_setup_messages(void)
{
    const uint32_t a_ina = ina(10u, 0u, 0u, 1u), b_ina = ina(10u, 0u, 0u, 2u);
    const RecompLiveMatchSetup setup = {.mode = 5u, .stage = 7u, .picks = {{{5u, 0u}}, {{12u, 80u}}}};
    RecompLiveMatchSetup agreed;
    RecompLiveSetupExchange a = {0}, b;
    uint8_t from_a[RECOMP_LIVE_SETUP_BYTES], from_b[RECOMP_LIVE_SETUP_BYTES], old[RECOMP_LIVE_SETUP_BYTES];

    /* Control: normal successful delivery completes both exchanges and stops sending. */
    recomp_live_setup_begin(&b, b_ina, a_ina, 1u, 20u, &setup);
    recomp_live_setup_write(&b, from_b);
    CHECK(!recomp_live_setup_take(&a, b_ina, from_b, sizeof from_b));
    recomp_live_setup_begin(&a, a_ina, b_ina, 0u, 10u, &setup);
    CHECK(recomp_live_setup_take(&a, b_ina, from_b, sizeof from_b) && !a.done);
    CHECK(!recomp_live_setup_agreed(&a, &agreed));
    recomp_live_setup_write(&a, from_a);
    CHECK(recomp_live_setup_take(&b, a_ina, from_a, sizeof from_a) && b.done);
    recomp_live_setup_write(&b, old);
    CHECK(!recomp_live_setup_take(&a, b_ina, old, sizeof old) && a.done);
    recomp_live_setup_write(&a, from_a);
    CHECK(!recomp_live_setup_take(&b, a_ina, from_a, sizeof from_a)); /* both done: quiet, no reply loop */
    CHECK(recomp_live_setup_agreed(&a, &agreed) && memcmp(&agreed, &setup, sizeof setup) == 0);
    CHECK(recomp_live_setup_agreed(&b, &agreed) && memcmp(&agreed, &setup, sizeof setup) == 0);

    /* A new fight on a does not get answered by b's completed previous fight, and a late
       completed message from b's last fight does not settle or perturb a's new one. */
    recomp_live_setup_begin(&a, a_ina, b_ina, 0u, 11u, &setup);
    recomp_live_setup_write(&a, from_a);
    CHECK(!recomp_live_setup_take(&b, a_ina, from_a, sizeof from_a)); /* a new fight's: not this one's picks */
    CHECK(!recomp_live_setup_take(&a, b_ina, old, sizeof old) && !a.done && a.heard == 0u);

    /* Final-echo loss: a completes and its final echo is dropped; b's retry goes through
       the normal receive path (recomp_live_setup_take), emits a's final echo, completes b,
       and then both sides go quiet without a reply loop. */
    recomp_live_setup_begin(&b, b_ina, a_ina, 1u, 21u, &setup);
    recomp_live_setup_write(&a, from_a);
    CHECK(recomp_live_setup_take(&b, a_ina, from_a, sizeof from_a) && !b.done);
    recomp_live_setup_write(&b, from_b);
    CHECK(recomp_live_setup_take(&a, b_ina, from_b, sizeof from_b) && a.done);
    /* Drop a's final echo. b retries from_b (still done=0, echoing a's nonce 11). */
    CHECK(recomp_live_setup_take(&a, b_ina, from_b, sizeof from_b));
    recomp_live_setup_write(&a, from_a);
    /* Even a second lost echo recovers cleanly on another retry from b. */
    CHECK(recomp_live_setup_take(&a, b_ina, from_b, sizeof from_b));
    recomp_live_setup_write(&a, from_a);
    CHECK(!recomp_live_setup_take(&b, a_ina, from_a, sizeof from_a) && b.done);
    recomp_live_setup_write(&b, from_b);
    CHECK(!recomp_live_setup_take(&a, b_ina, from_b, sizeof from_b));
    CHECK(!recomp_live_setup_take(&b, a_ina, from_a, sizeof from_a));
    CHECK(recomp_live_setup_agreed(&a, &agreed) && memcmp(&agreed, &setup, sizeof setup) == 0);
    CHECK(recomp_live_setup_agreed(&b, &agreed) && memcmp(&agreed, &setup, sizeof setup) == 0);

    /* Anything malformed, from someone else, or out of the game's tables changes nothing. */
    recomp_live_setup_write(&b, from_b);
    static const struct { uint8_t at, value; } bad[] = {
        {0u, 5u}, {1u, 2u}, {10u, 2u}, {13u, 64u}, {14u, 25u}, {15u, 128u}, {20u, 0xffu}, {22u, 2u},
    };
    recomp_live_setup_begin(&a, a_ina, b_ina, 0u, 12u, &setup);
    const RecompLiveSetupExchange before = a;
    for (size_t i = 0u; i < sizeof bad / sizeof *bad; ++i) {
        uint8_t message[RECOMP_LIVE_SETUP_BYTES];
        memcpy(message, from_b, sizeof message);
        message[bad[i].at] = bad[i].value;
        CHECK(!recomp_live_setup_take(&a, b_ina, message, sizeof message));
    }
    uint8_t zero_nonce[RECOMP_LIVE_SETUP_BYTES];
    memcpy(zero_nonce, from_b, sizeof zero_nonce);
    put32(zero_nonce + 2u, 0u);
    CHECK(!recomp_live_setup_take(&a, b_ina, zero_nonce, sizeof zero_nonce));
    CHECK(!recomp_live_setup_take(&a, b_ina, from_b, sizeof from_b - 1u));
    CHECK(!recomp_live_setup_take(&a, b_ina + 1u, from_b, sizeof from_b));
    CHECK(a.heard == before.heard && !a.done);

    /* Another kind of fight, or both on one side: nothing to agree on. */
    for (unsigned odd = 0u; odd < 3u; ++odd) {
        RecompLiveMatchSetup other = setup;
        if (odd == 0u) other.mode = 8u;
        if (odd == 1u) other.tag = 1u;
        recomp_live_setup_begin(&a, a_ina, b_ina, 0u, 13u, &setup);
        recomp_live_setup_begin(&b, b_ina, a_ina, odd != 2u, 22u, &other);
        recomp_live_setup_write(&a, from_a);
        CHECK(recomp_live_setup_take(&b, a_ina, from_a, sizeof from_a));
        recomp_live_setup_write(&b, from_b);
        CHECK(recomp_live_setup_take(&a, b_ina, from_b, sizeof from_b) && a.done);
        CHECK(!recomp_live_setup_agreed(&a, &agreed));
    }
}

/* Fights that end before an answer, or have no two players to ask. */
static void test_setup_no_agreement(void)
{
    /* No answer: the wait ends, the game's own picks stay, and the abandoned exchange
       is cleared so it cannot answer a later fight with stale picks. */
    opposite_answers = false;
    drop_sends = 0u;
    uint64_t began = clock_ms;
    start_fight(1u, SINGLE_FIGHT, true, false);
    CHECK(clock_ms - began >= 15000u && clock_ms - began < 16000u);
    CHECK(setup_sends > 100u && setup_sends < 320u); /* every 50 ms, not every frame */
    CHECK(get_fight(0x0087ae32u) == 80u);
    const RecompLiveMatchSetup next_fight = {.mode = 5u, .stage = TRUE_STAGE, .picks = {{{5u, 0u}}, {{12u, 81u}}}};
    RecompLiveSetupExchange next_peer;
    uint8_t next_msg[RECOMP_LIVE_SETUP_BYTES];
    recomp_live_setup_begin(&next_peer, setup_ina[0], setup_ina[1], 0u, 900u, &next_fight);
    recomp_live_setup_write(&next_peer, next_msg);
    unsigned sends_before = setup_sends;
    recomp_live_match_setup_receive(setup_ina[0], next_msg, sizeof next_msg);
    CHECK(setup_sends == sends_before);

    /* The room lost the match meanwhile: the game's own code goes on at once, and the
       abandoned exchange is cleared as well. */
    lose_session = true;
    start_fight(1u, SINGLE_FIGHT, true, false);
    CHECK(setup_yields == 1u);
    sends_before = setup_sends;
    recomp_live_match_setup_receive(setup_ina[0], next_msg, sizeof next_msg);
    CHECK(setup_sends == sends_before);
    lose_session = false;
    opposite_answers = true;

    /* Control: after successful agreement, the completed responder stays active to
       re-echo this fight's waiting peer if the final echo was lost, while still
       ignoring a new fight's nonce. */
    set_up_console(0u, SINGLE_FIGHT, false);
    RecompLiveMatchSetup theirs;
    recomp_live_match_setup_read(&theirs);
    recomp_live_setup_begin(&opposite, setup_ina[0], setup_ina[1], 0u, 901u, &theirs);
    set_up_console(1u, SINGLE_FIGHT, true);
    outbox_count = setup_sends = setup_yields = 0u;
    live_on = true;
    session_active = false;
    original_start_fights = 0u;
    recomp_runtime.registers.esp = 0x1c00u;
    recomp_live_fight_lookup(0x000d0cf0u)();
    CHECK(original_start_fights == 1u && !opposite.done);
    outbox_count = 0u; /* drop this side's final echo */
    uint8_t retry[RECOMP_LIVE_SETUP_BYTES];
    recomp_live_setup_write(&opposite, retry);
    sends_before = setup_sends;
    recomp_live_match_setup_receive(setup_ina[0], retry, sizeof retry);
    CHECK(setup_sends == sends_before + 1u && outbox_count == 1u);
    CHECK(!recomp_live_setup_take(&opposite, setup_ina[1], outbox[0], sizeof outbox[0]) && opposite.done);
    sends_before = setup_sends;
    recomp_live_match_setup_receive(setup_ina[0], next_msg, sizeof next_msg);
    CHECK(setup_sends == sends_before);

    /* Survival, a larger Team Battle, a Team Battle's next pair and a spectator ask no one. */
    for (unsigned c = 0u; c < 4u; ++c) {
        set_up_console(0u, c == 3u ? SINGLE_FIGHT : TEAM_FIGHT, false);
        if (c == 0u) put_fight(0x0087cfa0u, 6u);
        if (c == 1u) put_fight(0x0087ad52u, 2u);
        if (c == 2u) *recomp_memory(0x008a3b00u, 1u) = 1u;
        if (c == 3u) set_member(RECORD_A, 0x0009000000000001ull, setup_ina[0], false);
        setup_sends = setup_yields = original_start_fights = 0u;
        recomp_runtime.registers.esp = 0x1c00u;
        recomp_live_fight_lookup(0x000d0cf0u)();
        CHECK(setup_sends == 0u && setup_yields == 0u && original_start_fights == 1u);
    }
    *recomp_memory(0x008a3b00u, 1u) = 0u;
}

int main(void)
{
    test_stop_bit();
    test_player_index();
    test_hash_ranges();
    test_hash_kept_matches_ignored();
    test_window();
    test_session_ends();
    test_lookup();
    test_hidden_draw_skips();
    test_camera_pick_move_camera();
    test_thrown_item_view();
    test_voided_match_result();
    test_should_crouch_after_move();
    test_seed_random();
    test_seed_inputs_and_batch_reset();
    test_lockstep_frame();
    test_lockstep_shape();
    test_request_stop();
    test_stop_lockstep();
    test_fight_pair();
    test_fight_pair_lockstep();
    test_fighters();
    test_round_start();
    test_setup_dirty_history();
    test_setup_messages();
    test_setup_no_agreement();
    if (failures != 0) {
        fprintf(stderr, "live_fight_test: %d failure(s)\n", failures);
        return 1;
    }
    printf("live_fight_test: all checks passed\n");
    return 0;
}
