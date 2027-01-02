// SPDX-License-Identifier: GPL-3.0-or-later
#include "audio_matrix_ramp.h"
#include "audio_output.h"

#include <SDL3/SDL.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <chrono>
#include <thread>
#include <unistd.h>
#include <vector>

extern "C" void recomp_audio_output_test_reset(void);
extern "C" void recomp_audio_output_test_lose_device(void);
extern "C" void recomp_audio_output_test_lose_reverb_device(void);
extern "C" void recomp_audio_output_test_fail_wet_put(int fail);
extern "C" const void *recomp_audio_output_test_voice_stream(uint32_t slot);
extern "C" const void *recomp_audio_output_test_voice_wet_stream(uint32_t slot);
extern "C" uint64_t recomp_audio_output_test_voice_bytes(uint32_t slot);
extern "C" void recomp_audio_output_test_retry_now(void);
extern "C" void recomp_audio_output_test_set_reverb_postmix_detached(int detached);
extern "C" void recomp_audio_output_test_reverb_postmix(int channels, int freq, float *buffer, int bytes);
extern "C" void recomp_audio_output_test_set_dump_postmix_detached(int detached);
extern "C" void recomp_audio_output_test_fail_dump_read(int fail);
extern "C" int recomp_audio_output_test_dump_converter_failed(void);
extern "C" int recomp_audio_output_test_dump_converter_queued(void);
extern "C" void recomp_audio_output_test_reattach_capture(int channels, int freq);
extern "C" void recomp_audio_output_test_dump_postmix(int channels, int freq, float *buffer, int bytes);

struct ReverbProbeGuard {
    ReverbProbeGuard() { recomp_audio_output_test_set_reverb_postmix_detached(1); }
    ~ReverbProbeGuard() { recomp_audio_output_test_set_reverb_postmix_detached(0); }
};

struct DumpProbeGuard {
    DumpProbeGuard() { recomp_audio_output_test_set_dump_postmix_detached(1); }
    ~DumpProbeGuard() { recomp_audio_output_test_set_dump_postmix_detached(0); }
};

static void check_fail(const char *expr, const char *file, int line)
{
    std::fprintf(stderr, "Check failed at %s:%d: %s\n", file, line, expr);
    std::abort();
}
#define CHECK(expr) do { if (!(expr)) check_fail(#expr, __FILE__, __LINE__); } while (0)

