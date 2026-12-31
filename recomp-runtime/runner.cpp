/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "host_diagnostics.h"
#include "d3d8_adapter.h"
#include "discord_presence.h"
#include "d3d_interp.h"
#include "d3d_presenter.h"
#include "d3d_presenter_backend.h"
#include "dsound_api_adapter.h"
#include "dsound_buffer_adapter.h"
#include "dsound_stream_adapter.h"
#include "host_notice.h"
#include "host_time.h"
#include "input_keyboard_win32.h"
#include "live_client.h"
#include "live_chat.h"
#include "live_costumes.h"
#include "xvoice_adapter.h"
#include "live_voice.h"
#include "voice_capture.h"
#include "guest_snapshot.h"
#include "fiber_adapter.h"
#include "free_camera_adapter.h"
#include "combo_hud.h"
#include "game_hud_text.h"
#include "game_state.h"
#include "hold_feedback.h"
#include "hit_voice.h"
#include "jukebox.h"
#include "jukebox_import.h"
#include "jukebox_toast.h"
#include "milestones.h"
#include "mod_loader.h"
#include "ko_replay.h"
#include "big_xpr.h"
#include "cpu_costume.h"
#include "costume_inject.h"
#include "costume_picture.h"
#include "extra_costumes.h"
#include "fighter_props.h"
#include "multi_cloth.h"
#include "christie.h"
#include "unlock_profile.h"
#include "pc_settings.h"
#include "language_settings.h"
#include "select_memory.h"
#include "sparring_dummy.h"
#include "sparring_record.h"
#include "stage_variant_hud.h"
#include "vs_cpu.h"
#include "button_config.h"
#include "runner_assets.h"
#include "menu_categories.h"
#include "menu_quit.h"
#include "fight_menu.h"
#include "pc_settings_store.h"
#include "input_adapter.h"
#include "input_host_win32.h"
#include "input_pulse_source.h"
#include "rebind.h"
#include "live_session.h"
#include "live_tv.h"
#include "live_tv_ui.h"
#include "live_xapi.h"
#include "netplay_session.h"
#include "netplay_stats.h"
#include "perf_overlay.h"
#include "playstation_buttons.h"
#include "rollback.h"
#include "runner_load.h"
#include "save_transaction.h"
#include "sha.h"
#include "synctest.h"
#include "texture_pack.h"
#include "d3d_vblank.h"
#include "xapi_time_adapter.h"
#include "xbox_memory_layout.h"
extern "C" {
#include "kernel_abi.h"
#include "overlay_stage_select.h"
#include "overlay_text.h"
#include "program_manual.h"
#include "quit_prompt.h"
#include "stage_select.h"
#include "stage_select_atlas.h"
#include "stop_report.h"
RecompFunction recomp_program_lookup(std::uint32_t address);
}

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <string>
#include <vector>
#include <charconv>
#ifndef _WIN32
#include <strings.h>
#define _stricmp strcasecmp
#endif
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include <timeapi.h>
#ifndef PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION
#define PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION 0x4
#endif
#endif

static RecompInputPulseSource inputPulses;
static bool scriptedInputOnly;
// SyncTest's RAM snapshots read this; write tracking is fixed when guest RAM is allocated.
static bool guestRamWriteWatch;
static std::uint8_t *guestRam;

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

// A host pad goes through the quit prompt, then Rebind.
static void filterHostPad(std::uint32_t port, RecompInputGamepad *gamepad, bool sampled)
{
    quitPrompt(port, sampled ? gamepad : nullptr);
    if (!sampled) {
        recomp_live_tv_filter_pad(port, nullptr, 0u);
        recomp_sparring_record_filter_pad(port, nullptr);
        recomp_rebind_release(port); // an unplugged pad cannot let go of a button
        return;
    }
    if (recomp_quit_prompt_open()) {
        recomp_sparring_record_filter_pad(port, nullptr); // the held Back was the prompt's
        return;
    }
    recomp_sparring_record_filter_pad(port, gamepad);
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    recomp_live_tv_filter_pad(port, gamepad, static_cast<std::uint64_t>(now));
    recomp_rebind_filter(port, gamepad);
}

static bool padRebindActive();

static RecompInputPromptMode lastPromptMode = static_cast<RecompInputPromptMode>(-1);
static bool lastPromptLabelsValid;
static int lastPromptKeys[RECOMP_BUTTON_PROMPT_KEYBOARD_COUNT];

static void updateButtonPrompts(bool forceCheck)
{
    const RecompInputPromptMode mode = recomp_input_host_prompt_mode();
    if (!forceCheck && mode == lastPromptMode) return;
    if (mode != lastPromptMode) {
        lastPromptMode = mode;
        recomp_playstation_buttons_set_active(mode == RECOMP_INPUT_PROMPT_PLAYSTATION);
        recomp_playstation_buttons_set_keyboard_active(mode == RECOMP_INPUT_PROMPT_KEYBOARD);
        recomp_overlay_stage_select_set_input_style(
            mode == RECOMP_INPUT_PROMPT_PLAYSTATION ? RECOMP_OVERLAY_INPUT_PLAYSTATION
            : mode == RECOMP_INPUT_PROMPT_KEYBOARD ? RECOMP_OVERLAY_INPUT_KEYBOARD
            : RECOMP_OVERLAY_INPUT_XBOX);
    }
    if (mode != RECOMP_INPUT_PROMPT_KEYBOARD) return;
    static const unsigned kPromptBindings[RECOMP_BUTTON_PROMPT_KEYBOARD_COUNT] = {
        RECOMP_INPUT_BIND_A, RECOMP_INPUT_BIND_B, RECOMP_INPUT_BIND_X, RECOMP_INPUT_BIND_Y,
        RECOMP_INPUT_BIND_LTRIG, RECOMP_INPUT_BIND_RTRIG,
    };
    int keys[RECOMP_BUTTON_PROMPT_KEYBOARD_COUNT];
    for (unsigned i = 0u; i < RECOMP_BUTTON_PROMPT_KEYBOARD_COUNT; ++i)
        keys[i] = recomp_input_host_bound(kPromptBindings[i], false);
    // Outside fights the menu keys press A and B (input_host_win32.h).
    if (!padRebindActive()) {
        keys[0] = recomp_input_host_menu_key(RECOMP_INPUT_MENU_CONFIRM);
        keys[1] = recomp_input_host_menu_key(RECOMP_INPUT_MENU_CANCEL);
    }
    if (lastPromptLabelsValid && std::memcmp(keys, lastPromptKeys, sizeof keys) == 0) return;
    std::memcpy(lastPromptKeys, keys, sizeof keys);
    lastPromptLabelsValid = true;
    const char *labels[RECOMP_BUTTON_PROMPT_KEYBOARD_COUNT];
    for (unsigned i = 0u; i < RECOMP_BUTTON_PROMPT_KEYBOARD_COUNT; ++i)
        labels[i] = recomp_input_host_source_name(false, keys[i]);
    recomp_playstation_buttons_set_keyboard_labels(labels);
    recomp_overlay_stage_select_set_keys(labels); // A, B, X and Y come first
}

static const char *rebindConfirmLabel()
{
    return recomp_input_host_binding_label(RECOMP_INPUT_BIND_A);
}

static bool padRebindActive()
{
    return recomp_game_in_active_fight() &&
        !recomp_free_camera_active() &&
        !recomp_quit_prompt_open();
}

