// SPDX-License-Identifier: GPL-3.0-or-later
#include "d3d_draw_model.h"
#include "d3d_presenter.h"
#include "d3d_presenter_backend.h"
#include "d3d_vblank.h"
#include "xapi_time_adapter.h"

#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <vector>

extern "C" void recomp_kernel_wait_for_vblank(uint64_t) {}
extern "C" uint32_t recomp_kernel_current_thread_id(void) { return 1u; }

namespace {

using Clock = std::chrono::steady_clock;

constexpr int64_t kRefresh60Ns = 1000000000LL / 60LL;   // 16.666667 ms
constexpr int64_t kRefresh5994Ns = 1001000000LL / 60LL; // 16.683333 ms

struct FakeDisplayConfig {
    int64_t refresh_ns = kRefresh60Ns;
    bool backend_paces = true;
    int64_t render_us = 500;
};

struct FlipRecord {
    uint32_t swap = 0u;
    int64_t flip_ns = 0;
};

struct FakeDisplay {
    FakeDisplayConfig cfg{};
    Clock::time_point epoch{};
    int64_t last_flip_index = -1;

    std::mutex log_mutex;
    std::vector<FlipRecord> flips;
    std::vector<uint32_t> copy_destinations;
    std::vector<std::pair<uint32_t, bool>> releases; // (base, targets)
    std::vector<uint32_t> visibility_queue;
    unsigned gamma_count = 0u;
    unsigned offscreen_draw_count = 0u;
    std::atomic<unsigned> discarded_presents{0u};
};

FakeDisplayConfig next_display_cfg{};
FakeDisplay *active_display = nullptr;

int64_t nowNs()
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        Clock::now().time_since_epoch()).count();
}

} // namespace

struct RecompD3dPresenter {
    FakeDisplay display;
};

RecompD3dPresenterError d3d_backend_create(
    const RecompD3dPresenterConfig *, RecompD3dPresenter **presenter)
{
    auto *p = new RecompD3dPresenter{};
    p->display.cfg = next_display_cfg;
    p->display.epoch = Clock::now();
    active_display = &p->display;
    *presenter = p;
    return RECOMP_D3D_PRESENTER_OK;
}

RecompD3dPresenterError d3d_backend_submit(
    RecompD3dPresenter *presenter, const RecompD3dPresenterCommand *command)
{
    FakeDisplay &d = presenter->display;
    switch (command->type) {
    case RECOMP_D3D_PRESENTER_COMMAND_DRAW:
        if (command->data.draw.target.offscreen) {
            std::lock_guard<std::mutex> lock(d.log_mutex);
            ++d.offscreen_draw_count;
        }
        return RECOMP_D3D_PRESENTER_OK;
    case RECOMP_D3D_PRESENTER_COMMAND_GAMMA: {
        std::lock_guard<std::mutex> lock(d.log_mutex);
        ++d.gamma_count;
        return RECOMP_D3D_PRESENTER_OK;
    }
    case RECOMP_D3D_PRESENTER_COMMAND_COPY_MAIN_COLOR: {
        std::lock_guard<std::mutex> lock(d.log_mutex);
        d.copy_destinations.push_back(command->data.copy_destination.data);
        return RECOMP_D3D_PRESENTER_OK;
    }
    case RECOMP_D3D_PRESENTER_COMMAND_VISIBILITY_END: {
        std::lock_guard<std::mutex> lock(d.log_mutex);
        d.visibility_queue.push_back(command->data.visibility_index);
        return RECOMP_D3D_PRESENTER_OK;
    }
    case RECOMP_D3D_PRESENTER_COMMAND_PRESENT: {
        if (d.cfg.render_us > 0) recomp_d3d_sleep_until(nowNs() + d.cfg.render_us * 1000LL);
        const auto now = Clock::now();
        const int64_t elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
            now - d.epoch).count();
        int64_t flip_idx = elapsed / d.cfg.refresh_ns + 1;
        if (flip_idx <= d.last_flip_index) flip_idx = d.last_flip_index + 1;
        d.last_flip_index = flip_idx;
        const auto flip_at = d.epoch + std::chrono::nanoseconds(flip_idx * d.cfg.refresh_ns);
        const int64_t flip_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
            flip_at.time_since_epoch()).count();
        recomp_d3d_sleep_until(flip_ns);
        {
            std::lock_guard<std::mutex> lock(d.log_mutex);
            d.flips.push_back({command->data.present.swap_counter, flip_ns});
        }
        return RECOMP_D3D_PRESENTER_OK;
    }
    default:
        return RECOMP_D3D_PRESENTER_OK;
    }
}

