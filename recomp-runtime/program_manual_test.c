/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "program_manual.h"
#include "d3d_presenter.h"
#include "live_session.h"
#include "live_transport.h"
#include "live_tv.h"
#include "pc_settings.h"
#include "xbox_memory_layout.h"
#include <setjmp.h>
#include <stdarg.h>
#include <stdlib.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
RecompRuntime recomp_runtime;
uint8_t *recomp_fast_ram;
static uint32_t tick, polls;
static uint32_t guest_stack[32];
static uint32_t guest_calls[4], guest_call_count, finished;
static uint8_t scene[8];
static char guest_path[16];
static uint32_t launch_reason; /* at 0x3100: the launch data's first field */
static uint32_t aix_handle; /* 0xa94454: the logo clip's AIX, or 0 */
static uint8_t aix[2];      /* at 0x4000; byte 1 is its state, 1 while preparing */
static jmp_buf stopped;
static int stop_code;
static char stop_id[64];
static float nine_sixteenths = 0.5625f, seen_shape; /* 0x3c2cec */
static float back_buffer_shape = 1.5f, seen_reflection; /* 0x877ea0 */
static uint32_t video_flags;
static float screen_aspect = 16.0f / 9.0f;
static uint8_t bgm_mode, bgm_players, stage_area, bgm_stage_slot, bgm_stage_ids[4];
static uint8_t bgm_side0_human, bgm_side0_char, bgm_side1_char;
static uint8_t bgm_story_char, bgm_opp_index, bgm_online_active;
static uint32_t bgm_frontend_mode, bgm_ret_eax;
static bool stub_christie_enabled;
static unsigned cpu_bgm_calls;
static uint8_t last_cpu_bgm_id, last_cpu_bgm_char;
uint32_t *recomp_memory_u32_checked(uint32_t address)
{
    if (address == XBOX_KERNEL_DATA_BASE + 0x40u) return &tick;
    if (address == 0x00a94454u) return &aix_handle;
    if (address == 0x3100u) return &launch_reason;
    if (address == 0x00df57b4u) return &bgm_frontend_mode;
    if (address >= 0xfc0u && address < 0xfc0u + sizeof guest_stack && address % 4u == 0u)
        return &guest_stack[(address - 0xfc0u) / 4u];
    abort();
}
uint8_t *recomp_memory(uint32_t address, size_t width)
{
    if (address >= 0x3000u && address + width <= 0x3000u + sizeof guest_path)
        return (uint8_t *)&guest_path[address - 0x3000u];
    if (address >= 0x4000u && address + width <= 0x4000u + sizeof aix) return &aix[address - 0x4000u];
    if (address == 0x003c2cecu && width == sizeof nine_sixteenths) return (uint8_t *)(void *)&nine_sixteenths;
    if (address == 0x00877ea0u && width == sizeof back_buffer_shape) return (uint8_t *)(void *)&back_buffer_shape;
    if (address == 0x0087cfa0u && width == 1u) return &bgm_mode;
    if (address == 0x008783a8u && width == 1u) return &bgm_players;
    if (address == 0x008783a9u && width == 1u) return &bgm_stage_slot;
    if (address == 0x0087d570u && width == 1u) return &stage_area;
    if (address >= 0x0087cfa4u && address + width <= 0x0087cfa8u && width == 1u)
        return &bgm_stage_ids[address - 0x0087cfa4u];
    if (address == 0x0087ae30u && width == 1u) return &bgm_side0_human;
    if (address == 0x0087ae31u && width == 1u) return &bgm_side0_char;
    if (address == 0x0087aec5u && width == 1u) return &bgm_side1_char;
    if (address == 0x008a3829u && width == 1u) return &bgm_story_char;
    if (address == 0x008783ecu && width == 1u) return &bgm_opp_index;
    if (address == 0x00f252a4u && width == 1u) return &bgm_online_active;
    if (address < 0x2000u || address + width > 0x2000u + sizeof scene) abort();
    return &scene[address - 0x2000u];
}
void recomp_stop(int fallback_code, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    vsnprintf(stop_id, sizeof stop_id, format, args);
    va_end(args);
    stop_code = fallback_code;
    longjmp(stopped, 1);
}
void recomp_kernel_poll(void) { ++polls; }
uint64_t recomp_xapi_performance_counter(void) { return UINT64_C(123456789000); }
void sub_000C8240(void) {}
void sub_000C89D0(void) { recomp_runtime.registers.eax = bgm_ret_eax; }
void sub_000F8F30(void) {}
void recomp_jukebox_versus_select_bgm(uint8_t bgm_id) { (void)bgm_id; }
void recomp_jukebox_cpu_opponent_select_bgm(uint8_t bgm_id, uint8_t character)
{
    ++cpu_bgm_calls;
    last_cpu_bgm_id = bgm_id;
    last_cpu_bgm_char = character;
}
void recomp_jukebox_music_start(int32_t bgm_id, uint32_t dsb_handle) { (void)bgm_id; (void)dsb_handle; }
bool recomp_christie_enabled(void) { return stub_christie_enabled; }

void recomp_dispatch_indirect_site(uint32_t address, uint32_t saved_esp, const char *member, int line)
{
    (void)saved_esp;
    (void)member;
    (void)line;
    if (guest_call_count == 4u) abort();
    guest_calls[guest_call_count++] = address;
    if (address == 0x000fa3d0u) aix[1] = 2u; /* a yielded frame lets CRI's server start the AIX */
    recomp_runtime.registers.eax = address == 0x000fa170u ? finished : 0u;
}

