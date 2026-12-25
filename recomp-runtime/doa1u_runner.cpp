/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "host_diagnostics.h"
#include "d3d8_adapter.h"
#include "d3d_presenter.h"
#include "d3d_presenter_backend.h"
#include "d3d_vblank.h"
#include "doa1u_rollback_config.h"
#include "doa1u_sdk_config.h"
#include "dsound_api_adapter.h"
#include "dsound_buffer_adapter.h"
#include "dsound_stream_adapter.h"
#include "fiber_adapter.h"
#include "guest_snapshot.h"
#include "host_time.h"
#include "input_adapter.h"
#include "input_host_win32.h"
#include "input_keyboard_win32.h"
#include "input_pulse_source.h"
#include "live_backend.h"
#include "live_chat.h"
#include "live_client.h"
#include "live_session.h"
#include "live_transport.h"
#include "live_voice.h"
#include "live_xapi.h"
#include "netplay.h"
#include "netplay_session.h"
#include "netplay_stats.h"
#include "pc_settings_store.h"
#include "perf_overlay.h"
#include "playstation_buttons.h"
#include "quit_prompt.h"
#include "rebind.h"
#include "rollback.h"
#include "runner_load.h"
#include "save_transaction.h"
#include "sha.h"
#include "synctest.h"
#include "texture_pack.h"
#include "voice_capture.h"
#include "xapi_time_adapter.h"
#include "xbox_memory_layout.h"
#include "xvoice_adapter.h"

extern "C" {
#include "kernel_abi.h"
#include "netplay_wire.h"
#include "overlay_text.h"
#include "program_manual.h"
#include "stop_report.h"
RecompFunction recomp_program_lookup(std::uint32_t address);
}

#include <atomic>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include <timeapi.h>
#ifndef PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION
#define PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION 0x4
#endif
#endif

static RecompInputPulseSource inputPulses;
static RecompInputPulseSource port2Pulses;
static bool port2Scripted;
static bool scriptedInputOnly;
static bool precompileShaders;
static std::atomic<bool> onlineRequested{false};
static bool onlineApplied;
static bool liveSwitchable;
static bool frameClockWanted;
static bool guestRamWriteWatch;
static std::uint8_t *guestRam;
static const doaxbv::XbeParseResult *xbe;

struct ScriptedChat {
    std::uint32_t at = 0u;
    std::string text;
    bool sent = false;
};
static std::vector<ScriptedChat> scriptedChats;

static void quitPrompt(std::uint32_t port, RecompInputGamepad *gamepad)
{
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    RecompOverlayText text;
    recomp_overlay_clear(&text);
    switch (recomp_quit_prompt_filter(port, gamepad, static_cast<std::uint64_t>(now))) {
    case RECOMP_QUIT_OPENED:
        recomp_overlay_set_title(&text, "Quit to the desktop?");
        recomp_overlay_set_hint(&text, "A quit   B keep playing");
        recomp_overlay_publish(RECOMP_OVERLAY_QUIT_PROMPT, &text);
        break;
    case RECOMP_QUIT_CANCELLED:
        recomp_overlay_publish(RECOMP_OVERLAY_QUIT_PROMPT, &text);
        break;
    case RECOMP_QUIT_CHOSEN:
        recomp_stop(0, "player-quit");
        break;
    case RECOMP_QUIT_NONE:
        break;
    }
}

static bool sampleInput(std::uint32_t port, RecompInputGamepad *gamepad)
{
    bool present = false;
    if (recomp_netplay_session_pad(port, gamepad, &present)) {
        if (!present) recomp_rebind_release(port);
        return present;
    }
    if (port == 1u && port2Scripted) {
        port2Pulses.sample_count = inputPulses.sample_count > 0u ? inputPulses.sample_count - 1u : 0u;
        const bool sampled = recomp_input_pulse_source_sample(&port2Pulses, gamepad);
        quitPrompt(port, sampled ? gamepad : nullptr);
        if (!sampled) recomp_rebind_release(port);
        else if (!recomp_quit_prompt_open()) recomp_rebind_filter(port, gamepad);
        return sampled;
    }
    if (port != 0u) {
        const bool sampled = !scriptedInputOnly && recomp_input_host_sample(port, gamepad);
        quitPrompt(port, sampled ? gamepad : nullptr);
        if (!sampled) recomp_rebind_release(port);
        else if (!recomp_quit_prompt_open()) recomp_rebind_filter(port, gamepad);
        return sampled;
    }
    const bool sampled = recomp_input_pulse_source_sample(&inputPulses, gamepad);
    quitPrompt(0u, sampled ? gamepad : nullptr);
    if (!sampled) recomp_rebind_release(0u);
    else if (!recomp_quit_prompt_open()) recomp_rebind_filter(0u, gamepad);
    return sampled;
}

