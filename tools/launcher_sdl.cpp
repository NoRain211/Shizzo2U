// SPDX-License-Identifier: GPL-3.0-or-later
// Linux launcher: build the game from your Disc 2 ISO and pick resolution,
// display mode, anti-aliasing, SMAA, sharpening, ambient occlusion, lighting,
// widescreen, frame rate, VRR, 5.1 surround, DOA4 hit voices, the intro skip,
// unlocks, costumes, swimsuits, the free camera, texture dumping, keyboard
// bindings, updates and unified Import Disc, then exit 0 so run_game.py
// starts the game. Mirrors tools/launcher.cs, with crisp TrueType text drawn on
// a 960x540 canvas and scaled to the window/HiDPI output.
// Gamepad, keyboard, mouse and touch all work, so it runs from Steam Game Mode.
// Exits 1 when closed without Play.
#include <SDL3/SDL.h>

#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

// Logical scene on a 960x540 canvas, matching tools/launcher.cs and
// tools/launcher_macos.swift. Text glyphs rasterize at the physical output
// scale so they stay sharp in HiDPI and fullscreen Game Mode.
constexpr int kWidth = 960, kHeight = 540;
constexpr float kTopH = 38, kRailW = 208;
constexpr float kContentX = kRailW + 28, kContentRight = kWidth - 28, kContentW = kContentRight - kContentX;
constexpr float kHeaderY = kTopH + 14, kListTopY = kTopH + 62;
constexpr float kGameHeroH = 196, kGameListTopY = kTopH + 14 + kGameHeroH + 16;
constexpr float kFooterY = kHeight - 52, kFooterH = 52;
constexpr float kTaskBarH = 30, kTaskBarY = kFooterY - kTaskBarH - 8;
constexpr float kRowH = 32, kRowGap = 2, kGameRowH = 42, kSectionH = 22, kSectionGap = 8;
constexpr const char *kDiscordUrl = "https://discord.gg/56TGGxZnE3";

const int kHeights[] = {480, 720, 1080, 1440, 2160};
const int kSamples[] = {1, 2, 4, 8};
const char *const kScreens[] = {"4:3", "16:9", "16:10", "21:9", "32:9"};
const char *const kSharpens[] = {"off", "low", "medium", "high"};
const char *const kToneMaps[] = {"off", "neutral", "filmic"};
const char *const kDumps[] = {"off", "png", "dds"};
const char *const kDisplayModes[] = {"windowed", "borderless", "fullscreen"};
const int kFpsValues[] = {60, 120, 180, 240};
const char *const kSharpenLabels[] = {"Off", "Low", "Medium", "High"};
const char *const kToneMapLabels[] = {"Off", "Neutral", "Filmic"};
const char *const kDumpLabels[] = {"Off", "PNG", "DDS"};
const char *const kDisplayLabels[] = {"Windowed", "Borderless", "Fullscreen"};
const char *const kHitVoiceLabels[] = {"Off", "Quiet", "Normal", "Loud"};
const char *const kHitVoicesOffUnsaved = "Voices imported, but Hit Voices Off could not be saved to private/launcher.json";
// Short, so it and the notice it follows fit the two-line footer.
const char *const kHitVoicesOffSuffix = ". Hit Voices Off could not be saved";
const char *const kKeyboardPortLabels[] = {"P1", "P2", "P3", "P4"};
// launcher.json's voiceChat and textChat, as recomp-runtime/pc_settings_store.cpp reads them.
const char *const kVoiceChats[] = {"muted", "on", "off"};
const char *const kVoiceChatLabels[] = {"Muted", "On", "Off"};
const char *const kTextChats[] = {"left", "stretch", "float", "off"};
const char *const kTextChatLabels[] = {"Left", "Stretch", "Float", "Off"};
// DOA1U has no PC SETTINGS page, so only DOA2U shows these.
const char *const kPlayHint = "Frame Data, Hold Feedback, Life Bar, Input Delay, Netplay Stats, KO Replay and more: in-game SETTINGS > PC SETTINGS";
const char *const kGameplayHint = "Training, HUD and online options are in-game: SETTINGS > PC SETTINGS";
const char *const kGames[] = {"doa2u", "doa1u"};
const char *const kGameLabels[] = {"DOA2 Ultimate", "DOA1 Ultimate"};

enum Item {
    RESOLUTION, DISPLAY_MODE, MSAA, SMAA, SHARPEN, AO, LIGHTING, TONEMAP, UI_UPSCALE, WIDESCREEN, FPS, VRR,
    SURROUND, HIT_VOICES, VOICE_CHAT, TEXT_CHAT,
    SKIP_INTRO, MAIN_MENU, UNLOCKS, CPU_COSTUMES, ADDED_COSTUMES, CHRISTIE, FREE_CAMERA, SWIMSUITS, START_FAVORITE,
    DEDICATION, STAGE_SELECT, TEXTURE_DUMP, KEYBOARD_PORT, KEY_BINDINGS,
    MUSIC_FOLDER,
    UPDATE, CHECK_UPDATES, BACKUP_ACCOUNT, RESTORE_ACCOUNT, BUG_REPORT,
    GAME, IMPORT_DISC, CHOOSE_ISO, PLAY,
    ITEM_COUNT
};
// One row per Item, in Item order: label, option count, toggle flag, optional section heading, and description.
struct Row { const char *label; int count; bool is_toggle; const char *section; const char *info; };
Row kRows[] = {
    {"Resolution", static_cast<int>(std::size(kHeights)), false, "Display", "Sets the render height; width follows the chosen aspect ratio"},
    {"Display Mode", static_cast<int>(std::size(kDisplayModes)), false, nullptr, "Windowed, borderless fullscreen over the monitor, or exclusive fullscreen"},
    {"MSAA", static_cast<int>(std::size(kSamples)), false, "Image Quality", "Smooths polygon edges; falls back to the GPU's highest supported sample count"},
    {"SMAA", 2, true, nullptr, "Applies SMAA Ultra post-process anti-aliasing after MSAA"},
    {"Sharpening", static_cast<int>(std::size(kSharpens)), false, nullptr, "Sharpens the picture with AMD FidelityFX CAS after anti-aliasing"},
    {"Ambient Occlusion", 2, true, nullptr, "Darkens creases and contact areas; Off leaves the picture as originally rendered"},
    {"Lighting", 2, false, nullptr, "Per-pixel smooths fighter and stage lighting; Original is Xbox vertex lighting"},
    {"Tone Mapping", static_cast<int>(std::size(kToneMaps)), false, nullptr, "HDR tone mapping on Vulkan, D3D 12 and Metal; Neutral keeps midtones, Filmic uses AgX"},
    {"UI Upscaling", 2, true, nullptr, "Redraws menus, fonts and the HUD smoother with xBRZ; Off keeps the original art"},
    {"Aspect Ratio", static_cast<int>(std::size(kScreens)), false, nullptr, "Widescreen widens the game's camera; 16:9 menus keep their original proportions"},
    {"Frame Rate", static_cast<int>(std::size(kFpsValues)), false, nullptr, "120-240 fps interpolates smoothly; 60 keeps original pacing, netplay-safe"},
    {"VRR", 2, true, nullptr, "For G-SYNC and FreeSync displays; fixed-refresh displays will tear when enabled"},
    {"Output", 2, false, "Sound", "5.1 plays the game's native surround mix"},
    {"Hit Voices", static_cast<int>(std::size(kHitVoiceLabels)), false, "DOA4 Hit Voices", "Imported DOA4 hit grunts and KO voices in offline fights (import your DOA4 disc on the Game page)"},
    {"Voice Chat", static_cast<int>(std::size(kVoiceChats)), false, "Online Chat", "Muted starts your mic muted (F7 unmutes); Off disables voice chat and the microphone"},
    {"Text Chat", static_cast<int>(std::size(kTextChats)), false, nullptr, "Where Live text chat shows: left corner, stretched or floating along the bottom, or off"},
    {"Intro Movies", 2, false, "Experience", "Skip jumps straight to the title screen at boot"},
    {"Main Menu", 2, false, nullptr, "Grouped puts modes such as Sparring and Time Attack in categories; Original lists every mode in one row"},
    {"Unlocks", 2, false, nullptr, "Earn offers only profile-earned items; Everything never overwrites your save"},
    {"CPU Costumes", 3, false, nullptr, "Random dresses CPU opponents in any unlocked costume, and No DOA1 leaves out the DOA1 ones; offline only"},
    {"Added Costumes", 2, true, nullptr, "Off hides costumes imported from other DOA games and stops importing more; your own mods stay"},
    {"Christie", 2, true, nullptr, "Off takes Christie off the roster, gives Random its slot back and stops importing her"},
    {"Free Camera", 2, true, "Tools", "Press F1 or click the right stick to fly the camera and take screenshots"},
    {"Swimsuits", 2, true, nullptr, "In a fight, click L3: LB / LT P1, RB / RT P2, X / B favorite; built from your DOAXBV or DOAX2 disc"},
    {"Start In Favorite", 2, true, nullptr, "Each fighter starts in her first favorite swimsuit (L3 + X / B)"},
    {"Dedication Card", 2, false, nullptr, "Tomonobu Itagaki memorial card before the Story Mode credits"},
    {"Stage Select", 2, false, nullptr, "Wide Hero shows a large live preview and every stage; Original keeps the game's strip"},
    {"Texture Dump", static_cast<int>(std::size(kDumps)), false, nullptr, "Writes each texture once to textures/dumps for editing; may stutter while writing"},
    {"Keyboard Player", 4, false, "Controls", "Which player port the keyboard controls when a controller is also plugged in"},
    {"Key Bindings", 1, false, nullptr, "View and change the keyboard keys bound to each controller button"},
    {"Music Folder", 1, false, "Custom Music", "Open the user_music folder for your own MP3, WAV and FLAC songs; they appear in the Jukebox as USER"},
    {"Release Check", 1, false, "Release Updates", "Checks GitHub for a newer release and installs it"},
    {"Check at Startup", 2, true, nullptr, "Looks for a newer release automatically when the launcher opens"},
    {"Backup Account", 1, false, "Support", "Saves your online account to a file you keep. Never share it: whoever has it can play as you"},
    {"Restore Account", 1, false, nullptr, "Makes a backup file your online account again; the current one is kept as live-identity.bin.bak"},
    {"Create Bug Report", 1, false, nullptr, "Makes a ZIP of settings and recent logs to attach to an issue; it holds no account, saves or game files"},
    {"Title", 2, false, nullptr, "Choose which Dead or Alive Ultimate game to launch"},
    {"Import Disc", 1, false, nullptr, "Choose or drop a DOA (PS1), DOA2 Hardcore (PS2), DOA3, DOA4, DOAXBV, DOAX2, or Dimensions disc to import its music and extras"},
    {"Disc 2 ISO", 1, false, nullptr, ""}, // its information is the build status
    {"Start Game", 1, false, nullptr, "Saves your settings and launches the game (F5 or Start from any page)"},
};
static_assert(std::size(kRows) == ITEM_COUNT, "kRows needs one row per Item");

// The rows' keys in tools/launcher_settings_schema.json, and the choice labels it supplies.
const std::pair<Item, const char *> kSchemaKeys[] = {
    {GAME, "game"}, {CHOOSE_ISO, "game_source"}, {RESOLUTION, "height"}, {DISPLAY_MODE, "displayMode"}, {WIDESCREEN, "screen"}, {FPS, "fps"},
    {MSAA, "msaa"}, {SMAA, "smaa"}, {SHARPEN, "sharpen"}, {AO, "ambientOcclusion"}, {LIGHTING, "lighting"}, {TONEMAP, "toneMapping"},
    {UI_UPSCALE, "uiUpscale"}, {VRR, "vrr"}, {SURROUND, "surround"}, {HIT_VOICES, "hitVoiceVolume"},
    {VOICE_CHAT, "voiceChat"}, {TEXT_CHAT, "textChat"},
    {SKIP_INTRO, "skipIntro"}, {MAIN_MENU, "menuCategories"}, {UNLOCKS, "unlockAll"},
    {CPU_COSTUMES, "randomCpuCostumes"}, {ADDED_COSTUMES, "addedCostumes"}, {CHRISTIE, "christie"}, {DEDICATION, "dedicationCard"}, {STAGE_SELECT, "classicStageSelect"},
    {FREE_CAMERA, "freeCamera"}, {SWIMSUITS, "swimsuits"}, {START_FAVORITE, "swimsuit_start_favorite"},
    {TEXTURE_DUMP, "textureDump"}, {KEYBOARD_PORT, "keyboardPort"}, {CHECK_UPDATES, "checkUpdates"},
};
std::vector<std::string> g_choice_labels[ITEM_COUNT];

struct Page { const char *name, *info; bool has_defaults; std::vector<int> rows; };
const Page kPages[] = {
    {"Game", "Starts the game, builds it from your Disc 2 ISO, or imports optional DOA discs", false, {PLAY, GAME, CHOOSE_ISO, IMPORT_DISC}},
    {"Video", "Display, frame rate, anti-aliasing, post-processing, and aspect ratio settings", true,
        {RESOLUTION, DISPLAY_MODE, WIDESCREEN, FPS, MSAA, SMAA, SHARPEN, AO, LIGHTING, TONEMAP, UI_UPSCALE, VRR}},
    {"Audio", "Surround output, DOA4 hit voice volume and online chat", true,
        {SURROUND, HIT_VOICES, VOICE_CHAT, TEXT_CHAT}},
    {"Gameplay", kGameplayHint, true,
        {SKIP_INTRO, MAIN_MENU, UNLOCKS, CPU_COSTUMES, ADDED_COSTUMES, CHRISTIE, DEDICATION, STAGE_SELECT, FREE_CAMERA, SWIMSUITS, START_FAVORITE, TEXTURE_DUMP, KEYBOARD_PORT, KEY_BINDINGS}},
    {"Jukebox", "", false, {MUSIC_FOLDER}},
    {"Updates", "Checks GitHub for a newer release and installs it", true,
        {UPDATE, CHECK_UPDATES, BACKUP_ACCOUNT, RESTORE_ACCOUNT, BUG_REPORT}},
};
constexpr int kPageCount = static_cast<int>(std::size(kPages));
constexpr int kGamePage = 0, kVideoPage = 1, kAudioPage = 2, kGameplayPage = 3, kJukeboxPage = 4, kUpdatePage = 5;
// The GAME page's rows.
constexpr int kPlayRow = 0, kGameRow = 1, kDiscRow = 2;

struct Settings {
    std::string game = "doa2u";
    int height = 0;
    std::string display_mode = "borderless"; // "windowed", "borderless" or "fullscreen"
    int msaa = 8;
    bool smaa = true;
    std::string sharpen = "off"; // "off", "low", "medium" or "high"
    bool ao = false;
    bool per_pixel_lighting = false; // "lighting": "per-pixel" or "original"
    std::string tone_mapping = "off"; // "off", "neutral" or "filmic"
    bool ui_upscale = true;
    bool menu_categories = true;
    std::string screen = "16:9"; // "4:3", "16:9", "16:10", "32:9" or a 21:9 "W:H"
    int fps = 60; // 60, 120, 180 or 240
    bool vrr = false; // "vrr"
    bool surround = false;
    bool hit_voices = true;
    std::string hit_voice_volume = "normal"; // "quiet", "normal" or "loud"
    std::string voice_chat = "muted"; // "muted", "on" or "off"
    std::string text_chat = "left";   // "left", "stretch", "float" or "off"
    bool skip_intro = false;
    bool check_updates = true;
    bool unlock_all = true;
    bool random_cpu_costumes = false;
    bool cpu_doa1_costumes = true;
    bool added_costumes = true;
    bool christie = true;
    bool free_camera = false;
    bool swimsuits = true;        // DOAXBV swimsuits from private/doaxbv-path.txt or an .iso in private/
    bool start_favorite = false;  // "swimsuit_start_favorite"
    bool dedication = true;
    bool classic_stage_select = false;
    int keyboard_port = 0;
    std::string texture_dump = "off"; // "off", "png" or "dds"
    std::string game_source; // the Disc 2 ISO the GAME page builds from, shared with the Windows launcher's key
};

struct Color { Uint8 r, g, b; };
constexpr Color kDark{26, 19, 13}, kWhite{243, 236, 228}, kSoft{206, 196, 187};
constexpr Color kMuted{158, 147, 137}, kGold{229, 181, 123}, kGoldHover{240, 198, 145};
constexpr Color kBar{14, 12, 11}, kRail{18, 15, 14}, kReady{107, 203, 139};
constexpr Color kDanger{201, 77, 69}, kDangerHover{222, 95, 86};

enum class TextFace { Regular, Bold };
struct TextStyle { TextFace face; float size; };
constexpr TextStyle kTitleStyle{TextFace::Bold, 20.0f};
constexpr TextStyle kSectionStyle{TextFace::Bold, 11.5f};
constexpr TextStyle kNavStyle{TextFace::Bold, 13.5f};
constexpr TextStyle kRowStyle{TextFace::Regular, 13.5f};
constexpr TextStyle kRowBoldStyle{TextFace::Bold, 13.5f};
constexpr TextStyle kCtrlStyle{TextFace::Bold, 12.0f};
constexpr TextStyle kMetaStyle{TextFace::Regular, 12.0f};
constexpr TextStyle kCtaStyle{TextFace::Bold, 14.0f};
constexpr TextStyle kSmallStyle{TextFace::Bold, 11.0f};
constexpr TextStyle kLogoStyle{TextFace::Bold, 24.0f};
constexpr TextStyle kBigLogoStyle{TextFace::Bold, 44.0f};
constexpr TextStyle kUltimateStyle{TextFace::Bold, 17.0f};
enum TextAlign { AlignLeft = 0, AlignCenter = 1, AlignRight = 2 };

struct BindingSpec { const char *json_key, *label, *default_key; };
constexpr BindingSpec kBindingSpecs[] = {
    {"a", "A", "Z"},
    {"b", "B", "X"},
    {"x", "X", "A"},
    {"y", "Y", "S"},
    {"white", "White", "Q"},
    {"black", "Black", "W"},
    {"ltrig", "L Trigger", "E"},
    {"rtrig", "R Trigger", "R"},
    {"up", "D-Pad Up", "Up"},
    {"down", "D-Pad Down", "Down"},
    {"left", "D-Pad Left", "Left"},
    {"right", "D-Pad Right", "Right"},
    {"start", "Start", "Enter"},
    {"back", "Back", "Backspace"},
    // The menus' Confirm and Cancel: A and B outside fights, so they may share keys with the buttons.
    {"confirm", "Confirm", "Z"},
    {"cancel", "Cancel", "X"},
};
constexpr int kBindingCount = static_cast<int>(std::size(kBindingSpecs));
constexpr int kFirstMenuKey = 14;

int wrapIndex(int value, int count)
{
    return count <= 0 ? 0 : (value % count + count) % count;
}

// Truncates a UTF-8 string cleanly at a codepoint boundary without splitting multi-byte sequences.
std::string utf8Truncate(const std::string &text, size_t max_bytes)
{
    if (text.size() <= max_bytes) return text;
    size_t cut = max_bytes;
    while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80) --cut;
    return text.substr(0, cut);
}

// Splits UTF-8 into raw byte sequences, one per codepoint (or one per invalid byte).
std::vector<std::string> utf8Units(const std::string &text)
{
    std::vector<std::string> units;
    for (size_t i = 0; i < text.size();) {
        const unsigned char lead = static_cast<unsigned char>(text[i]);
        size_t len = 1;
        if ((lead & 0xE0) == 0xC0) len = 2;
        else if ((lead & 0xF0) == 0xE0) len = 3;
        else if ((lead & 0xF8) == 0xF0) len = 4;
        if (i + len > text.size()) len = 1;
        for (size_t k = 1; k < len; ++k)
            if ((static_cast<unsigned char>(text[i + k]) & 0xC0) != 0x80) { len = 1; break; }
        units.push_back(text.substr(i, len));
        i += len;
    }
    return units;
}

std::vector<int> decodeUtf8(const std::string &text)
{
    std::vector<int> codepoints;
    for (size_t i = 0; i < text.size();) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        int cp = 0;
        size_t len = 1;
        if (c < 0x80) { cp = c; }
        else if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; len = 2; }
        else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; len = 3; }
        else if ((c & 0xF8) == 0xF0) { cp = c & 0x07; len = 4; }
        else { cp = 0xFFFD; }
        bool valid = i + len <= text.size();
        for (size_t k = 1; valid && k < len; ++k) {
            const unsigned char next = static_cast<unsigned char>(text[i + k]);
            if ((next & 0xC0) != 0x80) valid = false;
            else cp = (cp << 6) | (next & 0x3F);
        }
        if (!valid) { cp = 0xFFFD; len = 1; }
        codepoints.push_back(cp);
        i += len;
    }
    return codepoints;
}

void trimLastCodepoint(std::string &text)
{
    size_t cut = text.size();
    if (cut == 0) return;
    --cut;
    while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80) --cut;
    text.resize(cut);
}

