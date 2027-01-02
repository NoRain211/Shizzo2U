/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The Live client's start-up, which reads the netplay profile's name for the
   gamertag. That lives behind a C++ header, so this file is C++ and
   live_client.c stays plain C, which its test links without the runner. */
#include "live_client.h"

#include "host_notice.h"
#include "host_time.h"
#include "input_keyboard_win32.h"
#include "live_chat.h"
#include "live_mute.h"
#include "live_transport.h"
#include "live_tv.h"
#include "live_voice.h"
#include "live_xapi.h"
#include "netplay.h"
#include "netplay_profile.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>

/* The built-in matchmaker's host:port, XORed with 0x5a so it is not plain
   text in the source or the binary.
   shortcut: this only keeps the name out of a casual search; DNS lookups
   still show it. */
static std::string recomp_live_default_matchmaker()
{
    static const unsigned char coded[] = {0x37, 0x37, 0x74, 0x34, 0x3f, 0x3c, 0x3c, 0x39, 0x35, 0x28, 0x3e,
        0x74, 0x39, 0x35, 0x37, 0x60, 0x6e, 0x6d, 0x6d, 0x6a, 0x6a};
    std::string server;
    for (const unsigned char c : coded) server.push_back(static_cast<char>(c ^ 0x5au));
    return server;
}

namespace {

bool parsePort(const char *digits, std::uint16_t &port)
{
    if (!std::isdigit(static_cast<unsigned char>(*digits))) return false;
    char *end = nullptr;
    const unsigned long number = std::strtoul(digits, &end, 10);
    while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n') ++end;
    if (end == digits || *end != '\0' || number == 0u || number > 65535u) return false;
    port = static_cast<std::uint16_t>(number);
    return true;
}

/* RECOMP_LIVE_SERVER and the built-in server: "host:port", "[IPv6]:port",
   or with no port (port 0) "host", "[IPv6]" or a bare IPv6 address, whose
   colons leave no room for one. */
bool splitServer(const std::string &text, std::string &host, std::uint16_t &port)
{
    port = 0u;
    if (!text.empty() && text[0] == '[') {
        const std::size_t close = text.find(']');
        if (close == std::string::npos || close == 1u) return false;
        host = text.substr(1u, close - 1u);
        return close + 1u == text.size() || (text[close + 1u] == ':' && parsePort(text.c_str() + close + 2u, port));
    }
    const std::size_t colon = text.find(':');
    if (colon == std::string::npos) {
        host = text;
        return !host.empty();
    }
    if (text.find(':', colon + 1u) != std::string::npos) {
        for (const unsigned char c : text)
            if (!std::isxdigit(c) && c != ':' && c != '.') return false;
        host = text;
        return true;
    }
    if (colon == 0u) return false;
    host = text.substr(0u, colon);
    return parsePort(text.c_str() + colon + 1u, port);
}

/* The gamertag this player asks for: the profile's name in plain letters, cut
   to 15 bytes and refused when it fails the name check (netplay_names.c). The
   game itself sends the name, symbols and all, to the players it meets. */
std::string ownGamertag(const std::filesystem::path &storage)
{
    const std::string name = recomp_netplay_own_profile_name(storage / "partition1");
    char plain[RECOMP_LIVE_GAMERTAG_BYTES];
    recomp_netplay_plain_name(name.c_str(), plain, sizeof plain);
    // Checked as shown: dropping characters can join a banned word.
    return plain[0] == '\0' || recomp_netplay_name_banned(plain) ? "PLAYER" : plain;
}

std::filesystem::path liveStorage;

bool readGamertag(char gamertag[RECOMP_LIVE_GAMERTAG_BYTES])
{
    try {
        std::snprintf(gamertag, RECOMP_LIVE_GAMERTAG_BYTES, "%s", ownGamertag(liveStorage).c_str());
        return true;
    } catch (...) {
        return false;
    }
}

} // namespace

