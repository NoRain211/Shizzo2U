/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "doa1u_sdk_config.h"
#include "live_backend.h"
#include "live_transport.h"
#include "live_xapi.h"
#include "program_manual.h"
#include "kernel_abi.h"
#include "xbox_memory_layout.h"

#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

RecompRuntime recomp_runtime;

static uint8_t kernel_data[0x100u];
static uint8_t stack_mem[0x1000u];
static uint8_t string_mem[0x100u];
static jmp_buf stop_jmp;
static int stop_code;
static char stop_reason[128];

void recomp_stop(int code, const char *reason, ...)
{
    va_list args;
    va_start(args, reason);
    vsnprintf(stop_reason, sizeof stop_reason, reason, args);
    va_end(args);
    stop_code = code;
    longjmp(stop_jmp, 1);
}

uint8_t *recomp_memory(uint32_t address, size_t size)
{
    if (address >= XBOX_KERNEL_DATA_BASE &&
        address + size <= XBOX_KERNEL_DATA_BASE + sizeof kernel_data) {
        return kernel_data + (address - XBOX_KERNEL_DATA_BASE);
    }
    if (address >= 0x00100000u && address + size <= 0x00100000u + sizeof stack_mem) {
        return stack_mem + (address - 0x00100000u);
    }
    if (address >= 0x00200000u && address + size <= 0x00200000u + sizeof string_mem) {
        return string_mem + (address - 0x00200000u);
    }
    recomp_stop(2, "oom:%08x", address);
    return NULL;
}

uint8_t *recomp_fast_ram = NULL;
uint32_t *recomp_memory_u32_checked(uint32_t address)
{
    return (uint32_t *)(void *)recomp_memory(address, 4u);
}

void recomp_kernel_poll(void) {}
uint64_t recomp_xapi_performance_counter(void) { return 42000000u; }

/* Stub out shared adapter lookups so this test checks DOA1U's own table and config. */
static void dummy_d3d8(void) {}
static void dummy_dsound(void) {}
static void dummy_fiber(void) {}
static void dummy_input(void) {}
static void dummy_mwply(void) {}
static void dummy_xvoice(void) {}
static void dummy_transport(void) {}
void sub_000A4CF0(void) {}
static uint32_t applied_output;
void sub_00084070(void)
{
    applied_output = *recomp_memory_u32(recomp_runtime.registers.esp + 4u);
    recomp_runtime.registers.esp += 4u;
}
void sub_00084210(void) { recomp_runtime.registers.eax = 0u; recomp_runtime.registers.esp += 4u; }

RecompFunction recomp_d3d8_resource_lookup_manual(uint32_t a) { return a == recomp_xdk5849_config()->d3d8.set_texture ? dummy_d3d8 : NULL; }
RecompFunction recomp_d3d8_lookup_manual(uint32_t a) { return a == recomp_xdk5849_config()->d3d8.create_device ? dummy_d3d8 : NULL; }
RecompFunction recomp_d3d8_state_lookup_manual(uint32_t a) { return a == recomp_xdk5849_config()->d3d8.set_transform ? dummy_d3d8 : NULL; }
RecompFunction recomp_d3d8_draw_lookup_manual(uint32_t a) { return a == recomp_xdk5849_config()->d3d8.draw_indexed ? dummy_d3d8 : NULL; }
RecompFunction recomp_dsound_api_lookup_manual(uint32_t a) { return a == recomp_xdk5849_config()->dsound.create_device ? dummy_dsound : NULL; }
RecompFunction recomp_fiber_lookup_manual(uint32_t a) { return a == recomp_xdk5849_config()->fiber.create_fiber ? dummy_fiber : NULL; }
RecompFunction recomp_input_lookup_manual(uint32_t a) { return a == recomp_xdk5849_config()->input.xinput_get_state ? dummy_input : NULL; }
RecompFunction recomp_xvoice_lookup_manual(uint32_t a) { return a == recomp_xdk5849_config()->xvoice.create_ex ? dummy_xvoice : NULL; }
RecompFunction recomp_mwply_lookup_manual(uint32_t a) { return a == recomp_xdk5849_config()->mwply.create ? dummy_mwply : NULL; }
RecompFunction recomp_live_transport_lookup(uint32_t a) { (void)a; return dummy_transport; }
RecompFunction recomp_live_fight_lookup(uint32_t a) { (void)a; return NULL; }
bool recomp_live_voice_talking(uint64_t xuid, uint32_t *talking)
{
    if (xuid == 0x1122334455667788ull && talking != NULL) {
        *talking = 1u;
        return true;
    }
    return false;
}
bool recomp_live_rollback_active(void) { return false; }
bool recomp_live_rollback_hidden(void) { return false; }
uint32_t recomp_live_rollback_frame(void) { return 0u; }
void recomp_live_transport_forget(uint32_t ina) { (void)ina; }
bool recomp_live_transport_qos_start(unsigned slot, const uint32_t *inas, uint32_t count) { (void)slot; (void)inas; (void)count; return true; }
uint32_t recomp_live_transport_qos_results(unsigned slot, RecompLiveQosEntry *out, uint32_t capacity, bool *done) { (void)slot; (void)out; (void)capacity; if (done) *done = true; return 0u; }
void recomp_live_transport_qos_stop(unsigned slot) { (void)slot; }
uint32_t recomp_kernel_allocate_pool(uint32_t size) { (void)size; return 0u; }