static void requestOnline(bool online)
{
    onlineRequested.store(online, std::memory_order_relaxed);
}

static void setOnlineMode(bool online)
{
    onlineApplied = online;
    const bool frameClock = frameClockWanted && online;
    if (frameClock != recomp_xapi_frame_clock_enabled()) {
        recomp_xapi_frame_clock_set_enabled(frameClock);
        recomp_d3d_vblank_reset();
    }
    recomp_kernel_file_set_synchronous_reads(online);
    recomp_dsound_buffer_set_frame_clock(online);
}

static void applyOnlineSwitch()
{
    if (!liveSwitchable || recomp_live_rollback_active()) return;
    const bool online = onlineRequested.load(std::memory_order_relaxed);
    if (online == onlineApplied) return;
    setOnlineMode(online);
    std::fprintf(stderr, "recomp runner: %s\n",
        online ? "logged on to DOA ONLINE: online mode on" : "left DOA ONLINE: online mode off");
}

struct SyncTestInputState {
    RecompInputPulseSource p1;
    RecompInputPulseSource p2;
};

static void saveInputPulses(void *state)
{
    auto *out = static_cast<SyncTestInputState *>(state);
    out->p1 = inputPulses;
    out->p2 = port2Pulses;
}

static void restoreInputPulses(const void *state)
{
    const auto *in = static_cast<const SyncTestInputState *>(state);
    inputPulses = in->p1;
    port2Pulses = in->p2;
}

static void onFrameBoundary(std::uint32_t frame)
{
    if (recomp_fiber_adapter_model()->current_handle == 0u) return;
    const RecompSyncTestResult result = recomp_synctest_frame(frame);
    if (result == RECOMP_SYNCTEST_MISMATCH) recomp_stop(2, "synctest:mismatch");
    if (result == RECOMP_SYNCTEST_SKIP) recomp_stop(3, "synctest:skip");
    if (result == RECOMP_SYNCTEST_MATCH && !recomp_synctest_loop())
        recomp_stop(0, "synctest:match");
}

static void onSwap(std::uint32_t presentCount)
{
    applyOnlineSwitch();
    recomp_netplay_session_on_swap();
    const std::uint64_t voiceNow = recomp_host_monotonic_ms_u64();
    recomp_xvoice_pump(voiceNow);
    recomp_dsound_streams_pump(voiceNow);
    recomp_live_voice_pump(voiceNow);
    recomp_xvoice_poll_mute_key(recomp_input_keyboard_poll_key(0x76u), recomp_input_keyboard_text_wanted());
    recomp_live_chat_frame();
    if (recomp_netplay_session_live() && !scriptedChats.empty()) {
        const std::uint64_t chatNow = recomp_host_monotonic_ms_u64();
        for (ScriptedChat &chat : scriptedChats) {
            if (!chat.sent && presentCount >= chat.at && recomp_live_chat_submit(chat.text.c_str(), chatNow)) {
                chat.sent = true;
                std::fprintf(stderr, "recomp live: scripted chat sent at present %u\n", presentCount);
            }
        }
        // By arrival time: the snapshot drops faded messages, so its count goes down again.
        static std::uint64_t loggedChatMs = 0u;
        RecompLiveChatSnapshot snap;
        if (recomp_live_chat_snapshot(&snap, chatNow)) {
            const std::uint64_t loggedBefore = loggedChatMs;
            for (std::uint32_t i = 0u; i < snap.count; ++i) {
                const RecompLiveChatMessage &m = snap.messages[i];
                if (m.time_ms <= loggedBefore) continue;
                loggedChatMs = m.time_ms;
                std::fprintf(stderr, "recomp live: chat received [%s]: %s\n", m.gamertag, m.text);
            }
        }
    }
}

