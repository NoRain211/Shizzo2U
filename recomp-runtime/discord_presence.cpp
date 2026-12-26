/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Discord Rich Presence over the client's local IPC pipe: a frame is two
   little-endian u32s (opcode, length) and that much JSON. */
#include "discord_presence.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <mutex>
#include <string>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace {

/* The application's ID at discord.com/developers; its name is what Discord
   shows as being played. Public, not a secret. Empty turns presence off. */
constexpr char APPLICATION_ID[] = "1586235415872934037";

#ifdef _WIN32
using Pipe = HANDLE;
const Pipe NO_PIPE = INVALID_HANDLE_VALUE;

Pipe openPipe()
{
    for (int i = 0; i < 10; ++i) {
        char path[32];
        std::snprintf(path, sizeof path, "\\\\.\\pipe\\discord-ipc-%d", i);
        const Pipe pipe = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (pipe != NO_PIPE) return pipe;
    }
    return NO_PIPE;
}

void closePipe(Pipe pipe) { CloseHandle(pipe); }
unsigned long processId() { return GetCurrentProcessId(); }

bool transfer(Pipe pipe, char *data, std::size_t size, bool write)
{
    while (size != 0u) {
        DWORD done = 0;
        const BOOL ok = write ? WriteFile(pipe, data, (DWORD)size, &done, nullptr)
                              : ReadFile(pipe, data, (DWORD)size, &done, nullptr);
        if (!ok || done == 0u) return false;
        data += done;
        size -= done;
    }
    return true;
}
#else
using Pipe = int;
const Pipe NO_PIPE = -1;

Pipe openPipe()
{
    const char *base = std::getenv("XDG_RUNTIME_DIR");
    if (base == nullptr) base = std::getenv("TMPDIR");
    if (base == nullptr) base = "/tmp";
    /* The Flatpak client keeps its socket a level down. */
    for (const char *sub : {"", "/app/com.discordapp.Discord"}) {
        for (int i = 0; i < 10; ++i) {
            sockaddr_un address{};
            address.sun_family = AF_UNIX;
            std::snprintf(address.sun_path, sizeof address.sun_path, "%s%s/discord-ipc-%d", base, sub, i);
            const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
            if (fd < 0) return NO_PIPE;
            if (connect(fd, (const sockaddr *)&address, sizeof address) == 0) {
#ifdef SO_NOSIGPIPE
                const int on = 1;
                setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
#endif
                return fd;
            }
            close(fd);
        }
    }
    return NO_PIPE;
}

void closePipe(Pipe pipe) { close(pipe); }
unsigned long processId() { return (unsigned long)getpid(); }

bool transfer(Pipe pipe, char *data, std::size_t size, bool write)
{
#ifdef MSG_NOSIGNAL
    constexpr int flags = MSG_NOSIGNAL; /* a closed client must not SIGPIPE the game */
#else
    constexpr int flags = 0;
#endif
    while (size != 0u) {
        const ssize_t done = write ? send(pipe, data, size, flags) : recv(pipe, data, size, 0);
        if (done <= 0) return false;
        data += done;
        size -= (std::size_t)done;
    }
    return true;
}
#endif

/* Sends one frame and reads the reply; false when the client is gone or
   refuses (opcode 2 closes, as for an unknown application). */
bool exchange(Pipe pipe, std::uint32_t opcode, std::string json)
{
    std::uint32_t header[2] = {opcode, (std::uint32_t)json.size()};
    std::string frame(reinterpret_cast<const char *>(header), sizeof header);
    frame += json;
    if (!transfer(pipe, &frame[0], frame.size(), true)) return false;
    if (!transfer(pipe, reinterpret_cast<char *>(header), sizeof header, false)) return false;
    if (header[0] != 1u || header[1] > 65536u) return false;
    std::string reply(header[1], '\0');
    return transfer(pipe, &reply[0], reply.size(), false);
}

struct Latest {
    std::mutex mutex;
    std::string details, state;
};

void run(Latest *latest)
{
    const long long started = (long long)std::time(nullptr);
    Pipe pipe = NO_PIPE;
    std::string sent;
    for (;;) {
        std::string details, state;
        {
            std::lock_guard<std::mutex> lock(latest->mutex);
            details = latest->details;
            state = latest->state;
        }
        if (pipe == NO_PIPE) {
            pipe = openPipe();
            sent.clear();
            if (pipe != NO_PIPE &&
                !exchange(pipe, 0u, std::string("{\"v\":1,\"client_id\":\"") + APPLICATION_ID + "\"}")) {
                closePipe(pipe);
                pipe = NO_PIPE;
            }
        }
        std::string activity = "{\"details\":\"" + details + "\"";
        if (!state.empty()) activity += ",\"state\":\"" + state + "\"";
        activity += ",\"timestamps\":{\"start\":" + std::to_string(started) + "}}";
        if (pipe != NO_PIPE && activity != sent) {
            if (exchange(pipe, 1u, "{\"cmd\":\"SET_ACTIVITY\",\"nonce\":\"1\",\"args\":{\"pid\":" +
                    std::to_string(processId()) + ",\"activity\":" + activity + "}}")) {
                sent = activity;
            } else {
                closePipe(pipe);
                pipe = NO_PIPE;
            }
        }
        /* Discord allows 5 updates in 20 s; also the retry pace without it. */
        std::this_thread::sleep_for(std::chrono::seconds(5));
    }
}

} // namespace

void recomp_discord_presence_set(const char *details, const char *state)
{
    /* Never freed: the detached thread reads it until the process ends, which
       also closes the pipe and clears the activity. */
    static Latest *latest = [] {
        const char *on = std::getenv("RECOMP_DISCORD");
        if (APPLICATION_ID[0] == '\0' || (on != nullptr && std::strcmp(on, "0") == 0))
            return static_cast<Latest *>(nullptr);
        Latest *created = new Latest;
        std::thread(run, created).detach();
        return created;
    }();
    if (latest == nullptr) return;
    std::lock_guard<std::mutex> lock(latest->mutex);
    latest->details = details;
    latest->state = state;
}