/* program_manual.c now binds the Live guest API first. This test installs no
   backend, so no Live path runs; this one stands in for the kernel host's pool
   allocator, which the QoS and search scratch would use. */
uint32_t recomp_kernel_allocate_pool(uint32_t size)
{
    (void)size;
    return 0u;
}

RecompFunction recomp_d3d8_lookup_manual(uint32_t address)
{
    (void)address;
    return NULL;
}

RecompFunction recomp_xvoice_lookup_manual(uint32_t address)
{
    (void)address;
    return NULL;
}

RecompFunction recomp_xvoice_doa2u_menu_lookup(uint32_t address)
{
    (void)address;
    return NULL;
}

RecompFunction recomp_d3d8_resource_lookup_manual(uint32_t address)
{
    (void)address;
    return NULL;
}

RecompFunction recomp_d3d8_draw_lookup_manual(uint32_t address)
{
    (void)address;
    return NULL;
}

RecompFunction recomp_d3d8_state_lookup_manual(uint32_t address)
{
    (void)address;
    return NULL;
}

RecompFunction recomp_dsound_api_lookup_manual(uint32_t address)
{
    (void)address;
    return NULL;
}

static RecompFunction stub_live_fight_render_task;
static RecompFunction stub_multi_cloth_render_task;
static RecompFunction stub_multi_cloth_physics_init;
static RecompFunction stub_fighter_props_physics_init;
static bool stub_skip_hidden_draw;
static int dummy_live_fight_calls, dummy_multi_cloth_calls;
static int dummy_multi_cloth_phys_calls, dummy_fighter_props_phys_calls;
static void dummy_live_fight_render_task(void) { ++dummy_live_fight_calls; }
static void dummy_multi_cloth_render_task(void) { ++dummy_multi_cloth_calls; }
static void dummy_multi_cloth_physics_init(void) { ++dummy_multi_cloth_phys_calls; }
static void dummy_fighter_props_physics_init(void) { ++dummy_fighter_props_phys_calls; }

static bool stub_accessory_item;
static RecompFunction accessory_item_body, view_test_body;
static void dummy_live_accessory_item(void) {}
static void dummy_decomp_accessory_item(void) {}

RecompFunction recomp_live_fight_lookup(uint32_t address)
{
    if (stub_accessory_item && (address == 0x00053680u || address == 0x00286790u)) return dummy_live_accessory_item;
    return address == 0x0005a740u ? stub_live_fight_render_task : NULL;
}

void recomp_live_set_accessory_item_body(RecompFunction body) { accessory_item_body = body; }
void recomp_live_set_view_test_body(RecompFunction body) { view_test_body = body; }

RecompFunction recomp_live_tv_lookup(uint32_t address)
{
    (void)address;
    return NULL;
}

RecompFunction recomp_live_tv_ui_lookup(uint32_t address)
{
    (void)address;
    return NULL;
}

/* live_xapi.c's transport, rollback and TV seams, with no transport, session or
   TV module linked: nothing to route, measure or spectate. */
RecompFunction recomp_live_transport_lookup(uint32_t address)
{
    (void)address;
    return NULL;
}

void recomp_live_transport_forget(uint32_t virtual_ina) { (void)virtual_ina; }

bool recomp_live_transport_qos_start(unsigned slot, const uint32_t *virtual_inas, uint32_t count)
{
    (void)slot;
    (void)virtual_inas;
    (void)count;
    return false;
}

uint32_t recomp_live_transport_qos_results(unsigned slot, RecompLiveQosEntry *out, uint32_t capacity, bool *done)
{
    (void)slot;
    (void)out;
    (void)capacity;
    if (done != NULL) *done = true;
    return 0u;
}

void recomp_live_transport_qos_stop(unsigned slot) { (void)slot; }
bool recomp_live_rollback_active(void) { return false; }
bool recomp_live_rollback_hidden(void) { return false; }
bool recomp_live_skip_hidden_draw(void) { return stub_skip_hidden_draw; }
uint32_t recomp_live_rollback_frame(void) { return 0u; }
void recomp_live_tv_set_now_ms(uint64_t now_ms) { (void)now_ms; }
void recomp_live_tv_tick(uint64_t now_ms) { (void)now_ms; }
void recomp_live_tv_reset(void) {}
void recomp_live_tv_on_logoff(void) {}
bool recomp_live_tv_spectating(void) { return false; }

RecompFunction recomp_game_decomp_lookup_manual(uint32_t address)
{
    return stub_accessory_item && (address == 0x00053680u || address == 0x00286790u)
        ? dummy_decomp_accessory_item : NULL;
}

RecompFunction recomp_fiber_lookup_manual(uint32_t address)
{
    (void)address;
    return NULL;
}

RecompFunction recomp_tag_stage_lookup_manual(uint32_t address)
{
    (void)address;
    return NULL;
}

RecompFunction recomp_stage_select_lookup_manual(uint32_t address)
{
    (void)address;
    return NULL;
}

RecompFunction recomp_input_lookup_manual(uint32_t address)
{
    (void)address;
    return NULL;
}

RecompFunction recomp_mwply_lookup_manual(uint32_t address)
{
    (void)address;
    return NULL;
}

