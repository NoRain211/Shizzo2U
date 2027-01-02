// SPDX-License-Identifier: GPL-3.0-or-later
/* SDL3 host audio backend (macOS/Linux). Mirrors audio_output_xaudio2.cpp:
   one SDL_AudioStream per guest voice, a small silence cushion on start or
   starvation, and an inaudible pitch trim that holds that cushion against the
   device's real consumption rate.

   XAudio2 sends each voice through an output matrix to the master and, when
   wet, to an I3DL2 reverb submix. Here every voice is converted to float
   for the device's speaker count with its dry matrix on the way in, and its
   wet half goes to a stereo twin stream on a second logical device whose
   post-mix callback runs the reverb (audio_reverb.h) over the summed wet
   signal, as the submix does. */
#include "audio_matrix_ramp.h"
#include "audio_output.h"
#include "audio_output_common.h"
#include "audio_reverb.h"
#include "dsound_hrtf.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

constexpr uint32_t kVoiceCount = RECOMP_AUDIO_OUTPUT_SLOTS;
constexpr float kMaxQueueMs = RECOMP_AUDIO_OUTPUT_MAX_QUEUE_MS;
constexpr uint32_t kMaxBufferBytes = 160000;
constexpr uint32_t kMinSampleRate = 1000;
constexpr uint32_t kMaxSampleRate = 200000;
/* XAudio2's per-matrix-entry limit (XAUDIO2_MAX_VOLUME_LEVEL). */
constexpr float kMaxVolumeLevel = 16777216.0f;
/* Silence queued ahead of a new or starved voice so producer jitter (pump
   wakeups, game-thread hitches) is absorbed instead of heard as gaps. */
constexpr uint32_t kPrerollMs = 50;
/* The producer follows the host monotonic clock; the device follows its own
   crystal. Each voice trims its pitch by at most this much to stay level. */
constexpr float kRateTrim = 0.01f;
constexpr int kOutputRate = 48000;
/* Opening a device can take milliseconds on the game thread. */
constexpr Uint64 kRetryMs = 2000;
constexpr uint32_t kMixChunkFrames = 512;
constexpr uint32_t kMaxCaptureSeconds = 60;

struct VoiceRouting {
    uint32_t channels;
    float dry[3 * 6], wet[3 * 2];
};

struct SdlVoice {
    SDL_AudioStream *stream;
    SDL_AudioStream *wet_stream;  // routed voices with a wet send only
    uint32_t sample_rate, channels;
    float ratio, level_ms;
    RecompMatrixRamp dry, wet;  // the voice's matrices times its gain
    uint64_t bytes_submitted;
};

std::mutex audio_mutex;
std::atomic<SDL_AudioDeviceID> audio_device{0};
SDL_AudioDeviceID reverb_device;
std::atomic<uint32_t> device_speakers{0}; /* cached at the first init; 0 before it and after shutdown */
float master_gain = 1.0f;
SdlVoice voices[kVoiceCount];
VoiceRouting routing[kVoiceCount];
bool reported_nonzero[kVoiceCount];
bool attempted, summary_printed;
/* usable: a device is open, or lost and retried until shutdown. */
std::atomic<bool> muted{false}, usable{false};
/* SDL moves a default device to its successor by itself; a stream call that
   still fails sets device_failed or reverb_failed, and the owner thread reopens. */
std::atomic<bool> device_failed{false};
bool reverb_failed, outage_reported;
std::string device_error, reverb_error;
bool fail_wet_put, reverb_postmix_detached;
Uint64 next_retry_ms;
std::atomic<std::thread::id> owner_thread{};

/* Reverb lifetime is owned by openReverbDevice()/shutdown() while reverb_device
   is closed; parameter updates hand off to reverbPostmix without blocking RT. */
std::mutex reverb_param_mutex;
RecompAudioReverb pending_reverb{};
RecompAudioReverb last_reverb{};
bool has_last_reverb;
std::atomic<bool> reverb_dirty{false};
RecompAudioReverbState *reverb;
RecompXtalk xtalk;
int reverb_sample_rate = kOutputRate;
int reverb_tail_frames;
int reverb_active_frames;

int computeReverbTailFrames(int rate, const RecompAudioReverb &p)
{
    const double decay_s = static_cast<double>(p.decay_time) * std::max(1.0f, p.decay_hf_ratio);
    const double tail_s = std::clamp(
        decay_s + p.reflections_delay + p.reverb_delay + 0.5, 0.5, 41.0);
    return static_cast<int>(tail_s * rate);
}

unsigned long long submitted_buffers, submitted_bytes, nonzero_buffers;
unsigned long long dropped_buffers, underruns, voice_resets;
unsigned long long reverb_updates, routing_updates;

/* RECOMP_AUDIO_CAPTURE=<file.wav> (or the older RECOMP_AUDIO_DUMP) buffers the
   dry device mix in memory during RT callbacks and flushes on shutdown. */
FILE *dump_file;
std::vector<float> dump_samples;
std::atomic<size_t> dump_written{0};
int dump_channels, dump_rate;
SDL_AudioStream *dump_converter;
int dump_src_channels, dump_src_rate;
bool dump_converter_active, dump_converter_error_reported, dump_postmix_detached;
std::atomic<bool> dump_converter_failed{false}, fail_dump_read{false};
std::atomic<const char *> dump_converter_error{nullptr};

void writeWavHeader(FILE *file, uint32_t data_bytes, int channels, int rate)
{
    auto u32 = [file](uint32_t v) { std::fwrite(&v, 4, 1, file); };
    auto u16 = [file](uint16_t v) { std::fwrite(&v, 2, 1, file); };
    std::fseek(file, 0, SEEK_SET);
    std::fwrite("RIFF", 1, 4, file); u32(36 + data_bytes);
    std::fwrite("WAVEfmt ", 1, 8, file); u32(16);
    u16(3); /* IEEE float */
    u16(static_cast<uint16_t>(channels)); u32(static_cast<uint32_t>(rate));
    u32(static_cast<uint32_t>(rate * channels * 4));
    u16(static_cast<uint16_t>(channels * 4)); u16(32);
    std::fwrite("data", 1, 4, file); u32(data_bytes);
}

void markDumpConverterFailed(const char *reason)
{
    const char *expected = nullptr;
    dump_converter_error.compare_exchange_strong(
        expected, reason, std::memory_order_release, std::memory_order_relaxed);
    dump_converter_failed.store(true, std::memory_order_release);
}

