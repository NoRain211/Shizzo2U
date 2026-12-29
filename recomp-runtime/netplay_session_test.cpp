/* SPDX-License-Identifier: GPL-3.0-or-later */
/* netplay_session.cpp's Live rollback session, driven frame by frame through
   the frame-boundary hook the runner installs. The real session, rollback.c,
   netplay.c (packets and desync checks), live_fight_rules.c, synctest.c (the
   save ring and the fight hash) and guest_snapshot.c run over a 64 MB fake
   guest RAM. The runner, guest, presenter and transport boundaries are
   stubbed below; the transport's rollback route is an in-memory queue, so a
   test injects the other player's packets and reads this side's with no
   socket. The session reads its time from the host's clock, which here
   is clockNow: only the waits below and advance() move it, so no check
   depends on how busy the PC is. */
#include "netplay.h"

extern "C" {
#include "netplay_wire.h" /* the route type; it carries winsock, so first */
}

#include "d3d8_adapter.h"
#include "d3d_vblank.h"
#include "dsound_buffer_adapter.h"
#include "fiber_adapter.h"
#include "game_state.h"
#include "input_host_win32.h"
#include "netplay_session.h"
#include "netplay_stats.h"
#include "overlay_hud.h"
#include "rollback.h"
#include "synctest.h"
#include "xapi_time_adapter.h"
#include "xbox_memory_layout.h"
extern "C" {
#include "kernel_abi.h"
#include "hit_voice.h"
#include "live_client.h"
#include "live_fight.h"
#include "live_fight_rules.h"
#include "live_session.h"
#include "live_transport.h"
#include "live_xapi.h"
#include "stop_report.h"
}

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#else
#include <unistd.h>
#endif

#include <algorithm>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

static int failures;

#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            std::fprintf(stderr, "netplay_session_test: %s:%d: %s\n", __FILE__, __LINE__, #condition); \
            ++failures; \
        } \
    } while (0)

/* --- fake guest and runner boundaries ----------------------------------- */

static std::uint8_t *ram;
RecompRuntime recomp_runtime;
static bool shadowMap, drewStencil;
extern "C" bool recomp_d3d_presenter_shadow_active() { return shadowMap; }
extern "C" void sub_000632E0()
{
    drewStencil = true;
    ram[0x00854de0u] = 0;
    recomp_runtime.registers.esp += 4u;
}

static std::size_t ramSize = RECOMP_XBOX_RAM_SIZE;

// The guest's own state the fake frames fold the other player's pads into (inside the kept hash range).
constexpr std::uint32_t accAddress = 0x00876000u;
constexpr std::uint32_t modeAddress = 0x008a56d0u; // game mode 5 is a fight

struct Stop {
    std::string id;
};
struct Hang {};

static unsigned stops;
// The session's clock. It starts past zero because the session reads a zero time as unset.
static std::chrono::steady_clock::time_point clockNow{std::chrono::hours(1)};
static void advance(std::chrono::steady_clock::duration by) { clockNow += by; }
static std::chrono::steady_clock::time_point frameStarted;

// Thrown from C++ helpers: MSVC warns about a throw inside an extern "C" body.
[[noreturn]] static void raiseStop(const char *text)
{
    ++stops;
    throw Stop{text};
}

[[noreturn]] static void raiseHang()
{
    throw Hang{};
}

extern "C" void recomp_stop(int, const char *format, ...)
{
    char text[128];
    va_list args;
    va_start(args, format);
    std::vsnprintf(text, sizeof text, format, args);
    va_end(args);
    raiseStop(text);
}

std::uint8_t *recomp_memory(std::uint32_t address, std::size_t width)
{
    if (static_cast<std::size_t>(address) + width > ramSize) {
        std::fprintf(stderr, "netplay_session_test: guest address %08x+%zu is outside the fake RAM\n", address, width);
        std::abort();
    }
    return ram + address;
}

static RecompFiberModel fiberModel;
const RecompFiberModel *recomp_fiber_adapter_model(void) { return &fiberModel; }

void (*recomp_d3d_frame_boundary_hook)(std::uint32_t);
bool (*recomp_kernel_profile_mutation_hook)(void);
bool recomp_kernel_file_state_lost(void) { return false; }
static bool profileFilesOpen;
bool recomp_kernel_profile_files_open(void) { return profileFilesOpen; }
// The dump only runs for RECOMP_ROLLBACK_DUMP, which the tests leave unset.
void recomp_synctest_mask_ignored(std::uint8_t *, std::size_t) {}
std::uint32_t recomp_d3d8_swap_caller(void) { return 0x1000u; }

static bool presentSuppressed, gpuSuppressed, outputSuppressed, saveWaits;
static std::uint32_t voiceFrame;
static bool voiceReplaying;
static unsigned overlays;

void recomp_d3d8_set_present_suppressed(bool on) { presentSuppressed = on; }
void recomp_d3d8_set_gpu_work_suppressed(bool on) { gpuSuppressed = on; }
void recomp_d3d8_set_save_waits_for_visibility(bool on) { saveWaits = on; }
void recomp_dsound_buffer_set_output_suppressed(bool on) { outputSuppressed = on; }
void recomp_hit_voice_set_rollback_frame(std::uint32_t frame, bool replaying)
{
    voiceFrame = frame;
    voiceReplaying = replaying;
}
extern "C" void recomp_jukebox_set_rollback_replaying(bool) {}

static unsigned sleepCalls;
static long long sleptUntil; // the last deadline asked for, in clockNow's ns
// A frame that never becomes ready is a hang, not a 15 s timeout.
void recomp_d3d_sleep_until(long long deadline)
{
    ++sleepCalls;
    sleptUntil = deadline;
    // A wait always takes some time, so one whose deadline has passed cannot loop forever.
    clockNow = (std::max)(clockNow + std::chrono::microseconds(1),
        std::chrono::steady_clock::time_point(std::chrono::nanoseconds(deadline)));
    if (clockNow - frameStarted > std::chrono::seconds(5)) raiseHang();
}

static bool frameClock;
bool recomp_xapi_frame_clock_enabled(void) { return frameClock; }
static bool frameLate;
void recomp_xapi_frame_clock_set_late(bool late) { frameLate = late; }

static std::vector<std::string> overlayTexts;
static bool noticeUp;
void recomp_overlay_hud_publish_notice(const char *title, const char *detail)
{
    noticeUp = title != nullptr;
    if (!noticeUp) return;
    overlayTexts.emplace_back(title);
    overlayTexts.emplace_back(detail);
}
void recomp_d3d8_present_again(void)
{
    CHECK(noticeUp);
    ++overlays;
}

struct Vibration {
    std::uint32_t port;
    std::uint16_t left, right;
};
static std::vector<Vibration> vibrations;
void recomp_input_host_set_vibration(std::uint32_t port, std::uint16_t left, std::uint16_t right)
{
    vibrations.push_back({port, left, right});
}
static unsigned hostSampleCalls;
static std::uint32_t hostSamplePort;
static std::uint16_t hostSampleButtons;
bool recomp_input_host_sample(std::uint32_t port, RecompInputGamepad *gamepad)
{
    ++hostSampleCalls;
    hostSamplePort = port;
    if (gamepad != nullptr) {
        *gamepad = RecompInputGamepad{};
        gamepad->buttons = hostSampleButtons;
    }
    return true;
}
bool recomp_input_pulse_source_sample(RecompInputPulseSource *, RecompInputGamepad *) { return false; }
static bool hostPadConnected = true;
bool recomp_input_host_pad_connected(std::uint32_t) { return hostPadConnected; }
static bool hostPadInUse = true;
bool recomp_input_host_pad_in_use(std::uint32_t) { return hostPadConnected && hostPadInUse; }
static std::uint32_t hostKeyboardPort;
std::uint32_t recomp_input_host_keyboard_port(void) { return hostKeyboardPort; }

static bool roundLive = true;
bool recomp_game_in_fight(void) { return ram[modeAddress] == 5u; }
bool recomp_game_round_live(void) { return roundLive; }
static bool saveOverlay;
bool recomp_game_live_overlay_saves(void) { return saveOverlay; }
static std::uint32_t activePad;
std::uint32_t recomp_game_active_pad(void) { return activePad; }
static RecompGameLiveLeave leaveAction = {RECOMP_GAME_LIVE_LEAVE_NONE, 0u, 0u};
static std::uint32_t leaveActionIna;
RecompGameLiveLeave recomp_game_live_leave_action(std::uint32_t opponent_ina)
{
    leaveActionIna = opponent_ina;
    return leaveAction;
}

static bool pairOk = true;
static std::uint32_t pairLocal = 0x0100000au; // network order: 10.0.0.1
static unsigned pairCalls;
bool recomp_game_live_fight_pair(std::uint32_t *local, std::uint32_t *opponent)
{
    ++pairCalls;
    if (!pairOk) return false;
    if (local != nullptr) *local = pairLocal;
    if (opponent != nullptr) *opponent = 0u;
    return true;
}
void recomp_game_live_screen(RecompGameLiveScreen *screen) { *screen = RecompGameLiveScreen{}; }
const char *recomp_game_live_page_name(std::int32_t) { return "none"; }

static unsigned lockstepStops;
void recomp_live_stop_lockstep(void) { ++lockstepStops; }
static unsigned lockstepStopRequests;
void recomp_live_send_lockstep_stop(void) { ++lockstepStopRequests; }
static unsigned batchResets;
void recomp_live_reset_lockstep_batch(void)
{
    ++batchResets;
    std::memset(ram + 0x00f0a560u, 0, 4u);
}
static RecompLiveSeedInputs seedInputs{};
RecompLiveSeedInputs recomp_live_seed_inputs(void) { return seedInputs; }

// The Live client and pump only run through start_live and on_swap, which these tests leave idle.
const RecompLiveBackend *recomp_live_client_start(const char *, const char *) { return nullptr; }
void recomp_live_client_stop(void) {}
void recomp_live_backend_set(const RecompLiveBackend *) {}
static unsigned livePumps;
void recomp_live_pump(std::uint64_t) { ++livePumps; }
extern "C" void recomp_live_costumes_tick(std::uint64_t) {}
extern "C" void recomp_live_tv_set_now_ms(std::uint64_t) {}
static std::vector<std::uint32_t> xapiRewinds;
void recomp_live_xapi_rollback_rewind(std::uint32_t first_replayed_frame)
{
    xapiRewinds.push_back(first_replayed_frame);
}
void recomp_live_transport_pump(std::uint64_t) {}
static bool relayOn = false;
bool recomp_live_transport_relay(std::uint32_t) { return relayOn; }

/* --- the transport's rollback route, in memory --------------------------- */

using Packet = std::vector<std::uint8_t>;
static std::deque<Packet> inbox;   // what the other player sent
static std::vector<Packet> outbox; // what this side sent
static RecompNetplay *boundNet;
static bool bindOk = true;
static unsigned binds, unbinds, sessionBegins, sessionEnds;
struct PlayerLeave {
    std::uint32_t virtualIna;
    std::uint64_t xuid;
};
static std::vector<PlayerLeave> playerLeaves;
static std::vector<PlayerLeave> hostNotifies;

/* The socket is readable when a packet waits in the inbox. A wait runs `arrival` once
   first when set (and after `arrivalAt` when set), so a test can have the other player's
   packet arrive mid-wait. */
static unsigned waitReadableCalls;
static void (*arrival)();
static std::chrono::steady_clock::time_point arrivalAt{};
bool recomp_live_transport_wait_readable(unsigned milliseconds)
{
    ++waitReadableCalls;
    const auto until = clockNow + std::chrono::milliseconds(milliseconds);
    if (arrival != nullptr && arrivalAt <= until) {
        clockNow = (std::max)(clockNow, arrivalAt);
        void (*arrive)() = arrival;
        arrival = nullptr;
        arrivalAt = {};
        arrive();
    }
    if (inbox.empty()) clockNow = (std::max)(clockNow, until);
    return !inbox.empty();
}

static void routeSend(const RecompNetplay *, const std::uint8_t *packet, std::size_t size)
{
    outbox.emplace_back(packet, packet + size);
}

static int routeReceive(RecompNetplay *net, std::uint8_t *packet, std::size_t capacity, RecompNetAddr *from)
{
    if (inbox.empty()) return -1;
    const Packet next = std::move(inbox.front());
    inbox.pop_front();
    *from = net->peer;
    const std::size_t size = next.size() < capacity ? next.size() : capacity;
    std::memcpy(packet, next.data(), size);
    return static_cast<int>(size);
}

bool recomp_live_transport_bind_rollback(std::uint32_t opponent_ina, RecompNetplay *net)
{
    ++binds;
    if (!bindOk) return false;
    static const RecompNetplayRoute route = {routeSend, routeReceive};
    net->peer = recomp_net_addr_from_ipv4(opponent_ina, 0x3412u);
    boundNet = net;
    return netplay_set_route(net, &route);
}

void recomp_live_transport_unbind_rollback(void)
{
    ++unbinds;
    if (boundNet != nullptr) netplay_set_route(boundNet, nullptr);
}
static std::vector<std::uint32_t> restoredAfter;
void recomp_live_transport_session_begin(void) { ++sessionBegins; }
void recomp_live_transport_session_end(void) { ++sessionEnds; }
void recomp_live_transport_frame_begin(void) {}
void recomp_live_transport_restore_after(std::uint32_t frame) { restoredAfter.push_back(frame); }
void recomp_live_transport_session_player_left(std::uint32_t virtual_ina, std::uint64_t xuid)
{
    playerLeaves.push_back({virtual_ina, xuid});
}
void recomp_live_transport_notify_host_player_left(std::uint32_t target_ina, std::uint64_t xuid)
{
    hostNotifies.push_back({target_ina, xuid});
}

/* --- the other player ---------------------------------------------------- */

constexpr std::uint16_t neutral = 0x1u;

// The other player's pad for a frame: the button the whole match holds, unless a test changes it.
static std::map<std::uint32_t, std::uint16_t> remoteChanges;
static std::uint16_t remoteButtons(std::uint32_t frame)
{
    const auto changed = remoteChanges.find(frame);
    return changed != remoteChanges.end() ? changed->second : neutral;
}

static std::uint32_t sentPads();

struct Peer {
    RecompNetplay net;
    RecompRollbackSession session;
    std::uint32_t acks = 0u;
    bool customSessionId = false;

    void reset()
    {
        std::memset(&net, 0, sizeof net);
        recomp_rollback_init(&session, 0u);
        session.frame = RECOMP_ROLLBACK_WINDOW;
        acks = 0u;
        customSessionId = false;
    }
    std::uint32_t activeSessionId() const
    {
        return customSessionId ? net.session_id
            : recomp_netplay_session_id(seedInputs.key0, seedInputs.key1, seedInputs.token, seedInputs.match_seq, seedInputs.setup);
    }
    // Makes the other player's pads for frames [0, count) known.
    void know(std::uint32_t count)
    {
        for (; session.local_count < count; ++session.local_count) {
            RecompInputGamepad pad{};
            pad.buttons = remoteButtons(session.local_count);
            session.local[session.local_count % RECOMP_ROLLBACK_HISTORY] = pad;
        }
    }
    // Queues a packet with every known pad. check, when nonzero, is the newest desync check it carries.
    void send(std::uint32_t checkFrame = 0u, std::uint64_t checkHash = 0u)
    {
        net.session_id = activeSessionId();
        session.remote_count = acks;
        // As far ahead as an honest peer can be. A check off the 30-frame grid is its stop frame's.
        session.frame = checkFrame > 1u && checkFrame % RECOMP_NETPLAY_CHECK_INTERVAL != 0u
            ? checkFrame : sentPads() + RECOMP_ROLLBACK_WINDOW;
        if (checkFrame != 0u) recomp_netplay_add_check(&net, checkFrame, checkHash);
        Packet packet(RECOMP_NETPLAY_MAX_PACKET);
        packet.resize(recomp_netplay_encode(&net, &session, 0, packet.data()));
        inbox.push_back(std::move(packet));
    }
    // reason, when nonzero, rides as the 9th byte of a session-ended packet.
    void goodbye(std::uint32_t magic = GOODBYE_MAGIC, std::uint8_t reason = 0u)
    {
        const bool leaving = magic == GOODBYE_MAGIC;
        Packet packet(leaving ? RECOMP_NETPLAY_GOODBYE_BYTES : RECOMP_NETPLAY_ENDED_BYTES);
        put32(packet.data(), magic);
        put32(packet.data() + 4, activeSessionId());
        if (!leaving) packet[8] = reason;
        inbox.push_back(std::move(packet));
    }
};
static Peer peer;

// The pads this side has sent so far: the newest packet's first pad and count.
static std::uint32_t sentPads()
{
    for (auto it = outbox.rbegin(); it != outbox.rend(); ++it)
        if (it->size() >= RECOMP_NETPLAY_HEADER_BYTES && get32(it->data()) == MAGIC)
            return get32(it->data() + 16) + (*it)[20];
    return 0u;
}

// The pad this side sent for a frame, read from its newest packet that holds it.
static bool sentPad(std::uint32_t frame, std::uint16_t *buttons)
{
    for (auto it = outbox.rbegin(); it != outbox.rend(); ++it) {
        if (it->size() < RECOMP_NETPLAY_HEADER_BYTES || get32(it->data()) != MAGIC) continue;
        const std::uint32_t first = get32(it->data() + 16), count = (*it)[20];
        if (frame < first || frame >= first + count) continue;
        std::uint32_t offset = frame - first;
        for (std::size_t at = RECOMP_NETPLAY_HEADER_BYTES; at + RECOMP_NETPLAY_RUN_BYTES <= it->size();
             at += RECOMP_NETPLAY_RUN_BYTES) {
            const std::uint32_t run = (*it)[at];
            if (run == 0u) break;
            if (offset < run) {
                *buttons = get16(it->data() + at + 1u);
                return true;
            }
            offset -= run;
        }
    }
    return false;
}

static unsigned goodbyesSent()
{
    unsigned count = 0u;
    for (const Packet &packet : outbox)
        if (packet.size() == RECOMP_NETPLAY_GOODBYE_BYTES && get32(packet.data()) == GOODBYE_MAGIC) ++count;
    return count;
}