static bool sampleInput(std::uint32_t port, RecompInputGamepad *gamepad)
{
    bool present = false;
    if (recomp_netplay_session_pad(port, gamepad, &present)) {
        updateButtonPrompts(false);
        return present;
    }
    if (port != 0u) {
        const bool sampled = !scriptedInputOnly && recomp_input_host_sample(port, gamepad);
        filterHostPad(port, gamepad, sampled);
        updateButtonPrompts(false);
        return sampled;
    }
    const bool sampled = recomp_input_pulse_source_sample(&inputPulses, gamepad);
    static bool startHeld;
    const bool start = sampled && (gamepad->buttons & RECOMP_INPUT_BUTTON_START) != 0u;
    if (start != startHeld) {
        std::fprintf(stderr, "recomp input: Start %s poll=%llu\n", start ? "down" : "up",
            static_cast<unsigned long long>(inputPulses.sample_count));
        startHeld = start;
    }
    filterHostPad(0u, gamepad, sampled);
    updateButtonPrompts(false);
    return sampled;
}

/* Offer every costume and character without saving them (unlock_profile.c):
   the live profile is unlocked in memory each frame, while its saves and
   awards keep to what was earned, so turning this off gives it back. */
static bool unlockAll = true; // --no-unlock-all leaves unlocks to play

/* PC SETTINGS in the game's Options menu (pc_settings.c) edits the launchers'
   private/launcher.json, which run_game.py names in RECOMP_LAUNCHER_SETTINGS.
   Unlocks, the HUD rows, the KO replay and the display mode change at once, as
   do CPU costumes and the free camera offline; the other rows apply at the next
   launch. */
static std::string launcherSettings;
static RecompPcSettingsStore pcStore;
/* Loopback, synctest and rollback runs: the HUD rows wait for the next start. */
static bool pcHudLocked;
static bool onlineApplied;     /* the mode the clocks and hooks are in */

static bool hudScopeEnabled(unsigned scope, bool online)
{
    return scope == RECOMP_PC_HUD_ALWAYS || (scope == RECOMP_PC_HUD_SPARRING && !online);
}

static void applyHudScopes(bool online)
{
    if (pcHudLocked) return;
    recomp_combo_hud_set_frame_data(hudScopeEnabled(recomp_pc_settings_choice(RECOMP_PC_FRAME_DATA), online));
    recomp_hold_feedback_set_enabled(hudScopeEnabled(recomp_pc_settings_choice(RECOMP_PC_HOLD_FEEDBACK), online));
}

static bool pcEdited[RECOMP_PC_SETTING_COUNT]; // rows the player changed since the last save

static void applyStageSelect(unsigned choice)
{
    const char *run = std::getenv("RECOMP_STAGE_SELECT"); // for this run only, so the row keeps the saved choice
    const RecompStageSelectStyle style =
        run != nullptr && std::strcmp(run, "classic") == 0 ? RECOMP_STAGE_SELECT_CLASSIC
        : run != nullptr && std::strcmp(run, "shattered") == 0 ? RECOMP_STAGE_SELECT_SHATTERED
        : choice == 1u ? RECOMP_STAGE_SELECT_CLASSIC : RECOMP_STAGE_SELECT_WIDE_HERO;
    recomp_stage_select_set_style(style);
    recomp_stage_variant_hud_install(style == RECOMP_STAGE_SELECT_CLASSIC); // the other layouts list the variants
}

static void pcSettingChanged(unsigned setting, unsigned choice, void *)
{
    pcEdited[setting] = true;
    switch (setting) {
    case RECOMP_PC_UNLOCKS: unlockAll = choice == 0u; break;
    case RECOMP_PC_CPU_COSTUMES: recomp_cpu_costume_set_enabled(choice == 1u); break;
    case RECOMP_PC_FREE_CAMERA: recomp_free_camera_set_enabled(choice == 1u); break;
    case RECOMP_PC_LIFE_BAR:
        if (pcHudLocked) break;
        recomp_combo_hud_set_life_bar_colour(choice, recomp_pc_settings_custom_life_bar(launcherSettings));
        break;
    case RECOMP_PC_HIT_VOICES: if (!pcHudLocked) recomp_hit_voice_set_choice(choice); break;
    case RECOMP_PC_KO_REPLAY: recomp_ko_replay_set_enabled(choice == 1u); break;
    case RECOMP_PC_HOLD_FEEDBACK:
        if (!pcHudLocked) recomp_hold_feedback_set_enabled(hudScopeEnabled(choice, onlineApplied));
        break;
    case RECOMP_PC_LIGHTING: recomp_d3d_presenter_set_lighting_mode(choice); break;
    case RECOMP_PC_FPS: recomp_d3d_presenter_set_fps(recomp_pc_fps_value(choice)); break;
    case RECOMP_PC_ANISOTROPY: recomp_d3d_presenter_set_anisotropy(choice ? 16u : 0u); break;
    case RECOMP_PC_SHADOWS: recomp_d3d_presenter_set_shadows_mode(choice); break;
    case RECOMP_PC_GI: recomp_d3d_presenter_set_gi_mode(choice); break;
    case RECOMP_PC_FIGHT_HUD: if (!pcHudLocked) recomp_combo_hud_set_choice(choice); break;
    case RECOMP_PC_JUKEBOX_TOAST: recomp_jukebox_toast_set_enabled(choice == 1u); break;
    case RECOMP_PC_REMEMBER_PICKS:
        recomp_select_memory_set_enabled(!scriptedInputOnly && choice == 1u);
        break;
    case RECOMP_PC_KEYBOARD_PORT: recomp_input_host_set_keyboard_port(choice); break;
    case RECOMP_PC_FRAME_DATA:
        if (!pcHudLocked) recomp_combo_hud_set_frame_data(hudScopeEnabled(choice, onlineApplied));
        break;
    case RECOMP_PC_NETPLAY_STATS: recomp_netplay_stats_set_enabled(choice == 1u); break;
    case RECOMP_PC_NETPLAY_DELAY: recomp_netplay_session_set_delay_choice(choice); break;
    case RECOMP_PC_VOICE_CHAT: recomp_voice_capture_set_chat(choice); break;
    case RECOMP_PC_CHAT_VOLUME: recomp_live_voice_set_volume(choice * RECOMP_PC_CHAT_VOLUME_STEP); break;
    case RECOMP_PC_MICROPHONE:
        recomp_voice_capture_set_device(choice != 0u ? pcStore.microphones[choice - 1u].c_str() : "");
        break;
    case RECOMP_PC_TEXT_CHAT: recomp_live_chat_set_placement(choice); break;
    case RECOMP_PC_SPARRING_DUMMY: recomp_sparring_dummy_set_enabled(choice == 1u); break;
    case RECOMP_PC_DUMMY_PLAYBACK: recomp_sparring_record_set_loop(choice == 1u); break;
    case RECOMP_PC_STAGE_SELECT: applyStageSelect(choice); break;
    case RECOMP_PC_VERSUS_CPU: recomp_vs_cpu_set_level(choice); break;
    case RECOMP_PC_SOCD: recomp_input_host_set_socd(choice); break;
    case RECOMP_PC_STICK_DEADZONE: recomp_input_host_set_stick_deadzone(RECOMP_PC_DEADZONES[choice]); break;
    case RECOMP_PC_DISPLAY_MODE: recomp_d3d_presenter_set_display_mode(choice); break;
    case RECOMP_PC_RESOLUTION:
    case RECOMP_PC_MSAA:
    case RECOMP_PC_SMAA:
    case RECOMP_PC_DLAA:
    case RECOMP_PC_SHARPEN: {
        const unsigned height = RECOMP_PC_HEIGHTS[recomp_pc_settings_choice(RECOMP_PC_RESOLUTION)];
        const unsigned samples = RECOMP_PC_SAMPLES[recomp_pc_settings_choice(RECOMP_PC_MSAA)];
        const float sharpen = RECOMP_PC_SHARPNESS[recomp_pc_settings_choice(RECOMP_PC_SHARPEN)];
        recomp_d3d_presenter_set_quality(static_cast<float>(height) / 480.0f, samples,
            recomp_pc_settings_choice(RECOMP_PC_SMAA) == 1u, sharpen,
            recomp_pc_settings_choice(RECOMP_PC_DLAA) == 1u);
        break;
    }
    default: break;
    }
}