static void fail(const char *msg)
{
    fprintf(stderr, "doa1u_manual_test FAILED: %s\n", msg);
    exit(1);
}

int main(void)
{
    recomp_xdk5849_set_config(&recomp_xdk5849_doa1u);

    /* Verify DOA1U SDK config values are active and distinct from DOA2U. */
    if (recomp_xdk5849_config()->d3d8.create_device != 0x00168ca0u) fail("d3d8 create_device");
    if (recomp_xdk5849_config()->d3d8.vblank_tail_entry != 0x00052fc0u) fail("vblank tail");
    if (recomp_xdk5849_config()->dsound.fx_download_private != 0x001a927fu) fail("fx download private");
    if (recomp_xdk5849_config()->fiber.tls_index != 0x0096fa28u) fail("fiber tls");
    if (recomp_xdk5849_config()->input.xinput_get_state != 0x002243cbu) fail("xinput get_state");
    if (recomp_xdk5849_config()->xvoice.create_ex != 0x0022b867u) fail("xvoice create_ex");
    if (recomp_xdk5849_config()->voice.xhv_engine != 0x0091e258u) fail("voice xhv_engine");
    if (recomp_xdk5849_config()->mwply.create != 0x001208d0u) fail("mwply create");

    /* Verify DOA1U manual entry points resolve and DOA2U addresses do not. */
    if (recomp_lookup_manual(0x00084210u) == NULL) fail("voice_is_talking missing");
    if (recomp_lookup_manual(0x0022b867u) != dummy_xvoice) fail("doa1u xvoice delegate");
    if (recomp_lookup_manual(0x003c123eu) != NULL) fail("doa2u xvoice leaked");
    if (recomp_lookup_manual(0x000aa099u) == NULL) fail("launch_new_image missing");
    if (recomp_lookup_manual(0x000d85a0u) == NULL) fail("voice_codec_cpu_check missing");
    if (recomp_lookup_manual(0x000d273bu) == NULL) fail("voice_cpu_has_sse missing");
    if (recomp_lookup_manual(0x000b08e3u) == NULL) fail("host_kernel_init_segment missing");
    if (recomp_lookup_manual(0x000a9694u) == NULL) fail("get_tick_count missing");
    if (recomp_lookup_manual(0x001cf6eeu) == NULL) fail("xnet_startup missing");
    if (recomp_lookup_manual(0x00168ca0u) != dummy_d3d8) fail("d3d8 delegate");
    if (recomp_lookup_manual(0x003497d0u) != NULL) fail("doa2u d3d8 leaked");

    /* Exercise voice_is_talking (0x00084210): returns 1 for active Opus talker, else falls back. */
    recomp_runtime.registers.esp = 0x00100800u;
    *recomp_memory_u32(0x00100804u) = 0x55667788u;
    *recomp_memory_u32(0x00100808u) = 0x11223344u;
    recomp_lookup_manual(0x00084210u)();
    if (recomp_runtime.registers.eax != 1u || recomp_runtime.registers.esp != 0x00100804u)
        fail("voice_is_talking opus");
    recomp_runtime.registers.esp = 0x00100800u;
    *recomp_memory_u32(0x00100804u) = 1u;
    *recomp_memory_u32(0x00100808u) = 0u;
    recomp_lookup_manual(0x00084210u)();
    if (recomp_runtime.registers.eax != 0u || recomp_runtime.registers.esp != 0x00100804u)
        fail("voice_is_talking fallback");

    /* The shared profile's VOICE OUTPUT: 0 and 1 pass, DOA2U's OFF (2) goes in as SPEAKER. */
    for (uint32_t value = 0u; value < 3u; ++value) {
        recomp_runtime.registers.esp = 0x00100800u;
        *recomp_memory_u32(0x00100804u) = value;
        recomp_lookup_manual(0x00084070u)();
        if (applied_output != (value == 0u ? 0u : 1u) || recomp_runtime.registers.esp != 0x00100804u)
            fail("voice_set_output");
    }

    /* Exercise get_tick_count: writes KeTickCount and returns ms. */
    recomp_runtime.registers.esp = 0x00100800u;
    recomp_lookup_manual(0x000a9694u)();
    if (recomp_runtime.registers.eax != 42u) fail("get_tick_count eax");
    if (*recomp_memory_u32(XBOX_KERNEL_DATA_BASE + 0x40u) != 42u) fail("get_tick_count KeTickCount");

    /* Exercise xnet_startup: offline WSASYSNOTREADY (10091), ret 4. */
    recomp_runtime.registers.esp = 0x00100800u;
    recomp_lookup_manual(0x001cf6eeu)();
    if (recomp_runtime.registers.eax != 10091u) fail("xnet_startup eax");
    if (recomp_runtime.registers.esp != 0x00100808u) fail("xnet_startup esp");

    /* With a Live backend installed, DOA1U XNet/XOnline entry points resolve and DOA2U ones do not. */
    if (recomp_xdk5849_config()->live.session_players != 0x00902e68u) fail("doa1u session_players");
    if (recomp_xdk5849_config()->live.session_player_count != 0x0090315cu) fail("doa1u session_player_count");
    if (recomp_xdk5849_config()->live.friend_self_presence != 0u) fail("doa1u friend_self_presence");
    if (recomp_xdk5849_config()->live.datagrams != RECOMP_LIVE_DATAGRAMS_DOA1U) fail("doa1u datagrams");
    static const RecompLiveBackend dummy_backend = {0};
    recomp_live_backend_set(&dummy_backend);
    if (recomp_lookup_manual(0x001cefceu) != dummy_transport) fail("doa1u socket transport");
    if (recomp_lookup_manual(0x001cf0d5u) != dummy_transport) fail("doa1u sendto transport");
    if (recomp_lookup_manual(0x001cf8e0u) != dummy_transport) fail("doa1u WSAGetLastError transport");
    if (recomp_lookup_manual(0x001e56a6u) == NULL) fail("doa1u XOnlineStartup missing");
    if (recomp_lookup_manual(0x001e3e21u) == NULL) fail("doa1u XOnlineLogon missing");
    if (recomp_lookup_manual(0x001e3ffcu) == NULL) fail("doa1u XOnlineMatchSessionCreate missing");
    if (recomp_lookup_manual(0x001e409du) == NULL) fail("doa1u XOnlineMatchSearch missing");
    if (recomp_lookup_manual(0x001048bdu) == NULL) fail("doa1u XNetGetEthernetLinkStatus missing");
    if (recomp_lookup_manual(0x001cef8bu) == NULL) fail("doa1u XNetGetTitleXnAddr missing");
    if (recomp_lookup_manual(0x001cef80u) == NULL) fail("doa1u XNetQosRelease missing");
    if (recomp_lookup_manual(0x001cef96u) != NULL) fail("doa1u XNetGetDebugXnAddr must not bind");
    if (recomp_lookup_manual(0x001cefa1u) != NULL) fail("doa1u XNetGetOpt must not bind");
    if (recomp_lookup_manual(0x00381019u) != NULL) fail("doa2u socket leaked");
    if (recomp_lookup_manual(0x003941ceu) != NULL) fail("doa2u XOnlineStartup leaked");
    if (recomp_lookup_manual(0x000a4cf0u) == NULL) fail("doa1u save_blob_decrypt missing");
    if (recomp_lookup_manual(0x000216e0u) != NULL) fail("doa2u save_blob_decrypt leaked");
    /* XNetStartup returns 0 (success) when Live backend is active. */
    recomp_runtime.registers.esp = 0x00100800u;
    recomp_lookup_manual(0x001cf6eeu)();
    if (recomp_runtime.registers.eax != 0u) fail("doa1u live xnet_startup eax");
    recomp_live_backend_set(NULL);

    /* Exercise launch_new_image("D:\\Doa1.xbe") -> relaunch stop code 4. */
    strcpy((char *)string_mem, "D:\\Doa1.xbe");
    recomp_runtime.registers.esp = 0x00100800u;
    *recomp_memory_u32(0x00100804u) = 0x00200000u;
    *recomp_memory_u32(0x00100808u) = 0u;
    if (setjmp(stop_jmp) == 0) {
        recomp_lookup_manual(0x000aa099u)();
        fail("launch_new_image did not stop");
    }
    if (stop_code != 4 || strcmp(stop_reason, "xapi:relaunch-title") != 0) fail("relaunch stop");

    recomp_xdk5849_set_config(&recomp_xdk5849_doa2u);
    printf("doa1u_manual_test: PASS\n");
    return 0;
}