RecompD3dPresenterError d3d_backend_draw_coverage(
    RecompD3dPresenter *, const RecompD3dPresenterDrawCommand *, bool *covered)
{
    *covered = true;
    return RECOMP_D3D_PRESENTER_OK;
}

RecompD3dPresenterError d3d_backend_release_memory(
    RecompD3dPresenter *presenter, uint32_t base, uint32_t, bool targets)
{
    std::lock_guard<std::mutex> lock(presenter->display.log_mutex);
    presenter->display.releases.emplace_back(base, targets);
    return RECOMP_D3D_PRESENTER_OK;
}

RecompD3dPresenterError d3d_backend_destroy(RecompD3dPresenter **presenter)
{
    if (*presenter != nullptr) {
        if (active_display == &(*presenter)->display) active_display = nullptr;
        delete *presenter;
        *presenter = nullptr;
    }
    return RECOMP_D3D_PRESENTER_OK;
}

unsigned d3d_backend_draw_shader_count(RecompD3dPresenter *) { return 0u; }
void d3d_backend_join_precompile(RecompD3dPresenter *) {}
bool d3d_backend_hdr_allowed(const RecompD3dPresenter *) { return false; }
void d3d_backend_wait_upscales(RecompD3dPresenter *) {}
uint32_t d3d_backend_texture_scale(const RecompD3dPresenter *, uint32_t) { return 0u; }
uint64_t d3d_backend_upscale_jobs(const RecompD3dPresenter *) { return 0u; }
bool d3d_backend_motion_probe(RecompD3dPresenter *, uint32_t, uint32_t, float[2]) { return false; }
unsigned d3d_backend_precompile_boot_shaders(const RecompD3dPresenterConfig *) { return 0u; }
void d3d_backend_set_immediate_present(bool) {}
bool d3d_backend_paces_present(RecompD3dPresenter *presenter) { return presenter->display.cfg.backend_paces; }
bool d3d_backend_recover_device(RecompD3dPresenter *) { return false; }
bool d3d_backend_uses_warp(RecompD3dPresenter *) { return false; }
void d3d_backend_flush(RecompD3dPresenter *) {}
void d3d_backend_discard_present(RecompD3dPresenter *presenter)
{
    presenter->display.discarded_presents.fetch_add(1u, std::memory_order_release);
}
void d3d_backend_prepare_shadow_packet(RecompD3dPresenter *, const D3dCapturePacket *, bool) {}
void d3d_backend_set_quality(float, uint32_t, bool, float) {}
bool d3d_backend_quality_live() { return false; }
void d3d_backend_set_display_mode(unsigned) {}
void d3d_backend_report_draw_textures() {}
RecompD3dPresenterError d3d_backend_pump(RecompD3dPresenter *) { return RECOMP_D3D_PRESENTER_OK; }
void *d3d_backend_hwnd(RecompD3dPresenter *) { return nullptr; }

D3dBackendVisibilityPoll d3d_backend_poll_visibility(
    RecompD3dPresenter *presenter, uint32_t *index, uint32_t *pixels)
{
    std::lock_guard<std::mutex> lock(presenter->display.log_mutex);
    if (presenter->display.visibility_queue.empty()) return D3D_BACKEND_VISIBILITY_IDLE;
    *index = presenter->display.visibility_queue.front();
    presenter->display.visibility_queue.erase(presenter->display.visibility_queue.begin());
    *pixels = 100u + *index;
    return D3D_BACKEND_VISIBILITY_READY;
}

bool d3d_backend_present_ready(RecompD3dPresenter *) { return true; }
void d3d_backend_smaa_source(uint32_t, uint32_t, std::string &, std::vector<std::string> &) {}