static bool loadImage()
{
    std::vector<std::uint8_t> image(RECOMP_XBOX_RAM_SIZE, 0u);
    std::string error;
    if (!recomp_load_xbe(*xbe, image, error)) {
        std::cerr << "recomp runner: " << error << '\n';
        return false;
    }
    std::memcpy(guestRam, image.data(), image.size());
    const auto imageEnd = static_cast<std::uint64_t>(xbe->metadata.header.baseAddress) + xbe->metadata.header.sizeImage;
    if (!xbox_HeapSetImageEnd(static_cast<std::uint32_t>(imageEnd))) {
        std::cerr << "recomp runner: invalid heap image boundary\n";
        return false;
    }
    return true;
}

static int precompileBootShaders()
{
    const char *folder = std::getenv("RECOMP_SHADER_CACHE");
    if (folder == nullptr || *folder == '\0') {
        std::cerr << "recomp runner: RECOMP_SHADER_CACHE names no folder for --precompile-shaders\n";
        return 1;
    }
    static RecompMemoryRegion region;
    region = {0u, RECOMP_XBOX_RAM_SIZE, guestRam};
    recomp_runtime_init(&region, 1u, nullptr, 0u, nullptr, 0u);
    RecompD3dPresenterConfig config = {};
    recomp_d3d8_load_boot_programs(&config);
    const unsigned compiled = d3d_backend_precompile_boot_shaders(&config);
    std::fprintf(stderr, "recomp runner: precompiled %u draw shaders into %s\n", compiled, folder);
    return compiled == 0u ? 1 : 0;
}

