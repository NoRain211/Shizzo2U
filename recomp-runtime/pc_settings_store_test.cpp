// SPDX-License-Identifier: GPL-3.0-or-later
#include "pc_settings_store.h"
#include "combo_hud.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>

namespace {

int fails = 0;

void expect(const char *what, bool ok)
{
    if (!ok) {
        std::fprintf(stderr, "FAIL pc settings store: %s\n", what);
        ++fails;
    }
}

void write(const std::string &path, const std::string &text)
{
    std::ofstream(path, std::ios::binary | std::ios::trunc) << text;
}

std::string read(const std::string &path)
{
    std::ifstream in(path, std::ios::binary);
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

} // namespace

int main()
{
    const auto folder = std::filesystem::temp_directory_path() / "recomp_pc_settings_store_test";
    std::filesystem::create_directories(folder);
    const std::string path = (folder / "launcher.json").string();
    std::filesystem::remove(path);
    RecompPcSettingsStore store;
    store.primaryHeight = 1440;
    store.ultrawideShape = "3440:1440";
    std::uint8_t c[RECOMP_PC_SETTING_COUNT];
    std::fill(std::begin(c), std::end(c), 0xffu); // every row must be set, the profile's volumes too

    // No file: the launchers' defaults (the display's height, 8x, SMAA on, 16:9, Everything).
    expect("missing file", !recomp_pc_settings_read(path, store, c));
    expect("defaults", c[RECOMP_PC_RESOLUTION] == 3u && c[RECOMP_PC_MSAA] == 3u && c[RECOMP_PC_SMAA] == 1u &&
        c[RECOMP_PC_SHARPEN] == 0u && c[RECOMP_PC_AO] == 0u && c[RECOMP_PC_LIGHTING] == 0u &&
        c[RECOMP_PC_SCREEN] == 1u && c[RECOMP_PC_RENDERER] == 0u && c[RECOMP_PC_INTRO] == 0u &&
        c[RECOMP_PC_UNLOCKS] == 0u && c[RECOMP_PC_CPU_COSTUMES] == 0u && c[RECOMP_PC_DEDICATION] == 0u &&
        c[RECOMP_PC_FIGHT_HUD] == 3u && c[RECOMP_PC_DISPLAY_MODE] == 1u && c[RECOMP_PC_MUSIC_VOLUME] == 0u &&
        c[RECOMP_PC_EFFECTS_VOLUME] == 0u && c[RECOMP_PC_VOICE_VOLUME] == 0u &&
        c[RECOMP_PC_NETPLAY_STATS] == 0u &&
        c[RECOMP_PC_FRAME_DATA] == 0u &&
        c[RECOMP_PC_JUKEBOX_TOAST] == 1u && c[RECOMP_PC_NETPLAY_DELAY] == 0u &&
        c[RECOMP_PC_REMEMBER_PICKS] == 0u && c[RECOMP_PC_KEYBOARD_PORT] == 0u &&
        c[RECOMP_PC_FPS] == 0u && c[RECOMP_PC_VOICE_CHAT] == 0u && c[RECOMP_PC_TEXT_CHAT] == 0u &&
        c[RECOMP_PC_SPARRING_DUMMY] == 0u && c[RECOMP_PC_STAGE_SELECT] == 0u &&
        c[RECOMP_PC_VERSUS_CPU] == 0u && c[RECOMP_PC_DUMMY_PLAYBACK] == 0u &&
        c[RECOMP_PC_CHAT_VOLUME] == 4u && c[RECOMP_PC_MICROPHONE] == 0u &&
        c[RECOMP_PC_SOCD] == 0u && c[RECOMP_PC_STICK_DEADZONE] == 0u && c[RECOMP_PC_TONEMAP] == 0u);

    // A launcher's file, with keys the page does not own.
    write(path, "{\"height\":2160,\"msaa\":32,\"smaa\":false,\"sharpen\":\"medium\",\"lighting\":\"per-pixel\",\"widescreen\":true,\"screen\":\"2560:1080\","
        "\"vulkan\":true,\"vrr\":false,\"skipIntro\":true,\"surround\":true,\"unlockAll\":false,"
        "\"freeCamera\":true,\"randomCpuCostumes\":true,\"dedicationCard\":false,\"checkUpdates\":true,"
        "\"ambientOcclusion\":true,\"comboHud\":false,\"frameData\":true,"
        "\"game_source\":\"D:\\\\Games\\\\doa2.iso\",\"window\":{\"x\":1,\"y\":[2,3]}}");
    expect("read", recomp_pc_settings_read(path, store, c));
    expect("values", c[RECOMP_PC_RESOLUTION] == 4u && c[RECOMP_PC_MSAA] == 3u && c[RECOMP_PC_SMAA] == 0u &&
        c[RECOMP_PC_SHARPEN] == 2u && c[RECOMP_PC_AO] == 1u && c[RECOMP_PC_LIGHTING] == 1u &&
        c[RECOMP_PC_SCREEN] == 3u && c[RECOMP_PC_RENDERER] == 1u && c[RECOMP_PC_VRR] == 0u &&
        c[RECOMP_PC_AUDIO] == 1u && c[RECOMP_PC_INTRO] == 1u && c[RECOMP_PC_UNLOCKS] == 1u &&
        c[RECOMP_PC_CPU_COSTUMES] == 1u && c[RECOMP_PC_FREE_CAMERA] == 1u && c[RECOMP_PC_DEDICATION] == 1u &&
        c[RECOMP_PC_FIGHT_HUD] == 0u && c[RECOMP_PC_FRAME_DATA] == RECOMP_PC_HUD_ALWAYS); /* an older file's 32x and comboHud Off */
    expect("32x saves as 8x", recomp_pc_settings_write(path, store, c) &&
        read(path).find("\"msaa\":8") != std::string::npos);

    // Saving with 21:9 still chosen keeps that shape and every other key.
    c[RECOMP_PC_MSAA] = 0u;
    expect("write", recomp_pc_settings_write(path, store, c));
    std::string saved = read(path);
    expect("keeps shape", saved.find("\"screen\":\"2560:1080\"") != std::string::npos);
    expect("keeps others", saved.find("\"game_source\":\"D:\\\\Games\\\\doa2.iso\"") != std::string::npos &&
        saved.find("\"checkUpdates\":true") != std::string::npos &&
        saved.find("\"window\":{\"x\":1,\"y\":[2,3]}") != std::string::npos);
    expect("dedication", saved.find("\"dedicationCard\":false") != std::string::npos);
    expect("fight hud", saved.find("\"fightHud\":\"original\"") != std::string::npos);
    expect("frame data", saved.find("\"frameData\":\"always\"") != std::string::npos);
    expect("sharpen saved", saved.find("\"sharpen\":\"medium\"") != std::string::npos);
    expect("occlusion saved", saved.find("\"ambientOcclusion\":true") != std::string::npos);
    expect("lighting saved", saved.find("\"lighting\":\"per-pixel\"") != std::string::npos);
    expect("msaa off", saved.find("\"msaa\":1") != std::string::npos);
    expect("no temporary file", !std::filesystem::exists(path + ".tmp"));
    std::uint8_t again[RECOMP_PC_SETTING_COUNT];
    expect("round trip", recomp_pc_settings_read(path, store, again) && again[RECOMP_PC_MSAA] == 0u &&
        again[RECOMP_PC_SHARPEN] == 2u && again[RECOMP_PC_AO] == 1u &&
        again[RECOMP_PC_SCREEN] == 3u && again[RECOMP_PC_UNLOCKS] == 1u && again[RECOMP_PC_DEDICATION] == 1u &&
        again[RECOMP_PC_FRAME_DATA] == RECOMP_PC_HUD_ALWAYS);

    // CPU Costumes: No DOA1 is Random with a second key, so an older build still reads Random.
    c[RECOMP_PC_CPU_COSTUMES] = 2u;
    expect("no DOA1 saved", recomp_pc_settings_write(path, store, c) &&
        read(path).find("\"randomCpuCostumes\":true") != std::string::npos &&
        read(path).find("\"cpuDoa1Costumes\":false") != std::string::npos);
    expect("no DOA1 read", recomp_pc_settings_read(path, store, again) && again[RECOMP_PC_CPU_COSTUMES] == 2u);

    // Hold Feedback is off unless the launcher's file asked for it.
    expect("hold feedback default", c[RECOMP_PC_HOLD_FEEDBACK] == 0u);
    write(path, "{\"holdFeedback\":true}");
    expect("hold feedback read", recomp_pc_settings_read(path, store, again) && again[RECOMP_PC_HOLD_FEEDBACK] == RECOMP_PC_HUD_ALWAYS);
    again[RECOMP_PC_HOLD_FEEDBACK] = 0u;
    recomp_pc_settings_write(path, store, again);
    expect("hold feedback written", read(path).find("\"holdFeedback\":\"off\"") != std::string::npos);
    expect("hold feedback round trip", recomp_pc_settings_read(path, store, again) && again[RECOMP_PC_HOLD_FEEDBACK] == 0u);

    // Frame Data and Hold Feedback save a scope; legacy true maps to Always, false to Off.
    write(path, "{\"frameData\":false,\"holdFeedback\":true}");
    expect("legacy scopes read", recomp_pc_settings_read(path, store, again) &&
        again[RECOMP_PC_FRAME_DATA] == RECOMP_PC_HUD_OFF && again[RECOMP_PC_HOLD_FEEDBACK] == RECOMP_PC_HUD_ALWAYS);
    write(path, "{\"frameData\":\"always\",\"holdFeedback\":\"sparring\"}");
    expect("scope names read", recomp_pc_settings_read(path, store, again) &&
        again[RECOMP_PC_FRAME_DATA] == RECOMP_PC_HUD_ALWAYS && again[RECOMP_PC_HOLD_FEEDBACK] == RECOMP_PC_HUD_SPARRING);
    write(path, "{\"frameData\":\"off\",\"holdFeedback\":\"bogus\"}");
    expect("off and unknown read as off", recomp_pc_settings_read(path, store, again) &&
        again[RECOMP_PC_FRAME_DATA] == RECOMP_PC_HUD_OFF && again[RECOMP_PC_HOLD_FEEDBACK] == RECOMP_PC_HUD_OFF);
    for (std::uint8_t scope = RECOMP_PC_HUD_OFF; scope < RECOMP_PC_HUD_SCOPES; ++scope) {
        static const char *const NAMES[RECOMP_PC_HUD_SCOPES] = {"off", "sparring", "always"};
        again[RECOMP_PC_FRAME_DATA] = scope;
        again[RECOMP_PC_HOLD_FEEDBACK] = static_cast<std::uint8_t>((scope + 1u) % RECOMP_PC_HUD_SCOPES);
        recomp_pc_settings_write(path, store, again);
        const std::string text = read(path);
        expect("scope written", text.find(std::string("\"frameData\":\"") + NAMES[scope] + "\"") != std::string::npos &&
            text.find(std::string("\"holdFeedback\":\"") + NAMES[(scope + 1u) % RECOMP_PC_HUD_SCOPES] + "\"") != std::string::npos);
        std::uint8_t back[RECOMP_PC_SETTING_COUNT];
        expect("scope round trip", recomp_pc_settings_read(path, store, back) &&
            back[RECOMP_PC_FRAME_DATA] == scope && back[RECOMP_PC_HOLD_FEEDBACK] == (scope + 1u) % RECOMP_PC_HUD_SCOPES);
    }

    // A life bar colour saves by name and reads back.
    c[RECOMP_PC_LIFE_BAR] = 10u;
    recomp_pc_settings_write(path, store, c);
    expect("life bar saved", read(path).find("\"lifeBarColour\":\"blue\"") != std::string::npos);
    expect("life bar read", recomp_pc_settings_read(path, store, again) && again[RECOMP_PC_LIFE_BAR] == 10u);
    expect("custom colour default", recomp_pc_settings_custom_life_bar(path) == 0xffffffu);

    // Display mode names a window, borderless or exclusive fullscreen; anything else is borderless.
    write(path, "{\"displayMode\":\"windowed\"}");
    expect("windowed read", recomp_pc_settings_read(path, store, again) && again[RECOMP_PC_DISPLAY_MODE] == 0u);
    write(path, "{\"displayMode\":\"fullscreen\"}");
    expect("fullscreen read", recomp_pc_settings_read(path, store, again) && again[RECOMP_PC_DISPLAY_MODE] == 2u);
    write(path, "{\"displayMode\":\"bogus\"}");
    expect("unknown display mode", recomp_pc_settings_read(path, store, again) && again[RECOMP_PC_DISPLAY_MODE] == 1u);
    // What a launcher saves for DOA1U, which doa1u_runner.cpp applies.
    write(path, "{\"game\":\"doa1u\",\"displayMode\":\"windowed\",\"voiceChat\":\"on\",\"textChat\":\"float\"}");
    expect("doa1u launcher choices", recomp_pc_settings_read(path, store, again) &&
        again[RECOMP_PC_DISPLAY_MODE] == 0u && again[RECOMP_PC_VOICE_CHAT] == 1u && again[RECOMP_PC_TEXT_CHAT] == 2u);
    // Netplay Stats is a boolean beside the other flags and off unless saved on.
    write(path, "{\"netplayStats\":true}");
    expect("netplay stats read", recomp_pc_settings_read(path, store, again) && again[RECOMP_PC_NETPLAY_STATS] == 1u);
    again[RECOMP_PC_NETPLAY_STATS] = 0u;
    recomp_pc_settings_write(path, store, again);
    expect("netplay stats written", read(path).find("\"netplayStats\":false") != std::string::npos);
    write(path, "{\"netplayStats\":\"yes\"}");
    expect("unknown netplay stats is off", recomp_pc_settings_read(path, store, again) &&
        again[RECOMP_PC_NETPLAY_STATS] == 0u);
    for (std::uint8_t i = 0u; i < 3u; ++i) {
        again[RECOMP_PC_DISPLAY_MODE] = i;
        recomp_pc_settings_write(path, store, again);
        const std::string names[3] = {"\"displayMode\":\"windowed\"", "\"displayMode\":\"borderless\"",
            "\"displayMode\":\"fullscreen\""};
        expect("display mode name", read(path).find(names[i]) != std::string::npos);
        expect("display mode read", recomp_pc_settings_read(path, store, again) && again[RECOMP_PC_DISPLAY_MODE] == i);
    }
    // Sharpening saves by name; a missing or unknown one is off.
    write(path, "{\"sharpen\":\"bogus\",\"lighting\":\"bogus\"}");
    expect("unknown sharpen", recomp_pc_settings_read(path, store, again) && again[RECOMP_PC_SHARPEN] == 0u);
    expect("unknown lighting", again[RECOMP_PC_LIGHTING] == 0u);
    recomp_pc_settings_write(path, store, again);
    expect("lighting original", read(path).find("\"lighting\":\"original\"") != std::string::npos);
    for (std::uint8_t i = 0u; i < 4u; ++i) {
        again[RECOMP_PC_SHARPEN] = i;
        recomp_pc_settings_write(path, store, again);
        std::string sharpens[4] = {"\"sharpen\":\"off\"", "\"sharpen\":\"low\"", "\"sharpen\":\"medium\"",
            "\"sharpen\":\"high\""};
        expect("sharpen name", read(path).find(sharpens[i]) != std::string::npos);
        expect("sharpen read", recomp_pc_settings_read(path, store, again) && again[RECOMP_PC_SHARPEN] == i);
    }

    // Ambient occlusion is a boolean beside the launchers' other flags.
    write(path, "{\"ambientOcclusion\":false}");
    expect("occlusion off", recomp_pc_settings_read(path, store, again) && again[RECOMP_PC_AO] == 0u);
    again[RECOMP_PC_AO] = 1u;
    recomp_pc_settings_write(path, store, again);
    expect("occlusion written", read(path).find("\"ambientOcclusion\":true") != std::string::npos);

    // The Jukebox toast is on unless the file turns it off, and it round trips.
    write(path, "{\"jukeboxToast\":false}");
    expect("toast off read", recomp_pc_settings_read(path, store, again) && again[RECOMP_PC_JUKEBOX_TOAST] == 0u);
    again[RECOMP_PC_JUKEBOX_TOAST] = 1u;
    recomp_pc_settings_write(path, store, again);
    expect("toast saved", read(path).find("\"jukeboxToast\":true") != std::string::npos);
    expect("toast read", recomp_pc_settings_read(path, store, again) && again[RECOMP_PC_JUKEBOX_TOAST] == 1u);

    // Input delay is Auto unless the file asks for 0 to 8 frames, which is saved as that count.
    write(path, "{\"netplayDelay\":\"auto\"}");
    expect("delay auto read", recomp_pc_settings_read(path, store, again) && again[RECOMP_PC_NETPLAY_DELAY] == 0u);
    write(path, "{\"netplayDelay\":0}");
    expect("delay 0 read", recomp_pc_settings_read(path, store, again) && again[RECOMP_PC_NETPLAY_DELAY] == 1u);
    write(path, "{\"netplayDelay\":4}");
    expect("delay 4 read", recomp_pc_settings_read(path, store, again) && again[RECOMP_PC_NETPLAY_DELAY] == 5u);
    write(path, "{\"netplayDelay\":8}");
    expect("delay 8 read", recomp_pc_settings_read(path, store, again) && again[RECOMP_PC_NETPLAY_DELAY] == 9u);
    write(path, "{\"netplayDelay\":-1}");
    expect("delay -1 is auto", recomp_pc_settings_read(path, store, again) && again[RECOMP_PC_NETPLAY_DELAY] == 0u);
    write(path, "{\"netplayDelay\":9}");
    expect("delay 9 is auto", recomp_pc_settings_read(path, store, again) && again[RECOMP_PC_NETPLAY_DELAY] == 0u);
    write(path, "{\"netplayDelay\":\"bogus\"}");
    expect("delay bogus is auto", recomp_pc_settings_read(path, store, again) && again[RECOMP_PC_NETPLAY_DELAY] == 0u);
    again[RECOMP_PC_NETPLAY_DELAY] = 5u;
    recomp_pc_settings_write(path, store, again);
    expect("delay 4 written", read(path).find("\"netplayDelay\":4") != std::string::npos);
    again[RECOMP_PC_NETPLAY_DELAY] = 0u;
    recomp_pc_settings_write(path, store, again);
    expect("delay auto written", read(path).find("\"netplayDelay\":\"auto\"") != std::string::npos);

    // Remember Picks is off unless the file turns it on, and it round trips.
    write(path, "{\"rememberPicks\":true}");
    expect("remember picks on read", recomp_pc_settings_read(path, store, again) && again[RECOMP_PC_REMEMBER_PICKS] == 1u);
    again[RECOMP_PC_REMEMBER_PICKS] = 0u;
    recomp_pc_settings_write(path, store, again);
    expect("remember picks saved", read(path).find("\"rememberPicks\":false") != std::string::npos);
    expect("remember picks read", recomp_pc_settings_read(path, store, again) && again[RECOMP_PC_REMEMBER_PICKS] == 0u);

    // Sparring Dummy is CPU (off) unless the file turns controller 2 on, and it round trips.
    write(path, "{\"sparringDummy2P\":true}");
    expect("sparring dummy on read", recomp_pc_settings_read(path, store, again) && again[RECOMP_PC_SPARRING_DUMMY] == 1u);
    again[RECOMP_PC_SPARRING_DUMMY] = 0u;
    recomp_pc_settings_write(path, store, again);
    expect("sparring dummy saved", read(path).find("\"sparringDummy2P\":false") != std::string::npos);
    expect("sparring dummy read", recomp_pc_settings_read(path, store, again) && again[RECOMP_PC_SPARRING_DUMMY] == 0u);

    // Dummy Playback is Once unless the file asks for the loop, and it round trips.
    write(path, "{\"dummyPlaybackLoop\":true}");
    expect("dummy playback loop read", recomp_pc_settings_read(path, store, again) && again[RECOMP_PC_DUMMY_PLAYBACK] == 1u);
    again[RECOMP_PC_DUMMY_PLAYBACK] = 0u;
    recomp_pc_settings_write(path, store, again);
    expect("dummy playback saved", read(path).find("\"dummyPlaybackLoop\":false") != std::string::npos);
    expect("dummy playback read", recomp_pc_settings_read(path, store, again) && again[RECOMP_PC_DUMMY_PLAYBACK] == 0u);

    // Stage Select is Wide Hero unless the file asks for the game's own, and it round trips.
    write(path, "{\"classicStageSelect\":true}");
    expect("stage select original read", recomp_pc_settings_read(path, store, again) && again[RECOMP_PC_STAGE_SELECT] == 1u);
    again[RECOMP_PC_STAGE_SELECT] = 0u;
    recomp_pc_settings_write(path, store, again);
    expect("stage select saved", read(path).find("\"classicStageSelect\":false") != std::string::npos);
    expect("stage select read", recomp_pc_settings_read(path, store, again) && again[RECOMP_PC_STAGE_SELECT] == 0u);

    // Versus CPU is Options (0) unless the file asks for Level 1..8, saved as that integer.
    write(path, "{\"versusCpuLevel\":\"options\"}");
    expect("versus cpu options read", recomp_pc_settings_read(path, store, again) && again[RECOMP_PC_VERSUS_CPU] == 0u);
    for (std::uint8_t level = 1u; level <= 8u; ++level) {
        write(path, "{\"versusCpuLevel\":" + std::to_string(level) + "}");
        expect("versus cpu level read", recomp_pc_settings_read(path, store, again) &&
            again[RECOMP_PC_VERSUS_CPU] == level);
    }
    for (const char *other : {"{\"versusCpuLevel\":0}", "{\"versusCpuLevel\":-1}",
             "{\"versusCpuLevel\":9}", "{\"versusCpuLevel\":\"bogus\"}", "{\"versusCpuLevel\":true}"}) {
        write(path, other);
        again[RECOMP_PC_VERSUS_CPU] = 5u;
        expect("versus cpu invalid is options", recomp_pc_settings_read(path, store, again) &&
            again[RECOMP_PC_VERSUS_CPU] == 0u);
    }
    again[RECOMP_PC_VERSUS_CPU] = 7u;
    recomp_pc_settings_write(path, store, again);
    expect("versus cpu level written", read(path).find("\"versusCpuLevel\":7") != std::string::npos);
    expect("versus cpu level round trip", recomp_pc_settings_read(path, store, again) &&
        again[RECOMP_PC_VERSUS_CPU] == 7u);
    again[RECOMP_PC_VERSUS_CPU] = 0u;
    recomp_pc_settings_write(path, store, again);
    expect("versus cpu options written", read(path).find("\"versusCpuLevel\":\"options\"") != std::string::npos);
    expect("versus cpu options round trip", recomp_pc_settings_read(path, store, again) &&
        again[RECOMP_PC_VERSUS_CPU] == 0u);

    // Frame rate round trips each value exactly; any other saved value is 60 fps.
    for (unsigned choice = 0u; choice < RECOMP_PC_FPS_COUNT; ++choice) {
        const std::string saved = "\"fps\":" + std::to_string(RECOMP_PC_FPS_VALUES[choice]);
        write(path, "{}");
        again[RECOMP_PC_FPS] = static_cast<uint8_t>(choice);
        recomp_pc_settings_write(path, store, again);
        expect("fps saved", read(path).find(saved) != std::string::npos);
        again[RECOMP_PC_FPS] = 0xffu;
        expect("fps read", recomp_pc_settings_read(path, store, again) && again[RECOMP_PC_FPS] == choice);
    }
    for (const char *other : {"{\"fps\":\"fast\"}", "{\"fps\":144}", "{\"fps\":239}", "{\"fps\":480}"}) {
        write(path, other);
        again[RECOMP_PC_FPS] = 3u;
        expect("other fps is 60", recomp_pc_settings_read(path, store, again) && again[RECOMP_PC_FPS] == 0u);
    }

    // Voice Chat round trips Muted, On and Off; a missing or unknown value is Muted.
    static const char *const voiceChats[3] = {"\"voiceChat\":\"muted\"", "\"voiceChat\":\"on\"",
        "\"voiceChat\":\"off\""};
    for (unsigned choice = 0u; choice < 3u; ++choice) {
        write(path, "{}");
        again[RECOMP_PC_VOICE_CHAT] = static_cast<uint8_t>(choice);
        recomp_pc_settings_write(path, store, again);
        expect("voice chat saved", read(path).find(voiceChats[choice]) != std::string::npos);
        again[RECOMP_PC_VOICE_CHAT] = 0xffu;
        expect("voice chat read", recomp_pc_settings_read(path, store, again) && again[RECOMP_PC_VOICE_CHAT] == choice);
    }
    for (const char *other : {"{}", "{\"voiceChat\":\"loud\"}", "{\"voiceChat\":true}"}) {
        write(path, other);
        again[RECOMP_PC_VOICE_CHAT] = 1u;
        expect("other voice chat is muted", recomp_pc_settings_read(path, store, again) &&
            again[RECOMP_PC_VOICE_CHAT] == 0u);
    }

    // Voice Chat Volume round trips 0% to 200%; a missing or unknown one is 100%, any other the nearest.
    for (unsigned choice = 0u; choice < RECOMP_PC_CHAT_VOLUMES; ++choice) {
        write(path, "{}");
        again[RECOMP_PC_CHAT_VOLUME] = static_cast<uint8_t>(choice);
        recomp_pc_settings_write(path, store, again);
        expect("chat volume saved",
            read(path).find("\"voiceVolume\":" + std::to_string(choice * 25u) + ",") != std::string::npos ||
            read(path).find("\"voiceVolume\":" + std::to_string(choice * 25u) + "}") != std::string::npos);
        again[RECOMP_PC_CHAT_VOLUME] = 0xffu;
        expect("chat volume read", recomp_pc_settings_read(path, store, again) && again[RECOMP_PC_CHAT_VOLUME] == choice);
    }
    for (const auto &[text, choice] : {std::pair{"{}", 4u}, {"{\"voiceVolume\":\"loud\"}", 4u},
             {"{\"voiceVolume\":130}", 5u}, {"{\"voiceVolume\":-20}", 0u}, {"{\"voiceVolume\":999}", 8u}}) {
        write(path, text);
        expect("other chat volumes", recomp_pc_settings_read(path, store, again) && again[RECOMP_PC_CHAT_VOLUME] == choice);
    }

    // The microphone is saved by name, whatever its letters, and read however a launcher escaped them.
    RecompPcSettingsStore devices = store;
    devices.microphones = {"Line In", "Bob's \"Mic\" \\ \xc3\xa9"};
    write(path, "{}");
    recomp_pc_settings_read(path, devices, again);
    recomp_pc_settings_write(path, devices, again);
    expect("an unchosen microphone is not saved", read(path).find("voiceMic") == std::string::npos &&
        recomp_pc_settings_microphone(path).empty());
    again[RECOMP_PC_MICROPHONE] = 2u;
    recomp_pc_settings_write(path, devices, again);
    expect("microphone saved", recomp_pc_settings_microphone(path) == devices.microphones[1]);
    expect("microphone read", recomp_pc_settings_read(path, devices, again) && again[RECOMP_PC_MICROPHONE] == 2u);
    write(path, "{\"voiceMic\":\"Bob\\u0027s \\\"Mic\\\" \\\\ \\u00e9\"}");
    expect("escaped microphone read", recomp_pc_settings_read(path, devices, again) && again[RECOMP_PC_MICROPHONE] == 2u);
    write(path, "{\"voiceMic\":\"\\ud83c\\udfa4 \\u20ac\\/\"}");
    expect("emoji and slash", recomp_pc_settings_microphone(path) == "\xf0\x9f\x8e\xa4 \xe2\x82\xac/");
    write(path, "{\"voiceMic\":\"Unplugged\"}");
    expect("an unlisted microphone shows Default and stays", recomp_pc_settings_read(path, devices, again) &&
        again[RECOMP_PC_MICROPHONE] == 0u && recomp_pc_settings_write(path, devices, again) &&
        recomp_pc_settings_microphone(path) == "Unplugged");
    write(path, "{\"voiceMic\":\"Line In\"}");
    recomp_pc_settings_read(path, devices, again);
    again[RECOMP_PC_MICROPHONE] = 0u;
    recomp_pc_settings_write(path, devices, again);
    expect("back to Default", recomp_pc_settings_microphone(path).empty());

    // Text Chat round trips Left, Stretch, Float and Off; a missing or unknown value is Left.
    static const char *const textChats[4] = {"\"textChat\":\"left\"", "\"textChat\":\"stretch\"",
        "\"textChat\":\"float\"", "\"textChat\":\"off\""};
    for (unsigned choice = 0u; choice < 4u; ++choice) {
        write(path, "{}");
        again[RECOMP_PC_TEXT_CHAT] = static_cast<uint8_t>(choice);
        recomp_pc_settings_write(path, store, again);
        expect("text chat saved", read(path).find(textChats[choice]) != std::string::npos);
        again[RECOMP_PC_TEXT_CHAT] = 0xffu;
        expect("text chat read", recomp_pc_settings_read(path, store, again) && again[RECOMP_PC_TEXT_CHAT] == choice);
    }
    for (const char *other : {"{}", "{\"textChat\":\"right\"}", "{\"textChat\":false}"}) {
        write(path, other);
        again[RECOMP_PC_TEXT_CHAT] = 2u;
        expect("other text chat is left", recomp_pc_settings_read(path, store, again) &&
            again[RECOMP_PC_TEXT_CHAT] == 0u);
    }

    // 32:9, then 21:9 again: the monitor's own shape.
    c[RECOMP_PC_SCREEN] = 4u;
    recomp_pc_settings_write(path, store, c);
    expect("32:9", read(path).find("\"screen\":\"32:9\"") != std::string::npos);
    c[RECOMP_PC_SCREEN] = 3u;
    recomp_pc_settings_write(path, store, c);
    expect("monitor shape", read(path).find("\"screen\":\"3440:1440\"") != std::string::npos);
    c[RECOMP_PC_SCREEN] = 0u;
    recomp_pc_settings_write(path, store, c);
    saved = read(path);
    expect("4:3", saved.find("\"screen\":\"4:3\"") != std::string::npos &&
        saved.find("\"widescreen\":false") != std::string::npos);

    // A file it cannot read is left alone.
    write(path, "{\"height\": 720, broken");
    expect("unreadable", !recomp_pc_settings_write(path, store, c) && read(path) == "{\"height\": 720, broken");
    // An older launcher's widescreen flag alone.
    write(path, "{\"widescreen\":false}");
    recomp_pc_settings_read(path, store, c);
    expect("old flag", c[RECOMP_PC_SCREEN] == 0u);
    write(path, "{}");
    expect("empty", recomp_pc_settings_read(path, store, c) && c[RECOMP_PC_SCREEN] == 1u);
    // Direct3D 12 saves both keys; a launcher's older file has only the Vulkan flag.
    write(path, "{\"vulkan\":true,\"d3d12\":true}");
    expect("d3d 12 read", recomp_pc_settings_read(path, store, c) && c[RECOMP_PC_RENDERER] == 2u);
    c[RECOMP_PC_RENDERER] = 1u;
    expect("vulkan write", recomp_pc_settings_write(path, store, c));
    saved = read(path);
    expect("vulkan keys", saved.find("\"vulkan\":true") != std::string::npos &&
        saved.find("\"d3d12\":false") != std::string::npos);
    write(path, "{\"vulkan\":true}");
    expect("old Vulkan file", recomp_pc_settings_read(path, store, c) && c[RECOMP_PC_RENDERER] == 1u);
    c[RECOMP_PC_RENDERER] = 2u;
    recomp_pc_settings_write(path, store, c);
    saved = read(path);
    expect("d3d 12 keys", saved.find("\"vulkan\":true") != std::string::npos &&
        saved.find("\"d3d12\":true") != std::string::npos);
    c[RECOMP_PC_RENDERER] = 0u;
    recomp_pc_settings_write(path, store, c);
    saved = read(path);
    expect("d3d 11 keys", saved.find("\"vulkan\":false") != std::string::npos &&
        saved.find("\"d3d12\":false") != std::string::npos);
    // Keyboard player port: 0..3, out-of-range defaults to 0 (P1).
    write(path, "{\"keyboardPort\":2}");
    expect("keyboard port read", recomp_pc_settings_read(path, store, c) && c[RECOMP_PC_KEYBOARD_PORT] == 2u);
    write(path, "{\"keyboardPort\":9}");
    expect("keyboard port clamped", recomp_pc_settings_read(path, store, c) && c[RECOMP_PC_KEYBOARD_PORT] == 0u);
    c[RECOMP_PC_KEYBOARD_PORT] = 3u;
    recomp_pc_settings_write(path, store, c);
    saved = read(path);
    expect("keyboard port written", saved.find("\"keyboardPort\":3") != std::string::npos);
    expect("keyboard port round trip", recomp_pc_settings_read(path, store, again) &&
        again[RECOMP_PC_KEYBOARD_PORT] == 3u);
    // SOCD Cleaning by name and Stick Deadzone in percent; anything else is the default.
    static const char *const SOCDS[] = {"neutral", "up", "last", "off"};
    for (std::uint8_t i = 0u; i < 4u; ++i) {
        c[RECOMP_PC_SOCD] = i;
        recomp_pc_settings_write(path, store, c);
        expect("socd round trip", read(path).find(std::string("\"socd\":\"") + SOCDS[i] + "\"") != std::string::npos &&
            recomp_pc_settings_read(path, store, again) && again[RECOMP_PC_SOCD] == i);
    }
    static const int DEADZONES[] = {0, 10, 15, 20, 25, 30};
    for (std::uint8_t i = 0u; i < 6u; ++i) {
        c[RECOMP_PC_STICK_DEADZONE] = i;
        recomp_pc_settings_write(path, store, c);
        expect("deadzone round trip", read(path).find("\"stickDeadzone\":" + std::to_string(DEADZONES[i])) != std::string::npos &&
            recomp_pc_settings_read(path, store, again) && again[RECOMP_PC_STICK_DEADZONE] == i);
    }
    write(path, "{\"socd\":\"bogus\",\"stickDeadzone\":12,\"toneMapping\":\"bogus\"}");
    expect("unknown socd and deadzone", recomp_pc_settings_read(path, store, again) && again[RECOMP_PC_SOCD] == 0u &&
        again[RECOMP_PC_STICK_DEADZONE] == 0u && again[RECOMP_PC_TONEMAP] == 0u);
    static const char *const TONEMAPS[] = {"off", "neutral", "filmic"};
    for (std::uint8_t i = 0u; i < 3u; ++i) {
        c[RECOMP_PC_TONEMAP] = i;
        recomp_pc_settings_write(path, store, c);
        expect("tonemap round trip",
            read(path).find(std::string("\"toneMapping\":\"") + TONEMAPS[i] + "\"") != std::string::npos &&
            recomp_pc_settings_read(path, store, again) && again[RECOMP_PC_TONEMAP] == i);
    }
    std::filesystem::remove_all(folder);
    return fails == 0 ? 0 : 1;
}