// How many per-span hashes packets this side sent, and the newest one's frame.
static unsigned spansSent(std::uint32_t *frame = nullptr)
{
    unsigned count = 0u;
    for (const Packet &packet : outbox) {
        if (packet.size() != RECOMP_NETPLAY_SPANS_BYTES || get32(packet.data()) != SPANS_MAGIC) continue;
        ++count;
        if (frame != nullptr) *frame = get32(packet.data() + 8);
    }
    return count;
}

static unsigned endedSent()
{
    unsigned count = 0u;
    for (const Packet &packet : outbox)
        if (packet.size() == RECOMP_NETPLAY_ENDED_BYTES && get32(packet.data()) == ENDED_MAGIC) ++count;
    return count;
}

// The reason byte of the newest 9-byte failed-session goodbye, or 0 when none was sent.
static std::uint8_t endedReason()
{
    for (auto it = outbox.rbegin(); it != outbox.rend(); ++it)
        if (it->size() == RECOMP_NETPLAY_ENDED_BYTES && get32(it->data()) == ENDED_MAGIC) return (*it)[8];
    return 0u;
}

/* --- driving the session -------------------------------------------------- */

struct Frame {
    bool ran;             // the hook ran a frame; false when the session ended or never started
    std::uint32_t number; // the session frame that ran
    bool present, gpu, output, hidden;
    std::uint64_t hash;   // the fight ranges of guest RAM as the frame started
};

static std::uint32_t swapCounter;
static std::vector<Frame> frames;

static std::uint64_t fightHash()
{
    const RecompRamRange *kept, *own;
    std::size_t keptCount, ownCount;
    recomp_live_hash_spans(&kept, &keptCount, &own, &ownCount);
    std::uint64_t hash = 0u;
    CHECK(recomp_snapshots_hash_ranges(ram, ramSize, kept, keptCount, own, ownCount, &hash));
    return hash;
}

static std::uint32_t &acc()
{
    return *reinterpret_cast<std::uint32_t *>(ram + accAddress);
}

// What the guest's state holds after the frames [0, count) ran with the other player's true pads.
static std::uint32_t expectedAcc(std::uint32_t count)
{
    std::uint32_t value = 0u;
    for (std::uint32_t frame = 0u; frame < count; ++frame) value = value * 31u + remoteButtons(frame) + frame;
    return value;
}

/* One Present: the runner's frame-boundary hook, then the frame the guest runs with the pads the session chose. */
static Frame runFrame()
{
    frameStarted = clockNow;
    recomp_d3d_frame_boundary_hook(swapCounter++);
    Frame frame{};
    frame.present = presentSuppressed;
    frame.gpu = gpuSuppressed;
    frame.output = outputSuppressed;
    frame.hidden = recomp_live_rollback_hidden();
    if (recomp_live_rollback_active()) {
        frame.ran = true;
        frame.number = recomp_live_rollback_frame() - 1u;
        frame.hash = fightHash();
        RecompInputGamepad local{}, remote{};
        bool present = false;
        // The active guest port is this side's pad and the spare port the other player's, whichever player this is.
        // Loopback's local port is empty, and its tests read the ports themselves.
        if (recomp_netplay_session_live()) {
            const std::uint32_t localPort = activePad;
            const std::uint32_t remotePort = localPort == 0u ? 1u : 0u;
            CHECK(recomp_netplay_session_pad(localPort, &local, &present) && present);
            CHECK(recomp_netplay_session_pad(remotePort, &remote, &present) && present);
            acc() = acc() * 31u + remote.buttons + frame.number;
        }
    }
    frames.push_back(frame);
    advance(std::chrono::microseconds(100)); // what the guest takes to run the frame
    return frame;
}

static void runFrames(unsigned count)
{
    for (unsigned i = 0u; i < count; ++i) runFrame();
}

static void resetWorld()
{
    std::memset(ram, 0, ramSize);
    ram[modeAddress] = 5u; // a fight
    roundLive = true;
    saveOverlay = false;
    profileFilesOpen = false;
    activePad = 0u;
    leaveAction = {RECOMP_GAME_LIVE_LEAVE_NONE, 0u, 0u};
    leaveActionIna = 0u;
    hostSampleCalls = 0u;
    hostSamplePort = UINT32_MAX;
    hostSampleButtons = 0u;
    pairOk = true;
    pairLocal = 0x0100000au;
    bindOk = true;
    presentSuppressed = gpuSuppressed = outputSuppressed = false;
    inbox.clear();
    outbox.clear();
    overlayTexts.clear();
    noticeUp = false;
    vibrations.clear();
    playerLeaves.clear();
    hostNotifies.clear();
    restoredAfter.clear();
    frames.clear();
    remoteChanges.clear();
    seedInputs = RecompLiveSeedInputs{};
    peer.reset();
    stops = 0u;
    lockstepStops = 0u;
    lockstepStopRequests = 0u;
    batchResets = 0u;
    binds = unbinds = sessionBegins = sessionEnds = 0u;
    pairCalls = 0u;
    arrival = nullptr;
    arrivalAt = {};
}

// A round start naming opponent 10.0.0.2: this side (10.0.0.1) is player 0.
constexpr std::uint32_t opponentIna = 0x0200000au;

static bool startSession()
{
    recomp_live_round_started(opponentIna);
    const Frame first = runFrame();
    return first.ran;
}

static RecompNetplayStatsSample stats()
{
    RecompNetplayStatsSample sample;
    recomp_netplay_session_stats(&sample);
    return sample;
}

// RECOMP_ROLLBACK_DELAY for the next session; null unsets it.
static void setRollbackDelayEnv(const char *value)
{
#ifdef _WIN32
    _putenv_s("RECOMP_ROLLBACK_DELAY", value != nullptr ? value : "");
#else
    if (value != nullptr) setenv("RECOMP_ROLLBACK_DELAY", value, 1);
    else unsetenv("RECOMP_ROLLBACK_DELAY");
#endif
}

/* The ring keeps a save per frame that started without the other player's pad
   (netplay_session.cpp saveFrame); load fails, with nothing changed, for a
   frame it holds none for. A load that succeeds rewinds guest RAM, so a test
   probes last. */
static bool ringHolds(std::uint32_t frame)
{
    return recomp_rollback_ring_load(frame);
}

/* --- desync spans --------------------------------------------------------- */