RecompFunction recomp_free_camera_lookup_manual(uint32_t address)
{
    (void)address;
    return NULL;
}
void recomp_free_camera_apply_near_plane(void) {}
RecompFunction recomp_select_memory_lookup_manual(uint32_t address)
{
    (void)address;
    return NULL;
}
RecompFunction recomp_language_settings_lookup_manual(uint32_t address)
{
    (void)address;
    return NULL;
}
static bool stub_extra_try_read_handles;
static unsigned stub_extra_read_calls, stub_extra_unlocked_calls;
static unsigned stub_christie_read_calls, stub_christie_unlocked_calls;
static bool stub_chain_hooks;
static void dummy_extra_start_read(void) { ++stub_extra_read_calls; }
static void dummy_extra_unlocked(void) { ++stub_extra_unlocked_calls; }
static void dummy_christie_start_read(void) { ++stub_christie_read_calls; }
static void dummy_christie_unlocked(void) { ++stub_christie_unlocked_calls; }

void recomp_extra_costumes_start_read_with_fallback(RecompFunction fallback)
{
    ++stub_extra_read_calls;
    if (!stub_extra_try_read_handles && fallback != NULL) fallback();
}
void recomp_extra_costumes_unlocked_groups_with_base(RecompFunction base)
{
    if (base != NULL) base();
    ++stub_extra_unlocked_calls;
}
RecompFunction recomp_extra_costumes_lookup_manual(uint32_t address)
{
    if (!stub_chain_hooks) return NULL;
    if (address == 0x000d6f60u) return dummy_extra_start_read;
    if (address == 0x0011e410u || address == 0x0011ed40u) return dummy_extra_unlocked;
    return NULL;
}
RecompFunction recomp_big_xpr_lookup_manual(uint32_t address)
{
    (void)address;
    return NULL;
}
RecompFunction recomp_multi_cloth_lookup_manual(uint32_t address)
{
    if (address == 0x000587f0u) return stub_multi_cloth_physics_init;
    if (address == 0x0005a740u) return stub_multi_cloth_render_task;
    return NULL;
}
void recomp_multi_cloth_physics_init_with_base(RecompFunction base)
{
    if (base != NULL) base();
    if (stub_multi_cloth_physics_init != NULL) stub_multi_cloth_physics_init();
}
void recomp_multi_cloth_render_task_with_base(RecompFunction base)
{
    if (base != NULL) base();
    if (stub_multi_cloth_render_task != NULL) stub_multi_cloth_render_task();
}
RecompFunction recomp_fighter_props_lookup_manual(uint32_t address)
{
    return address == 0x000587f0u ? stub_fighter_props_physics_init : NULL;
}
RecompFunction recomp_cpu_costume_lookup_manual(uint32_t address)
{
    (void)address;
    return NULL;
}
RecompFunction recomp_combo_hud_lookup_manual(uint32_t address)
{
    (void)address;
    return NULL;
}
RecompFunction recomp_game_hud_text_lookup_manual(uint32_t address)
{
    (void)address;
    return NULL;
}
RecompFunction recomp_hold_feedback_lookup_manual(uint32_t address)
{
    (void)address;
    return NULL;
}
RecompFunction recomp_hit_voice_lookup_manual(uint32_t address)
{
    (void)address;
    return NULL;
}
RecompFunction recomp_ko_replay_lookup_manual(uint32_t address)
{
    (void)address;
    return NULL;
}
RecompFunction recomp_spectator_stage_lookup_manual(uint32_t address)
{
    (void)address;
    return NULL;
}
RecompFunction recomp_unlock_profile_lookup_manual(uint32_t address)
{
    (void)address;
    return NULL;
}
RecompFunction recomp_pc_settings_lookup_manual(uint32_t address)
{
    (void)address;
    return NULL;
}
RecompFunction recomp_menu_quit_lookup_manual(uint32_t address)
{
    (void)address;
    return NULL;
}
RecompFunction recomp_menu_categories_lookup_manual(uint32_t address)
{
    (void)address;
    return NULL;
}
RecompFunction recomp_fight_menu_lookup_manual(uint32_t address)
{
    (void)address;
    return NULL;
}
RecompFunction recomp_story_roster_lookup_manual(uint32_t address)
{
    (void)address;
    return NULL;
}
RecompFunction recomp_vs_cpu_lookup_manual(uint32_t address)
{
    (void)address;
    return NULL;
}
RecompFunction recomp_christie_lookup_manual(uint32_t address)
{
    if (!stub_chain_hooks) return NULL;
    if (address == 0x000d6f60u) return dummy_christie_start_read;
    if (address == 0x0011e410u || address == 0x0011ed40u) return dummy_christie_unlocked;
    return NULL;
}
RecompFunction recomp_sparring_dummy_lookup_manual(uint32_t address)
{
    (void)address;
    return NULL;
}
RecompFunction recomp_runner_assets_lookup_manual(uint32_t address)
{
    (void)address;
    return NULL;
}

