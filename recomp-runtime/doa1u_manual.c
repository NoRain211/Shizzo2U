/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "program_manual.h"
#include "d3d8_adapter.h"
#include "d3d8_state_adapter.h"
#include "d3d8_resource_adapter.h"
#include "d3d8_draw_adapter.h"
#include "dsound_api_adapter.h"
#include "fiber_adapter.h"
#include "hit_voice.h"
#include "input_adapter.h"
#include "jukebox.h"
#include "kernel_abi.h"
#include "live_costumes.h"
#include "live_fight.h"
#include "live_session.h"
#include "live_tv.h"
#include "live_voice.h"
#include "live_xapi.h"
#include "mwply_adapter.h"
#include "stop_report.h"
#include "xapi_time_adapter.h"
#include "xbox_memory_layout.h"
#include "xvoice_adapter.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

/* DOA1U does not link DOA2U-only scene freeze, hit voice, custom stage, jukebox, or live TV modules. */
bool recomp_scene_freeze_overlay_hidden(void) { return false; }
void recomp_hit_voice_set_rollback_frame(uint32_t frame, bool replaying) { (void)frame; (void)replaying; }
void custom_stage_sounds_set_rollback_frame(uint32_t frame) { (void)frame; }
void recomp_jukebox_set_rollback_replaying(bool replaying) { (void)replaying; }
void recomp_live_costumes_tick(uint64_t now_ms) { (void)now_ms; }
void recomp_live_tv_on_logoff(void) {}
void recomp_live_tv_reset(void) {}
bool recomp_live_tv_spectating(void) { return false; }
RecompLiveTvMode recomp_live_tv_mode(void) { return RECOMP_LIVE_TV_IDLE; }
bool recomp_live_tv_chat_kid(uint8_t kid[8]) { (void)kid; return false; }
void recomp_live_tv_set_now_ms(uint64_t now_ms) { (void)now_ms; }
void recomp_live_tv_tick(uint64_t now_ms) { (void)now_ms; }

/* Both games open one profile (UDATA ups.dat), under one title MAC. */
extern void sub_000A4CF0(void);
void recomp_live_save_blob_decrypt_orig(void) { sub_000A4CF0(); }

extern void sub_00084210(void);

/* voice_is_talking (0x00084210, cdecl 64-bit XUID, ret 0) drives the remote
   player's talk icon in the lobby and match setup. A remote talker whose
   runner sends Opus voice never reaches the game's XHV engine, so the host
   answers for it (live_voice.c); everyone else keeps the game's answer. */
static void voice_is_talking(void)
{
    const uint32_t esp = recomp_runtime.registers.esp;
    const uint64_t xuid = *recomp_memory_u32(esp + 4u) | (uint64_t)*recomp_memory_u32(esp + 8u) << 32;
    uint32_t talking = 0u;
    if (!recomp_live_voice_talking(xuid, &talking)) {
        sub_00084210();
        return;
    }
    recomp_runtime.registers.eax = talking;
    recomp_runtime.registers.esp += 4u;
}

extern void sub_00084070(void);

/* Applies the profile's VOICE OUTPUT (0x00084070, cdecl value). Both games share
   that profile, and DOA2U can save OFF (2, xvoice_menu_doa2u.c) in it. This game
   only knows 0 and 1, so OFF goes in as SPEAKER and the host silences all voice
   (recomp_voice_output_off). */
static void voice_set_output(void)
{
    uint32_t *value = recomp_memory_u32(recomp_runtime.registers.esp + 4u);
    if (*value == 2u) *value = 1u;
    sub_00084070();
}

static void host_kernel_init_segment(void)
{
    /* XAPI 5849's void/ret-0 kernel compatibility entry patches old kernels
       and tail-calls INIT/LDT setup. The native host owns kernel lifetime. */
    fprintf(stderr, "recomp xapi: kernel INIT segment owned by host\n");
    recomp_runtime.registers.esp += 4u;
}

