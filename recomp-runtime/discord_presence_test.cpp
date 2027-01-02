/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The IPC frames, against a synthetic client on a private pipe: the real
   discord-ipc-N names could reach a running Discord. */
#include "discord_presence.cpp"

static int failures;

static void expect(bool ok, const char *what)
{
    if (ok) return;
    std::fprintf(stderr, "discord_presence_test: %s\n", what);
    ++failures;
}

static bool openPair(Pipe pair[2])
{
#ifdef _WIN32
    char path[64];
    std::snprintf(path, sizeof path, "\\\\.\\pipe\\recomp-presence-test-%lu", processId());
    pair[1] = CreateNamedPipeA(path, PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE, 1, 4096, 4096, 0, nullptr);
    if (pair[1] == NO_PIPE) return false;
    pair[0] = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    return pair[0] != NO_PIPE;
#else
    return socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0;
#endif
}

static bool receive(Pipe pipe, std::uint32_t opcode, const std::string &body)
{
    const Clock::time_point deadline = Clock::now() + REPLY_TIMEOUT;
    std::uint32_t header[2] = {};
    if (!transfer(pipe, reinterpret_cast<char *>(header), sizeof header, false, deadline) ||
        header[0] != opcode || header[1] != body.size())
        return false;
    std::string got(header[1], '\0');
    return transfer(pipe, &got[0], got.size(), false, deadline) && got == body;
}

int main()
{
    Pipe pair[2];
    if (!openPair(pair)) {
        std::fprintf(stderr, "discord_presence_test: no pipe\n");
        return 1;
    }
    expect(readFrames(pair[0], false), "an idle connection is open");

    expect(sendFrame(pair[1], OP_PING, "beat") && sendFrame(pair[1], OP_FRAME, "{}"), "client sends");
    expect(exchange(pair[0], OP_FRAME, "activity"), "a ping before the reply is not a refusal");
    expect(receive(pair[1], OP_FRAME, "activity"), "the activity arrives");
    expect(receive(pair[1], OP_PONG, "beat"), "the ping is answered with its payload");

    expect(sendFrame(pair[1], OP_PING, "idle") && readFrames(pair[0], false) &&
        receive(pair[1], OP_PONG, "idle"), "a ping between updates is answered");

    expect(sendFrame(pair[1], OP_PING, "") && sendFrame(pair[1], OP_FRAME, "{}") &&
        !readFrames(pair[0], true, std::chrono::seconds(0)), "waiting data does not extend the deadline");
    expect(readFrames(pair[0], false), "the late frames are drained");
    while (readable(pair[1], Clock::now())) receive(pair[1], OP_PONG, "");

    const Clock::time_point start = Clock::now();
    expect(!exchange(pair[0], OP_FRAME, "{}"), "a silent client fails the exchange");
    expect(Clock::now() - start < REPLY_TIMEOUT * 5, "a silent client does not block");

    expect(sendFrame(pair[1], 2u, "") && !readFrames(pair[0], true), "a close frame is a refusal");

    closePipe(pair[1]);
    expect(!readFrames(pair[0], false), "a closed client is noticed with nothing to send");
    closePipe(pair[0]);
    return failures != 0;
}