uint32_t recomp_kernel_video_flags(void) { return video_flags; }
float recomp_kernel_widescreen_aspect(void) { return screen_aspect; }
void sub_00034280(void) {}
void sub_000216E0(void) {}
static bool frame_clock;
static unsigned file_reads, blocks_left, stream_ticks;
bool recomp_xapi_frame_clock_enabled(void) { return frame_clock; }
unsigned recomp_kernel_file_reads(void) { return file_reads; }
void sub_002FD990(void)
{
    ++stream_ticks;
    if (blocks_left != 0u) --blocks_left, ++file_reads;
    recomp_runtime.registers.eax = 0u;
    recomp_runtime.registers.esp += 4u;
}
static unsigned guest_talk_calls;
static uint64_t asked_xuid;
static bool host_answers;
void sub_002A6BD0(void) { ++guest_talk_calls; }
bool recomp_live_voice_talking(uint64_t xuid, uint32_t *talking)
{
    asked_xuid = xuid;
    if (host_answers) *talking = 1u;
    return host_answers;
}
static uint32_t session_players, local_index, game_icon, session_lookups;
static bool mic_muted, voice_off;
void sub_00293B10(void) { recomp_runtime.registers.eax = session_players; }
void sub_00293C30(void)
{
    ++session_lookups;
    recomp_runtime.registers.eax = *recomp_memory_u32(recomp_runtime.registers.esp + 4u) == local_index ? 0u : 0x5000u;
}
void sub_002A8760(void)
{
    recomp_runtime.registers.esp += 4u;
    recomp_runtime.registers.eax = game_icon;
}
bool recomp_voice_capture_muted(void) { return mic_muted; }
bool recomp_voice_output_off(void) { return voice_off; }
void sub_00034E10(void) { seen_shape = nine_sixteenths; }
void sub_00036490(void) { seen_shape = nine_sixteenths; }
void sub_0026C2E0(void) { seen_reflection = back_buffer_shape; }
void sub_00279D60(void) { seen_reflection = back_buffer_shape; }
void sub_0027A070(void) { seen_reflection = back_buffer_shape; }
void sub_0027A430(void) { seen_reflection = back_buffer_shape; }
void sub_00280460(void) { seen_reflection = back_buffer_shape; }
void recomp_fighter_ground_shadow(void) {}
bool game_render_draw_offscreen;
static bool shadow_map_active, fighter_drawn_whole;
bool recomp_d3d_presenter_shadow_active(void) { return shadow_map_active; }
uint8_t recomp_d3d8_drawing_fighter;
uint16_t recomp_d3d8_stage_area;
static uint8_t seen_fighter;
void sub_0005B490(void)
{
    fighter_drawn_whole = game_render_draw_offscreen;
    seen_fighter = recomp_d3d8_drawing_fighter;
}
void sub_00288A00(void) { seen_fighter = recomp_d3d8_drawing_fighter; }

/* Fighters are drawn whole only while a shadow map is up. Their draws, and the
   first queue flush after them, are marked as fighter draws. */
static int test_fighter_draw(void)
{
    const RecompFunction flush = recomp_lookup_manual(0x00288a00u);
    for (int i = 0; i < 2; ++i) {
        shadow_map_active = i != 0;
        recomp_lookup_manual(0x0005b490u)();
        if (fighter_drawn_whole != shadow_map_active || game_render_draw_offscreen ||
            seen_fighter != RECOMP_D3D_FIGHTER_DRAW || recomp_d3d8_drawing_fighter != 0u) return 0;
        flush();
        if (seen_fighter != RECOMP_D3D_FIGHTER_QUEUE || recomp_d3d8_drawing_fighter != 0u) return 0;
        flush();
        if (seen_fighter != 0u) return 0;
    }
    bgm_stage_slot = 1u;
    stage_area = 3u;
    recomp_lookup_manual(0x0005b490u)();
    bgm_stage_slot = stage_area = 0u;
    if (recomp_d3d8_stage_area != 0x103u) return 0;
    flush();
    return 1;
}

/* The culling views see the screen's shape during the call; the shared values come back after. */
static int test_culling_shape(void)
{
    const struct { uint32_t flags; float aspect, seen, reflection; } cases[] = {
        {0x004e0000u, 32.0f / 9.0f, 0.5625f, 1.5f},     /* 4:3 mode reads 3/4 elsewhere */
        {0x004f0000u, 16.0f / 9.0f, 0.5625f, 16.0f / 9.0f},
        {0x004f0000u, 32.0f / 9.0f, 9.0f / 32.0f, 32.0f / 9.0f},
    };
    const uint32_t wrapped[] = {0x00034e10u, 0x00036490u};
    const uint32_t mirrors[] = {0x0026c2e0u, 0x00279d60u, 0x0027a070u, 0x0027a430u, 0x00280460u};
    for (unsigned i = 0u; i < sizeof cases / sizeof cases[0]; ++i) {
        video_flags = cases[i].flags;
        screen_aspect = cases[i].aspect;
        for (unsigned j = 0u; j < 2u; ++j) {
            seen_shape = 0.0f;
            recomp_lookup_manual(wrapped[j])();
            if (fabsf(seen_shape - cases[i].seen) > 1e-7f || nine_sixteenths != 0.5625f) return 0;
        }
        for (unsigned j = 0u; j < sizeof mirrors / sizeof mirrors[0]; ++j) {
            seen_reflection = 0.0f;
            recomp_lookup_manual(mirrors[j])();
            if (seen_reflection != cases[i].reflection || back_buffer_shape != 1.5f) return 0;
        }
    }
    video_flags = 0u;
    screen_aspect = 16.0f / 9.0f;
    return 1;
}

/* voice_is_talking: the game answers unless the host speaks for an Opus peer. */
static int test_voice_is_talking(void)
{
    RecompFunction function = recomp_lookup_manual(0x002a6bd0u);
    if (function == NULL) return 0;
    *recomp_memory_u32(0x1004u) = 0x89abcdefu;
    *recomp_memory_u32(0x1008u) = 0x01234567u;
    recomp_runtime.registers.esp = 0x1000u;
    recomp_runtime.registers.eax = 7u;
    host_answers = false;
    function();
    if (guest_talk_calls != 1u || asked_xuid != UINT64_C(0x0123456789abcdef) ||
        recomp_runtime.registers.esp != 0x1000u || recomp_runtime.registers.eax != 7u)
        return 0;
    host_answers = true;
    function();
    return guest_talk_calls == 1u && recomp_runtime.registers.esp == 0x1004u && recomp_runtime.registers.eax == 1u;
}