// The menus keep the pointer for a draw; each thread has its own copy.
static const char *hostPadName(unsigned port)
{
    static thread_local char names[RECOMP_INPUT_PORT_COUNT][RECOMP_INPUT_PAD_NAME_MAX];
    return port < RECOMP_INPUT_PORT_COUNT && recomp_input_host_pad_name(port, names[port]) ? names[port] : nullptr;
}
static const char *pcPadName(unsigned port, void *) { return hostPadName(port); }
static const char *pcMicrophone(unsigned index, void *)
{
    return index < pcStore.microphones.size() ? pcStore.microphones[index].c_str() : nullptr;
}

/* The Microphone row's devices, and the saved one while it is unplugged.
   shortcut: listed at boot, so one plugged in later shows at the next start; list again as the page opens if players ask. */
static void listMicrophones(const std::string &saved)
{
    const auto add = [](const char *name, void *) {
        std::vector<std::string> &names = pcStore.microphones;
        if (name[0] != '\0' && names.size() < 32u && std::find(names.begin(), names.end(), name) == names.end())
            names.emplace_back(name);
    };
    add(saved.c_str(), nullptr);
    recomp_voice_capture_devices(add, nullptr);
}

/* The graphics rows an environment variable can override for this run. Closing the
   page keeps their saved choice until the player picks one. */
constexpr unsigned kPcOverridable[] = {
    RECOMP_PC_FPS, RECOMP_PC_LIGHTING, RECOMP_PC_ANISOTROPY, RECOMP_PC_SHADOWS, RECOMP_PC_GI};

static void pcSettingsClosed(void *)
{
    if (launcherSettings.empty()) return;
    std::uint8_t choices[RECOMP_PC_SETTING_COUNT], saved[RECOMP_PC_SETTING_COUNT];
    for (unsigned i = 0u; i < RECOMP_PC_SETTING_COUNT; ++i) choices[i] = recomp_pc_settings_choice(i);
    recomp_pc_settings_read(launcherSettings, pcStore, saved);
    for (unsigned s : kPcOverridable)
        if (!pcEdited[s]) choices[s] = saved[s];
    if (recomp_pc_settings_write(launcherSettings, pcStore, choices))
        std::fill(std::begin(pcEdited), std::end(pcEdited), false);
    else
        std::fprintf(stderr, "recomp runner: PC settings not saved; launcher settings unreadable or unwritable\n");
}

/* The DOA4 clips tools/import_doa4_voices.py decodes and the player picks
   into <prefix>/selections: RECOMP_HIT_VOICES, or doa4-voice-all beside
   private/launcher.json. */
static void installHitVoices()
{
    std::string directory;
    if (const char *path = std::getenv("RECOMP_HIT_VOICES"); path != nullptr && *path != '\0') {
        directory = path;
    } else if (const char *settings = std::getenv("RECOMP_LAUNCHER_SETTINGS"); settings != nullptr && *settings != '\0') {
        directory = settings;
        const std::size_t slash = directory.find_last_of("/\\");
        directory = (slash == std::string::npos ? std::string(".") : directory.substr(0, slash)) + "/doa4-voice-all";
    }
    recomp_hit_voice_install(directory.c_str());
}

/* private/, beside launcher.json (RECOMP_LAUNCHER_SETTINGS), or "private". */
static std::string privateFolder()
{
    const char *settings = std::getenv("RECOMP_LAUNCHER_SETTINGS");
    if (settings == nullptr || *settings == '\0') return "private";
    const std::string path = settings;
    const std::size_t slash = path.find_last_of("/\\");
    return slash == std::string::npos ? std::string(".") : path.substr(0, slash);
}

/* Generated by netplay_build.cmake so dirty/HEAD changes relink without recompiling runner.cpp. */
extern "C" const char recomp_netplay_build[];

/* Mods (mod_loader.h): RECOMP_MODS, or mods/ beside private/. Netplay pairs
   only games with the same mods: their digest goes into the build's. Costumes
   and Christie stay out of it; live_costumes.h settles those in the room. */
static std::string installMods(const std::string &discRoot)
{
    std::string digest = recomp_netplay_build;
    std::string folder;
    if (const char *mods = std::getenv("RECOMP_MODS"); mods != nullptr && *mods != '\0') folder = mods;
    else folder = (std::filesystem::u8path(privateFolder()).parent_path() / "mods").u8string();
    /* The Jukebox's assignments need every bgm.afs entry roomy enough for its largest track. */
    if (const std::uint64_t largest = recomp_jukebox_prepare(discRoot.c_str(), privateFolder().c_str()); largest != 0u)
        recomp_mod_loader_reserve("doa2/bgm.afs", largest);
    if (!folder.empty() && recomp_mod_loader_install(folder.c_str(), discRoot.c_str()) &&
        recomp_mod_loader_digest() != 0u) {
        char hex[17];
        std::snprintf(hex, sizeof hex, "%016llx", static_cast<unsigned long long>(recomp_mod_loader_digest()));
        /* A lobby carries the digest, so hash both identities into it: dropping
           either half would pair builds or mod sets that differ. */
        const std::string combined = digest + '\n' + hex;
        digest = doaxbv::sha256Hex(std::vector<std::uint8_t>(combined.begin(), combined.end()));
    }
    /* The launchers' Christie: Off; she then plays as if never imported. */
    const char *christie = std::getenv("RECOMP_CHRISTIE");
    if (christie == nullptr || std::string(christie) != "0")
        recomp_christie_install((privateFolder() + "/christie").c_str());
    /* Games pair only when these match, so a play log shows whether the base build or the mods differed at once. */
    std::fprintf(stderr, "recomp netplay: build %.16s (base %.16s, mods: %u %016llx)\n",
        digest.c_str(), recomp_netplay_build, recomp_mod_loader_count(),
        static_cast<unsigned long long>(recomp_mod_loader_digest()));
    return digest;
}

/* Texture packs (texture_pack.h): RECOMP_TEXTURES, or textures/ beside
   private/, where installMods reads mods/ from too. */
static std::string textureFolder()
{
    if (const char *textures = std::getenv("RECOMP_TEXTURES"); textures != nullptr && *textures != '\0')
        return textures;
    return (std::filesystem::u8path(privateFolder()).parent_path() / "textures").u8string();
}

/* The PlayStation button art (playstation_buttons.h) the runtime ships, beside
   private/ so the launchers find the same files. */
static std::string glyphFolder()
{
    return (std::filesystem::u8path(privateFolder()).parent_path() / "assets" / "glyphs" / "playstation")
        .u8string();
}