void reportDumpConverterFailureLocked()
{
    if (!dump_converter_error_reported && dump_converter_failed.load(std::memory_order_acquire)) {
        const char *reason = dump_converter_error.load(std::memory_order_acquire);
        std::fprintf(stderr, "[audio-output] capture conversion failed: %s\n",
            reason ? reason : "unknown error");
        dump_converter_error_reported = true;
    }
}

bool drainDumpConverter()
{
    if (!dump_file || !dump_converter || dump_channels <= 0) return true;
    const size_t pos = dump_written.load(std::memory_order_relaxed);
    if (pos >= dump_samples.size()) return true;
    const size_t frame_bytes = static_cast<size_t>(dump_channels) * sizeof(float);
    const size_t avail_bytes = (dump_samples.size() - pos) * sizeof(float);
    const size_t max_int_aligned = static_cast<size_t>(INT_MAX) - (static_cast<size_t>(INT_MAX) % frame_bytes);
    const int max_bytes = static_cast<int>(std::min(avail_bytes, max_int_aligned));
    if (max_bytes <= 0) return true;
    const int got = fail_dump_read.load(std::memory_order_relaxed)
        ? -1
        : SDL_GetAudioStreamData(dump_converter, dump_samples.data() + pos, max_bytes);
    if (got < 0) {
        markDumpConverterFailed("SDL_GetAudioStreamData failed");
        SDL_ClearAudioStream(dump_converter);
        return false;
    }
    if (got > 0) {
        dump_written.store(pos + static_cast<size_t>(got) / sizeof(float), std::memory_order_release);
    }
    return true;
}

bool flushDumpConverter()
{
    if (!dump_converter || !dump_converter_active) return true;
    dump_converter_active = false;
    if (dump_converter_failed.load(std::memory_order_relaxed)) return false;
    if (!SDL_FlushAudioStream(dump_converter)) {
        markDumpConverterFailed("SDL_FlushAudioStream failed");
        SDL_ClearAudioStream(dump_converter);
        return false;
    }
    return drainDumpConverter();
}

void drainAndDestroyDumpConverter()
{
    reportDumpConverterFailureLocked();
    if (dump_converter) {
        if (!dump_converter_failed.load(std::memory_order_acquire) && dump_converter_active) {
            flushDumpConverter();
            reportDumpConverterFailureLocked();
        }
        SDL_DestroyAudioStream(dump_converter);
        dump_converter = nullptr;
    }
    dump_src_channels = 0;
    dump_src_rate = 0;
    dump_converter_active = false;
    dump_converter_failed.store(false, std::memory_order_release);
    dump_converter_error.store(nullptr, std::memory_order_release);
    dump_converter_error_reported = false;
}

void SDLCALL dumpPostmix(void *, const SDL_AudioSpec *spec, float *buffer, int buflen)
{
    if (!dump_file || buflen <= 0 || spec->channels <= 0 || spec->freq <= 0) return;
    if (dump_written.load(std::memory_order_relaxed) >= dump_samples.size()) return;
    if (spec->channels == dump_channels && spec->freq == dump_rate) {
        if (dump_converter_active) flushDumpConverter();
        const size_t pos = dump_written.load(std::memory_order_relaxed);
        if (pos >= dump_samples.size()) return;
        const size_t count = static_cast<size_t>(buflen) / sizeof(float);
        const size_t copy = std::min(count, dump_samples.size() - pos);
        std::memcpy(dump_samples.data() + pos, buffer, copy * sizeof(float));
        dump_written.store(pos + copy, std::memory_order_release);
        return;
    }
    if (dump_converter_failed.load(std::memory_order_relaxed)) return;
    const SDL_AudioSpec src_spec{SDL_AUDIO_F32, spec->channels, spec->freq};
    const SDL_AudioSpec dst_spec{SDL_AUDIO_F32, dump_channels, dump_rate};
    if (!dump_converter) {
        dump_converter = SDL_CreateAudioStream(&src_spec, &dst_spec);
        if (!dump_converter) {
            markDumpConverterFailed("SDL_CreateAudioStream failed");
            return;
        }
        dump_src_channels = spec->channels;
        dump_src_rate = spec->freq;
        dump_converter_active = true;
    } else if (!dump_converter_active || spec->channels != dump_src_channels || spec->freq != dump_src_rate) {
        if (dump_converter_active && !flushDumpConverter()) return;
        if (!SDL_ClearAudioStream(dump_converter) ||
            !SDL_SetAudioStreamFormat(dump_converter, &src_spec, &dst_spec)) {
            markDumpConverterFailed("SDL_SetAudioStreamFormat failed");
            SDL_ClearAudioStream(dump_converter);
            return;
        }
        dump_src_channels = spec->channels;
        dump_src_rate = spec->freq;
        dump_converter_active = true;
    }
    if (!SDL_PutAudioStreamData(dump_converter, buffer, buflen)) {
        markDumpConverterFailed("SDL_PutAudioStreamData failed");
        SDL_ClearAudioStream(dump_converter);
        return;
    }
    drainDumpConverter();
}

void attachDumpCallback(SDL_AudioDeviceID dev, const SDL_AudioSpec &spec)
{
    if (!dump_file) return;
    if (spec.channels == dump_channels && spec.freq == dump_rate) {
        if (!SDL_SetAudioPostmixCallback(dev, dumpPostmix, nullptr)) {
            std::fprintf(stderr, "[audio-output] capture stopped: postmix callback failed: %s\n", SDL_GetError());
        }
        return;
    }
    if (spec.channels <= 0 || spec.freq <= 0) {
        std::fprintf(stderr, "[audio-output] capture paused: invalid reopened format %dch/%dHz\n",
            spec.channels, spec.freq);
        return;
    }
    const SDL_AudioSpec src_spec{SDL_AUDIO_F32, spec.channels, spec.freq};
    const SDL_AudioSpec dst_spec{SDL_AUDIO_F32, dump_channels, dump_rate};
    dump_converter = SDL_CreateAudioStream(&src_spec, &dst_spec);
    if (!dump_converter) {
        std::fprintf(stderr, "[audio-output] capture stopped: failed to convert %dch/%dHz -> %dch/%dHz: %s\n",
            spec.channels, spec.freq, dump_channels, dump_rate, SDL_GetError());
        return;
    }
    dump_src_channels = spec.channels;
    dump_src_rate = spec.freq;
    dump_converter_active = true;
    if (!SDL_SetAudioPostmixCallback(dev, dumpPostmix, nullptr)) {
        std::fprintf(stderr, "[audio-output] capture stopped: postmix callback failed: %s\n", SDL_GetError());
        SDL_DestroyAudioStream(dump_converter);
        dump_converter = nullptr;
        dump_src_channels = 0;
        dump_src_rate = 0;
        dump_converter_active = false;
        return;
    }
    std::fprintf(stderr, "[audio-output] capture converting %dch/%dHz -> %dch/%dHz\n",
        spec.channels, spec.freq, dump_channels, dump_rate);
}