std::string baseName(const std::string &path)
{
    const size_t slash = path.find_last_of("/\\");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::string lowerAscii(std::string text)
{
    for (char &c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

bool endsWithIgnoreCase(const std::string &text, const char *suffix)
{
    const size_t len = std::strlen(suffix);
    return text.size() >= len && SDL_strcasecmp(text.c_str() + text.size() - len, suffix) == 0;
}

// True when any open gamepad is a PlayStation one: the top bar's prompts then show its button glyphs.
bool playstationPad()
{
    int count = 0;
    SDL_JoystickID *ids = SDL_GetGamepads(&count);
    bool playstation = false;
    for (int i = 0; ids != nullptr && i < count; ++i) {
        SDL_Gamepad *pad = SDL_GetGamepadFromID(ids[i]);
        if (pad == nullptr) continue;
        const SDL_GamepadType type = SDL_GetGamepadType(pad);
        if (type == SDL_GAMEPAD_TYPE_PS3 || type == SDL_GAMEPAD_TYPE_PS4 || type == SDL_GAMEPAD_TYPE_PS5) {
            playstation = true;
            break;
        }
    }
    SDL_free(ids);
    return playstation;
}

// A PlayStation prompt glyph from assets/glyphs/playstation beside the launcher; null when missing.
SDL_Texture *loadGlyph(SDL_Renderer *renderer, const std::string &root, const char *name)
{
    SDL_Surface *picture = SDL_LoadPNG((root + "/assets/glyphs/playstation/" + name + ".png").c_str());
    if (picture == nullptr) return nullptr;
    SDL_Texture *texture = SDL_CreateTextureFromSurface(renderer, picture);
    SDL_DestroySurface(picture);
    return texture;
}

// One past a string token at at (a quote), or false when it never ends.
bool jsonString(const std::string &text, size_t &at)
{
    if (at >= text.size() || text[at] != '"') return false;
    for (++at; at < text.size(); ++at) {
        if (text[at] == '\\') { ++at; continue; }
        if (text[at] == '"') { ++at; return true; }
    }
    return false;
}

// The comma or closing bracket that ends the value at at, or text.size() when nothing does.
size_t jsonValueEnd(const std::string &text, size_t at)
{
    int depth = 0;
    bool quoted = false;
    for (; at < text.size(); ++at) {
        const char c = text[at];
        if (quoted) {
            if (c == '\\') ++at;
            else if (c == '"') quoted = false;
        } else if (c == '"') {
            quoted = true;
        } else if (c == '{' || c == '[') {
            ++depth;
        } else if (c == '}' || c == ']') {
            if (depth == 0) return at; // the enclosing bracket
            --depth;
        } else if (c == ',' && depth == 0) {
            return at;
        }
    }
    return text.size();
}

// The array's raw elements; empty when raw is not an array.
std::vector<std::string> jsonElements(const std::string &raw)
{
    std::vector<std::string> elements;
    if (raw.empty() || raw.front() != '[') return elements;
    for (size_t at = 1; at < raw.size(); ++at) {
        at = raw.find_first_not_of(" \t\r\n", at);
        if (at == std::string::npos || raw[at] == ']') break;
        const size_t end = jsonValueEnd(raw, at);
        if (end >= raw.size()) break;
        elements.push_back(raw.substr(at, end - at));
        if (raw[end] == ']') break;
        at = end;
    }
    return elements;
}

// The object's top-level keys and raw values, in file order. Values are copied
// verbatim, so nested objects and arrays survive; false means malformed.
bool jsonEntries(const std::string &text, std::vector<std::pair<std::string, std::string>> &entries)
{
    entries.clear();
    size_t at = text.find_first_not_of(" \t\r\n");
    if (at == std::string::npos || text[at] != '{') return false;
    ++at;
    for (;;) {
        at = text.find_first_not_of(" \t\r\n", at);
        if (at == std::string::npos) return false;
        if (text[at] == '}') return true;
        const size_t key_start = at;
        if (!jsonString(text, at)) return false;
        const std::string key = text.substr(key_start + 1, at - key_start - 2);
        at = text.find_first_not_of(" \t\r\n", at);
        if (at == std::string::npos || text[at] != ':') return false;
        at = text.find_first_not_of(" \t\r\n", ++at);
        if (at == std::string::npos) return false;
        const size_t value_start = at;
        at = jsonValueEnd(text, at);
        if (at >= text.size()) return false;
        size_t value_end = at;
        while (value_end > value_start && std::string(" \t\r\n").find(text[value_end - 1]) != std::string::npos)
            --value_end;
        entries.emplace_back(key, text.substr(value_start, value_end - value_start));
        if (text[at] == '}') return true;
        ++at; // the comma
    }
}

// Decodes a JSON string token ("...") with backslash, quote and slash escapes undone; false on other escapes.
bool jsonDecodeString(const std::string &raw, std::string &out)
{
    if (raw.size() < 2 || raw.front() != '"' || raw.back() != '"') return false;
    out.clear();
    for (size_t i = 1; i + 1 < raw.size(); ++i) {
        if (raw[i] == '\\') {
            if (i + 2 >= raw.size()) return false;
            ++i;
            if (raw[i] != '\\' && raw[i] != '"' && raw[i] != '/') { out.clear(); return false; }
        }
        out += raw[i];
    }
    return true;
}

// Escapes a value for a JSON string body.
std::string jsonEscape(const std::string &value)
{
    std::string out;
    out.reserve(value.size());
    for (const char c : value) {
        if (c == '"' || c == '\\') out += '\\';
        out += c;
    }
    return out;
}

const std::string *findEntry(const std::vector<std::pair<std::string, std::string>> &entries, const char *key)
{
    for (const auto &entry : entries)
        if (entry.first == key) return &entry.second;
    return nullptr;
}

bool entryBool(const std::vector<std::pair<std::string, std::string>> &entries, const char *key, bool fallback)
{
    const std::string *v = findEntry(entries, key);
    if (v != nullptr && *v == "true") return true;
    if (v != nullptr && *v == "false") return false;
    return fallback;
}

int entryInt(const std::vector<std::pair<std::string, std::string>> &entries, const char *key, int fallback)
{
    const std::string *v = findEntry(entries, key);
    if (v == nullptr || v->empty()) return fallback;
    char *end = nullptr;
    const long parsed = std::strtol(v->c_str(), &end, 10);
    return end != nullptr && *end == '\0' ? static_cast<int>(parsed) : fallback;
}

std::string entryStr(const std::vector<std::pair<std::string, std::string>> &entries, const char *key, const std::string &fallback)
{
    const std::string *v = findEntry(entries, key);
    std::string decoded;
    return v != nullptr && jsonDecodeString(*v, decoded) ? decoded : fallback;
}

std::string installedVersion(const std::string &root)
{
    std::ifstream file(root + "/VERSION", std::ios::binary);
    if (!file) return "";
    std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    const size_t start = text.find_first_not_of(" \t\r\n");
    if (start == std::string::npos) return "";
    const size_t end = text.find_last_not_of(" \t\r\n");
    return text.substr(start, end - start + 1);
}

// Matches rebuild_after_update() in tools/run_game.py: true when a release ZIP's VERSION
// differs from the selected game's receipt.json version.
bool needsUpdateRebuild(const std::string &root, const std::string &game = "doa2u")
{
    const std::string version = installedVersion(root);
    if (version.empty()) return false;
    const std::string receipt_path = root + (game == "doa1u" ? "/private/program-doa1u/receipt.json" : "/private/program/receipt.json");
    if (!SDL_GetPathInfo(receipt_path.c_str(), nullptr)) return false;
    std::ifstream file(receipt_path, std::ios::binary);
    if (!file) return true;
    const std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    std::vector<std::pair<std::string, std::string>> entries;
    if (!jsonEntries(text, entries)) return true;
    return entryStr(entries, "version", "") != version;
}

bool discMissingDoa1u(const std::string &root)
{
    const std::string target_path = root + "/private/target.json";
    std::vector<std::filesystem::path> dirs;
    bool has_disc = false;
    if (SDL_GetPathInfo(target_path.c_str(), nullptr)) {
        has_disc = true;
        std::ifstream file(target_path, std::ios::binary);
        if (file) {
            const std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
            std::vector<std::pair<std::string, std::string>> entries;
            if (jsonEntries(text, entries)) {
                const std::string doa1u_path = entryStr(entries, "doa1u_xbe_path", "");
                if (!doa1u_path.empty() && SDL_GetPathInfo((root + "/" + doa1u_path).c_str(), nullptr))
                    return false;
                const std::string xbe_path = entryStr(entries, "xbe_path", "");
                if (!xbe_path.empty())
                    dirs.push_back(std::filesystem::path(root + "/" + xbe_path).parent_path());
            }
        }
    }
    dirs.emplace_back(root + "/private/play-disc");
    dirs.emplace_back(root + "/private/imported-disc/disc");
    for (const auto &dir : dirs) {
        std::error_code ec;
        if (!std::filesystem::is_directory(dir, ec)) continue;
        for (const auto &entry : std::filesystem::directory_iterator(dir, ec)) {
            if (ec) break;
            if (!entry.is_regular_file(ec)) continue;
            const std::string name = entry.path().filename().string();
            if (name.size() > 4 && SDL_strcasecmp(name.c_str() + name.size() - 4, ".xbe") == 0) {
                has_disc = true;
                if (SDL_strcasecmp(name.c_str(), "doa1.xbe") == 0) return false;
            }
        }
    }
    return has_disc;
}

using SettingEntries = std::vector<std::pair<std::string, std::string>>;

// The file is shared: the Windows launcher, the in-game PC SETTINGS page
// and run_game.py read keys this launcher does not write, so keep every entry it does not own.
bool readEntries(const std::string &path, SettingEntries &entries)
{
    std::ifstream existing(path, std::ios::binary);
    if (existing.is_open()) {
        const std::string text{std::istreambuf_iterator<char>(existing), std::istreambuf_iterator<char>()};
        existing.close();
        if (text.find_first_not_of(" \t\r\n") != std::string::npos && !jsonEntries(text, entries))
            return false;
    } else {
        std::error_code error;
        if (std::filesystem::exists(path, error) || error) return false;
    }
    return true;
}

Settings loadSettings(const std::string &path, SettingEntries *out_entries = nullptr, bool *out_readable = nullptr)
{
    Settings settings;
    SettingEntries entries;
    const bool readable = readEntries(path, entries);
    if (out_readable != nullptr) *out_readable = readable;
    if (!readable) return settings;
    if (out_entries != nullptr) *out_entries = entries;
    if (entries.empty()) return settings;
    settings.game = entryStr(entries, "game", "doa2u");
    if (settings.game != "doa1u") settings.game = "doa2u";
    settings.height = entryInt(entries, "height", 0);
    settings.display_mode = entryStr(entries, "displayMode", "borderless");
    if (settings.display_mode != "windowed" && settings.display_mode != "fullscreen") settings.display_mode = "borderless";
    settings.msaa = entryInt(entries, "msaa", 8);
    settings.smaa = entryBool(entries, "smaa", true);
    settings.sharpen = entryStr(entries, "sharpen", "off");
    settings.ao = entryBool(entries, "ambientOcclusion", false);
    settings.per_pixel_lighting = entryStr(entries, "lighting", "original") == "per-pixel";
    settings.tone_mapping = entryStr(entries, "toneMapping", "off");
    settings.ui_upscale = entryBool(entries, "uiUpscale", true);
    settings.menu_categories = entryBool(entries, "menuCategories", true);
    // Settings saved before 16:10 hold only a widescreen flag.
    settings.screen = entryStr(entries, "screen", entryBool(entries, "widescreen", true) ? "16:9" : "4:3");
    settings.fps = entryInt(entries, "fps", 60);
    settings.vrr = entryBool(entries, "vrr", false);
    settings.surround = entryBool(entries, "surround", false);
    settings.hit_voices = entryBool(entries, "hitVoices", true);
    settings.hit_voice_volume = entryStr(entries, "hitVoiceVolume", "normal");
    settings.voice_chat = entryStr(entries, "voiceChat", "muted");
    settings.text_chat = entryStr(entries, "textChat", "left");
    settings.skip_intro = entryBool(entries, "skipIntro", false);
    settings.check_updates = entryBool(entries, "checkUpdates", true);
    settings.unlock_all = entryBool(entries, "unlockAll", true);
    settings.free_camera = entryBool(entries, "freeCamera", false);
    settings.swimsuits = entryBool(entries, "swimsuits", true);
    settings.start_favorite = entryBool(entries, "swimsuit_start_favorite", false);
    settings.random_cpu_costumes = entryBool(entries, "randomCpuCostumes", false);
    settings.cpu_doa1_costumes = entryBool(entries, "cpuDoa1Costumes", true);
    settings.added_costumes = entryBool(entries, "addedCostumes", true);
    settings.christie = entryBool(entries, "christie", true);
    settings.dedication = entryBool(entries, "dedicationCard", true);
    settings.classic_stage_select = entryBool(entries, "classicStageSelect", false);
    settings.texture_dump = entryStr(entries, "textureDump", "off");
    const int kb_port = entryInt(entries, "keyboardPort", 0);
    settings.keyboard_port = kb_port >= 0 && kb_port < 4 ? kb_port : 0;
    settings.game_source = entryStr(entries, "game_source", "");
    return settings;
}

int hitVoicesChoice(const Settings &settings)
{
    return !settings.hit_voices ? 0
        : settings.hit_voice_volume == "quiet" ? 1 : settings.hit_voice_volume == "loud" ? 3 : 2;
}

void putEntry(SettingEntries &entries, const char *key, const std::string &value)
{
    for (auto &entry : entries)
        if (entry.first == key) { entry.second = value; return; }
    entries.emplace_back(key, value);
}

bool writeEntries(const std::string &path, const SettingEntries &entries);

// Saves only Hit Voices Off, keeping what an import or the game wrote meanwhile.
bool saveHitVoicesOff(const std::string &path)
{
    SettingEntries entries;
    if (!readEntries(path, entries)) return false;
    putEntry(entries, "hitVoices", "false");
    return writeEntries(path, entries);
}

// Builds and imports read these two; the rest is saved when the launcher closes.
bool saveExtras(const std::string &path, bool added_costumes, bool christie)
{
    SettingEntries entries;
    if (!readEntries(path, entries)) return false;
    putEntry(entries, "addedCostumes", added_costumes ? "true" : "false");
    putEntry(entries, "christie", christie ? "true" : "false");
    return writeEntries(path, entries);
}

bool saveSettings(const std::string &path, const Settings &settings,
                  bool write_voice_chat = true, bool write_text_chat = true,
                  bool write_cpu_costumes = true)
{
    SettingEntries entries;
    if (!readEntries(path, entries)) return false;
    const auto put = [&entries](const char *key, const std::string &value) { putEntry(entries, key, value); };
    put("game", std::string("\"") + settings.game + "\"");
    put("height", std::to_string(settings.height));
    put("displayMode", std::string("\"") + settings.display_mode + "\"");
    put("msaa", std::to_string(settings.msaa));
    put("smaa", settings.smaa ? "true" : "false");
    put("sharpen", std::string("\"") + settings.sharpen + "\"");
    put("ambientOcclusion", settings.ao ? "true" : "false");
    put("lighting", settings.per_pixel_lighting ? "\"per-pixel\"" : "\"original\"");
    put("toneMapping", std::string("\"") + settings.tone_mapping + "\"");
    put("uiUpscale", settings.ui_upscale ? "true" : "false");
    put("menuCategories", settings.menu_categories ? "true" : "false");
    put("widescreen", settings.screen != "4:3" ? "true" : "false");
    put("screen", std::string("\"") + settings.screen + "\"");
    put("fps", std::to_string(settings.fps));
    put("vrr", settings.vrr ? "true" : "false");
    put("skipIntro", settings.skip_intro ? "true" : "false");
    put("checkUpdates", settings.check_updates ? "true" : "false");
    put("unlockAll", settings.unlock_all ? "true" : "false");
    put("surround", settings.surround ? "true" : "false");
    put("hitVoices", settings.hit_voices ? "true" : "false");
    // Off preserves the previously chosen volume (matching pc_settings_store.cpp).
    if (settings.hit_voices)
        put("hitVoiceVolume", std::string("\"") + settings.hit_voice_volume + "\"");
    // Keep newer in-game chat settings unless this launcher row was edited or missing on disk.
    if (write_voice_chat || findEntry(entries, "voiceChat") == nullptr) {
        put("voiceChat", std::string("\"") + settings.voice_chat + "\"");
    }
    if (write_text_chat || findEntry(entries, "textChat") == nullptr) {
        put("textChat", std::string("\"") + settings.text_chat + "\"");
    }
    put("freeCamera", settings.free_camera ? "true" : "false");
    put("swimsuits", settings.swimsuits ? "true" : "false");
    put("swimsuit_start_favorite", settings.start_favorite ? "true" : "false");
    // Keep newer in-game CPU costume settings unless this launcher row was edited or missing on disk.
    if (write_cpu_costumes || findEntry(entries, "randomCpuCostumes") == nullptr ||
        findEntry(entries, "cpuDoa1Costumes") == nullptr) {
        put("randomCpuCostumes", settings.random_cpu_costumes ? "true" : "false");
        put("cpuDoa1Costumes", settings.cpu_doa1_costumes ? "true" : "false");
    }
    put("addedCostumes", settings.added_costumes ? "true" : "false");
    put("christie", settings.christie ? "true" : "false");
    put("dedicationCard", settings.dedication ? "true" : "false");
    put("classicStageSelect", settings.classic_stage_select ? "true" : "false");
    put("textureDump", std::string("\"") + settings.texture_dump + "\"");
    put("keyboardPort", std::to_string(settings.keyboard_port & 3));
    if (!settings.game_source.empty()) put("game_source", "\"" + jsonEscape(settings.game_source) + "\"");
    return writeEntries(path, entries);
}

bool writeEntries(const std::string &path, const SettingEntries &entries)
{
    const std::string temp = path + ".tmp";
    {
        std::ofstream file(temp, std::ios::trunc);
        file << "{\n";
        for (size_t i = 0; i < entries.size(); ++i)
            file << (i == 0 ? "  \"" : ",\n  \"") << entries[i].first << "\": " << entries[i].second;
        file << "\n}\n";
        file.close();
        if (!file) {
            std::remove(temp.c_str());
            return false;
        }
    }
    std::error_code error;
    std::filesystem::rename(temp, path, error);
    if (error) std::remove(temp.c_str());
    return !error;
}

bool pointInRect(float x, float y, const SDL_FRect &r)
{
    return r.w > 0 && r.h > 0 && x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

bool isIsoExtension(const std::string &path)
{
    return endsWithIgnoreCase(path, ".iso") || endsWithIgnoreCase(path, ".xiso");
}

bool isCardImageExtension(const std::string &path)
{
    return endsWithIgnoreCase(path, ".cci") || endsWithIgnoreCase(path, ".3ds");
}

bool isDiscArchiveFile(const std::string &path)
{
    const std::string name = baseName(path);
    return SDL_strcasecmp(name.c_str(), "bgm.afs") == 0
        || SDL_strcasecmp(name.c_str(), "snd.afs") == 0
        || SDL_strcasecmp(name.c_str(), "datahdd.afs") == 0
        || SDL_strcasecmp(name.c_str(), "datadvd.afs") == 0
        || SDL_strcasecmp(name.c_str(), "bgm.ssw") == 0;
}

std::string normalizeDiscPick(const std::string &path)
{
    SDL_PathInfo info;
    if (!isDiscArchiveFile(path) || !SDL_GetPathInfo(path.c_str(), &info) || info.type != SDL_PATHTYPE_FILE)
        return path;
    const std::filesystem::path parent = std::filesystem::path(path).parent_path();
    if (parent.empty()) return path;
    if (SDL_strcasecmp(baseName(path).c_str(), "bgm.ssw") == 0
        && SDL_strcasecmp(parent.filename().string().c_str(), "sound") == 0) {
        const std::filesystem::path romfs = parent.parent_path();
        return romfs.empty() ? parent.string() : romfs.string();
    }
    return parent.string();
}

// Same canonical names private/keyboard.json uses (recomp-runtime/input_bindings.c).
bool canonicalKeyName(const std::string &name, std::string &canonical)
{
    if (name.empty()) { canonical.clear(); return true; }
    if (name.size() == 1) {
        const char c = static_cast<char>(std::toupper(static_cast<unsigned char>(name[0])));
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
            canonical = std::string(1, c);
            return true;
        }
        return false;
    }
    static const char *const named[] = {
        "Backspace", "Tab", "Enter", "Shift", "Ctrl", "Esc", "Space",
        "Left", "Up", "Right", "Down",
        "F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "F12"
    };
    for (const char *each : named) {
        if (SDL_strcasecmp(name.c_str(), each) == 0) {
            canonical = each;
            return true;
        }
    }
    return false;
}

// The game reads key positions, not the layout's letters (virtualKey, d3d_presenter_sdl_gpu.cpp),
// and has no keypad Enter.
bool keyNameFromScancode(SDL_Scancode code, std::string &name)
{
    if (code >= SDL_SCANCODE_A && code <= SDL_SCANCODE_Z) {
        name = std::string(1, static_cast<char>('A' + (code - SDL_SCANCODE_A)));
        return true;
    }
    if (code >= SDL_SCANCODE_1 && code <= SDL_SCANCODE_9) {
        name = std::string(1, static_cast<char>('1' + (code - SDL_SCANCODE_1)));
        return true;
    }
    if (code >= SDL_SCANCODE_F1 && code <= SDL_SCANCODE_F9) {
        name = "F" + std::to_string(1 + (code - SDL_SCANCODE_F1));
        return true;
    }
    switch (code) {
    case SDL_SCANCODE_0: name = "0"; return true;
    case SDL_SCANCODE_BACKSPACE: name = "Backspace"; return true;
    case SDL_SCANCODE_TAB: name = "Tab"; return true;
    case SDL_SCANCODE_RETURN: name = "Enter"; return true;
    case SDL_SCANCODE_LSHIFT:
    case SDL_SCANCODE_RSHIFT: name = "Shift"; return true;
    case SDL_SCANCODE_LCTRL:
    case SDL_SCANCODE_RCTRL: name = "Ctrl"; return true;
    case SDL_SCANCODE_ESCAPE: name = "Esc"; return true;
    case SDL_SCANCODE_SPACE: name = "Space"; return true;
    case SDL_SCANCODE_LEFT: name = "Left"; return true;
    case SDL_SCANCODE_UP: name = "Up"; return true;
    case SDL_SCANCODE_RIGHT: name = "Right"; return true;
    case SDL_SCANCODE_DOWN: name = "Down"; return true;
    case SDL_SCANCODE_F12: name = "F12"; return true;
    default: return false;
    }
}

bool sameBindingKind(int i, int j)
{
    return (i >= kFirstMenuKey) == (j >= kFirstMenuKey);
}

struct OptionalDisc {
    std::string id;
    std::string title;
    std::string summary;
    bool imported = false;
    std::string found;
};

struct FontFace {
    std::vector<unsigned char> data;
    stbtt_fontinfo info{};
    bool ready = false;
};

struct TextCacheEntry {
    SDL_Texture *texture = nullptr;
    float width = 0, height = 0;
};

// Loads a TrueType font from the first existing candidate path.
bool readBytes(const std::string &path, std::vector<unsigned char> &out)
{
    std::ifstream file(path, std::ios::binary);
    if (!file) return false;
    file.seekg(0, std::ios::end);
    const std::streamoff size = file.tellg();
    if (size <= 0 || size > 64 * 1024 * 1024) return false;
    file.seekg(0, std::ios::beg);
    out.resize(static_cast<size_t>(size));
    return static_cast<bool>(file.read(reinterpret_cast<char *>(out.data()), size));
}

bool validateFontData(const std::vector<unsigned char> &data, int offset)
{
    const auto readU16 = [&](size_t at) -> uint16_t {
        return static_cast<uint16_t>((static_cast<uint16_t>(data[at]) << 8) | data[at + 1]);
    };
    const auto readU32 = [&](size_t at) -> uint32_t {
        return (static_cast<uint32_t>(data[at]) << 24) | (static_cast<uint32_t>(data[at + 1]) << 16) |
            (static_cast<uint32_t>(data[at + 2]) << 8) | static_cast<uint32_t>(data[at + 3]);
    };
    if (offset < 0) return false;
    const size_t base = static_cast<size_t>(offset);
    if (base > data.size() || data.size() - base < 12) return false;
    const size_t num_tables = readU16(base + 4);
    if (num_tables > (data.size() - base - 12) / 16) return false;
    size_t cmap = 0, cmap_len = 0;
    for (size_t i = 0; i < num_tables; ++i) {
        const size_t rec = base + 12 + i * 16;
        const uint32_t tbl_off = readU32(rec + 8);
        const uint32_t tbl_len = readU32(rec + 12);
        if (tbl_off > data.size() || tbl_len > data.size() - tbl_off) return false;
        if (data[rec] == 'c' && data[rec + 1] == 'm' && data[rec + 2] == 'a' && data[rec + 3] == 'p') {
            cmap = tbl_off;
            cmap_len = tbl_len;
        }
    }
    if (cmap_len >= 4) {
        const size_t enc_count = readU16(cmap + 2);
        if (enc_count > (cmap_len - 4) / 8) return false;
        for (size_t i = 0; i < enc_count; ++i) {
            const size_t rec = cmap + 4 + i * 8;
            const uint32_t sub_rel = readU32(rec + 4);
            if (sub_rel > cmap_len || cmap_len - sub_rel < 2) return false;
            const size_t sub = cmap + sub_rel;
            const uint16_t format = readU16(sub);
            if (format == 4) {
                if (cmap_len - sub_rel < 14) return false;
                const uint16_t sub_len = readU16(sub + 2);
                const uint16_t seg_count_x2 = readU16(sub + 6);
                if (sub_len < 16 || sub_len > cmap_len - sub_rel || (seg_count_x2 & 1u) != 0) return false;
                const size_t seg_count = seg_count_x2 / 2;
                if (seg_count == 0 || 16 + seg_count * 8 > sub_len) return false;
                const size_t id_range_pos = 16 + seg_count * 6;
                for (size_t s = 0; s < seg_count; ++s) {
                    const uint16_t start = readU16(sub + 16 + seg_count * 2 + s * 2);
                    const uint16_t end = readU16(sub + 14 + s * 2);
                    if (end < start) return false;
                    const uint16_t range_off = readU16(sub + id_range_pos + s * 2);
                    if (range_off != 0) {
                        const size_t first = id_range_pos + s * 2 + range_off;
                        const size_t bytes = static_cast<size_t>(end - start + 1) * 2;
                        if (first > sub_len || bytes > sub_len - first) return false;
                    }
                }
            }
        }
    }
    return true;
}

bool loadFontFace(const std::string &path, FontFace &face)
{
    if (!readBytes(path, face.data) || face.data.size() < 12) { face.data.clear(); return false; }
    const int offset = stbtt_GetFontOffsetForIndex(face.data.data(), 0);
    if (!validateFontData(face.data, offset) || !stbtt_InitFont(&face.info, face.data.data(), offset)) {
        face.data.clear();
        return false;
    }
    face.ready = true;
    return true;
}

struct Launcher {
    SDL_Renderer *renderer = nullptr;
    SDL_Texture *background = nullptr;
    SDL_Texture *hero_shade = nullptr;
    SDL_Texture *cross = nullptr, *circle = nullptr, *l1 = nullptr, *r1 = nullptr;
    SDL_Cursor *arrow_cursor = nullptr, *hand_cursor = nullptr;
    bool using_hand = false;
    int choice[ITEM_COUNT] = {};
    int defaults[ITEM_COUNT] = {};
    int menu = kGamePage, row = 0;
    float scroll_px = 0, max_scroll_px = 0;
    int hover_tab = -1, hover_row = -1, hover_seg = -1;
    bool hover_cancel = false, hover_play = false, hover_reset = false, hover_discord = false;
    bool in_page = true;
    bool built = false;
    bool disc_missing_doa1u = false;
    bool needs_rebuild = false;
    bool update_build = false;
    bool updater_available = false;
    bool gamepad_mode = false;
    SDL_Window *window = nullptr;
    // Two-press confirmation for Reset Defaults so a single misclick never wipes settings.
    int reset_armed_page = -1;
    Uint64 reset_armed_until = 0;
    // Builds and imports share a single child process slot and separate logs under private/.
    // task_progress sits in its own banner so row descriptions stay visible on every page during builds.
    std::string game_source, notice, task_progress, imported_discs_summary;
    SDL_Process *build = nullptr;
    enum class TaskKind { Build, Import };
    TaskKind task_kind = TaskKind::Build;
    enum class Disc { None, Game, ImportDisc, BackupAccount, RestoreAccount }; // what the open file dialog is for
    Disc picking = Disc::None;
    SDL_Process *optional_plan = nullptr;
    std::vector<OptionalDisc> optional_discs;
    size_t optional_prompt_index = 0;
    bool optional_use_all = false; // Use All was chosen: take every later found disc without asking
    bool waiting_optional_file = false;
    std::string voice_receipt_before_build;
    bool hit_voices_edited_during_task = false;
    bool voice_chat_edited = false;
    bool text_chat_edited = false;
    bool cpu_costumes_edited = false;
    std::string optional_last_error;
    // Disc detection via tools/import_soundtrack.py --detect.
    SDL_Process *detect = nullptr;
    std::string detect_path;
    bool detect_fallback_build = false;

    std::string readVoiceReceiptStamp() const
    {
        const std::string path = root + "/private/doa4-voice-all/.import-complete";
        std::error_code ec;
        const auto mtime = std::filesystem::last_write_time(path, ec);
        if (ec) return "";
        std::ifstream file(path, std::ios::binary);
        if (!file) return "";
        const std::string content{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
        return std::to_string(mtime.time_since_epoch().count()) + ":" + content;
    }
    int build_pid = 0;
    bool stop_armed = false;
    Uint64 build_start = 0, next_log = 0, stop_deadline = 0;
    // tools/update.py runs as a child process. pending is the newer version a check found.
    std::string root, pending, status;
    SDL_Process *update = nullptr;
    bool installing = false, quiet = false;
    SDL_FRect tab_rects[kPageCount] = {};
    SDL_FRect cancel_rect{0, 0, 0, 0}, play_rect{0, 0, 0, 0}, reset_rect{0, 0, 0, 0}, discord_rect{0, 0, 0, 0};
    std::vector<SDL_FRect> row_rects;
    std::vector<std::vector<SDL_FRect>> seg_rects;

    // Crisp TrueType text: system sans-serif fonts rasterized through stb_truetype at the
    // physical output scale, with rounded-rect masks for anti-aliased panels and controls.
    FontFace regular_font, bold_font;
    bool bold_faux = false;
    float phys_scale = 1.0f;
    std::unordered_map<std::string, TextCacheEntry> text_cache;
    std::unordered_map<uint64_t, SDL_Texture *> round_cache;

    // In-launcher Key Bindings editor (Gameplay > Key Bindings).
    bool bindings_open = false;
    std::array<std::string, kBindingCount> binding_values{};
    int binding_selected = 0;
    int binding_listening = -1;
    std::string bindings_hint;
    std::array<SDL_FRect, kBindingCount> binding_button_rects{};
    SDL_FRect bind_panel_rect{0, 0, 0, 0}, bind_defaults_rect{0, 0, 0, 0}, bind_cancel_rect{0, 0, 0, 0}, bind_save_rect{0, 0, 0, 0};
    int hover_binding = -1;
    bool hover_bind_defaults = false, hover_bind_cancel = false, hover_bind_save = false;

    bool doa1uSelected() const { return choice[GAME] == 1; }
    std::string selectedGame() const { return kGames[choice[GAME] & 1]; }
    bool isPageVisible(int m) const { return !(doa1uSelected() && m == kJukeboxPage); }
    // Settings only DOA2U honours (runner.cpp) stay hidden while DOA1U is selected.
    bool isItemVisible(int item) const
    {
        if (!doa1uSelected()) return true;
        switch (item) {
        case HIT_VOICES: case SKIP_INTRO: case MAIN_MENU: case UNLOCKS:
        case CPU_COSTUMES: case ADDED_COSTUMES: case CHRISTIE: case FREE_CAMERA: case SWIMSUITS: case START_FAVORITE:
        case DEDICATION: case STAGE_SELECT: case TEXTURE_DUMP: case IMPORT_DISC: case MUSIC_FOLDER:
            return false;
        default:
            return true;
        }
    }
    std::vector<int> rows() const
    {
        std::vector<int> visible;
        for (int item : kPages[menu].rows)
            if (isItemVisible(item)) visible.push_back(item);
        return visible;
    }
    void refreshGameState()
    {
        const std::string game = selectedGame();
        disc_missing_doa1u = game == "doa1u" && discMissingDoa1u(root);
        const char *runner = game == "doa1u" ? "/build/recomp-program/recomp_doa1u_runner"
            : "/build/recomp-program/recomp_program_runner";
        built = !disc_missing_doa1u && SDL_GetPathInfo((root + runner).c_str(), nullptr);
        needs_rebuild = built && needsUpdateRebuild(root, game);
        if (window != nullptr)
            SDL_SetWindowTitle(window, doa1uSelected() ? "Dead or Alive 1 Ultimate" : "Dead or Alive 2 Ultimate");
        if (!isPageVisible(menu)) { menu = kGamePage; row = 0; scroll_px = 0; }
        clampScroll();
    }
    bool hasTask() const { return build != nullptr || optional_plan != nullptr || waiting_optional_file || detect != nullptr; }
    bool hasTaskBar() const { return hasTask() || installing; }
    bool canCancelTask() const { return build != nullptr || optional_plan != nullptr || detect != nullptr; }
    float listStartY() const { return menu == kGamePage ? kGameListTopY : kListTopY; }
    float listBottom() const { return hasTaskBar() ? kTaskBarY - 6 : kFooterY - 8; }
    float currentRowH() const { return menu == kGamePage ? kGameRowH : kRowH; }

    int rowIndexOf(int item) const
    {
        const auto &r = rows();
        for (size_t i = 0; i < r.size(); ++i)
            if (r[i] == item) return static_cast<int>(i);
        return 0;
    }

    void computeRowLayout(std::vector<float> &y_tops, float &total_h) const
    {
        const auto &r = rows();
        y_tops.resize(r.size());
        float y = 0;
        const float rh = currentRowH();
        for (size_t i = 0; i < r.size(); ++i) {
            if (kRows[r[i]].section != nullptr) {
                if (i > 0) y += kSectionGap;
                y += kSectionH;
            }
            y_tops[i] = y;
            y += rh + kRowGap;
        }
        total_h = y;
    }

    void clampScroll()
    {
        const auto &r = rows();
        if (r.empty()) { row = 0; scroll_px = 0; max_scroll_px = 0; return; }
        row = std::clamp(row, 0, static_cast<int>(r.size()) - 1);
        std::vector<float> y_tops;
        float total_h = 0;
        computeRowLayout(y_tops, total_h);
        const float view_h = std::max(40.0f, listBottom() - listStartY());
        max_scroll_px = std::max(0.0f, total_h - view_h);
        float row_top = y_tops[row];
        if (kRows[r[row]].section != nullptr) row_top = std::max(0.0f, row_top - kSectionH);
        const float row_bot = y_tops[row] + currentRowH();
        if (row_top < scroll_px) scroll_px = row_top;
        else if (row_bot > scroll_px + view_h) scroll_px = row_bot - view_h;
        scroll_px = std::clamp(scroll_px, 0.0f, max_scroll_px);
    }

    int hitTab(float x, float y) const
    {
        for (int m = 0; m < kPageCount; ++m)
            if (pointInRect(x, y, tab_rects[m])) return m;
        return -1;
    }

    int hitRow(float x, float y) const
    {
        if (y < listStartY() || y >= listBottom()) return -1;
        for (size_t i = 0; i < row_rects.size(); ++i)
            if (pointInRect(x, y, row_rects[i])) return static_cast<int>(i);
        return -1;
    }

    int hitSeg(int row_idx, float x, float y) const
    {
        if (row_idx < 0 || row_idx >= static_cast<int>(seg_rects.size())) return -1;
        for (size_t s = 0; s < seg_rects[row_idx].size(); ++s)
            if (pointInRect(x, y, seg_rects[row_idx][s])) return static_cast<int>(s);
        return -1;
    }

    static std::string choiceText(int item, int value)
    {
        if (value >= 0 && value < static_cast<int>(g_choice_labels[item].size())) return g_choice_labels[item][value];
        switch (item) {
        case RESOLUTION: return std::to_string(kHeights[value]) + "p";
        case DISPLAY_MODE: return kDisplayLabels[value];
        case MSAA: return kSamples[value] == 1 ? "Off" : std::to_string(kSamples[value]) + "x";
        case SHARPEN: return kSharpenLabels[value];
        case AO: return value ? "On" : "Off";
        case LIGHTING: return value ? "Per-pixel" : "Original";
        case TONEMAP: return kToneMapLabels[value];
        case WIDESCREEN: return kScreens[value];
        case FPS: return std::to_string(kFpsValues[value]) + " fps";
        case SURROUND: return value ? "5.1" : "Stereo";
        case HIT_VOICES: return kHitVoiceLabels[value];
        case VOICE_CHAT: return kVoiceChatLabels[value];
        case TEXT_CHAT: return kTextChatLabels[value];
        case SKIP_INTRO: return value ? "Skip" : "Play";
        case MAIN_MENU: return value ? "Original" : "Grouped";
        case UNLOCKS: return value ? "Earn" : "Everything";
        case CPU_COSTUMES: return value == 2 ? "No DOA1" : value ? "Random" : "Default";
        case DEDICATION: return value ? "Hide" : "Show";
        case STAGE_SELECT: return value ? "Original" : "Wide Hero";
        case TEXTURE_DUMP: return kDumpLabels[value];
        case KEYBOARD_PORT: return kKeyboardPortLabels[value & 3];
        case GAME: return kGameLabels[value & 1];
        default: return value ? "On" : "Off";
        }
    }

    std::string valueText(int item) const
    {
        if (item == UPDATE) return update != nullptr ? "Working" : pending.empty() ? "Check" : "Install";
        if (item == CHOOSE_ISO) return "Choose ISO";
        if (item == IMPORT_DISC) return "Choose Disc";
        if (item == MUSIC_FOLDER) return "Open";
        if (item == BACKUP_ACCOUNT) return "Backup";
        if (item == RESTORE_ACCOUNT) return "Restore";
        if (item == BUG_REPORT) return "Create";
        if (item == KEY_BINDINGS) return "Open Editor";
        if (item == PLAY) return "Launch";
        return choiceText(item, choice[item]);
    }

    std::string importedDiscsSummary() const
    {
        std::error_code ec;
        std::vector<std::string> imported;
        if (std::filesystem::is_regular_file(root + "/mods/doa1ps1-costumes/costumes/._doa1ps1_manifest.json", ec))
            imported.emplace_back("DOA1");
        if (std::filesystem::is_regular_file(root + "/mods/doa2hc-costumes/costumes/._doa2hc_manifest.json", ec))
            imported.emplace_back("DOA2HC");
        if (std::filesystem::is_regular_file(root + "/jukebox/doa3/tracks.txt", ec)
            || std::filesystem::is_regular_file(root + "/mods/.doa3-costumes.json", ec)
            || std::filesystem::is_regular_file(root + "/private/christie/christie.bin", ec))
            imported.emplace_back("DOA3");
        if (std::filesystem::is_regular_file(root + "/jukebox/doa4/tracks.txt", ec)
            || std::filesystem::is_regular_file(root + "/private/doa4-voice-all/.import-complete", ec)
            || std::filesystem::is_regular_file(root + "/mods/.doa4-costumes.json", ec))
            imported.emplace_back("DOA4");
        bool has_doaxbv_path = false;
        {
            std::ifstream file(root + "/private/doaxbv-path.txt");
            std::string line;
            if (std::getline(file, line))
                has_doaxbv_path = line.find_first_not_of(" \t\r\n") != std::string::npos;
        }
        if (std::filesystem::is_regular_file(root + "/jukebox/doaxbv/tracks.txt", ec) || has_doaxbv_path)
            imported.emplace_back("DOAX");
        if (std::filesystem::is_regular_file(root + "/private/doax2-suits.pack", ec))
            imported.emplace_back("DOAX2");
        if (std::filesystem::is_regular_file(root + "/jukebox/doad/tracks.txt", ec))
            imported.emplace_back("DOAD");
        if (imported.empty()) return "Optional discs";
        std::string text;
        for (size_t i = 0; i < imported.size(); ++i)
            text += (i == 0 ? "" : ", ") + imported[i];
        return text;
    }

    void refreshImportedDiscsSummary()
    {
        imported_discs_summary = importedDiscsSummary();
    }

    std::string rowDetail(int item) const
    {
        if (item == CHOOSE_ISO) {
            if (game_source.empty()) return "No ISO selected";
            return baseName(game_source);
        }
        if (item == IMPORT_DISC) return imported_discs_summary;
        if (item == UPDATE) {
            if (!pending.empty()) return "v" + pending + " available";
            return updater_available ? "Up to date" : "Source checkout";
        }
        return "";
    }

    void setChoice(int item, int value)
    {
        choice[item] = value;
        if (item == HIT_VOICES && build != nullptr) hit_voices_edited_during_task = true;
        if (item == VOICE_CHAT) voice_chat_edited = true;
        if (item == TEXT_CHAT) text_chat_edited = true;
        if (item == CPU_COSTUMES) cpu_costumes_edited = true;
        if (item == GAME) refreshGameState();
    }

    void change(int item, int step)
    {
        setChoice(item, wrapIndex(choice[item] + step, kRows[item].count));
    }

    std::string updateStatus() const
    {
        if (!updater_available) return "Updates are for the release ZIP; this is a source checkout";
        if (!status.empty()) return status;
        if (!pending.empty()) return "Version " + pending + " is available. Choose Install";
        return kRows[UPDATE].info;
    }

    // The albums tools/import_soundtrack.py has put in jukebox/ for the game's Jukebox.
    std::string jukeboxStatus() const
    {
        std::vector<std::string> albums;
        for (const char *id : {"doa3", "doa4", "doaxbv", "doad"}) {
            std::error_code ec;
            if (std::filesystem::is_regular_file(root + "/jukebox/" + id + "/tracks.txt", ec)) {
                std::string label = id;
                if (label == "doaxbv") label = "DOAX";
                else for (char &c : label) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
                albums.push_back(label);
            }
        }
        if (!albums.empty()) {
            std::string text = "In the Jukebox: DOA2U";
            for (const std::string &album : albums) text += ", " + album;
            return text + ". Import more discs on the Game page";
        }
        return "Import a DOA3, DOA4, DOAXBV, or Dimensions disc on the Game page to add its soundtrack";
    }

    std::string pageInfo() const
    {
        if (menu == kUpdatePage) return updateStatus();
        if (menu == kJukeboxPage) return jukeboxStatus();
        if (doa1uSelected() && menu == kAudioPage) return "Surround output and online chat";
        if (doa1uSelected() && menu == kGameplayPage) return "Keyboard controls";
        return kPages[menu].info;
    }

    std::string rowInfo(int item) const
    {
        if (item == CHOOSE_ISO) return buildStatus();
        if (item == UPDATE) return updateStatus();
        if (item == PLAY && !doa1uSelected()) return kPlayHint;
        return kRows[item].info;
    }

    void clearNotice()
    {
        notice.clear();
        if (SDL_GetTicks() >= reset_armed_until) reset_armed_page = -1;
    }

    std::string pythonExecutable() const
    {
        std::string python = root + "/private/venv/bin/python3";
        if (!SDL_GetPathInfo(python.c_str(), nullptr)) python = "python3";
        return python;
    }

    // ---------------------------------------------------------------------------------------
    // TrueType font decoding, rasterization and text caches
    // ---------------------------------------------------------------------------------------
    void loadFonts()
    {
        static const char *const regular_paths[] = {
            "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
            "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
            "/usr/share/fonts/truetype/liberation2/LiberationSans-Regular.ttf",
            "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
            "/usr/share/fonts/noto/NotoSans-Regular.ttf",
            "/usr/share/fonts/truetype/ubuntu/Ubuntu-R.ttf",
            "/usr/share/fonts/truetype/freefont/FreeSans.ttf",
            "/usr/share/fonts/TTF/DejaVuSans.ttf",
            "/usr/share/fonts/dejavu/DejaVuSans.ttf",
            "/usr/share/fonts/liberation-sans/LiberationSans-Regular.ttf",
            "/usr/share/fonts/gnu-free/FreeSans.ttf",
        };
        static const char *const bold_paths[] = {
            "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
            "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf",
            "/usr/share/fonts/truetype/liberation2/LiberationSans-Bold.ttf",
            "/usr/share/fonts/truetype/noto/NotoSans-Bold.ttf",
            "/usr/share/fonts/noto/NotoSans-Bold.ttf",
            "/usr/share/fonts/truetype/ubuntu/Ubuntu-B.ttf",
            "/usr/share/fonts/truetype/freefont/FreeSansBold.ttf",
            "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf",
            "/usr/share/fonts/dejavu/DejaVuSans-Bold.ttf",
            "/usr/share/fonts/liberation-sans/LiberationSans-Bold.ttf",
            "/usr/share/fonts/gnu-free/FreeSansBold.ttf",
        };
        for (const char *path : regular_paths)
            if (loadFontFace(path, regular_font)) break;
        if (!regular_font.ready) {
            // Distribution fallback: find a sans-serif TTF under the standard font folders.
            std::vector<std::string> found;
            std::error_code ec;
            for (const char *dir : {"/usr/share/fonts", "/usr/local/share/fonts"}) {
                if (!std::filesystem::is_directory(dir, ec)) continue;
                for (std::filesystem::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
                    std::error_code file_ec;
                    if (!it->is_regular_file(file_ec)) continue;
                    const std::string path = it->path().string();
                    const std::string lower = lowerAscii(path);
                    if (endsWithIgnoreCase(lower, ".ttf") && lower.find("sans") != std::string::npos &&
                        lower.find("mono") == std::string::npos && lower.find("serif") == std::string::npos)
                        found.push_back(path);
                }
                if (!found.empty()) break;
            }
            std::sort(found.begin(), found.end());
            for (const std::string &path : found)
                if (loadFontFace(path, regular_font)) break;
        }
        for (const char *path : bold_paths)
            if (loadFontFace(path, bold_font)) break;
        if (!bold_font.ready) {
            std::error_code ec;
            for (const char *dir : {"/usr/share/fonts", "/usr/local/share/fonts"}) {
                if (!std::filesystem::is_directory(dir, ec)) continue;
                std::vector<std::string> found;
                for (std::filesystem::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
                    std::error_code file_ec;
                    if (!it->is_regular_file(file_ec)) continue;
                    const std::string path = it->path().string();
                    const std::string lower = lowerAscii(path);
                    if (endsWithIgnoreCase(lower, ".ttf") && lower.find("sans") != std::string::npos &&
                        lower.find("bold") != std::string::npos && lower.find("mono") == std::string::npos &&
                        lower.find("serif") == std::string::npos)
                        found.push_back(path);
                }
                std::sort(found.begin(), found.end());
                for (const std::string &path : found)
                    if (loadFontFace(path, bold_font)) break;
                if (bold_font.ready) break;
            }
        }
        bold_faux = regular_font.ready && !bold_font.ready;
    }

    const stbtt_fontinfo *fontFor(TextFace face, bool &faux) const
    {
        faux = false;
        if (!regular_font.ready) return nullptr;
        if (face == TextFace::Bold && bold_font.ready) return &bold_font.info;
        if (face == TextFace::Bold) faux = true;
        return &regular_font.info;
    }

    void clearTextures()
    {
        for (auto &entry : text_cache)
            if (entry.second.texture != nullptr) SDL_DestroyTexture(entry.second.texture);
        text_cache.clear();
        for (auto &entry : round_cache)
            if (entry.second != nullptr) SDL_DestroyTexture(entry.second);
        round_cache.clear();
    }

    void updateRenderScale()
    {
        int ow = 0, oh = 0;
        SDL_GetCurrentRenderOutputSize(renderer, &ow, &oh);
        float scale = (ow > 0 && oh > 0) ? std::min(static_cast<float>(ow) / kWidth, static_cast<float>(oh) / kHeight) : 1.0f;
        if (scale < 0.25f) scale = 0.25f;
        if (std::fabs(scale - phys_scale) > 0.01f) {
            phys_scale = scale;
            clearTextures();
        }
    }

    float textWidth(const std::string &value, TextStyle style) const
    {
        if (value.empty()) return 0;
        bool faux = false;
        const stbtt_fontinfo *font = fontFor(style.face, faux);
        if (font == nullptr) {
            const std::vector<std::string> units = utf8Units(value);
            return static_cast<float>(units.size()) * 8.0f;
        }
        const float scale = stbtt_ScaleForPixelHeight(font, style.size);
        float width = 0;
        int previous = 0;
        for (const int cp : decodeUtf8(value)) {
            int advance = 0, lsb = 0;
            stbtt_GetCodepointHMetrics(font, cp, &advance, &lsb);
            width += advance * scale;
            if (previous != 0) width += stbtt_GetCodepointKernAdvance(font, previous, cp) * scale;
            previous = cp;
        }
        return width;
    }

    std::string fitText(const std::string &value, TextStyle style, float max_px) const
    {
        if (textWidth(value, style) <= max_px) return value;
        std::string cut = value;
        while (!cut.empty() && textWidth(cut + "...", style) > max_px) trimLastCodepoint(cut);
        return cut + "...";
    }

    std::vector<std::string> wrapText(const std::string &value, TextStyle style, float max_px, int max_lines) const
    {
        std::vector<std::string> lines;
        if (value.empty()) return lines;
        const std::vector<std::string> units = utf8Units(value);
        size_t start = 0;
        while (start < units.size()) {
            while (start < units.size() && units[start] == " ") ++start;
            if (start >= units.size()) break;
            std::string line;
            size_t break_at = std::string::npos;
            size_t i = start;
            while (i < units.size()) {
                if (units[i] == "\n") { ++i; break; }
                std::string candidate = line + units[i];
                if (!line.empty() && textWidth(candidate, style) > max_px) break;
                if (line.empty() && textWidth(candidate, style) > max_px) {
                    line = std::move(candidate);
                    ++i;
                    break;
                }
                line = std::move(candidate);
                if (units[i] == " ") break_at = i + 1;
                ++i;
            }
            if (i < units.size() && break_at != std::string::npos && break_at > start && break_at <= i) {
                line.clear();
                for (size_t k = start; k < break_at; ++k) line += units[k];
                while (!line.empty() && line.back() == ' ') line.pop_back();
                if (!line.empty()) lines.push_back(line);
                start = break_at;
            } else {
                while (!line.empty() && line.back() == ' ') line.pop_back();
                if (!line.empty()) lines.push_back(line);
                start = i > start ? i : start + 1;
            }
        }
        if (lines.empty()) lines.push_back("");
        if (static_cast<int>(lines.size()) > max_lines) {
            lines.resize(static_cast<size_t>(max_lines));
            std::string &last = lines.back();
            while (!last.empty() && textWidth(last + "...", style) > max_px) trimLastCodepoint(last);
            last += "...";
        }
        return lines;
    }

    TextCacheEntry *getTextTexture(const std::string &value, TextStyle style)
    {
        bool faux = false;
        const stbtt_fontinfo *font = fontFor(style.face, faux);
        if (font == nullptr) return nullptr;
        const bool bold_key = style.face == TextFace::Bold;
        const char *face_key = bold_key ? (bold_font.ready ? "B" : "b") : "R";
        const std::string key = std::string(face_key) + ":" + std::to_string(static_cast<int>(std::lround(style.size * 100.0f))) +
            ":" + std::to_string(static_cast<int>(std::lround(phys_scale * 1000.0f))) + ":" + value;
        const auto found = text_cache.find(key);
        if (found != text_cache.end()) return &found->second;

        const float logical_scale = stbtt_ScaleForPixelHeight(font, style.size);
        float advance_logical = 0;
        int previous = 0;
        const std::vector<int> codepoints = decodeUtf8(value);
        for (const int cp : codepoints) {
            int advance = 0, lsb = 0;
            stbtt_GetCodepointHMetrics(font, cp, &advance, &lsb);
            advance_logical += advance * logical_scale;
            if (previous != 0) advance_logical += stbtt_GetCodepointKernAdvance(font, previous, cp) * logical_scale;
            previous = cp;
        }

        const float raster_scale = stbtt_ScaleForPixelHeight(font, style.size * phys_scale);
        int ascent_units = 0, descent_units = 0, line_gap = 0;
        stbtt_GetFontVMetrics(font, &ascent_units, &descent_units, &line_gap);
        const int ascent_px = static_cast<int>(std::ceil(std::max(0, ascent_units) * raster_scale));
        const int descent_px = static_cast<int>(std::ceil(std::max(0, -descent_units) * raster_scale));
        const int tex_w = std::max(1, static_cast<int>(std::ceil(advance_logical * phys_scale)) + 2 + (faux ? 1 : 0));
        const int tex_h = std::max(1, ascent_px + descent_px + 2);
        const int baseline = 1 + ascent_px;
        std::vector<unsigned char> coverage(static_cast<size_t>(tex_w) * tex_h, 0);

        float pen_x = 1.0f;
        previous = 0;
        for (const int cp : codepoints) {
            if (previous != 0) pen_x += stbtt_GetCodepointKernAdvance(font, previous, cp) * raster_scale;
            int glyph_w = 0, glyph_h = 0, x_offset = 0, y_offset = 0;
            unsigned char *bitmap = stbtt_GetCodepointBitmapSubpixel(font, raster_scale, raster_scale, 0.0f, 0.0f,
                cp, &glyph_w, &glyph_h, &x_offset, &y_offset);
            if (bitmap != nullptr && glyph_w > 0 && glyph_h > 0) {
                const int gx = static_cast<int>(std::floor(pen_x)) + x_offset;
                const int gy = baseline + y_offset;
                const int faux_shift = faux ? 1 : 0;
                for (int y = 0; y < glyph_h; ++y) {
                    const int dy = gy + y;
                    if (dy < 0 || dy >= tex_h) continue;
                    for (int x = 0; x < glyph_w; ++x) {
                        const int dx = gx + x;
                        const unsigned char value_byte = bitmap[y * glyph_w + x];
                        if (value_byte == 0) continue;
                        for (int shift = 0; shift <= faux_shift; ++shift) {
                            const int sx = dx + shift;
                            if (sx < 0 || sx >= tex_w) continue;
                            unsigned char &dest = coverage[static_cast<size_t>(dy) * tex_w + sx];
                            dest = std::max(dest, value_byte);
                        }
                    }
                }
                stbtt_FreeBitmap(bitmap, nullptr);
            }
            int advance = 0, lsb = 0;
            stbtt_GetCodepointHMetrics(font, cp, &advance, &lsb);
            pen_x += advance * raster_scale;
            previous = cp;
        }

        std::vector<unsigned char> pixels(static_cast<size_t>(tex_w) * tex_h * 4);
        for (size_t i = 0; i < coverage.size(); ++i) {
            pixels[i * 4 + 0] = 255;
            pixels[i * 4 + 1] = 255;
            pixels[i * 4 + 2] = 255;
            pixels[i * 4 + 3] = coverage[i];
        }
        SDL_Texture *texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, tex_w, tex_h);
        if (texture == nullptr) return nullptr;
        SDL_UpdateTexture(texture, nullptr, pixels.data(), tex_w * 4);
        SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);
        SDL_SetTextureScaleMode(texture, SDL_SCALEMODE_LINEAR);
        TextCacheEntry entry;
        entry.texture = texture;
        entry.width = static_cast<float>(tex_w) / phys_scale;
        entry.height = static_cast<float>(tex_h) / phys_scale;
        if (text_cache.size() >= 512) {
            for (auto &old : text_cache)
                if (old.second.texture != nullptr) SDL_DestroyTexture(old.second.texture);
            text_cache.clear();
        }
        auto [inserted, ok] = text_cache.emplace(key, entry);
        if (!ok) { SDL_DestroyTexture(texture); return &inserted->second; }
        return &inserted->second;
    }

    void drawTextIn(const SDL_FRect &rect, const std::string &value, TextStyle style, Color color,
        Uint8 alpha = 255, int align = AlignLeft, bool ellipsis = true)
    {
        if (value.empty() || rect.w <= 0) return;
        if (!regular_font.ready) {
            // Graceful fallback when no system TTF exists: SDL's built-in 8x8 font.
            std::string text = value;
            const size_t units = utf8Units(text).size();
            if (ellipsis && static_cast<float>(units) * 8.0f > rect.w) {
                const size_t keep = rect.w > 24.0f ? static_cast<size_t>((rect.w - 24.0f) / 8.0f) : 1;
                text = utf8Truncate(text, keep) + "...";
            }
            const float width = static_cast<float>(utf8Units(text).size()) * 8.0f;
            float x = rect.x;
            if (align == AlignCenter) x = rect.x + (rect.w - width) * 0.5f;
            else if (align == AlignRight) x = rect.x + rect.w - width;
            const float y = rect.y + (rect.h - 8.0f) * 0.5f;
            SDL_SetRenderDrawColor(renderer, color.r, color.g, color.b, alpha);
            SDL_RenderDebugText(renderer, x, y, text.c_str());
            return;
        }
        std::string text = value;
        if (ellipsis && textWidth(text, style) > rect.w) text = fitText(text, style, rect.w);
        TextCacheEntry *entry = getTextTexture(text, style);
        if (entry == nullptr || entry->texture == nullptr) return;
        float x = rect.x;
        if (align == AlignCenter) x = rect.x + (rect.w - entry->width) * 0.5f;
        else if (align == AlignRight) x = rect.x + rect.w - entry->width;
        const float y = rect.y + (rect.h - entry->height) * 0.5f;
        const SDL_FRect dst{x, y, entry->width, entry->height};
        SDL_SetTextureColorMod(entry->texture, color.r, color.g, color.b);
        SDL_SetTextureAlphaMod(entry->texture, alpha);
        SDL_RenderTexture(renderer, entry->texture, nullptr, &dst);
    }

    void drawTextShadowed(const SDL_FRect &rect, const std::string &value, TextStyle style, Color color, int align)
    {
        const SDL_FRect shadow{rect.x + 2, rect.y + 2, rect.w, rect.h};
        drawTextIn(shadow, value, style, {20, 14, 10}, 230, align);
        drawTextIn(rect, value, style, color, 255, align);
    }

    // ---------------------------------------------------------------------------------------
    // SDL drawing primitives
    // ---------------------------------------------------------------------------------------
    void fill(const SDL_FRect &rect, Color color, Uint8 alpha = 255)
    {
        if (rect.w <= 0 || rect.h <= 0) return;
        SDL_SetRenderDrawColor(renderer, color.r, color.g, color.b, alpha);
        SDL_RenderFillRect(renderer, &rect);
    }

    SDL_Texture *roundedMask(int w, int h, int radius, int border_width, bool border)
    {
        const uint64_t key = (static_cast<uint64_t>(w) << 48) | (static_cast<uint64_t>(h) << 32) |
            (static_cast<uint64_t>(radius) << 16) | static_cast<uint64_t>(border_width) | (border ? (1ull << 63) : 0);
        const auto found = round_cache.find(key);
        if (found != round_cache.end()) return found->second;

        std::vector<unsigned char> pixels(static_cast<size_t>(w) * h * 4, 0);
        const float half_w = w * 0.5f, half_h = h * 0.5f;
        const float r = static_cast<float>(std::clamp(radius, 0, std::min(w, h) / 2));
        const float bw = static_cast<float>(std::max(0, border_width));
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const float px = x + 0.5f, py = y + 0.5f;
                const float qx = std::fabs(px - half_w) - (half_w - r);
                const float qy = std::fabs(py - half_h) - (half_h - r);
                const float ax = std::max(qx, 0.0f), ay = std::max(qy, 0.0f);
                const float d = std::sqrt(ax * ax + ay * ay) + std::min(std::max(qx, qy), 0.0f) - r;
                const float outer = std::clamp(0.5f - d, 0.0f, 1.0f);
                float coverage = outer;
                if (border) {
                    const float inner = std::clamp(0.5f - (d + bw), 0.0f, 1.0f);
                    coverage = std::max(0.0f, outer - inner);
                }
                const size_t at = (static_cast<size_t>(y) * w + x) * 4;
                pixels[at + 0] = 255;
                pixels[at + 1] = 255;
                pixels[at + 2] = 255;
                pixels[at + 3] = static_cast<unsigned char>(std::lround(coverage * 255.0f));
            }
        }
        SDL_Texture *texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, w, h);
        if (texture == nullptr) return nullptr;
        SDL_UpdateTexture(texture, nullptr, pixels.data(), w * 4);
        SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);
        SDL_SetTextureScaleMode(texture, SDL_SCALEMODE_LINEAR);
        round_cache.emplace(key, texture);
        return texture;
    }

    void rounded(const SDL_FRect &rect, float radius, Color color, Uint8 alpha = 255)
    {
        if (rect.w <= 0 || rect.h <= 0 || alpha == 0) return;
        const int wp = std::max(1, static_cast<int>(std::lround(rect.w * phys_scale)));
        const int hp = std::max(1, static_cast<int>(std::lround(rect.h * phys_scale)));
        const int rp = static_cast<int>(std::lround(std::max(0.0f, radius) * phys_scale));
        SDL_Texture *texture = roundedMask(wp, hp, rp, 0, false);
        if (texture == nullptr) return;
        SDL_SetTextureColorMod(texture, color.r, color.g, color.b);
        SDL_SetTextureAlphaMod(texture, alpha);
        const SDL_FRect dst{rect.x, rect.y, static_cast<float>(wp) / phys_scale, static_cast<float>(hp) / phys_scale};
        SDL_RenderTexture(renderer, texture, nullptr, &dst);
    }

    void roundedOutline(const SDL_FRect &rect, float radius, Color color, Uint8 alpha = 255, float width = 1.0f)
    {
        if (rect.w <= 0 || rect.h <= 0 || alpha == 0) return;
        const int wp = std::max(1, static_cast<int>(std::lround(rect.w * phys_scale)));
        const int hp = std::max(1, static_cast<int>(std::lround(rect.h * phys_scale)));
        const int rp = static_cast<int>(std::lround(std::max(0.0f, radius) * phys_scale));
        const int bwp = std::max(1, static_cast<int>(std::lround(width * phys_scale)));
        SDL_Texture *texture = roundedMask(wp, hp, rp, bwp, true);
        if (texture == nullptr) return;
        SDL_SetTextureColorMod(texture, color.r, color.g, color.b);
        SDL_SetTextureAlphaMod(texture, alpha);
        const SDL_FRect dst{rect.x, rect.y, static_cast<float>(wp) / phys_scale, static_cast<float>(hp) / phys_scale};
        SDL_RenderTexture(renderer, texture, nullptr, &dst);
    }

    // ---------------------------------------------------------------------------------------
    // Updates
    // ---------------------------------------------------------------------------------------
    void startUpdate(bool quietly)
    {
        if (update != nullptr) return;
        if (!updater_available) { if (!quietly) notice = updateStatus(); return; }
        if (!pending.empty() && hasTask()) { notice = "Wait for the current task to finish"; return; }
        const bool will_install = !pending.empty();
        quiet = quietly;
        const std::string script = root + "/tools/update.py";
        const std::string python = pythonExecutable();
        const char *args[] = {python.c_str(), script.c_str(), will_install ? "install" : "check", nullptr};
        update = SDL_CreateProcess(args, true);
        installing = update != nullptr && will_install;
        if (installing) task_progress = "Downloading update " + pending + "...";
        if (!quiet) {
            status = update == nullptr ? std::string("Cannot run python3: ") + SDL_GetError()
                : installing ? "Downloading " + pending : "Checking for updates";
            notice = status;
        }
    }

    void pollUpdate()
    {
        int code = 0;
        if (update == nullptr || !SDL_WaitProcess(update, false, &code)) return;
        char *data = static_cast<char *>(SDL_ReadProcess(update, nullptr, nullptr));
        SDL_DestroyProcess(update);
        update = nullptr;
        const bool was_installing = installing;
        installing = false;
        if (build == nullptr && optional_plan == nullptr && detect == nullptr && !waiting_optional_file) task_progress.clear();
        std::string output(data != nullptr ? data : "");
        SDL_free(data);
        const size_t end = output.find_last_not_of(" \r\n");
        if (end == std::string::npos) output.clear();
        else output.erase(end + 1);
        const size_t nl = output.rfind('\n');
        if (nl != std::string::npos) output.erase(0, nl + 1);
        if (code == 0 && was_installing) {
            pending.clear();
            needs_rebuild = built && (needs_rebuild || needsUpdateRebuild(root, selectedGame()));
            status = output.empty() ? "You have the latest version"
                : "Updated to " + output + "; reopen to rebuild the game";
            notice = status;
        } else if (code == 0) {
            pending = output;
            status = pending.empty() ? "You have the latest version" : "Version " + pending + " is available. Choose Install";
            if (!quiet) notice = status;
        } else if (!quiet) {
            status = output.empty() ? "Update failed (exit " + std::to_string(code) + ")" : utf8Truncate(output, 90);
            notice = status;
        }
    }

    bool waitForInstall()
    {
        if (update == nullptr || !installing) return false;
        menu = kUpdatePage;
        in_page = true;
        row = 0;
        scroll_px = 0;
        notice = "Wait for the update to finish";
        return true;
    }

    // ---------------------------------------------------------------------------------------
    // Row actions, disc detection and imports
    // ---------------------------------------------------------------------------------------
    static bool isButton(int item)
    {
        return item == UPDATE || item == CHOOSE_ISO || item == PLAY ||
            item == MUSIC_FOLDER || item == IMPORT_DISC || item == KEY_BINDINGS ||
            item == BACKUP_ACCOUNT || item == RESTORE_ACCOUNT || item == BUG_REPORT;
    }

    void resetCurrentPage()
    {
        if (!kPages[menu].has_defaults) return;
        const Uint64 now = SDL_GetTicks();
        if (reset_armed_page == menu && now < reset_armed_until) {
            for (int r : rows()) if (!isButton(r)) setChoice(r, defaults[r]);
            reset_armed_page = -1;
            notice = std::string("Defaults restored on ") + kPages[menu].name;
        } else {
            reset_armed_page = menu;
            reset_armed_until = now + 4000;
            notice = std::string("Click Confirm Reset? again to restore defaults on ") + kPages[menu].name;
        }
    }

    static bool openFolder(const std::filesystem::path &folder)
    {
        std::string url = "file://";
        for (unsigned char c : folder.string()) {
            if (std::isalnum(c) || std::strchr("/-._~", c)) url += static_cast<char>(c);
            else { char hex[4]; std::snprintf(hex, sizeof hex, "%%%02X", c); url += hex; }
        }
        return SDL_OpenURL(url.c_str());
    }

    void openMusicFolder()
    {
        std::error_code error;
        const std::filesystem::path folder = std::filesystem::absolute(root + "/user_music", error);
        if (folder.empty()) return;
        std::filesystem::create_directories(folder, error);
        if (openFolder(folder))
            notice = "Put MP3, WAV or FLAC songs in user_music; they appear in the Jukebox as USER";
        else
            notice = "Open " + folder.string() + " for your own songs";
    }

    // Runs a short tools/support_tools.py command and shows its last line; false when it failed.
    bool runSupport(const char *command, const char *path = nullptr, const char *option = nullptr)
    {
        if (hasTask() || installing) { notice = "Wait for the current task to finish"; return false; }
        const std::string python = pythonExecutable(), script = root + "/tools/support_tools.py";
        const char *args[] = {python.c_str(), script.c_str(), command, path, option, nullptr};
        SDL_Process *support = SDL_CreateProcess(args, true);
        if (support == nullptr) { notice = std::string("Cannot run python3: ") + SDL_GetError(); return false; }
        int code = 1;
        char *data = static_cast<char *>(SDL_ReadProcess(support, nullptr, &code));
        SDL_DestroyProcess(support);
        std::string output(data != nullptr ? data : "");
        SDL_free(data);
        output.erase(output.find_last_not_of(" \r\n") + 1);
        output.erase(0, output.rfind('\n') + 1);
        notice = output.empty() ? "support_tools.py failed" : output;
        return code == 0 && !output.empty();
    }

    void createBugReport()
    {
        if (!runSupport("bug-report")) return;
        const std::filesystem::path report = notice;
        openFolder(report.parent_path());
        notice = "Created " + report.filename().string() + ". Attach it to your issue";
    }

    void restoreAccount(const char *path)
    {
        const SDL_MessageBoxButtonData buttons[] = {
            {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "Cancel"},
            {SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, "Restore"},
        };
        SDL_MessageBoxData box{};
        box.flags = SDL_MESSAGEBOX_WARNING;
        box.window = window;
        box.title = "Restore Account";
        box.message = "Replace the online account on this computer with this backup?";
        box.numbuttons = static_cast<int>(std::size(buttons));
        box.buttons = buttons;
        int chosen = 0;
        if (SDL_ShowMessageBox(&box, &chosen) && chosen == 1) runSupport("restore-identity", path);
    }

    int activate(int item)
    {
        if (!isButton(item)) { change(item, 1); return -1; }
        if (item == PLAY) return play();
        if (item == CHOOSE_ISO) { chooseDisc(Disc::Game); return -1; }
        if (item == IMPORT_DISC) { chooseDisc(Disc::ImportDisc); return -1; }
        if (item == KEY_BINDINGS) { openBindings(); return -1; }
        if (item == UPDATE) { startUpdate(false); return -1; }
        if (item == MUSIC_FOLDER) { openMusicFolder(); return -1; }
        if (item == BACKUP_ACCOUNT) { chooseDisc(Disc::BackupAccount); return -1; }
        if (item == RESTORE_ACCOUNT) { chooseDisc(Disc::RestoreAccount); return -1; }
        if (item == BUG_REPORT) { createBugReport(); return -1; }
        return -1;
    }

    int pressPrimaryCta()
    {
        if (waitForInstall()) return -1;
        if (hasTask()) { notice = "Wait for the current task to finish"; return -1; }
        if (built) return play();
        menu = kGamePage; in_page = true; row = kDiscRow; scroll_px = 0;
        chooseDisc();
        return -1;
    }

    std::string buildStatus() const
    {
        if (update_build) {
            const std::string version = installedVersion(root);
            return "Rebuilding after update to " + (version.empty() ? std::string("the new version") : version) + "...";
        }
        if (needs_rebuild) {
            const std::string version = installedVersion(root);
            return "Updated to " + (version.empty() ? std::string("a new version") : version) + ". Choose Play to rebuild";
        }
        if (disc_missing_doa1u) return "No Doa1.xbe found on the imported disc";
        return (game_source.empty() ? std::string("No disc chosen. ") : "Disc: " + baseName(game_source) + ". ")
            + (built ? "Built. Updates build again when the game starts"
               : doa1uSelected() ? "DOA1 Ultimate is not built yet: choose or drop your Disc 2 ISO"
               : "Not built yet: choose or drop your Disc 2 ISO to build the game");
    }

    void useDisc(const std::string &path)
    {
        if (hasTask()) { notice = "Wait for the current task to finish"; return; }
        if (installing) { notice = "Wait for the update to finish"; return; }
        SDL_PathInfo path_info;
        if (!isIsoExtension(path) || !SDL_GetPathInfo(path.c_str(), &path_info) || path_info.type != SDL_PATHTYPE_FILE) {
            notice = "Choose your Disc 2 .iso or .xiso image";
            menu = kGamePage;
            in_page = true;
            row = kDiscRow;
            scroll_px = 0;
            return;
        }
        game_source = path;
        menu = kGamePage;
        in_page = true;
        row = kDiscRow;
        scroll_px = 0;
        startBuild();
    }

    static void SDLCALL discChosen(void *, const char *const *files, int)
    {
        SDL_Event event{};
        event.type = SDL_EVENT_USER;
        event.user.code = 0;
        event.user.data1 = files && files[0] ? SDL_strdup(files[0]) : nullptr;
        if (!SDL_PushEvent(&event)) SDL_free(event.user.data1);
    }

    static void SDLCALL optionalDiscChosen(void *, const char *const *files, int)
    {
        SDL_Event event{};
        event.type = SDL_EVENT_USER;
        event.user.code = 1;
        event.user.data1 = (files != nullptr && files[0] != nullptr) ? SDL_strdup(files[0]) : nullptr;
        if (!SDL_PushEvent(&event)) SDL_free(event.user.data1);
    }

    void chooseDisc(Disc disc = Disc::Game)
    {
        if (picking != Disc::None) return;
        if (hasTask() || installing) { notice = "Wait for the current task to finish"; return; }
        static SDL_DialogFileFilter iso[] = {{"Xbox disc image", "iso;xiso"}, {"All files", "*"}};
        static SDL_DialogFileFilter account[] = {{"Account file", "bin;bak"}, {"All files", "*"}};
        static SDL_DialogFileFilter import_disc[] = {{"DOA disc images", "iso;xiso;cue;cci;3ds;afs;ssw"}, {"All files", "*"}};
        picking = disc;
        const SDL_PropertiesID props = SDL_CreateProperties();
        SDL_SetPointerProperty(props, SDL_PROP_FILE_DIALOG_WINDOW_POINTER, window);
        SDL_SetPointerProperty(props, SDL_PROP_FILE_DIALOG_FILTERS_POINTER, disc == Disc::ImportDisc ? import_disc : disc == Disc::Game ? iso : account);
        SDL_SetNumberProperty(props, SDL_PROP_FILE_DIALOG_NFILTERS_NUMBER, 2);
        if (disc == Disc::Game)
            SDL_SetStringProperty(props, SDL_PROP_FILE_DIALOG_TITLE_STRING, "Dead or Alive Ultimate Disc 2 ISO");
        else if (disc == Disc::BackupAccount) {
            SDL_SetStringProperty(props, SDL_PROP_FILE_DIALOG_TITLE_STRING, "Backup your online account");
            SDL_SetStringProperty(props, SDL_PROP_FILE_DIALOG_LOCATION_STRING, "live-identity.bin");
        } else if (disc == Disc::RestoreAccount)
            SDL_SetStringProperty(props, SDL_PROP_FILE_DIALOG_TITLE_STRING, "Restore your online account from a backup");
        else
            SDL_SetStringProperty(props, SDL_PROP_FILE_DIALOG_TITLE_STRING,
                "Dead or Alive (PS1), 2: Hardcore (PS2), 3, 4, Xtreme Beach Volleyball, Xtreme 2, or Dimensions disc");
        SDL_ShowFileDialogWithProperties(disc == Disc::BackupAccount ? SDL_FILEDIALOG_SAVEFILE : SDL_FILEDIALOG_OPENFILE, discChosen, nullptr, props);
        SDL_DestroyProperties(props);
    }

    void startDetect(const std::string &path, bool fallback_build)
    {
        if (hasTask()) { notice = "Wait for the current task to finish"; return; }
        if (installing) { notice = "Wait for the update to finish"; return; }
        const std::string python = pythonExecutable();
        const std::string script = root + "/tools/import_soundtrack.py";
        const char *args[] = {python.c_str(), script.c_str(), "--detect", path.c_str(), nullptr};
        detect = SDL_CreateProcess(args, true);
        if (detect == nullptr) {
            notice = std::string("Cannot check disc: ") + SDL_GetError();
            return;
        }
        detect_path = path;
        detect_fallback_build = fallback_build;
        task_progress = "Checking disc: " + baseName(path) + "...";
        notice.clear();
    }

    void pollDetect()
    {
        if (detect == nullptr) return;
        int code = 0;
        if (!SDL_WaitProcess(detect, false, &code)) return;
        char *data = static_cast<char *>(SDL_ReadProcess(detect, nullptr, nullptr));
        SDL_DestroyProcess(detect);
        detect = nullptr;
        const std::string path = detect_path;
        const bool fallback = detect_fallback_build;
        detect_path.clear();
        task_progress.clear();
        std::string output(data != nullptr ? data : "");
        SDL_free(data);
        std::string last;
        std::istringstream lines(output);
        for (std::string line; std::getline(lines, line);) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
            const size_t start = line.find_first_not_of(" \t");
            if (start == std::string::npos) continue;
            last = line.substr(start);
        }
        const std::string name = baseName(path);
        if (code != 0) {
            std::string text = "Cannot check " + name;
            if (!last.empty()) text += ": " + utf8Truncate(last, 80);
            if (fallback) text += ". To build, choose Disc 2 ISO on the Game page";
            notice = text;
            return;
        }
        if (last == "doa3" || last == "doa4" || last == "doaxbv" || last == "doax2" || last == "doad" || last == "playstation") {
            if (doa1uSelected()) notice = "Soundtrack and costume imports are for DOA2 Ultimate; switch Title to DOA2 Ultimate first";
            else startDiscImport(path);
        } else if (last == "doa2u" && fallback) {
            useDisc(path);
        } else if (isCardImageExtension(path)) {
            notice = "Choose a decrypted Dead or Alive Dimensions .cci or .3ds image to import.";
        } else if (last == "doa2u") {
            std::error_code ec;
            notice = std::filesystem::is_directory(path, ec)
                ? "That is a Disc 2 folder; choose your Disc 2 .iso or .xiso on the Game page to build."
                : "That is your Disc 2 ISO; choose Disc 2 ISO above to build the game.";
        } else if (fallback) {
            notice = name + " is not Disc 2 or a Dead or Alive (PS1), 2: Hardcore (PS2), 3, 4, Xtreme Beach Volleyball, Xtreme 2, or Dimensions disc.";
        } else {
            notice = "Choose a Dead or Alive (PS1), 2: Hardcore (PS2), 3, 4, Xtreme Beach Volleyball, Xtreme 2, or Dimensions disc to import.";
        }
    }

    void startDiscImport(const std::string &path)
    {
        if (hasTask()) { notice = "Wait for the current task to finish"; return; }
        if (installing) { notice = "Wait for the update to finish"; return; }
        const std::string python = pythonExecutable();
        const std::string script = root + "/tools/import_soundtrack.py";
        const std::vector<const char *> args{python.c_str(), script.c_str(), "--refresh", path.c_str()};
        startTask(args, TaskKind::Import);
        if (build == nullptr) return;
        menu = kGamePage;
        in_page = true;
        row = rowIndexOf(IMPORT_DISC);
        clampScroll();
    }

    void discPicked(const char *path)
    {
        const Disc disc = picking;
        picking = Disc::None;
        if (!path || disc == Disc::None) return;
        if (disc == Disc::Game) { useDisc(path); return; }
        if (disc == Disc::ImportDisc) { startDetect(normalizeDiscPick(path), false); return; }
        if (disc == Disc::BackupAccount) runSupport("backup-identity", path, "--overwrite");
        if (disc == Disc::RestoreAccount) restoreAccount(path);
    }

    // Drops are checked the same way as choosing Import Disc or the macOS/Windows launchers.
    void handleDrop(const char *data)
    {
        if (data == nullptr || data[0] == '\0') return;
        if (bindings_open) { notice = "Close the Key Bindings editor first"; return; }
        if (hasTask()) { notice = "Wait for the current task to finish"; return; }
        if (installing) { notice = "Wait for the update to finish"; return; }
        const std::string path = data;
        SDL_PathInfo info;
        if (!SDL_GetPathInfo(path.c_str(), &info)) {
            notice = "Drop a Dead or Alive disc image or extracted folder";
            return;
        }
        if (info.type == SDL_PATHTYPE_DIRECTORY) {
            startDetect(path, false);
            return;
        }
        if (info.type == SDL_PATHTYPE_FILE && isDiscArchiveFile(path)) {
            startDetect(normalizeDiscPick(path), false);
            return;
        }
        if (info.type != SDL_PATHTYPE_FILE || (!isIsoExtension(path) && !isCardImageExtension(path) && !endsWithIgnoreCase(path, ".cue"))) {
            notice = "Drop a Disc 2 .iso/.xiso, a PlayStation DOA .cue/.iso, a DOA3/DOA4/DOAXBV/DOAX2 disc image or folder, or a decrypted Dimensions .cci/.3ds";
            return;
        }
        startDetect(path, true);
    }

    static bool onSteamOS()
    {
        std::ifstream file("/etc/os-release");
        for (std::string line; std::getline(file, line);)
            if (line == "ID=steamos") return true;
        return false;
    }

    void startBuild()
    {
        if (hasTask()) return;
        if (installing) { notice = "Wait for the update to finish"; return; }
        if (game_source.empty()) { notice = "Choose your Disc 2 ISO first"; return; }
        if (!saveTaskSettings()) return;
        optional_discs.clear();
        optional_prompt_index = 0;
        optional_last_error.clear();
        const std::string script = root + "/tools/optional_discs.py";
        const std::string python = pythonExecutable();
        const char *args[] = {python.c_str(), script.c_str(), "--plan", "--tsv", "--iso", game_source.c_str(), nullptr};
        optional_plan = SDL_CreateProcess(args, true);
        if (optional_plan == nullptr) {
            launchBuild();
            return;
        }
        task_progress = "Checking for optional game images...";
        notice.clear();
    }

    bool checkOptionalDisc(const std::string &disc_id, const std::string &path, std::string &error) const
    {
        const std::string script = root + "/tools/optional_discs.py";
        const std::string python = pythonExecutable();
        const char *args[] = {
            "/bin/sh", "-c", "exec \"$@\" 2>&1", "sh",
            python.c_str(), script.c_str(), "--check", disc_id.c_str(), path.c_str(), nullptr
        };
        SDL_Process *proc = SDL_CreateProcess(args, true);
        if (proc == nullptr) {
            error = std::string("Cannot run python3: ") + SDL_GetError();
            return false;
        }
        int code = 1;
        char *data = static_cast<char *>(SDL_ReadProcess(proc, nullptr, &code));
        SDL_DestroyProcess(proc);
        std::string output(data != nullptr ? data : "");
        SDL_free(data);
        if (code == 0) return true;
        const size_t end = output.find_last_not_of(" \r\n");
        if (end != std::string::npos) output.erase(end + 1);
        else output.clear();
        const size_t nl = output.rfind('\n');
        if (nl != std::string::npos) output.erase(0, nl + 1);
        error = output.empty() ? "Selected disc does not match the expected game." : output;
        return false;
    }

    void pollOptionalPlan()
    {
        if (optional_plan == nullptr) return;
        int code = 0;
        if (!SDL_WaitProcess(optional_plan, false, &code)) return;
        char *data = static_cast<char *>(SDL_ReadProcess(optional_plan, nullptr, nullptr));
        SDL_DestroyProcess(optional_plan);
        optional_plan = nullptr;
        task_progress.clear();
        std::string output(data != nullptr ? data : "");
        SDL_free(data);
        if (code != 0) {
            launchBuild();
            return;
        }
        std::istringstream lines(output);
        for (std::string line; std::getline(lines, line);) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.empty()) continue;
            std::vector<std::string> parts;
            size_t start = 0;
            for (;;) {
                const size_t tab = line.find('\t', start);
                if (tab == std::string::npos) { parts.push_back(line.substr(start)); break; }
                parts.push_back(line.substr(start, tab - start));
                start = tab + 1;
            }
            if (parts.size() >= 5) {
                OptionalDisc item;
                item.id = parts[0];
                item.title = parts[1];
                item.summary = parts[2];
                item.imported = parts[3] == "1";
                item.found = parts[4];
                optional_discs.push_back(std::move(item));
            }
        }
        optional_prompt_index = 0;
        optional_use_all = false;
        optional_last_error.clear();
        promptNextOptionalDisc();
    }

    void promptNextOptionalDisc()
    {
        while (optional_prompt_index < optional_discs.size()) {
            OptionalDisc &disc = optional_discs[optional_prompt_index];
            if (disc.imported || (optional_use_all && !disc.found.empty())) {
                ++optional_prompt_index;
                optional_last_error.clear();
                continue;
            }
            std::string message;
            if (!optional_last_error.empty()) message = optional_last_error + "\n\n";
            const bool found = !disc.found.empty();
            if (found)
                message += "Found " + disc.title + " disc (" + disc.summary + "):\n" + disc.found + "\n\n"
                    "Choose Use Disc to include it in this build, Use All to include every disc found, or Skip to leave it out.";
            else
                message += "Optional " + disc.title + " disc not found (" + disc.summary + ").\n\n"
                    "Choose Add Disc to include it in this build, or Continue without it.";
            const std::string title = "Optional " + disc.title + " Disc";
            const SDL_MessageBoxButtonData buttons[] = {
                {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "Cancel"},
                {0, 2, found ? "Skip" : "Continue"},
                {SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, found ? "Use Disc" : "Add Disc"},
                {0, 3, "Use All"}, // only for a found disc
            };
            SDL_MessageBoxData box{};
            box.flags = SDL_MESSAGEBOX_INFORMATION;
            box.window = window;
            box.title = title.c_str();
            box.message = message.c_str();
            box.numbuttons = static_cast<int>(std::size(buttons)) - (found ? 0 : 1);
            box.buttons = buttons;
            int chosen = 0;
            if (!SDL_ShowMessageBox(&box, &chosen) || chosen <= 0) { // -1: closed without a button
                optional_discs.clear();
                optional_last_error.clear();
                notice = "Build cancelled";
                return;
            }
            if (chosen == 2 || found) {
                if (chosen == 2) disc.found.clear();
                if (chosen == 3) optional_use_all = true;
                ++optional_prompt_index;
                optional_last_error.clear();
                continue;
            }
            waiting_optional_file = true;
            task_progress = "Choose " + disc.title + " image...";
            static const SDL_DialogFileFilter iso[] = {{"Xbox / Xbox 360 ISO", "iso;xiso"}, {"All files", "*"}};
            static const SDL_DialogFileFilter card[] = {{"Decrypted Nintendo 3DS image", "cci;3ds"}, {"All files", "*"}};
            SDL_ShowOpenFileDialog(optionalDiscChosen, nullptr, window, disc.id == "doad" ? card : iso, 2, nullptr, false);
            return;
        }
        launchBuild();
    }

    void onOptionalDiscPicked(const char *path)
    {
        if (!waiting_optional_file) return;
        waiting_optional_file = false;
        task_progress.clear();
        if (optional_prompt_index >= optional_discs.size()) return;
        if (path == nullptr || path[0] == '\0') {
            promptNextOptionalDisc();
            return;
        }
        OptionalDisc &disc = optional_discs[optional_prompt_index];
        std::string error;
        if (!checkOptionalDisc(disc.id, path, error)) {
            optional_last_error = error;
            promptNextOptionalDisc();
            return;
        }
        disc.found = path;
        optional_last_error.clear();
        ++optional_prompt_index;
        promptNextOptionalDisc();
    }

    void launchBuild()
    {
        if (build != nullptr) return;
        if (update != nullptr && installing) { notice = "Wait for the update to finish"; return; }
        if (game_source.empty()) { notice = "Choose your Disc 2 ISO first"; return; }
        const std::string script = root + (onSteamOS() ? "/build_steamdeck.sh" : "/build_game.sh");
        std::vector<std::string> flags;
        for (const OptionalDisc &disc : optional_discs) {
            if (!disc.imported && !disc.found.empty()) {
                flags.push_back("--" + disc.id);
                flags.push_back(disc.found);
            }
        }
        std::vector<const char *> command{script.c_str(), game_source.c_str(), "--no-optional-discs"};
        if (optional_discs.empty()) command.push_back("--discs-not-asked"); // the plan failed
        for (const std::string &flag : flags) command.push_back(flag.c_str());
        optional_discs.clear();
        update_build = false;
        startTask(command, TaskKind::Build);
    }

    void startUpdateBuild()
    {
        if (hasTask()) return;
        if (update != nullptr && installing) { notice = "Wait for the update to finish"; return; }
        const std::string script = root + (onSteamOS() ? "/build_steamdeck.sh" : "/build_game.sh");
        update_build = true;
        startTask({script.c_str(), "--update"}, TaskKind::Build);
        if (build == nullptr) {
            update_build = false;
            return;
        }
        task_progress = "REBUILDING 00:00 Starting...";
        const std::string version = installedVersion(root);
        notice = "Updated to " + (version.empty() ? std::string("a new version") : version) + ": rebuilding the game...";
    }

    static const char *taskLogPath(TaskKind kind)
    {
        return kind == TaskKind::Import ? "/private/import.log" : "/private/build.log";
    }

    bool saveTaskSettings()
    {
        SDL_CreateDirectory((root + "/private").c_str());
        if (saveExtras(root + "/private/launcher.json", choice[ADDED_COSTUMES] != 0, choice[CHRISTIE] != 0)) return true;
        notice = "Cannot save private/launcher.json";
        return false;
    }

    void startTask(const std::vector<const char *> &command, TaskKind kind)
    {
        if (!saveTaskSettings()) return;
        const std::string log = root + taskLogPath(kind);
        const char *shell = "export PYTHONUNBUFFERED=1 PYTHONIOENCODING=utf-8; log=$1; shift; "
                            "if command -v setsid >/dev/null; then exec setsid \"$@\" >\"$log\" 2>&1 </dev/null; fi; "
                            "exec \"$@\" >\"$log\" 2>&1 </dev/null";
        std::vector<const char *> args{"/bin/sh", "-c", shell, "sh", log.c_str()};
        args.insert(args.end(), command.begin(), command.end());
        args.push_back(nullptr);
        build = SDL_CreateProcess(args.data(), false);
        if (build == nullptr) {
            notice = std::string(kind == TaskKind::Import ? "Cannot start disc import: "
                : "Cannot start the build: ") + SDL_GetError();
            return;
        }
        if (kind == TaskKind::Build) voice_receipt_before_build = readVoiceReceiptStamp();
        hit_voices_edited_during_task = false;
        build_pid = static_cast<int>(SDL_GetNumberProperty(SDL_GetProcessProperties(build), SDL_PROP_PROCESS_PID_NUMBER, 0));
        build_start = SDL_GetTicks();
        next_log = 0;
        stop_armed = false;
        task_kind = kind;
        task_progress = kind == TaskKind::Import ? "Importing disc..."
            : (update_build ? "REBUILDING 00:00 Starting..." : "BUILDING 00:00 Starting...");
        notice.clear();
    }

    std::string logTail(const char *rel = "/private/build.log") const
    {
        std::ifstream file(root + rel, std::ios::binary | std::ios::ate);
        if (!file) return "";
        const std::streamoff size = file.tellg();
        file.seekg(std::max<std::streamoff>(0, size - 4096));
        std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
        text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
        const size_t end = text.find_last_not_of(" \n");
        if (end == std::string::npos) return "";
        text.erase(end + 1);
        const size_t nl = text.rfind('\n');
        if (nl != std::string::npos) text.erase(0, nl + 1);
        return text;
    }

    bool logContains(const char *rel, const std::string &needle) const
    {
        std::ifstream file(root + rel, std::ios::binary);
        if (!file) return false;
        std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
        return text.find(needle) != std::string::npos;
    }

    std::string logLastLineWithPrefix(const char *rel, const std::string &prefix) const
    {
        std::ifstream file(root + rel, std::ios::binary);
        if (!file) return "";
        std::string found;
        for (std::string line; std::getline(file, line);) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
            const size_t start = line.find_first_not_of(" \t");
            if (start == std::string::npos) continue;
            const std::string trimmed = line.substr(start);
            if (trimmed.rfind(prefix, 0) == 0) found = trimmed;
        }
        return found;
    }

    // After a voice import, Hit Voices turns on unless the player switched it off mid-task.
    // Returns false when that Off could not be saved over the importer's On.
    bool settleHitVoices(int imported)
    {
        if (choice[HIT_VOICES] != 0) return true;
        if (hit_voices_edited_during_task) return saveHitVoicesOff(root + "/private/launcher.json");
        choice[HIT_VOICES] = imported;
        return true;
    }

    void pollBuild()
    {
        if (build == nullptr) return;
        int code = 0;
        if (!SDL_WaitProcess(build, false, &code)) {
            const Uint64 now = SDL_GetTicks();
            if (stop_armed && now >= stop_deadline) stop_armed = false;
            if (now >= next_log) {
                next_log = now + 500;
                const Uint64 seconds = (now - build_start) / 1000;
                char clock[16];
                std::snprintf(clock, sizeof clock, "%02d:%02d ", static_cast<int>(seconds / 60), static_cast<int>(seconds % 60));
                const char *label = task_kind == TaskKind::Import ? "IMPORTING "
                    : (update_build ? "REBUILDING " : "BUILDING ");
                const std::string tail = logTail(taskLogPath(task_kind));
                task_progress = utf8Truncate(std::string(label) + clock + (tail.empty() ? std::string("...") : tail), 120);
            }
            return;
        }
        SDL_DestroyProcess(build);
        build = nullptr;
        task_progress.clear();
        stop_armed = false;
        const TaskKind finished = task_kind;
        task_kind = TaskKind::Build;
        if (finished == TaskKind::Import) {
            refreshImportedDiscsSummary();
            const auto logged = [this](const char *text) { return logContains("/private/import.log", text); };
            if (code == 0) {
                const std::string tail = logTail("/private/import.log");
                const bool voices = logged("DOA4 hit voices imported.");
                bool voices_saved = true;
                // The game or another launcher saved the setting during the import, so it is newer than this row.
                if (!hit_voices_edited_during_task && logged("Kept the Hit Voices setting saved during the import."))
                    choice[HIT_VOICES] = hitVoicesChoice(loadSettings(root + "/private/launcher.json"));
                else if (voices) voices_saved = settleHitVoices(defaults[HIT_VOICES]);
                const auto join = [](std::string &list, const char *separator, const char *name) {
                    list += (list.empty() ? "" : separator) + std::string(name);
                };
                const std::string doa3_status = logLastLineWithPrefix("/private/import.log", "DOA3 soundtrack imported; ");
                const std::string doa4_status = logLastLineWithPrefix("/private/import.log", "DOA4 soundtrack imported; ");
                const bool christie_region_note = logged("Note: playable Christie requires a DOA3 Japan (3.1) or Europe (3.2) disc.");
                if (tail.rfind("DOAXBV swimsuits disc set to ", 0) == 0
                    || tail.find("costumes imported. Open Character Select") != std::string::npos) {
                    notice = utf8Truncate(tail, 140);
                } else if (logged("Warning: DOA4 soundtrack and hit voices need FFmpeg")) {
                    std::string failed;
                    if (logged("Warning: DOA4 costumes")) join(failed, " and ", "costumes");
                    if (logged("Warning: DOA4 slope throws")) join(failed, " and ", "slope throws");
                    notice = failed.empty()
                        ? "DOA4 extras imported, but soundtrack and hit voices need FFmpeg; see private/import.log"
                        : "DOA4 " + failed + " failed, and soundtrack/voices need FFmpeg; see private/import.log";
                } else if (logged("Warning: DOA3")) {
                    std::string failed;
                    if (logged("Warning: DOA3 Christie") || logged("Warning: DOA3 costumes and Christie")) join(failed, " and ", "Christie");
                    if (logged("Warning: DOA3 costumes")) join(failed, " and ", "costumes");
                    notice = (failed.empty() ? "Soundtrack imported, but a DOA3 extra failed"
                                             : "Soundtrack imported, but DOA3 " + failed + " failed") + "; see private/import.log";
                    if (!doa3_status.empty()) notice += ". " + utf8Truncate(doa3_status, 140);
                } else if (logged("Warning: DOAXBV disc path could not be saved")) {
                    notice = "Soundtrack imported, but the DOAXBV swimsuit disc path could not be saved; see private/import.log";
                } else if (logged("DOAXBV soundtrack imported (music only)")) {
                    notice = "DOAXBV soundtrack imported (music only); disc is missing readable swimsuit archives";
                } else if (logged("Warning: DOA4")) {
                    std::string failed;
                    if (logged("Warning: DOA4 hit voices")) join(failed, " and ", "hit voices");
                    if (logged("Warning: DOA4 costumes")) join(failed, " and ", "costumes");
                    if (logged("Warning: DOA4 slope throws") || logged("Warning: DOA4 costumes and slope throws"))
                        join(failed, " and ", "slope throws");
                    notice = (failed.empty() ? "Soundtrack imported, but a DOA4 extra failed"
                                             : "Soundtrack imported, but DOA4 " + failed + " failed") + "; see private/import.log";
                    if (!doa4_status.empty()) notice += ". " + utf8Truncate(doa4_status, 140);
                } else if (logged("DOA3 soundtrack, costumes, and playable Christie imported.")) {
                    notice = "DOA3 imported with soundtrack, costumes, and playable Christie";
                } else if (!doa3_status.empty()) {
                    notice = christie_region_note
                        ? utf8Truncate(doa3_status, 96) + " (Christie needs Japan 3.1/Europe 3.2)"
                        : utf8Truncate(doa3_status, 140);
                } else if (logged("Playable Christie imported.")) {
                    notice = "DOA3 soundtrack and playable Christie imported";
                } else if (logged("DOA3 soundtrack and costumes imported.")) {
                    notice = christie_region_note
                        ? "DOA3 soundtrack and costumes imported (Christie needs DOA3 Japan 3.1/Europe 3.2)"
                        : "DOA3 soundtrack and costumes imported. Open JUKEBOX or Character Select";
                } else if (christie_region_note) {
                    notice = "DOA3 imported (Christie needs DOA3 Japan 3.1/Europe 3.2)";
                } else if (!doa4_status.empty()) {
                    notice = utf8Truncate(doa4_status, 140);
                } else {
                    std::string extras;
                    if (voices || logged("DOA4 hit voices refreshed.")) join(extras, ", ", "hit voices");
                    if (logged("DOA4 costumes imported.")) join(extras, ", ", "costumes");
                    if (logged("Christie DOA4 slope throws imported.")) join(extras, ", ", "slope throws");
                    notice = extras.empty() ? "Disc imported. Open JUKEBOX in the game's main menu"
                                            : "DOA4 soundtrack imported with " + extras;
                }
                if (!voices_saved) notice += kHitVoicesOffSuffix;
            } else {
                const std::string tail = logTail("/private/import.log");
                const std::string head = tail.empty() ? "Import failed" : "Import failed: " + tail;
                notice = utf8Truncate(head, 140) + " (see private/import.log)";
            }
            return;
        }
        update_build = false;
        const bool had_needs_rebuild = needs_rebuild;
        refreshGameState();
        if (code != 0) needs_rebuild = built && (had_needs_rebuild || needsUpdateRebuild(root, selectedGame()));
        refreshImportedDiscsSummary();
        if (code == 0) {
            const std::string voice_receipt_after = readVoiceReceiptStamp();
            bool voices_saved = true;
            if (!voice_receipt_after.empty() && voice_receipt_after != voice_receipt_before_build) {
                const Settings latest = loadSettings(root + "/private/launcher.json");
                if (latest.hit_voices)
                    voices_saved = settleHitVoices(latest.hit_voice_volume == "quiet" ? 1 : latest.hit_voice_volume == "loud" ? 3 : 2);
            }
            // A missing or failed DOA1U does not fail the build; build_game.py says so near the end of its output.
            const bool without_doa1u = logContains("/private/build.log", "Built without DOA1 Ultimate");
            const bool christie_skipped = logContains("/private/build.log", "Skipping playable Christie");
            notice = std::string(without_doa1u ? "Built without DOA1 Ultimate" : "Build complete")
                + (!voices_saved ? kHitVoicesOffSuffix
                   : christie_skipped ? ". Christie skipped (needs DOA3 Japan 3.1/Europe 3.2)"
                   : without_doa1u ? " (see private/build.log)"
                   : ". Choose Play (or press F5) to start");
            if (menu == kGamePage) { in_page = true; row = kPlayRow; scroll_px = 0; }
        } else {
            const std::string tail = logTail();
            const std::string head = tail.rfind("Build failed", 0) == 0 ? tail : "Build failed: " + tail;
            notice = utf8Truncate(head, 120) + " (see private/build.log)";
            if (menu == kGamePage) { in_page = true; row = kDiscRow; scroll_px = 0; }
        }
    }

    void stopBuild()
    {
        if (detect != nullptr) {
            SDL_KillProcess(detect, true);
            SDL_WaitProcess(detect, true, nullptr);
            SDL_DestroyProcess(detect);
            detect = nullptr;
            detect_path.clear();
            task_progress.clear();
            notice = "Disc check cancelled";
        }
        if (optional_plan != nullptr) {
            SDL_KillProcess(optional_plan, true);
            SDL_WaitProcess(optional_plan, true, nullptr);
            SDL_DestroyProcess(optional_plan);
            optional_plan = nullptr;
            optional_discs.clear();
            optional_last_error.clear();
            task_progress.clear();
            notice = "Build cancelled";
        }
        if (build == nullptr) return;
        if (build_pid > 0) {
            const std::string group = "-" + std::to_string(build_pid);
            const char *kill[] = {"kill", "-s", "TERM", "--", group.c_str(), nullptr};
            if (SDL_Process *signal = SDL_CreateProcess(kill, false)) {
                SDL_WaitProcess(signal, true, nullptr);
                SDL_DestroyProcess(signal);
            }
        }
        SDL_KillProcess(build, true);
        SDL_WaitProcess(build, true, nullptr);
        SDL_DestroyProcess(build);
        build = nullptr;
        task_progress.clear();
        stop_armed = false;
        update_build = false;
        notice = task_kind == TaskKind::Import ? "Disc import cancelled" : "Build cancelled";
        task_kind = TaskKind::Build;
        refreshImportedDiscsSummary();
        // The stopped task may already have saved Hit Voices On over the player's Off.
        if (hit_voices_edited_during_task && !settleHitVoices(0))
            notice += kHitVoicesOffSuffix;
    }

    int exitRequested()
    {
        if (waitForInstall()) return -1;
        if (build != nullptr) {
            const Uint64 now = SDL_GetTicks();
            if (stop_armed && now < stop_deadline) return 1;
            stop_armed = true;
            stop_deadline = now + 4000;
            notice = task_kind == TaskKind::Import
                ? "Exit again or click Cancel to stop importing the disc"
                : "A build is running. Exit again (or click Cancel) to stop it";
            return -1;
        }
        return 1;
    }

    int play()
    {
        if (waitForInstall()) return -1;
        if (hasTask()) {
            menu = kGamePage; in_page = true; row = kDiscRow; scroll_px = 0;
            notice = "Wait for the current task to finish";
            return -1;
        }
        if (disc_missing_doa1u) {
            menu = kGamePage;
            in_page = true;
            row = kGameRow;
            scroll_px = 0;
            notice = "Dead or Alive 1 Ultimate is unavailable: no Doa1.xbe found on the imported disc";
            return -1;
        }
        if (!built) {
            menu = kGamePage;
            in_page = true;
            row = kDiscRow;
            scroll_px = 0;
            notice = doa1uSelected() ? "Dead or Alive 1 Ultimate is not built yet. Choose or drop your Disc 2 ISO to build it"
                : "Choose or drop your Disc 2 ISO to build the game";
            return -1;
        }
        if (needs_rebuild || needsUpdateRebuild(root, selectedGame())) {
            needs_rebuild = true;
            startUpdateBuild();
            return -1;
        }
        return 0;
    }

    int accept()
    {
        if (bindings_open) return -1;
        if (!in_page) { in_page = true; row = 0; clampScroll(); return -1; }
        return activate(rows()[row]);
    }

    int back(bool can_close)
    {
        if (bindings_open) { closeBindings(); return -1; }
        if (in_page) { in_page = false; return -1; }
        return can_close ? exitRequested() : -1;
    }

    void move(int dx, int dy)
    {
        if (bindings_open) return;
        if (!in_page) {
            if (dy != 0) switchPage(dy);
            else if (dx > 0) accept();
        } else if (dx != 0) {
            if (!isButton(rows()[row])) change(rows()[row], dx);
            else if (dx < 0) in_page = false;
        } else if (dy != 0) {
            row = wrapIndex(row + dy, static_cast<int>(rows().size()));
            clampScroll();
        }
    }

    void switchPage(int step)
    {
        if (bindings_open) return;
        int next = menu;
        for (int i = 0; i < kPageCount; ++i) {
            next = wrapIndex(next + step, kPageCount);
            if (isPageVisible(next)) break;
        }
        menu = next;
        row = 0;
        scroll_px = 0;
        hover_row = -1;
        hover_seg = -1;
        reset_armed_page = -1;
    }

    void setHandCursor(bool hand)
    {
        if (hand == using_hand) return;
        using_hand = hand;
        SDL_Cursor *target = hand ? hand_cursor : arrow_cursor;
        if (target != nullptr) SDL_SetCursor(target);
    }

    // ---------------------------------------------------------------------------------------
    // Key Bindings editor (mirrors KeyBindingsDialog in tools/launcher.cs)
    // ---------------------------------------------------------------------------------------
    void loadBindingValues(std::array<std::string, kBindingCount> &out) const
    {
        for (int i = 0; i < kBindingCount; ++i) out[i] = kBindingSpecs[i].default_key;
        std::ifstream file(root + "/private/keyboard.json", std::ios::binary);
        if (!file) return;
        const std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
        std::vector<std::pair<std::string, std::string>> entries;
        if (!jsonEntries(text, entries)) return;
        std::array<bool, kBindingCount> given{};
        for (int i = 0; i < kBindingCount; ++i) {
            const std::string *raw = findEntry(entries, kBindingSpecs[i].json_key);
            std::string decoded, canonical;
            if (raw != nullptr && jsonDecodeString(*raw, decoded) &&
                (decoded.empty() || canonicalKeyName(decoded, canonical))) {
                out[i] = decoded.empty() ? std::string() : canonical;
                given[i] = true;
            }
        }
        // Replay the game's menu keys: A's and B's keys from a file before them, then "confirm" and
        // "cancel" in file order, each swapping with the other menu key that held it.
        std::array<std::string, 2> menu_keys{
            kBindingSpecs[kFirstMenuKey].default_key,
            kBindingSpecs[kFirstMenuKey + 1].default_key
        };
        const auto setMenuKey = [&menu_keys](int m, const std::string &key) {
            for (int k = 0; k < 2; ++k)
                if (SDL_strcasecmp(menu_keys[k].c_str(), key.c_str()) == 0) menu_keys[k] = menu_keys[m];
            menu_keys[m] = key;
        };
        for (int m = 0; m < 2; ++m)
            if (given[m] && !out[m].empty()) setMenuKey(m, out[m]);
        for (const auto &entry : entries)
            for (int m = 0; m < 2; ++m)
                if (entry.first == kBindingSpecs[kFirstMenuKey + m].json_key &&
                    given[kFirstMenuKey + m] && !out[kFirstMenuKey + m].empty())
                    setMenuKey(m, out[kFirstMenuKey + m]);
        for (int m = 0; m < 2; ++m) {
            out[kFirstMenuKey + m] = menu_keys[m];
            given[kFirstMenuKey + m] = true;
        }
        for (int i = 0; i < kBindingCount; ++i)
            for (int j = 0; j < kBindingCount; ++j)
                if (!given[i] && given[j] && sameBindingKind(i, j) && !out[i].empty() &&
                    SDL_strcasecmp(out[i].c_str(), out[j].c_str()) == 0)
                    out[i].clear();
    }

    bool saveBindingValues(const std::array<std::string, kBindingCount> &values, std::string &error) const
    {
        const std::string path = root + "/private/keyboard.json";
        std::vector<std::pair<std::string, std::string>> entries;
        std::ifstream existing(path, std::ios::binary);
        if (existing.is_open()) {
            const std::string text{std::istreambuf_iterator<char>(existing), std::istreambuf_iterator<char>()};
            existing.close();
            if (text.find_first_not_of(" \t\r\n") != std::string::npos && !jsonEntries(text, entries)) {
                error = "Cannot read private/keyboard.json";
                return false;
            }
        } else {
            std::error_code ec;
            if (std::filesystem::exists(path, ec) || ec) {
                error = "Cannot read private/keyboard.json";
                return false;
            }
        }
        const auto put = [&entries](const std::string &key, const std::string &value) {
            for (auto &entry : entries)
                if (entry.first == key) { entry.second = value; return; }
            entries.emplace_back(key, value);
        };
        for (int i = 0; i < kBindingCount; ++i) {
            // The game refuses an empty Confirm or Cancel, so write the default instead.
            std::string key = values[i];
            if (key.empty() && i >= kFirstMenuKey) key = kBindingSpecs[i].default_key;
            put(kBindingSpecs[i].json_key, "\"" + jsonEscape(key) + "\"");
        }
        std::error_code ec;
        std::filesystem::create_directories(root + "/private", ec);
        const std::string temp = path + ".tmp";
        {
            std::ofstream file(temp, std::ios::trunc);
            file << "{\n";
            for (size_t i = 0; i < entries.size(); ++i)
                file << (i == 0 ? "  \"" : ",\n  \"") << entries[i].first << "\": " << entries[i].second;
            file << "\n}\n";
            file.close();
            if (!file) {
                std::remove(temp.c_str());
                error = "Cannot write private/keyboard.json";
                return false;
            }
        }
        std::filesystem::rename(temp, path, ec);
        if (ec) {
            std::remove(temp.c_str());
            error = "Cannot write private/keyboard.json";
            return false;
        }
        return true;
    }

    void openBindings()
    {
        loadBindingValues(binding_values);
        binding_selected = 0;
        binding_listening = -1;
        bindings_hint = "Click a key to rebind it. Click it again to cancel.";
        hover_binding = -1;
        hover_bind_defaults = hover_bind_cancel = hover_bind_save = false;
        bindings_open = true;
    }

    void closeBindings()
    {
        bindings_open = false;
        binding_listening = -1;
        hover_binding = -1;
        hover_bind_defaults = hover_bind_cancel = hover_bind_save = false;
    }

    void resetBindings()
    {
        binding_listening = -1;
        for (int i = 0; i < kBindingCount; ++i) binding_values[i] = kBindingSpecs[i].default_key;
        bindings_hint = "Defaults restored. Click Save to keep them.";
    }

    void toggleBindingListen(int index)
    {
        if (index < 0 || index >= kBindingCount) return;
        if (binding_listening == index) {
            binding_listening = -1;
            bindings_hint = "Click a key to rebind it. Click it again to cancel.";
        } else {
            binding_listening = index;
            binding_selected = index;
            bindings_hint = std::string("Press the new key for ") + kBindingSpecs[index].label + "...";
        }
    }

    void saveBindingsAndClose()
    {
        std::string error;
        if (!saveBindingValues(binding_values, error)) {
            bindings_hint = error.empty() ? "Cannot save private/keyboard.json" : error;
            return;
        }
        bindings_open = false;
        binding_listening = -1;
        notice = "Key bindings saved to private/keyboard.json";
    }

    void handleBindingsKey(SDL_Keycode key, SDL_Scancode code, SDL_Keymod mods)
    {
        if (binding_listening >= 0) {
            std::string name;
            if (keyNameFromScancode(code, name)) {
                const int listening = binding_listening;
                for (int i = 0; i < kBindingCount; ++i)
                    if (i != listening && sameBindingKind(i, listening) &&
                        SDL_strcasecmp(binding_values[i].c_str(), name.c_str()) == 0)
                        binding_values[i] = binding_values[listening];
                binding_values[listening] = name;
                binding_listening = -1;
                bindings_hint = "Click a key to rebind it. Click it again to cancel.";
            }
            return;
        }
        const bool ctrl = (mods & SDL_KMOD_CTRL) != 0 && (mods & (SDL_KMOD_ALT | SDL_KMOD_GUI)) == 0;
        if (ctrl && key == SDLK_S) { saveBindingsAndClose(); return; }
        if (ctrl && key == SDLK_R) { resetBindings(); return; }
        if (key == SDLK_F5) { saveBindingsAndClose(); return; }
        if (key == SDLK_ESCAPE) { closeBindings(); return; }
        if (key == SDLK_UP || key == SDLK_W) { moveBindings(0, -1); return; }
        if (key == SDLK_DOWN || key == SDLK_S) { moveBindings(0, 1); return; }
        if (key == SDLK_LEFT || key == SDLK_A) { moveBindings(-1, 0); return; }
        if (key == SDLK_RIGHT || key == SDLK_D) { moveBindings(1, 0); return; }
        if (key == SDLK_RETURN || key == SDLK_KP_ENTER || key == SDLK_SPACE) {
            toggleBindingListen(binding_selected);
            return;
        }
    }

    void moveBindings(int dx, int dy)
    {
        if (binding_listening >= 0) return;
        if (dx != 0) binding_selected = ((binding_selected / 8) ^ 1) * 8 + (binding_selected % 8);
        if (dy != 0) {
            const int column = binding_selected / 8;
            const int row_idx = wrapIndex(binding_selected % 8 + dy, 8);
            binding_selected = column * 8 + row_idx;
        }
    }

    void updateBindingsHover(float x, float y)
    {
        hover_binding = -1;
        for (int i = 0; i < kBindingCount; ++i)
            if (pointInRect(x, y, binding_button_rects[i])) { hover_binding = i; break; }
        hover_bind_defaults = pointInRect(x, y, bind_defaults_rect);
        hover_bind_cancel = pointInRect(x, y, bind_cancel_rect);
        hover_bind_save = pointInRect(x, y, bind_save_rect);
        setHandCursor(hover_binding >= 0 || hover_bind_defaults || hover_bind_cancel || hover_bind_save);
    }

    void handleBindingsClick(float x, float y)
    {
        for (int i = 0; i < kBindingCount; ++i) {
            if (pointInRect(x, y, binding_button_rects[i])) {
                toggleBindingListen(i);
                return;
            }
        }
        if (pointInRect(x, y, bind_defaults_rect)) resetBindings();
        else if (pointInRect(x, y, bind_cancel_rect)) closeBindings();
        else if (pointInRect(x, y, bind_save_rect)) saveBindingsAndClose();
    }

    void updateHover(float x, float y)
    {
        if (bindings_open) {
            updateBindingsHover(x, y);
            return;
        }
        const int m = hitTab(x, y);
        const int i = hitRow(x, y);
        const int seg = hitSeg(i, x, y);
        const bool over_cancel = pointInRect(x, y, cancel_rect);
        const bool over_play = pointInRect(x, y, play_rect);
        const bool over_reset = pointInRect(x, y, reset_rect);
        const bool over_discord = pointInRect(x, y, discord_rect);
        hover_tab = m;
        hover_row = i;
        hover_seg = seg;
        hover_cancel = over_cancel;
        hover_play = over_play;
        hover_reset = over_reset;
        hover_discord = over_discord;
        if (i >= 0) { in_page = true; row = i; }
        setHandCursor(m >= 0 || i >= 0 || over_cancel || over_play || over_reset || over_discord);
    }

    void clearHover()
    {
        hover_tab = -1;
        hover_row = -1;
        hover_seg = -1;
        hover_cancel = hover_play = hover_reset = hover_discord = false;
        hover_binding = -1;
        hover_bind_defaults = hover_bind_cancel = hover_bind_save = false;
        setHandCursor(false);
    }

    int click(float x, float y)
    {
        if (bindings_open) {
            handleBindingsClick(x, y);
            return -1;
        }
        if (pointInRect(x, y, discord_rect)) {
            SDL_OpenURL(kDiscordUrl);
            return -1;
        }
        if (pointInRect(x, y, play_rect)) return pressPrimaryCta();
        if (pointInRect(x, y, reset_rect)) {
            resetCurrentPage();
            return -1;
        }
        if (pointInRect(x, y, cancel_rect)) {
            stopBuild();
            return -1;
        }
        const int m = hitTab(x, y);
        if (m >= 0) {
            if (m != menu) {
                menu = m;
                row = 0;
                scroll_px = 0;
                hover_row = -1;
                hover_seg = -1;
                reset_armed_page = -1;
            }
            in_page = true;
            return -1;
        }
        const int i = hitRow(x, y);
        if (i < 0) return -1;
        in_page = true;
        row = i;
        const int item = rows()[i];
        if (isButton(item)) return activate(item);
        if (kRows[item].is_toggle) {
            change(item, 1);
        } else {
            const int seg = hitSeg(i, x, y);
            if (seg >= 0 && seg < kRows[item].count) setChoice(item, seg);
            else change(item, 1);
        }
        return -1;
    }

    // ---------------------------------------------------------------------------------------
    // Scene and modal painting
    // ---------------------------------------------------------------------------------------
    void drawDiscordLogo(float x, float y, float size, Color color, Uint8 alpha)
    {
        // A simple game-controller silhouette approximating the Discord mark without extra assets.
        rounded({x, y + size * 0.12f, size, size * 0.78f}, size * 0.34f, color, alpha);
        fill({x + size * 0.26f, y + size * 0.38f, size * 0.16f, size * 0.18f}, kRail, 235);
        fill({x + size * 0.58f, y + size * 0.38f, size * 0.16f, size * 0.18f}, kRail, 235);
    }

    void drawBindingsModal()
    {
        fill({0, 0, static_cast<float>(kWidth), static_cast<float>(kHeight)}, {8, 6, 5}, 180);
        bind_panel_rect = {170, 40, 620, 460};
        rounded(bind_panel_rect, 12, {24, 20, 18}, 250);
        roundedOutline(bind_panel_rect, 12, kWhite, 42, 1.0f);
        drawTextIn({bind_panel_rect.x + 24, bind_panel_rect.y + 12, bind_panel_rect.w - 48, 30},
            "Key Bindings", kTitleStyle, kWhite);

        const float grid_top = bind_panel_rect.y + 58;
        const float col_w = (bind_panel_rect.w - 48 - 16) / 2;
        const float label_w = 104, button_w = col_w - label_w - 8;
        for (int i = 0; i < kBindingCount; ++i) {
            const int col = i / 8, grid_r = i % 8;
            const float x = bind_panel_rect.x + 24 + col * (col_w + 16);
            const float y = grid_top + grid_r * 36;
            drawTextIn({x, y, label_w, 28}, kBindingSpecs[i].label, kCtrlStyle, {228, 218, 208});
            const SDL_FRect button{x + label_w + 8, y, button_w, 28};
            binding_button_rects[i] = button;
            const bool active = i == binding_listening;
            const bool hovered = i == hover_binding;
            const bool focused = i == binding_selected && !active;
            rounded(button, 5, active ? Color{164, 58, 36} : (hovered ? Color{62, 50, 44} : Color{44, 36, 32}));
            roundedOutline(button, 5, focused ? kGold : (active ? kGoldHover : Color{110, 92, 80}),
                focused || active ? 230 : 200, 1.0f);
            const std::string label = active ? "Press a key..." : (binding_values[i].empty() ? "-" : binding_values[i]);
            drawTextIn({button.x + 4, button.y, button.w - 8, button.h}, label, kCtrlStyle, {248, 240, 230}, 255, AlignCenter);
        }

        drawTextIn({bind_panel_rect.x + 24, bind_panel_rect.y + bind_panel_rect.h - 92, bind_panel_rect.w - 48, 22},
            bindings_hint, kMetaStyle, {196, 180, 166});

        const float button_y = bind_panel_rect.y + bind_panel_rect.h - 58;
        bind_defaults_rect = {bind_panel_rect.x + 24, button_y, 120, 32};
        bind_save_rect = {bind_panel_rect.x + bind_panel_rect.w - 24 - 110, button_y, 110, 32};
        bind_cancel_rect = {bind_save_rect.x - 10 - 96, button_y, 96, 32};
        const auto actionButton = [this](const SDL_FRect &rect, const char *label, bool hovered, bool primary) {
            rounded(rect, 5, primary ? (hovered ? Color{186, 74, 52} : Color{164, 58, 36})
                                     : (hovered ? Color{72, 58, 50} : Color{52, 42, 38}));
            roundedOutline(rect, 5, primary ? Color{206, 114, 86} : Color{120, 98, 84}, 255, 1.0f);
            drawTextIn({rect.x + 4, rect.y, rect.w - 8, rect.h}, label, kCtrlStyle, {248, 240, 230}, 255, AlignCenter);
        };
        actionButton(bind_defaults_rect, "Defaults", hover_bind_defaults, false);
        actionButton(bind_cancel_rect, "Cancel", hover_bind_cancel, false);
        actionButton(bind_save_rect, "Save", hover_bind_save, true);
    }

    void draw()
    {
        updateRenderScale();
        SDL_SetRenderDrawColor(renderer, 16, 13, 12, 255);
        SDL_RenderClear(renderer);

        // Backdrop, center-cropped to the 16:9 scene.
        if (background != nullptr) {
            float bw = 0, bh = 0;
            SDL_GetTextureSize(background, &bw, &bh);
            SDL_FRect src{0, 0, bw, bh};
            const float target_ratio = static_cast<float>(kWidth) / kHeight;
            if (bw > 0 && bh > 0) {
                if (bw / bh > target_ratio) {
                    src.w = bh * target_ratio;
                    src.x = (bw - src.w) * 0.5f;
                } else {
                    src.h = bw / target_ratio;
                    src.y = (bh - src.h) * 0.45f;
                }
            }
            SDL_RenderTexture(renderer, background, &src, nullptr);
        }

        // Soft dark scrim across the right workspace so text stays crisp over the backdrop.
        const float scrim_x = kRailW, scrim_w = kWidth - kRailW;
        const int scrim_steps = 16;
        for (int i = 0; i < scrim_steps; ++i) {
            const float t = static_cast<float>(i) / (scrim_steps - 1);
            const Uint8 alpha = static_cast<Uint8>(std::lround(236.0f + (212.0f - 236.0f) * t));
            fill({scrim_x + scrim_w * i / scrim_steps, kTopH, scrim_w / scrim_steps + 1, kHeight - kTopH}, {16, 13, 12}, alpha);
        }

        // Left navigation rail.
        fill({0, kTopH, kRailW, kHeight - kTopH}, kRail, 248);
        fill({kRailW, kTopH, 1, kHeight - kTopH}, kWhite, 20);

        // Slim top status bar.
        fill({0, 0, kWidth, kTopH}, kBar, 248);
        fill({0, kTopH, kWidth, 1}, kWhite, 20);
        const char *brand = doa1uSelected() ? "DEAD OR ALIVE 1 ULTIMATE" : "DEAD OR ALIVE 2 ULTIMATE";
        drawTextIn({18, 0, 250, kTopH}, brand, kSmallStyle, kSoft);
        const float brand_w = textWidth(brand, kSmallStyle);
        const float dot_x = 18 + brand_w + 14;
        const bool status_gold = !pending.empty() || needs_rebuild || update_build || !built;
        rounded({dot_x, kTopH * 0.5f - 3.5f, 7, 7}, 3.5f, status_gold ? kGold : kReady);
        const char *status_label = update_build ? "Rebuilding..." : needs_rebuild ? "Rebuild needed"
            : disc_missing_doa1u ? "Doa1.xbe missing on disc" : !pending.empty() ? "Update available" : (built ? "Ready to play" : "Not built yet");
        drawTextIn({dot_x + 12, 0, 260, kTopH}, status_label, kMetaStyle, kMuted);

        // Left navigation items.
        float ny = kTopH + 16;
        for (int m = 0; m < kPageCount; ++m) {
            if (!isPageVisible(m)) { tab_rects[m] = {0, 0, 0, 0}; continue; }
            const SDL_FRect nr{12, ny, kRailW - 24, 38};
            tab_rects[m] = nr;
            const bool active = m == menu, hovered = m == hover_tab;
            if (active) {
                rounded(nr, 7, kGold, in_page ? 28 : 52);
                roundedOutline(nr, 7, kGold, in_page ? 75 : 255, 1.25f);
            } else if (hovered) {
                rounded(nr, 7, kWhite, 14);
            }
            drawTextIn({nr.x + 14, nr.y, nr.w - 36, nr.h}, kPages[m].name,
                active ? kNavStyle : kRowStyle, active ? kWhite : (hovered ? kWhite : kSoft));
            if (active) rounded({nr.x + nr.w - 18, nr.y + nr.h * 0.5f - 3, 6, 6}, 3, kGold);
            else if (m == kUpdatePage && !pending.empty())
                rounded({nr.x + nr.w - 18, nr.y + nr.h * 0.5f - 3, 6, 6}, 3, kGold);
            ny += 42;
        }

        // Bottom pinned Play CTA + quiet Discord link.
        fill({16, kHeight - 118, kRailW - 32, 1}, kWhite, 18);
        play_rect = {14, kHeight - 104, kRailW - 28, 42};
        const bool planning = optional_plan != nullptr || waiting_optional_file;
        const bool importing = build != nullptr && task_kind != TaskKind::Build;
        const bool busy = hasTask() || installing;
        const bool can_play = built && !needs_rebuild && !busy;
        const bool primary_gold = can_play || ((!built || needs_rebuild) && !busy);
        rounded(play_rect, 8, primary_gold ? (hover_play ? kGoldHover : kGold) : kWhite,
            primary_gold ? 255 : (hover_play ? 28 : 16));
        if (!primary_gold) roundedOutline(play_rect, 8, kWhite, 36, 1.0f);
        std::string cta;
        if ((build != nullptr && task_kind == TaskKind::Build) || planning)
            cta = update_build ? "Rebuilding..." : "Building...";
        else if (importing || detect != nullptr || installing)
            cta = "Working...";
        else if (needs_rebuild)
            cta = "Rebuild";
        else if (built)
            cta = "Play";
        else
            cta = "Choose ISO";
        drawTextIn({play_rect.x + 6, play_rect.y, play_rect.w - 12, play_rect.h}, cta,
            kCtaStyle, primary_gold ? kDark : kWhite, 255, AlignCenter);
        if (can_play) {
            const std::string key_tag = gamepad_mode ? "START" : "F5";
            drawTextIn({play_rect.x, play_rect.y, play_rect.w - 12, play_rect.h}, key_tag,
                kSmallStyle, kDark, 150, AlignRight);
        }

        discord_rect = {14, kHeight - 50, kRailW - 28, 32};
        if (hover_discord) rounded(discord_rect, 6, {88, 101, 242}, 48);
        drawDiscordLogo(discord_rect.x + 12, discord_rect.y + 7, 16, hover_discord ? Color{148, 160, 255} : kMuted, 255);
        drawTextIn({discord_rect.x + 36, discord_rect.y, discord_rect.w - 42, discord_rect.h}, "Join Discord",
            kMetaStyle, hover_discord ? kWhite : kMuted);

        // Right workspace header or Game hero banner.
        const Page &page = kPages[menu];
        reset_rect = {0, 0, 0, 0};
        if (menu == kGamePage) {
            const SDL_FRect hero{kContentX, kHeaderY, kContentW, kGameHeroH};
            const SDL_Rect hero_clip{static_cast<int>(hero.x), static_cast<int>(hero.y),
                                     static_cast<int>(hero.w), static_cast<int>(hero.h)};
            rounded(hero, 10, {14, 11, 10}, 255);
            SDL_SetRenderClipRect(renderer, &hero_clip);
            if (background != nullptr) {
                float bw = 0, bh = 0;
                SDL_GetTextureSize(background, &bw, &bh);
                const SDL_FRect src{bw * 0.25f, bh * 0.052f, bw * 0.75f, bh * 0.5f};
                SDL_RenderTexture(renderer, background, &src, &hero);
            }
            if (hero_shade != nullptr) SDL_RenderTexture(renderer, hero_shade, nullptr, &hero);
            SDL_SetRenderClipRect(renderer, nullptr);
            // Iconic brushed-silver title emblem in the upper-right of the hero card.
            const float logo_right = hero.x + hero.w - 22;
            const char *numeral = doa1uSelected() ? "1" : "2";
            const float two_w = textWidth(numeral, kBigLogoStyle) + 2;
            drawTextShadowed({hero.x, hero.y + 8, logo_right - hero.x, 58}, numeral, kBigLogoStyle, {236, 238, 239}, AlignRight);
            drawTextShadowed({hero.x, hero.y + 24, logo_right - hero.x - two_w - 8, 36}, "DEAD OR ALIVE",
                kLogoStyle, {230, 233, 234}, AlignRight);
            drawTextShadowed({hero.x, hero.y + 64, logo_right - hero.x, 24}, "ULTIMATE",
                kUltimateStyle, {218, 222, 223}, AlignRight);
            const std::string hero_title = disc_missing_doa1u ? "DOA1U Unavailable" : built ? "Ready to Fight" : "Build Required";
            const std::string summary = choiceText(RESOLUTION, choice[RESOLUTION]) + "  ·  " +
                choiceText(DISPLAY_MODE, choice[DISPLAY_MODE]) + "  ·  " +
                choiceText(WIDESCREEN, choice[WIDESCREEN]) + "  ·  " +
                choiceText(SURROUND, choice[SURROUND]);
            drawTextIn({hero.x + 20, hero.y + hero.h - 56, hero.w - 40, 26}, hero_title, kTitleStyle, kWhite);
            drawTextIn({hero.x + 20, hero.y + hero.h - 28, hero.w - 40, 20},
                built ? summary : buildStatus(), kMetaStyle, kSoft);
            roundedOutline(hero, 10, kWhite, 30, 1.0f);
        } else {
            const std::string sub = pageInfo();
            const float head_w = page.has_defaults ? kContentW - 140 : kContentW;
            drawTextIn({kContentX, kHeaderY - 2, head_w, 28}, page.name, kTitleStyle, kWhite);
            drawTextIn({kContentX, kHeaderY + 25, head_w, 18}, sub, kMetaStyle, kMuted);
            if (page.has_defaults) {
                const bool armed = reset_armed_page == menu && SDL_GetTicks() < reset_armed_until;
                const std::string rlabel = armed ? "Confirm Reset?" : "Reset Defaults";
                const float rw = textWidth(rlabel, kCtrlStyle) + 24;
                reset_rect = {kContentRight - rw, kHeaderY + 4, rw, 28};
                rounded(reset_rect, 6, armed ? kGold : kWhite,
                    armed ? 56 : (hover_reset ? 24 : 12));
                roundedOutline(reset_rect, 6, armed ? kGold : kWhite,
                    armed ? 255 : (hover_reset ? 50 : 24), 1.0f);
                drawTextIn({reset_rect.x + 4, reset_rect.y, reset_rect.w - 8, reset_rect.h}, rlabel,
                    kCtrlStyle, armed ? kGold : (hover_reset ? kWhite : kSoft), 255, AlignCenter);
            }
            fill({kContentX, kListTopY - 8, kContentW, 1}, kWhite, 18);
        }

        // Scrollable grouped rows list.
        clampScroll();
        std::vector<float> y_tops;
        float total_h = 0;
        computeRowLayout(y_tops, total_h);
        const auto &r = rows();
        const float list_top = listStartY(), list_bot = listBottom(), rh = currentRowH();
        const bool has_scroll = max_scroll_px > 1.0f;
        const float list_right = has_scroll ? kContentRight - 14 : kContentRight;
        row_rects.assign(r.size(), {0, 0, 0, 0});
        seg_rects.assign(r.size(), {});

        const SDL_Rect list_clip{static_cast<int>(kContentX - 2), static_cast<int>(list_top),
                                 static_cast<int>(kContentW + 4), static_cast<int>(std::max(1.0f, list_bot - list_top))};
        SDL_SetRenderClipRect(renderer, &list_clip);
        for (size_t i = 0; i < r.size(); ++i) {
            const int item = r[i];
            const float ry = list_top + y_tops[i] - scroll_px;
            const Row &row_def = kRows[item];
            if (row_def.section != nullptr) {
                const float sy = ry - kSectionH;
                if (sy + kSectionH >= list_top && sy <= list_bot) {
                    const float sw = textWidth(row_def.section, kSectionStyle);
                    drawTextIn({kContentX + 2, sy, std::max(20.0f, sw + 8), kSectionH},
                        row_def.section, kSectionStyle, kMuted);
                    const float line_x = kContentX + sw + 14;
                    if (list_right > line_x)
                        fill({line_x, sy + kSectionH * 0.5f + 1, list_right - line_x, 1}, kWhite, 18);
                }
            }
            if (ry + rh < list_top || ry > list_bot) continue;

            const SDL_FRect rr{kContentX, ry, list_right - kContentX, rh};
            row_rects[i] = rr;
            const bool selected = in_page && static_cast<int>(i) == row;
            const bool hovered = static_cast<int>(i) == hover_row;
            if (selected || hovered) {
                rounded(rr, 6, selected ? kGold : kWhite, selected ? 24 : 11);
                if (selected) roundedOutline(rr, 6, kGold, 72, 1.0f);
            }

            if (isButton(item)) {
                drawTextIn({rr.x + 12, rr.y, 230, rr.h}, row_def.label,
                    selected ? kRowBoldStyle : kRowStyle, selected ? kWhite : kSoft);
                const std::string verb = valueText(item);
                const float bw = std::max(88.0f, textWidth(verb, kCtrlStyle) + 26.0f);
                const SDL_FRect btn{rr.x + rr.w - bw - 8, rr.y + (rr.h - 26) * 0.5f, bw, 26};
                seg_rects[i] = {btn};
                rounded(btn, 6, hovered ? kGold : kWhite, hovered ? 44 : (selected ? 26 : 16));
                roundedOutline(btn, 6, hovered ? kGold : kWhite, hovered ? 150 : 34, 1.0f);
                drawTextIn({btn.x + 4, btn.y, btn.w - 8, btn.h}, verb, kCtrlStyle, kWhite, 255, AlignCenter);
                const std::string detail = rowDetail(item);
                if (!detail.empty()) {
                    const float dx = rr.x + 190;
                    const float dw = std::max(20.0f, btn.x - 14 - dx);
                    drawTextIn({dx, rr.y, dw, rr.h}, detail, kMetaStyle, kMuted, 255, AlignRight);
                }
            } else if (row_def.is_toggle) {
                const bool on = choice[item] != 0;
                const SDL_FRect track{rr.x + rr.w - 42 - 10, rr.y + (rr.h - 22) * 0.5f, 42, 22};
                seg_rects[i] = {track};
                const std::string state = choiceText(item, choice[item]);
                const float max_state_w = std::max(38.0f, track.x - 8 - (rr.x + 80));
                const float state_w = std::min(max_state_w, std::max(38.0f, textWidth(state, kMetaStyle) + 4.0f));
                drawTextIn({track.x - state_w - 8, rr.y, state_w, rr.h}, state, kMetaStyle, on ? kGold : kMuted, 255, AlignRight);
                drawTextIn({rr.x + 12, rr.y, std::max(60.0f, track.x - state_w - 16 - (rr.x + 12)), rr.h}, row_def.label,
                    selected ? kRowBoldStyle : kRowStyle, selected ? kWhite : kSoft);
                rounded(track, 11, on ? kGold : kWhite, on ? 255 : 20);
                roundedOutline(track, 11, on ? kGold : kWhite, on ? 255 : 42, 1.0f);
                const float knob = 16;
                const float kx = on ? track.x + track.w - knob - 3 : track.x + 3;
                rounded({kx, track.y + 3, knob, knob}, knob * 0.5f, on ? kDark : kWhite);
            } else {
                const int n = row_def.count;
                std::vector<float> sws(static_cast<size_t>(n));
                float total_w = 0;
                for (int s = 0; s < n; ++s) {
                    const std::string label = choiceText(item, s);
                    sws[s] = std::max(46.0f, textWidth(label, kCtrlStyle) + 20.0f);
                    total_w += sws[s];
                }
                const float tray_h = 26, tray_x = rr.x + rr.w - total_w - 8, tray_y = rr.y + (rr.h - tray_h) * 0.5f;
                const SDL_FRect tray{tray_x, tray_y, total_w, tray_h};
                drawTextIn({rr.x + 12, rr.y, std::max(60.0f, tray_x - 8 - (rr.x + 12)), rr.h}, row_def.label,
                    selected ? kRowBoldStyle : kRowStyle, selected ? kWhite : kSoft);
                rounded(tray, 6, kWhite, 11);
                seg_rects[i].resize(static_cast<size_t>(n));
                float sx = tray_x;
                for (int s = 0; s < n; ++s) {
                    const SDL_FRect sr{sx, tray_y, sws[s], tray_h};
                    seg_rects[i][s] = sr;
                    const bool active = s == choice[item];
                    const bool seg_hot = hovered && hover_seg == s;
                    const SDL_FRect inner{sr.x + 1.5f, sr.y + 1.5f, sr.w - 3, sr.h - 3};
                    if (active) rounded(inner, 4.5f, selected || seg_hot ? kGoldHover : kGold);
                    else if (seg_hot) rounded(inner, 4.5f, kWhite, 22);
                    const std::string label = choiceText(item, s);
                    drawTextIn({sr.x + 3, sr.y, sr.w - 6, sr.h}, label, kCtrlStyle,
                        active ? kDark : (seg_hot ? kWhite : kSoft), 255, AlignCenter);
                    sx += sws[s];
                }
                roundedOutline(tray, 6, kWhite, 24, 1.0f);
            }
        }
        SDL_SetRenderClipRect(renderer, nullptr);

        if (has_scroll) {
            const float track_x = kContentRight - 5;
            const float view_h = std::max(40.0f, list_bot - list_top);
            const float thumb_h = std::max(28.0f, view_h * view_h / std::max(view_h, total_h));
            const float thumb_y = list_top + (view_h - thumb_h) * (scroll_px / max_scroll_px);
            rounded({track_x, list_top, 4, view_h}, 2, kWhite, 20);
            rounded({track_x, thumb_y, 4, thumb_h}, 2, kGold, 150);
        }

        // Dedicated task strip above the footer during builds/imports/updates.
        cancel_rect = {0, 0, 0, 0};
        if (hasTaskBar()) {
            const SDL_FRect strip{kContentX, kTaskBarY, kContentW, kTaskBarH};
            rounded(strip, 6, kGold, 28);
            roundedOutline(strip, 6, kGold, 85, 1.0f);
            float text_right = strip.x + strip.w - 10;
            if (canCancelTask()) {
                const float cw = std::max(68.0f, textWidth("Cancel", kCtrlStyle) + 22.0f);
                cancel_rect = {strip.x + strip.w - cw - 4, strip.y + 3, cw, strip.h - 6};
                rounded(cancel_rect, 5, hover_cancel ? kDangerHover : kDanger);
                drawTextIn({cancel_rect.x + 4, cancel_rect.y, cancel_rect.w - 8, cancel_rect.h}, "Cancel",
                    kCtrlStyle, kWhite, 255, AlignCenter);
                text_right = cancel_rect.x - 8;
            }
            const std::string bar = task_progress.empty() ? "Working..." : task_progress;
            drawTextIn({strip.x + 12, strip.y, std::max(40.0f, text_right - (strip.x + 12)), strip.h},
                bar, kCtrlStyle, kGold);
        }

        // Calm footer: description of hovered/selected row on the left, adaptive hints on the right.
        fill({kRailW + 1, kFooterY, kWidth - kRailW - 1, kFooterH}, {14, 12, 11}, 238);
        fill({kRailW + 1, kFooterY, kWidth - kRailW - 1, 1}, kWhite, 18);
        const bool ps = gamepad_mode && playstationPad();
        const std::string hint = canCancelTask()
            ? (gamepad_mode
                ? (ps ? "L1/R1 Tab  ·  D-Pad Adjust  ·  Square Cancel" : "LB/RB Tab  ·  D-Pad Adjust  ·  X Cancel")
                : "Q/E Tab  ·  Arrows Adjust  ·  Ctrl+C Cancel")
            : (gamepad_mode
                ? (ps ? "L1/R1 Tab  ·  D-Pad Adjust  ·  Start Play" : "LB/RB Tab  ·  D-Pad Adjust  ·  Start Play")
                : "Q/E Tab  ·  Arrows Adjust  ·  F5 Play");
        const float hint_w = textWidth(hint, kSmallStyle) + 10;
        drawTextIn({kContentRight - hint_w, kFooterY, hint_w, kFooterH}, hint, kSmallStyle, kMuted, 255, AlignRight);
        const int info_row = hover_row >= 0 && hover_row < static_cast<int>(r.size()) ? hover_row : row;
        const std::string info = !notice.empty() ? notice
            : in_page && info_row >= 0 && info_row < static_cast<int>(r.size()) ? rowInfo(r[info_row])
            : pageInfo();
        const float info_w = std::max(120.0f, kContentRight - hint_w - kContentX - 18);
        const std::vector<std::string> lines = wrapText(info, kMetaStyle, info_w, 2);
        if (lines.size() <= 1) {
            drawTextIn({kContentX, kFooterY + 4, info_w, kFooterH - 8}, lines.empty() ? std::string() : lines[0],
                kMetaStyle, !notice.empty() ? kGold : kSoft);
        } else {
            drawTextIn({kContentX, kFooterY + 4, info_w, 22}, lines[0], kMetaStyle, !notice.empty() ? kGold : kSoft);
            drawTextIn({kContentX, kFooterY + 22, info_w, 22}, lines[1], kMetaStyle, !notice.empty() ? kGold : kSoft);
        }

        if (bindings_open) drawBindingsModal();
        SDL_RenderPresent(renderer);
    }
};