static void get_tick_count(void)
{
    /* 5849 reads KeTickCount. Clock reads also offer a bounded scheduler slice
       because the native host has no preemptive console clock interrupt. */
    recomp_kernel_poll();
    const uint32_t tick = (uint32_t)(recomp_xapi_performance_counter() / 1000000u);
    *recomp_memory_u32(XBOX_KERNEL_DATA_BASE + 0x40u) = tick;
    kernel_return(0u, tick);
}

static void xnet_startup(void)
{
    /* Offline host has no Xbox network stack for DOA1U yet. 5849 returns INT/ret 4. */
    fprintf(stderr, "recomp xnet: startup unavailable policy=offline error=10091\n");
    kernel_return(1u, 10091u); /* WSASYSNOTREADY */
}

static void voice_codec_cpu_check(void)
{
    /* XHV voice codec CPUID probe (0x000d85a0, cdecl, ret 0): pass on Xbox's family-6 SSE CPU. */
    kernel_return_caller_cleanup(0u);
}

static void voice_cpu_has_sse(void)
{
    /* XHV voice codec SSE probe (0x000d273b, cdecl, ret 0): answer 0 so the codec
       takes its x87 kernels instead of untranslated STMXCSR/LDMXCSR SSE kernels. */
    kernel_return_caller_cleanup(0u);
}

static void launch_new_image(void)
{
    /* XLaunchNewImageA(path, launch data) never returns. */
    const uint32_t path = *recomp_memory_u32(recomp_runtime.registers.esp + 4u);
    const uint32_t data = *recomp_memory_u32(recomp_runtime.registers.esp + 8u);
    char name[32] = "";
    for (uint32_t i = 0u; path != 0u && i + 1u < sizeof name; ++i) {
        name[i] = (char)tolower(*recomp_memory(path + i, 1u));
        if (name[i] == '\0') break;
    }
    if (strcmp(name, "d:\\doa1.xbe") == 0) recomp_stop(4, "xapi:relaunch-title");
    if (path == 0u) {
        enum { XLD_LAUNCH_DASHBOARD_ERROR = 1u };
        const uint32_t reason = data == 0u ? 0u : *recomp_memory_u32(data);
        if (reason != XLD_LAUNCH_DASHBOARD_ERROR) recomp_stop(0, "xapi:dashboard");
        recomp_stop(2, "xapi:launch-new-image:dashboard");
    }
    recomp_stop(2, "xapi:launch-new-image:%s", name);
}

RecompFunction recomp_lookup_manual(uint32_t guest_address)
{
    /* Xbox Live at the XOnline/XNet boundary, first: with a backend installed
       this replaces the guest's library; with none it returns NULL (offline). */
    RecompFunction live = recomp_live_lookup(guest_address);
    if (live != NULL) return live;
    RecompFunction live_fight = recomp_live_fight_lookup(guest_address);
    if (live_fight != NULL) return live_fight;
    if (guest_address == 0x00084210u) return voice_is_talking;
    if (guest_address == 0x00084070u) return voice_set_output;
    if (guest_address == 0x000aa099u) return launch_new_image;
    if (guest_address == 0x000d85a0u) return voice_codec_cpu_check;
    if (guest_address == 0x000d273bu) return voice_cpu_has_sse;
    if (guest_address == 0x000b08e3u) return host_kernel_init_segment;
    if (guest_address == 0x000a9694u) return get_tick_count;
    if (guest_address == 0x001cf6eeu) return xnet_startup;

    RecompFunction function = recomp_d3d8_resource_lookup_manual(guest_address);
    if (function == NULL) function = recomp_d3d8_lookup_manual(guest_address);
    if (function == NULL) function = recomp_d3d8_state_lookup_manual(guest_address);
    if (function == NULL) function = recomp_d3d8_draw_lookup_manual(guest_address);
    if (function == NULL) function = recomp_dsound_api_lookup_manual(guest_address);
    if (function == NULL) function = recomp_fiber_lookup_manual(guest_address);
    if (function == NULL) function = recomp_input_lookup_manual(guest_address);
    if (function == NULL) function = recomp_xvoice_lookup_manual(guest_address);
    if (function == NULL) function = recomp_mwply_lookup_manual(guest_address);
    return function;
}