/* The wet device's mix is the reverb input; the callback replaces it with
   the reverb output, which SDL then adds to the dry device's mix. SDL hands
   every logical device the physical device's spec, so a 5.1 master gives
   this stereo device six channels: the wet pair sits in FL/FR (SDL's stereo
   upmix) and the return goes back there, as XAudio2's reverb submix does. */
void SDLCALL reverbPostmix(void *, const SDL_AudioSpec *spec, float *buffer, int buflen)
{
    if (buflen <= 0) return;
    const int channels = spec->channels;
    if (reverb == nullptr || channels < 2) {
        std::memset(buffer, 0, static_cast<size_t>(buflen));
        return;
    }
    if (reverb_dirty.load(std::memory_order_acquire)) {
        std::unique_lock<std::mutex> lock(reverb_param_mutex, std::try_to_lock);
        if (lock.owns_lock()) {
            const RecompAudioReverb params = pending_reverb;
            reverb_dirty.store(false, std::memory_order_relaxed);
            lock.unlock();
            recomp_audio_reverb_set_i3dl2(reverb, &params);
            reverb_tail_frames = computeReverbTailFrames(reverb_sample_rate, params);
            if (reverb_active_frames > 0) reverb_active_frames = reverb_tail_frames;
        }
    }
    const int total_frames = buflen / static_cast<int>(sizeof(float)) / channels;
    bool input_active = false;
    if (channels == 2) {
        const int sample_count = total_frames * 2;
        for (int i = 0; i < sample_count; ++i) {
            if (std::fabs(buffer[i]) > 1e-7f) { input_active = true; break; }
        }
    } else {
        for (int f = 0; f < total_frames; ++f) {
            const float *frame = buffer + static_cast<size_t>(f) * static_cast<size_t>(channels);
            if (std::fabs(frame[0]) > 1e-7f || std::fabs(frame[1]) > 1e-7f) { input_active = true; break; }
        }
    }
    bool clear_after = false;
    if (input_active) {
        reverb_active_frames = reverb_tail_frames;
    } else if (reverb_active_frames <= 0) {
        std::memset(buffer, 0, static_cast<size_t>(buflen));
        return;
    } else {
        reverb_active_frames -= std::min(reverb_active_frames, total_frames);
        clear_after = (reverb_active_frames == 0);
    }
    if (channels == 2) {
        recomp_audio_reverb_process(reverb, buffer, total_frames);
        /* shortcut: the 11-sample delay and pole assume 48 kHz; resample for other device rates. */
        recomp_xtalk_process_block(&xtalk, buffer, static_cast<uint32_t>(total_frames));
        if (clear_after) {
            recomp_audio_reverb_clear(reverb);
            xtalk = {};
        }
        return;
    }
    float stereo[kMixChunkFrames * 2];
    for (int done = 0; done < total_frames;) {
        const int chunk = std::min(total_frames - done, static_cast<int>(kMixChunkFrames));
        float *chunk_buf = buffer + static_cast<size_t>(done) * static_cast<size_t>(channels);
        for (int i = 0; i < chunk; ++i) {
            stereo[i * 2] = chunk_buf[i * channels];
            stereo[i * 2 + 1] = chunk_buf[i * channels + 1];
        }
        recomp_audio_reverb_process(reverb, stereo, chunk);
        recomp_xtalk_process_block(&xtalk, stereo, static_cast<uint32_t>(chunk));
        std::memset(chunk_buf, 0, static_cast<size_t>(chunk) * static_cast<size_t>(channels) * sizeof(float));
        for (int i = 0; i < chunk; ++i) {
            chunk_buf[i * channels] = stereo[i * 2];
            chunk_buf[i * channels + 1] = stereo[i * 2 + 1];
        }
        done += chunk;
    }
    if (clear_after) {
        recomp_audio_reverb_clear(reverb);
        xtalk = {};
    }
}

/* An unrouted voice (hit sounds, movie audio) gets the matrix SDL's own channel
   conversion would apply, so its volume changes ramp like a routed voice's. */
VoiceRouting defaultRouting(uint32_t channels, uint32_t speakers)
{
    VoiceRouting route{};
    route.channels = channels;
    /* Only mono and stereo voices go unrouted today; the 2.1 rows keep SDL's
       mapping should submit ever take one, as it accepts up to 3 channels. */
    const float front = channels == 3 && speakers == 2 ? 0.8f : 1.0f;
    for (uint32_t speaker = 0; speaker < 2; ++speaker)
        route.dry[(channels == 1 ? 0 : speaker) + speaker * channels] = front;
    if (channels == 3 && speakers == 2) route.dry[2] = route.dry[2 + channels] = 0.2f;
    if (channels == 3 && speakers == 6) route.dry[2 + 3 * channels] = 1.0f;
    return route;
}

void dropBuffer(uint32_t slot, const char *reason)
{
    ++dropped_buffers;
    if (dropped_buffers <= 4 || (dropped_buffers & (dropped_buffers - 1)) == 0) {
        std::fprintf(stderr, "[audio-output] dropped=%llu slot=%u reason=%s\n",
            dropped_buffers, slot, reason);
    }
}

void destroyVoice(SdlVoice &voice)
{
    if (voice.stream) SDL_DestroyAudioStream(voice.stream);
    if (voice.wet_stream) SDL_DestroyAudioStream(voice.wet_stream);
    voice = {};
    reported_nonzero[&voice - voices] = false;
}

void decodeChunk(const uint8_t *pcm, uint32_t samples, uint32_t bits, float *out)
{
    if (bits == 16) {
        for (uint32_t i = 0u; i < samples; ++i) {
            int16_t v;
            std::memcpy(&v, pcm + i * 2u, sizeof v);
            out[i] = v * (1.0f / 32768.0f);
        }
    } else if (bits == 32) {
        std::memcpy(out, pcm, static_cast<size_t>(samples) * sizeof(float));
    } else {
        for (uint32_t i = 0u; i < samples; ++i)
            out[i] = (static_cast<int>(pcm[i]) - 128) * (1.0f / 128.0f);
    }
}