enum class SchemaKind { Null, Bool, Int, String };
struct SchemaValue {
    SchemaKind kind;
    bool b = false;
    int n = 0;
    const char *s = nullptr;
    static SchemaValue makeNull() { return {SchemaKind::Null, false, 0, nullptr}; }
    static SchemaValue makeBool(bool v) { return {SchemaKind::Bool, v, 0, nullptr}; }
    static SchemaValue makeInt(int v) { return {SchemaKind::Int, false, v, nullptr}; }
    static SchemaValue makeString(const char *v) { return {SchemaKind::String, false, 0, v}; }
};
struct SchemaChoiceSpec {
    SchemaValue value;
    std::vector<std::pair<const char *, SchemaValue>> also;
};

bool schemaValueMatches(const std::string &raw, const SchemaValue &expected)
{
    switch (expected.kind) {
    case SchemaKind::Null: return raw == "null";
    case SchemaKind::Bool: return raw == (expected.b ? "true" : "false");
    case SchemaKind::Int: return raw == std::to_string(expected.n);
    case SchemaKind::String: {
        std::string decoded;
        return jsonDecodeString(raw, decoded) && decoded == expected.s;
    }
    }
    return false;
}

bool expectedSchemaChoices(Item item, std::vector<SchemaChoiceSpec> &out)
{
    out.clear();
    switch (item) {
    case GAME:
        for (const char *v : kGames) out.push_back({SchemaValue::makeString(v), {}});
        return true;
    case RESOLUTION:
        for (int v : kHeights) out.push_back({SchemaValue::makeInt(v), {}});
        return true;
    case DISPLAY_MODE:
        for (const char *v : kDisplayModes) out.push_back({SchemaValue::makeString(v), {}});
        return true;
    case WIDESCREEN:
        for (size_t i = 0; i < std::size(kScreens); ++i)
            out.push_back({SchemaValue::makeString(kScreens[i]), {{"widescreen", SchemaValue::makeBool(i != 0)}}});
        return true;
    case FPS:
        for (int v : kFpsValues) out.push_back({SchemaValue::makeInt(v), {}});
        return true;
    case MSAA:
        for (int v : kSamples) out.push_back({SchemaValue::makeInt(v), {}});
        return true;
    case SHARPEN:
        for (const char *v : kSharpens) out.push_back({SchemaValue::makeString(v), {}});
        return true;
    case LIGHTING:
        out.push_back({SchemaValue::makeString("original"), {}});
        out.push_back({SchemaValue::makeString("per-pixel"), {}});
        return true;
    case TONEMAP:
        for (const char *v : kToneMaps) out.push_back({SchemaValue::makeString(v), {}});
        return true;
    case HIT_VOICES:
        out.push_back({SchemaValue::makeNull(), {{"hitVoices", SchemaValue::makeBool(false)}}});
        out.push_back({SchemaValue::makeString("quiet"), {{"hitVoices", SchemaValue::makeBool(true)}}});
        out.push_back({SchemaValue::makeString("normal"), {{"hitVoices", SchemaValue::makeBool(true)}}});
        out.push_back({SchemaValue::makeString("loud"), {{"hitVoices", SchemaValue::makeBool(true)}}});
        return true;
    case CPU_COSTUMES:
        out.push_back({SchemaValue::makeBool(false), {{"cpuDoa1Costumes", SchemaValue::makeBool(true)}}});
        out.push_back({SchemaValue::makeBool(true), {{"cpuDoa1Costumes", SchemaValue::makeBool(true)}}});
        out.push_back({SchemaValue::makeBool(true), {{"cpuDoa1Costumes", SchemaValue::makeBool(false)}}});
        return true;
    case VOICE_CHAT:
        for (const char *v : kVoiceChats) out.push_back({SchemaValue::makeString(v), {}});
        return true;
    case TEXT_CHAT:
        for (const char *v : kTextChats) out.push_back({SchemaValue::makeString(v), {}});
        return true;
    case TEXTURE_DUMP:
        for (const char *v : kDumps) out.push_back({SchemaValue::makeString(v), {}});
        return true;
    case KEYBOARD_PORT:
        for (int i = 0; i < 4; ++i) out.push_back({SchemaValue::makeInt(i), {}});
        return true;
    case MAIN_MENU: case UNLOCKS: case DEDICATION:
        out.push_back({SchemaValue::makeBool(true), {}});
        out.push_back({SchemaValue::makeBool(false), {}});
        return true;
    case SMAA: case AO: case UI_UPSCALE: case VRR: case SURROUND: case SKIP_INTRO:
    case ADDED_COSTUMES: case CHRISTIE: case STAGE_SELECT: case FREE_CAMERA: case SWIMSUITS:
    case START_FAVORITE: case CHECK_UPDATES:
        out.push_back({SchemaValue::makeBool(false), {}});
        out.push_back({SchemaValue::makeBool(true), {}});
        return true;
    default:
        return false;
    }
}