static RecompNetplaySessionHost testHost;
static const std::filesystem::path dumpFolder = std::filesystem::temp_directory_path() /
    ("doa2u-netplay-session-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));

// Desync spans go to an empty dumpFolder until dumpsWritten; other tests write none.
static void collectDumps()
{
    std::error_code error;
    std::filesystem::remove_all(dumpFolder, error);
    testHost.logs = dumpFolder;
    recomp_netplay_session_init(testHost);
}

static std::vector<std::filesystem::path> dumpsWritten()
{
    testHost.logs.clear();
    recomp_netplay_session_init(testHost);
    std::vector<std::filesystem::path> files;
    std::error_code error;
    for (const auto &entry : std::filesystem::directory_iterator(dumpFolder, error)) files.push_back(entry.path());
    return files;
}

struct DumpHeader {
    bool ok = false;
    std::uint32_t sessionId = 0u, reason = 0u, player = 0u, current = 0u, compared = 0u, peerFrame = 0u, records = 0u;
    std::uint64_t local = 0u, peerHash = 0u;
};

// Header check for session integration; full D2DS format/rehash/wraparound tests live in netplay_desync_dump_test.cpp.
static DumpHeader readDumpHeader(const std::filesystem::path &path)
{
    DumpHeader out;
    std::ifstream in(path, std::ios::binary);
    std::uint8_t head[128]{};
    in.read(reinterpret_cast<char *>(head), sizeof head);
    if (in.gcount() < 124) return out;
    std::size_t at = 0u;
    const auto u32 = [&](std::uint32_t &v) { std::memcpy(&v, head + at, 4u); at += 4u; };
    const auto u64 = [&](std::uint64_t &v) { std::memcpy(&v, head + at, 8u); at += 8u; };
    std::uint32_t version = 0u, rollbacks = 0u, keptCount = 0u, ownCount = 0u;
    if (std::memcmp(head, "D2DS", 4u) != 0) return out;
    at = 4u;
    u32(version); u32(out.sessionId); u32(out.reason); u32(out.player); u32(out.current); u32(out.compared);
    u64(out.local); u32(out.peerFrame); u64(out.peerHash); u32(rollbacks);
    at += 64u; // build digest
    u32(keptCount); u32(ownCount); u32(out.records);
    out.ok = version == 2u && keptCount > 0u;
    return out;
}

static DumpHeader checkOneDump(std::uint32_t expectedRecords, std::uint32_t expectedPlayer = 0u)
{
    const std::vector<std::filesystem::path> files = dumpsWritten();
    CHECK(files.size() == 1u);
    if (files.size() != 1u) return DumpHeader{};
    const std::string name = files[0].filename().string();
    CHECK(name.rfind("desync-", 0) == 0 && name.size() > 4u && name.substr(name.size() - 4u) == ".bin");
    const DumpHeader head = readDumpHeader(files[0]);
    CHECK(head.ok && head.player == expectedPlayer && head.records == expectedRecords);
    std::error_code error;
    std::filesystem::remove_all(dumpFolder, error);
    return head;
}

/* --- the tests ------------------------------------------------------------ */

static void ends()
{
    // Every test leaves the session over, so the next one starts a clean round.
    CHECK(!recomp_live_rollback_active());
    CHECK(!presentSuppressed && !gpuSuppressed && !outputSuppressed);
}

static void testStartFailures()
{
    resetWorld();
    // No opponent named: nothing is asked of the game or the transport.
    recomp_live_round_started(0u);
    CHECK(pairCalls == 0u && binds == 0u);
    CHECK(!runFrame().ran && !recomp_live_rollback_active());

    // The game cannot name the local fighter: no route, no session.
    pairOk = false;
    pairLocal = 0x0900000au; // would be player 1 against opponentIna, if read from a stale call
    recomp_live_round_started(opponentIna);
    CHECK(pairCalls == 1u && binds == 0u);
    CHECK(!runFrame().ran);
    CHECK(sessionBegins == 0u);

    // A fighter pair without a route to the opponent keeps the game's own lockstep.
    pairOk = true;
    bindOk = false;
    recomp_live_round_started(opponentIna);
    CHECK(binds == 1u);
    CHECK(!runFrame().ran && sessionBegins == 0u);

    // Not in Live mode: a round start is the game's own business.
    recomp_netplay_session_set_live(false);
    recomp_live_round_started(opponentIna);
    CHECK(pairCalls == 2u && binds == 1u);
    recomp_netplay_session_set_live(true);
    CHECK(recomp_netplay_session_live());

    // Neither a failed start nor an idle frame hands the guest a pad.
    RecompInputGamepad pad{};
    bool present = true;
    CHECK(!recomp_netplay_session_pad(0u, &pad, &present));
    ends();
}

/* The round start resumes the fight tasks, which step once before the frame boundary
   that starts the session: the pads, hurtbox slots and spectator view are clear by then. */
static void testRoundStartClearsPadsBeforeSession()
{
    resetWorld();
    constexpr std::uint32_t marks[] = {
        0x00a94a70u,                      // port 0's buttons
        0x00a94a70u + 3u * 0x30u + 0x2cu, // port 3's hold count
        0x00a94a70u + 5u * 0x30u,         // session slot 5
        0x00a94a70u + 6u * 0x30u + 0x28u, // session slot 6's key-repeat latch
        0x0087d260u,                      // player 0's pad copy
        0x0087d260u + 3u * 0x30u + 0x2fu, // player 3's pad copy
        0x0087a948u, 0x00878310u, 0x00877f00u, 0x0087ad80u, // hurtbox slots
        0x0087d320u, 0x0087d342u, 0x0087d35bu,              // attack hitbox slot tables
        0x00875c10u,                      // g_spectator_view_mode
    };
    for (const std::uint32_t at : marks) ram[at] = 0xa5u;
    ram[0x0087d35cu] = 0x5au;

    // No route: the game keeps its lockstep and its pads.
    bindOk = false;
    recomp_live_round_started(opponentIna);
    for (const std::uint32_t at : marks) CHECK(ram[at] == 0xa5u);

    bindOk = true;
    recomp_live_round_started(opponentIna);
    CHECK(!recomp_live_rollback_active());
    for (const std::uint32_t at : marks) CHECK(ram[at] == 0u);
    CHECK(ram[0x0087d35cu] == 0x5au);

    // A move loaded by the first fight step survives the session boundary.
    ram[0x0087d342u] = 1u;
    peer.know(30u);
    peer.send();
    CHECK(runFrame().ran);
    CHECK(ram[0x0087d342u] == 1u);
    peer.goodbye();
    CHECK(!runFrame().ran);
    ends();
}

static void testConfirmedCheckFrameSkipsSave()
{
    resetWorld();
    // The other player's pads through frame 59 are already here, so every frame is confirmed as it starts.
    peer.know(60u);
    peer.send();
    CHECK(startSession());
    CHECK(sessionBegins == 1u && binds == 1u);
    // Both sides start the RNG reseed's lockstep batch from 0.
    CHECK(batchResets == 1u);
    CHECK(recomp_live_rollback_active());
    CHECK(stats().active && stats().window == 0u);

    while (recomp_live_rollback_frame() < 31u) runFrame();
    // Frame 30 started: the check hash is of live RAM, as the frame started, and confirmed at once.
    const std::uint64_t mine = frames[30].hash;
    CHECK(frames[30].ran && frames[30].number == 30u);
    peer.send(30u, mine);
    runFrames(2u);
    CHECK(recomp_live_rollback_active()); // the other player's matching hash ends nothing
    // Frame 1's check, then frame 30's.
    CHECK(boundNet != nullptr && boundNet->check_count == 2u);
    CHECK(boundNet->check_frames[0] == 1u && boundNet->check_hashes[0] == frames[1].hash);
    CHECK(boundNet->check_frames[1] == 30u && boundNet->check_hashes[1] == mine);
    CHECK(boundNet->peer_check_frame == 30u && boundNet->peer_check_hash == mine);
    CHECK(stops == 0u && spansSent() == 0u);

    // No frame started without the other player's pad, so the ring holds no save at all.
    for (std::uint32_t frame : {0u, 9u, 10u, 29u, 30u, 31u}) CHECK(!ringHolds(frame));
    CHECK(acc() == expectedAcc(33u));

    // The window opened at frame 10.
    CHECK(stats().window == RECOMP_ROLLBACK_WINDOW);
    peer.goodbye();
    runFrame();
    ends();
}

static void testMispredictionRewind()
{
    resetWorld();
    // Pads through frame 11 are here. Frames 12 on start without the other player's pad and run on a guess.
    // Two of them are wrong guesses; both arrive in one packet and the rewind goes back to the first.
    remoteChanges[12u] = 0x2u;
    remoteChanges[14u] = 0x4u;
    peer.know(12u);
    peer.send();
    CHECK(startSession());
    while (recomp_live_rollback_frame() < 16u) runFrame();
    CHECK(frames.size() == 16u);
    for (const Frame &frame : frames) {
        CHECK(!frame.hidden && !frame.present && !frame.gpu && !frame.output);
        CHECK(!voiceReplaying);
    }
    // Frames 12..15 saved, 11 and before did not.
    CHECK(!ringHolds(11u));
    CHECK(stats().window == RECOMP_ROLLBACK_WINDOW && stats().rewinds == 0u);
    // A shown frame forwards only this side's rumble: player 0 is port 0.
    recomp_netplay_session_set_vibration(0u, 100u, 200u);
    recomp_netplay_session_set_vibration(1u, 300u, 400u);
    CHECK(vibrations.size() == 1u && vibrations[0].port == 0u && vibrations[0].left == 100u && vibrations[0].right == 200u);

    // The other player's real pads arrive: frame 12 differed from the guess.
    peer.know(60u);
    peer.send();
    const std::size_t before = frames.size();
    for (unsigned i = 0u; i < 4u; ++i) {
        const Frame frame = runFrame();
        // Frames 12..15 run again, hidden from the player and the speakers.
        CHECK(frame.ran && frame.number == 12u + i);
        CHECK(frame.hidden && frame.present && frame.gpu && frame.output);
        CHECK(recomp_live_rollback_hidden() && voiceReplaying && voiceFrame == 12u + i);
        // Hidden motor writes wait: the run's last write is the one the pad shows, and the peer's port never is.
        const std::uint16_t motor = static_cast<std::uint16_t>(1u + i);
        vibrations.clear();
        recomp_netplay_session_set_vibration(0u, motor, motor);
        recomp_netplay_session_set_vibration(1u, 50u, 50u);
        CHECK(vibrations.empty());
    }
    CHECK(stats().rewinds == 1u && stats().rewound == 4u);
    // The next frame is new and shown again.
    const Frame shown = runFrame();
    CHECK(shown.ran && shown.number == 16u);
    CHECK(!shown.hidden && !shown.present && !shown.gpu && !shown.output);
    CHECK(!voiceReplaying && voiceFrame == 16u);
    CHECK(vibrations.size() == 1u && vibrations[0].port == 0u && vibrations[0].left == 4u && vibrations[0].right == 4u);
    vibrations.clear();
    recomp_netplay_session_set_vibration(0u, 7u, 8u);
    CHECK(vibrations.size() == 1u && vibrations[0].left == 7u && vibrations[0].right == 8u);
    CHECK(frames.size() == before + 5u);

    // The rewound frames ran again with the real pad: the guest's state is what it would have been.
    CHECK(acc() == expectedAcc(17u));
    peer.goodbye();
    runFrame();
    ends();
}

// A check's hash goes out only once the pads before its frame are here, and with the hash of the frame's last run.
static void testCheckWaitsForPads()
{
    resetWorld();
    remoteChanges[28u] = 0x2u;
    peer.know(28u);
    peer.send();
    CHECK(startSession());
    while (recomp_live_rollback_frame() < 33u) runFrame();
    CHECK(frames[30].number == 30u && boundNet->check_count == 1u); // frame 1's alone
    peer.know(60u);
    peer.send();
    const std::size_t before = frames.size();
    runFrames(6u); // frames 28..32 again, then 33
    CHECK(frames[before + 2u].hidden && frames[before + 2u].number == 30u);
    CHECK(frames[before + 2u].hash != frames[30].hash);
    CHECK(boundNet->check_count == 2u && boundNet->check_frames[1] == 30u);
    CHECK(boundNet->check_hashes[1] == frames[before + 2u].hash);
    peer.goodbye();
    runFrame();
    ends();
}

// The other player's first packet, heard mid-wait, starts the 15 s afresh: their stage may have loaded that late.
static void testFirstContactRestartsGrace()
{
    resetWorld();
    static std::size_t textsBefore;
    textsBefore = 0u;
    arrivalAt = clockNow + std::chrono::milliseconds(1500);
    arrival = [] {
        peer.send(); // no pads yet
        textsBefore = overlayTexts.size();
        arrivalAt = clockNow + std::chrono::milliseconds(1300);
        arrival = [] {
            peer.know(60u);
            peer.send();
        };
    };
    CHECK(startSession());
    bool connecting = false, afresh = false;
    for (std::size_t i = 0u; i < overlayTexts.size(); ++i) {
        connecting = connecting || (i < textsBefore && overlayTexts[i].find("CONNECTING") != std::string::npos);
        afresh = afresh || (i >= textsBefore && overlayTexts[i].find("IN 14 S") != std::string::npos);
        CHECK(overlayTexts[i].find("IN 13 S") == std::string::npos);
    }
    CHECK(connecting && afresh);
    peer.goodbye();
    runFrame();
    ends();
}

// A save-writing Live page (voice or volume settings) over the fight closes the window; closing it reopens it.
static void testSaveOverlayClosesWindow()
{
    resetWorld();
    peer.know(60u);
    peer.send();
    CHECK(startSession());
    while (recomp_live_rollback_frame() < 14u) runFrame();
    CHECK(stats().window == RECOMP_ROLLBACK_WINDOW);

    // voice_settings or volume_settings opens: lockstep from the next frame on.
    saveOverlay = true;
    runFrames(3u);
    CHECK(stats().window == 0u);
    CHECK(recomp_live_rollback_active());
    // Still open many frames later, as when the player backs out: the save is on a confirmed frame.
    runFrames(10u);
    CHECK(stats().window == 0u);

    // A page that writes nothing (friend_list, recent_player_list) leaves the window open.
    saveOverlay = false;
    runFrames(2u);
    CHECK(stats().window == RECOMP_ROLLBACK_WINDOW);
    CHECK(stops == 0u);
    peer.goodbye();
    runFrame();
    ends();
}

// An open profile or save file (a rematch's ups.dat) closes the window; closing it reopens it.
static void testProfileFileClosesWindow()
{
    resetWorld();
    peer.know(60u);
    peer.send();
    CHECK(startSession());
    while (recomp_live_rollback_frame() < 14u) runFrame();
    CHECK(stats().window == RECOMP_ROLLBACK_WINDOW);
    profileFilesOpen = true;
    runFrames(3u);
    CHECK(stats().window == 0u && recomp_live_rollback_active());
    profileFilesOpen = false;
    runFrames(2u);
    CHECK(stats().window == RECOMP_ROLLBACK_WINDOW);
    CHECK(stops == 0u);
    peer.goodbye();
    runFrame();
    ends();
}

// A profile write on a frame the other player's pads proved wrong hands the fight back to the game.
static void testSaveOnMispredictedFrameHandsBack()
{
    resetWorld();
    // Pads through frame 11 are here; frame 12 differs from the guess, and frames 12..15 run on it.
    remoteChanges[12u] = 0x2u;
    peer.know(12u);
    peer.send();
    CHECK(startSession());
    while (recomp_live_rollback_frame() < 16u) runFrame();
    CHECK(stats().window == RECOMP_ROLLBACK_WINDOW);

    // The real pads arrive while the save waits; the frame was wrong, so the write is refused
    // and the session hands back at the next frame boundary without stopping the runner.
    peer.know(60u);
    peer.send();
    const unsigned endsBefore = sessionEnds;
    CHECK(!recomp_kernel_profile_mutation_hook());
    CHECK(stops == 0u);
    CHECK(recomp_live_rollback_active()); // the session ends at the next frame boundary
    const unsigned endedNotices = endedSent();
    CHECK(endedNotices >= 1u && goodbyesSent() == 0u);
    CHECK(endedReason() == 1u + RECOMP_LIVE_END_SAVE);
    // A second write in the same frame is still refused without waiting or telling again.
    CHECK(!recomp_kernel_profile_mutation_hook());
    CHECK(stops == 0u && endedSent() == endedNotices && goodbyesSent() == 0u);

    const Frame ended = runFrame();
    CHECK(!ended.ran && stops == 0u);
    CHECK(!recomp_live_rollback_active() && !stats().active && stats().fallback == RECOMP_NETPLAY_STATS_FALLBACK);
    CHECK(sessionEnds == endsBefore + 1u);
    CHECK(playerLeaves.empty()); // the other player is still connected
    CHECK(!presentSuppressed && !gpuSuppressed && !outputSuppressed);
    // Starting a new round clears the previous round's fallback HUD state right away,
    // even if the new round cannot bind a rollback route.
    bindOk = false;
    recomp_live_round_started(opponentIna);
    CHECK(stats().fallback == RECOMP_NETPLAY_STATS_NONE);
    bindOk = true;
    ends();
}

// The other player's session ends while the save waits: only a frame already proven wrong refuses the write.
static void checkSaveWhenOpponentEnds(std::uint32_t known, bool allowed)
{
    resetWorld();
    remoteChanges[12u] = 0x2u;
    peer.know(12u);
    peer.send();
    CHECK(startSession());
    while (recomp_live_rollback_frame() < 16u) runFrame();

    peer.know(known);
    peer.send();
    peer.goodbye(ENDED_MAGIC, 1u + RECOMP_LIVE_END_SAVE);
    CHECK(recomp_kernel_profile_mutation_hook() == allowed);
    // A second write in the same frame gets the same answer.
    CHECK(recomp_kernel_profile_mutation_hook() == allowed);
    CHECK(stops == 0u);

    CHECK(!runFrame().ran && !recomp_live_rollback_active());
    CHECK(playerLeaves.empty());
    // The game's own saves after the session go ahead.
    CHECK(recomp_kernel_profile_mutation_hook());
    ends();
}

static void testSaveWhenOpponentEnds()
{
    checkSaveWhenOpponentEnds(12u, true);  // nothing more arrived about frames 12..15
    checkSaveWhenOpponentEnds(13u, false); // frame 12 was wrong; 13..15 never arrive
    checkSaveWhenOpponentEnds(60u, false); // every pad arrived with the notice
}

// The other side finished at its stop frame, so it sends no more pads: a frame its last pads prove
// wrong refuses the write at once, instead of waiting 15 s and dropping a connected player.
static void testSaveRefusedWhenFinishedPeerProvesFrameWrong()
{
    resetWorld();
    remoteChanges[12u] = 0x2u;
    peer.know(12u);
    peer.send();
    CHECK(startSession());
    while (recomp_live_rollback_frame() < 16u) runFrame();
    peer.know(13u); // frame 12 was wrong; 13..15 never arrive
    peer.send();
    peer.goodbye(ENDED_MAGIC, 0u);
    frameStarted = clockNow; // the hang guard times this wait
    CHECK(!recomp_kernel_profile_mutation_hook());
    CHECK(endedSent() == 3u && endedReason() == 1u + RECOMP_LIVE_END_SAVE && goodbyesSent() == 0u);
    CHECK(!runFrame().ran && stops == 0u);
    CHECK(stats().fallback == RECOMP_NETPLAY_STATS_FALLBACK && playerLeaves.empty());
    ends();

    // A player who left is still removed, even when their last pads prove the frame wrong.
    resetWorld();
    leaveAction = {RECOMP_GAME_LIVE_LEAVE_LOCAL, 1u, 0u};
    remoteChanges[12u] = 0x2u;
    peer.know(12u);
    peer.send();
    CHECK(startSession());
    while (recomp_live_rollback_frame() < 16u) runFrame();
    peer.know(13u);
    peer.send();
    peer.goodbye();
    CHECK(!recomp_kernel_profile_mutation_hook());
    CHECK(!runFrame().ran && playerLeaves.size() == 1u && endedSent() == 0u);
    ends();
}

template <typename Fn>
static std::string captureStderr(Fn &&fn);

// A save's wait that ends the session while frames run again ends it at the next frame boundary.
static void testSaveEndsSessionDuringRewind()
{
    resetWorld();
    remoteChanges[12u] = 0x2u;
    peer.know(12u);
    peer.send();
    CHECK(startSession());
    while (recomp_live_rollback_frame() < 16u) runFrame();
    peer.know(13u);
    peer.send();
    runFrames(2u); // frames 12 and 13 run again, 13 on a guess
    CHECK(recomp_live_rollback_hidden() && recomp_live_rollback_frame() == 14u);
    peer.goodbye(ENDED_MAGIC, 1u + RECOMP_LIVE_END_REWIND);
    CHECK(recomp_kernel_profile_mutation_hook());
    const std::string endLog = captureStderr([] {
        CHECK(!runFrame().ran && recomp_live_rollback_frame() == 14u);
    });
    CHECK(endLog.find("(2 frames run again,") != std::string::npos);
    CHECK(sessionEnds == 1u && stops == 0u);
    CHECK(restoredAfter.size() == 1u && restoredAfter[0] == 14u);
    ends();
}

// A profile write on a frame whose pads all came true changes nothing.
static void testSaveOnConfirmedFrameGoesAhead()
{
    resetWorld();
    peer.know(12u);
    peer.send();
    CHECK(startSession());
    while (recomp_live_rollback_frame() < 16u) runFrame();
    peer.know(60u);
    peer.send();
    CHECK(recomp_kernel_profile_mutation_hook());
    CHECK(stops == 0u && goodbyesSent() == 0u);
    CHECK(recomp_live_rollback_active());
    runFrame();
    CHECK(recomp_live_rollback_active());
    peer.goodbye();
    runFrame();
    ends();
}

// Only the generated local pads set bits below 0x10, so this marks the other player's pad.
constexpr std::uint16_t remoteMarker = 0x0200u;

/* A Live fight as the player the opponent's address makes this side. As on the Xbox, guest
   port 0 is this side's own controller and port 1 the opponent's, whichever player it is: the
   game's pause menu and rumble read port 0 alone, so neither reaches the other console. */
static void checkLivePortRouting(std::uint32_t localIna)
{
    resetWorld();
    pairLocal = localIna;
    for (std::uint32_t frame = 0u; frame < 60u; ++frame) remoteChanges[frame] = remoteMarker;
    peer.know(60u);
    peer.send();
    CHECK(startSession());

    RecompInputGamepad pad{};
    bool present = false;
    const auto checkPorts = [&](std::uint32_t frame) {
        std::uint16_t sent = 0u;
        CHECK(sentPad(frame, &sent));
        CHECK(sent != remoteMarker);
        CHECK(recomp_netplay_session_pad(0u, &pad, &present) && present);
        CHECK(pad.buttons == sent); // this side's pad, which the other player gets too
        CHECK(recomp_netplay_session_pad(1u, &pad, &present) && present);
        CHECK(pad.buttons == remoteMarker); // the other player's
    };
    checkPorts(0u); // the frame startSession ran
    for (unsigned i = 0u; i < 12u; ++i) {
        const Frame frame = runFrame();
        CHECK(frame.ran);
        checkPorts(frame.number);
    }
    // The other ports are hidden from the guest.
    for (std::uint32_t port = 2u; port < 4u; ++port) {
        present = true;
        pad.buttons = 0x55u;
        CHECK(recomp_netplay_session_pad(port, &pad, &present) && !present);
    }
    // Port 0 reaches the host pad, as the host's port 0; the opponent's port 1 and the rest stay silent.
    vibrations.clear();
    recomp_netplay_session_set_vibration(1u, 1u, 2u);
    recomp_netplay_session_set_vibration(2u, 1u, 2u);
    CHECK(vibrations.empty());
    recomp_netplay_session_set_vibration(0u, 5u, 6u);
    CHECK(vibrations.size() == 1u && vibrations[0].port == 0u && vibrations[0].left == 5u && vibrations[0].right == 6u);

    peer.goodbye();
    runFrame();
    ends();
    // With no session the runner's own pad and rumble apply.
    present = true;
    CHECK(!recomp_netplay_session_pad(0u, &pad, &present));
    vibrations.clear();
    recomp_netplay_session_set_vibration(3u, 9u, 10u);
    CHECK(vibrations.size() == 1u && vibrations[0].port == 3u);
}

static void testPadAndRumbleRouting()
{
    checkLivePortRouting(0x0100000au); // 10.0.0.1 against 10.0.0.2
    checkLivePortRouting(0x0300000au); // 10.0.0.3 against 10.0.0.2
}

/* A player who entered Live on controller port 2 keeps port 2 as their local pad and
   rumble target, gets the opponent on port 0, and hides ports 1 and 3. */
static void testActivePadNonZero()
{
    for (const std::uint32_t localIna : {0x0100000au, 0x0300000au}) {
        resetWorld();
        activePad = 2u;
        pairLocal = localIna;
        for (std::uint32_t frame = 0u; frame < 60u; ++frame) remoteChanges[frame] = remoteMarker;
        peer.know(60u);
        peer.send();
        CHECK(startSession());

        RecompInputGamepad pad{};
        bool present = false;
        std::uint16_t sent = 0u;
        CHECK(sentPad(0u, &sent));
        CHECK(recomp_netplay_session_pad(2u, &pad, &present) && present && pad.buttons == sent);
        CHECK(recomp_netplay_session_pad(0u, &pad, &present) && present && pad.buttons == remoteMarker);
        for (const std::uint32_t hiddenPort : {1u, 3u}) {
            present = true;
            CHECK(recomp_netplay_session_pad(hiddenPort, &pad, &present) && !present);
        }

        vibrations.clear();
        for (const std::uint32_t silentPort : {0u, 1u, 3u})
            recomp_netplay_session_set_vibration(silentPort, 10u, 20u);
        CHECK(vibrations.empty());
        recomp_netplay_session_set_vibration(2u, 7u, 8u);
        CHECK(vibrations.size() == 1u && vibrations[0].port == 2u && vibrations[0].left == 7u &&
            vibrations[0].right == 8u);

        peer.goodbye();
        runFrame();
        ends();
    }

    // Without scripted input, a non-zero active pad samples that host controller port directly.
    resetWorld();
    activePad = 2u;
    hostSampleButtons = 0x0010u;
    RecompNetplaySessionHost nonScripted{};
    nonScripted.now = testHost.now;
    nonScripted.scriptedInput = false;
    nonScripted.guestRam = ram;
    recomp_netplay_session_init(nonScripted);
    peer.know(12u);
    peer.send();
    CHECK(startSession());
    CHECK(hostSampleCalls >= 1u && hostSamplePort == 2u);
    std::uint16_t sent = 0u;
    CHECK(sentPad(0u, &sent) && sent == 0x0010u);
    // Hidden rumble on port 2 flushes to host port 2 at session end.
    remoteChanges[12u] = 0x2u;
    while (recomp_live_rollback_frame() < 16u) runFrame();
    peer.know(60u);
    peer.send();
    runFrames(4u);
    CHECK(recomp_live_rollback_hidden());
    vibrations.clear();
    recomp_netplay_session_set_vibration(2u, 11u, 12u);
    CHECK(vibrations.empty());
    peer.goodbye();
    runFrame();
    CHECK(vibrations.size() == 1u && vibrations[0].port == 2u && vibrations[0].left == 11u &&
        vibrations[0].right == 12u);
    ends();
    nonScripted.scriptedInput = true;
    recomp_netplay_session_init(nonScripted);
}

// A joiner's hidden rerun frames hold the rumble for the port-0 pad too, and its peer's port never rumbles.
static void testPlayerOneHiddenRumble()
{
    resetWorld();
    pairLocal = 0x0300000au; // player 1
    remoteChanges[12u] = 0x2u;
    peer.know(12u);
    peer.send();
    CHECK(startSession());
    while (recomp_live_rollback_frame() < 16u) runFrame();
    xapiRewinds.clear();
    peer.know(60u);
    peer.send();
    runFrames(4u); // frames 12..15 run again, hidden
    CHECK(recomp_live_rollback_hidden());
    CHECK(xapiRewinds.size() == 1u && xapiRewinds[0] == 13u);
    vibrations.clear();
    recomp_netplay_session_set_vibration(0u, 5u, 6u);
    recomp_netplay_session_set_vibration(1u, 50u, 50u);
    CHECK(vibrations.empty());
    const Frame shown = runFrame();
    CHECK(shown.ran && !shown.hidden);
    CHECK(vibrations.size() == 1u && vibrations[0].port == 0u && vibrations[0].left == 5u && vibrations[0].right == 6u);
    peer.goodbye();
    runFrame();
    ends();
}

static void setEnv(const char *name, const char *value)
{
#ifdef _WIN32
    _putenv_s(name, value);
#else
    setenv(name, value, 1);
#endif
}

/* Loopback is the offline test session: its generated peer sits on port 0 and the local
   player's port 1 stays empty, in both pads and rumble. Live's mapping does not touch it. It runs
   last, since it replaces the process's Live mode. */
static std::uint16_t generatedButtons(std::uint32_t frame)
{
    std::uint32_t x = frame * 2654435761u;
    x ^= x >> 13;
    return static_cast<std::uint16_t>(x & 0x000fu);
}

static void testLoopbackPortsUnchanged()
{
    resetWorld();
    recomp_netplay_session_set_live(false);
    CHECK(!recomp_netplay_session_live());
    setEnv("RECOMP_ROLLBACK", "loopback");
    setEnv("RECOMP_ROLLBACK_START", "0");
    setEnv("RECOMP_ROLLBACK_LAG", "0"); // every generated pad arrives in time
    CHECK(recomp_netplay_session_read_env());
    recomp_netplay_session_install();
    CHECK(!recomp_netplay_session_live() && recomp_netplay_session_enabled());
    runFrame();
    CHECK(recomp_live_rollback_active());
    for (unsigned i = 0u; i < 6u; ++i) {
        const Frame frame = runFrame();
        CHECK(frame.ran);
        RecompInputGamepad pad{};
        bool present = true;
        // The generated peer is port 0; the local player's port 1 is empty.
        CHECK(recomp_netplay_session_pad(0u, &pad, &present) && present);
        CHECK(pad.buttons == generatedButtons(frame.number));
        present = true;
        CHECK(recomp_netplay_session_pad(1u, &pad, &present) && !present);
    }
    // Rumble follows the session's player port, as before.
    vibrations.clear();
    recomp_netplay_session_set_vibration(0u, 1u, 2u);
    CHECK(vibrations.empty());
    recomp_netplay_session_set_vibration(1u, 5u, 6u);
    CHECK(vibrations.size() == 1u && vibrations[0].port == 0u && vibrations[0].left == 5u && vibrations[0].right == 6u);
}

// Replay identical delayed inputs with each shadow setting. Run the real
// hook on both visible and re-simulated frames, stubbing only the renderer
// status and the guest draw body. Exchange the confirmed frame 30 hash.
static std::uint64_t shadowSession(bool map, std::uint64_t originalHash)
{
    resetWorld();
    shadowMap = map;
    const auto drawFrame = [] {
        const Frame frame = runFrame();
        ram[0x00854de0u] = 1;
        recomp_runtime.registers.esp = 0x1040u;
        drewStencil = false;
        recomp_fighter_ground_shadow();
        CHECK(drewStencil == (!shadowMap && !frame.hidden));
        CHECK(ram[0x00854de0u] == 0 && recomp_runtime.registers.esp == 0x1044u);
        return frame;
    };
    CHECK(!recomp_live_skip_hidden_draw());
    remoteChanges[12u] = 0x2u;
    peer.know(12u);
    peer.send();
    recomp_live_round_started(opponentIna);
    CHECK(drawFrame().ran);
    // Visible Live frames never skip pure-draw passes.
    CHECK(!recomp_live_rollback_hidden() && !recomp_live_skip_hidden_draw());
    for (unsigned i = 0u; i < 64u && recomp_live_rollback_frame() < 16u; ++i) {
        const Frame f = drawFrame();
        CHECK(f.ran && !f.hidden && !recomp_live_skip_hidden_draw());
    }
    CHECK(recomp_live_rollback_frame() == 16u);
    // Misprediction rewinds to frame 12: hidden rerun frames skip pure draws in Live.
    peer.know(60u);
    peer.send();
    for (unsigned i = 0u; i < 4u; ++i) {
        const Frame f = drawFrame();
        CHECK(f.ran && f.hidden && recomp_live_rollback_hidden() && recomp_live_skip_hidden_draw());
    }
    // Back at the frontier: visible again.
    const Frame visible = drawFrame();
    CHECK(visible.ran && !visible.hidden && !recomp_live_skip_hidden_draw());
    while (recomp_live_rollback_frame() < 31u) drawFrame();
    const std::uint64_t hash = frames.back().hash;
    peer.send(30u, map ? originalHash : hash);
    drawFrame();
    CHECK(recomp_live_rollback_active() && !stops);
    CHECK(boundNet && boundNet->check_count == 2u && boundNet->check_frames[0] == 1u &&
        boundNet->check_frames[1] == 30u && boundNet->check_hashes[1] == hash &&
        boundNet->peer_check_frame == 30u && boundNet->peer_check_hash == hash);
    peer.goodbye();
    runFrame();
    CHECK(!recomp_live_rollback_active() && !recomp_live_skip_hidden_draw() && !recomp_live_skips_hidden_draws());
    ends();
    shadowMap = false;
    return hash;
}

static void testSkipHiddenDrawLive()
{
    const auto original = shadowSession(false, 0u);
    CHECK(shadowSession(true, original) == original);
}

/* Runs after testLoopbackPortsUnchanged(), while in Loopback mode. */
static void testSkipHiddenDrawLoopback()
{
    // Default Loopback leaves hidden-draw skipping off so whole-RAM dumps stay bit-exact.
    setEnv("RECOMP_ROLLBACK_LAG", "4");
    setEnv("RECOMP_ROLLBACK_FRAMES", "200");
    setEnv("RECOMP_ROLLBACK_SKIP_HIDDEN_DRAW", "");
    CHECK(recomp_netplay_session_read_env());
    bool sawHiddenDefault = false;
    for (unsigned i = 0u; i < 40u; ++i) {
        const Frame f = runFrame();
        CHECK(f.ran);
        if (f.hidden) {
            CHECK(recomp_live_rollback_hidden());
            CHECK(!recomp_live_skip_hidden_draw() && !recomp_live_skips_hidden_draws());
            sawHiddenDefault = true;
            break;
        }
        CHECK(!recomp_live_skip_hidden_draw());
    }
    CHECK(sawHiddenDefault);

    // RECOMP_ROLLBACK_SKIP_HIDDEN_DRAW=1 enables skipping on Loopback hidden reruns only.
    setEnv("RECOMP_ROLLBACK_SKIP_HIDDEN_DRAW", "1");
    CHECK(recomp_netplay_session_read_env());
    CHECK(recomp_live_rollback_hidden() && recomp_live_skip_hidden_draw());
    bool sawVisible = false;
    for (unsigned i = 0u; i < 16u; ++i) {
        const Frame f = runFrame();
        CHECK(f.ran);
        CHECK(recomp_live_skip_hidden_draw() == f.hidden && recomp_live_skips_hidden_draws());
        if (!f.hidden) {
            sawVisible = true;
            break;
        }
    }
    CHECK(sawVisible);
    // Malformed RECOMP_ROLLBACK_SKIP_HIDDEN_DRAW fails loudly instead of silently turning off.
    setEnv("RECOMP_ROLLBACK_SKIP_HIDDEN_DRAW", "true");
    CHECK(!recomp_netplay_session_read_env());
    setEnv("RECOMP_ROLLBACK_SKIP_HIDDEN_DRAW", "");
    CHECK(recomp_netplay_session_read_env());
}

static void testStopBitHandshake()
{
    resetWorld();
    peer.know(60u);
    peer.send();
    CHECK(startSession());
    runFrames(12u);
    CHECK(recomp_live_rollback_frame() == 13u);
    CHECK(lockstepStops == 0u);

    // The game asks its lockstep to stop: the request rides this side's next pad.
    recomp_live_request_stop();
    runFrame(); // frame 13
    std::uint16_t sent = 0u;
    CHECK(sentPad(13u, &sent) && (sent & RECOMP_LIVE_STOP_BUTTON) != 0u);
    for (std::uint32_t frame = 0u; frame < 13u; ++frame) CHECK(sentPad(frame, &sent) && (sent & RECOMP_LIVE_STOP_BUTTON) == 0u);
    // The guest never sees the bit, and its lockstep reset once, at the start of this frame.
    RecompInputGamepad pad{};
    bool present = false;
    for (std::uint32_t port = 0u; port < 2u; ++port) {
        CHECK(recomp_netplay_session_pad(port, &pad, &present) && present);
        CHECK((pad.buttons & RECOMP_LIVE_STOP_BUTTON) == 0u);
    }
    CHECK(lockstepStops == 1u);
    CHECK(recomp_live_rollback_active());

    // The session ends at the next frontier, once the other player holds every pad through the stop frame.
    CHECK(sentPads() == 14u);
    peer.acks = 13u;
    peer.send();
    arrivalAt = clockNow + std::chrono::milliseconds(60);
    arrival = [] {
        peer.acks = 14u;
        peer.send();
    };
    const unsigned before = sessionEnds;
    const Frame last = runFrame();
    CHECK(!last.ran && arrival == nullptr); // it waited for the ack of the pad that carries the stop
    CHECK(!recomp_live_rollback_active() && !stats().active && stats().fallback == RECOMP_NETPLAY_STATS_NONE);
    CHECK(sessionEnds == before + 1u);
    CHECK(playerLeaves.empty() && goodbyesSent() == 0u && stops == 0u);
    CHECK(lockstepStops == 1u);
    CHECK(!presentSuppressed && !gpuSuppressed && !outputSuppressed);
    CHECK(voiceFrame == UINT32_MAX && !voiceReplaying);

    // The tail repeats the last pads on the frame pump and keeps the route bound.
    const std::size_t sentBefore = outbox.size();
    recomp_netplay_session_on_swap();
    CHECK(outbox.size() > sentBefore);
    CHECK(endedSent() == 0u && unbinds == 0u);
    // Every normal end sends D2EN behind the 500 ms tail before unbinding.
    advance(std::chrono::milliseconds(550));
    recomp_netplay_session_on_swap();
    CHECK(endedSent() == 3u && goodbyesSent() == 0u && unbinds == 0u);
    // The notice repeats for another half second, since one burst can be lost whole.
    for (int i = 0; i < 40 && unbinds == 0u; ++i) {
        advance(std::chrono::milliseconds(25));
        recomp_netplay_session_on_swap();
    }
    CHECK(endedSent() == 18u && goodbyesSent() == 0u && unbinds == 1u);
    // A stop request outside a session is ignored.
    recomp_live_request_stop();
    ends();
}

// The normal end's goodbye always follows this side's last pads, or a peer still missing
// them would end early; also when a hitch outlasts the tail before its first pump.
static void testEndBurstCarriesLastPads()
{
    for (const bool hitch : {false, true}) {
        resetWorld();
        peer.know(14u);
        peer.send();
        CHECK(startSession());
        runFrames(12u);
        recomp_live_request_stop();
        runFrame(); // frame 13 carries the stop: the session stops at 14
        peer.goodbye(ENDED_MAGIC, 0u); // stands in for the ack, so this side's pads stay unacknowledged
        CHECK(!runFrame().ran && !recomp_live_rollback_active());
        if (!hitch) recomp_netplay_session_on_swap();
        CHECK(endedSent() == 0u);
        advance(std::chrono::milliseconds(550));
        for (unsigned burst = 0u; burst < 2u; ++burst) {
            outbox.clear();
            recomp_netplay_session_on_swap();
            std::uint16_t pad = 0u;
            CHECK(outbox.size() == 6u && get32(outbox[0].data()) == MAGIC &&
                get32(outbox[1].data()) == MAGIC && get32(outbox[2].data()) == MAGIC && endedSent() == 3u);
            CHECK(sentPad(13u, &pad) && (pad & RECOMP_LIVE_STOP_BUTTON) != 0u);
            if (burst == 0u) advance(std::chrono::milliseconds(110));
        }
        ends();
    }
}

// Captures stderr emitted during fn via a temp file so tests can assert log lines without test-only hooks.
template <typename Fn>
static std::string captureStderr(Fn &&fn)
{
    static unsigned captureSeq = 0u;
    const std::filesystem::path path = std::filesystem::temp_directory_path() /
        ("doa2u-netplay-stderr-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
            "-" + std::to_string(++captureSeq) + ".log");
    std::fflush(stderr);
#ifdef _WIN32
    const int saved = _dup(2);
    const int fd = _open(path.string().c_str(), _O_CREAT | _O_TRUNC | _O_WRONLY | _O_BINARY, 0600);
    if (saved >= 0 && fd >= 0) {
        _dup2(fd, 2);
        _close(fd);
    } else {
        if (fd >= 0) _close(fd);
        if (saved >= 0) _close(saved);
        std::fputs("captureStderr: could not redirect stderr\n", stderr);
        fn(); // the code under test still runs; only the log checks fail
        return {};
    }
    fn();
    std::fflush(stderr);
    _dup2(saved, 2);
    _close(saved);
#else
    const int saved = dup(2);
    FILE *file = std::fopen(path.c_str(), "wb");
    if (saved >= 0 && file != nullptr) {
        dup2(fileno(file), 2);
        std::fclose(file);
    } else {
        if (file != nullptr) std::fclose(file);
        if (saved >= 0) close(saved);
        std::fputs("captureStderr: could not redirect stderr\n", stderr);
        fn(); // the code under test still runs; only the log checks fail
        return {};
    }
    fn();
    std::fflush(stderr);
    dup2(saved, 2);
    close(saved);
#endif
    std::ifstream in(path, std::ios::binary);
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    std::error_code error;
    std::filesystem::remove(path, error);
    return text;
}

// Once a save's wait ended the session, later writes in the same frame repeat its answer and nothing else.
static void testSecondSaveAfterEndIsQuiet()
{
    for (const bool left : {false, true}) {
        resetWorld();
        peer.know(12u);
        peer.send();
        CHECK(startSession());
        while (recomp_live_rollback_frame() < 16u) runFrame();
        if (left) peer.goodbye();
        else peer.goodbye(ENDED_MAGIC, 1u + RECOMP_LIVE_END_REWIND);
        const unsigned overlaysBefore = overlays;
        CHECK(recomp_kernel_profile_mutation_hook());
        const std::size_t sent = outbox.size();
        CHECK(overlays == overlaysBefore + (left ? 1u : 0u));
        // Another dump would log that the other side ended again.
        const std::string log = captureStderr([] { CHECK(recomp_kernel_profile_mutation_hook()); });
        CHECK(log.empty());
        CHECK(outbox.size() == sent && overlays == overlaysBefore + (left ? 1u : 0u));
        CHECK(!runFrame().ran && stops == 0u);
        CHECK(stats().fallback == (left ? RECOMP_NETPLAY_STATS_NONE : RECOMP_NETPLAY_STATS_FALLBACK));
        ends();
    }
}

// A failed desync check reports once per session (log, dump, D2SP, netplay card
// mark), keeps rollback running, and keeps later checks quiet.
static void testDesyncReportsOnceAndKeepsRollingBack()
{
    resetWorld();
    collectDumps();
    // Non-zero bytes inside own[] must be zeroed in the dumped spans so the file matches what was hashed.
    ram[0x00878390u] = 0x5au;
    ram[0x0087ae02u] = 0xa5u;
    peer.know(50u);
    peer.send();
    CHECK(startSession());
    while (recomp_live_rollback_frame() < 31u) runFrame();
    const std::uint64_t mine = frames[30].hash;
    // The other player's hash for frame 30 differs from this side's.
    peer.acks = sentPads();
    peer.know(80u);
    peer.send(30u, mine ^ 1u);
    Frame cont{};
    const std::string firstLog = captureStderr([&] { cont = runFrame(); });
    CHECK(cont.ran && stops == 0u);
    CHECK(recomp_live_rollback_active());
    CHECK(endedSent() == 0u && goodbyesSent() == 0u && playerLeaves.empty() && sessionEnds == 0u);
    CHECK(firstLog.find("desync at frame 30") != std::string::npos);
    // One D2SP burst (3 packets) for frame 30.
    std::uint32_t spanFrame = 0u;
    CHECK(spansSent(&spanFrame) == 3u && spanFrame == 30u);
    // One dump written with frames 1 and 30.
    const DumpHeader dump = checkOneDump(2u);
    CHECK(dump.reason == RECOMP_LIVE_END_DESYNC && dump.compared == 30u && dump.peerFrame == 30u);
    CHECK(dump.local == mine && dump.peerHash == (mine ^ 1u) && dump.current == 31u);
    // Netplay card marks DESYNC while rollback stays active with its live window.
    CHECK(stats().active && stats().fallback == RECOMP_NETPLAY_STATS_DESYNC &&
        stats().window == RECOMP_ROLLBACK_WINDOW);
    {
        RecompNetplayStatsSample s{};
        CHECK(recomp_netplay_session_stats(&s) && s.active && s.fallback == RECOMP_NETPLAY_STATS_DESYNC &&
            s.window == RECOMP_ROLLBACK_WINDOW);
    }

    // Peer's D2SP for frame 30 arrives while the session is still running: logged once.
    {
        const std::uint64_t peerSpans[RECOMP_NETPLAY_SPANS] = {11u, 22u, 33u, 44u, 55u, 66u};
        Packet packet(RECOMP_NETPLAY_SPANS_BYTES);
        packet.resize(recomp_netplay_encode_spans(peer.activeSessionId(), 30u, peerSpans, packet.data()));
        inbox.push_back(std::move(packet));
    }
    const std::string spanLog = captureStderr([] { runFrame(); });
    CHECK(boundNet->peer_span_frame == 30u && boundNet->peer_spans[0] == 11u && boundNet->peer_spans[3] == 44u);
    const std::string spansLine = "the other player's span hashes at frame 30:";
    const std::size_t spansAt = spanLog.find(spansLine);
    CHECK(spansAt != std::string::npos && spanLog.find(spansLine, spansAt + 1u) == std::string::npos);
    // None of the made-up peer spans match this side's hashes.
    CHECK(spanLog.find("; differing here: [0] [1] [2] [3] [4] [5]\n") != std::string::npos);

    // Later checks (frame 60 mismatch, frame 90 mismatch) stay quiet: no log, no dump, no second D2SP.
    collectDumps();
    while (recomp_live_rollback_active() && recomp_live_rollback_frame() < 61u) runFrame();
    peer.acks = sentPads();
    peer.know(110u);
    if (frames.size() > 60u) peer.send(60u, frames[60].hash ^ 1u);
    const std::string laterLog = captureStderr([&] {
        if (recomp_live_rollback_active()) runFrame();
        while (recomp_live_rollback_active() && recomp_live_rollback_frame() < 91u) runFrame();
        if (frames.size() > 90u) peer.send(90u, frames[90].hash ^ 1u);
        if (recomp_live_rollback_active()) runFrame();
    });
    CHECK(recomp_live_rollback_active());
    CHECK(laterLog.find("desync at frame") == std::string::npos);
    CHECK(spansSent() == 3u);
    CHECK(dumpsWritten().empty());
    CHECK(stats().active && stats().fallback == RECOMP_NETPLAY_STATS_DESYNC);

    // Rollback still runs the same pads and rewinds normally after a false desync.
    CHECK(acc() == expectedAcc(92u));

    // Normal end clears the card mark.
    recomp_live_request_stop();
    runFrame();
    peer.acks = sentPads();
    peer.send();
    CHECK(!runFrame().ran);
    CHECK(!stats().active && stats().fallback == RECOMP_NETPLAY_STATS_NONE);
    ends();
}

// Frame 1's check only reports: the fight goes on to frame 30's, which decides.
// A later peer-ended dump in the same second gets its own filename and does not overwrite frame 1's.
static void testSessionStartDesyncReportsOnly()
{
    resetWorld();
    collectDumps();
    peer.know(60u);
    peer.send();
    CHECK(startSession());
    while (recomp_live_rollback_frame() < 2u) runFrame();
    peer.send(1u, frames[1].hash ^ 1u);
    runFrames(2u);
    CHECK(recomp_live_rollback_active() && stops == 0u && endedSent() == 0u);
    std::uint32_t spanFrame = 0u;
    CHECK(spansSent(&spanFrame) == 3u && spanFrame == 1u);
    // The other side's span hashes of frame 1 arrive; the session goes on.
    {
        const std::uint64_t spans[RECOMP_NETPLAY_SPANS] = {1u, 2u, 3u, 4u};
        Packet packet(RECOMP_NETPLAY_SPANS_BYTES);
        packet.resize(recomp_netplay_encode_spans(peer.activeSessionId(), 1u, spans, packet.data()));
        inbox.push_back(std::move(packet));
    }
    runFrame();
    CHECK(recomp_live_rollback_active() && boundNet->peer_span_frame == 1u && boundNet->peer_spans[3] == 4u);
    while (recomp_live_rollback_frame() < 31u) runFrame();
    peer.send(30u, frames[30].hash);
    runFrames(2u);
    CHECK(recomp_live_rollback_active() && stops == 0u && endedSent() == 0u);
    peer.goodbye(ENDED_MAGIC, 1u + RECOMP_LIVE_END_REWIND);
    CHECK(!runFrame().ran && stops == 0u);
    std::vector<std::filesystem::path> files = dumpsWritten();
    std::sort(files.begin(), files.end());
    CHECK(files.size() == 2u);
    if (files.size() == 2u) {
        const DumpHeader first = readDumpHeader(files[0]);
        const DumpHeader second = readDumpHeader(files[1]);
        CHECK(first.ok && first.reason == RECOMP_LIVE_END_DESYNC && first.compared == 1u &&
            first.peerHash == (frames[1].hash ^ 1u) && first.records == 1u);
        CHECK(second.ok && second.reason == RECOMP_LIVE_END_PEER_ENDED && second.records == 2u);
        CHECK(files[1].filename().string().find("-f" + std::to_string(second.current) + "-") != std::string::npos);
    }
    std::error_code error;
    std::filesystem::remove_all(dumpFolder, error);
    ends();
}

// The other side's session failed, perhaps on a check this side never compared: this side's checks go too.
// Runs as player 1 (10.0.0.3 vs 10.0.0.2) so dump headers verify both player 0 (testDesyncHandsBack) and player 1.
static void testPeerEndedWritesDump()
{
    resetWorld();
    collectDumps();
    seedInputs = {0x11223344u, 0x55667788u, 0xaabbccddu, 42u, 7u};
    const std::uint32_t expectedId =
        recomp_netplay_session_id(seedInputs.key0, seedInputs.key1, seedInputs.token, seedInputs.match_seq, seedInputs.setup);
    pairLocal = 0x0300000au; // 10.0.0.3 against 10.0.0.2: player 1
    peer.know(60u);
    peer.send();
    CHECK(startSession());
    while (recomp_live_rollback_frame() < 32u) runFrame();
    // A newer runner says why its session failed; an older one's 4-byte goodbye still ends it.
    peer.goodbye(ENDED_MAGIC, 1u + RECOMP_LIVE_END_REWIND);
    CHECK(!runFrame().ran && stops == 0u);
    CHECK(boundNet != nullptr && boundNet->peer_end_reason == 1u + RECOMP_LIVE_END_REWIND);
    const DumpHeader dump = checkOneDump(2u, 1u);
    CHECK(dump.sessionId == expectedId && dump.reason == RECOMP_LIVE_END_PEER_ENDED &&
        dump.compared == 0u && dump.peerFrame == 0u);
    ends();
}

// A side late to its stop frame hears the other side's normal end first: it still runs the
// frames it has pads for and finishes at the stop frame, without a fallback card or a dump.
static void testPeerFinishedFirst()
{
    resetWorld();
    collectDumps();
    peer.know(14u);
    peer.send();
    CHECK(startSession());
    runFrames(12u);
    recomp_live_request_stop();
    runFrame(); // frame 13 carries the stop: the session stops at 14
    CHECK(recomp_live_rollback_frame() == 14u && recomp_live_rollback_active());
    // The ack of the last pad was lost; the other side's end stands in for it.
    peer.goodbye(ENDED_MAGIC, 0u);
    CHECK(!runFrame().ran && !recomp_live_rollback_active());
    CHECK(recomp_live_rollback_frame() == 14u && stats().fallback == RECOMP_NETPLAY_STATS_NONE && stops == 0u);
    ends();

    // The other side's stop, still some frames ahead.
    resetWorld();
    collectDumps();
    peer.know(21u);
    peer.session.local[20u].buttons |= RECOMP_LIVE_STOP_BUTTON;
    peer.send();
    CHECK(startSession());
    runFrames(12u);
    peer.goodbye(ENDED_MAGIC, 0u);
    unsigned ran = 0u;
    while (ran < 30u && runFrame().ran) ++ran;
    CHECK(recomp_live_rollback_frame() == 21u && !recomp_live_rollback_active());
    CHECK(stats().fallback == RECOMP_NETPLAY_STATS_NONE && stops == 0u);
    ends();
}

// Pause then Quit: the other side's normal end arrives while this side runs ahead on guesses.
// Nothing failed, so there is no dump, no fallback card and no goodbye back.
static void testPeerQuitWhileAhead()
{
    resetWorld();
    collectDumps();
    peer.know(20u);
    peer.send();
    CHECK(startSession());
    while (recomp_live_rollback_frame() < 24u) runFrame();
    peer.goodbye(ENDED_MAGIC, 0u);
    CHECK(!runFrame().ran && !recomp_live_rollback_active());
    CHECK(recomp_live_rollback_frame() == 24u && stops == 0u && sessionEnds == 1u);
    CHECK(!stats().active && stats().fallback == RECOMP_NETPLAY_STATS_NONE);
    CHECK(stats().banner == RECOMP_DESYNC_BANNER_OFF && !recomp_live_match_voided());
    CHECK(dumpsWritten().empty() && playerLeaves.empty() && endedSent() == 0u && goodbyesSent() == 0u);
    ends();
}

// A desync voids the match past its session's end, until the next match starts.
static void testDesyncVoidsMatchUntilNext()
{
    const auto desync = [] {
        resetWorld();
        peer.know(40u);
        peer.send();
        CHECK(startSession());
        while (recomp_live_rollback_frame() < 2u) runFrame();
        peer.send(1u, frames[1].hash ^ 1u); // frame 1 only reports
        while (recomp_live_rollback_frame() < 31u) runFrame();
        CHECK(!recomp_live_match_voided() && stats().banner == RECOMP_DESYNC_BANNER_OFF);
        peer.send(30u, frames[30].hash ^ 1u);
        runFrame();
        CHECK(stats().banner == RECOMP_DESYNC_BANNER_VOID && recomp_live_match_voided());
    };
    const auto end = [] {
        peer.goodbye(ENDED_MAGIC, 0u);
        while (runFrame().ran) {}
        CHECK(!recomp_live_rollback_active());
    };
    desync();
    recomp_live_match_started(); // not a new match while this one runs
    CHECK(recomp_live_match_voided());
    end();
    // The game's own lockstep shows the results: still the same match.
    CHECK(!stats().active && stats().banner == RECOMP_DESYNC_BANNER_VOID && recomp_live_match_voided());
    // Back in the lobby the banner goes, but the match stays void.
    ram[modeAddress] = 0u;
    CHECK(stats().banner == RECOMP_DESYNC_BANNER_OFF && recomp_live_match_voided());
    ram[modeAddress] = 5u;
    recomp_live_round_started(opponentIna);
    CHECK(stats().banner == RECOMP_DESYNC_BANNER_OFF && !recomp_live_match_voided());

    // A match that keeps the game's own lockstep starts clean too.
    desync();
    end();
    recomp_live_match_started();
    CHECK(stats().banner == RECOMP_DESYNC_BANNER_OFF && !recomp_live_match_voided());

    // A result already written stands, and the banner does not claim otherwise.
    desync();
    recomp_live_match_result_written();
    CHECK(!recomp_live_match_voided() && stats().banner == RECOMP_DESYNC_BANNER_ON);
    end();
    recomp_live_match_started();
    ends();
}

// Leaving a desynced online match clears the banner so a later offline fight does not
// show it, while keeping the ranking-void state until the next online match starts.
static void testDesyncBannerScopedToOnlineMatch()
{
    const auto startAndDesync = [] {
        resetWorld();
        peer.know(40u);
        peer.send();
        CHECK(startSession());
        while (recomp_live_rollback_frame() < 31u) runFrame();
        peer.send(30u, frames[30].hash ^ 1u);
        runFrame();
        CHECK(stats().banner == RECOMP_DESYNC_BANNER_VOID && recomp_live_match_voided());
        peer.goodbye(ENDED_MAGIC, 0u);
        while (runFrame().ran) {}
        CHECK(!recomp_live_rollback_active());
    };

    // Leaving via menus (stats polled in lobby/menus) -> entering offline Versus.
    startAndDesync();
    CHECK(stats().banner == RECOMP_DESYNC_BANNER_VOID && recomp_live_match_voided());
    ram[modeAddress] = 0u;
    CHECK(stats().banner == RECOMP_DESYNC_BANNER_OFF && recomp_live_match_voided());
    ram[modeAddress] = 5u; // offline Versus fight: no recomp_live_match_started()
    CHECK(stats().banner == RECOMP_DESYNC_BANNER_OFF && recomp_live_match_voided());
    recomp_live_match_started();
    CHECK(!recomp_live_match_voided());

    // Leaving via on_swap alone (without polling stats in menus) -> entering offline Versus.
    startAndDesync();
    ram[modeAddress] = 0u;
    recomp_netplay_session_on_swap();
    ram[modeAddress] = 5u;
    CHECK(stats().banner == RECOMP_DESYNC_BANNER_OFF && recomp_live_match_voided());
    recomp_live_match_started();
    CHECK(!recomp_live_match_voided());

    // A late desync check arriving in the tail after the fight is already left still voids
    // rankings without arming the banner for a subsequent offline fight.
    resetWorld();
    peer.know(40u);
    peer.send();
    CHECK(startSession());
    while (recomp_live_rollback_frame() < 31u) runFrame();
    peer.goodbye(ENDED_MAGIC, 0u);
    while (runFrame().ran) {}
    CHECK(!recomp_live_rollback_active() && !recomp_live_match_voided());
    ram[modeAddress] = 0u;
    peer.send(30u, frames[30].hash ^ 1u);
    recomp_netplay_session_on_swap();
    CHECK(recomp_live_match_voided());
    ram[modeAddress] = 5u;
    CHECK(stats().banner == RECOMP_DESYNC_BANNER_OFF && recomp_live_match_voided());
    recomp_live_match_started();
    ends();
}

// The connection drops as the match ends, so the other side's last ack never comes. This side
// has every pad it needs: it finishes after 2 s, and the connected opponent stays in the lobby.
static void testDropoutAtStopFrame()
{
    resetWorld();
    peer.know(14u);
    peer.send();
    CHECK(startSession());
    runFrames(12u);
    recomp_live_request_stop();
    runFrame(); // frame 13 carries the stop: the session stops at 14
    const auto began = clockNow;
    CHECK(!runFrame().ran && !recomp_live_rollback_active());
    const auto waited = clockNow - began;
    CHECK(waited > std::chrono::milliseconds(1900) && waited < std::chrono::seconds(4));
    CHECK(recomp_live_rollback_frame() == 14u && stats().fallback == RECOMP_NETPLAY_STATS_NONE && stops == 0u);
    CHECK(playerLeaves.empty() && hostNotifies.empty() && goodbyesSent() == 0u);
    ends();
}

// After a stall the other side's stop pad and its normal end arrive together, while this side
// has guessed past the stop: it rewinds to the stop frame first.
static void testPeerEndWaitsForRewind()
{
    resetWorld();
    collectDumps();
    peer.know(20u);
    peer.send();
    CHECK(startSession());
    while (recomp_live_rollback_frame() < 24u) runFrame();
    remoteChanges[20u] = static_cast<std::uint16_t>(neutral | RECOMP_LIVE_STOP_BUTTON);
    peer.know(21u);
    peer.acks = sentPads();
    peer.send();
    peer.goodbye(ENDED_MAGIC, 0u);
    const Frame rerun = runFrame();
    CHECK(rerun.ran && rerun.hidden && rerun.number == 20u && lockstepStops == 1u);
    CHECK(!runFrame().ran && !recomp_live_rollback_active());
    CHECK(recomp_live_rollback_frame() == 21u && stats().fallback == RECOMP_NETPLAY_STATS_NONE && stops == 0u);
    CHECK(dumpsWritten().empty());
    ends();
}

static void testPeerLeft()
{
    resetWorld();
    peer.know(30u);
    peer.send();
    CHECK(startSession());
    runFrames(5u);
    peer.goodbye();
    const unsigned overlaysBefore = overlays;
    const Frame ended = runFrame();
    CHECK(!ended.ran && stops == 0u);
    CHECK(!recomp_live_rollback_active());
    CHECK(overlays == overlaysBefore + 1u);
    // The other player left, but is missing from the session table: the game's own timer ends it.
    CHECK(leaveActionIna == opponentIna);
    CHECK(playerLeaves.empty() && hostNotifies.empty());
    CHECK(goodbyesSent() == 0u);
    CHECK(boundNet != nullptr && boundNet->peer_left);
    CHECK(stats().fallback == RECOMP_NETPLAY_STATS_NONE);
    ends();
}

/* The other player left: when this console is the host (or the slot-0 successor
   after the host dropped), it queues DOA2U's type-6 player-left datagram locally;
   when a 3rd player is the live host (or slot-0 successor), it forwards type 6
   over the network to that target so this client never hijacks hostship. An
   opponent already missing from the table (or with no live target) gets nothing. */
static void testPeerLeftHostAndClientDatagrams()
{
    constexpr std::uint64_t opponentXuid = 0x0009000000123456ull;
    constexpr std::uint32_t thirdHostIna = 0x0300000au;
    const RecompGameLiveLeave cases[] = {
        {RECOMP_GAME_LIVE_LEAVE_LOCAL, opponentXuid, 0u},            // host or slot-0 successor -> local type 6
        {RECOMP_GAME_LIVE_LEAVE_FORWARD, opponentXuid, thirdHostIna}, // 3+ player client -> forward type 6 to live host
        {RECOMP_GAME_LIVE_LEAVE_NONE, 0u, 0u},                       // opponent missing or migration in flight -> nothing
    };
    for (const RecompGameLiveLeave &c : cases) {
        resetWorld();
        leaveAction = c;
        peer.know(30u);
        peer.send();
        CHECK(startSession());
        runFrames(3u);
        peer.goodbye();
        const Frame ended = runFrame();
        CHECK(!ended.ran && stops == 0u && !recomp_live_rollback_active());
        CHECK(leaveActionIna == opponentIna);
        if (c.kind == RECOMP_GAME_LIVE_LEAVE_LOCAL) {
            CHECK(playerLeaves.size() == 1u && playerLeaves[0].virtualIna == opponentIna &&
                playerLeaves[0].xuid == opponentXuid);
            CHECK(hostNotifies.empty());
        } else if (c.kind == RECOMP_GAME_LIVE_LEAVE_FORWARD) {
            CHECK(playerLeaves.empty());
            CHECK(hostNotifies.size() == 1u && hostNotifies[0].virtualIna == c.target_ina &&
                hostNotifies[0].xuid == opponentXuid);
        } else {
            CHECK(playerLeaves.empty() && hostNotifies.empty());
        }
        ends();
    }
}

/* The game leaves the fight on this side alone: the session stops there, and once the tail
   has repeated the last pads it tells the other side its session ended (without leaving),
   so a peer still fighting does not wait out its timeout. */
static void testFightLeftTellsPeer()
{
    resetWorld();
    peer.know(60u);
    peer.send();
    CHECK(startSession());
    runFrames(5u);
    ram[modeAddress] = 0u; // the game left mode 5
    peer.acks = sentPads();
    peer.send();
    const unsigned before = sessionEnds;
    const Frame ended = runFrame();
    CHECK(!ended.ran && stops == 0u && !recomp_live_rollback_active());
    CHECK(sessionEnds == before + 1u);
    // Both players are still connected, and the goodbye waits behind the tail's pads.
    CHECK(playerLeaves.empty() && endedSent() == 0u && goodbyesSent() == 0u);
    recomp_netplay_session_on_swap();
    CHECK(endedSent() == 0u && unbinds == 0u);
    // Wait out finishLiveSession's 500 ms wall-clock tail so pumpLiveTail emits the ended notice and unbinds.
    advance(std::chrono::milliseconds(550));
    recomp_netplay_session_on_swap();
    CHECK(endedSent() == 3u && goodbyesSent() == 0u && unbinds == 0u);
    // The notice repeats for another half second, since one burst can be lost whole.
    for (int i = 0; i < 40 && unbinds == 0u; ++i) {
        advance(std::chrono::milliseconds(25));
        recomp_netplay_session_on_swap();
    }
    CHECK(endedSent() == 18u && goodbyesSent() == 0u && unbinds == 1u);
    ends();
}

/* Leaving mode 5 on a predicted frame must not stick if a rewind restores mode 5:
   the stop frame and tail goodbye are undone with the rewind, and the session continues. */
static void testPredictedFightLeftUndoneByRewind()
{
    resetWorld();
    remoteChanges[12u] = 0x4u;
    peer.know(12u);
    peer.send();
    CHECK(startSession());
    runFrames(12u); // frame 12 ran unconfirmed with mode == 5 saved in the ring
    CHECK(recomp_live_rollback_frame() == 13u && ram[modeAddress] == 5u);
    ram[modeAddress] = 0u; // predicted frame 12 left mode 5
    peer.know(20u);
    peer.acks = sentPads();
    peer.send();
    // Frontier 13 latches stop=13, then awaitFrontier rewinds to 12 (restoring mode==5) and clears stop.
    const Frame rewound = runFrame();
    CHECK(rewound.ran && rewound.hidden && rewound.number == 12u && ram[modeAddress] == 5u);
    runFrames(3u); // frame 13 and beyond run normally without stopping
    CHECK(recomp_live_rollback_active() && recomp_live_rollback_frame() >= 15u);
    CHECK(ram[modeAddress] == 5u && endedSent() == 0u && goodbyesSent() == 0u);
    peer.goodbye();
    runFrame();
    ends();
}

// The other side left the fight after frame 12 and sent no later pads. This side guessed past it:
// the rewind stops there too, instead of running on to the old frontier.
static void testFightLeftLearnedByRewind()
{
    resetWorld();
    remoteChanges[12u] = 0x4u;
    peer.know(12u);
    peer.send();
    CHECK(startSession());
    while (recomp_live_rollback_frame() < 16u) runFrame();
    peer.know(13u);
    peer.acks = sentPads();
    peer.send();
    peer.goodbye(ENDED_MAGIC, 0u);
    const Frame rerun = runFrame();
    CHECK(rerun.ran && rerun.hidden && rerun.number == 12u);
    ram[modeAddress] = 0u; // the true frame 12 left mode 5
    const std::string stopLog = captureStderr([] {
        CHECK(!runFrame().ran && !recomp_live_rollback_active());
    });
    CHECK(stopLog.find("(1 frames run again,") != std::string::npos);
    CHECK(restoredAfter.size() == 1u && restoredAfter[0] == 13u);
    CHECK(recomp_live_rollback_frame() == 13u && stats().fallback == RECOMP_NETPLAY_STATS_NONE);
    CHECK(playerLeaves.empty() && stops == 0u);
    ends();

    // A frame run again on another wrong guess leaves the fight: the next rewind undoes that stop.
    resetWorld();
    remoteChanges[12u] = 0x4u;
    remoteChanges[13u] = 0x8u;
    peer.know(12u);
    peer.send();
    CHECK(startSession());
    while (recomp_live_rollback_frame() < 16u) runFrame();
    peer.know(13u);
    peer.acks = sentPads();
    peer.send();
    runFrames(2u);
    CHECK(recomp_live_rollback_hidden() && recomp_live_rollback_frame() == 14u);
    ram[modeAddress] = 0u;
    peer.know(30u);
    peer.send();
    const Frame undone = runFrame();
    CHECK(undone.ran && undone.hidden && undone.number == 13u && ram[modeAddress] == 5u);
    // Undoing a provisional fight exit keeps the old frontier and replay log intact.
    CHECK(restoredAfter.empty());
    const Frame f14 = runFrame();
    CHECK(f14.ran && f14.hidden && f14.number == 14u);
    const Frame f15 = runFrame();
    CHECK(f15.ran && f15.hidden && f15.number == 15u);
    runFrames(2u);
    CHECK(recomp_live_rollback_frame() == 18u && acc() == expectedAcc(18u));
    CHECK(restoredAfter.empty());
    peer.goodbye();
    runFrame();
    ends();
}

static void testRematchResetsSession()
{
    resetWorld();
    remoteChanges[12u] = 0x2u;
    peer.know(12u);
    peer.send();
    const std::uint32_t firstSession = stats().session;
    CHECK(startSession());
    CHECK(stats().session == firstSession + 1u);
    while (recomp_live_rollback_frame() < 16u) runFrame();
    peer.know(60u);
    peer.send();
    runFrames(5u);
    CHECK(stats().rewinds == 1u && stats().rewound == 4u);
    // Through frame 30 of this match: its check matches the other player's.
    while (recomp_live_rollback_frame() < 31u) runFrame();
    peer.send(30u, frames.back().hash);
    runFrames(2u);
    CHECK(recomp_live_rollback_active() && stops == 0u);
    CHECK(boundNet->check_count == 2u); // frames 1 and 30
    peer.goodbye();
    runFrame();
    CHECK(!recomp_live_rollback_active());

    // The rematch's round start supersedes the last fight's tail.
    resetWorld();
    peer.know(60u);
    peer.send();
    CHECK(startSession());
    // Per-match counters, checks, pacing and phase start over.
    CHECK(stats().session == firstSession + 2u);
    CHECK(stats().rewinds == 0u && stats().rewound == 0u && stats().window == 0u);
    CHECK(boundNet->check_count == 0u && boundNet->peer_check_frame == 0u && !boundNet->peer_left);
    CHECK(sessionBegins == 1u && binds == 1u && batchResets == 1u);

    while (recomp_live_rollback_frame() < 31u) runFrame();
    // The last match's final comparison was of frame 30 too; this match's still compares and reports once.
    peer.send(30u, frames.back().hash ^ 1u);
    const Frame cont = runFrame();
    CHECK(cont.ran && stops == 0u && recomp_live_rollback_active());
    CHECK(spansSent() == 3u && stats().fallback == RECOMP_NETPLAY_STATS_DESYNC);
    peer.goodbye();
    runFrame();
    ends();
}

static void testRumbleFlushesAtSessionEnd()
{
    resetWorld();
    remoteChanges[12u] = 0x2u;
    peer.know(12u);
    peer.send();
    CHECK(startSession());
    while (recomp_live_rollback_frame() < 16u) runFrame();
    // The other player's real pads arrive, so frames 12..15 run again hidden.
    peer.know(60u);
    peer.send();
    runFrames(4u);
    CHECK(recomp_live_rollback_hidden());
    vibrations.clear();
    recomp_netplay_session_set_vibration(0u, 6u, 7u);
    CHECK(vibrations.empty());
    // The other player leaves at the frontier: the last hidden motor write still reaches the pad.
    peer.goodbye();
    const Frame last = runFrame();
    CHECK(!last.ran && stops == 0u);
    CHECK(!recomp_live_rollback_active());
    CHECK(vibrations.size() == 1u && vibrations[0].port == 0u && vibrations[0].left == 6u && vibrations[0].right == 7u);
    ends();
}

static void testSocketWakeup()
{
    resetWorld();
    // Frame 0 is lockstep and waits for the other player's pads. Its first packet arrives during that wait.
    arrival = [] {
        peer.know(60u);
        peer.send();
    };
    const unsigned waits = waitReadableCalls;
    const unsigned sleeps = sleepCalls;
    CHECK(startSession());
    // The wait asked the socket once, woke on the packet, and no timed pacing sleep ran.
    CHECK(waitReadableCalls == waits + 1u && sleepCalls == sleeps);
    CHECK(recomp_live_rollback_active() && recomp_live_rollback_frame() == 1u);
    peer.goodbye();
    runFrame();
    ends();
}

// While awaitFrontier waits on a stalled opponent (e.g. NAT rebind), the Live client keeps pumping so
// heartbeats and relogon still run.
static void testWaitPumpsLiveClient()
{
    resetWorld();
    livePumps = 0u;
    static std::chrono::steady_clock::time_point waitStart;
    waitStart = clockNow;
    static void (*deliver)();
    deliver = [] {
        // Not on a clock of its own: a slow start could use that up before the wait begins.
        if (livePumps != 0u || clockNow - waitStart >= std::chrono::seconds(3)) {
            peer.know(60u);
            peer.send();
            return;
        }
        recomp_d3d_sleep_until(std::chrono::duration_cast<std::chrono::nanoseconds>(
            (clockNow + std::chrono::milliseconds(20)).time_since_epoch()).count());
        arrival = deliver;
    };
    arrival = deliver;
    CHECK(startSession());
    CHECK(livePumps >= 1u);
    peer.goodbye();
    runFrame();
    ends();
}

// A session to its window, with PC SETTINGS' choice and RECOMP_ROLLBACK_DELAY set; returns the stats it shows there.
static RecompNetplayStatsSample sessionAtWindow(unsigned choice, const char *env)
{
    resetWorld();
    setRollbackDelayEnv(env);
    recomp_netplay_session_set_delay_choice(choice);
    peer.know(60u);
    peer.send();
    CHECK(startSession());
    // A 1 s round trip: Auto picks its maximum (RECOMP_ROLLBACK_WINDOW) whatever the hidden budget.
    boundNet->rtt_known = true;
    boundNet->rtt_ms = 1000u;
    runFrames(12u); // the window opens at frame 10, and the delay is chosen then
    const RecompNetplayStatsSample sample = stats();
    peer.goodbye();
    runFrame();
    ends();
    return sample;
}

// Online Live pages run on the frame clock; outside a fight each frame still waits on the 60 Hz grid.
static void testOnlinePagesPaced()
{
    resetWorld();
    const unsigned sleeps = sleepCalls;
    runFrame();
    CHECK(sleepCalls == sleeps); // offline the free-running clock paces the guest
    frameClock = true;
    runFrame();
    CHECK(sleepCalls == sleeps && !frameLate); // the first online frame starts the grid
    // The presenter hears whether the game keeps the grid: here it falls behind, then catches up.
    advance(std::chrono::milliseconds(60));
    runFrame();
    CHECK(sleepCalls == sleeps + 1u && !recomp_live_rollback_active());
    CHECK(frameLate);
    runFrames(5u);
    CHECK(!frameLate);
    frameClock = false;
}

// A logon, a match's start and its end each start the 60 Hz grid afresh: the time since the last
// paced frame is not a hitch to catch up on.
static void testGridStartsAfresh()
{
    using namespace std::chrono;
    static constexpr nanoseconds slot(1000000000 / 60);
    // The first online frame is on time, and the next one waits for the slot after it.
    const auto startsAfresh = [] {
        const long long began = duration_cast<nanoseconds>(clockNow.time_since_epoch()).count();
        frameLate = true;
        runFrame();
        const long long afterFirst = duration_cast<nanoseconds>(clockNow.time_since_epoch()).count();
        CHECK(!frameLate);
        runFrame();
        CHECK(sleptUntil >= began + slot.count() && sleptUntil <= afterFirst + 2 * slot.count());
    };
    resetWorld();
    frameClock = false;
    runFrame(); // clear any anchor left ahead by an earlier test
    frameClock = true;
    startsAfresh();
    // Offline for a while, then online again.
    frameClock = false;
    runFrame();
    advance(milliseconds(200));
    frameClock = true;
    startsAfresh();

    peer.know(60u);
    peer.send();
    frameLate = true;
    const auto began = clockNow;
    CHECK(startSession());
    CHECK(!frameLate);
    runFrames(2u);
    CHECK(clockNow - began >= 2 * slot); // frames 1 and 2 each waited for their slot
    runFrames(3u);
    frameLate = true;
    peer.goodbye();
    CHECK(!runFrame().ran);
    CHECK(!frameLate); // cleared before the first post-session PRESENT runs dropsFlip()
    startsAfresh();
    frameClock = false;
    ends();
}

// A fight's frame that starts late tells the presenter so, until the game is back on its grid.
static void testLateFrameReported()
{
    resetWorld();
    peer.know(60u);
    peer.send();
    CHECK(startSession());
    runFrames(10u);
    CHECK(!frameLate);
    advance(std::chrono::milliseconds(60));
    runFrame();
    CHECK(frameLate);
    runFrames(5u);
    CHECK(!frameLate);
    peer.goodbye();
    runFrame();
    ends();
}

static void testInputDelayChoice()
{
    // The PC SETTINGS choice holds unless RECOMP_ROLLBACK_DELAY is set; choice 0 is Auto.
    CHECK(sessionAtWindow(3u, nullptr).delay == 2u);
    CHECK(sessionAtWindow(3u, "0").delay == 0u);
    CHECK(sessionAtWindow(0u, nullptr).delay == RECOMP_ROLLBACK_WINDOW);
    setRollbackDelayEnv("0");
    recomp_netplay_session_set_delay_choice(0u);
}

static void testNetplayStats()
{
    resetWorld();
    peer.know(60u);
    peer.send();
    CHECK(startSession());
    boundNet->rtt_jitter_ms = 7u;
    CHECK(stats().jitter_ms == 7u && !stats().relay);
    relayOn = true;
    CHECK(stats().relay);
    relayOn = false;
    peer.goodbye();
    runFrame();
    ends();
}

// After a real desync, the other side sees the last KO first and asks for
// the stop while this side's round is still live and predicted ahead. This side rewinds to
// the stop frame, resets its lockstep, and ends right after it with no freeze and no leave.
static void testRealDesyncStopLearnedByRewind()
{
    resetWorld();
    peer.know(40u);
    peer.send();
    CHECK(startSession());
    while (recomp_live_rollback_frame() < 31u) runFrame();
    // Real desync at frame 30: reported once, session stays running.
    peer.send(30u, frames[30].hash ^ 1u);
    CHECK(runFrame().ran && recomp_live_rollback_active());
    CHECK(stats().fallback == RECOMP_NETPLAY_STATS_DESYNC);

    // This side's round is still live (window == 8) and predicts frames 40..43.
    while (recomp_live_rollback_active() && recomp_live_rollback_frame() < 44u) runFrame();
    CHECK(stats().window == RECOMP_ROLLBACK_WINDOW);
    // The peer saw the last KO on its screen and sent the stop on frame 40, stopping at 41
    // (never sending pads past 40).
    remoteChanges[40u] = static_cast<std::uint16_t>(neutral | RECOMP_LIVE_STOP_BUTTON);
    peer.know(41u);
    peer.acks = sentPads();
    peer.send();

    // First frame rewinds to 40 and runs it hidden with the stop bit; lockstep resets once.
    const Frame rerun = runFrame();
    CHECK(rerun.ran && rerun.hidden && rerun.number == 40u);
    CHECK(lockstepStops == 1u);
    // Next frame ends immediately at 41 instead of replaying 41..43 or hanging for pads 41+.
    const Frame stopped = runFrame();
    CHECK(!stopped.ran && !recomp_live_rollback_active());
    CHECK(recomp_live_rollback_frame() == 41u);
    CHECK(lockstepStops == 1u && playerLeaves.empty() && goodbyesSent() == 0u && stops == 0u);
    CHECK(stats().fallback == RECOMP_NETPLAY_STATS_NONE);
    ends();
}

// A 2.3 s stall with a closed window (between rounds) past frame 60 must survive
// inside the 15 s grace and show a truthful countdown instead of ending silently at 2 s.
static void testClosedWindowStallUsesFullGrace()
{
    resetWorld();
    roundLive = false;
    peer.know(50u);
    peer.send();
    CHECK(startSession());
    while (recomp_live_rollback_frame() < 40u) runFrame();
    peer.acks = sentPads();
    peer.know(70u);
    peer.send();
    while (recomp_live_rollback_frame() < 70u) runFrame();
    CHECK(stats().window == 0u);

    // Resume after 2.3 s (past the old 2 s cutoff, inside the 15 s grace).
    arrivalAt = clockNow + std::chrono::milliseconds(2300);
    arrival = [] {
        peer.know(80u);
        peer.acks = sentPads();
        peer.send();
    };
    const Frame resumedFrame = runFrame();
    CHECK(resumedFrame.ran && resumedFrame.number == 70u && recomp_live_rollback_active());
    CHECK(endedSent() == 0u && goodbyesSent() == 0u && playerLeaves.empty());
    bool sawCountdown = false;
    for (const std::string &t : overlayTexts)
        if (t.find("ENDING THE SESSION IN 14 S") != std::string::npos ||
            t.find("ENDING THE SESSION IN 13 S") != std::string::npos)
            sawCountdown = true;
    CHECK(sawCountdown && !noticeUp); // the resumed fight takes the panel down
    peer.goodbye();
    runFrame();
    ends();
}

// The stop frame is hashed and confirmed before the session ends, and checks
// arriving during the half-second tail are still compared.
static void testStopFrameHashedAndComparedInTail()
{
    resetWorld();
    collectDumps();
    peer.know(60u);
    peer.send();
    CHECK(startSession());
    while (recomp_live_rollback_frame() < 31u) runFrame();
    peer.send(30u, frames[30].hash);
    runFrame(); // frame 31: frame 30 matched
    // Forced divergence at frame 32, after the last periodic check (frame 30).
    ram[0x0087ae54u] ^= 1u;
    runFrames(2u); // frames 32 and 33
    CHECK(recomp_live_rollback_frame() == 34u);
    recomp_live_request_stop();
    runFrame(); // frame 34 carries the stop -> session stops at 35
    peer.acks = sentPads();
    peer.send();
    const Frame ended = runFrame();
    CHECK(!ended.ran && !recomp_live_rollback_active());
    CHECK(recomp_live_rollback_frame() == 35u);
    // Frame 35 was hashed and confirmed before finishLiveSession.
    const std::uint32_t newestSlot = (boundNet->check_count + RECOMP_NETPLAY_CHECKS - 1u) % RECOMP_NETPLAY_CHECKS;
    CHECK(boundNet->check_count >= 3u && boundNet->check_frames[newestSlot] == 35u);
    const std::uint64_t mine35 = boundNet->check_hashes[newestSlot];
    CHECK(mine35 != 0u);

    // Peer's mismatched hash for stop frame 35 arrives during the 500 ms tail.
    peer.send(35u, mine35 ^ 1u);
    const std::string tailLog = captureStderr([] { recomp_netplay_session_on_swap(); });
    CHECK(tailLog.find("desync at frame 35") != std::string::npos);
    std::uint32_t spanFrame = 0u;
    CHECK(spansSent(&spanFrame) == 3u && spanFrame == 35u);
    const DumpHeader dump = checkOneDump(3u); // frames 1, 30, 35
    CHECK(dump.reason == RECOMP_LIVE_END_DESYNC && dump.compared == 35u && dump.peerFrame == 35u);
    // Later tail swaps stay quiet.
    const std::string repeatLog = captureStderr([] { recomp_netplay_session_on_swap(); });
    CHECK(repeatLog.find("desync at frame 35") == std::string::npos);
    CHECK(spansSent() == 3u);
    ends();
}

// In the frame that carries the stop, only a side still in the match counts a lockstep
// batch, so the last check leaves the count out.
static std::uint64_t stopFrameHash(std::uint8_t batch)
{
    resetWorld();
    peer.know(60u);
    peer.send();
    CHECK(startSession());
    runFrames(5u);
    recomp_live_request_stop();
    runFrame();
    ram[0x00f0a560u] = batch;
    peer.acks = sentPads();
    peer.send();
    CHECK(!runFrame().ran && !recomp_live_rollback_active());
    const std::uint32_t newestSlot = (boundNet->check_count + RECOMP_NETPLAY_CHECKS - 1u) % RECOMP_NETPLAY_CHECKS;
    CHECK(boundNet->check_frames[newestSlot] == recomp_live_rollback_frame());
    const std::uint64_t hash = boundNet->check_hashes[newestSlot];
    ends();
    return hash;
}

static void testStopFrameLeavesBatchOut()
{
    CHECK(stopFrameHash(0u) == stopFrameHash(1u));
}

// After a rewind that fails, s.frame stays at the frontier (where RAM still is)
// instead of counting from the older rewind target.
static bool refuseRewindModule;
static void dummyModuleSave(void *) {}
static void dummyModuleRestore(const void *) {}
static bool dummyModuleRestorable(const void *, std::size_t) { return !refuseRewindModule; }

static void testFailedRewindKeepsFrontierFrame()
{
    resetWorld();
    refuseRewindModule = false;
    const RecompSyncTestModule mod{"test_refuse", 1u, dummyModuleSave, dummyModuleRestore, nullptr,
        dummyModuleRestorable, false, nullptr, nullptr};
    recomp_synctest_set_modules(&mod, 1u);

    remoteChanges[12u] = 0x2u;
    peer.know(12u);
    peer.send();
    CHECK(startSession());
    while (recomp_live_rollback_frame() < 16u) runFrame();

    refuseRewindModule = true;
    peer.know(60u);
    peer.send();
    Frame failed{};
    const std::string log = captureStderr([&] { failed = runFrame(); });
    CHECK(!failed.ran && !recomp_live_rollback_active());
    CHECK(recomp_live_rollback_frame() == 16u);
    CHECK(log.find("frame 16 reached") != std::string::npos);
    CHECK(log.find("frame 12 reached") == std::string::npos);
    CHECK(endedReason() == 1u + RECOMP_LIVE_END_REWIND);
    CHECK(stats().fallback == RECOMP_NETPLAY_STATS_FALLBACK);
    // Tail packet reports frame 16, not 12.
    outbox.clear();
    recomp_netplay_session_on_swap();
    std::uint32_t tailFrame = 0u;
    for (const Packet &p : outbox)
        if (p.size() >= RECOMP_NETPLAY_HEADER_BYTES && get32(p.data()) == MAGIC) tailFrame = get32(p.data() + 4);
    CHECK(tailFrame == 16u);

    refuseRewindModule = false;
    recomp_synctest_set_modules(nullptr, 0u);
    ends();
}

// If the game asked to stop its lockstep and the session ends before the stop
// frame runs (even after stopPending was already cleared onto a queued pad), finishLiveSession
// calls the game's own request (0x293980) and never 0x2936a0.
static void testStopRequestDeliveredWhenSessionEndsEarly()
{
    // Case 1: stop request was already stamped onto a future pad (delay > 0 cleared stopPending),
    // then the peer ends the session before that stop frame executes.
    resetWorld();
    setRollbackDelayEnv("2");
    peer.know(60u);
    peer.send();
    CHECK(startSession());
    while (recomp_live_rollback_frame() < 11u) runFrame(); // window opens at 10 -> chooseDelay picks 2
    roundLive = false;
    runFrame(); // frame 11: window closes while delay 2 stays active
    CHECK(recomp_live_rollback_frame() == 12u && stats().delay == 2u);
    recomp_live_request_stop();
    runFrame(); // frame 12: stamps RECOMP_LIVE_STOP_BUTTON onto pad 14 and clears stopPending
    std::uint16_t pad14 = 0u;
    CHECK(sentPad(14u, &pad14) && (pad14 & RECOMP_LIVE_STOP_BUTTON) != 0u);
    CHECK(lockstepStops == 0u && lockstepStopRequests == 0u);
    // Session ends at frame 13 before frame 14 runs.
    peer.goodbye(ENDED_MAGIC, 1u + RECOMP_LIVE_END_REWIND);
    CHECK(!runFrame().ran && !recomp_live_rollback_active());
    CHECK(lockstepStopRequests == 1u && lockstepStops == 0u);
    setRollbackDelayEnv("0");
    ends();

    // Case 2: stop request still pending (not even stamped on a pad yet) when session ends early.
    resetWorld();
    peer.know(60u);
    peer.send();
    CHECK(startSession());
    runFrames(5u);
    recomp_live_request_stop();
    peer.goodbye(ENDED_MAGIC, 1u + RECOMP_LIVE_END_REWIND);
    CHECK(!runFrame().ran && !recomp_live_rollback_active());
    CHECK(lockstepStopRequests == 1u && lockstepStops == 0u);
    ends();

    // Case 3: when no stop was requested, an early end does NOT call 0x293980.
    resetWorld();
    peer.know(60u);
    peer.send();
    CHECK(startSession());
    runFrames(5u);
    peer.goodbye(ENDED_MAGIC, 1u + RECOMP_LIVE_END_REWIND);
    CHECK(!runFrame().ran && !recomp_live_rollback_active());
    CHECK(lockstepStopRequests == 0u && lockstepStops == 0u);
    ends();
}

// Session id comes from the shared seed inputs (excluding batch); wrong-session
// packets are ignored without counting as contact, and desync dumps record the session id.
static void testSessionIdFiltersStalePackets()
{
    resetWorld();
    seedInputs = {0x11223344u, 0x55667788u, 0xaabbccddu, 42u /* per-side batch ignored */, 7u};
    const std::uint32_t expectedId =
        recomp_netplay_session_id(seedInputs.key0, seedInputs.key1, seedInputs.token, seedInputs.match_seq, seedInputs.setup);
    // Stale packets from another match sit in the inbox when the session starts.
    peer.customSessionId = true;
    // So do one whose console loaded another fight: this side never runs frame 0 with it.
    peer.net.session_id = recomp_netplay_session_id(seedInputs.key0, seedInputs.key1, seedInputs.token,
        seedInputs.match_seq, seedInputs.setup ^ 1u);
    CHECK(peer.net.session_id != expectedId);
    peer.know(10u);
    peer.send();
    peer.goodbye(GOODBYE_MAGIC);
    peer.goodbye(ENDED_MAGIC, 1u + RECOMP_LIVE_END_REWIND);
    // Honest peer arrives during the wait with the matching session id.
    arrival = [] {
        CHECK(recomp_live_rollback_frame() == 0u && !boundNet->peer_seen);
        peer.customSessionId = false;
        peer.know(60u);
        peer.send();
    };
    CHECK(startSession());
    CHECK(recomp_live_rollback_active() && boundNet != nullptr && boundNet->session_id == expectedId);
    CHECK(!boundNet->peer_left && !boundNet->peer_ended);
    // A wrong-session goodbye mid-fight is ignored too.
    peer.customSessionId = true;
    peer.net.session_id = expectedId ^ 0xffu;
    peer.goodbye(GOODBYE_MAGIC);
    peer.goodbye(ENDED_MAGIC, 1u + RECOMP_LIVE_END_SAVE);
    peer.customSessionId = false;
    runFrames(2u);
    CHECK(recomp_live_rollback_active() && !boundNet->peer_left && !boundNet->peer_ended);
    peer.goodbye();
    runFrame();
    ends();
}

// Snapshot-ring allocation failure at startup must still wait for matching-session
// contact before falling back to lockstep, so differing setups remain blocked until
// the connection timeout ends the match.
static void testRingInitFailureRequiresMatchingSession()
{
    const RecompSyncTestModule huge{"test_huge", SIZE_MAX / 2u, dummyModuleSave, dummyModuleRestore, nullptr,
        nullptr, false, nullptr, nullptr};
    constexpr RecompGameLiveLeave localLeave{RECOMP_GAME_LIVE_LEAVE_LOCAL, 0x0009000000123456ull, 0u};

    // Case 1: different setup hash -> wrong-session packets ignored, blocked until 15 s timeout ends the match.
    resetWorld();
    leaveAction = localLeave;
    seedInputs = {0x11223344u, 0x55667788u, 0xaabbccddu, 42u, 7u, 0x12345678u};
    peer.customSessionId = true;
    peer.net.session_id = recomp_netplay_session_id(seedInputs.key0, seedInputs.key1, seedInputs.token,
        seedInputs.match_seq, seedInputs.setup ^ 1u);
    peer.know(10u);
    peer.send();
    recomp_synctest_set_modules(&huge, 1u);
    const auto began = clockNow;
    CHECK(!startSession());
    CHECK(!recomp_live_rollback_active());
    CHECK(boundNet != nullptr && !boundNet->peer_seen);
    CHECK(clockNow - began > std::chrono::seconds(15));
    CHECK(playerLeaves.size() == 1u);
    CHECK(stats().fallback == RECOMP_NETPLAY_STATS_NONE);
    recomp_synctest_set_modules(nullptr, 0u);
    ends();

    // Case 2: matching setup hash -> contact confirms compatibility, then falls back to lockstep cleanly.
    resetWorld();
    leaveAction = localLeave;
    seedInputs = {0x11223344u, 0x55667788u, 0xaabbccddu, 42u, 7u, 0x12345678u};
    peer.know(10u);
    peer.send();
    recomp_synctest_set_modules(&huge, 1u);
    const auto beganMatch = clockNow;
    CHECK(!startSession());
    CHECK(!recomp_live_rollback_active());
    CHECK(boundNet != nullptr && boundNet->peer_seen);
    CHECK(clockNow - beganMatch < std::chrono::seconds(1));
    CHECK(playerLeaves.empty());
    CHECK(endedReason() == 1u + RECOMP_LIVE_END_REWIND);
    CHECK(stats().fallback == RECOMP_NETPLAY_STATS_FALLBACK);
    recomp_synctest_set_modules(nullptr, 0u);
    ends();
}

// chooseDelay uses the OTHER side's reported hidden-frame budget (default 2 until
// received), never this side's own budget.
static void testChooseDelayUsesPeerBudget()
{
    auto delayForPeerBudget = [](std::uint8_t peerBudget) {
        resetWorld();
        setRollbackDelayEnv(nullptr);
        recomp_netplay_session_set_delay_choice(0u);
        peer.net.local_budget = peerBudget;
        peer.know(60u);
        peer.send();
        CHECK(startSession());
        boundNet->rtt_known = true;
        boundNet->rtt_ms = 100u;
        boundNet->rtt_jitter_ms = 0u;
        runFrames(12u); // window opens at frame 10 -> chooseDelay runs
        const std::uint32_t chosen = stats().delay;
        peer.goodbye();
        runFrame();
        ends();
        return chosen;
    };
    // At 100 ms RTT (predicted = 4): peer budget 1 -> delay 3; peer budget 2 -> delay 2; peer budget 4 -> delay 0.
    CHECK(delayForPeerBudget(1u) == 3u);
    CHECK(delayForPeerBudget(2u) == 2u);
    CHECK(delayForPeerBudget(4u) == 0u);
    setRollbackDelayEnv("0");
}

// A quick tap pressed and released during the delay-drop gap at a window
// opening (lockstep delay 4 -> live delay 1) still reaches the next queued pad.
static void testGapTapSurvivesDelayDrop()
{
    resetWorld();
    activePad = 1u; // non-zero port so localPad reads hostSampleButtons via recomp_input_host_sample
    setRollbackDelayEnv("1");
    RecompNetplaySessionHost nonScripted = testHost;
    nonScripted.scriptedInput = false;
    recomp_netplay_session_init(nonScripted);
    peer.know(60u);
    peer.send();
    CHECK(startSession());
    // Lockstep delay for 100 ms RTT is 4 frames; frames 0..9 queue up to pad 13 (local_count = 14).
    boundNet->rtt_known = true;
    boundNet->rtt_ms = 100u;
    hostSampleButtons = 0x0001u; // already held before the gap
    while (recomp_live_rollback_frame() < 10u) runFrame();
    CHECK(sentPads() == 14u);
    // Window opens at frame 10 with live delay 1 -> frames 10, 11, 12 are in the drain gap.
    hostSampleButtons = 0x0004u; // newly pressed in frame 10, released held 0x0001
    runFrame(); // frame 10
    hostSampleButtons = 0x0000u; // released in frame 11
    runFrame(); // frame 11
    runFrame(); // frame 12
    // Frame 13 reads pad 14: newly pressed 0x0004 must appear, released held 0x0001 must not.
    runFrame(); // frame 13 -> queues pad 14
    std::uint16_t pad14 = 0u;
    CHECK(sentPad(14u, &pad14) && pad14 == 0x0004u);
    // The local pad unplugged: the stats report it, and the keyboard plays from whichever port it is on.
    RecompNetplayStatsSample stats;
    CHECK(recomp_netplay_session_stats(&stats) && stats.pad_connected && stats.pad_in_use && hostSamplePort == 1u);
    hostPadInUse = false;
    CHECK(recomp_netplay_session_stats(&stats) && stats.pad_connected && !stats.pad_in_use);
    hostPadInUse = true;
    const std::vector<std::uint8_t> ramBefore(ram, ram + RECOMP_XBOX_RAM_SIZE);
    hostPadConnected = false;
    CHECK(recomp_netplay_session_stats(&stats) && !stats.pad_connected && !stats.pad_in_use &&
        std::memcmp(ram, ramBefore.data(), ramBefore.size()) == 0);
    runFrame();
    CHECK(hostSamplePort == hostKeyboardPort);
    hostPadConnected = true;
    runFrame();
    CHECK(hostSamplePort == 1u);
    hostPadConnected = false;
    // Lockstep handback preserves host-side keyboard fallback on the local port until pad reconnect or fight exit.
    hostSampleButtons = 0x0008u;
    peer.goodbye(ENDED_MAGIC, 1u + RECOMP_LIVE_END_REWIND);
    CHECK(!runFrame().ran && !recomp_live_rollback_active());
    CHECK(recomp_netplay_session_stats(&stats) && stats.fallback == RECOMP_NETPLAY_STATS_FALLBACK);
    RecompInputGamepad fallbackPad{};
    bool fallbackPresent = false;
    hostSamplePort = 99u;
    CHECK(recomp_netplay_session_pad(1u, &fallbackPad, &fallbackPresent) && fallbackPresent &&
        hostSamplePort == hostKeyboardPort && fallbackPad.buttons == 0x0008u);
    CHECK(!recomp_netplay_session_pad(0u, &fallbackPad, &fallbackPresent));
    hostPadConnected = true;
    CHECK(!recomp_netplay_session_pad(1u, &fallbackPad, &fallbackPresent));
    hostPadConnected = false;
    ram[modeAddress] = 0u;
    CHECK(!recomp_netplay_session_pad(1u, &fallbackPad, &fallbackPresent));
    hostPadConnected = true;
    ends();
    recomp_netplay_session_init(testHost);
    setRollbackDelayEnv("0");
}

// At a KO the window closes a frame at a time once the other player's pads prove the
// round is over, with this side's pads already going out at the lockstep delay.
static void testRoundEndClosesWindowByOne()
{
    resetWorld();
    peer.know(40u);
    peer.send();
    CHECK(startSession());
    while (recomp_live_rollback_frame() < 42u) runFrame(); // frames 40 and 41 ran on a guess
    boundNet->rtt_known = true;
    boundNet->rtt_ms = 100u;
    CHECK(stats().window == RECOMP_ROLLBACK_WINDOW && sentPads() == 42u);
    // The guess may be wrong, so nothing changes yet and no pad is given away.
    roundLive = false;
    runFrame(); // frame 42
    CHECK(stats().window == RECOMP_ROLLBACK_WINDOW && sentPads() == 43u);
    peer.acks = 43u;
    peer.know(80u);
    peer.send();
    runFrame(); // frame 43 hears the pads through frame 79
    boundNet->rtt_ms = 100u;
    // Proven: 7 at frame 44, down to 0 at frame 51. The lockstep delay for 100 ms is 4 frames.
    for (std::uint32_t frame = 44u; frame <= 51u; ++frame) {
        const Frame shown = runFrame();
        CHECK(shown.ran && !shown.hidden && shown.number == frame);
        CHECK(stats().window == 51u - frame && sentPads() == frame + 5u);
    }
    runFrame();
    CHECK(stats().window == 0u);
    CHECK(acc() == expectedAcc(53u));
    // The next round opens it whole.
    roundLive = true;
    runFrame();
    CHECK(stats().window == RECOMP_ROLLBACK_WINDOW);
    peer.goodbye();
    runFrame();
    ends();
}

// A KO that only a wrong guess made leaves the window and this side's input alone.
static void testGuessedRoundEndKeepsWindow()
{
    resetWorld();
    remoteChanges[41u] = 0x8u;
    peer.know(40u);
    peer.send();
    CHECK(startSession());
    while (recomp_live_rollback_frame() < 42u) runFrame();
    boundNet->rtt_known = true;
    boundNet->rtt_ms = 100u;
    roundLive = false; // frame 41 ran with a guessed pad and ended the round
    runFrames(2u);
    CHECK(stats().window == RECOMP_ROLLBACK_WINDOW && sentPads() == 44u);
    peer.acks = 44u;
    peer.know(80u);
    peer.send();
    roundLive = true; // the frames run again with the true pads
    const Frame rerun = runFrame();
    CHECK(rerun.hidden && rerun.number == 41u);
    while (recomp_live_rollback_frame() < 46u) runFrame();
    CHECK(stats().window == RECOMP_ROLLBACK_WINDOW && sentPads() == 46u);
    CHECK(acc() == expectedAcc(46u));
    peer.goodbye();
    runFrame();
    ends();
}

// The budget byte in this side's newest packet.
static unsigned sentBudget()
{
    for (auto it = outbox.rbegin(); it != outbox.rend(); ++it)
        if (it->size() >= RECOMP_NETPLAY_HEADER_BYTES && get32(it->data()) == MAGIC) return (*it)[38];
    return 0u;
}

// Every packet emitted for the same session frame carries the same budget byte,
// and decoding outbox in forward or reversed order lands on the highest frame's budget.
static void checkSameFrameBudgetsStable()
{
    std::map<std::uint32_t, std::uint8_t> byFrame;
    std::uint32_t maxLocal = 0u;
    std::vector<const Packet *> dataPackets;
    for (const Packet &packet : outbox) {
        if (packet.size() < RECOMP_NETPLAY_HEADER_BYTES || get32(packet.data()) != MAGIC) continue;
        const std::uint32_t frame = get32(packet.data() + 4u);
        const std::uint32_t ack = get32(packet.data() + 8u);
        const std::uint8_t budget = packet[38];
        const auto [it, inserted] = byFrame.emplace(frame, budget);
        CHECK(inserted || it->second == budget);
        if (frame > maxLocal) maxLocal = frame;
        if (ack > maxLocal) maxLocal = ack;
        dataPackets.push_back(&packet);
    }
    CHECK(!dataPackets.empty());
    if (dataPackets.empty()) return;
    // Strict > decoding keeps the budget of the highest session frame transmitted, even if a later
    // cut-frontier tail packet carried an older frame number.
    const unsigned latest = byFrame.rbegin()->second;
    auto decodeOrder = [&](bool reverse) {
        RecompNetplay rx{};
        RecompRollbackSession rxSession{};
        recomp_rollback_init(&rxSession, 0u);
        rx.session_id = boundNet->session_id;
        rxSession.local_count = maxLocal + RECOMP_ROLLBACK_WINDOW;
        if (reverse) {
            for (auto it = dataPackets.rbegin(); it != dataPackets.rend(); ++it)
                CHECK(recomp_netplay_decode(&rx, &rxSession, (*it)->data(), (*it)->size()));
        } else {
            for (const Packet *packet : dataPackets)
                CHECK(recomp_netplay_decode(&rx, &rxSession, packet->data(), packet->size()));
        }
        return rx.peer_budget;
    };
    CHECK(decodeOrder(false) == latest);
    CHECK(decodeOrder(true) == latest);
}

// A budget change before or during a frame's frontier wait must never emit
// two packets of the same frame with different budgets, so reordered delivery
// cannot restore a stale budget and in-order delivery still sees the update.
static void testSentBudgetStableWithinFrame()
{
    resetWorld();
    peer.know(12u);
    peer.send();
    CHECK(startSession());
    while (recomp_live_rollback_frame() < 12u) runFrame();
    CHECK(sentBudget() == RECOMP_NETPLAY_DEFAULT_BUDGET);

    // Three 4-frame rewinds bring measuredRerunFrames to 12 (still under 16).
    std::uint32_t known = 12u;
    for (unsigned r = 0u; r < 3u; ++r) {
        runFrames(r == 0u ? 4u : 3u);
        remoteChanges[known] = 0x8u;
        peer.acks = sentPads();
        known = recomp_live_rollback_frame();
        peer.know(known);
        peer.send();
        CHECK(runFrame().hidden);
        while (runFrame().hidden) {}
    }
    CHECK(sentBudget() == RECOMP_NETPLAY_DEFAULT_BUDGET);

    // Fourth 4-frame rewind crosses 16 measured rerun frames at frontierFrame,
    // leaving frames known+1..frontierFrame-1 unconfirmed (all sent with budget 2).
    runFrames(3u);
    remoteChanges[known] = 0x8u;
    peer.acks = sentPads();
    const std::uint32_t frontierFrame = recomp_live_rollback_frame();
    peer.know(known + 1u);
    peer.send();
    advance(std::chrono::milliseconds(20));
    CHECK(runFrame().hidden);
    for (std::uint32_t f = known + 1u; f < frontierFrame; ++f) CHECK(runFrame().hidden);
    CHECK(recomp_live_rollback_frame() == frontierFrame);

    // Close the window so awaitFrontier waits at frontierFrame and calls repeatPads
    // with the new budget (4), then deliver a stop on an earlier frame (known + 1)
    // to cut the frontier back and verify the tail reuses that frame's original budget (2).
    saveOverlay = true;
    static std::uint32_t stopAt;
    stopAt = known + 1u;
    arrivalAt = clockNow + std::chrono::milliseconds(20);
    arrival = [] {
        remoteChanges[stopAt] = 0x4u | RECOMP_LIVE_STOP_BUTTON;
        peer.know(stopAt + 1u);
        peer.acks = sentPads();
        peer.send();
    };
    const Frame stopped = runFrame();
    CHECK(stopped.ran && stopped.hidden && stopped.number == stopAt);
    saveOverlay = false;

    unsigned frontierPackets = 0u;
    for (const Packet &packet : outbox) {
        if (packet.size() >= RECOMP_NETPLAY_HEADER_BYTES && get32(packet.data()) == MAGIC &&
            get32(packet.data() + 4u) == frontierFrame) {
            ++frontierPackets;
            CHECK(packet[38] == 4u);
        }
    }
    CHECK(frontierPackets >= 2u);
    CHECK(sentBudget() == 4u);
    CHECK(!runFrame().ran && !recomp_live_rollback_active());
    recomp_netplay_session_on_swap(); // tail sends frame stopAt + 1: must keep budget 2, not frontierFrame's 4
    CHECK(sentBudget() == RECOMP_NETPLAY_DEFAULT_BUDGET);
    checkSameFrameBudgetsStable();
    ends();
}

// Rewinds that keep running past their share of the frame lower the budget this side sends.
static void testSlowRerunsLowerSentBudget()
{
    resetWorld();
    peer.know(12u);
    peer.send();
    CHECK(startSession());
    while (recomp_live_rollback_frame() < 12u) runFrame();
    const unsigned before = sentBudget();
    CHECK(before == 4u); // the tests before this one ran cheap reruns
    // One long stall in a rewind (the PC slept) is not this machine's speed.
    runFrames(4u);
    remoteChanges[12u] = 0x8u;
    peer.acks = sentPads();
    std::uint32_t known = recomp_live_rollback_frame();
    peer.know(known);
    peer.send();
    CHECK(runFrame().hidden);
    advance(std::chrono::milliseconds(300));
    while (runFrame().hidden) {}
    CHECK(sentBudget() == 4u);
    const auto stalledRewind = [&known](unsigned ms) {
        runFrames(1u);
        remoteChanges[known] = 0x8u;
        peer.acks = sentPads();
        known = recomp_live_rollback_frame();
        peer.know(known);
        peer.send();
        CHECK(runFrame().hidden);
        advance(std::chrono::milliseconds(ms));
        while (runFrame().hidden) {}
    };
    // Nor are several within a second.
    for (unsigned i = 0u; i < 7u; ++i) stalledRewind(110u);
    advance(std::chrono::seconds(1));
    peer.know(recomp_live_rollback_frame() + 2u);
    peer.send();
    while (runFrame().hidden) {}
    runFrame();
    known = recomp_live_rollback_frame();
    CHECK(sentBudget() == 4u);
    // With no normal rewind for seconds, they are.
    const std::string stallLog = captureStderr([&] {
        const auto began = clockNow;
        while (sentBudget() == 4u && clockNow - began < std::chrono::seconds(10))
            stalledRewind(200u);
    });
    CHECK(stallLog.find("asking the other side for more input delay") != std::string::npos);
    CHECK(sentBudget() == 3u);
    // Ten easy seconds give the frame back.
    const auto eased = clockNow;
    while (sentBudget() != 4u && clockNow - eased < std::chrono::seconds(20)) {
        peer.acks = sentPads();
        peer.know(recomp_live_rollback_frame() + 2u);
        peer.send();
        runFrame();
        advance(std::chrono::milliseconds(5));
    }
    CHECK(sentBudget() == 4u);
    known = recomp_live_rollback_frame();
    const std::string log = captureStderr([&] {
        const auto began = clockNow;
        // At least one whole second; a busy PC needs longer to rewind often enough.
        for (;;) {
            const auto elapsed = clockNow - began;
            if (elapsed > std::chrono::seconds(10) ||
                (elapsed > std::chrono::milliseconds(1500) && sentBudget() <= 2u)) break;
            runFrames(4u); // on a guess
            remoteChanges[known] = 0x8u;
            peer.acks = sentPads();
            known = recomp_live_rollback_frame();
            peer.know(known);
            peer.send();
            // This machine needs 2.7 ms for each frame it runs again: 3 fit, and every rewind is 4 or more.
            while (runFrame().hidden) {
                advance(std::chrono::microseconds(2700));
            }
        }
    });
    CHECK(log.find("asking the other side for more input delay") != std::string::npos);
    CHECK(sentBudget() <= 2u);
    checkSameFrameBudgetsStable();
    peer.goodbye();
    runFrame();
    ends();
}

// Delay is chosen again when the window reopens each round, lowers only once
// the round trip has settled, and keeps pinned delays (delayChoice / RECOMP_ROLLBACK_DELAY) pinned.
static void testDelayRechosenOnRoundReopen()
{
    resetWorld();
    setRollbackDelayEnv(nullptr);
    recomp_netplay_session_set_delay_choice(0u);
    peer.net.local_budget = 2u;
    peer.know(55u);
    peer.send();
    CHECK(startSession());
    // Blip during frames 0..9: high RTT -> delay 4 at round 1 open (frame 10).
    boundNet->rtt_known = true;
    boundNet->rtt_ms = 120u;
    boundNet->rtt_jitter_ms = 20u;
    boundNet->rtt_samples = 5u;
    while (recomp_live_rollback_frame() < 11u) runFrame();
    CHECK(stats().delay == 4u);

    // Unsettled low RTT (still only 5 samples): must NOT lower delay at round 2 open.
    boundNet->rtt_ms = 20u;
    boundNet->rtt_jitter_ms = 0u;
    roundLive = false;
    runFrames(10u);
    roundLive = true;
    runFrames(2u);
    CHECK(stats().delay == 4u);

    // Settled low RTT (many samples): round 3 open lowers delay to 0.
    boundNet->rtt_samples = 24u;
    roundLive = false;
    runFrames(10u);
    roundLive = true;
    runFrames(2u);
    CHECK(stats().delay == 0u);

    // Higher RTT or lower peer budget at round 4 open raises delay.
    boundNet->rtt_ms = 100u;
    boundNet->rtt_jitter_ms = 0u;
    roundLive = false;
    runFrames(10u);
    roundLive = true;
    runFrames(2u);
    CHECK(stats().delay == 2u);
    peer.goodbye();
    runFrame();
    ends();

    // Pinned via delayChoice stays pinned across round reopen.
    resetWorld();
    setRollbackDelayEnv(nullptr);
    recomp_netplay_session_set_delay_choice(4u); // pinned 3 F
    peer.know(55u);
    peer.send();
    CHECK(startSession());
    boundNet->rtt_known = true;
    boundNet->rtt_ms = 120u;
    boundNet->rtt_samples = 24u;
    while (recomp_live_rollback_frame() < 11u) runFrame();
    CHECK(stats().delay == 3u);
    boundNet->rtt_ms = 10u;
    roundLive = false;
    runFrames(10u);
    roundLive = true;
    runFrames(2u);
    CHECK(stats().delay == 3u);
    peer.goodbye();
    runFrame();
    ends();

    // Pinned via RECOMP_ROLLBACK_DELAY stays pinned across round reopen too.
    resetWorld();
    setRollbackDelayEnv("1");
    recomp_netplay_session_set_delay_choice(0u);
    peer.know(55u);
    peer.send();
    CHECK(startSession());
    boundNet->rtt_known = true;
    boundNet->rtt_ms = 120u;
    boundNet->rtt_samples = 24u;
    while (recomp_live_rollback_frame() < 11u) runFrame();
    CHECK(stats().delay == 1u);
    boundNet->rtt_ms = 10u;
    roundLive = false;
    runFrames(10u);
    roundLive = true;
    runFrames(2u);
    CHECK(stats().delay == 1u);
    peer.goodbye();
    runFrame();
    ends();
    setRollbackDelayEnv("0");
}

/* --- main ----------------------------------------------------------------- */

static void run(const char *name, void (*test)())
{
    const int before = failures;
    try {
        test();
    } catch (const Stop &stop) {
        std::fprintf(stderr, "netplay_session_test: %s: recomp_stop(%s)\n", name, stop.id.c_str());
        ++failures;
    } catch (const Hang &) {
        std::fprintf(stderr, "netplay_session_test: %s: a frame never became ready\n", name);
        ++failures;
    }
    std::fprintf(stderr, "netplay_session_test: %s %s\n", name, failures == before ? "ok" : "FAILED");
}

int main()
{
    // A fixed input delay, so each test knows which frame a pad belongs to.
#ifdef _WIN32
    _putenv_s("RECOMP_ROLLBACK_DELAY", "0");
    _putenv_s("RECOMP_ROLLBACK", "");
#else
    setenv("RECOMP_ROLLBACK_DELAY", "0", 1);
    unsetenv("RECOMP_ROLLBACK");
#endif
    bool watch = false;
    ram = recomp_guest_ram_allocate(ramSize, &watch);
    if (ram == nullptr) {
        std::fprintf(stderr, "netplay_session_test: no guest RAM\n");
        return 1;
    }
    recomp_synctest_set_guest_ram(ram, ramSize, watch);
    fiberModel.current_handle = 1u;

    testHost.scriptedInput = true;
    testHost.guestRam = ram;
    testHost.now = [] { return clockNow; };
    recomp_netplay_session_init(testHost);
    recomp_netplay_session_set_live(true);
    CHECK(recomp_netplay_session_live() && recomp_netplay_session_enabled());
    CHECK(recomp_netplay_session_read_env());
    recomp_netplay_session_install();
    CHECK(recomp_d3d_frame_boundary_hook != nullptr && recomp_kernel_profile_mutation_hook != nullptr);
    CHECK(!saveWaits); // a session's checks skip the flare counts Loopback compares

    run("start failures", testStartFailures);
    run("the round start clears pads before the session", testRoundStartClearsPadsBeforeSession);
    run("sent budget stays stable within a frame", testSentBudgetStableWithinFrame);
    run("confirmed check frame skips its save", testConfirmedCheckFrameSkipsSave);
    run("misprediction rewinds and reruns hidden", testMispredictionRewind);
    run("a check waits for the other player's pads", testCheckWaitsForPads);
    run("first contact restarts the grace", testFirstContactRestartsGrace);
    run("a save-writing Live page closes the window", testSaveOverlayClosesWindow);
    run("an open profile file closes the window", testProfileFileClosesWindow);
    run("a save on a mispredicted frame hands back", testSaveOnMispredictedFrameHandsBack);
    run("a save waiting as the opponent ends refuses a wrong frame", testSaveWhenOpponentEnds);
    run("a finished opponent's pads refuse a wrong frame's save at once", testSaveRefusedWhenFinishedPeerProvesFrameWrong);
    run("a second save after the end is quiet", testSecondSaveAfterEndIsQuiet);
    run("a save that ends the session cuts a rewind short", testSaveEndsSessionDuringRewind);
    run("a save on a confirmed frame goes ahead", testSaveOnConfirmedFrameGoesAhead);
    run("pad and rumble routing", testPadAndRumbleRouting);
    run("non-zero active pad routing and rumble", testActivePadNonZero);
    run("player 1's hidden rumble reaches port 0", testPlayerOneHiddenRumble);
    run("stop bit handshake", testStopBitHandshake);
    run("the end's goodbye carries the last pads", testEndBurstCarriesLastPads);
    // Before the tests that write dumps: a boot writes only four, and past them no dump proves nothing.
    run("the other side quit while this side ran ahead", testPeerQuitWhileAhead);
    run("desync reports once and keeps rolling back", testDesyncReportsOnceAndKeepsRollingBack);
    run("real desync stop learned by rewind", testRealDesyncStopLearnedByRewind);
    run("closed window stall uses full 15s grace", testClosedWindowStallUsesFullGrace);
    run("stop frame hashed and compared in tail", testStopFrameHashedAndComparedInTail);
    run("stop frame leaves the lockstep batch out", testStopFrameLeavesBatchOut);
    run("stop request delivered when session ends early", testStopRequestDeliveredWhenSessionEndsEarly);
    run("failed rewind keeps frontier frame", testFailedRewindKeepsFrontierFrame);
    run("session id filters stale packets and stamps dumps", testSessionIdFiltersStalePackets);
    run("ring init failure requires matching session before fallback", testRingInitFailureRequiresMatchingSession);
    run("chooseDelay uses peer budget", testChooseDelayUsesPeerBudget);
    run("gap tap survives delay drop", testGapTapSurvivesDelayDrop);
    run("delay rechosen on round reopen", testDelayRechosenOnRoundReopen);
    run("a round's end closes the window by one a frame", testRoundEndClosesWindowByOne);
    run("a guessed round end keeps the window", testGuessedRoundEndKeepsWindow);
    run("slow reruns lower the sent budget", testSlowRerunsLowerSentBudget);
    run("a session-start desync only reports", testSessionStartDesyncReportsOnly);
    run("the other side's failed session writes desync spans", testPeerEndedWritesDump);
    run("the other side finished first", testPeerFinishedFirst);
    run("a desync voids the match until the next one", testDesyncVoidsMatchUntilNext);
    run("desync banner stays scoped to its online match", testDesyncBannerScopedToOnlineMatch);
    run("a dropout at the stop frame ends gently", testDropoutAtStopFrame);
    run("the other side's end waits for a due rewind", testPeerEndWaitsForRewind);
    run("peer left", testPeerLeft);
    run("peer left host vs client datagrams", testPeerLeftHostAndClientDatagrams);
    run("fight left tells the peer", testFightLeftTellsPeer);
    run("predicted fight left is undone by rewind", testPredictedFightLeftUndoneByRewind);
    run("fight left learned by a rewind stops there", testFightLeftLearnedByRewind);
    run("rematch resets the session", testRematchResetsSession);
    run("rumble flushes at the session's end", testRumbleFlushesAtSessionEnd);
    run("the frontier wait wakes on a packet", testSocketWakeup);
    run("the frontier wait keeps pumping the Live client", testWaitPumpsLiveClient);
    run("online pages outside a fight are paced", testOnlinePagesPaced);
    run("the frame grid starts afresh", testGridStartsAfresh);
    run("a late frame is reported to the presenter", testLateFrameReported);
    run("input delay choice and env precedence", testInputDelayChoice);
    run("netplay stats report jitter and relay", testNetplayStats);
    run("skip hidden draw in Live mode", testSkipHiddenDrawLive);
    run("loopback ports stay unchanged", testLoopbackPortsUnchanged);
    run("skip hidden draw in Loopback mode", testSkipHiddenDrawLoopback);

    recomp_guest_ram_free(ram);
    if (failures != 0) {
        std::fprintf(stderr, "netplay_session_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::fprintf(stderr, "netplay_session_test: all checks passed\n");
    return 0;
}