void mixFrame(float *dst, const float *src, uint32_t channels, const float *matrix, uint32_t speakers)
{
    for (uint32_t d = 0u; d < speakers; ++d) {
        float sum = src[0] * matrix[d * channels];
        for (uint32_t s = 1u; s < channels; ++s) sum += src[s] * matrix[s + d * channels];
        dst[d] = sum;
    }
}

/* Applies an easing output matrix to a decoded float chunk. */
void mixChunk(const float *src, uint32_t frames, uint32_t channels,
    const RecompMatrixRamp &ramp, uint32_t speakers, float *out)
{
    const uint32_t ease_frames = ramp.elapsed < ramp.length
        ? std::min(frames, ramp.length - ramp.elapsed) : 0u;
    float eased[RecompMatrixRamp::kEntries];
    for (uint32_t frame = 0u; frame < ease_frames; ++frame) {
        for (uint32_t i = 0u; i < channels * speakers; ++i) eased[i] = ramp.atFrame(i, frame);
        mixFrame(out + frame * speakers, src + frame * channels, channels, eased, speakers);
    }
    for (uint32_t frame = ease_frames; frame < frames; ++frame)
        mixFrame(out + frame * speakers, src + frame * channels, channels, ramp.to, speakers);
}

std::string currentSdlError(const char *fallback)
{
    const char *err = SDL_GetError();
    return err && *err ? std::string(err) : std::string(fallback);
}

void markDeviceFailed(std::string detail)
{
    if (!device_failed.load(std::memory_order_relaxed)) {
        device_error = std::move(detail);
    }
    device_failed.store(true, std::memory_order_release);
}

void markReverbFailed(std::string detail)
{
    if (!reverb_failed) {
        reverb_error = std::move(detail);
    }
    reverb_failed = true;
}

SDL_AudioStream *openStream(SDL_AudioDeviceID device, SDL_AudioFormat format, uint32_t channels,
    uint32_t sample_rate, std::string *error)
{
    SDL_AudioSpec source{};
    source.format = format;
    source.channels = static_cast<int>(channels);
    source.freq = static_cast<int>(sample_rate);
    SDL_AudioStream *stream = SDL_CreateAudioStream(&source, nullptr);
    if (stream == nullptr) {
        if (error) *error = currentSdlError("create audio stream failed");
        return nullptr;
    }
    if (!SDL_BindAudioStream(device, stream)) {
        if (error) *error = currentSdlError("bind audio stream failed");
        SDL_DestroyAudioStream(stream);
        return nullptr;
    }
    return stream;
}

bool putWetData(SdlVoice &voice, const void *wet, uint32_t wet_bytes)
{
    if (voice.wet_stream == nullptr) return true;
    if (!fail_wet_put && SDL_PutAudioStreamData(voice.wet_stream, wet, static_cast<int>(wet_bytes))) {
        return true;
    }
    markReverbFailed(fail_wet_put
        ? std::string("wet stream put failed")
        : currentSdlError("wet stream put failed"));
    SDL_DestroyAudioStream(voice.wet_stream);
    voice.wet_stream = nullptr;
    return false;
}

void putWetSilence(SdlVoice &voice, uint32_t frames)
{
    static const float zeros[kMixChunkFrames * 2] = {};
    while (frames > 0u && voice.wet_stream != nullptr) {
        const uint32_t chunk = std::min(frames, kMixChunkFrames);
        if (!putWetData(voice, zeros, chunk * 2u * 4u)) return;
        frames -= chunk;
    }
}

bool putData(SdlVoice &voice, uint32_t slot, const void *dry, uint32_t dry_bytes,
    const void *wet, uint32_t wet_bytes)
{
    if (!SDL_PutAudioStreamData(voice.stream, dry, static_cast<int>(dry_bytes))) {
        markDeviceFailed(currentSdlError("dry stream put failed"));
        dropBuffer(slot, "put-data");
        return false;
    }
    putWetData(voice, wet, wet_bytes);
    voice.bytes_submitted += dry_bytes;
    return true;
}

bool putSilence(SdlVoice &voice, uint32_t slot, uint32_t frames, uint32_t speakers)
{
    static const float zeros[kMixChunkFrames * 6] = {};
    while (frames > 0u) {
        const uint32_t chunk = std::min(frames, kMixChunkFrames);
        if (!putData(voice, slot, zeros, chunk * speakers * 4u, zeros, chunk * 2u * 4u)) return false;
        frames -= chunk;
    }
    return true;
}

/* Once per outage, however many retries it takes. */
void reportOutage(const char *what, const char *detail = nullptr)
{
    const char *reason = detail && *detail ? detail : SDL_GetError();
    if (!outage_reported) {
        std::fprintf(stderr, "[audio-output] %s, retrying: %s\n", what, reason && *reason ? reason : "unknown error");
    }
    outage_reported = true;
}

bool openReverbDevice(const RecompAudioReverb &initial)
{
    if (reverb_device != 0) return true;
    const SDL_AudioSpec want{SDL_AUDIO_F32, 2, kOutputRate};
    reverb_device = SDL_OpenAudioDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &want);
    if (reverb_device == 0) {
        reportOutage("reverb device failed");
        return false;
    }
    SDL_SetAudioDeviceGain(reverb_device, master_gain);
    SDL_AudioSpec spec{};
    SDL_GetAudioDeviceFormat(reverb_device, &spec, nullptr);
    reverb_sample_rate = spec.freq > 0 ? spec.freq : kOutputRate;
    reverb = recomp_audio_reverb_create(reverb_sample_rate);
    if (reverb != nullptr) recomp_audio_reverb_set_i3dl2(reverb, &initial);
    reverb_tail_frames = computeReverbTailFrames(reverb_sample_rate, initial);
    reverb_active_frames = 0;
    xtalk = {};
    reverb_dirty.store(false, std::memory_order_relaxed);
    if (reverb == nullptr || !SDL_SetAudioPostmixCallback(reverb_device, reverbPostmix, nullptr)) {
        reportOutage("reverb unavailable");
        SDL_CloseAudioDevice(reverb_device);
        reverb_device = 0;
        recomp_audio_reverb_destroy(reverb);
        reverb = nullptr;
        return false;
    }
    SDL_ResumeAudioDevice(reverb_device);
    std::fprintf(stderr, "[audio-output] reverb ready freq=%d\n", spec.freq);
    return true;
}