bool schemaChoicesMatch(const std::vector<SchemaChoiceSpec> &expected, const std::vector<SettingEntries> &parsed)
{
    if (parsed.size() != expected.size()) return false;
    for (size_t i = 0; i < expected.size(); ++i) {
        const std::string *value = findEntry(parsed[i], "value");
        if (value == nullptr || !schemaValueMatches(*value, expected[i].value)) return false;
        const std::string *more = findEntry(parsed[i], "also");
        if (expected[i].also.empty()) {
            if (more != nullptr && *more != "null") {
                SettingEntries also;
                if (!jsonEntries(*more, also) || !also.empty()) return false;
            }
        } else {
            SettingEntries also;
            if (more == nullptr || !jsonEntries(*more, also) || also.size() != expected[i].also.size()) return false;
            for (const auto &[also_key, also_expected] : expected[i].also) {
                const std::string *actual = findEntry(also, also_key);
                if (actual == nullptr || !schemaValueMatches(*actual, also_expected)) return false;
            }
        }
    }
    return true;
}

// Text and defaults from the shared schema; a missing or mismatched entry keeps the built-in ones.
void applySchema(Launcher &launcher, const SettingEntries &saved, bool settings_readable)
{
    SettingEntries schema;
    if (!readEntries(launcher.root + "/tools/launcher_settings_schema.json", schema)) return;
    static std::deque<std::string> texts; // owns what kRows points at
    for (const auto &[item, key] : kSchemaKeys) {
        const std::string *raw = findEntry(schema, key);
        SettingEntries entry;
        if (raw == nullptr || !jsonEntries(*raw, entry)) continue;
        Row &row = kRows[item];
        const auto text = [&entry](const char *&field, const char *name) {
            const std::string *value = findEntry(entry, name);
            std::string decoded;
            if (value != nullptr && jsonDecodeString(*value, decoded)) field = texts.emplace_back(decoded).c_str();
        };
        const std::string *list = findEntry(entry, "choices");
        if (item == CHOOSE_ISO) {
            if (list != nullptr) continue;
            text(row.label, "label");
            text(row.section, "section");
            continue;
        }
        std::vector<SettingEntries> parsed_choices;
        std::vector<SchemaChoiceSpec> expected;
        if (list != nullptr) {
            const std::vector<std::string> choices = jsonElements(*list);
            if (static_cast<int>(choices.size()) != row.count || !expectedSchemaChoices(item, expected)) continue;
            parsed_choices.resize(choices.size());
            bool ok = true;
            for (size_t i = 0; i < choices.size(); ++i)
                if (!jsonEntries(choices[i], parsed_choices[i])) { ok = false; break; }
            if (!ok || !schemaChoicesMatch(expected, parsed_choices)) continue;
        }
        text(row.label, "label");
        text(row.info, "description");
        text(row.section, "section");
        if (list == nullptr) continue;
        std::vector<std::string> labels;
        labels.reserve(parsed_choices.size());
        for (int i = 0; i < row.count; ++i) {
            std::string label = entryStr(parsed_choices[static_cast<size_t>(i)], "label", "");
            if (label.find_first_not_of(" \t\r\n") == std::string::npos)
                label = Launcher::choiceText(item, i);
            labels.push_back(std::move(label));
        }
        g_choice_labels[item] = std::move(labels);
        const std::string *fallback = findEntry(entry, "default");
        if (fallback == nullptr || *fallback == "null") continue;
        int index = -1;
        for (int i = 0; i < row.count; ++i) {
            if (schemaValueMatches(*fallback, expected[static_cast<size_t>(i)].value)) { index = i; break; }
        }
        if (index < 0) continue;
        launcher.defaults[item] = index;
        bool is_saved = !settings_readable || findEntry(saved, key) != nullptr;
        for (const auto &spec : expected)
            for (const auto &other : spec.also)
                is_saved = is_saved || findEntry(saved, other.first) != nullptr;
        if (!is_saved) launcher.choice[item] = index;
    }
}