static void installPcSettings(bool online)
{
    const char *path = std::getenv("RECOMP_LAUNCHER_SETTINGS");
    launcherSettings = path != nullptr ? path : "";
    pcStore = {};
    pcHudLocked = online;
#ifdef _WIN32
    // The launchers' defaults: the primary display's height, and its shape for 21:9
    // when it is a 21:9 display (wider than 16:9, narrower than 3:1).
    const int width = GetSystemMetrics(SM_CXSCREEN), height = GetSystemMetrics(SM_CYSCREEN);
    if (height > 0) pcStore.primaryHeight = height;
    if (width * 9 > height * 16 && width < height * 3) pcStore.ultrawideShape = std::to_string(width) + ":" + std::to_string(height);
#endif
    const std::string microphone = recomp_pc_settings_microphone(launcherSettings);
    listMicrophones(microphone);
    std::uint8_t choices[RECOMP_PC_SETTING_COUNT];
    recomp_pc_settings_read(launcherSettings, pcStore, choices);
    // The rows that apply at once show what is running. Online turns the free camera
    // and CPU costumes off for the session, so those rows keep the saved choice.
    choices[RECOMP_PC_UNLOCKS] = unlockAll ? 0u : 1u;
    // Explicit env vars outrank launcher.json for live graphics rows; otherwise apply the saved choice.
    if (const char *fps_env = std::getenv("RECOMP_D3D_FPS"); fps_env != nullptr && *fps_env != '\0') {
        choices[RECOMP_PC_FPS] = recomp_pc_fps_choice(recomp_interp_parse_fps(fps_env).target_fps);
    }
    if (const char *light_env = std::getenv("RECOMP_D3D_LIGHTING"); light_env != nullptr && *light_env != '\0') {
        choices[RECOMP_PC_LIGHTING] = static_cast<std::uint8_t>(recomp_d3d_parse_lighting(light_env));
    }
    if (const char *aniso_env = std::getenv("RECOMP_D3D_ANISOTROPY"); aniso_env != nullptr && *aniso_env != '\0') {
        choices[RECOMP_PC_ANISOTROPY] = recomp_d3d_parse_anisotropy(aniso_env) != 0u ? 1u : 0u;
    }
    if (const char *shadow_env = std::getenv("RECOMP_D3D_SHADOWS"); shadow_env != nullptr && *shadow_env != '\0') {
        choices[RECOMP_PC_SHADOWS] = static_cast<std::uint8_t>(recomp_d3d_parse_shadows(shadow_env));
    }
    if (const char *gi_env = std::getenv("RECOMP_D3D_GI"); gi_env != nullptr && *gi_env != '\0') {
        choices[RECOMP_PC_GI] = static_cast<std::uint8_t>(recomp_d3d_parse_gi(gi_env));
    }
    if (!online) {
        choices[RECOMP_PC_CPU_COSTUMES] = recomp_cpu_costume_enabled() ? 1u : 0u;
        choices[RECOMP_PC_FREE_CAMERA] = recomp_free_camera_enabled() ? 1u : 0u;
    }
    recomp_combo_hud_set_life_bar_colour(choices[RECOMP_PC_LIFE_BAR], recomp_pc_settings_custom_life_bar(launcherSettings));
    recomp_hit_voice_set_choice(choices[RECOMP_PC_HIT_VOICES]);
    recomp_ko_replay_set_enabled(choices[RECOMP_PC_KO_REPLAY] == 1u);
    recomp_hold_feedback_set_enabled(hudScopeEnabled(choices[RECOMP_PC_HOLD_FEEDBACK], online));
    recomp_combo_hud_set_choice(choices[RECOMP_PC_FIGHT_HUD]);
    recomp_jukebox_toast_set_enabled(choices[RECOMP_PC_JUKEBOX_TOAST] == 1u);
    recomp_select_memory_set_enabled(!scriptedInputOnly && choices[RECOMP_PC_REMEMBER_PICKS] == 1u);
    recomp_sparring_dummy_set_online(online);
    recomp_sparring_dummy_set_enabled(choices[RECOMP_PC_SPARRING_DUMMY] == 1u);
    recomp_sparring_record_set_loop(choices[RECOMP_PC_DUMMY_PLAYBACK] == 1u);
    recomp_vs_cpu_set_online(online);
    recomp_vs_cpu_set_level(choices[RECOMP_PC_VERSUS_CPU]);
    applyStageSelect(choices[RECOMP_PC_STAGE_SELECT]);
    recomp_input_host_set_keyboard_port(choices[RECOMP_PC_KEYBOARD_PORT]);
    recomp_input_host_set_socd(choices[RECOMP_PC_SOCD]);
    recomp_input_host_set_stick_deadzone(RECOMP_PC_DEADZONES[choices[RECOMP_PC_STICK_DEADZONE]]);
    recomp_combo_hud_set_frame_data(hudScopeEnabled(choices[RECOMP_PC_FRAME_DATA], online));
    /* Host text over a rollback fight: no guest state, so it applies at once, online too. */
    recomp_netplay_stats_set_enabled(choices[RECOMP_PC_NETPLAY_STATS] == 1u);
    recomp_netplay_session_set_delay_choice(choices[RECOMP_PC_NETPLAY_DELAY]);
    recomp_voice_capture_set_device(microphone.c_str());
    recomp_voice_capture_set_chat(choices[RECOMP_PC_VOICE_CHAT]);
    recomp_live_voice_set_volume(choices[RECOMP_PC_CHAT_VOLUME] * RECOMP_PC_CHAT_VOLUME_STEP);
    recomp_live_chat_set_placement(choices[RECOMP_PC_TEXT_CHAT]);
    const RecompPcSettingsHost host{pcSettingChanged, pcSettingsClosed, nullptr,
        recomp_fight_menu_plate, recomp_fight_menu_title, recomp_fight_menu_text,
        recomp_fight_menu_description, recomp_fight_menu_buttons, recomp_fight_menu_sound, pcPadName, pcMicrophone,
        recomp_extras_import_confirm, recomp_extras_import_status, recomp_input_host_step_port};
    recomp_pc_settings_install(&host, choices);
    // The renderer may not have a window yet; it keeps the mode until it has one.
    recomp_d3d_presenter_set_display_mode(choices[RECOMP_PC_DISPLAY_MODE]);
    recomp_pc_settings_set_live(RECOMP_PC_DISPLAY_MODE, true);
    for (unsigned s : kPcOverridable) pcSettingChanged(s, choices[s], nullptr);
    std::fill(std::begin(pcEdited), std::end(pcEdited), false);
    // The row is on or off; the variable can also ask for 2x to 8x.
    if (const char *level = std::getenv("RECOMP_D3D_ANISOTROPY"); level != nullptr && *level != '\0')
        recomp_d3d_presenter_set_anisotropy(recomp_d3d_parse_anisotropy(level));
    const RecompButtonConfigHost rebind{recomp_rebind_name, recomp_rebind_label, recomp_rebind_listen,
        recomp_rebind_listening, recomp_rebind_reset, recomp_rebind_save, hostPadName,
        recomp_input_host_keyboard_port, rebindConfirmLabel};
    recomp_button_config_install(&rebind);
    // Both renderers rebuild their targets live (applyQuality in each presenter).
    const bool quality = recomp_d3d_presenter_quality_live();
    for (unsigned setting : {RECOMP_PC_RESOLUTION, RECOMP_PC_MSAA, RECOMP_PC_SMAA, RECOMP_PC_SHARPEN, RECOMP_PC_DLAA})
        recomp_pc_settings_set_live(setting, quality);
    /* Synctest and Loopback compare whole runs against themselves: no
       per-player HUD colour or voices there. */
    if (online) {
        recomp_combo_hud_set_enabled(false);
        recomp_combo_hud_set_life_bar_colour(0u, 0u);
        recomp_hit_voice_set_choice(0u);
        recomp_hold_feedback_set_enabled(false);
        recomp_combo_hud_set_frame_data(false);
        // A change to these rows waits for the next start, and pcSettingChanged leaves them alone.
        for (unsigned setting : {RECOMP_PC_FIGHT_HUD, RECOMP_PC_LIFE_BAR, RECOMP_PC_HIT_VOICES,
                 RECOMP_PC_FRAME_DATA, RECOMP_PC_HOLD_FEEDBACK})
            recomp_pc_settings_set_live(setting, false);
    }
}