static uint32_t lobby_icon(RecompFunction function, uint32_t index, uint32_t icon, bool muted)
{
    *recomp_memory_u32(0x1004u) = index;
    recomp_runtime.registers.esp = 0x1000u;
    game_icon = icon;
    mic_muted = muted;
    function();
    return recomp_runtime.registers.esp == 0x1004u ? recomp_runtime.registers.eax : 0xdeadu;
}

/* lobby_voice_icon: only the local row's headset turns muted, only while muted or VOICE OUTPUT is OFF. */
static int test_lobby_voice_icon(void)
{
    RecompFunction function = recomp_lookup_manual(0x002a8760u);
    if (function == NULL) return 0;
    session_players = 2u;
    local_index = 1u;
    if (lobby_icon(function, 1u, 0x80002u, true) != 0x80003u || lobby_icon(function, 1u, 0x80000u, true) != 0x80003u)
        return 0;
    if (lobby_icon(function, 1u, 0x80001u, false) != 0x80001u) return 0;
    voice_off = true;
    const uint32_t off_icon = lobby_icon(function, 1u, 0x80001u, false);
    voice_off = false;
    if (off_icon != 0x80003u) return 0;
    if (lobby_icon(function, 0u, 0x80002u, true) != 0x80002u) return 0;   /* a remote player */
    if (lobby_icon(function, 1u, 0xffffffffu, true) != 0xffffffffu) return 0; /* no icon stays none */
    session_lookups = 0u;
    return lobby_icon(function, 2u, 0xffffffffu, true) == 0xffffffffu && session_lookups == 0u;
}

/* The XHV codec's CPUID probes: the CPU check passes and SSE kernels stay off. */
static int test_voice_codec_cpu_probes(void)
{
    const uint32_t probes[] = {0x002d6250u, 0x002d3030u};
    for (unsigned i = 0u; i < 2u; ++i) {
        RecompFunction function = recomp_lookup_manual(probes[i]);
        if (function == NULL) return 0;
        recomp_runtime.registers.esp = 0x1000u;
        recomp_runtime.registers.eax = 0xffffffffu;
        function();
        if (recomp_runtime.registers.esp != 0x1004u || recomp_runtime.registers.eax != 0u) return 0;
    }
    return 1;
}

static int test_fmod(void)
{
    RecompFunction function = recomp_lookup_manual(0x00336dfeu);
    if (function == NULL) return 0;
    const double cases[][3] = {
        {5.5, 2.0, 1.5}, {-5.5, 2.0, -1.5}, {5.5, -2.0, 1.5},
        {0.0, 2.0, 0.0}, {-0.0, 2.0, -0.0}, {4.0, 2.0, 0.0},
        {5.0, INFINITY, 5.0}, {INFINITY, 2.0, NAN}, {1.0, 0.0, NAN},
        {NAN, 2.0, NAN}, {2.0, NAN, NAN}, {0x1p100, 3.0, 1.0},
        {0x1p-1074, 1.0, 0x1p-1074}
    };
    for (unsigned top = 0u; top < 8u; ++top) {
        for (unsigned i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
            recomp_runtime.registers = (RecompRegisters){1u, 2u, 3u, 4u, 5u, 6u, 7u, 0x1000u};
            RecompRegisters expected = recomp_runtime.registers;
            expected.esp += 4u;
            recomp_runtime.fpu_top = top;
            recomp_runtime.fpu_control_word = 0x027fu;
            for (unsigned j = 0u; j < 8u; ++j) recomp_runtime.fpu_stack[j] = 100.0 + j;
            recomp_runtime.fpu_stack[top] = cases[i][1];
            recomp_runtime.fpu_stack[(top + 1u) & 7u] = cases[i][0];
            function();
            const unsigned result_top = (top + 1u) & 7u;
            const double result = recomp_runtime.fpu_stack[result_top];
            const double want = cases[i][2];
            if (memcmp(&expected, &recomp_runtime.registers, sizeof(expected)) != 0 ||
                recomp_runtime.fpu_top != result_top || recomp_runtime.fpu_control_word != 0x027fu ||
                (isnan(want) ? !isnan(result) : result != want || !!signbit(result) != !!signbit(want))) return 0;
            for (unsigned j = 0u; j < 8u; ++j) {
                if (j != top && j != result_top && recomp_runtime.fpu_stack[j] != 100.0 + j) return 0;
            }
        }
    }
    return 1;
}

static int test_startup_legal_skip(void)
{
    RecompFunction function = recomp_lookup_manual(0x000d92c0u);
    if (function == NULL) {
        fprintf(stderr, "FAIL startup legal skip is not bound\n");
        return 0;
    }
    for (unsigned boot = 0u; boot < 2u; ++boot) {
        uint32_t expected_stack[32];
        memset(guest_stack, 0xa5, sizeof guest_stack);
        memcpy(expected_stack, guest_stack, sizeof expected_stack);
        recomp_runtime.registers = (RecompRegisters){1u, 2u, 3u, 4u, 5u, 6u, 7u, 0x1000u};
        RecompRegisters expected = recomp_runtime.registers;
        expected.esp += 4u;
        function();
        if (memcmp(&expected, &recomp_runtime.registers, sizeof expected) != 0 ||
            memcmp(expected_stack, guest_stack, sizeof guest_stack) != 0) return 0;
    }
    return recomp_lookup_manual(0x000951b0u) == NULL &&
        recomp_lookup_manual(0x00092e30u) == NULL &&
        recomp_lookup_manual(0x000f9e10u) == NULL &&
        recomp_lookup_manual(0x000fa170u) == NULL && recomp_lookup_manual(0x000f9a10u) == NULL;
}