namespace {

const RecompD3dPresenterConfig kConfig = {
    320u, 240u, RECOMP_D3D_PRESENTER_COLOR_FORMAT_BGRA8_UNORM,
    RECOMP_D3D_PRESENTER_DEPTH_FORMAT_D24S8, nullptr, 0u,
};

struct FrameClockGuard {
    explicit FrameClockGuard(bool on) { recomp_xapi_frame_clock_set_enabled(on); }
    ~FrameClockGuard()
    {
        recomp_xapi_frame_clock_set_enabled(false);
        recomp_xapi_frame_clock_set_late(false);
    }
};

// kick: the fight sends its 3D work ahead of the HUD and PRESENT, as a packet of its own.
RecompD3dPresenterError submitFrame(RecompD3dPresenter *presenter, uint32_t swap, bool kick = false)
{
    RecompD3dPresenterCommand cmd{};
    cmd.type = RECOMP_D3D_PRESENTER_COMMAND_CLEAR;
    cmd.data.clear = {true, true, false, 0xff102030u, 1.0f, 0u, {}};
    auto err = recomp_d3d_presenter_submit(presenter, &cmd);
    if (err == RECOMP_D3D_PRESENTER_OK && kick) err = recomp_d3d_presenter_flush(presenter, false);
    if (err != RECOMP_D3D_PRESENTER_OK) return err;
    cmd = {};
    cmd.type = RECOMP_D3D_PRESENTER_COMMAND_PRESENT;
    cmd.data.present = {5u, swap, 0.0f, {}};
    return recomp_d3d_presenter_submit(presenter, &cmd);
}

// A game on netplay's frame grid (scheduleFrame), a 50 ms hitch, then 130 more frames.
// Without a skipped flip the picture stays two refreshes behind. A menu, one packet a frame,
// may keep the spare queued frame.
bool testHitchLatency(const char *label, int64_t refresh_ns, bool backend_paces, bool kick)
{
    next_display_cfg = {refresh_ns, backend_paces, 500};
    FrameClockGuard clock_guard(true);
    RecompD3dPresenter *presenter = nullptr;
    if (recomp_d3d_presenter_create(&kConfig, &presenter) != RECOMP_D3D_PRESENTER_OK) return false;
    constexpr auto kInterval = std::chrono::nanoseconds(kRefresh60Ns);
    std::vector<int64_t> submit_ns;
    auto next_frame = active_display->epoch + kInterval / 3;
    const auto step = [&](int64_t sim_us) {
        const auto now = Clock::now();
        next_frame = std::max(next_frame + kInterval, now - 2 * kInterval);
        recomp_xapi_frame_clock_set_late(next_frame <= now);
        if (next_frame > now) recomp_d3d_sleep_until(next_frame.time_since_epoch().count());
        recomp_d3d_sleep_until(nowNs() + sim_us * 1000LL);
        submit_ns.push_back(nowNs());
        submitFrame(presenter, static_cast<uint32_t>(submit_ns.size()), kick);
    };
    for (unsigned i = 0u; i < 8u; ++i) step(3000);
    step(50000);
    for (unsigned i = 0u; i < 130u; ++i) step(3000);
    recomp_d3d_presenter_flush(presenter, true);
    const std::vector<FlipRecord> flips = active_display->flips;
    const unsigned skipped = active_display->discarded_presents.load();
    recomp_d3d_presenter_destroy(&presenter);

    // The best of the last frames: a full queue never lets one through sooner, and a busy PC only adds time.
    double tail_ms = 999.0;
    for (const auto &f : flips) {
        if (f.swap + 40u > submit_ns.size())
            tail_ms = std::min(tail_ms, static_cast<double>(f.flip_ns - submit_ns[f.swap - 1u]) / 1e6);
    }
    const bool ok = tail_ms < (kick ? 20.0 : 28.0) && skipped >= 1u && skipped <= submit_ns.size() / 30u &&
        flips.size() + skipped == submit_ns.size();
    std::printf("%s %s: %.1f ms from PRESENT to flip after a hitch, %u flips skipped\n",
        ok ? "PASS" : "FAIL", label, tail_ms, skipped);
    return ok;
}

// A game that keeps its grid, at every phase against the display. Some phases wait for the
// display on every frame, and those lose no flip either.
bool testHealthyGameKeepsEveryFlip()
{
    constexpr auto kInterval = std::chrono::nanoseconds(kRefresh60Ns);
    constexpr uint32_t kFrames = 75u;
    bool ok = true, late = false;
    unsigned skipped = 0u;
    for (int phase_ms = 1; phase_ms <= 15; phase_ms += 2) {
        next_display_cfg = {kRefresh60Ns, true, 8000};
        FrameClockGuard clock_guard(true);
        RecompD3dPresenter *presenter = nullptr;
        if (recomp_d3d_presenter_create(&kConfig, &presenter) != RECOMP_D3D_PRESENTER_OK) return false;
        auto next_frame = active_display->epoch + kInterval + std::chrono::milliseconds(phase_ms);
        for (uint32_t swap = 1u; swap <= kFrames; ++swap) {
            const auto now = Clock::now();
            next_frame = std::max(next_frame + kInterval, now - 2 * kInterval);
            late |= next_frame <= now;
            recomp_xapi_frame_clock_set_late(next_frame <= now);
            recomp_d3d_sleep_until(next_frame.time_since_epoch().count());
            submitFrame(presenter, swap, true);
        }
        recomp_d3d_presenter_flush(presenter, true);
        skipped += active_display->discarded_presents.load();
        ok &= active_display->flips.size() + active_display->discarded_presents.load() == kFrames;
        recomp_d3d_presenter_destroy(&presenter);
    }
    ok &= skipped == 0u || late; // a busy PC can make this test's own game late
    std::printf("%s a game on its grid keeps every flip (%u skipped%s)\n", ok ? "PASS" : "FAIL", skipped,
        late ? ", this PC fell behind" : "");
    return ok;
}

// A GPU that is always late loses a flip here and there, never its picture.
bool testSlowGpuKeepsItsPicture()
{
    next_display_cfg = {kRefresh60Ns, true, 18000};
    FrameClockGuard clock_guard(true);
    RecompD3dPresenter *presenter = nullptr;
    if (recomp_d3d_presenter_create(&kConfig, &presenter) != RECOMP_D3D_PRESENTER_OK) return false;
    recomp_xapi_frame_clock_set_late(true);
    for (uint32_t swap = 1u; swap <= 100u; ++swap) submitFrame(presenter, swap, true);
    recomp_d3d_presenter_flush(presenter, true);
    const size_t shown = active_display->flips.size();
    recomp_d3d_presenter_destroy(&presenter);
    const bool ok = shown >= 96u && shown < 100u; // one flip per 30 waits
    std::printf("%s a slow GPU shows %zu of 100 frames\n", ok ? "PASS" : "FAIL", shown);
    return ok;
}

// 90 frames that wait for the display. Returns how many lost their flip; every other command must still run.
bool runBlockedFrames(bool frame_clock, unsigned *skipped)
{
    next_display_cfg = {kRefresh60Ns / 4, true, 100};
    FrameClockGuard clock_guard(frame_clock);
    recomp_xapi_frame_clock_set_late(true);
    RecompD3dPresenter *presenter = nullptr;
    if (recomp_d3d_presenter_create(&kConfig, &presenter) != RECOMP_D3D_PRESENTER_OK) return false;
    struct Vertex { float x, y, z, rhw; uint32_t diffuse; };
    const Vertex verts[3] = {{0, 0, 0.5f, 1, 0xffffffffu}, {10, 0, 0.5f, 1, 0xffffffffu}, {0, 10, 0.5f, 1, 0xffffffffu}};
    const uint16_t idx[3] = {0, 1, 2};
    constexpr uint32_t kFrames = 90u;
    bool ok = true;
    for (uint32_t swap = 1u; swap <= kFrames; ++swap) {
        ok &= recomp_d3d_presenter_release_memory(presenter, swap * 0x10000u, 4096u) == RECOMP_D3D_PRESENTER_OK;
        RecompD3dPresenterCommand cmd{};
        cmd.type = RECOMP_D3D_PRESENTER_COMMAND_COPY_MAIN_COLOR;
        cmd.data.copy_destination.data = swap;
        ok &= recomp_d3d_presenter_submit(presenter, &cmd) == RECOMP_D3D_PRESENTER_OK;
        cmd = {};
        cmd.type = RECOMP_D3D_PRESENTER_COMMAND_VISIBILITY_BEGIN;
        ok &= recomp_d3d_presenter_submit(presenter, &cmd) == RECOMP_D3D_PRESENTER_OK;
        cmd = {};
        cmd.type = RECOMP_D3D_PRESENTER_COMMAND_DRAW;
        cmd.data.draw.primitive_type = RECOMP_D3D_PT_TRIANGLELIST;
        cmd.data.draw.vertex_count = cmd.data.draw.index_count = 3u;
        cmd.data.draw.triangle_count = 1u;
        cmd.data.draw.vertex_stride = sizeof(Vertex);
        cmd.data.draw.fvf = 0x044u;
        cmd.data.draw.vertex_bytes = verts;
        cmd.data.draw.index_bytes = idx;
        cmd.data.draw.target.offscreen = true;
        cmd.data.draw.target.color.data = 0x00700000u;
        cmd.data.draw.target.color.width = cmd.data.draw.target.color.height = 64u;
        ok &= recomp_d3d_presenter_submit(presenter, &cmd) == RECOMP_D3D_PRESENTER_OK;
        cmd = {};
        cmd.type = RECOMP_D3D_PRESENTER_COMMAND_VISIBILITY_END;
        cmd.data.visibility_index = swap;
        ok &= recomp_d3d_presenter_submit(presenter, &cmd) == RECOMP_D3D_PRESENTER_OK;
        cmd = {};
        cmd.type = RECOMP_D3D_PRESENTER_COMMAND_GAMMA;
        for (auto &channel : cmd.data.gamma)
            for (unsigned i = 0u; i < 256u; ++i) channel[i] = static_cast<uint8_t>(i ^ (swap & 1u));
        ok &= recomp_d3d_presenter_submit(presenter, &cmd) == RECOMP_D3D_PRESENTER_OK;
        ok &= submitFrame(presenter, swap) == RECOMP_D3D_PRESENTER_OK;
    }
    ok &= recomp_d3d_presenter_flush(presenter, true) == RECOMP_D3D_PRESENTER_OK;
    for (uint32_t swap = 1u; swap <= kFrames; ++swap) {
        bool complete = false;
        uint32_t pixels = 0u;
        ok &= recomp_d3d_presenter_visibility_result(presenter, swap, &complete, &pixels) == RECOMP_D3D_PRESENTER_OK &&
            complete && pixels == 100u + swap;
    }
    const FakeDisplay &d = *active_display;
    *skipped = d.discarded_presents.load();
    // Interpolation runs a frame's draws and copies more than once.
    ok &= d.copy_destinations.size() >= kFrames && d.offscreen_draw_count >= kFrames && d.gamma_count == kFrames &&
        d.releases.size() >= kFrames;
    unsigned last = 0u;
    for (const auto &f : d.flips) {
        ok &= f.swap >= last; // in order
        last = f.swap;
    }
    ok &= last == kFrames;
    recomp_d3d_presenter_destroy(&presenter);
    return ok;
}

bool testSkippedFlipKeepsOtherWork()
{
    unsigned skipped = 0u;
    bool ok = runBlockedFrames(true, &skipped) && skipped >= 1u && skipped <= 3u;
    std::printf("%s a skipped flip keeps the frame's other work (%u skipped)\n", ok ? "PASS" : "FAIL", skipped);

    unsigned offline = 0u, interpolated = 0u;
    bool kept = runBlockedFrames(false, &offline);
    recomp_d3d_presenter_set_fps(120u);
    kept &= runBlockedFrames(true, &interpolated);
    recomp_d3d_presenter_set_fps(60u);
    kept &= offline == 0u && interpolated == 0u;
    std::printf("%s offline play and interpolation keep every flip (%u, %u skipped)\n",
        kept ? "PASS" : "FAIL", offline, interpolated);
    return ok && kept;
}

} // namespace

int main()
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST); // the game's frame pacing, on a busy PC too
    bool ok = true;
    ok &= testHitchLatency("fight, 60 Hz display", kRefresh60Ns, true, true);
    ok &= testHitchLatency("fight, 60 Hz display paced here", kRefresh60Ns, false, true);
    ok &= testHitchLatency("fight, 59.94 Hz display", kRefresh5994Ns, true, true);
    ok &= testHitchLatency("menu, 60 Hz display", kRefresh60Ns, true, false);
    ok &= testHealthyGameKeepsEveryFlip();
    ok &= testSlowGpuKeepsItsPicture();
    ok &= testSkippedFlipKeepsOtherWork();
    return ok ? 0 : 1;
}