/* The fight pause menu's PHOTO MODE and QUICK SETTINGS: the free camera and
   the PC Settings page, the way their modules already know them. */
static bool fightPhotoAvailable() { return recomp_free_camera_available(); }
static void fightPhotoEnter(uint32_t port) { recomp_free_camera_enter_photo(true, port); }
static bool fightQuickOpen() { return recomp_pc_settings_quick_open(); }
static void fightQuickInput() { recomp_pc_settings_quick_input(); }
static void fightQuickDraw() { recomp_pc_settings_quick_draw(); }
static bool fightQuickActive() { return recomp_pc_settings_quick_active(); }
static void fightQuickClose() { recomp_pc_settings_quick_close(); }

/* Dedication card shown each time the staff roll starts, unless the PC
   SETTINGS row hides it. The BMP is a private input named by
   RECOMP_DEDICATION_CARD. Music table entry 17 (0x6a0c3c, "Staffroll") points
   at its track's file name at +8; the guest's first read of that entry in an
   AFS archive starts the roll. */
static std::vector<std::uint32_t> cardPixels;
static std::uint32_t cardWidth, cardHeight;
static std::map<std::string, std::uint64_t> staffrollOffsets; // per archive; 0 if absent
static bool cardPending;

// 24- or 32-bit uncompressed BMP to top-down opaque BGRA.
static bool loadCard(const char *path)
{
    std::ifstream file(path, std::ios::binary);
    const std::vector<unsigned char> b{std::istreambuf_iterator<char>(file), {}};
    if (b.size() < 54u || b[0] != 'B' || b[1] != 'M') return false;
    const auto u32 = [&](std::size_t at) {
        return static_cast<std::uint32_t>(b[at] | b[at + 1] << 8 | b[at + 2] << 16) |
            static_cast<std::uint32_t>(b[at + 3]) << 24;
    };
    const std::uint32_t data = u32(10u), width = u32(18u), bits = b[28] | b[29] << 8;
    const auto rawHeight = static_cast<std::int32_t>(u32(22u));
    const std::uint32_t height = rawHeight < 0 ? 0u - static_cast<std::uint32_t>(rawHeight)
                                               : static_cast<std::uint32_t>(rawHeight);
    if (width == 0u || height == 0u || width > 4096u || height > 4096u ||
        (bits != 24u && bits != 32u) || u32(30u) != 0u) return false;
    const std::size_t stride = (width * bits / 8u + 3u) & ~3u;
    if (data > b.size() || stride * height > b.size() - data) return false;
    cardPixels.resize(static_cast<std::size_t>(width) * height);
    for (std::uint32_t y = 0; y < height; ++y) {
        const unsigned char *row = &b[data + stride * (rawHeight < 0 ? y : height - 1u - y)];
        for (std::uint32_t x = 0; x < width; ++x, row += bits / 8u)
            cardPixels[static_cast<std::size_t>(y) * width + x] =
                0xff000000u | row[2] << 16 | row[1] << 8 | row[0];
    }
    cardWidth = width;
    cardHeight = height;
    return true;
}

// Offset of a named entry from the AFS archive's own directory; zero if absent.
static std::uint64_t afsEntryOffset(const char *path, const char *name)
{
    std::ifstream file(path, std::ios::binary);
    std::uint32_t header[2]{};
    if (!file.read(reinterpret_cast<char *>(header), sizeof header) ||
        header[0] != 0x00534641u || header[1] == 0u || header[1] > 65536u) return 0u;
    std::vector<std::uint32_t> toc(header[1] * 2u + 2u);
    if (!file.read(reinterpret_cast<char *>(toc.data()), toc.size() * 4u)) return 0u;
    std::vector<char> names(header[1] * 48u);
    if (toc[header[1] * 2u] == 0u || toc[header[1] * 2u + 1u] < names.size() ||
        !file.seekg(toc[header[1] * 2u]) || !file.read(names.data(), names.size())) return 0u;
    for (std::uint32_t i = 0; i < header[1]; ++i)
        if (std::strncmp(&names[i * 48u], name, 32u) == 0) {
            std::error_code error;
            const auto size = std::filesystem::file_size(std::filesystem::u8path(path), error);
            char key[1024];
            std::uint64_t served;
            if (!error && recomp_mod_key(recomp_disc_root_path, path, key, sizeof key) &&
                recomp_mod_entry_offset(key, size, i, &served)) return served;
            return toc[i * 2u];
        }
    return 0u;
}

static void noteRead(const char *hostPath, std::uint64_t offset)
{
    const std::size_t length = std::strlen(hostPath);
    if (cardPixels.empty() || length < 4u || _stricmp(hostPath + length - 4u, ".afs") != 0) return;
    const auto [entry, added] = staffrollOffsets.try_emplace(hostPath, 0u);
    if (added) entry->second = afsEntryOffset(hostPath,
        reinterpret_cast<const char *>(recomp_memory(*recomp_memory_u32(0x006a0c44u), 32u)));
    if (entry->second != 0u && offset == entry->second &&
        recomp_pc_settings_choice(RECOMP_PC_DEDICATION) == 0u) cardPending = true;
}

/* --story-finale debug shortcut: every live Story CPU is held at 1 life, and
   the first CPU KO sets the stage to 5 so the game's own advance loads the
   final fight. Measured on this image's Kasumi Story: mode 0x87cfa0 is 3,
   stage 0x8783ec runs 0..6 with Tengu last, and each side's block (stride
   0x94) keeps its human flag at 0x87ae30 and 16-bit life (300 at Normal; 320
   between fights) at 0x87ae54. Changing either during fight setup crashed. */
static bool storyFinale;

/* --precompile-shaders fills the shader cache and exits; see precompileBootShaders. */
static bool precompileShaders;

static void applyStoryFinale()
{
    static bool fightLive;
    if (*recomp_memory(0x0087cfa0u, 1u) != 3u) {
        fightLive = false;
        return;
    }
    for (std::uint32_t side = 0; side < 2u; ++side) {
        if (*recomp_memory(0x0087ae30u + side * 0x94u, 1u) != 0u) continue;
        std::uint8_t *life = recomp_memory(0x0087ae54u + side * 0x94u, 2u);
        const auto value = static_cast<std::int16_t>(life[0] | life[1] << 8);
        if (value >= 1 && value <= 300) fightLive = true;
        if (value >= 2 && value <= 300) {
            life[0] = 1u;
            life[1] = 0u;
        } else if (value == 0 && fightLive) {
            fightLive = false;
            std::uint8_t *stage = recomp_memory(0x008783ecu, 1u);
            if (*stage < 5u) *stage = 5u;
        }
    }
}

// Any pad button or key held now, ignoring thumbsticks and light trigger pressure.
static bool anyButtonHeld()
{
    if (scriptedInputOnly) return false;
    for (std::uint32_t port = 0; port < RECOMP_INPUT_PORT_COUNT; ++port) {
        RecompInputGamepad pad{};
        if (!recomp_input_host_sample(port, &pad)) continue;
        if (pad.buttons != 0u) return true;
        for (const std::uint8_t analog : pad.analog_buttons)
            if (analog >= 0x80u) return true;
    }
    return false;
}

/* Holds the guest at a Swap: 1.5 s fade in, hold, 1.5 s fade out over 10 s.
   A new button press starts the fade out early; one held from the fight must
   be released first. */
