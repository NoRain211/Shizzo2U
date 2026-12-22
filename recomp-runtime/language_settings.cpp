/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "language_settings.h"
#include "settings_file.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <utility>

/* Options -> Language (frontend_options_language_update, 0x11c1e0) writes:
   - g_language (0x878393): menu text language, 0..5 (Japanese, English,
     French, German, Italian, Spanish)
   - g_subtitle_language (0x49b1fd): subtitle language, 0..5
   - *(g_profile_data + 0x6e): subtitles enabled, 0 or 1 (also saved in ups.dat)

   At boot (game_mode_init) and profile unload (frontend_menu_page_update case 9),
   profile_main_reset_settings (0x227d0) sets g_default_language (0x7cac58)
   from XGetLanguage() and calls language_reset_defaults (0x22770), which
   overwrites all three and g_language_non_jp (g_language != 0). Restoring the saved
   values right after sub_000227D0() keeps the player's choices across restarts
   and sign-outs without altering g_default_language, so pressing Default on the
   Language page still resets to the console default. Loading a profile later
   still applies that profile's own subtitles on/off byte from ups.dat. */
enum {
    PROFILE_MAIN_RESET_SETTINGS = 0x000227d0u,
    OPTIONS_LANGUAGE_UPDATE = 0x0011c1e0u,
    G_LANGUAGE = 0x00878393u,
    G_LANGUAGE_NON_JP = 0x0049b1fcu,
    G_SUBTITLE_LANGUAGE = 0x0049b1fdu,
    G_PROFILE_DATA = 0x0087cfa8u,
    PROFILE_SUBTITLES_OFFSET = 0x6eu,
    MAX_LANGUAGE = 5,
};

extern "C" {
void sub_000227D0(void); /* profile_main_reset_settings() */
void sub_0011C1E0(void); /* frontend_options_language_update() */
}

namespace {

struct LanguageState {
    int menu = -1;
    int subtitle = -1;
    int subtitles = -1;

    bool operator==(const LanguageState &other) const
    {
        return menu == other.menu && subtitle == other.subtitle && subtitles == other.subtitles;
    }
    bool operator!=(const LanguageState &other) const { return !(*this == other); }
};

std::filesystem::path settingsPath;
bool active;
LanguageState saved;

bool validLanguage(int value) { return value >= 0 && value <= MAX_LANGUAGE; }
bool validFlag(int value) { return value == 0 || value == 1; }

int parseRange(const RecompSettingsEntries &entries, const char *key, long min, long max)
{
    for (const auto &entry : entries) {
        if (entry.first != key || entry.second.empty()) continue;
        char *end = nullptr;
        const long value = std::strtol(entry.second.c_str(), &end, 10);
        if (end != nullptr && *end == '\0' && value >= min && value <= max) return static_cast<int>(value);
    }
    return -1;
}

LanguageState readGuest()
{
    const uint32_t profileData = *recomp_memory_u32(G_PROFILE_DATA);
    return {
        *recomp_memory(G_LANGUAGE, 1u),
        *recomp_memory(G_SUBTITLE_LANGUAGE, 1u),
        profileData != 0u ? static_cast<int>(*recomp_memory(profileData + PROFILE_SUBTITLES_OFFSET, 1u)) : -1,
    };
}

void applySaved()
{
    if (validLanguage(saved.menu)) {
        *recomp_memory(G_LANGUAGE, 1u) = static_cast<uint8_t>(saved.menu);
        *recomp_memory(G_LANGUAGE_NON_JP, 1u) = static_cast<uint8_t>(saved.menu != 0 ? 1u : 0u);
    }
    if (validLanguage(saved.subtitle)) {
        *recomp_memory(G_SUBTITLE_LANGUAGE, 1u) = static_cast<uint8_t>(saved.subtitle);
    }
    if (validFlag(saved.subtitles)) {
        const uint32_t profileData = *recomp_memory_u32(G_PROFILE_DATA);
        if (profileData != 0u) {
            *recomp_memory(profileData + PROFILE_SUBTITLES_OFFSET, 1u) = static_cast<uint8_t>(saved.subtitles);
        }
    }
}

void load()
{
    std::string content;
    RecompSettingsEntries entries;
    if (settingsPath.empty() || !recomp_settings_read(settingsPath, &content) ||
        !recomp_settings_parse(content, &entries)) return;
    saved.menu = parseRange(entries, "menu", 0, MAX_LANGUAGE);
    saved.subtitle = parseRange(entries, "subtitle", 0, MAX_LANGUAGE);
    saved.subtitles = parseRange(entries, "subtitles", 0, 1);
}

bool save()
{
    if (settingsPath.empty()) return false;
    std::error_code error;
    std::filesystem::create_directories(settingsPath.parent_path(), error);
    const std::pair<const char *, int> fields[] = {
        {"menu", saved.menu},
        {"subtitle", saved.subtitle},
        {"subtitles", saved.subtitles},
    };
    std::string out = "{";
    for (const auto &[key, value] : fields) {
        if (value < 0) continue;
        if (out.size() > 1u) out += ',';
        out += '"';
        out += key;
        out += "\":";
        out += std::to_string(value);
    }
    if (out.size() == 1u) return false;
    out += '}';
    return recomp_settings_write(settingsPath, out);
}

void profile_main_reset_settings()
{
    sub_000227D0();
    applySaved();
}

void frontend_options_language_update()
{
    const LanguageState before = readGuest();
    sub_0011C1E0();
    const LanguageState after = readGuest();
    if (after == before) return;
    if (validLanguage(after.menu)) saved.menu = after.menu;
    if (validLanguage(after.subtitle)) saved.subtitle = after.subtitle;
    if (validFlag(after.subtitles)) saved.subtitles = after.subtitles;
    if (!settingsPath.empty() && !save()) {
        std::fprintf(stderr, "recomp language settings: could not save language choices\n");
    }
}

} // namespace

void recomp_language_settings_install(const char *disc_root, bool disabled)
{
    settingsPath = disc_root != nullptr && *disc_root != '\0'
        ? std::filesystem::u8path(disc_root) / ".recomp-storage" / "language.json"
        : std::filesystem::path();
    active = !disabled;
    saved = {};
    if (active) load();
}

RecompFunction recomp_language_settings_lookup_manual(uint32_t guest_address)
{
    if (!active) return nullptr;
    switch (guest_address) {
    case PROFILE_MAIN_RESET_SETTINGS: return profile_main_reset_settings;
    case OPTIONS_LANGUAGE_UPDATE: return frontend_options_language_update;
    default: return nullptr;
    }
}