static int test_startup_logo_skip(void)
{
    RecompFunction function = recomp_lookup_manual(0x000d9300u);
    if (function == NULL) return 0;
    aix_handle = 0u;
    guest_call_count = 0u;
    recomp_runtime.registers.esp = 0x1000u;
    function();
    if (!(guest_call_count == 2u && guest_calls[0] == 0x000f9e10u &&
            guest_calls[1] == 0x000f9a10u && recomp_runtime.registers.esp == 0x1004u)) return 0;
    /* With 5.1 the clip's AIX must leave its preparing state before the close. */
    aix_handle = 0x4000u;
    aix[1] = 1u;
    guest_call_count = 0u;
    recomp_runtime.registers.esp = 0x1000u;
    function();
    return guest_call_count == 3u && guest_calls[0] == 0x000f9e10u && guest_calls[1] == 0x000fa3d0u &&
        guest_calls[2] == 0x000f9a10u && recomp_runtime.registers.esp == 0x1004u;
}

/* Boot's first movie-scene tick ends the opening at once; later ticks wait for the movie. */
static int test_boot_opening_skip(void)
{
    RecompFunction function = recomp_lookup_manual(0x00069180u);
    if (function == NULL) return 0;
    const uint32_t expected_done[] = {1u, 0u, 1u}, polled[] = {0u, 1u, 1u};
    for (unsigned i = 0u; i < 3u; ++i) {
        memset(scene, 0, sizeof scene);
        guest_call_count = 0u;
        finished = i == 2u;
        recomp_runtime.registers.esp = 0x1000u;
        recomp_runtime.registers.eax = 0x77u;
        *recomp_memory_u32(0x1004u) = 0x2000u;
        function();
        if (scene[2] != expected_done[i] || guest_call_count != polled[i] ||
            (polled[i] && guest_calls[0] != 0x000fa170u) ||
            recomp_runtime.registers.eax != (expected_done[i] ? 0x2000u : 0u) ||
            recomp_runtime.registers.esp != 0x1004u) {
            fprintf(stderr, "FAIL movie scene tick %u\n", i);
            return 0;
        }
    }
    return 1;
}

/* Only the game's own relaunch asks the launcher for a fresh runner; a chosen
   Dashboard ends the game normally and an error Dashboard still fails. */
static int test_launch_new_image(void)
{
    RecompFunction function = recomp_lookup_manual(0x002bab9du);
    if (function == NULL) return 0;
    const struct { const char *path; uint32_t reason; int code; const char *id; } cases[] = {
        {"D:\\DOA2.xbe", 0u, 4, "xapi:relaunch-title"},
        {"D:\\doa1.xbe", 0u, 2, "xapi:launch-new-image:d:\\doa1.xbe"},
        {NULL, 7u, 0, "xapi:dashboard"},
        {NULL, 1u, 2, "xapi:launch-new-image:dashboard"},
        {NULL, UINT32_MAX, 0, "xapi:dashboard"}, /* no launch data */
    };
    for (unsigned i = 0u; i < sizeof cases / sizeof cases[0]; ++i) {
        memset(guest_path, 0, sizeof guest_path);
        if (cases[i].path != NULL) strcpy(guest_path, cases[i].path);
        recomp_runtime.registers.esp = 0x1000u;
        *recomp_memory_u32(0x1004u) = cases[i].path != NULL ? 0x3000u : 0u;
        *recomp_memory_u32(0x1008u) = cases[i].reason == UINT32_MAX ? 0u : 0x3100u;
        *recomp_memory_u32(0x3100u) = cases[i].reason;
        if (setjmp(stopped) == 0) {
            function();
            return 0;
        }
        if (stop_code != cases[i].code || strcmp(stop_id, cases[i].id) != 0) {
            fprintf(stderr, "FAIL launch %u: %d %s\n", i, stop_code, stop_id);
            return 0;
        }
    }
    return 1;
}

