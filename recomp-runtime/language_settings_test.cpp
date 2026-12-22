/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "language_settings.h"
#include "settings_file.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>

RecompRuntime recomp_runtime;
uint8_t *recomp_fast_ram;

namespace {

enum {
    PROFILE_MAIN_RESET_SETTINGS = 0x000227d0u,
    OPTIONS_LANGUAGE_UPDATE = 0x0011c1e0u,
    G_LANGUAGE = 0x00878393u,
    G_LANGUAGE_NON_JP = 0x0049b1fcu,
    G_SUBTITLE_LANGUAGE = 0x0049b1fdu,
    G_DEFAULT_LANGUAGE = 0x007cac58u,
    G_PROFILE_DATA = 0x0087cfa8u,
    PROFILE_BASE = 0x007feae0u,
    PROFILE_SIZE = 0x100u,
    PROFILE_SUBTITLES_OFFSET = 0x6eu,
};

uint8_t guestLanguage, guestLanguageNonJp, guestSubtitleLanguage, guestDefaultLanguage;
uint32_t guestProfileData;
uint8_t guestProfile[PROFILE_SIZE];

bool updateShouldChange, updateShouldResetDefault;
uint8_t nextMenu, nextSubtitle, nextSubtitles;
int failures;

void check(bool condition, const char *what)
{
    if (condition) return;
    std::fprintf(stderr, "FAIL language settings: %s\n", what);
    ++failures;
}

void resetGuestMemory()
{
    guestLanguage = guestLanguageNonJp = guestSubtitleLanguage = guestDefaultLanguage = 1u;
    guestProfileData = PROFILE_BASE;
    std::memset(guestProfile, 0, sizeof guestProfile);
    guestProfile[PROFILE_SUBTITLES_OFFSET] = 1u;
    updateShouldChange = updateShouldResetDefault = false;
}

std::filesystem::path storageFile(const std::filesystem::path &root)
{
    return root / ".recomp-storage" / "language.json";
}

void writeLanguageFile(const std::filesystem::path &root, const std::string &content)
{
    const auto file = storageFile(root);
    std::filesystem::create_directories(file.parent_path());
    recomp_settings_write(file, content);
}

void reboot(const std::filesystem::path &root)
{
    resetGuestMemory();
    recomp_language_settings_install(root.u8string().c_str(), false);
    recomp_language_settings_lookup_manual(PROFILE_MAIN_RESET_SETTINGS)();
}

void runLanguageUpdate()
{
    recomp_language_settings_lookup_manual(OPTIONS_LANGUAGE_UPDATE)();
    updateShouldChange = updateShouldResetDefault = false;
}

} // namespace

uint8_t *recomp_memory(uint32_t address, size_t width)
{
    if (address == G_LANGUAGE && width == 1u) return &guestLanguage;
    if (address == G_LANGUAGE_NON_JP && width == 1u) return &guestLanguageNonJp;
    if (address == G_SUBTITLE_LANGUAGE && width == 1u) return &guestSubtitleLanguage;
    if (address == G_DEFAULT_LANGUAGE && width == 1u) return &guestDefaultLanguage;
    if (address == G_PROFILE_DATA && width == 4u) return reinterpret_cast<uint8_t *>(&guestProfileData);
    if (address >= PROFILE_BASE && address + width <= PROFILE_BASE + sizeof guestProfile)
        return &guestProfile[address - PROFILE_BASE];
    std::abort();
}

uint32_t *recomp_memory_u32_checked(uint32_t address)
{
    return reinterpret_cast<uint32_t *>(recomp_memory(address, 4u));
}

extern "C" {
void sub_000227D0(void)
{
    guestDefaultLanguage = 1u;
    guestProfileData = PROFILE_BASE;
    guestLanguageNonJp = 1u;
    guestLanguage = guestSubtitleLanguage = guestDefaultLanguage;
    guestProfile[PROFILE_SUBTITLES_OFFSET] = 1u;
}

void sub_0011C1E0(void)
{
    if (updateShouldResetDefault) {
        guestLanguageNonJp = guestDefaultLanguage != 0u ? 1u : 0u;
        guestLanguage = guestSubtitleLanguage = guestDefaultLanguage;
        if (guestProfileData != 0u) guestProfile[PROFILE_SUBTITLES_OFFSET] = 1u;
    } else if (updateShouldChange) {
        guestLanguage = nextMenu;
        guestSubtitleLanguage = nextSubtitle;
        if (guestProfileData != 0u) guestProfile[PROFILE_SUBTITLES_OFFSET] = nextSubtitles;
    }
}
}