int main()
{
    // The dummy driver needs no audio device, so initialization must succeed.
    setenv("SDL_AUDIO_DRIVER", "dummy", 1);

    // Initially disabled before init
    CHECK(recomp_audio_output_enabled() == 0);
    // The speaker count reads the environment only.
    setenv("RECOMP_AUDIO_SURROUND", "0", 1);
    CHECK(recomp_audio_output_speakers() == 2);
    setenv("RECOMP_AUDIO_SURROUND", "1", 1);
    CHECK(recomp_audio_output_speakers() == 6);
    unsetenv("RECOMP_AUDIO_SURROUND");

    // Test with valid gain first so real SDL audio initialization is exercised
    setenv("RECOMP_AUDIO_GAIN", "0.5", 1);
    recomp_audio_output_initialize();
    CHECK(recomp_audio_output_enabled() != 0);
    // Open device caches speaker count so hot routing paths skip getenv.
    setenv("RECOMP_AUDIO_SURROUND", "1", 1);
    CHECK(recomp_audio_output_speakers() == 2);
    unsetenv("RECOMP_AUDIO_SURROUND");

    // Test submitting audio
    std::vector<int16_t> pcm_stereo_16(480 * 2, 0);
    for (size_t i = 0; i < pcm_stereo_16.size(); ++i) {
        pcm_stereo_16[i] = static_cast<int16_t>(1000 * std::sin(i * 0.1));
    }

    // Submit stereo 48000 Hz 16-bit
    recomp_audio_output_submit(
        0, reinterpret_cast<const uint8_t *>(pcm_stereo_16.data()),
        static_cast<uint32_t>(pcm_stereo_16.size() * sizeof(int16_t)),
        48000, 2, 16, 0);

    // Submit mono 22050 Hz 8-bit
    std::vector<uint8_t> pcm_mono_8(220, 128);
    recomp_audio_output_submit(
        1, pcm_mono_8.data(), static_cast<uint32_t>(pcm_mono_8.size()),
        22050, 1, 8, -600);

    // Submit stereo 48000 Hz 32-bit float, as the HRTF mixer does
    std::vector<float> pcm_float(480 * 2, 0.25f);
    recomp_audio_output_submit(
        2, static_cast<const uint8_t *>(static_cast<const void *>(pcm_float.data())),
        static_cast<uint32_t>(pcm_float.size() * sizeof(float)),
        48000, 2, 32, 0);

    // Test invalid submissions (should be safely dropped)
    recomp_audio_output_submit(999, pcm_mono_8.data(), 10, 44100, 1, 8, 0); // invalid slot
    recomp_audio_output_submit(0, nullptr, 100, 44100, 1, 8, 0); // null pcm
    recomp_audio_output_submit(0, pcm_mono_8.data(), 3, 44100, 2, 16, 0); // unaligned block

    // Test reset voice
    const float stereo_dry[] = {1.0f, 0.0f, 0.0f, 1.0f};
    const float silent_wet[] = {0.0f, 0.0f, 0.0f, 0.0f};
    CHECK(recomp_audio_output_set_voice_routing(1, 2, stereo_dry, silent_wet));
    recomp_audio_output_reset_voice(0);
    recomp_audio_output_reset_voice(1);
    recomp_audio_output_reset_voice(255);

    // Shutdown
    recomp_audio_output_shutdown();
    CHECK(recomp_audio_output_enabled() == 0);

    // A 5.1 master hands the stereo reverb device six channels; its return
    // must still reach FL/FR (issue #145 regression: it was silenced).
    recomp_audio_output_test_reset();
    setenv("RECOMP_AUDIO_GAIN", "1", 1);
    setenv("RECOMP_AUDIO_SURROUND", "1", 1);
    recomp_audio_output_initialize();
    CHECK(recomp_audio_output_enabled() != 0);
    const RecompAudioReverb hall = {-1000, -100, 0.0f, 1.49f, 0.83f, -2602, 0.007f,
        200, 0.011f, 100.0f, 100.0f, 5000.0f};
    CHECK(recomp_audio_output_set_reverb(&hall));
    std::vector<float> mix(480 * 6, 0.0f);
    mix[0] = mix[1] = 1.0f;  // an impulse in FL/FR, where SDL upmixes the wet pair
    bool front = false, other = false;
    {
        ReverbProbeGuard probe;
        for (int block = 0; block < 20; ++block) {
            recomp_audio_output_test_reverb_postmix(6, 48000, mix.data(),
                static_cast<int>(mix.size() * sizeof(float)));
            for (size_t i = 0; i < mix.size(); ++i) {
                (i % 6 < 2 ? front : other) |= mix[i] != 0.0f;
            }
            std::fill(mix.begin(), mix.end(), 0.0f);
        }
    }
    CHECK(front);
    CHECK(!other);
    recomp_audio_output_shutdown();
    unsetenv("RECOMP_AUDIO_SURROUND");

    // A voice's volume change eases in like XAudio2's instead of stepping,
    // which clicked on macOS and Linux (issue #145). Slot 4 is routed; slot
    // 257, like the hit voices, takes the default matrix (issue #212).
    for (const uint32_t slot : {4u, 257u}) {
        recomp_audio_output_test_reset();
        char capture[] = "/tmp/recomp_gain_ramp_XXXXXX";
        const int capture_fd = mkstemp(capture);
        CHECK(capture_fd >= 0);
        close(capture_fd);
        unlink(capture);  // the capture never overwrites a file
        setenv("RECOMP_AUDIO_CAPTURE", capture, 1);
        recomp_audio_output_initialize();
        CHECK(recomp_audio_output_enabled() != 0);
        const float front_dry[] = {1.0f, 0.0f, 0.0f, 1.0f};
        const float no_wet[] = {0.0f, 0.0f, 0.0f, 0.0f};
        if (slot == 4u) CHECK(recomp_audio_output_set_voice_routing(slot, 2, front_dry, no_wet));
        std::vector<float> level(4800 * 2, 0.5f);  // 100 ms of DC
        const uint32_t level_bytes = static_cast<uint32_t>(level.size() * sizeof(float));
        recomp_audio_output_submit(slot, static_cast<const uint8_t *>(static_cast<const void *>(level.data())), level_bytes, 48000, 2, 32, 0);
        // Change the volume while the first chunk plays, as the game does, in
        // 2 ms chunks like game-thread pumps: each must continue the ramp.
        std::this_thread::sleep_for(std::chrono::milliseconds(80));
        for (uint32_t done = 0; done < level_bytes; done += 96u * 2u * sizeof(float)) {
            recomp_audio_output_submit(slot, static_cast<const uint8_t *>(static_cast<const void *>(level.data())) + done,
                96u * 2u * sizeof(float), 48000, 2, 32, -600);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        recomp_audio_output_shutdown();
        unsetenv("RECOMP_AUDIO_CAPTURE");
        FILE *wav = std::fopen(capture, "rb");
        CHECK(wav != nullptr);
        std::fseek(wav, 44, SEEK_SET);
        // Past the resampler's ringing on the step up from silence, the level
        // must glide from 0.5 to -6 dB; the unramped gain jumped there.
        float frame[2], previous = 0.0f, largest = 0.0f;
        int sounding = 0;
        while (std::fread(frame, sizeof frame, 1, wav) == 1) {
            sounding = frame[0] > 0.1f ? sounding + 1 : 0;
            if (sounding > 64) largest = std::max(largest, std::fabs(frame[0] - previous));
            previous = frame[0];
        }
        std::fclose(wav);
        unlink(capture);
        CHECK(largest > 0.0f && largest < 0.01f);
    }

    // An unrouted mono voice (the hit voices) reaches front left and right
    // alike, as SDL's own mono conversion did, and no other speaker (#212, #217).
    recomp_audio_output_test_reset();
    char mono_capture[] = "/tmp/recomp_mono_route_XXXXXX";
    const int mono_fd = mkstemp(mono_capture);
    CHECK(mono_fd >= 0);
    close(mono_fd);
    unlink(mono_capture);  // the capture never overwrites a file
    setenv("RECOMP_AUDIO_CAPTURE", mono_capture, 1);
    setenv("RECOMP_AUDIO_SURROUND", "1", 1);
    recomp_audio_output_initialize();
    CHECK(recomp_audio_output_enabled() != 0);
    std::vector<float> mono(4800, 0.5f);  // 100 ms of DC
    recomp_audio_output_submit(257, static_cast<const uint8_t *>(static_cast<const void *>(mono.data())),
        static_cast<uint32_t>(mono.size() * sizeof(float)), 48000, 1, 32, 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    recomp_audio_output_shutdown();
    unsetenv("RECOMP_AUDIO_SURROUND");
    unsetenv("RECOMP_AUDIO_CAPTURE");
    FILE *mono_wav = std::fopen(mono_capture, "rb");
    CHECK(mono_wav != nullptr);
    uint16_t capture_channels = 0;
    std::fseek(mono_wav, 22, SEEK_SET);
    CHECK(std::fread(&capture_channels, sizeof capture_channels, 1, mono_wav) == 1);
    CHECK(capture_channels >= 2 && capture_channels <= 8);
    std::fseek(mono_wav, 44, SEEK_SET);
    float speaker[8];
    int fronts = 0;
    bool elsewhere = false;
    while (std::fread(speaker, sizeof(float), capture_channels, mono_wav) == capture_channels) {
        if (speaker[0] > 0.1f && std::fabs(speaker[0] - speaker[1]) < 1e-6f) ++fronts;
        for (uint16_t c = 2; c < capture_channels; ++c) elsewhere |= speaker[c] != 0.0f;
    }
    std::fclose(mono_wav);
    unlink(mono_capture);
    CHECK(fronts > 1000);
    // A stereo master has no speaker past the fronts to look at.
    if (capture_channels == 2) std::puts("SKIP mono routing past the fronts: the host gave only a stereo master");
    else CHECK(!elsewhere);

    // The ramp eases linearly over its quantum however the chunks split it,
    // and a change mid-ramp restarts from the level it had reached.
    RecompMatrixRamp ramp{};
    float loud[RecompMatrixRamp::kEntries] = {1.0f}, quiet[RecompMatrixRamp::kEntries] = {0.5f};
    ramp.retarget(loud, 480u);
    CHECK(!ramp.easing(0u) && ramp.atFrame(0u, 0u) == 1.0f);  // the first target applies at once
    ramp.retarget(quiet, 480u);
    for (uint32_t chunk = 0; chunk < 5u; ++chunk, ramp.advance(96u)) {
        for (uint32_t f = 0; f < 96u; ++f) {
            const float expected = 1.0f - 0.5f * static_cast<float>(chunk * 96u + f + 1u) / 480.0f;
            CHECK(std::fabs(ramp.atFrame(0u, f) - expected) < 1e-6f);
        }
    }
    CHECK(!ramp.easing(0u) && ramp.atFrame(0u, 0u) == 0.5f);
    ramp.retarget(loud, 480u);
    ramp.advance(240u);  // halfway: 0.75
    ramp.retarget(quiet, 480u);
    CHECK(std::fabs(ramp.atFrame(0u, 0u) - (0.75f - 0.25f / 480.0f)) < 1e-6f);

    // No audio driver at start: the game stays ready and silent, and one retry
    // per period opens the device once there is one.
    recomp_audio_output_test_reset();
    CHECK(SDL_SetHintWithPriority(SDL_HINT_AUDIO_DRIVER, "missing", SDL_HINT_OVERRIDE));
    const float wet_send[] = {0.5f, 0.0f, 0.0f, 0.5f};
    const uint32_t stereo_bytes = static_cast<uint32_t>(pcm_stereo_16.size() * sizeof(int16_t));
    const auto play = [&](uint32_t slot) {
        recomp_audio_output_submit(slot, reinterpret_cast<const uint8_t *>(pcm_stereo_16.data()),
            stereo_bytes, 48000, 2, 16, 0);
    };
    recomp_audio_output_initialize();
    CHECK(recomp_audio_output_ready() && !recomp_audio_output_enabled());
    CHECK(!recomp_audio_output_set_voice_routing(4, 2, stereo_dry, wet_send));  // no reverb set yet
    CHECK(recomp_audio_output_set_reverb(&hall));
    CHECK(recomp_audio_output_set_voice_routing(4, 2, stereo_dry, wet_send));
    for (int i = 0; i < 3; ++i) {
        recomp_audio_output_test_retry_now();
        play(4);
        CHECK(recomp_audio_output_ready() && !recomp_audio_output_enabled());
    }
    CHECK(SDL_SetHintWithPriority(SDL_HINT_AUDIO_DRIVER, "dummy", SDL_HINT_OVERRIDE));
    play(4);
    CHECK(!recomp_audio_output_enabled());  // throttled
    recomp_audio_output_test_retry_now();
    std::thread([&] { play(4); }).join();
    CHECK(!recomp_audio_output_enabled());  // only the owner thread opens
    play(4);
    CHECK(recomp_audio_output_enabled());
    const auto reverb_sounds = [&] {
        ReverbProbeGuard probe;
        std::vector<float> block(480 * 2, 0.0f);
        block[0] = block[1] = 1.0f;
        bool sounds = false;
        for (int i = 0; i < 20; ++i) {
            recomp_audio_output_test_reverb_postmix(2, 48000, block.data(),
                static_cast<int>(block.size() * sizeof(float)));
            for (float &sample : block) { sounds |= sample != 0.0f; sample = 0.0f; }
        }
        return sounds;
    };
    CHECK(reverb_sounds());

    // Wet device loss detected on an already-bound looping voice without
    // opening a new slot: dry playback continues and reverb recovers.
    CHECK(recomp_audio_output_set_voice_routing(0, 2, stereo_dry, silent_wet));
    play(0);
    play(4);
    const void *const dry_stream_0 = recomp_audio_output_test_voice_stream(0);
    const void *const dry_stream_4 = recomp_audio_output_test_voice_stream(4);
    CHECK(dry_stream_0 != nullptr && recomp_audio_output_test_voice_wet_stream(0) == nullptr);
    CHECK(dry_stream_4 != nullptr && recomp_audio_output_test_voice_wet_stream(4) != nullptr);
    const uint64_t dry_bytes_4_detach = recomp_audio_output_test_voice_bytes(4);
    recomp_audio_output_test_lose_reverb_device();
    std::thread([&] { play(4); }).join();  // detached wet stream detected on existing slot
    CHECK(recomp_audio_output_enabled() && recomp_audio_output_ready());
    CHECK(recomp_audio_output_test_voice_stream(4) == dry_stream_4);
    CHECK(recomp_audio_output_test_voice_wet_stream(4) == nullptr);
    CHECK(recomp_audio_output_test_voice_bytes(4) > dry_bytes_4_detach);
    recomp_audio_output_initialize();
    CHECK(recomp_audio_output_enabled() && !reverb_sounds());
    CHECK(recomp_audio_output_test_voice_stream(0) == dry_stream_0);
    CHECK(recomp_audio_output_test_voice_stream(4) == dry_stream_4);
    const uint64_t dry_bytes_4_throttled = recomp_audio_output_test_voice_bytes(4);
    play(4);
    CHECK(recomp_audio_output_enabled() && !reverb_sounds());
    CHECK(recomp_audio_output_test_voice_bytes(4) > dry_bytes_4_throttled);
    recomp_audio_output_test_retry_now();
    play(4);
    CHECK(recomp_audio_output_enabled() && reverb_sounds());
    CHECK(recomp_audio_output_test_voice_stream(0) == dry_stream_0);
    CHECK(recomp_audio_output_test_voice_stream(4) == dry_stream_4);
    CHECK(recomp_audio_output_test_voice_wet_stream(4) != nullptr);

    // Wet bind failure on a new slot closes only reverb: healthy dry voices
    // keep playing, and reverb recovers once the retry window passes.
    CHECK(recomp_audio_output_set_voice_routing(6, 2, stereo_dry, wet_send));
    recomp_audio_output_test_lose_reverb_device();
    play(6);  // wet bind fails; dry stream still opens and plays
    CHECK(recomp_audio_output_enabled() && recomp_audio_output_ready());
    CHECK(recomp_audio_output_test_voice_stream(6) != nullptr);
    CHECK(recomp_audio_output_test_voice_wet_stream(6) == nullptr);
    CHECK(recomp_audio_output_test_voice_bytes(6) > 0);
    recomp_audio_output_initialize();
    CHECK(recomp_audio_output_enabled() && !reverb_sounds());
    CHECK(recomp_audio_output_test_voice_stream(0) == dry_stream_0);
    CHECK(recomp_audio_output_test_voice_stream(4) == dry_stream_4);
    CHECK(recomp_audio_output_test_voice_wet_stream(4) == nullptr);
    const uint64_t dry_bytes_0_before = recomp_audio_output_test_voice_bytes(0);
    const uint64_t dry_bytes_4_before = recomp_audio_output_test_voice_bytes(4);
    play(0);
    play(4);
    CHECK(recomp_audio_output_enabled() && !reverb_sounds());  // throttled, dry still plays
    CHECK(recomp_audio_output_test_voice_stream(0) == dry_stream_0);
    CHECK(recomp_audio_output_test_voice_stream(4) == dry_stream_4);
    CHECK(recomp_audio_output_test_voice_bytes(0) > dry_bytes_0_before);
    CHECK(recomp_audio_output_test_voice_bytes(4) > dry_bytes_4_before);
    recomp_audio_output_test_retry_now();
    std::thread([&] { play(4); }).join();
    CHECK(recomp_audio_output_enabled() && !reverb_sounds());  // only the owner thread reopens reverb
    play(4);
    CHECK(recomp_audio_output_enabled() && reverb_sounds());
    CHECK(recomp_audio_output_test_voice_stream(0) == dry_stream_0);
    CHECK(recomp_audio_output_test_voice_stream(4) == dry_stream_4);
    CHECK(recomp_audio_output_test_voice_wet_stream(4) != nullptr);

    // Wet data-submission failure also preserves dry voices and recovers reverb.
    const uint64_t dry_bytes_4_put = recomp_audio_output_test_voice_bytes(4);
    recomp_audio_output_test_fail_wet_put(1);
    play(4);
    recomp_audio_output_test_fail_wet_put(0);
    CHECK(recomp_audio_output_enabled() && recomp_audio_output_ready());
    CHECK(recomp_audio_output_test_voice_stream(4) == dry_stream_4);
    CHECK(recomp_audio_output_test_voice_wet_stream(4) == nullptr);
    CHECK(recomp_audio_output_test_voice_bytes(4) > dry_bytes_4_put);
    recomp_audio_output_initialize();
    CHECK(recomp_audio_output_enabled() && !reverb_sounds());
    CHECK(recomp_audio_output_test_voice_stream(0) == dry_stream_0);
    CHECK(recomp_audio_output_test_voice_stream(4) == dry_stream_4);
    const uint64_t dry_bytes_0_after_put = recomp_audio_output_test_voice_bytes(0);
    const uint64_t dry_bytes_4_after_put = recomp_audio_output_test_voice_bytes(4);
    play(0);
    play(4);
    CHECK(recomp_audio_output_enabled() && !reverb_sounds());
    CHECK(recomp_audio_output_test_voice_bytes(0) > dry_bytes_0_after_put);
    CHECK(recomp_audio_output_test_voice_bytes(4) > dry_bytes_4_after_put);
    recomp_audio_output_test_retry_now();
    play(4);
    CHECK(recomp_audio_output_enabled() && reverb_sounds());
    CHECK(recomp_audio_output_test_voice_stream(0) == dry_stream_0);
    CHECK(recomp_audio_output_test_voice_stream(4) == dry_stream_4);
    CHECK(recomp_audio_output_test_voice_wet_stream(4) != nullptr);

    // Main device loss detected on an already-open slot, even from a background
    // thread: enabled flips false immediately before the owner runs initialize.
    recomp_audio_output_test_lose_device();
    std::thread([&] { play(4); }).join();
    CHECK(recomp_audio_output_ready() && !recomp_audio_output_enabled());
    recomp_audio_output_initialize();
    CHECK(recomp_audio_output_ready() && !recomp_audio_output_enabled());
    CHECK(recomp_audio_output_set_voice_routing(4, 2, wet_send, wet_send));
    CHECK(recomp_audio_output_set_reverb(&hall));
    play(4);
    CHECK(!recomp_audio_output_enabled() && !reverb_sounds());
    recomp_audio_output_test_retry_now();
    play(4);
    CHECK(recomp_audio_output_enabled() && reverb_sounds());

    // Main device loss on a new voice bind also flips enabled false immediately.
    recomp_audio_output_test_lose_device();
    std::thread([&] { play(5); }).join();
    CHECK(recomp_audio_output_ready() && !recomp_audio_output_enabled());
    recomp_audio_output_initialize();
    CHECK(recomp_audio_output_ready() && !recomp_audio_output_enabled());
    recomp_audio_output_test_retry_now();
    play(4);
    CHECK(recomp_audio_output_enabled() && reverb_sounds());
    recomp_audio_output_shutdown();
    CHECK(!recomp_audio_output_ready());

    // Reopening capture on a different device format converts incoming blocks
    // to the original WAV format, flushes them in order when the original
    // format returns without reattaching, and stops feeding a failed converter
    // until it is replaced.
    recomp_audio_output_test_reset();
    char reopen_capture[] = "/tmp/recomp_reopen_capture_XXXXXX";
    const int reopen_fd = mkstemp(reopen_capture);
    CHECK(reopen_fd >= 0);
    close(reopen_fd);
    unlink(reopen_capture);
    setenv("RECOMP_AUDIO_CAPTURE", reopen_capture, 1);
    recomp_audio_output_initialize();
    CHECK(recomp_audio_output_enabled() != 0);
    {
        DumpProbeGuard dump_probe;
        recomp_audio_output_test_reattach_capture(6, 44100);
        std::vector<float> reopened_block(441 * 6, 0.0f);
        for (size_t f = 0; f < 441; ++f) {
            reopened_block[f * 6 + 0] = 0.5f;
            reopened_block[f * 6 + 1] = 0.5f;
        }
        recomp_audio_output_test_dump_postmix(6, 44100, reopened_block.data(),
            static_cast<int>(reopened_block.size() * sizeof(float)));
        // Original format returns on the live callback without reattaching:
        // pending converted frames flush first, then direct copy resumes.
        std::vector<float> direct_block(240 * 2, -0.5f);
        recomp_audio_output_test_dump_postmix(2, 48000, direct_block.data(),
            static_cast<int>(direct_block.size() * sizeof(float)));
        // A converter read failure stops feeding the failed converter until
        // it is replaced, and reports the error once outside the callback.
        recomp_audio_output_test_fail_dump_read(1);
        recomp_audio_output_test_dump_postmix(6, 44100, reopened_block.data(),
            static_cast<int>(reopened_block.size() * sizeof(float)));
        recomp_audio_output_test_fail_dump_read(0);
        CHECK(recomp_audio_output_test_dump_converter_failed() != 0);
        CHECK(recomp_audio_output_test_dump_converter_queued() == 0);
        recomp_audio_output_test_dump_postmix(6, 44100, reopened_block.data(),
            static_cast<int>(reopened_block.size() * sizeof(float)));
        CHECK(recomp_audio_output_test_dump_converter_failed() != 0);
        CHECK(recomp_audio_output_test_dump_converter_queued() == 0);
        recomp_audio_output_initialize();  // reports conversion error once on owner thread
        recomp_audio_output_test_reattach_capture(6, 44100);  // replaces converter and clears failure
        CHECK(recomp_audio_output_test_dump_converter_failed() == 0);
        std::vector<float> recovered_block(441 * 6, 0.0f);
        for (size_t f = 0; f < 441; ++f) {
            recovered_block[f * 6 + 0] = 0.75f;
            recovered_block[f * 6 + 1] = 0.75f;
        }
        recomp_audio_output_test_dump_postmix(6, 44100, recovered_block.data(),
            static_cast<int>(recovered_block.size() * sizeof(float)));
        CHECK(recomp_audio_output_test_dump_converter_failed() == 0);
    }
    recomp_audio_output_shutdown();
    unsetenv("RECOMP_AUDIO_CAPTURE");
    FILE *reopen_wav = std::fopen(reopen_capture, "rb");
    CHECK(reopen_wav != nullptr);
    uint16_t reopen_channels = 0;
    uint32_t reopen_rate = 0;
    std::fseek(reopen_wav, 22, SEEK_SET);
    CHECK(std::fread(&reopen_channels, sizeof reopen_channels, 1, reopen_wav) == 1);
    CHECK(std::fread(&reopen_rate, sizeof reopen_rate, 1, reopen_wav) == 1);
    CHECK(reopen_channels == 2 && reopen_rate == 48000);
    std::fseek(reopen_wav, 44, SEEK_SET);
    float converted_frame[2];
    int first_converted = 0, direct_after_converted = 0, recovered_after_direct = 0;
    int stage = 0;
    while (std::fread(converted_frame, sizeof converted_frame, 1, reopen_wav) == 1) {
        if (stage == 0) {
            if (converted_frame[0] > 0.1f && converted_frame[1] > 0.1f) ++first_converted;
            else if (first_converted > 200 && converted_frame[0] < -0.4f && converted_frame[1] < -0.4f) {
                stage = 1;
                ++direct_after_converted;
            }
        } else if (stage == 1) {
            if (converted_frame[0] < -0.4f && converted_frame[1] < -0.4f) ++direct_after_converted;
            else if (direct_after_converted >= 200 && converted_frame[0] > 0.2f && converted_frame[1] > 0.2f) {
                stage = 2;
                ++recovered_after_direct;
            }
        } else if (converted_frame[0] > 0.2f && converted_frame[1] > 0.2f) {
            ++recovered_after_direct;
        }
    }
    std::fclose(reopen_wav);
    unlink(reopen_capture);
    CHECK(first_converted > 200);
    CHECK(direct_after_converted == 240);
    CHECK(recovered_after_direct > 200);

    // Reset attempted flag for muted lifecycle test
    recomp_audio_output_test_reset();

    // Initialize with 0 gain -> must stay disabled / muted
    setenv("RECOMP_AUDIO_GAIN", "0", 1);
    recomp_audio_output_initialize();
    CHECK(recomp_audio_output_enabled() == 0);

    recomp_audio_output_shutdown();

    std::printf("audio output SDL test passed\n");
    return 0;
}
