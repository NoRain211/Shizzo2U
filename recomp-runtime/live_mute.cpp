/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "live_mute.h"

#include "settings_file.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <sstream>
#include <string>
#include <vector>

namespace {

struct Player {
    uint64_t xuid;
    std::string name;
};

std::vector<Player> players;
std::filesystem::path file; // empty: the list is not saved

} // namespace

void recomp_live_mute_load(const char *storage)
{
    players.clear();
    file.clear();
    if (storage == nullptr) return;
    const std::filesystem::path path = std::filesystem::path(storage) / "muted-players.txt";
    std::string text;
    std::error_code error;
    if (!recomp_settings_read(path, &text) && (std::filesystem::exists(path, error) || error)) {
        std::fprintf(stderr, "recomp live: muted-players.txt cannot be read; mutes last until the game closes\n");
        return;
    }
    file = path;
    std::istringstream lines(text);
    for (std::string line; std::getline(lines, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.size() < 18u || line[16] != ' ' ||
            !std::all_of(line.begin(), line.begin() + 16, [](unsigned char c) { return std::isxdigit(c) != 0; }))
            continue;
        const uint64_t xuid = std::strtoull(line.substr(0u, 16u).c_str(), nullptr, 16);
        if (xuid != 0u && !recomp_live_mute_has(xuid)) players.push_back({xuid, line.substr(17u)});
    }
}

bool recomp_live_mute_has(uint64_t xuid)
{
    return std::any_of(players.begin(), players.end(), [xuid](const Player &player) { return player.xuid == xuid; });
}

bool recomp_live_mute_find(const char *name, uint64_t *xuid)
{
    for (const Player &player : players) {
        if (!recomp_live_mute_same_name(player.name.c_str(), name)) continue;
        *xuid = player.xuid;
        return true;
    }
    return false;
}

bool recomp_live_mute_set(uint64_t xuid, const char *name, bool muted)
{
    players.erase(std::remove_if(players.begin(), players.end(),
        [xuid](const Player &player) { return player.xuid == xuid; }), players.end());
    if (muted && xuid != 0u) players.push_back({xuid, name});
    if (file.empty()) return false;
    std::string text;
    for (const Player &player : players) {
        char id[18];
        std::snprintf(id, sizeof id, "%016llx ", static_cast<unsigned long long>(player.xuid));
        text += id + player.name + "\n";
    }
    return recomp_settings_write(file, text);
}

void recomp_live_mute_names(char *out, size_t size)
{
    std::string text;
    for (const Player &player : players) text += (text.empty() ? "" : ", ") + player.name;
    std::snprintf(out, size, "%s", text.c_str());
}

bool recomp_live_mute_same_name(const char *a, const char *b)
{
    while (*a != '\0' && std::tolower(static_cast<unsigned char>(*a)) == std::tolower(static_cast<unsigned char>(*b))) {
        ++a;
        ++b;
    }
    return *a == *b;
}