/* Closes only the reverb device and wet streams, leaving dry voices playing. */
void closeReverbDevice()
{
    for (auto &voice : voices) {
        if (voice.wet_stream) {
            SDL_DestroyAudioStream(voice.wet_stream);
            voice.wet_stream = nullptr;
        }
    }
    if (reverb_device != 0) {
        SDL_CloseAudioDevice(reverb_device);
        reverb_device = 0;
    }
    recomp_audio_reverb_destroy(reverb);
    reverb = nullptr;
    xtalk = {};
    reverb_dirty.store(false, std::memory_order_relaxed);
    reverb_tail_frames = 0;
    reverb_active_frames = 0;
    reverb_failed = false;
    reverb_error.clear();
    reverb_postmix_detached = false;
}

/* Closes the device and its streams; routing and reverb settings stay. */
void closeOutput()
{
    for (auto &voice : voices) destroyVoice(voice);
    closeReverbDevice();
    const SDL_AudioDeviceID dev = audio_device.exchange(0, std::memory_order_acq_rel);
    if (dev != 0) {
        SDL_CloseAudioDevice(dev);
        drainAndDestroyDumpConverter();
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
    } else {
        drainAndDestroyDumpConverter();
    }
    dump_postmix_detached = false;
    device_error.clear();
    device_failed.store(false, std::memory_order_release);
}

bool openMainDevice()
{
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        reportOutage("SDL audio init failed");
        return false;
    }
    /* Float output keeps headroom while SDL sums voices; it is CoreAudio's
       native format, so no extra integer conversion stage is added. */
    const uint32_t speakers = recomp_audio_output_speakers();
    const SDL_AudioSpec want{SDL_AUDIO_F32, static_cast<int>(speakers), kOutputRate};
    const SDL_AudioDeviceID dev = SDL_OpenAudioDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &want);
    if (dev == 0) {
        reportOutage("SDL open audio device failed");
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        return false;
    }
    audio_device.store(dev, std::memory_order_release);
    SDL_SetAudioDeviceGain(dev, master_gain);

    SDL_AudioSpec spec{};
    int frames = 0;
    SDL_GetAudioDeviceFormat(dev, &spec, &frames);
    const char *capture_path = std::getenv("RECOMP_AUDIO_CAPTURE");
    const char *dump_path = capture_path ? capture_path : std::getenv("RECOMP_AUDIO_DUMP");
    if (dump_file) {
        attachDumpCallback(dev, spec); /* a reopened device goes on with the recording */
    } else if (dump_path && *dump_path) {
        dump_file = std::fopen(dump_path, capture_path ? "wbx" : "wb");
        if (dump_file) {
            dump_channels = spec.channels;
            dump_rate = spec.freq;
            dump_written.store(0, std::memory_order_relaxed);
            const size_t cap_samples = static_cast<size_t>(kMaxCaptureSeconds) *
                static_cast<size_t>(dump_rate > 0 ? dump_rate : kOutputRate) *
                static_cast<size_t>(dump_channels > 0 ? dump_channels : 2);
            try {
                dump_samples.resize(cap_samples);
                writeWavHeader(dump_file, 0, dump_channels, dump_rate);
                SDL_SetAudioPostmixCallback(dev, dumpPostmix, nullptr);
            } catch (const std::bad_alloc &) {
                std::fprintf(stderr, "[audio-output] capture disabled: allocation failed\n");
                std::fclose(dump_file);
                std::remove(dump_path);
                dump_file = nullptr;
            }
        }
    }
    SDL_ResumeAudioDevice(dev);
    std::fprintf(stderr,
        "[audio-output] initialized backend=sdl3 master_gain=%.6f driver=%s "
        "freq=%d channels=%d format=0x%04x frames=%d\n",
        static_cast<double>(master_gain), SDL_GetCurrentAudioDriver() ? SDL_GetCurrentAudioDriver() : "unknown",
        spec.freq, spec.channels, static_cast<unsigned>(spec.format), frames);
    return true;
}

/* Opens what is not open yet, at most once per kRetryMs after a failure. A
   missing reverb device leaves the dry mix playing. */
void openMissingDevices()
{
    const bool main_open = audio_device.load(std::memory_order_relaxed) != 0;
    if ((main_open && (!has_last_reverb || reverb_device != 0)) || SDL_GetTicks() < next_retry_ms) return;
    if ((main_open || openMainDevice()) && (!has_last_reverb || openReverbDevice(last_reverb))) {
        outage_reported = false;
    } else {
        next_retry_ms = SDL_GetTicks() + kRetryMs;
    }
}

void initializeLocked()
{
    if (attempted) {
        if (!usable.load(std::memory_order_relaxed) || !recomp_audio_output_on_owner_thread()) return;
        reportDumpConverterFailureLocked();
        if (device_failed.load(std::memory_order_relaxed)) {
            const std::string detail = device_error;
            reportOutage("device lost", detail.c_str());
            closeOutput();
            next_retry_ms = SDL_GetTicks() + kRetryMs;
        } else if (reverb_failed) {
            const std::string detail = reverb_error;
            reportOutage("reverb device lost", detail.c_str());
            closeReverbDevice();
            next_retry_ms = SDL_GetTicks() + kRetryMs;
        }
        openMissingDevices();
        return;
    }
    attempted = true;
    muted.store(false, std::memory_order_relaxed);
    owner_thread = std::this_thread::get_id();

    double gain = 1.0;
    const int parsed = recomp_audio_parse_gain(std::getenv("RECOMP_AUDIO_GAIN"), &gain);
    if (parsed < 0) return;
    if (parsed == 0) {
        muted.store(true, std::memory_order_relaxed);
        return;
    }
    master_gain = static_cast<float>(gain);
    device_speakers.store(recomp_audio_output_speakers(), std::memory_order_relaxed);
    usable.store(true, std::memory_order_relaxed);
    next_retry_ms = 0;
    openMissingDevices();
}

} // namespace

extern "C" uint32_t recomp_audio_output_speakers(void)
{
    const uint32_t open_speakers = device_speakers.load(std::memory_order_relaxed);
    if (open_speakers != 0u) return open_speakers;
    const char *surround = std::getenv("RECOMP_AUDIO_SURROUND");
    return surround && std::strcmp(surround, "0") != 0 ? 6u : 2u;
}

extern "C" int recomp_audio_output_on_owner_thread(void)
{
    const std::thread::id owner = owner_thread.load(std::memory_order_relaxed);
    return owner == std::thread::id{} || owner == std::this_thread::get_id();
}

extern "C" int recomp_audio_output_enabled(void)
{
    if (device_failed.load(std::memory_order_acquire)) return 0;
    return audio_device.load(std::memory_order_acquire) != 0 ? 1 : 0;
}