// Direction from every open gamepad's d-pad and left stick.
void heldDirection(int &dx, int &dy)
{
    dx = dy = 0;
    int count = 0;
    SDL_JoystickID *ids = SDL_GetGamepads(&count);
    for (int i = 0; ids != nullptr && i < count; ++i) {
        SDL_Gamepad *pad = SDL_GetGamepadFromID(ids[i]);
        if (pad == nullptr) continue;
        const int x = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX);
        const int y = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTY);
        if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_UP) || y < -16000) dy = -1;
        else if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_DOWN) || y > 16000) dy = 1;
        if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_LEFT) || x < -16000) dx = -1;
        else if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_RIGHT) || x > 16000) dx = 1;
    }
    SDL_free(ids);
}

void closeAllGamepads()
{
    int count = 0;
    SDL_JoystickID *ids = SDL_GetGamepads(&count);
    for (int i = 0; ids != nullptr && i < count; ++i) {
        if (SDL_Gamepad *pad = SDL_GetGamepadFromID(ids[i])) SDL_CloseGamepad(pad);
    }
    SDL_free(ids);
}

} // namespace

int main(int argc, char **argv)
{
    // run_game.py shows a failed game here: Steam's Game Mode has no terminal.
    if (argc > 1 && std::strcmp(argv[1], "--error-dialog") == 0) {
        if (argc == 4 && SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, argv[2], argv[3], nullptr)) return 0;
        std::fprintf(stderr, "launcher: --error-dialog failed: %s\n", SDL_GetError());
        return 2;
    }
    const std::string root = argc > 1 ? argv[1] : ".";
    const std::string settings_path = root + "/private/launcher.json";
    SettingEntries saved_entries;
    bool settings_readable = true;
    Settings settings = loadSettings(settings_path, &saved_entries, &settings_readable);
    // Older builds kept Jukebox albums in private/jukebox; tools/import_soundtrack.py writes jukebox/.
    {
        std::error_code ec;
        const std::filesystem::path jukebox = std::filesystem::path(root) / "jukebox";
        const std::filesystem::path old_jukebox = std::filesystem::path(root) / "private" / "jukebox";
        if (!std::filesystem::exists(jukebox, ec) && std::filesystem::exists(old_jukebox, ec))
            std::filesystem::rename(old_jukebox, jukebox, ec);
    }
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");

    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        std::fprintf(stderr, "launcher: SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }
    int primary_h = 720;
    if (const SDL_DisplayMode *mode = SDL_GetCurrentDisplayMode(SDL_GetPrimaryDisplay()))
        primary_h = mode->h;
    if (settings.height == 0) settings.height = primary_h;

    const bool steam_mode = SDL_getenv("SteamTenfoot") != nullptr || SDL_getenv("SteamDeck") != nullptr;
    bool fullscreen = steam_mode;
    SDL_Window *window = nullptr;
    Launcher launcher;
    launcher.updater_available = SDL_GetPathInfo((root + "/VERSION").c_str(), nullptr);
    launcher.gamepad_mode = steam_mode;
    launcher.root = root;
    launcher.game_source = settings.game_source;
    launcher.refreshImportedDiscsSummary();

    SDL_Rect usable{0, 0, kWidth, kHeight};
    if (!SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(), &usable) || usable.w <= 0 || usable.h <= 0)
        usable = {0, 0, kWidth, kHeight};
    const float fit = std::clamp(std::min(usable.w * 0.92f / kWidth, usable.h * 0.92f / kHeight), 0.5f, 3.0f);
    const int window_w = std::max(1, static_cast<int>(std::lround(kWidth * fit)));
    const int window_h = std::max(1, static_cast<int>(std::lround(kHeight * fit)));
    const SDL_WindowFlags window_flags = (fullscreen ? SDL_WINDOW_FULLSCREEN : SDL_WINDOW_RESIZABLE) | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    if (!SDL_CreateWindowAndRenderer(settings.game == "doa1u" ? "Dead or Alive 1 Ultimate" : "Dead or Alive 2 Ultimate", window_w, window_h, window_flags,
            &window, &launcher.renderer)) {
        std::fprintf(stderr, "launcher: cannot open a window: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }
    launcher.window = window;
    launcher.arrow_cursor = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_DEFAULT);
    launcher.hand_cursor = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_POINTER);
    if (SDL_Surface *icon = SDL_LoadPNG((root + "/private/launcher-icon.png").c_str())) {
        SDL_SetWindowIcon(window, icon);
        SDL_DestroySurface(icon);
    }
    SDL_SetRenderLogicalPresentation(launcher.renderer, kWidth, kHeight, SDL_LOGICAL_PRESENTATION_LETTERBOX);
    SDL_SetRenderVSync(launcher.renderer, 1);
    SDL_SetRenderDrawBlendMode(launcher.renderer, SDL_BLENDMODE_BLEND);
    SDL_SetDefaultTextureScaleMode(launcher.renderer, SDL_SCALEMODE_LINEAR);
    launcher.loadFonts();
    for (const char *path : {"/private/launcher-background.png", "/tools/launcher-background.png"}) {
        if (SDL_Surface *picture = SDL_LoadPNG((root + path).c_str())) {
            launcher.background = SDL_CreateTextureFromSurface(launcher.renderer, picture);
            SDL_DestroySurface(picture);
            break;
        }
    }
    {
        std::vector<unsigned char> pixels(256 * 4);
        for (int i = 0; i < 256; ++i) {
            const float t = static_cast<float>(i) / 255.0f;
            const float alpha = t < 0.55f ? 20.0f + (90.0f - 20.0f) * (t / 0.55f)
                                          : 90.0f + (238.0f - 90.0f) * ((t - 0.55f) / 0.45f);
            pixels[i * 4 + 0] = 14;
            pixels[i * 4 + 1] = 11;
            pixels[i * 4 + 2] = 10;
            pixels[i * 4 + 3] = static_cast<unsigned char>(std::lround(alpha));
        }
        launcher.hero_shade = SDL_CreateTexture(launcher.renderer, SDL_PIXELFORMAT_RGBA32,
            SDL_TEXTUREACCESS_STATIC, 1, 256);
        if (launcher.hero_shade != nullptr) {
            SDL_UpdateTexture(launcher.hero_shade, nullptr, pixels.data(), 4);
            SDL_SetTextureBlendMode(launcher.hero_shade, SDL_BLENDMODE_BLEND);
            SDL_SetTextureScaleMode(launcher.hero_shade, SDL_SCALEMODE_LINEAR);
        }
    }
    launcher.cross = loadGlyph(launcher.renderer, root, "playstation_button_color_cross");
    launcher.circle = loadGlyph(launcher.renderer, root, "playstation_button_color_circle");
    launcher.l1 = loadGlyph(launcher.renderer, root, "playstation_trigger_l1");
    launcher.r1 = loadGlyph(launcher.renderer, root, "playstation_trigger_r1");

    const auto nearestHeight = [](int h) {
        const int idx = static_cast<int>(std::upper_bound(std::begin(kHeights), std::end(kHeights), h) - std::begin(kHeights)) - 1;
        return std::max(0, idx);
    };
    launcher.defaults[RESOLUTION] = nearestHeight(primary_h);
    launcher.defaults[DISPLAY_MODE] = 1; // borderless
    launcher.defaults[MSAA] = static_cast<int>(std::size(kSamples)) - 1;
    launcher.defaults[SMAA] = 1;
    launcher.defaults[SHARPEN] = 0;
    launcher.defaults[AO] = 0;
    launcher.defaults[LIGHTING] = 0;
    launcher.defaults[TONEMAP] = 0;
    launcher.defaults[UI_UPSCALE] = 1;
    launcher.defaults[MAIN_MENU] = 0; // grouped
    launcher.defaults[WIDESCREEN] = 1; // 16:9
    launcher.defaults[FPS] = 0; // 60 fps
    launcher.defaults[VRR] = 0; // off
    launcher.defaults[SURROUND] = 0;
    launcher.defaults[HIT_VOICES] = 2; // normal
    launcher.defaults[VOICE_CHAT] = 0; // muted
    launcher.defaults[TEXT_CHAT] = 0; // left
    launcher.defaults[SKIP_INTRO] = 0;
    launcher.defaults[UNLOCKS] = 0; // everything
    launcher.defaults[CPU_COSTUMES] = 0;
    launcher.defaults[ADDED_COSTUMES] = 1;
    launcher.defaults[CHRISTIE] = 1;
    launcher.defaults[FREE_CAMERA] = 0;
    launcher.defaults[SWIMSUITS] = 1;
    launcher.defaults[START_FAVORITE] = 0;
    launcher.defaults[DEDICATION] = 0; // show
    launcher.defaults[STAGE_SELECT] = 0; // Wide Hero
    launcher.defaults[TEXTURE_DUMP] = 0;
    launcher.defaults[KEYBOARD_PORT] = 0;
    launcher.defaults[CHECK_UPDATES] = 1;
    launcher.defaults[GAME] = 0;

    launcher.choice[GAME] = settings.game == "doa1u" ? 1 : 0;
    launcher.choice[RESOLUTION] = nearestHeight(settings.height);
    launcher.choice[DISPLAY_MODE] = settings.display_mode == "windowed" ? 0 : settings.display_mode == "fullscreen" ? 2 : 1;
    launcher.choice[MSAA] = static_cast<int>(std::upper_bound(std::begin(kSamples), std::end(kSamples),
        std::max(settings.msaa, 1)) - std::begin(kSamples)) - 1;
    launcher.choice[SMAA] = settings.smaa ? 1 : 0;
    launcher.choice[UI_UPSCALE] = settings.ui_upscale ? 1 : 0;
    launcher.choice[MAIN_MENU] = settings.menu_categories ? 0 : 1;
    launcher.choice[LIGHTING] = settings.per_pixel_lighting ? 1 : 0;
    for (int i = 0; i < static_cast<int>(std::size(kToneMaps)); ++i)
        if (settings.tone_mapping == kToneMaps[i]) launcher.choice[TONEMAP] = i;
    for (int i = 0; i < static_cast<int>(std::size(kSharpens)); ++i)
        if (settings.sharpen == kSharpens[i]) launcher.choice[SHARPEN] = i;
    launcher.choice[AO] = settings.ao ? 1 : 0;
    launcher.choice[WIDESCREEN] = 3; // a saved 21:9 "W:H"
    for (int i = 0; i < static_cast<int>(std::size(kScreens)); ++i)
        if (settings.screen == kScreens[i]) launcher.choice[WIDESCREEN] = i;
    for (int i = 0; i < static_cast<int>(std::size(kFpsValues)); ++i)
        if (settings.fps == kFpsValues[i]) launcher.choice[FPS] = i;
    launcher.choice[VRR] = settings.vrr ? 1 : 0;
    launcher.choice[SURROUND] = settings.surround ? 1 : 0;
    launcher.choice[HIT_VOICES] = hitVoicesChoice(settings);
    for (int i = 0; i < static_cast<int>(std::size(kVoiceChats)); ++i)
        if (settings.voice_chat == kVoiceChats[i]) launcher.choice[VOICE_CHAT] = i;
    for (int i = 0; i < static_cast<int>(std::size(kTextChats)); ++i)
        if (settings.text_chat == kTextChats[i]) launcher.choice[TEXT_CHAT] = i;
    launcher.choice[SKIP_INTRO] = settings.skip_intro ? 1 : 0;
    launcher.choice[CHECK_UPDATES] = settings.check_updates ? 1 : 0;
    launcher.choice[UNLOCKS] = settings.unlock_all ? 0 : 1;
    launcher.choice[CPU_COSTUMES] = !settings.random_cpu_costumes ? 0 : settings.cpu_doa1_costumes ? 1 : 2;
    launcher.choice[ADDED_COSTUMES] = settings.added_costumes ? 1 : 0;
    launcher.choice[CHRISTIE] = settings.christie ? 1 : 0;
    launcher.choice[FREE_CAMERA] = settings.free_camera ? 1 : 0;
    launcher.choice[SWIMSUITS] = settings.swimsuits ? 1 : 0;
    launcher.choice[START_FAVORITE] = settings.start_favorite ? 1 : 0;
    launcher.choice[DEDICATION] = settings.dedication ? 0 : 1;
    launcher.choice[STAGE_SELECT] = settings.classic_stage_select ? 1 : 0;
    for (int i = 0; i < static_cast<int>(std::size(kDumps)); ++i)
        if (settings.texture_dump == kDumps[i]) launcher.choice[TEXTURE_DUMP] = i;
    launcher.choice[KEYBOARD_PORT] = settings.keyboard_port & 3;
    const Settings loaded = settings;
    const int loaded_screen = launcher.choice[WIDESCREEN];
    applySchema(launcher, saved_entries, settings_readable);
    const int loaded_voice_chat = launcher.choice[VOICE_CHAT];
    const int loaded_text_chat = launcher.choice[TEXT_CHAT];
    const int loaded_cpu_costumes = launcher.choice[CPU_COSTUMES];
    launcher.refreshGameState();
    if (launcher.updater_available && launcher.choice[CHECK_UPDATES] != 0) launcher.startUpdate(true);
    if (launcher.needs_rebuild) launcher.startUpdateBuild();
    launcher.row = launcher.built ? kPlayRow : kDiscRow;

    int result = -1;
    int held_dx = 0, held_dy = 0;
    Uint64 next_repeat = 0;
    while (result < 0) {
        const bool focused = (SDL_GetWindowFlags(window) & SDL_WINDOW_INPUT_FOCUS) != 0;
        SDL_Event event;
        while (result < 0 && SDL_PollEvent(&event)) {
            SDL_ConvertEventToRenderCoordinates(launcher.renderer, &event);
            switch (event.type) {
            case SDL_EVENT_QUIT:
                result = launcher.exitRequested();
                break;
            case SDL_EVENT_USER:
                if (event.user.code == 1) launcher.onOptionalDiscPicked(static_cast<char *>(event.user.data1));
                else launcher.discPicked(static_cast<char *>(event.user.data1));
                SDL_free(event.user.data1);
                break;
            case SDL_EVENT_DROP_FILE:
                launcher.handleDrop(event.drop.data);
                break;
            case SDL_EVENT_GAMEPAD_ADDED:
                SDL_OpenGamepad(event.gdevice.which);
                break;
            case SDL_EVENT_GAMEPAD_REMOVED:
                if (SDL_Gamepad *pad = SDL_GetGamepadFromID(event.gdevice.which)) SDL_CloseGamepad(pad);
                break;
            case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
                if (!focused) break;
                launcher.gamepad_mode = true;
                if (launcher.bindings_open) {
                    const Uint8 button = event.gbutton.button;
                    if (button == SDL_GAMEPAD_BUTTON_SOUTH) {
                        launcher.toggleBindingListen(launcher.binding_listening >= 0 ? launcher.binding_listening : launcher.binding_selected);
                    } else if (button == SDL_GAMEPAD_BUTTON_EAST || button == SDL_GAMEPAD_BUTTON_BACK) {
                        if (launcher.binding_listening >= 0) launcher.toggleBindingListen(launcher.binding_listening);
                        else launcher.closeBindings();
                    } else if (button == SDL_GAMEPAD_BUTTON_START) {
                        if (launcher.binding_listening >= 0) launcher.toggleBindingListen(launcher.binding_listening);
                        else launcher.saveBindingsAndClose();
                    } else if (button == SDL_GAMEPAD_BUTTON_WEST) {
                        if (launcher.binding_listening < 0) launcher.resetBindings();
                    }
                    break;
                }
                launcher.clearNotice();
                if (event.gbutton.button == SDL_GAMEPAD_BUTTON_SOUTH) result = launcher.accept();
                else if (event.gbutton.button == SDL_GAMEPAD_BUTTON_START) result = launcher.play();
                else if (event.gbutton.button == SDL_GAMEPAD_BUTTON_EAST || event.gbutton.button == SDL_GAMEPAD_BUTTON_BACK)
                    result = launcher.back(true);
                else if (event.gbutton.button == SDL_GAMEPAD_BUTTON_WEST) {
                    if (launcher.canCancelTask()) launcher.stopBuild();
                }
                else if (event.gbutton.button == SDL_GAMEPAD_BUTTON_LEFT_SHOULDER) launcher.switchPage(-1);
                else if (event.gbutton.button == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER) launcher.switchPage(1);
                break;
            case SDL_EVENT_KEY_DOWN: {
                launcher.gamepad_mode = false;
                if (launcher.bindings_open) {
                    // A held key must not bind itself or close the editor.
                    if (!event.key.repeat) launcher.handleBindingsKey(event.key.key, event.key.scancode, event.key.mod);
                    break;
                }
                launcher.clearNotice();
                const SDL_Keymod mods = event.key.mod;
                const bool no_mod = (mods & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI)) == 0;
                if (event.key.key == SDLK_F11 || (event.key.key == SDLK_RETURN && (mods & SDL_KMOD_ALT) != 0)) {
                    fullscreen = !fullscreen;
                    SDL_SetWindowFullscreen(window, fullscreen);
                    break;
                }
                if (event.key.key == SDLK_F5 || (event.key.key == SDLK_RETURN && (mods & SDL_KMOD_CTRL) != 0)) {
                    result = launcher.play();
                    break;
                }
                if (event.key.key == SDLK_C && (mods & SDL_KMOD_CTRL) != 0 && (mods & (SDL_KMOD_ALT | SDL_KMOD_GUI)) == 0) {
                    if (launcher.canCancelTask()) launcher.stopBuild();
                    break;
                }
                if (event.key.key == SDLK_TAB && no_mod) {
                    launcher.switchPage((mods & SDL_KMOD_SHIFT) != 0 ? -1 : 1);
                    break;
                }
                switch (event.key.key) {
                case SDLK_UP: launcher.move(0, -1); break;
                case SDLK_W: if (no_mod) launcher.move(0, -1); break;
                case SDLK_DOWN: launcher.move(0, 1); break;
                case SDLK_S: if (no_mod) launcher.move(0, 1); break;
                case SDLK_LEFT: launcher.move(-1, 0); break;
                case SDLK_A: if (no_mod) launcher.move(-1, 0); break;
                case SDLK_RIGHT: launcher.move(1, 0); break;
                case SDLK_D: if (no_mod) launcher.move(1, 0); break;
                case SDLK_Q: if (no_mod) launcher.switchPage(-1); break;
                case SDLK_PAGEUP: launcher.switchPage(-1); break;
                case SDLK_E: if (no_mod) launcher.switchPage(1); break;
                case SDLK_PAGEDOWN: launcher.switchPage(1); break;
                case SDLK_RETURN:
                case SDLK_SPACE: result = launcher.accept(); break;
                case SDLK_ESCAPE: if (!event.key.repeat) result = launcher.back(true); break;
                case SDLK_BACKSPACE: result = launcher.back(false); break;
                default: break;
                }
                break;
            }
            case SDL_EVENT_WINDOW_MOUSE_LEAVE:
                launcher.clearHover();
                break;
            case SDL_EVENT_MOUSE_MOTION:
                launcher.updateHover(event.motion.x, event.motion.y);
                break;
            case SDL_EVENT_MOUSE_WHEEL:
                if (!launcher.bindings_open && launcher.max_scroll_px > 0.5f)
                    launcher.scroll_px = std::clamp(launcher.scroll_px + (event.wheel.y > 0 ? -38.0f : 38.0f), 0.0f, launcher.max_scroll_px);
                break;
            case SDL_EVENT_MOUSE_BUTTON_DOWN:
                if (event.button.button != SDL_BUTTON_LEFT) break; // Right-click never closes the launcher.
                launcher.gamepad_mode = false;
                launcher.clearNotice();
                result = launcher.click(event.button.x, event.button.y);
                break;
            case SDL_EVENT_FINGER_DOWN:
                launcher.gamepad_mode = false;
                launcher.clearNotice();
                result = launcher.click(event.tfinger.x, event.tfinger.y);
                break;
            default:
                break;
            }
        }

        // D-pad and stick: only while the launcher window has focus so background gameplay never controls it.
        int dx = 0, dy = 0;
        if (focused) heldDirection(dx, dy);
        if (dx != 0) dy = 0;
        const Uint64 now = SDL_GetTicks();
        if (dx != held_dx || dy != held_dy) {
            held_dx = dx;
            held_dy = dy;
            next_repeat = now + 350;
            if (dx || dy) {
                launcher.gamepad_mode = true;
                if (!launcher.bindings_open) launcher.clearNotice();
                if (launcher.bindings_open) launcher.moveBindings(dx, dy);
                else launcher.move(dx, dy);
            }
        } else if ((dx || dy) && now >= next_repeat) {
            next_repeat = now + 120;
            launcher.gamepad_mode = true;
            if (launcher.bindings_open) launcher.moveBindings(dx, dy);
            else launcher.move(dx, dy);
        }
        launcher.pollUpdate();
        launcher.pollDetect();
        launcher.pollOptionalPlan();
        launcher.pollBuild();
        if (result < 0) launcher.draw();
    }

    // Settings hold after a plain exit too, so the game plays with them later.
    {
        settings.game = kGames[launcher.choice[GAME] & 1];
        settings.height = kHeights[launcher.choice[RESOLUTION]];
        settings.display_mode = kDisplayModes[launcher.choice[DISPLAY_MODE]];
        settings.msaa = kSamples[launcher.choice[MSAA]];
        settings.smaa = launcher.choice[SMAA] != 0;
        settings.sharpen = kSharpens[launcher.choice[SHARPEN]];
        settings.ao = launcher.choice[AO] != 0;
        settings.per_pixel_lighting = launcher.choice[LIGHTING] != 0;
        settings.tone_mapping = kToneMaps[launcher.choice[TONEMAP]];
        settings.ui_upscale = launcher.choice[UI_UPSCALE] != 0;
        settings.menu_categories = launcher.choice[MAIN_MENU] == 0;
        settings.screen = kScreens[launcher.choice[WIDESCREEN]];
        if (launcher.choice[WIDESCREEN] == 3) {
            const SDL_DisplayMode *mode = SDL_GetCurrentDisplayMode(SDL_GetPrimaryDisplay());
            settings.screen = mode != nullptr && mode->w * 9 > mode->h * 16 && mode->w < mode->h * 3
                ? std::to_string(mode->w) + ":" + std::to_string(mode->h) : "64:27";
        }
        settings.vrr = launcher.choice[VRR] != 0;
        settings.surround = launcher.choice[SURROUND] != 0;
        settings.hit_voices = launcher.choice[HIT_VOICES] != 0;
        if (settings.hit_voices) {
            settings.hit_voice_volume = launcher.choice[HIT_VOICES] == 1 ? "quiet"
                : launcher.choice[HIT_VOICES] == 3 ? "loud" : "normal";
        }
        settings.voice_chat = kVoiceChats[launcher.choice[VOICE_CHAT]];
        settings.text_chat = kTextChats[launcher.choice[TEXT_CHAT]];
        settings.fps = kFpsValues[launcher.choice[FPS]];
        settings.skip_intro = launcher.choice[SKIP_INTRO] != 0;
        settings.check_updates = launcher.choice[CHECK_UPDATES] != 0;
        settings.unlock_all = launcher.choice[UNLOCKS] == 0;
        settings.random_cpu_costumes = launcher.choice[CPU_COSTUMES] != 0;
        settings.cpu_doa1_costumes = launcher.choice[CPU_COSTUMES] != 2;
        settings.added_costumes = launcher.choice[ADDED_COSTUMES] != 0;
        settings.christie = launcher.choice[CHRISTIE] != 0;
        settings.free_camera = launcher.choice[FREE_CAMERA] != 0;
        settings.swimsuits = launcher.choice[SWIMSUITS] != 0;
        settings.start_favorite = launcher.choice[START_FAVORITE] != 0;
        settings.dedication = launcher.choice[DEDICATION] == 0;
        settings.classic_stage_select = launcher.choice[STAGE_SELECT] != 0;
        settings.texture_dump = kDumps[launcher.choice[TEXTURE_DUMP]];
        settings.keyboard_port = launcher.choice[KEYBOARD_PORT] & 3;
        settings.game_source = launcher.game_source;
        if (result != 0 && launcher.choice[WIDESCREEN] == loaded_screen) settings.screen = loaded.screen;
        const bool write_voice_chat = launcher.voice_chat_edited || launcher.choice[VOICE_CHAT] != loaded_voice_chat;
        const bool write_text_chat = launcher.text_chat_edited || launcher.choice[TEXT_CHAT] != loaded_text_chat;
        const bool write_cpu_costumes = launcher.cpu_costumes_edited || launcher.choice[CPU_COSTUMES] != loaded_cpu_costumes;
        if (!saveSettings(settings_path, settings, write_voice_chat, write_text_chat, write_cpu_costumes)) {
            std::fprintf(stderr, "launcher: cannot write %s\n", settings_path.c_str());
            if (result == 0) result = 1;
        }
    }
    closeAllGamepads();
    if (launcher.arrow_cursor != nullptr) SDL_DestroyCursor(launcher.arrow_cursor);
    if (launcher.hand_cursor != nullptr) SDL_DestroyCursor(launcher.hand_cursor);
    SDL_DestroyTexture(launcher.background);
    SDL_DestroyTexture(launcher.hero_shade);
    for (SDL_Texture *glyph : {launcher.cross, launcher.circle, launcher.l1, launcher.r1})
        if (glyph != nullptr) SDL_DestroyTexture(glyph);
    launcher.clearTextures();
    launcher.stopBuild();
    if (launcher.optional_plan != nullptr) {
        SDL_KillProcess(launcher.optional_plan, true);
        SDL_WaitProcess(launcher.optional_plan, true, nullptr);
        SDL_DestroyProcess(launcher.optional_plan);
    }
    if (launcher.update != nullptr) {
        SDL_KillProcess(launcher.update, true);
        SDL_WaitProcess(launcher.update, true, nullptr);
        SDL_DestroyProcess(launcher.update);
    }
    SDL_DestroyRenderer(launcher.renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return result;
}