static const RecompLiveBackend *startClient(const char *storage, const char *digest)
{
    if (storage == nullptr || storage[0] == '\0') return nullptr;
    const std::filesystem::path folder(storage);
    // Live is on by default, so the first run creates its storage before the first save does.
    std::error_code error;
    std::filesystem::create_directories(folder, error);
    RecompLiveIdentity identity;
    if (!recomp_live_identity_load(storage, &identity)) {
        std::fprintf(stderr, "recomp live: no identity in %s\n", storage);
        return nullptr;
    }
    const std::string builtin = recomp_live_default_matchmaker();
    std::string builtinHost;
    std::uint16_t fallback = 0u;
    if (!splitServer(builtin, builtinHost, fallback) || fallback == 0u) {
        std::fprintf(stderr, "recomp live: the built-in matchmaker is not host:port\n");
        return nullptr;
    }
    std::string server = builtin;
    if (const char *override = std::getenv("RECOMP_LIVE_SERVER"); override != nullptr && override[0] != '\0')
        server = override;
    std::string host;
    std::uint16_t port = 0u;
    if (!splitServer(server, host, port)) {
        std::fprintf(stderr, "recomp live: invalid matchmaker address %s\n", server.c_str());
        return nullptr;
    }
    if (port == 0u) port = fallback; /* RECOMP_LIVE_SERVER=host takes the built-in server's port */
    if (!recomp_live_transport_open(host.c_str(), port)) {
        std::fprintf(stderr, "recomp live: the matchmaker name is too long\n");
        return nullptr;
    }
    const std::string gamertag = ownGamertag(folder);
    const std::string shown = host.find(':') != std::string::npos ? "[" + host + "]" : host;
    const std::string named = shown + ":" + std::to_string(port);
    const RecompLiveBackend *backend = recomp_live_client_attach(&identity, gamertag.c_str(), digest, named.c_str());
    if (backend == nullptr) recomp_live_transport_close();
    return backend;
}

static void onLiveChatMessage(const uint8_t kid[8], uint64_t xuid, const char *gamertag, const char *text)
{
    recomp_live_chat_receive(kid, xuid, gamertag, text, recomp_host_monotonic_ms_u64());
}

static bool findSessionPlayer(const char *name, uint64_t *xuid)
{
    uint64_t xuids[RECOMP_LIVE_SESSION_PLAYERS];
    char gamertags[RECOMP_LIVE_SESSION_PLAYERS][RECOMP_LIVE_SESSION_TAG_BYTES];
    const unsigned count = recomp_live_session_players(xuids, gamertags);
    for (unsigned i = 0u; i < count; ++i) {
        if (!recomp_live_mute_same_name(gamertags[i], name)) continue;
        *xuid = xuids[i];
        return true;
    }
    return false;
}

static void onLiveNotice(uint8_t code, const char *version)
{
    const uint64_t now = recomp_host_monotonic_ms_u64();
    if (code == RECOMP_LIVE_NOTICE_BUILD_MISMATCH)
        recomp_host_notice_show("The other player has a different game version or mods, so you can't play together. "
            "Update both games from the Launcher.", now);
    else if (code == RECOMP_LIVE_NOTICE_LATEST_VERSION)
        recomp_host_notice_update(version, now);
}

/* std::string and std::filesystem can throw; that must not unwind into C callers. */
const RecompLiveBackend *recomp_live_client_start(const char *storage, const char *digest)
{
    try {
        const RecompLiveBackend *backend = startClient(storage, digest);
        if (backend != nullptr) {
            liveStorage = storage;
            recomp_live_client_set_name_reader(readGamertag);
            recomp_live_mute_load(storage);
            recomp_live_transport_set_voice_filter(recomp_live_voice_muted_from);
            recomp_live_chat_reset();
            recomp_live_chat_set_sender(recomp_live_client_send_chat);
            recomp_live_chat_set_roster(findSessionPlayer);
            recomp_live_client_set_chat_handler(onLiveChatMessage);
            recomp_live_client_set_notice_handler(onLiveNotice);
        }
        return backend;
    } catch (...) {
        std::fprintf(stderr, "recomp live: start-up failed\n");
        return nullptr;
    }
}

void recomp_live_client_stop(void)
{
    recomp_live_transport_set_voice_filter(nullptr);
    recomp_live_client_set_chat_handler(nullptr);
    recomp_live_client_set_notice_handler(nullptr);
    recomp_live_client_set_name_reader(nullptr);
    recomp_live_chat_reset();
    recomp_live_client_detach();
    recomp_live_transport_close();
}

void recomp_live_chat_frame(void)
{
    uint8_t kid[8];
    const bool watching_tv = recomp_live_tv_chat_kid(kid);
    const bool in_session = watching_tv ||
        (recomp_live_tv_mode() == RECOMP_LIVE_TV_IDLE && recomp_live_client_session_kid(kid));
    recomp_live_chat_set_session(in_session ? kid : nullptr, watching_tv);
    /* 'T' = 0x54 opens chat, VK_F8 = 0x77 toggles visibility. */
    recomp_live_chat_tick(recomp_host_monotonic_ms_u64(),
        recomp_input_keyboard_poll_key('T'), recomp_input_keyboard_poll_key(0x77u));
}