extern "C" int recomp_audio_output_ready(void)
{
    return (usable.load(std::memory_order_relaxed) || muted.load(std::memory_order_relaxed)) ? 1 : 0;
}

extern "C" void recomp_audio_output_initialize(void)
{
    std::lock_guard<std::mutex> lock(audio_mutex);
    initializeLocked();
}

extern "C" void recomp_audio_output_shutdown(void)
{
    if (!recomp_audio_output_on_owner_thread()) {
        std::fprintf(stderr, "[audio-output] shutdown deferred to owner thread\n");
        return;
    }
    std::lock_guard<std::mutex> lock(audio_mutex);
    if (summary_printed) return;
    closeOutput();
    usable.store(false, std::memory_order_relaxed);
    outage_reported = false;
    fail_wet_put = false;
    fail_dump_read.store(false, std::memory_order_relaxed);
    std::memset(static_cast<void *>(routing), 0, sizeof routing);
    has_last_reverb = false;
    device_speakers.store(0u, std::memory_order_relaxed);
    master_gain = 1.0f;
    if (dump_file) {
        const size_t written = dump_written.load(std::memory_order_acquire);
        if (!dump_samples.empty() && written >= dump_samples.size()) {
            std::fprintf(stderr, "[audio-output] capture truncated at %u seconds\n", kMaxCaptureSeconds);
        }
        const uint32_t data_bytes = static_cast<uint32_t>(written * sizeof(float));
        writeWavHeader(dump_file, data_bytes, dump_channels, dump_rate);
        if (written > 0) std::fwrite(dump_samples.data(), sizeof(float), written, dump_file);
        std::fclose(dump_file);
        dump_file = nullptr;
        dump_samples.clear();
        dump_samples.shrink_to_fit();
        dump_written.store(0, std::memory_order_relaxed);
    }
    attempted = true;
    muted.store(false, std::memory_order_relaxed);
    summary_printed = true;
    std::fprintf(stderr,
        "[audio-output] summary submitted_buffers=%llu submitted_bytes=%llu "
        "nonzero_buffers=%llu dropped_buffers=%llu underruns=%llu voice_resets=%llu "
        "reverb_updates=%llu routing_updates=%llu\n",
        submitted_buffers, submitted_bytes, nonzero_buffers, dropped_buffers,
        underruns, voice_resets, reverb_updates, routing_updates);
}

extern "C" void recomp_audio_output_test_reset(void)
{
    std::lock_guard<std::mutex> lock(audio_mutex);
    attempted = false;
    summary_printed = false;
    device_failed.store(false, std::memory_order_relaxed);
    reverb_failed = false;
    device_error.clear();
    reverb_error.clear();
    fail_wet_put = false;
    fail_dump_read.store(false, std::memory_order_relaxed);
    reverb_postmix_detached = false;
    dump_postmix_detached = false;
    dump_converter_active = false;
    dump_converter_failed.store(false, std::memory_order_relaxed);
    dump_converter_error.store(nullptr, std::memory_order_relaxed);
    dump_converter_error_reported = false;
    device_speakers.store(0u, std::memory_order_relaxed);
    master_gain = 1.0f;
    owner_thread = std::thread::id{};
}

/* Closes the device behind the backend's back, as a lost one. */
extern "C" void recomp_audio_output_test_lose_device(void)
{
    std::lock_guard<std::mutex> lock(audio_mutex);
    SDL_CloseAudioDevice(audio_device.load(std::memory_order_relaxed));
}

extern "C" void recomp_audio_output_test_lose_reverb_device(void)
{
    std::lock_guard<std::mutex> lock(audio_mutex);
    SDL_CloseAudioDevice(reverb_device);
}

extern "C" void recomp_audio_output_test_fail_wet_put(int fail)
{
    std::lock_guard<std::mutex> lock(audio_mutex);
    fail_wet_put = fail != 0;
}

extern "C" const void *recomp_audio_output_test_voice_stream(uint32_t slot)
{
    std::lock_guard<std::mutex> lock(audio_mutex);
    return slot < kVoiceCount ? voices[slot].stream : nullptr;
}

extern "C" const void *recomp_audio_output_test_voice_wet_stream(uint32_t slot)
{
    std::lock_guard<std::mutex> lock(audio_mutex);
    return slot < kVoiceCount ? voices[slot].wet_stream : nullptr;
}

extern "C" uint64_t recomp_audio_output_test_voice_bytes(uint32_t slot)
{
    std::lock_guard<std::mutex> lock(audio_mutex);
    return slot < kVoiceCount ? voices[slot].bytes_submitted : 0u;
}

extern "C" void recomp_audio_output_test_retry_now(void)
{
    std::lock_guard<std::mutex> lock(audio_mutex);
    next_retry_ms = 0;
}

extern "C" void recomp_audio_output_test_set_reverb_postmix_detached(int detached)
{
    std::lock_guard<std::mutex> lock(audio_mutex);
    const bool want_detached = detached != 0;
    if (reverb_device == 0) {
        reverb_postmix_detached = false;
        return;
    }
    if (want_detached && !reverb_postmix_detached) {
        reverb_postmix_detached = SDL_SetAudioPostmixCallback(reverb_device, nullptr, nullptr);
    } else if (!want_detached && reverb_postmix_detached) {
        SDL_SetAudioPostmixCallback(reverb_device, reverbPostmix, nullptr);
        reverb_postmix_detached = false;
    }
}

extern "C" void recomp_audio_output_test_reverb_postmix(int channels, int freq, float *buffer, int bytes)
{
    std::lock_guard<std::mutex> lock(audio_mutex);
    const bool temp_detach = reverb_device != 0 && !reverb_postmix_detached &&
        SDL_SetAudioPostmixCallback(reverb_device, nullptr, nullptr);
    const SDL_AudioSpec spec{SDL_AUDIO_F32, channels, freq};
    reverbPostmix(nullptr, &spec, buffer, bytes);
    if (temp_detach) SDL_SetAudioPostmixCallback(reverb_device, reverbPostmix, nullptr);
}

extern "C" void recomp_audio_output_test_set_dump_postmix_detached(int detached)
{
    std::lock_guard<std::mutex> lock(audio_mutex);
    const SDL_AudioDeviceID dev = audio_device.load(std::memory_order_relaxed);
    const bool want_detached = detached != 0;
    if (dev == 0) {
        dump_postmix_detached = false;
        return;
    }
    if (want_detached && !dump_postmix_detached) {
        dump_postmix_detached = SDL_SetAudioPostmixCallback(dev, nullptr, nullptr);
    } else if (!want_detached && dump_postmix_detached) {
        if (dump_file) SDL_SetAudioPostmixCallback(dev, dumpPostmix, nullptr);
        dump_postmix_detached = false;
    }
}