static int test_observe_battle_bgm_select(void)
{
    RecompFunction fn = recomp_lookup_manual(0x000c89d0u);
    if (fn == NULL) return 0;
    int ok = 1;

    /* 1P (side 0 human) vs CPU Christie (side 1) in Time Attack on a normal stage. */
    stub_christie_enabled = true;
    bgm_mode = 4u;
    bgm_players = 0u;
    bgm_stage_slot = 0u;
    bgm_stage_ids[0] = 9u;
    bgm_side0_human = 1u;
    bgm_side0_char = 5u;
    bgm_side1_char = 0x14u;
    bgm_story_char = 0u;
    bgm_opp_index = 0u;
    bgm_frontend_mode = 1u;
    bgm_online_active = 0u;
    bgm_ret_eax = 5u;
    cpu_bgm_calls = 0u;
    fn();
    ok &= recomp_runtime.registers.eax == 5u && cpu_bgm_calls == 1u &&
        last_cpu_bgm_id == 5u && last_cpu_bgm_char == 0x14u;

    /* 1P on side 1 (side0_human == 0) reads CPU from side 0. */
    bgm_side0_human = 0u;
    bgm_side0_char = 0x14u;
    bgm_side1_char = 5u;
    bgm_ret_eax = 3u;
    fn();
    ok &= recomp_runtime.registers.eax == 3u && last_cpu_bgm_id == 3u && last_cpu_bgm_char == 0x14u;

    /* Christie disabled: reports no opponent override. */
    stub_christie_enabled = false;
    fn();
    ok &= last_cpu_bgm_char == 0xffu;
    stub_christie_enabled = true;

    /* Other CPU opponents (e.g. Hitomi 0x15) pass their own ID. */
    bgm_side0_human = 1u;
    bgm_side1_char = 0x15u;
    bgm_ret_eax = 14u;
    fn();
    ok &= last_cpu_bgm_id == 14u && last_cpu_bgm_char == 0x15u;

    /* Fixed-music stages (The L's Castle 0x28, The Burai Zenin 0x29/0x2a) suppress override. */
    bgm_side1_char = 0x14u;
    bgm_stage_ids[0] = 0x28u;
    bgm_ret_eax = 0x2du;
    fn();
    ok &= last_cpu_bgm_char == 0xffu;
    bgm_stage_ids[0] = 0x29u;
    bgm_ret_eax = 0x2cu;
    fn();
    ok &= last_cpu_bgm_char == 0xffu;
    bgm_stage_ids[0] = 0x2au;
    fn();
    ok &= last_cpu_bgm_char == 0xffu;
    bgm_stage_ids[0] = 0x33u; /* The Ray House still selects CPU opponent theme */
    bgm_ret_eax = 5u;
    fn();
    ok &= last_cpu_bgm_char == 0x14u;

    /* Sparring/Training (9, 10), Demo (1, 0xb, 0xc), 2P/Watch (players != 0), Online suppress override. */
    bgm_stage_ids[0] = 9u;
    const uint8_t non_cpu_modes[] = {1u, 9u, 10u, 0xbu, 0xcu};
    for (size_t i = 0u; i < sizeof non_cpu_modes / sizeof non_cpu_modes[0]; ++i) {
        bgm_mode = non_cpu_modes[i];
        fn();
        ok &= last_cpu_bgm_char == 0xffu;
    }
    bgm_mode = 4u;
    bgm_players = 1u;
    fn();
    ok &= last_cpu_bgm_char == 0xffu;
    bgm_players = 0u;
    bgm_frontend_mode = 0x12u;
    bgm_online_active = 1u;
    fn();
    ok &= last_cpu_bgm_char == 0xffu;
    bgm_frontend_mode = 1u;
    bgm_online_active = 0u;

    /* Story mode (3): normal random bout uses CPU opponent; Ryu bout 2 and Jann Lee bout 3 use player theme. */
    bgm_mode = 3u;
    bgm_story_char = 5u;
    bgm_opp_index = 2u;
    fn();
    ok &= last_cpu_bgm_char == 0x14u;
    bgm_story_char = 4u;
    bgm_opp_index = 2u;
    fn();
    ok &= last_cpu_bgm_char == 0xffu;
    bgm_story_char = 2u;
    bgm_opp_index = 3u;
    fn();
    ok &= last_cpu_bgm_char == 0xffu;

    stub_christie_enabled = false;
    return ok;
}

static int test_fighter_render_task_multi_cloth(void)
{
    int ok = 1;
    stub_live_fight_render_task = dummy_live_fight_render_task;
    stub_multi_cloth_render_task = dummy_multi_cloth_render_task;
    stub_skip_hidden_draw = false;
    /* One cache-stable dispatcher must be returned regardless of online/hidden state. */
    RecompFunction fn_offline = recomp_lookup_manual(0x0005a740u);
    stub_skip_hidden_draw = true;
    RecompFunction fn_hidden = recomp_lookup_manual(0x0005a740u);
    stub_skip_hidden_draw = false;
    stub_multi_cloth_render_task = NULL;
    RecompFunction fn_online = recomp_lookup_manual(0x0005a740u);
    ok &= fn_offline != NULL && fn_offline == fn_hidden && fn_offline == fn_online;

    /* Calling the single cached function chains live_fight and multi_cloth on both visible and hidden frames. */
    dummy_live_fight_calls = dummy_multi_cloth_calls = 0;
    stub_multi_cloth_render_task = dummy_multi_cloth_render_task;
    stub_skip_hidden_draw = false;
    fn_offline();
    ok &= dummy_multi_cloth_calls == 1 && dummy_live_fight_calls == 1;

    stub_skip_hidden_draw = true;
    fn_offline();
    ok &= dummy_multi_cloth_calls == 2 && dummy_live_fight_calls == 2;

    stub_skip_hidden_draw = false;
    stub_multi_cloth_render_task = NULL;
    fn_offline();
    ok &= dummy_multi_cloth_calls == 2 && dummy_live_fight_calls == 3;

    stub_live_fight_render_task = NULL;

    /* The item hook goes in front of the decompiled body, not in its place. */
    stub_accessory_item = true;
    ok &= recomp_lookup_manual(0x00053680u) == dummy_live_accessory_item &&
        accessory_item_body == dummy_decomp_accessory_item;
    ok &= recomp_lookup_manual(0x00286790u) == dummy_live_accessory_item &&
        view_test_body == dummy_decomp_accessory_item;
    stub_accessory_item = false;

    /* 0x587f0 chains fighter_props (base) into multi_cloth when both hook it. */
    stub_multi_cloth_physics_init = dummy_multi_cloth_physics_init;
    stub_fighter_props_physics_init = dummy_fighter_props_physics_init;
    dummy_multi_cloth_phys_calls = dummy_fighter_props_phys_calls = 0;
    RecompFunction phys_fn = recomp_lookup_manual(0x000587f0u);
    ok &= phys_fn != NULL && phys_fn != dummy_multi_cloth_physics_init &&
        phys_fn != dummy_fighter_props_physics_init;
    phys_fn();
    ok &= dummy_fighter_props_phys_calls == 1 && dummy_multi_cloth_phys_calls == 1;
    stub_multi_cloth_physics_init = NULL;
    stub_fighter_props_physics_init = NULL;
    return ok;
}

