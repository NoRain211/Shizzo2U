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
static std::atomic<unsigned> slot_signals{0u};
extern "C" void recomp_kernel_signal_host_wait(void) { ++slot_signals; }
extern "C" uint32_t recomp_kernel_current_thread_id(void) { return 1u; }

namespace {

using Clock = std::chrono::steady_clock;

constexpr int64_t kRefresh60Ns = 1000000000LL / 60LL;   // 16.666667 ms
constexpr int64_t kRefresh5994Ns = 1001000000LL / 60LL; // 16.683333 ms

struct FakeDisplayConfig {
    int64_t refresh_ns = kRefresh60Ns;
    bool backend_paces = true;
    int64_t render_us = 500;
    bool create_window = false;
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
    unsigned visibility_pending_polls = 0u;
    unsigned gamma_count = 0u;
    unsigned offscreen_draw_count = 0u;
    std::atomic<unsigned> discarded_presents{0u};
    HWND hwnd = nullptr;
    std::atomic<bool> enter_modal_loop{false};
    std::atomic<bool> modal_entered{false};
    std::atomic<bool> exit_modal_loop{false};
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
    if (p->display.cfg.create_window) {
        p->display.hwnd = CreateWindowExW(
            0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
        if (p->display.hwnd == nullptr) {
            delete p;
            return RECOMP_D3D_PRESENTER_HOST_FAILURE;
        }
    }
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
        if ((*presenter)->display.hwnd != nullptr) DestroyWindow((*presenter)->display.hwnd);
        if (active_display == &(*presenter)->display) active_display = nullptr;
        delete *presenter;
        *presenter = nullptr;
    }
    return RECOMP_D3D_PRESENTER_OK;
}

unsigned d3d_backend_draw_shader_count(RecompD3dPresenter *) { return 0u; }
void d3d_backend_join_precompile(RecompD3dPresenter *) {}
bool d3d_backend_hdr_allowed(const RecompD3dPresenter *) { return false; }
bool d3d_backend_hdr_output_allowed(const RecompD3dPresenter *) { return false; }
bool d3d_backend_fp16_active(const RecompD3dPresenter *) { return false; }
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
void d3d_backend_replay_draw(RecompD3dPresenter *, uint64_t, uint32_t, bool, bool) {}
void d3d_backend_discard_present(RecompD3dPresenter *presenter)
{
    presenter->display.discarded_presents.fetch_add(1u, std::memory_order_release);
}
void d3d_backend_set_quality(float, uint32_t, bool, float, bool) {}
bool d3d_backend_quality_live() { return false; }
void d3d_backend_set_tonemap(unsigned) {}
bool d3d_backend_tonemap_live() { return false; }
void d3d_backend_set_display_mode(unsigned) {}
void d3d_backend_report_draw_textures() {}
RecompD3dPresenterError d3d_backend_pump(RecompD3dPresenter *presenter)
{
    FakeDisplay &d = presenter->display;
    if (d.hwnd != nullptr && d.enter_modal_loop.exchange(false, std::memory_order_acq_rel)) {
        SendMessageW(d.hwnd, WM_ENTERMENULOOP, 0, 0);
        d.modal_entered.store(true, std::memory_order_release);
        while (!d.exit_modal_loop.load(std::memory_order_acquire)) {
            MSG msg{};
            if (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            } else {
                MsgWaitForMultipleObjects(0, nullptr, FALSE, 5u, QS_ALLINPUT);
            }
        }
        SendMessageW(d.hwnd, WM_EXITMENULOOP, 0, 0);
    }
    return RECOMP_D3D_PRESENTER_OK;
}
void *d3d_backend_hwnd(RecompD3dPresenter *presenter)
{
    return presenter != nullptr ? presenter->display.hwnd : nullptr;
}

D3dBackendVisibilityPoll d3d_backend_poll_visibility(
    RecompD3dPresenter *presenter, uint32_t *index, uint32_t *pixels)
{
    std::lock_guard<std::mutex> lock(presenter->display.log_mutex);
    if (presenter->display.visibility_queue.empty()) return D3D_BACKEND_VISIBILITY_IDLE;
    if (presenter->display.visibility_pending_polls != 0u) {
        --presenter->display.visibility_pending_polls;
        return D3D_BACKEND_VISIBILITY_PENDING;
    }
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

// kicks: the fight sends its 3D work ahead of the HUD and PRESENT, in packets of its own.
RecompD3dPresenterError submitFrame(RecompD3dPresenter *presenter, uint32_t swap, unsigned kicks = 0u)
{
    RecompD3dPresenterCommand cmd{};
    unsigned kicked = 0u;
    do {
        cmd.type = RECOMP_D3D_PRESENTER_COMMAND_CLEAR;
        cmd.data.clear = {true, true, false, 0xff102030u, 1.0f, 0u, {}};
        auto err = recomp_d3d_presenter_submit(presenter, &cmd);
        if (err == RECOMP_D3D_PRESENTER_OK && kicks != 0u) err = recomp_d3d_presenter_flush(presenter, false);
        if (err != RECOMP_D3D_PRESENTER_OK) return err;
    } while (++kicked < kicks);
    cmd = {};
    cmd.type = RECOMP_D3D_PRESENTER_COMMAND_PRESENT;
    cmd.data.present = {5u, swap, 0.0f, {}};
    return recomp_d3d_presenter_submit(presenter, &cmd);
}

// A game on netplay's frame grid (scheduleFrame), phase after a refresh.
struct GridGame {
    static constexpr auto kInterval = std::chrono::nanoseconds(kRefresh60Ns);
    RecompD3dPresenter *presenter;
    unsigned kicks;
    Clock::time_point next_frame;
    std::vector<int64_t> submit_ns;
    bool fell_behind = false; // late, or stalled by a busy PC
    bool submit_ok = true;

    GridGame(RecompD3dPresenter *p, unsigned frame_kicks, std::chrono::nanoseconds phase)
        : presenter(p), kicks(frame_kicks), next_frame(active_display->epoch + phase) {}

    void step(int64_t sim_us, bool force_late = false, bool sync_flush = false)
    {
        const auto now = Clock::now();
        next_frame = std::max(next_frame + kInterval, now - 2 * kInterval);
        const bool late = next_frame <= now;
        recomp_xapi_frame_clock_set_late(late || force_late);
        if (!late) recomp_d3d_sleep_until(next_frame.time_since_epoch().count());
        const int64_t flush_start = sync_flush ? nowNs() : 0;
        if (sync_flush) submit_ok &= recomp_d3d_presenter_flush(presenter, true) == RECOMP_D3D_PRESENTER_OK;
        const int64_t flush_ns = sync_flush ? nowNs() - flush_start : 0;
        recomp_d3d_sleep_until(nowNs() + sim_us * 1000LL);
        submit_ns.push_back(nowNs());
        const int64_t due_ns = std::max(next_frame, now).time_since_epoch().count() + flush_ns + sim_us * 1000LL;
        fell_behind |= late || submit_ns.back() - due_ns > 3000000LL;
        submit_ok &= submitFrame(presenter, static_cast<uint32_t>(submit_ns.size()), kicks) == RECOMP_D3D_PRESENTER_OK;
    }

    // The best PRESENT to flip of the last frames: a full queue never lets one through sooner, and a busy PC only adds time.
    double tailMs(size_t frames) const
    {
        double tail_ms = 999.0;
        for (const auto &f : active_display->flips) {
            if (f.swap + frames > submit_ns.size())
                tail_ms = std::min(tail_ms, static_cast<double>(f.flip_ns - submit_ns[f.swap - 1u]) / 1e6);
        }
        return tail_ms;
    }
};

// A 50 ms hitch, then 130 more frames.
// Without a skipped flip the picture stays two refreshes behind. A menu, one packet a frame,
// may keep the spare queued frame.
bool testHitchLatency(const char *label, int64_t refresh_ns, bool backend_paces, unsigned kicks)
{
    next_display_cfg = {refresh_ns, backend_paces, 500};
    FrameClockGuard clock_guard(true);
    RecompD3dPresenter *presenter = nullptr;
    if (recomp_d3d_presenter_create(&kConfig, &presenter) != RECOMP_D3D_PRESENTER_OK) return false;
    GridGame game(presenter, kicks, GridGame::kInterval / 3);
    for (unsigned i = 0u; i < 8u; ++i) game.step(3000);
    game.step(50000);
    for (unsigned i = 0u; i < 130u; ++i) game.step(3000);
    recomp_d3d_presenter_flush(presenter, true);
    const double tail_ms = game.tailMs(40u);
    const size_t shown = active_display->flips.size(), frames = game.submit_ns.size();
    const unsigned skipped = active_display->discarded_presents.load();
    recomp_d3d_presenter_destroy(&presenter);

    const bool ok = tail_ms < (kicks != 0u ? 20.0 : 28.0) && skipped >= 1u && skipped <= frames / 30u &&
        shown + skipped == frames;
    std::printf("%s %s: %.1f ms from PRESENT to flip after a hitch, %u flips skipped\n",
        ok ? "PASS" : "FAIL", label, tail_ms, skipped);
    return ok;
}

// A game that keeps its grid, at every phase against the display. Some phases wait for the
// display on every frame, and those lose no flip either.
bool testHealthyGameKeepsEveryFlip()
{
    constexpr uint32_t kFrames = 75u;
    bool ok = true, late = false;
    unsigned skipped = 0u;
    for (int phase_ms = 1; phase_ms <= 15; phase_ms += 2) {
        next_display_cfg = {kRefresh60Ns, true, 8000};
        FrameClockGuard clock_guard(true);
        RecompD3dPresenter *presenter = nullptr;
        if (recomp_d3d_presenter_create(&kConfig, &presenter) != RECOMP_D3D_PRESENTER_OK) return false;
        GridGame game(presenter, 1u, GridGame::kInterval + std::chrono::milliseconds(phase_ms));
        for (uint32_t i = 0u; i < kFrames; ++i) game.step(0);
        late |= game.fell_behind;
        recomp_d3d_presenter_flush(presenter, true);
        const unsigned phase_skipped = active_display->discarded_presents.load();
        skipped += phase_skipped;
        ok &= active_display->flips.size() + phase_skipped == kFrames;
        ok &= phase_skipped == 0u || game.fell_behind; // evaluated per phase so one jittery run does not excuse others
        recomp_d3d_presenter_destroy(&presenter);
    }
    std::printf("%s a game on its grid keeps every flip (%u skipped%s)\n", ok ? "PASS" : "FAIL", skipped,
        late ? ", this PC fell behind" : "");

    // A synchronous flush(true) wait on the worker must not count as a late PRESENT gap.
    next_display_cfg = {kRefresh60Ns, true, 6000};
    FrameClockGuard flush_guard(true);
    RecompD3dPresenter *flush_presenter = nullptr;
    if (recomp_d3d_presenter_create(&kConfig, &flush_presenter) != RECOMP_D3D_PRESENTER_OK) return false;
    GridGame flush_game(flush_presenter, 1u, GridGame::kInterval + std::chrono::milliseconds(10));
    for (uint32_t i = 0u; i < 60u; ++i) flush_game.step(3000, false, i == 10u);
    const bool flushed = recomp_d3d_presenter_flush(flush_presenter, true) == RECOMP_D3D_PRESENTER_OK;
    const unsigned flush_skipped = active_display->discarded_presents.load();
    const bool flush_ok = flush_game.submit_ok && flushed &&
        active_display->flips.size() + flush_skipped == flush_game.submit_ns.size() &&
        (flush_skipped == 0u || flush_game.fell_behind);
    recomp_d3d_presenter_destroy(&flush_presenter);
    std::printf("%s a synchronous flush wait does not trip gap catch-up (%u skipped%s)\n",
        flush_ok ? "PASS" : "FAIL", flush_skipped, flush_game.fell_behind ? ", this PC fell behind" : "");
    return ok && flush_ok;
}

// A rewind inside the frame's budget: the next frame still starts on time, but this one misses its
// refresh, and every later picture waits one more. every: frames between more such rewinds, 0 for one.
bool testRewindDrains(int phase_ms, int64_t rewind_us, unsigned every)
{
    next_display_cfg = {kRefresh60Ns, true, 500};
    FrameClockGuard clock_guard(true);
    RecompD3dPresenter *presenter = nullptr;
    if (recomp_d3d_presenter_create(&kConfig, &presenter) != RECOMP_D3D_PRESENTER_OK) return false;
    GridGame game(presenter, 1u, GridGame::kInterval + std::chrono::milliseconds(phase_ms));
    for (unsigned i = 0u; i < 10u; ++i) game.step(3000);
    for (unsigned i = 0u; i < 120u; ++i)
        game.step((every != 0u ? i % every == 0u : i == 0u) ? 3000 + rewind_us : 3000);
    recomp_d3d_presenter_flush(presenter, true);
    // Each rewind brings the wait back, so look at more than one drain's worth of frames.
    const double tail_ms = game.tailMs(50u);
    const unsigned skipped = active_display->discarded_presents.load();
    recomp_d3d_presenter_destroy(&presenter);
    const bool ok = tail_ms < 12.0 && skipped >= 1u && skipped <= 4u;
    std::printf("%s %lld ms rewind at phase %d%s: %.1f ms from PRESENT to flip, %u flips skipped\n",
        ok ? "PASS" : "FAIL", static_cast<long long>(rewind_us / 1000), phase_ms,
        every != 0u ? ", again and again" : "", tail_ms, skipped);
    return ok;
}

// A GPU whose normal render time already waits every frame at its phase loses at most one probe flip
// before suppressing gap-driven drops; a phase that was not waiting, or a small rewind followed by larger
// ones, still drains.
bool testPhaseWaitingGameKeepsFlipsOnSpikes()
{
    bool ok = true, late = false;
    unsigned waiting_skipped = 0u;
    // Include both 15-frame and 16-frame cadences: 16 frames lands a spike right after the probe flip.
    for (unsigned cadence : {15u, 16u}) {
        for (int phase_ms : {8, 10, 11, 12}) {
            if (cadence == 16u && phase_ms != 10) continue;
            next_display_cfg = {kRefresh60Ns, true, 6000};
            FrameClockGuard clock_guard(true);
            RecompD3dPresenter *presenter = nullptr;
            if (recomp_d3d_presenter_create(&kConfig, &presenter) != RECOMP_D3D_PRESENTER_OK) return false;
            GridGame game(presenter, 1u, GridGame::kInterval + std::chrono::milliseconds(phase_ms));
            for (unsigned i = 0u; i < 180u; ++i) game.step(i > 0u && i % cadence == 0u ? 8000 : 3000);
            const bool flushed = recomp_d3d_presenter_flush(presenter, true) == RECOMP_D3D_PRESENTER_OK;
            const unsigned skipped = active_display->discarded_presents.load();
            waiting_skipped += skipped;
            late |= game.fell_behind;
            ok &= game.submit_ok && flushed && active_display->flips.size() + skipped == game.submit_ns.size();
            ok &= skipped <= 1u || game.fell_behind; // evaluated per phase so one jittery run does not excuse others
            recomp_d3d_presenter_destroy(&presenter);
        }
    }
    std::printf("%s a phase-waiting GPU suppresses repeated drops on spikes (%u skipped across 5 runs%s)\n",
        ok ? "PASS" : "FAIL", waiting_skipped, late ? ", this PC fell behind" : "");

    next_display_cfg = {kRefresh60Ns, true, 6000};
    FrameClockGuard clock_guard(true);
    RecompD3dPresenter *presenter = nullptr;
    if (recomp_d3d_presenter_create(&kConfig, &presenter) != RECOMP_D3D_PRESENTER_OK) return false;
    GridGame game(presenter, 1u, GridGame::kInterval + std::chrono::milliseconds(4));
    for (unsigned i = 0u; i < 10u; ++i) game.step(3000);
    game.step(8000);
    for (unsigned i = 0u; i < 90u; ++i) game.step(3000);
    recomp_d3d_presenter_flush(presenter, true);
    const double tail_ms = game.tailMs(40u);
    const unsigned phase4_skipped = active_display->discarded_presents.load();
    recomp_d3d_presenter_destroy(&presenter);
    const bool phase4_ok = tail_ms < 23.0 && phase4_skipped >= 1u && phase4_skipped <= 2u;
    std::printf("%s a non-waiting phase still drains after a 5 ms spike (%.1f ms, %u skipped)\n",
        phase4_ok ? "PASS" : "FAIL", tail_ms, phase4_skipped);

    // A qualifying rewind during Probing or Suppressed must still drain once cooldown expires, even with no
    // further spikes afterward (covers both a post-probe 6 ms rewind and a 3.5 ms + 6 ms sequence).
    bool sub_ok = true;
    for (bool small_first : {false, true}) {
        next_display_cfg = {kRefresh60Ns, true, 500};
        FrameClockGuard sub_guard(true);
        presenter = nullptr;
        if (recomp_d3d_presenter_create(&kConfig, &presenter) != RECOMP_D3D_PRESENTER_OK) return false;
        GridGame sub_game(presenter, 1u, GridGame::kInterval + std::chrono::milliseconds(10));
        for (unsigned i = 0u; i < 10u; ++i) sub_game.step(3000);
        sub_game.step(9000); // first 6 ms rewind -> probe flip around offset +31
        for (unsigned i = 1u; i <= 400u; ++i) {
            if (!small_first && i == 32u) sub_game.step(9000); // second 6 ms rewind during Probing, then none
            else if (small_first && i == 32u) sub_game.step(6500); // 3.5 ms rewind -> Suppressed
            else if (small_first && i == 45u) sub_game.step(9000); // 6 ms rewind during Suppressed, then none
            else sub_game.step(3000);
        }
        const bool flushed = recomp_d3d_presenter_flush(presenter, true) == RECOMP_D3D_PRESENTER_OK;
        const double sub_tail_ms = sub_game.tailMs(50u);
        const unsigned sub_skipped = active_display->discarded_presents.load();
        const bool accounted = sub_game.submit_ok && flushed &&
            active_display->flips.size() + sub_skipped == sub_game.submit_ns.size();
        recomp_d3d_presenter_destroy(&presenter);
        const bool case_ok = accounted && sub_tail_ms < 12.0 && sub_skipped >= 2u;
        std::printf("%s deferred post-probe rewind recovers with no later spikes (%s, %.1f ms, %u skipped)\n",
            case_ok ? "PASS" : "FAIL", small_first ? "3.5+6 ms" : "6 ms", sub_tail_ms, sub_skipped);
        sub_ok &= case_ok;
    }
    return ok && phase4_ok && sub_ok;
}

// One late frame that queued nothing must not cost a flip once the grid drifts to a phase that waits.
bool testLateFrameWithoutQueueIsForgotten()
{
    next_display_cfg = {kRefresh60Ns, true, 8000};
    FrameClockGuard clock_guard(true);
    RecompD3dPresenter *presenter = nullptr;
    if (recomp_d3d_presenter_create(&kConfig, &presenter) != RECOMP_D3D_PRESENTER_OK) return false;
    GridGame game(presenter, 1u, GridGame::kInterval + std::chrono::milliseconds(2));
    for (unsigned i = 0u; i < 10u; ++i) game.step(0);
    game.step(0, true);
    for (unsigned i = 0u; i < 10u; ++i) game.step(0);
    for (unsigned i = 0u; i < 10u; ++i) {
        game.next_frame += std::chrono::milliseconds(1); // netplay's micro-steps
        game.step(0);
    }
    for (unsigned i = 0u; i < 50u; ++i) game.step(0);
    const bool flushed = recomp_d3d_presenter_flush(presenter, true) == RECOMP_D3D_PRESENTER_OK;
    const unsigned skipped = active_display->discarded_presents.load();
    const bool accounted = game.submit_ok && flushed && active_display->flips.size() + skipped == game.submit_ns.size();
    recomp_d3d_presenter_destroy(&presenter);
    const bool ok = accounted && (skipped == 0u || game.fell_behind);
    std::printf("%s a late frame that queued nothing is forgotten (%u skipped%s)\n", ok ? "PASS" : "FAIL",
        skipped, game.fell_behind ? ", this PC fell behind" : "");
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
    for (uint32_t swap = 1u; swap <= 100u; ++swap) submitFrame(presenter, swap, 1u);
    recomp_d3d_presenter_flush(presenter, true);
    const size_t shown = active_display->flips.size();
    recomp_d3d_presenter_destroy(&presenter);
    const bool ok = shown >= 96u && shown < 100u; // one flip per 30 waits
    std::printf("%s a slow GPU shows %zu of 100 frames\n", ok ? "PASS" : "FAIL", shown);
    return ok;
}

// 90 frames that wait for the display. Returns how many lost their flip; every other command must still run.
bool runBlockedFrames(bool frame_clock, unsigned *skipped, size_t *flips = nullptr)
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
    unsigned last = 0u, shown = 0u;
    for (const auto &f : d.flips) {
        ok &= f.swap >= last; // in order
        shown += f.swap != last;
        last = f.swap;
    }
    ok &= last == kFrames && shown + *skipped == kFrames;
    if (flips != nullptr) *flips = d.flips.size();
    recomp_d3d_presenter_destroy(&presenter);
    return ok;
}

bool testSkippedFlipKeepsOtherWork()
{
    unsigned skipped = 0u;
    bool ok = runBlockedFrames(true, &skipped) && skipped >= 1u && skipped <= 3u;
    std::printf("%s a skipped flip keeps the frame's other work (%u skipped)\n", ok ? "PASS" : "FAIL", skipped);

    unsigned offline = 0u, interpolated = 0u, unused = 0u;
    size_t online_flips = 0u, offline_flips = 0u;
    bool kept = runBlockedFrames(false, &offline);
    recomp_d3d_presenter_set_fps(120u);
    kept &= runBlockedFrames(true, &interpolated, &online_flips);
    // No Swap polls present_ready here, so nothing reports a guest wait offline.
    kept &= runBlockedFrames(false, &unused, &offline_flips);
    recomp_d3d_presenter_set_fps(60u);
    kept &= offline == 0u && interpolated == 0u;
    std::printf("%s offline play and interpolation keep every flip (%u, %u skipped)\n",
        kept ? "PASS" : "FAIL", offline, interpolated);
    const bool lagged = online_flips + 20u < offline_flips;
    std::printf("%s online interpolation gives up in-between pictures to catch up (%zu flips, %zu without)\n",
        lagged ? "PASS" : "FAIL", online_flips, offline_flips);
    return ok && kept && lagged;
}

bool testModalLoopResolvesPendingVisibility()
{
    next_display_cfg = {kRefresh60Ns, true, 0, true};
    RecompD3dPresenter *presenter = nullptr;
    if (recomp_d3d_presenter_create(&kConfig, &presenter) != RECOMP_D3D_PRESENTER_OK) return false;
    FakeDisplay &d = *active_display;
    d.enter_modal_loop.store(true, std::memory_order_release);
    RecompD3dPresenterCommand wake_cmd{};
    wake_cmd.type = RECOMP_D3D_PRESENTER_COMMAND_CLEAR;
    wake_cmd.data.clear = {true, false, false, 0xff000000u, 1.0f, 0u, {}};
    bool ok = recomp_d3d_presenter_submit(presenter, &wake_cmd) == RECOMP_D3D_PRESENTER_OK &&
        recomp_d3d_presenter_flush(presenter, false) == RECOMP_D3D_PRESENTER_OK;
    const auto enter_deadline = Clock::now() + std::chrono::seconds(2);
    while (!d.modal_entered.load(std::memory_order_acquire) && Clock::now() < enter_deadline) Sleep(2);
    ok &= d.modal_entered.load(std::memory_order_acquire);

    {
        std::lock_guard<std::mutex> lock(d.log_mutex);
        d.visibility_pending_polls = 3u;
    }
    RecompD3dPresenterCommand cmd{};
    cmd.type = RECOMP_D3D_PRESENTER_COMMAND_VISIBILITY_BEGIN;
    ok &= recomp_d3d_presenter_submit(presenter, &cmd) == RECOMP_D3D_PRESENTER_OK;
    cmd = {};
    cmd.type = RECOMP_D3D_PRESENTER_COMMAND_VISIBILITY_END;
    cmd.data.visibility_index = 7u;
    ok &= recomp_d3d_presenter_submit(presenter, &cmd) == RECOMP_D3D_PRESENTER_OK;
    // Submit one packet only; later idle timer ticks must finish polling the pending query.
    ok &= recomp_d3d_presenter_flush(presenter, false) == RECOMP_D3D_PRESENTER_OK;

    bool complete = false;
    uint32_t pixels = 0u;
    const auto resolve_deadline = Clock::now() + std::chrono::seconds(2);
    while (ok && !complete && Clock::now() < resolve_deadline) {
        ok &= recomp_d3d_presenter_visibility_result(presenter, 7u, &complete, &pixels) ==
            RECOMP_D3D_PRESENTER_OK;
        if (!complete) Sleep(5);
    }
    ok &= complete && pixels == 107u;
    d.exit_modal_loop.store(true, std::memory_order_release);
    ok &= recomp_d3d_presenter_destroy(&presenter) == RECOMP_D3D_PRESENTER_OK;
    std::printf("%s pending visibility query resolves during modal loop without extra packets\n",
        ok ? "PASS" : "FAIL");
    return ok;
}

// Swap's guest wait sleeps until a slot is freed, so a packet without a signal is a stall.
bool testEachPacketSignalsItsSlot()
{
    constexpr unsigned kPackets = 5u;
    next_display_cfg = {kRefresh60Ns, true, 0, true};
    RecompD3dPresenter *presenter = nullptr;
    if (recomp_d3d_presenter_create(&kConfig, &presenter) != RECOMP_D3D_PRESENTER_OK) return false;
    const unsigned before = slot_signals.load();
    bool ok = true;
    for (unsigned i = 1u; i <= kPackets; ++i) {
        RecompD3dPresenterCommand cmd{};
        cmd.type = RECOMP_D3D_PRESENTER_COMMAND_CLEAR;
        cmd.data.clear = {true, false, false, 0xff000000u, 1.0f, 0u, {}};
        ok &= recomp_d3d_presenter_submit(presenter, &cmd) == RECOMP_D3D_PRESENTER_OK &&
            recomp_d3d_presenter_flush(presenter, true) == RECOMP_D3D_PRESENTER_OK;
        // The worker signals just after it frees the slot that ends the flush.
        const auto deadline = Clock::now() + std::chrono::seconds(2);
        while (slot_signals.load() - before < i && Clock::now() < deadline) Sleep(1);
        ok &= slot_signals.load() - before == i;
    }
    ok &= recomp_d3d_presenter_destroy(&presenter) == RECOMP_D3D_PRESENTER_OK;
    std::printf("%s the worker wakes Swap's guest wait once for each freed slot\n", ok ? "PASS" : "FAIL");
    return ok;
}

} // namespace

int main()
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST); // the game's frame pacing, on a busy PC too
    bool ok = true;
    ok &= testHitchLatency("fight, 60 Hz display", kRefresh60Ns, true, 1u);
    ok &= testHitchLatency("fight, 60 Hz display paced here", kRefresh60Ns, false, 1u);
    ok &= testHitchLatency("fight, 59.94 Hz display", kRefresh5994Ns, true, 1u);
    ok &= testHitchLatency("menu, 60 Hz display", kRefresh60Ns, true, 0u);
    ok &= testHitchLatency("fight, three kicks a frame", kRefresh60Ns, true, 3u);
    ok &= testHealthyGameKeepsEveryFlip();
    ok &= testRewindDrains(10, 6000, 0u);
    ok &= testRewindDrains(10, 6000, 15u);
    ok &= testPhaseWaitingGameKeepsFlipsOnSpikes();
    ok &= testLateFrameWithoutQueueIsForgotten();
    ok &= testSlowGpuKeepsItsPicture();
    ok &= testSkippedFlipKeepsOtherWork();
    ok &= testModalLoopResolvesPendingVisibility();
    ok &= testEachPacketSignalsItsSlot();
    return ok ? 0 : 1;
}