extern "C" void recomp_audio_output_test_fail_dump_read(int fail)
{
    std::lock_guard<std::mutex> lock(audio_mutex);
    fail_dump_read.store(fail != 0, std::memory_order_release);
}

extern "C" int recomp_audio_output_test_dump_converter_failed(void)
{
    return dump_converter_failed.load(std::memory_order_acquire) ? 1 : 0;
}

extern "C" int recomp_audio_output_test_dump_converter_queued(void)
{
    std::lock_guard<std::mutex> lock(audio_mutex);
    return dump_converter ? SDL_GetAudioStreamQueued(dump_converter) : 0;
}

extern "C" void recomp_audio_output_test_reattach_capture(int channels, int freq)
{
    std::lock_guard<std::mutex> lock(audio_mutex);
    const SDL_AudioDeviceID dev = audio_device.load(std::memory_order_relaxed);
    if (dev != 0) SDL_SetAudioPostmixCallback(dev, nullptr, nullptr);
    drainAndDestroyDumpConverter();
    if (dev != 0) {
        const SDL_AudioSpec spec{SDL_AUDIO_F32, channels, freq};
        attachDumpCallback(dev, spec);
        if (dump_postmix_detached) SDL_SetAudioPostmixCallback(dev, nullptr, nullptr);
    }
}

extern "C" void recomp_audio_output_test_dump_postmix(int channels, int freq, float *buffer, int bytes)
{
    std::lock_guard<std::mutex> lock(audio_mutex);
    const SDL_AudioDeviceID dev = audio_device.load(std::memory_order_relaxed);
    const bool temp_detach = dev != 0 && !dump_postmix_detached &&
        SDL_SetAudioPostmixCallback(dev, nullptr, nullptr);
    const SDL_AudioSpec spec{SDL_AUDIO_F32, channels, freq};
    dumpPostmix(nullptr, &spec, buffer, bytes);
    if (temp_detach) SDL_SetAudioPostmixCallback(dev, dumpPostmix, nullptr);
}

extern "C" void recomp_audio_output_reset_voice(uint32_t slot)
{
    if (!recomp_audio_output_on_owner_thread()) return;
    std::lock_guard<std::mutex> lock(audio_mutex);
    if (slot < kVoiceCount) {
        if (voices[slot].stream) ++voice_resets;
        destroyVoice(voices[slot]);
        routing[slot] = {};
    }
}

extern "C" int recomp_audio_output_set_reverb(const RecompAudioReverb *parameters)
{
    if (!recomp_audio_output_on_owner_thread() || !parameters) return 0;
    const RecompAudioReverb &p = *parameters;
    if (!recomp_audio_reverb_valid(p)) return 0;
    std::lock_guard<std::mutex> lock(audio_mutex);
    initializeLocked();
    if (muted.load(std::memory_order_relaxed)) return 1;
    if (!usable.load(std::memory_order_relaxed)) return 0;
    if (has_last_reverb && std::memcmp(&last_reverb, &p, sizeof p) == 0) return 1;
    if (reverb_device != 0) {
        std::lock_guard<std::mutex> param_lock(reverb_param_mutex);
        pending_reverb = p;
        reverb_dirty.store(true, std::memory_order_release);
    }
    last_reverb = p;
    has_last_reverb = true;
    openMissingDevices();
    ++reverb_updates;
    return 1;
}

extern "C" int recomp_audio_output_set_voice_routing(uint32_t slot, uint32_t channels,
    const float *dry, const float *wet)
{
    if (!recomp_audio_output_on_owner_thread() || slot >= kVoiceCount ||
        (channels < 1 || channels > 3) || !dry || !wet) return 0;
    std::lock_guard<std::mutex> lock(audio_mutex);
    const uint32_t speakers = recomp_audio_output_speakers();
    VoiceRouting route{};
    route.channels = channels;
    bool wet_send = false;
    for (uint32_t i = 0; i < channels * speakers; ++i) {
        if (!recomp_audio_in_range(dry[i], -kMaxVolumeLevel, kMaxVolumeLevel)) return 0;
        route.dry[i] = dry[i];
    }
    for (uint32_t i = 0; i < channels * 2; ++i) {
        if (!recomp_audio_in_range(wet[i], -kMaxVolumeLevel, kMaxVolumeLevel)) return 0;
        route.wet[i] = wet[i];
        wet_send |= wet[i] != 0.0f;
    }
    initializeLocked();
    if (muted.load(std::memory_order_relaxed)) return 1;
    if (!usable.load(std::memory_order_relaxed) || (wet_send && !has_last_reverb)) return 0;
    SdlVoice &voice = voices[slot];
    /* A suppressed replay can reuse this slot before its next audio arrives;
       keep the route and let the submit replace the old stream. */
    if (voice.stream && voice.channels != channels) {
        routing[slot] = route;
        ++routing_updates;
        return 1;
    }
    if (std::memcmp(&routing[slot], &route, sizeof route) == 0) return 1;
    routing[slot] = route;
    ++routing_updates;
    return 1;
}