static void showCard()
{
    using namespace std::chrono;
    constexpr auto fade = milliseconds(1500), total = milliseconds(10000);
    const float aspect = (recomp_kernel_video_flags() & 0x00010000u) != 0u
        ? recomp_kernel_widescreen_aspect() : 4.0f / 3.0f;
    std::fprintf(stderr, "recomp runner: staff roll starts; dedication card shown\n");
    // Guest time stops for the card, so the output pump must not play past it.
    recomp_dsound_output_lock();
    const auto start = steady_clock::now();
    steady_clock::duration end = total;
    bool held = true;
    for (auto next = start;;) {
        const auto elapsed = steady_clock::now() - start;
        const bool pressed = anyButtonHeld();
        // Fade out from the current level: as long as the fade in took so far.
        if (pressed && !held) end = std::min(end, elapsed + std::min<steady_clock::duration>(elapsed, fade));
        held = pressed;
        if (elapsed >= end) break;
        const auto edge = std::min<steady_clock::duration>(elapsed, end - elapsed);
        const auto level = static_cast<std::uint8_t>(edge >= fade ? 255 : 255 * edge / fade);
        recomp_d3d8_present_card(cardPixels.data(), cardWidth, cardHeight, aspect, level);
        next += microseconds(16667);
        recomp_d3d_sleep_until(duration_cast<nanoseconds>(next.time_since_epoch()).count());
    }
    recomp_xapi_hold_time(static_cast<std::uint64_t>(
        duration_cast<nanoseconds>(steady_clock::now() - start).count()));
    recomp_dsound_output_unlock();
}

/* Xbox Live switches the run between offline and online at the player's logon
   and logoff (docs/xbox-live.md). The guest reports those from its XOnline
   calls; the frame's present applies them, where the clocks and hooks can
   change. Loopback and synctest runs keep the online mode from boot. */
static std::atomic<bool> onlineRequested{false};
static bool liveSwitchable;    /* Live can log on and off in this run */
static bool frameClockWanted;  /* RECOMP_FRAME_CLOCK allows frame-locked time */

static void requestOnline(bool online)
{
    onlineRequested.store(online, std::memory_order_relaxed);
}

static void setOnlineMode(bool online)
{
    onlineApplied = online;
    const bool frameClock = (frameClockWanted || liveSwitchable) && online;
    if (frameClock != recomp_xapi_frame_clock_enabled()) {
        recomp_xapi_frame_clock_set_enabled(frameClock);
        // Restart the refresh grid on the new clock: the frame clock then wakes
        // vblank waiters at each frame's end on both players, not at a host phase.
        recomp_d3d_vblank_reset();
    }
    // An asynchronous read already under way finishes as it began; the mode applies to later reads.
    recomp_kernel_file_set_synchronous_reads(online);
    recomp_dsound_buffer_set_frame_clock(online);
    // A Live fight needs both players' guest state to agree.
    recomp_free_camera_set_online(online);
    recomp_cpu_costume_set_online(online);
    recomp_extra_costumes_set_online(online);
    recomp_live_costumes_set_online(online);
    recomp_select_memory_set_online(online);
    recomp_stage_select_set_online(online);
    recomp_sparring_dummy_set_online(online);
    recomp_vs_cpu_set_online(online);
    recomp_ko_replay_set_online(online);
    // Frame data and hold feedback follow the player's Off / Sparring / Always scope.
    recomp_hold_feedback_set_online(online);
    recomp_combo_hud_set_frame_data_online(online);
    applyHudScopes(online);
    // The Jukebox plays over the game and changes its music: offline only, and off its menu entry online.
    recomp_jukebox_set_online(online);
    recomp_jukebox_toast_set_online(online);
    recomp_menu_quit_set_jukebox(online ? nullptr : recomp_jukebox_request_page);
    // Online, those rows apply when Live leaves DOA ONLINE, or at the next start
    // for a run that stays online; offline they apply at once.
    for (unsigned setting : {RECOMP_PC_CPU_COSTUMES, RECOMP_PC_FREE_CAMERA,
                            RECOMP_PC_JUKEBOX_TOAST, RECOMP_PC_REMEMBER_PICKS,
                            RECOMP_PC_VERSUS_CPU}) {
        recomp_pc_settings_set_live(setting, !online);
        recomp_pc_settings_set_after_online(setting, online && liveSwitchable);
    }
}

// A synctest or rollback replay rewinds the guest but not the page over the paused fight.
static bool fightQuickAvailable() { return !onlineApplied; }

static void applyOnlineSwitch()
{
    // Never inside a Live fight's session: its snapshots carry the clock state.
    if (!liveSwitchable || recomp_live_rollback_active()) return;
    const bool online = onlineRequested.load(std::memory_order_relaxed);
    if (online == onlineApplied) return;
    setOnlineMode(online);
    if (online) recomp_host_notice_online(recomp_host_monotonic_ms_u64());
    std::fprintf(stderr, "recomp runner: %s\n",
        online ? "logged on to DOA ONLINE: online mode on" : "left DOA ONLINE: online mode off");
}

/* Ends a scripted run at its --stop-on-milestone; see milestones.h. */
static void stopAtMilestone(const char *milestone)
{
    if (milestone != nullptr) recomp_stop(0, "milestone:%s", milestone);
}

/* --input-from-menu: START and A by turns open the main menu, past whatever
   dialogs the saves bring up, and the input schedule counts its polls from
   there. The pause rides in inputPulses, so a SyncTest rewind restores it. */
static void openMenu(std::uint32_t frame)
{
    if (!inputPulses.paused) return;
    if (recomp_game_progress() == RECOMP_GAME_PROGRESS_MENU) inputPulses.paused = false;
    else if (frame % 64u == 0u) recomp_input_pulse_source_press_buttons(&inputPulses, RECOMP_INPUT_BUTTON_START);
    else if (frame % 64u == 32u) recomp_input_pulse_source_press_analog(&inputPulses, RECOMP_INPUT_ANALOG_A);
}

static void onSwap(std::uint32_t frame)
{
    stopAtMilestone(recomp_milestones_frame(frame));
    openMenu(frame);
    applyOnlineSwitch();
    recomp_ko_replay_frame(); // steers the replay before hit_voice listens to it
    if (recomp_hit_voice_wants_hints()) {
        int32_t mixVolumeDb = -1000;
        float mixWetSend = 0.45f;
        bool mixMuted = false;
        RecompDsoundSpatialHint spatialHint{};
        recomp_dsound_buffer_hit_voice_hints(&mixVolumeDb, &mixWetSend, &mixMuted, &spatialHint);
        recomp_hit_voice_set_mix_hint(mixVolumeDb, mixWetSend, mixMuted);
        recomp_hit_voice_set_spatial_hint(&spatialHint.hrtf, spatialHint.dry, spatialHint.wet,
            spatialHint.speakers, spatialHint.valid);
    }
    recomp_hit_voice_frame();
    recomp_jukebox_pump();
    recomp_extras_import_pump();
    recomp_unlock_profile_frame(unlockAll);
    if (storyFinale) applyStoryFinale();
    recomp_netplay_session_on_swap();
    if (frame % 60u == 0u) {
        char details[64], state[128];
        recomp_game_presence(details, sizeof details, state, sizeof state);
        recomp_discord_presence_set(details, state);
    }
    const std::uint64_t voice_now = recomp_host_monotonic_ms_u64();
    recomp_xvoice_pump(voice_now);
    recomp_dsound_streams_pump(voice_now);
    recomp_live_voice_pump(voice_now);
    recomp_xvoice_poll_mute_key(recomp_input_keyboard_poll_key(0x76u), recomp_input_keyboard_text_wanted());
    recomp_live_chat_frame();
    recomp_host_notice_frame(voice_now);
    recomp_stage_variant_hud_on_frame();
    recomp_sparring_record_frame(padRebindActive() && !recomp_synctest_enabled());
    recomp_overlay_stage_select_on_frame();
    updateButtonPrompts(true);
    if (!cardPending) return;
    cardPending = false;
    showCard();
}