int main(int argc, char **argv)
{
    recomp_xdk5849_set_config(&recomp_xdk5849_doa1u);
    recomp_game_rollback_set_config(&recomp_game_rollback_doa1u);
    recomp_kernel_hide_doa2_flag = true;
    recomp_install_host_diagnostics();
    recomp_d3d_frame_breakdown = recomp_kernel_thread_times;
    std::string xbePath, discRoot, expectStop, milestoneLog;
    recomp_rebind_load();
    recomp_input_pulse_source_init(&inputPulses, recomp_input_host_sample, 0u);
    recomp_input_pulse_source_init(&port2Pulses, nullptr, 0u);

    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--input-script-only") {
            scriptedInputOnly = true;
            inputPulses.base = nullptr;
            continue;
        }
        if (argument == "--input-port2-connected") {
            port2Scripted = true;
            continue;
        }
        if (argument == "--precompile-shaders") {
            precompileShaders = true;
            continue;
        }
        if (argument == "--input-start-pulse-at" && i + 1 < argc) {
            const std::string value = argv[++i];
            std::uint64_t poll = 0u;
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), poll);
            if (parsed.ec != std::errc() || parsed.ptr != value.data() + value.size() ||
                !recomp_input_pulse_source_add_poll(&inputPulses, poll)) {
                std::cerr << "recomp runner: invalid Start poll\n";
                return 64;
            }
            continue;
        }
        if (argument == "--input-a-pulse-at" && i + 1 < argc) {
            const std::string value = argv[++i];
            std::uint64_t poll = 0u;
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), poll);
            if (parsed.ec != std::errc() || parsed.ptr != value.data() + value.size() ||
                !recomp_input_pulse_source_add_a_poll(&inputPulses, poll)) {
                std::cerr << "recomp runner: invalid A poll\n";
                return 64;
            }
            continue;
        }
        if ((argument == "--input-buttons-pulse-at" || argument == "--input-port2-buttons-pulse-at") && i + 2 < argc) {
            const std::string value = argv[++i], maskValue = argv[++i];
            std::uint64_t poll = 0u;
            std::uint16_t mask = 0u;
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), poll);
            const auto parsedMask = std::from_chars(maskValue.data(), maskValue.data() + maskValue.size(), mask);
            RecompInputPulseSource *target = argument == "--input-port2-buttons-pulse-at" ? &port2Pulses : &inputPulses;
            if (argument == "--input-port2-buttons-pulse-at") port2Scripted = true;
            if (parsed.ec != std::errc() || parsed.ptr != value.data() + value.size() ||
                parsedMask.ec != std::errc() || parsedMask.ptr != maskValue.data() + maskValue.size() ||
                mask == 0u || (mask & 0xff00u) != 0u ||
                !recomp_input_pulse_source_add_buttons_poll(target, poll, mask)) {
                std::cerr << "recomp runner: invalid button poll/mask or too many pulses\n";
                return 64;
            }
            continue;
        }
        if ((argument == "--input-analog-pulse-at" || argument == "--input-port2-analog-pulse-at") && i + 2 < argc) {
            const std::string value = argv[++i], indexValue = argv[++i];
            std::uint64_t poll = 0u;
            std::uint32_t index = 0u;
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), poll);
            const auto parsedIndex = std::from_chars(indexValue.data(), indexValue.data() + indexValue.size(), index);
            RecompInputPulseSource *target = argument == "--input-port2-analog-pulse-at" ? &port2Pulses : &inputPulses;
            if (argument == "--input-port2-analog-pulse-at") port2Scripted = true;
            if (parsed.ec != std::errc() || parsed.ptr != value.data() + value.size() ||
                parsedIndex.ec != std::errc() || parsedIndex.ptr != indexValue.data() + indexValue.size() ||
                index >= RECOMP_INPUT_ANALOG_BUTTON_COUNT ||
                !recomp_input_pulse_source_add_analog_poll(target, poll,
                    static_cast<std::uint8_t>(index), RECOMP_INPUT_ANALOG_PRESSED)) {
                std::cerr << "recomp runner: invalid analog poll/index or too many pulses\n";
                return 64;
            }
            continue;
        }
        if (argument == "--input-analog-pulse-every" && i + 4 < argc) {
            const std::string firstValue = argv[++i], periodValue = argv[++i], lastValue = argv[++i],
                indexValue = argv[++i];
            std::uint64_t first = 0u, period = 0u, last = 0u;
            std::uint32_t index = 0u;
            const auto parsedFirst = std::from_chars(firstValue.data(), firstValue.data() + firstValue.size(), first);
            const auto parsedPeriod = std::from_chars(periodValue.data(), periodValue.data() + periodValue.size(), period);
            const auto parsedLast = std::from_chars(lastValue.data(), lastValue.data() + lastValue.size(), last);
            const auto parsedIndex = std::from_chars(indexValue.data(), indexValue.data() + indexValue.size(), index);
            if (parsedFirst.ec != std::errc() || parsedFirst.ptr != firstValue.data() + firstValue.size() ||
                parsedPeriod.ec != std::errc() || parsedPeriod.ptr != periodValue.data() + periodValue.size() ||
                parsedLast.ec != std::errc() || parsedLast.ptr != lastValue.data() + lastValue.size() ||
                parsedIndex.ec != std::errc() || parsedIndex.ptr != indexValue.data() + indexValue.size() ||
                index >= RECOMP_INPUT_ANALOG_BUTTON_COUNT ||
                !recomp_input_pulse_source_add_analog_repeat(&inputPulses, first, period, last,
                    static_cast<std::uint8_t>(index))) {
                std::cerr << "recomp runner: invalid analog repeat or too many rules\n";
                return 64;
            }
            continue;
        }
        if (argument == "--live-chat-at" && i + 2 < argc) {
            const std::string atValue = argv[++i], text = argv[++i];
            std::uint32_t at = 0u;
            const auto parsed = std::from_chars(atValue.data(), atValue.data() + atValue.size(), at);
            if (parsed.ec != std::errc() || parsed.ptr != atValue.data() + atValue.size() || text.empty()) {
                std::cerr << "recomp runner: invalid live chat schedule\n";
                return 64;
            }
            scriptedChats.push_back({at, text, false});
            continue;
        }
        if ((argument != "--xbe" && argument != "--disc-root" &&
             argument != "--expect-stop" && argument != "--milestone-log") || i + 1 >= argc) {
            std::cerr << "usage: recomp_doa1u_runner --xbe <path> [--disc-root <path>]"
                " [--expect-stop <id>] [--milestone-log <path>]"
                " [--input-start-pulse-at <poll>] [--input-a-pulse-at <poll>]"
                " [--input-buttons-pulse-at <poll> <decimal-mask>]"
                " [--input-analog-pulse-at <poll> <button-index>]"
                " [--input-analog-pulse-every <first-poll> <period> <last-poll> <button-index>]"
                " [--input-port2-connected] [--input-port2-buttons-pulse-at <poll> <decimal-mask>]"
                " [--input-port2-analog-pulse-at <poll> <button-index>]"
                " [--live-chat-at <present> <text>]"
                " [--input-script-only] [--precompile-shaders]\n";
            return 64;
        }
        const std::string value = argv[++i];
        if (argument == "--xbe") xbePath = value;
        else if (argument == "--disc-root") discRoot = value;
        else if (argument == "--expect-stop") expectStop = value;
        else milestoneLog = value;
    }
    if (xbePath.empty()) {
        std::cerr << "recomp runner: --xbe is required\n";
        return 64;
    }
    recomp_stop_configure(expectStop.empty() ? nullptr : expectStop.c_str(),
        milestoneLog.empty() ? nullptr : milestoneLog.c_str());

    const auto parsed = doaxbv::XbeParser().parse(std::filesystem::u8path(xbePath));
    if (!parsed.ok()) {
        std::cerr << "recomp runner: " << parsed.errors.front() << '\n';
        return 1;
    }
    if (parsed.metadata.fileSha256 != RECOMP_XBE_SHA256) {
        std::cerr << "recomp runner: XBE SHA-256 differs from the authenticated program target\n";
        return 1;
    }
    xbe = &parsed;
    guestRam = recomp_guest_ram_allocate(RECOMP_XBOX_RAM_SIZE, &guestRamWriteWatch);
    if (guestRam == nullptr) {
        std::cerr << "recomp runner: guest RAM allocation failed\n";
        return 1;
    }
    if (!loadImage()) return 1;
    if (precompileShaders) return precompileBootShaders();

    if (discRoot.empty()) discRoot = std::filesystem::absolute(std::filesystem::u8path(xbePath)).parent_path().string();
    const auto discPath = std::filesystem::u8path(discRoot);
    std::error_code filesystemError;
    if (!std::filesystem::is_directory(discPath, filesystemError)) {
        std::cerr << "recomp runner: disc root is not a readable directory\n";
        return 1;
    }
    recomp_disc_root_path = discRoot.c_str();
    const bool useGeneratedFightInput = scriptedInputOnly && inputPulses.repeat_count == 0u;
    recomp_netplay_session_init({discPath, RECOMP_NETPLAY_BUILD, &inputPulses, useGeneratedFightInput, guestRam,
        discPath / ".recomp-storage" / "play-logs"});
    if (!recomp_netplay_session_start_live()) {
        /* The shared profile is encrypted under the account's MAC, so without the account
           the game would call an intact profile damaged and offer to delete it. */
        std::cerr << "recomp runner: Xbox Live could not start, so the saved profile cannot be opened;"
            " guest not started\n";
        return 2;
    }

    if (!recomp_save_initialize(recomp_disc_root_path)) {
        std::cerr << "recomp runner: save recovery failed; guest not started\n";
        return 2;
    }
    static RecompMemoryRegion region;
    region = {0u, RECOMP_XBOX_RAM_SIZE, guestRam};
    recomp_runtime_init(&region, 1u, nullptr, 0u, nullptr, 0u);
    recomp_runtime_set_lookup(recomp_program_lookup);
    if (!recomp_netplay_session_read_env()) {
        std::cerr << "recomp runner: RECOMP_ROLLBACK must be loopback, with decimal frame counts and "
                  << "a lag of at most " << RECOMP_ROLLBACK_WINDOW << " frames\n";
        return 1;
    }
    const bool syncTest = recomp_synctest_enabled();
    const bool rollbackEnabled = recomp_netplay_session_enabled();
    const bool live = recomp_netplay_session_live();
    recomp_d3d_frame_boundary_hook = nullptr;
    recomp_kernel_profile_mutation_hook = nullptr;
    recomp_xapi_frame_clock_set_enabled(false);
    recomp_kernel_file_set_synchronous_reads(false);
    recomp_dsound_buffer_set_frame_clock(false);
    recomp_xapi_frame_clock_reset();
    if (syncTest || rollbackEnabled) {
        const char *clockEnv = std::getenv("RECOMP_FRAME_CLOCK");
        frameClockWanted = clockEnv == nullptr || std::strcmp(clockEnv, "0") != 0;
        recomp_synctest_set_guest_ram(guestRam, RECOMP_XBOX_RAM_SIZE, guestRamWriteWatch);
        recomp_synctest_install_core_modules(nullptr, 0u);
        if (!rollbackEnabled) {
            recomp_synctest_set_extra_state(sizeof(SyncTestInputState), saveInputPulses, restoreInputPulses);
            recomp_d3d_frame_boundary_hook = onFrameBoundary;
        }
    }
    /* The online rows of DOA2U's PC SETTINGS page. Both games share private/launcher.json,
       so a player who turned voice or text chat off there gets neither here. */
    const char *launcherSettings = std::getenv("RECOMP_LAUNCHER_SETTINGS");
    std::uint8_t choices[RECOMP_PC_SETTING_COUNT];
    recomp_pc_settings_read(launcherSettings != nullptr ? launcherSettings : "", {}, choices);
    recomp_voice_capture_set_chat(choices[RECOMP_PC_VOICE_CHAT]);
    recomp_live_chat_set_placement(choices[RECOMP_PC_TEXT_CHAT]);
    recomp_netplay_session_set_delay_choice(choices[RECOMP_PC_NETPLAY_DELAY]);
    recomp_netplay_stats_set_enabled(choices[RECOMP_PC_NETPLAY_STATS] == 1u);
    recomp_input_adapter_reset();
    recomp_input_adapter_set_source(sampleInput);
    if (!scriptedInputOnly) recomp_input_adapter_set_feedback_sink(recomp_netplay_session_set_vibration);
    recomp_d3d_present_hook = onSwap;
    recomp_d3d_overlay_hooks[RECOMP_D3D_OVERLAY_PERF] = [](const RecompD3dPresenterTarget *target) {
        recomp_perf_overlay(target, recomp_d3d_presenter_output_fps());
    };
    recomp_d3d_overlay_hooks[RECOMP_D3D_OVERLAY_NETPLAY] = recomp_netplay_stats_overlay;
    recomp_netplay_session_install();
    liveSwitchable = live;
    const bool online = (rollbackEnabled || syncTest) && !live;
    if (liveSwitchable) recomp_live_online_hook = requestOnline;
    onlineRequested.store(online, std::memory_order_relaxed);
    setOnlineMode(online);