namespace {

void test_uninstalled_and_disabled()
{
    const auto root = std::filesystem::temp_directory_path() / "doa2u-lang-disabled-test";
    std::filesystem::remove_all(root);
    writeLanguageFile(root, "{\"menu\":0,\"subtitle\":0,\"subtitles\":0}");
    check(recomp_language_settings_lookup_manual(PROFILE_MAIN_RESET_SETTINGS) == nullptr,
        "uninstalled returns null");
    recomp_language_settings_install(root.u8string().c_str(), true);
    check(recomp_language_settings_lookup_manual(PROFILE_MAIN_RESET_SETTINGS) == nullptr,
        "disabled returns null for reset");
    check(recomp_language_settings_lookup_manual(OPTIONS_LANGUAGE_UPDATE) == nullptr,
        "disabled returns null for update");
    std::filesystem::remove_all(root);
}

void test_missing_file_keeps_defaults_and_skips_write()
{
    const auto root = std::filesystem::temp_directory_path() / "doa2u-lang-empty-test";
    std::filesystem::remove_all(root);
    reboot(root);
    check(recomp_language_settings_lookup_manual(0x000227d1u) == nullptr, "unhooked address returns null");
    check(guestLanguage == 1u && guestSubtitleLanguage == 1u && guestProfile[PROFILE_SUBTITLES_OFFSET] == 1u,
        "missing file keeps console defaults");

    runLanguageUpdate();
    check(!std::filesystem::exists(storageFile(root)), "no change does not create file");
    std::filesystem::remove_all(root);
}

void test_persists_choices_and_default_across_restart()
{
    const auto root = std::filesystem::temp_directory_path() / "doa2u-lang-persist-test";
    std::filesystem::remove_all(root);
    reboot(root);

    /* Switch Menus and Subtitles to Japanese (0, 0, on). */
    updateShouldChange = true;
    nextMenu = 0u;
    nextSubtitle = 0u;
    nextSubtitles = 1u;
    runLanguageUpdate();
    check(std::filesystem::is_regular_file(storageFile(root)), "writes .recomp-storage/language.json");

    reboot(root);
    check(guestLanguage == 0u && guestLanguageNonJp == 0u && guestSubtitleLanguage == 0u &&
              guestProfile[PROFILE_SUBTITLES_OFFSET] == 1u && guestDefaultLanguage == 1u,
        "Japanese menus and subtitles restored while console default stays English");

    /* Switch Subtitles to Off while keeping Japanese menus. */
    updateShouldChange = true;
    nextMenu = 0u;
    nextSubtitle = 0u;
    nextSubtitles = 0u;
    runLanguageUpdate();

    reboot(root);
    check(guestLanguage == 0u && guestSubtitleLanguage == 0u && guestProfile[PROFILE_SUBTITLES_OFFSET] == 0u,
        "subtitles off restored across restart");

    /* Pressing Default resets to English and persists it. */
    updateShouldResetDefault = true;
    runLanguageUpdate();

    reboot(root);
    check(guestLanguage == 1u && guestLanguageNonJp == 1u && guestSubtitleLanguage == 1u &&
              guestProfile[PROFILE_SUBTITLES_OFFSET] == 1u,
        "Default resets and persists English");

    std::filesystem::remove_all(root);
}

void test_validation_and_null_guards()
{
    const auto root = std::filesystem::temp_directory_path() / "doa2u-lang-valid-test";
    std::filesystem::remove_all(root);

    writeLanguageFile(root, "{\"menu\":5,\"subtitle\":3,\"subtitles\":1}");
    reboot(root);
    check(guestLanguage == 5u && guestLanguageNonJp == 1u && guestSubtitleLanguage == 3u,
        "all 0..5 language indices are accepted");

    /* Out-of-range, 64-bit-wrapping and corrupt inputs fall back to defaults. */
    const char *invalidPayloads[] = {
        "{\"menu\":6,\"subtitle\":-1,\"subtitles\":2}",
        "{\"menu\":4294967296,\"subtitle\":4294967297,\"subtitles\":4294967296}",
        "not json",
    };
    for (const char *payload : invalidPayloads) {
        writeLanguageFile(root, payload);
        reboot(root);
        check(guestLanguage == 1u && guestSubtitleLanguage == 1u && guestProfile[PROFILE_SUBTITLES_OFFSET] == 1u,
            "invalid payload ignored");
    }

    /* Null profile pointer still persists menu/subtitle language safely. */
    std::filesystem::remove_all(root);
    reboot(root);
    guestProfileData = 0u;
    updateShouldChange = true;
    nextMenu = 0u;
    nextSubtitle = 0u;
    runLanguageUpdate();
    check(std::filesystem::is_regular_file(storageFile(root)), "saves safely with null profile pointer");

    /* Null disc root stays safe and performs no disk I/O. */
    resetGuestMemory();
    recomp_language_settings_install(nullptr, false);
    recomp_language_settings_lookup_manual(PROFILE_MAIN_RESET_SETTINGS)();
    updateShouldChange = true;
    nextMenu = 0u;
    nextSubtitle = 0u;
    nextSubtitles = 1u;
    runLanguageUpdate();
    check(guestLanguage == 0u, "null disc root updates in memory safely");

    std::filesystem::remove_all(root);
}

} // namespace

int main()
{
    test_uninstalled_and_disabled();
    test_missing_file_keeps_defaults_and_skips_write();
    test_persists_choices_and_default_across_restart();
    test_validation_and_null_guards();
    return failures == 0 ? 0 : 1;
}