static void saveInputPulses(void *state)
{
    std::memcpy(state, &inputPulses, sizeof inputPulses);
}

static void restoreInputPulses(const void *state)
{
    std::memcpy(&inputPulses, state, sizeof inputPulses);
}

static void onFrameBoundary(std::uint32_t frame)
{
    /* A snapshot from before the main fiber exists cannot be restored. */
    if (recomp_fiber_adapter_model()->current_handle == 0u) return;
    const RecompSyncTestResult result = recomp_synctest_frame(frame);
    if (result == RECOMP_SYNCTEST_MISMATCH) recomp_stop(2, "synctest:mismatch");
    if (result == RECOMP_SYNCTEST_SKIP) recomp_stop(3, "synctest:skip");
    if (result == RECOMP_SYNCTEST_MATCH) stopAtMilestone(recomp_milestones_synctest_match(frame));
    if (result == RECOMP_SYNCTEST_MATCH && !recomp_synctest_loop())
        recomp_stop(0, "synctest:match");
}

static const doaxbv::XbeParseResult *xbe;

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

/* --precompile-shaders fills RECOMP_SHADER_CACHE with every boot draw shader
   and exits, with no window and no GPU device: tools/build_game.py runs it
   after building, so the first launch finds them compiled. Only the loaded
   executable is needed, because the boot programs' tokens are its static
   data. */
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
    const auto start = std::chrono::steady_clock::now();
    const unsigned compiled = d3d_backend_precompile_boot_shaders(&config);
    std::fprintf(stderr, "recomp runner: precompiled %u draw shaders (%u boot programs) into %s in %lld ms\n",
        compiled, config.program_count, folder,
        static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start).count()));
    return compiled == 0u ? 1 : 0;
}

static void bootGuest();