static int test_extra_costumes_christie_chaining(void)
{
    int ok = 1;
    stub_chain_hooks = true;
    stub_extra_read_calls = stub_extra_unlocked_calls = 0u;
    stub_christie_read_calls = stub_christie_unlocked_calls = 0u;

    /* 0xd6f60: extra_costumes tries first, then falls through to christie. */
    RecompFunction read_fn = recomp_lookup_manual(0x000d6f60u);
    ok &= read_fn != NULL && read_fn != dummy_extra_start_read && read_fn != dummy_christie_start_read;
    stub_extra_try_read_handles = true;
    read_fn();
    ok &= stub_extra_read_calls == 1u && stub_christie_read_calls == 0u;
    stub_extra_try_read_handles = false;
    read_fn();
    ok &= stub_extra_read_calls == 2u && stub_christie_read_calls == 1u;

    /* 0x11e410 / 0x11ed40: chains christie (base count) into extra_costumes. */
    RecompFunction unlocked_fn = recomp_lookup_manual(0x0011e410u);
    RecompFunction unlocked_tail = recomp_lookup_manual(0x0011ed40u);
    ok &= unlocked_fn != NULL && unlocked_fn == unlocked_tail;
    recomp_runtime.registers.esp = 0x1000u;
    guest_stack[(0x1004u - 0xfc0u) / 4u] = 20u;
    unlocked_fn();
    ok &= stub_christie_unlocked_calls == 1u && stub_extra_unlocked_calls == 1u;
    guest_stack[(0x1004u - 0xfc0u) / 4u] = 5u;
    unlocked_tail();
    ok &= stub_christie_unlocked_calls == 2u && stub_extra_unlocked_calls == 2u;

    stub_chain_hooks = false;
    return ok;
}

/* One vblank drains a file offline, one block on the frame clock, and a file
   that never ends still hands the thread back. */
static int test_stream_middleware_tick(void)
{
    const struct { bool clock; unsigned blocks, ticks, left; } cases[] = {
        {false, 0u, 1u, 0u}, {false, 5u, 6u, 0u}, {true, 5u, 1u, 4u}, {false, 100u, 32u, 68u},
    };
    RecompFunction tick = recomp_lookup_manual(0x002fd990u);
    if (tick == NULL) return 0;
    for (unsigned i = 0u; i < sizeof cases / sizeof cases[0]; ++i) {
        frame_clock = cases[i].clock;
        blocks_left = cases[i].blocks;
        stream_ticks = 0u;
        recomp_runtime.registers.esp = 0x1000u;
        tick();
        if (stream_ticks != cases[i].ticks || blocks_left != cases[i].left ||
            recomp_runtime.registers.esp != 0x1004u) {
            fprintf(stderr, "FAIL stream tick %u: %u ticks, %u left\n", i, stream_ticks, blocks_left);
            return 0;
        }
    }
    frame_clock = false;
    return 1;
}

int main(void)
{
    /* The movie skips are opt-in. */
    if (recomp_lookup_manual(0x000d9300u) != NULL || recomp_lookup_manual(0x00069180u) != NULL) return 1;
    recomp_skip_intro = true;
    if (!test_fmod() || !test_startup_legal_skip() || !test_startup_logo_skip() ||
        !test_boot_opening_skip() || !test_launch_new_image() || !test_culling_shape() || !test_fighter_draw() ||
        !test_voice_is_talking() || !test_lobby_voice_icon() || !test_voice_codec_cpu_probes() ||
        !test_observe_battle_bgm_select() || !test_fighter_render_task_multi_cloth() ||
        !test_extra_costumes_christie_chaining() || !test_stream_middleware_tick() ||
        recomp_lookup_manual(0x000632e0u) != recomp_fighter_ground_shadow) return 1;
    RecompFunction init_segment = recomp_lookup_manual(0x002bd531u);
    if (init_segment == NULL) return 1;
    recomp_runtime.registers.esp = 0x1000u;
    recomp_runtime.registers.eax = 0x12345678u;
    init_segment();
    if (recomp_runtime.registers.esp != 0x1004u || recomp_runtime.registers.eax != 0x12345678u) return 1;
    RecompFunction get_tick = recomp_lookup_manual(0x002b8a24u);
    if (!get_tick) return 1;
    get_tick();
    if (recomp_runtime.registers.esp != 0x1008u ||
        recomp_runtime.registers.eax != 123456u || tick != 123456u || polls != 1u) return 1;
    RecompFunction xnet = recomp_lookup_manual(0x00381331u);
    if (!xnet) return 1;
    xnet();
    return recomp_runtime.registers.esp != 0x1010u ||
        recomp_runtime.registers.eax != 10091u || tick != 123456u || polls != 1u ||
        recomp_lookup_manual(0u) != NULL ||
        recomp_lookup_manual(1u) != NULL ||
        recomp_lookup_manual(UINT32_MAX) != NULL;
}