#ifdef _WIN32
    timeBeginPeriod(1u);
    PROCESS_POWER_THROTTLING_STATE throttling{PROCESS_POWER_THROTTLING_CURRENT_VERSION,
        PROCESS_POWER_THROTTLING_EXECUTION_SPEED, 0u};
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &throttling, sizeof throttling);
    throttling.ControlMask = PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &throttling, sizeof throttling);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
#endif
    std::atexit(recomp_netplay_session_exit);
    std::atexit(recomp_input_host_stop_vibration);
    std::atexit(recomp_d3d8_shutdown);
    std::atexit(recomp_xvoice_reset);
    std::atexit(recomp_live_voice_reset);
    std::atexit(recomp_dsound_api_shutdown);
    recomp_watchdog_start();

    recomp_runtime.registers.esp = XBOX_STARTUP_STACK_TOP;
    std::fprintf(stderr, "recomp runner: DOA1U entry=0x%08x image_end=0x%08x native-d3d8-dsound\n",
        xbe->metadata.selectedEntryPoint,
        static_cast<unsigned>(xbe->metadata.header.baseAddress + xbe->metadata.header.sizeImage));
    recomp_runtime.registers.esp -= 4u;
    *recomp_memory_u32(recomp_runtime.registers.esp) = 0u;
    recomp_dispatch_indirect_site(xbe->metadata.selectedEntryPoint,
        XBOX_STARTUP_STACK_TOP, __FILE__, __LINE__);
    recomp_kernel_run_threads();
    recomp_stop(0, "program-returned");
}