extern "C" void recomp_audio_output_submit(
    uint32_t slot, const uint8_t *pcm, uint32_t bytes,
    uint32_t sample_rate, uint32_t channels, uint32_t bits_per_sample,
    int32_t volume_hundredth_db)
{
    std::lock_guard<std::mutex> lock(audio_mutex);
    initializeLocked();
    const SDL_AudioDeviceID dev = audio_device.load(std::memory_order_relaxed);
    if (dev == 0 || device_failed.load(std::memory_order_relaxed) || bytes == 0) return;
    if (slot >= kVoiceCount || !pcm || bytes > kMaxBufferBytes ||
        sample_rate < kMinSampleRate || sample_rate > kMaxSampleRate ||
        (channels < 1 || channels > 3) ||
        (bits_per_sample != 8 && bits_per_sample != 16 && bits_per_sample != 32)) {
        dropBuffer(slot, "invalid-pcm");
        return;
    }
    const uint32_t block_align = channels * (bits_per_sample / 8);
    if (bytes % block_align != 0) {
        dropBuffer(slot, "partial-frame");
        return;
    }

    SdlVoice &voice = voices[slot];
    const uint32_t speakers = recomp_audio_output_speakers();
    if (routing[slot].channels && routing[slot].channels != channels) {
        dropBuffer(slot, "routing-channel-mismatch");
        return;
    }
    if (voice.stream && SDL_GetAudioStreamDevice(voice.stream) != dev) {
        markDeviceFailed("stream unbound from device");
        dropBuffer(slot, "device-lost");
        return;
    }
    const VoiceRouting route = routing[slot].channels ? routing[slot] : defaultRouting(channels, speakers);
    bool wet_send = false;
    for (uint32_t i = 0; i < channels * 2u; ++i) wet_send |= route.wet[i] != 0.0f;
    if (voice.wet_stream && reverb_device != 0 && !reverb_failed &&
        SDL_GetAudioStreamDevice(voice.wet_stream) != reverb_device) {
        markReverbFailed("wet stream unbound from reverb device");
        SDL_DestroyAudioStream(voice.wet_stream);
        voice.wet_stream = nullptr;
    }
    if (voice.stream && (voice.sample_rate != sample_rate || voice.channels != channels)) {
        destroyVoice(voice);
    }
    const bool want_wet = wet_send && reverb_device != 0 && !reverb_failed;
    if (voice.wet_stream && !want_wet) {
        SDL_DestroyAudioStream(voice.wet_stream);
        voice.wet_stream = nullptr;
    }
    const uint32_t preroll_ms = recomp_audio_is_hit_voice_slot(slot) ? 0u : kPrerollMs;
    if (!voice.stream) {
        /* A voice arrives as the float its dry matrix produces (32-bit input
           is IEEE float, 1.0 full scale: the HRTF mix); the wet stream stays
           stereo because the reverb device is. */
        std::string error;
        voice.stream = openStream(dev, SDL_AUDIO_F32, speakers, sample_rate, &error);
        if (!voice.stream) {
            markDeviceFailed(std::move(error));
            dropBuffer(slot, "create-stream");
            return;
        }
        voice.sample_rate = sample_rate;
        voice.channels = channels;
        voice.ratio = 1.0f;
        voice.level_ms = static_cast<float>(preroll_ms);
    }

    const float gain = recomp_audio_db_to_gain(volume_hundredth_db);
    const uint32_t frames = bytes / block_align;
    const uint32_t stream_align = speakers * 4u;
    const int queued = SDL_GetAudioStreamQueued(voice.stream);
    const bool starved = queued <= 0;
    if (starved && voice.bytes_submitted > 0) {
        ++underruns;
        // Rate-limited like dropBuffer so an underrun storm does not stall the 5 ms pump.
        if (underruns <= 8 || (underruns & (underruns - 1)) == 0)
            std::fprintf(stderr, "[audio-output] underrun=%llu slot=%u\n", underruns, slot);
    }
    float queued_ms = queued > 0 ?
        static_cast<float>(queued / stream_align) * 1000.0f / sample_rate : 0.0f;
    if (queued_ms > kMaxQueueMs) {
        dropBuffer(slot, "too-far-ahead");
        return;
    }
    if (want_wet && !voice.wet_stream) {
        std::string error;
        voice.wet_stream = openStream(reverb_device, SDL_AUDIO_F32, 2u, sample_rate, &error);
        if (!voice.wet_stream) {
            markReverbFailed(std::move(error));
        } else {
            if (voice.ratio != 1.0f) SDL_SetAudioStreamFrequencyRatio(voice.wet_stream, voice.ratio);
            if (!starved) putWetSilence(voice, static_cast<uint32_t>(queued) / stream_align);
        }
    }
    if (starved && preroll_ms > 0u) {
        if (!putSilence(voice, slot, sample_rate * preroll_ms / 1000u, speakers)) return;
        queued_ms = static_cast<float>(preroll_ms);
        voice.level_ms = queued_ms;
    }
    const float ratio = preroll_ms > 0u
        ? recomp_audio_rate_trim(voice.level_ms, queued_ms, preroll_ms, kRateTrim) : 1.0f;
    if (std::fabs(ratio - voice.ratio) >= 0.0005f) {
        voice.ratio = ratio;
        SDL_SetAudioStreamFrequencyRatio(voice.stream, ratio);
        if (voice.wet_stream) SDL_SetAudioStreamFrequencyRatio(voice.wet_stream, ratio);
    }
    float dry[RecompMatrixRamp::kEntries] = {}, wet[RecompMatrixRamp::kEntries] = {};
    for (uint32_t i = 0; i < channels * speakers; ++i) dry[i] = route.dry[i] * gain;
    for (uint32_t i = 0; i < channels * 2u; ++i) wet[i] = route.wet[i] * gain;
    const uint32_t quantum = sample_rate / 100u;  // XAudio2's 10 ms
    voice.dry.retarget(dry, quantum);
    voice.wet.retarget(wet, quantum);

    float src_chunk[kMixChunkFrames * 3], dry_chunk[kMixChunkFrames * 6], wet_chunk[kMixChunkFrames * 2];
    for (uint32_t done = 0u; done < frames;) {
        const uint32_t chunk = std::min(frames - done, kMixChunkFrames);
        decodeChunk(pcm + static_cast<size_t>(done) * block_align, chunk * channels, bits_per_sample, src_chunk);
        mixChunk(src_chunk, chunk, channels, voice.dry, speakers, dry_chunk);
        if (voice.wet_stream) mixChunk(src_chunk, chunk, channels, voice.wet, 2u, wet_chunk);
        voice.dry.advance(chunk);
        voice.wet.advance(chunk);
        if (!putData(voice, slot, dry_chunk, chunk * speakers * 4u, wet_chunk, chunk * 2u * 4u)) {
            if (done > 0u) {
                SDL_ClearAudioStream(voice.stream);
                if (voice.wet_stream) SDL_ClearAudioStream(voice.wet_stream);
                voice.level_ms = 0.0f;
            }
            return;
        }
        done += chunk;
    }

    ++submitted_buffers;
    submitted_bytes += bytes;
    const bool need_scan = submitted_buffers == 1 || !reported_nonzero[slot];
    const bool nonzero = need_scan && recomp_audio_has_nonzero(pcm, bytes, bits_per_sample);
    if (nonzero) ++nonzero_buffers;
    if (submitted_buffers == 1 || (nonzero && !reported_nonzero[slot])) {
        std::fprintf(stderr,
            "[audio-output] submitted slot=%u bytes=%u rate=%u channels=%u "
            "bits=%u nonzero=%u gain=%.6f\n",
            slot, bytes, sample_rate, channels, bits_per_sample,
            nonzero ? 1u : 0u, static_cast<double>(gain));
    }
    if (nonzero) reported_nonzero[slot] = true;
}