int main(int argc, char **argv)
{
#ifdef _WIN32
    // The launcher is PerMonitorV2; without this Windows scales a 4K window down to the virtual size.
    using SetDpiContext = BOOL(WINAPI *)(DPI_AWARENESS_CONTEXT);
    const auto setDpiContext = reinterpret_cast<SetDpiContext>(
        GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetProcessDpiAwarenessContext"));
    if (!setDpiContext || !setDpiContext(reinterpret_cast<DPI_AWARENESS_CONTEXT>(-4))) SetProcessDPIAware();
#endif
    recomp_install_host_diagnostics();
    recomp_d3d_frame_breakdown = recomp_kernel_thread_times;
    std::string xbePath, discRoot, expectStop, milestoneLog;
    recomp_rebind_load(); // before the first pad sample
    recomp_input_pulse_source_init(&inputPulses, recomp_input_host_sample, 0u);
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--input-script-only") {
            scriptedInputOnly = true;
            inputPulses.base = nullptr;
            continue;
        }
        if (argument == "--input-from-menu") {
            inputPulses.paused = true;
            continue;
        }
        if (argument == "--story-finale") {
            storyFinale = true;
            continue;
        }
        if (argument == "--no-unlock-all") {
            unlockAll = false;
            continue;
        }
        if (argument == "--precompile-shaders") {
            precompileShaders = true;
            continue;
        }
        if (argument == "--skip-intro") {
            recomp_skip_intro = true;
            continue;
        }
        if (argument == "--input-start-pulse-at" && i + 1 < argc) {
            const std::string value = argv[++i];
            std::uint64_t poll = 0u;
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), poll);
            if (parsed.ec != std::errc() || parsed.ptr != value.data() + value.size() ||
                !recomp_input_pulse_source_add_poll(&inputPulses, poll)) {
                std::cerr << "recomp runner: invalid Start poll or too many pulses\n";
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
                std::cerr << "recomp runner: invalid A poll or too many pulses\n";
                return 64;
            }
            continue;
        }
        if (argument == "--input-buttons-pulse-at" && i + 2 < argc) {
            const std::string value = argv[++i], maskValue = argv[++i];
            std::uint64_t poll = 0u;
            std::uint16_t mask = 0u;
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), poll);
            const auto parsedMask = std::from_chars(maskValue.data(), maskValue.data() + maskValue.size(), mask);
            if (parsed.ec != std::errc() || parsed.ptr != value.data() + value.size() ||
                parsedMask.ec != std::errc() || parsedMask.ptr != maskValue.data() + maskValue.size() ||
                mask == 0u || (mask & 0xff00u) != 0u ||
                !recomp_input_pulse_source_add_buttons_poll(&inputPulses, poll, mask)) {
                std::cerr << "recomp runner: invalid button poll/mask or too many pulses\n";
                return 64;
            }
            continue;
        }
        if (argument == "--input-analog-pulse-at" && i + 2 < argc) {
            const std::string value = argv[++i], indexValue = argv[++i];
            std::uint64_t poll = 0u;
            std::uint32_t index = 0u;
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), poll);
            const auto parsedIndex = std::from_chars(indexValue.data(), indexValue.data() + indexValue.size(), index);
            if (parsed.ec != std::errc() || parsed.ptr != value.data() + value.size() ||
                parsedIndex.ec != std::errc() || parsedIndex.ptr != indexValue.data() + indexValue.size() ||
                index >= RECOMP_INPUT_ANALOG_BUTTON_COUNT ||
                !recomp_input_pulse_source_add_analog_poll(&inputPulses, poll,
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
        if (argument == "--stop-on-milestone" && i + 1 < argc) {
            if (!recomp_milestones_stop_on(argv[++i])) {
                std::cerr << "recomp runner: unknown milestone or bad count: " << argv[i] << '\n';
                return 64;
            }
            continue;
        }
        if ((argument != "--xbe" && argument != "--disc-root" &&
             argument != "--expect-stop" && argument != "--milestone-log") || i + 1 >= argc) {
            std::cerr << "usage: recomp_program_runner --xbe <path> [--disc-root <path>]"
                " [--expect-stop <id>] [--milestone-log <path>]"
                " [--input-start-pulse-at <poll>] [--input-a-pulse-at <poll>]"
                " [--input-buttons-pulse-at <poll> <decimal-mask>]"
                " [--input-analog-pulse-at <poll> <button-index>]"
                " [--input-analog-pulse-every <first-poll> <period> <last-poll> <button-index>]"
                " [--input-script-only] [--input-from-menu] [--story-finale] [--skip-intro] [--no-unlock-all]"
                " [--precompile-shaders] [--stop-on-milestone <name>[:<count>]]\n";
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
    guestRam = recomp_guest_window_allocate(RECOMP_XBOX_RAM_SIZE + XBOX_STAGE_SCRATCH_SIZE, &guestRamWriteWatch);
    if (guestRam == nullptr) {
        std::cerr << "recomp runner: guest RAM allocation at 0x" << std::hex << XBOX_RAM_HOST_BASE << " failed\n";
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
    recomp_stage_select_atlas_set_disc_root(recomp_disc_root_path);
    static const std::string netplayDigest = installMods(discRoot);
    recomp_texture_pack_configure(textureFolder());
    recomp_playstation_buttons_configure(textureFolder(), glyphFolder());
    // NVIDIA's DLLs, which the player downloads: dlss/, beside mods/ and textures/.
    recomp_pc_settings_offer_dlaa(recomp_d3d_presenter_offer_dlaa(
        (std::filesystem::u8path(privateFolder()).parent_path() / "dlss").u8string().c_str()));
    recomp_netplay_session_init({discPath, netplayDigest.c_str(), &inputPulses, scriptedInputOnly, guestRam,
        std::filesystem::u8path(privateFolder()) / "play-logs"});
    recomp_netplay_session_start_live();
    bootGuest();
}

static void bootGuest()
{
    if (!recomp_save_initialize(recomp_disc_root_path)) {
        std::cerr << "recomp runner: save recovery failed; guest not started\n";
        std::exit(2);
    }
    static RecompMemoryRegion regions[2];
    regions[0] = {0u, RECOMP_XBOX_RAM_SIZE, guestRam};
    regions[1] = {XBOX_STAGE_SCRATCH_BASE, XBOX_STAGE_SCRATCH_SIZE, guestRam + XBOX_STAGE_SCRATCH_BASE};
    recomp_runtime_init(regions, 2u, nullptr, 0u, nullptr, 0u);
    recomp_runtime_set_lookup(recomp_program_lookup);
    if (!recomp_netplay_session_read_env()) {
        std::cerr << "recomp runner: RECOMP_ROLLBACK must be loopback, with decimal frame counts and "
                  << "a lag of at most " << RECOMP_ROLLBACK_WINDOW << " frames\n";
        std::exit(1);
    }
    const bool rollbackEnabled = recomp_netplay_session_enabled();
    const bool live = recomp_netplay_session_live();
    recomp_d3d_frame_boundary_hook = nullptr;
    recomp_kernel_profile_mutation_hook = nullptr;
    recomp_xapi_frame_clock_set_enabled(false);
    recomp_kernel_file_set_synchronous_reads(false);
    recomp_dsound_buffer_set_frame_clock(false);
    recomp_xapi_frame_clock_set_live(live);
    recomp_xapi_frame_clock_reset(); // a boot starts guest time at zero
    if (recomp_synctest_enabled() || rollbackEnabled) {
        frameClockWanted = recomp_xapi_frame_clock_wanted();
        // Page snapshots cover the game's 64 MB, and the memory above it as far as big_xpr has placed models.
        recomp_synctest_set_guest_ram(guestRam, RECOMP_XBOX_RAM_SIZE, guestRamWriteWatch);
        recomp_synctest_install_default_modules();
        if (!rollbackEnabled) {
            recomp_synctest_set_extra_state(sizeof inputPulses, saveInputPulses, restoreInputPulses);
            recomp_d3d_frame_boundary_hook = onFrameBoundary;
        }
    }
    recomp_input_adapter_reset();
    recomp_input_host_set_pad_rebind_predicate(padRebindActive);
    recomp_input_adapter_set_source(sampleInput);
    recomp_d3d_present_hook = onSwap;
    recomp_d3d_overlay_hooks[RECOMP_D3D_OVERLAY_PERF] = [](const RecompD3dPresenterTarget *target) {
        recomp_perf_overlay(target, recomp_d3d_presenter_output_fps());
    };
    recomp_d3d_overlay_hooks[RECOMP_D3D_OVERLAY_NETPLAY] = recomp_netplay_stats_overlay;
    recomp_netplay_session_install();
    /* Live switches at the player's logon: the run starts offline, with the
       mods the player chose, until the game logs on. A Loopback or synctest
       session stays online for the whole run. */
    liveSwitchable = live;
    const bool online = (rollbackEnabled || recomp_synctest_enabled()) && !live;
    if (liveSwitchable) recomp_live_online_hook = requestOnline;
    onlineRequested.store(online, std::memory_order_relaxed);
    /* The free camera and the scene freeze run only with RECOMP_FREE_CAMERA=1,
       and never online; off, input samples and task switches go unhooked.
       Random CPU costumes are off online too, where both games must agree. */
    recomp_free_camera_install(online);
    recomp_cpu_costume_install(online);
    recomp_costume_inject_install();
    /* Christie plays once tools/import_christie.py has put her files in private/christie (installMods). */
    recomp_christie_set_enabled(true);
    /* Scripted isolated runs leave private/last-picks.json untouched while still reading launcher.json. */
    recomp_select_memory_install(scriptedInputOnly ? nullptr : (privateFolder() + "/last-picks.json").c_str(), online);
    recomp_language_settings_install(recomp_disc_root_path, online);
    installHitVoices();
    recomp_ko_replay_install(online);
    recomp_unlock_profile_reset();
    recomp_runner_assets_reset();
    recomp_big_xpr_reset();
    recomp_multi_cloth_reset();
    recomp_fighter_props_reset();
    recomp_christie_install_assets();
    recomp_extra_costumes_install();
    recomp_live_costumes_install();
    recomp_combo_hud_install();
    recomp_game_hud_text_install();
    recomp_hold_feedback_install();
    installPcSettings(online);
    setOnlineMode(online); /* before the Jukebox install, which applies the saved assignments */
    recomp_jukebox_install(online);
    /* PHOTO MODE leaves photo mode to the pause menu; QUICK SETTINGS is page
       19 over the paused fight. Both entries exist offline only. */
    recomp_free_camera_set_photo_exit(recomp_fight_menu_reopen_pause);
    const RecompFightMenuHost fightMenu{fightPhotoAvailable, fightPhotoEnter, fightQuickOpen,
        fightQuickInput, fightQuickDraw, fightQuickActive, fightQuickClose, fightQuickAvailable};
    recomp_fight_menu_install(&fightMenu);
    staffrollOffsets.clear();
    recomp_menu_quit_set_pc_settings(recomp_pc_settings_request_page);
    recomp_menu_quit_install();
    /* Without the categories the main menu keeps the game's own one-row list. */
    const char *categories = std::getenv("RECOMP_MENU_CATEGORIES");
    if (categories == nullptr || std::strcmp(categories, "0") != 0)
        recomp_menu_categories_install(recomp_menu_picture_palette());
    recomp_live_tv_ui_install(recomp_menu_picture_palette());
    if (!recomp_fighter_props_install(recomp_disc_root_path))
        std::fprintf(stderr, "recomp runner: Helena's hand props are unavailable; "
                             "added costumes show without them\n");
    if (const char *card = std::getenv("RECOMP_DEDICATION_CARD"); card != nullptr && *card != '\0') {
        if (loadCard(card)) recomp_kernel_read_hook = noteRead;
        else std::fprintf(stderr, "recomp runner: dedication card is not a 24/32-bit BMP; skipped\n");
    }
    if (!scriptedInputOnly) recomp_input_adapter_set_feedback_sink(recomp_netplay_session_set_vibration);
#ifdef _WIN32
    /* Guest frame waits that lost a 15.6 ms scheduler tick dropped frames on
       a power-managed handheld (issue #69): ask for a 1 ms tick, keep Windows
       from throttling the process, and run the game thread above normal. */
    timeBeginPeriod(1u);
    PROCESS_POWER_THROTTLING_STATE throttling{PROCESS_POWER_THROTTLING_CURRENT_VERSION,
        PROCESS_POWER_THROTTLING_EXECUTION_SPEED, 0u};
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &throttling, sizeof throttling);
    // Separate call: Windows 10 rejects the Windows 11 timer flag.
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
    std::atexit(recomp_jukebox_shutdown);
    std::atexit(recomp_costume_picture_shutdown);
    recomp_watchdog_start();
    recomp_runtime.registers.esp = XBOX_STARTUP_STACK_TOP;
    std::fprintf(stderr, "recomp runner: entry=0x%08x image_end=0x%08x native-d3d8-dsound\n",
        xbe->metadata.selectedEntryPoint,
        static_cast<unsigned>(xbe->metadata.header.baseAddress + xbe->metadata.header.sizeImage));
    recomp_runtime.registers.esp -= 4u;
    *recomp_memory_u32(recomp_runtime.registers.esp) = 0u;
    recomp_dispatch_indirect_site(xbe->metadata.selectedEntryPoint,
        XBOX_STARTUP_STACK_TOP, __FILE__, __LINE__);
    recomp_kernel_run_threads();
    recomp_stop(0, "program-returned");
}
