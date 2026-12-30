/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "dsound_buffer_adapter.h"
#include "dsound_api_adapter.h"
#include "dsound_buffer_model.h"
#include "dsound_mix_model.h"
#include "dsound_effects_adapter.h"
#include "dsound_hrtf.h"
#include "audio_output.h"
#include "host_time.h"
#include "xbox_adpcm.h"
#include "xapi_time_adapter.h"
#include "kernel_abi.h"
#include "stop_report.h"
#include "xbox_memory_layout.h"

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#ifdef _MSC_VER
#include <intrin.h>
#endif
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <pthread.h>
#include <time.h>
#endif

#include "xdk5849_config.h"

enum { BUFFER_COUNT = 256, ROOT_SIZE = 0x24, SETTINGS_SIZE = 0xe0, PUBLIC_OFFSET = 0x1c };
/* DSOUND 5849 full-HRTF tables: response bank, [61][31] map, 45-step center gains. */
#define HRTF_BANK (recomp_xdk5849_config()->dsound.hrtf_bank)
#define HRTF_MAP (recomp_xdk5849_config()->dsound.hrtf_map)
#define CENTER_FRONT (recomp_xdk5849_config()->dsound.center_front)
#define CENTER (recomp_xdk5849_config()->dsound.center)
enum { HRTF_BANK_SIZE = 0x115c0u, HRTF_MAP_SIZE = 0xec6u, CENTER_STEPS = 45 };
typedef struct Buffer {
    uint32_t root, settings, references, flags;
    uint32_t data, size, owned, owned_size, format, channels, bits, align, rate, frequency;
    uint32_t headroom;
    int32_t volume;
    const uint8_t *pcm;
    RecompDsoundBufferModel model;
    RecompDsoundMixModel mix;
    /* CTRL3D: the 5849 3D block fields DOA2 sets and their voice terms. */
    bool is3d, dirty_3d;
    float position[3], velocity[3], min_distance, max_distance, distance_factor, rolloff;
    int32_t distance_volume, center_front, center, pan_front, pan_rear; /* hundredths of dB */
    int32_t doppler;                               /* 4096 per octave */
    RecompHrtfVoice hrtf;
    /* When the span the game last filled finishes playing; Unlock commits Lock's estimate. */
    uint64_t filled_until_ms, locked_until_ms;
    /* Decoded bytes written before Play: CRI fills its ring, then plays it. */
    uint32_t prefill_bytes;
    /* Names each restart of this buffer's playback for heard[]. */
    uint32_t generation;
    /* Names this buffer among all created; 64 bits leave no padding for SyncTest to compare. */
    uint64_t serial;
} Buffer;
static Buffer buffers[BUFFER_COUNT];
static uint64_t active_mask[4], playing_mask[4], dirty_3d_mask[4];
static uint32_t handle_table[BUFFER_COUNT];

static inline void mask_set(uint64_t mask[4], uint32_t slot) { mask[slot >> 6] |= UINT64_C(1) << (slot & 63u); }
static inline void mask_clear(uint64_t mask[4], uint32_t slot) { mask[slot >> 6] &= ~(UINT64_C(1) << (slot & 63u)); }
static inline bool mask_test(const uint64_t mask[4], uint32_t slot) { return (mask[slot >> 6] & (UINT64_C(1) << (slot & 63u))) != 0u; }
static inline bool mask_any(const uint64_t mask[4]) { return (mask[0] | mask[1] | mask[2] | mask[3]) != 0u; }
static inline void set_dirty_3d(Buffer *buffer, bool dirty)
{
    const uint32_t slot = (uint32_t)(buffer - buffers);
    buffer->dirty_3d = dirty;
    if (dirty) mask_set(dirty_3d_mask, slot);
    else mask_clear(dirty_3d_mask, slot);
}
static inline uint32_t ctz64(uint64_t bits)
{
#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_ARM64))
    unsigned long index;
    _BitScanForward64(&index, bits);
    return (uint32_t)index;
#elif defined(_MSC_VER)
    unsigned long index;
    if ((uint32_t)bits != 0u) {
        _BitScanForward(&index, (uint32_t)bits);
        return (uint32_t)index;
    }
    _BitScanForward(&index, (uint32_t)(bits >> 32));
    return 32u + (uint32_t)index;
#else
    return (uint32_t)__builtin_ctzll(bits);
#endif
}
/* On the frame-locked clock, host output's own place in each buffer, on the
   real clock (heard_span). Outside the rollback state: what was heard stays heard. */
typedef struct Heard {
    RecompDsoundBufferModel model;
    RecompHrtfVoice hrtf;
    uint32_t identity, generation;
    uint64_t serial;
} Heard;
static Heard heard[BUFFER_COUNT];
/* Names each buffer created in a slot for heard[]. Outside the rollback state,
   so a create run again gets a new name and SyncTest sees the same buffers. */
static uint32_t identity[BUFFER_COUNT], identities;
/* The last Buffer.serial given. Inside the rollback state, so a rewind that puts
   an older buffer back in a slot also brings back its serial, which identity[]
   cannot show, and a create run again saves the same bytes. */
static uint64_t buffer_serial;
/* Host-only flag set when reset_output or dispose runs during suppressed hidden
   frames, so a same-generation rollback restart still flushes stale host PCM. */
static bool hidden_reset[BUFFER_COUNT];
/* The real-clock time by which the host has surely played all a 3D voice was
   given, 0 once reset: playing_mask clears while that audio is still queued.
   Outside the rollback state, like the queue. */
static uint64_t host_tail_ms[BUFFER_COUNT];
static void reset_host_voice(uint32_t slot)
{
    recomp_audio_output_reset_voice(slot);
    host_tail_ms[slot] = 0u;
}
static void update_3d(Buffer *buffer);
static void apply_routing(Buffer *buffer);

/* Guards buffers[] and host output calls shared with the output pump thread.
   Never held across generated code. Synthetic tests are single-threaded and
   leave stops by longjmp, so their test clock builds have no lock. */
#ifdef RECOMP_DSOUND_TEST_CLOCK
static bool output_lock_held(void) { return false; }
void recomp_dsound_output_lock(void) {}
void recomp_dsound_output_unlock(void) {}
static void pump_wake(void) {}
#elif defined(_WIN32)
static SRWLOCK output_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE pump_cond = CONDITION_VARIABLE_INIT;
static _Thread_local bool output_held;
static bool output_lock_held(void) { return output_held; }
void recomp_dsound_output_lock(void) { AcquireSRWLockExclusive(&output_lock); output_held = true; }
void recomp_dsound_output_unlock(void) { output_held = false; ReleaseSRWLockExclusive(&output_lock); }
static void pump_wake(void) { WakeAllConditionVariable(&pump_cond); }
#else
static pthread_mutex_t output_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t pump_cond;
static bool pump_cond_ready;
#if defined(CLOCK_MONOTONIC) && !defined(__APPLE__)
static bool pump_cond_monotonic;
#endif
static _Thread_local bool output_held;
static bool output_lock_held(void) { return output_held; }
void recomp_dsound_output_lock(void) { pthread_mutex_lock(&output_lock); output_held = true; }
void recomp_dsound_output_unlock(void) { output_held = false; pthread_mutex_unlock(&output_lock); }
static void pump_wake(void) { if (pump_cond_ready) pthread_cond_broadcast(&pump_cond); }
#endif
/* All are read and written only under the output lock. */
static bool pump_stopping;
/* A failure seen by the pump thread, raised on the game thread's next DoWork. */
static const char *pump_failure;
/* When the game thread last pumped; looping rings play at most 100 ms past it. */
static uint64_t game_pump_ms;
/* A failed start retries at the next buffer. */
static bool pump_started;
#ifdef RECOMP_DSOUND_TEST_CLOCK
void recomp_test_dsound_set_pump_running(bool running) { pump_started = running; pump_stopping = false; }
#endif

/* Rollback copies every buffer, and muting covers a re-simulated frame; both
   take the output lock so the pump thread never sees half a restore. */
/* The snapshot packs the live buffers: a header, then per buffer its slot, whether
   its HRTF voice follows, the Buffer bytes before the voice, the voice (only when
   not all zero, as in a 2D buffer) and the bytes after it. Dead slots are zero. */
typedef struct BufferHead { uint32_t count, used; uint64_t serial; } BufferHead;
enum {
    VOICE_OFFSET = offsetof(Buffer, hrtf),
    AFTER_VOICE = VOICE_OFFSET + sizeof(RecompHrtfVoice),
    RECORD_HEAD = 2 * sizeof(uint32_t),
};
size_t recomp_dsound_buffer_state_size(void)
{
    return sizeof(BufferHead) + BUFFER_COUNT * (RECORD_HEAD + sizeof(Buffer));
}
static uint32_t canonical(uint32_t address);
static bool frame_clock;       /* read and written only under the output lock */
static bool output_suppressed; /* read and written only under the output lock */

static void sync_playing_slot(uint32_t slot)
{
    const bool playing = buffers[slot].pcm != NULL &&
        ((mask_test(active_mask, slot) && buffers[slot].model.playing != 0u) ||
            (frame_clock && heard[slot].identity != 0u && heard[slot].model.playing != 0u));
    if (playing) mask_set(playing_mask, slot);
    else mask_clear(playing_mask, slot);
}

void recomp_dsound_buffer_state_save(void *state)
{
    static const RecompHrtfVoice silent;
    uint8_t *out = state, *at = out + sizeof(BufferHead);
    uint32_t count = 0u;
    recomp_dsound_output_lock();
    for (uint32_t w = 0u; w < 4u; ++w) {
        uint64_t bits = active_mask[w];
        while (bits) {
            const uint32_t bit = ctz64(bits);
            bits &= bits - 1u;
            const uint32_t slot = (w << 6) | bit;
            const Buffer *buffer = &buffers[slot];
            const uint32_t record[2] = {slot, memcmp(&buffer->hrtf, &silent, sizeof silent) != 0};
            memcpy(at, record, sizeof record), at += sizeof record;
            memcpy(at, buffer, VOICE_OFFSET), at += VOICE_OFFSET;
            if (record[1]) memcpy(at, &buffer->hrtf, sizeof buffer->hrtf), at += sizeof buffer->hrtf;
            memcpy(at, (const uint8_t *)buffer + AFTER_VOICE, sizeof *buffer - AFTER_VOICE);
            at += sizeof *buffer - AFTER_VOICE;
            ++count;
        }
    }
    const BufferHead head = {count, (uint32_t)(at - out - sizeof head), buffer_serial};
    recomp_dsound_output_unlock();
    memcpy(out, &head, sizeof head);
}
void recomp_dsound_buffer_state_restore(const void *state)
{
    const uint8_t *at = (const uint8_t *)state + sizeof(BufferHead);
    BufferHead head;
    bool saved[BUFFER_COUNT] = {false};
    memcpy(&head, state, sizeof head);
    recomp_dsound_output_lock();
    buffer_serial = head.serial;
    for (uint32_t i = 0u; i < head.count; ++i) {
        uint32_t record[2];
        memcpy(record, at, sizeof record), at += sizeof record;
        const uint32_t slot = record[0];
        Buffer *buffer = &buffers[slot];
        saved[slot] = true;
        memcpy(buffer, at, VOICE_OFFSET), at += VOICE_OFFSET;
        if (record[1]) memcpy(&buffer->hrtf, at, sizeof buffer->hrtf), at += sizeof buffer->hrtf;
        else memset(&buffer->hrtf, 0, sizeof buffer->hrtf);
        memcpy((uint8_t *)buffer + AFTER_VOICE, at, sizeof *buffer - AFTER_VOICE);
        at += sizeof *buffer - AFTER_VOICE;
        if (buffer->root) {
            mask_set(active_mask, slot);
            handle_table[slot] = canonical(buffer->root + PUBLIC_OFFSET);
            if (buffer->is3d && buffer->dirty_3d) mask_set(dirty_3d_mask, slot);
            else mask_clear(dirty_3d_mask, slot);
        } else {
            mask_clear(active_mask, slot);
            mask_clear(dirty_3d_mask, slot);
            handle_table[slot] = 0u;
        }
        sync_playing_slot(slot);
    }
    for (uint32_t w = 0u; w < 4u; ++w) {
        uint64_t bits = active_mask[w];
        while (bits) {
            const uint32_t bit = ctz64(bits);
            bits &= bits - 1u;
            const uint32_t slot = (w << 6) | bit;
            if (!saved[slot]) {
                memset(&buffers[slot], 0, sizeof buffers[slot]);
                mask_clear(active_mask, slot);
                mask_clear(dirty_3d_mask, slot);
                handle_table[slot] = 0u;
            }
            sync_playing_slot(slot);
        }
    }
    if (!output_suppressed && mask_any(playing_mask)) pump_wake();
    recomp_dsound_output_unlock();
}
/* SyncTest: bytes past the packed part are stale. */
bool recomp_dsound_buffer_state_equal(const void *left, const void *right, size_t size)
{
    BufferHead head;
    (void)size;
    memcpy(&head, left, sizeof head);
    return memcmp(left, right, sizeof head + head.used) == 0;
}

static bool output_muted;      /* the Jukebox plays over the game; under the output lock too */
static uint32_t music_mute_handle; /* single muted BGM buffer handle (canonical), or 0 */
static int32_t last_3d_volume_db = -1000; /* live in-game 3D SFX/voice level, under output_lock */
static float last_3d_wet = 0.45f;         /* live stage reverb send on 3D voices, under output_lock */
static RecompDsoundSpatialHint last_3d_spatial; /* latest audible 3D HRTF + routing, under output_lock */

void recomp_dsound_buffer_set_output_suppressed(bool suppressed)
{
    recomp_dsound_output_lock();
    const bool resuming = output_suppressed && !suppressed;
    output_suppressed = suppressed;
    /* Reconcile voices after a rollback's hidden rerun frames: any slot whose
       generation, identity, serial, or hidden-frame reset diverged from what host output
       last heard drops its stale host PCM queue, and every live slot re-applies
       its restored routing on this owner thread. Unchanged voices keep playing. */
    if (resuming && frame_clock) {
        for (uint32_t slot = 0u; slot < BUFFER_COUNT; ++slot) {
            const bool had_hidden_reset = hidden_reset[slot];
            hidden_reset[slot] = false;
            const bool alive = mask_test(active_mask, slot);
            if (heard[slot].identity != 0u &&
                (!alive || had_hidden_reset || heard[slot].identity != identity[slot] ||
                    heard[slot].serial != buffers[slot].serial ||
                    heard[slot].generation != buffers[slot].generation)) {
                reset_host_voice(slot);
                heard[slot].identity = 0u;
            }
            if (alive) apply_routing(&buffers[slot]);
            sync_playing_slot(slot);
        }
        if (mask_any(playing_mask)) pump_wake();
    } else if (!suppressed) {
        memset(hidden_reset, 0, sizeof hidden_reset);
        if (mask_any(playing_mask)) pump_wake();
    }
    recomp_dsound_output_unlock();
}

void recomp_dsound_buffer_set_output_muted(bool muted)
{
    recomp_dsound_output_lock();
    output_muted = muted;
    recomp_dsound_output_unlock();
}

void recomp_dsound_buffer_set_frame_clock(bool locked)
{
    recomp_dsound_output_lock();
    frame_clock = locked;
    for (uint32_t slot = 0u; slot < BUFFER_COUNT; ++slot) sync_playing_slot(slot);
    if (!output_suppressed && mask_any(playing_mask)) pump_wake();
    recomp_dsound_output_unlock();
}

void recomp_dsound_buffer_mix_hint(int32_t *volume_db, float *wet_send, bool *muted)
{
    recomp_dsound_output_lock();
    if (volume_db != NULL) *volume_db = last_3d_volume_db;
    if (wet_send != NULL) *wet_send = last_3d_wet;
    if (muted != NULL) *muted = output_muted;
    recomp_dsound_output_unlock();
}

void recomp_dsound_buffer_spatial_hint(RecompDsoundSpatialHint *out)
{
    if (out == NULL) return;
    recomp_dsound_output_lock();
    *out = last_3d_spatial;
    recomp_dsound_output_unlock();
}

void recomp_dsound_buffer_hit_voice_hints(int32_t *volume_db, float *wet_send, bool *muted,
    RecompDsoundSpatialHint *spatial)
{
    recomp_dsound_output_lock();
    if (volume_db != NULL) *volume_db = last_3d_volume_db;
    if (wet_send != NULL) *wet_send = last_3d_wet;
    if (muted != NULL) *muted = output_muted;
    if (spatial != NULL) *spatial = last_3d_spatial;
    recomp_dsound_output_unlock();
}

static uint32_t canonical(uint32_t address)
{
    if (xbox_survival_items(address)) return address;
    uint32_t window = address & ~(RECOMP_XBOX_RAM_SIZE - 1u);
    return window == 0u || window == RECOMP_XBOX_CACHED_ALIAS ||
        window == RECOMP_XBOX_PHYSICAL_ALIAS ? address & (RECOMP_XBOX_RAM_SIZE - 1u) : UINT32_MAX;
}

void recomp_dsound_buffer_set_music_mute(uint32_t handle)
{
    recomp_dsound_output_lock();
    music_mute_handle = handle != 0u ? canonical(handle) : 0u;
    if (music_mute_handle == UINT32_MAX) music_mute_handle = 0u;
    recomp_dsound_output_unlock();
}

bool recomp_dsound_buffer_music_mute_status(int32_t *volume_out)
{
    bool playing = false;
    int32_t volume = -1590;
    recomp_dsound_output_lock();
    if (music_mute_handle != 0u) {
        for (uint32_t w = 0u; w < 4u; ++w) {
            uint64_t bits = active_mask[w];
            while (bits) {
                const uint32_t bit = ctz64(bits);
                bits &= bits - 1u;
                const uint32_t i = (w << 6) | bit;
                if (handle_table[i] == music_mute_handle) {
                    playing = buffers[i].model.playing != 0u;
                    volume = buffers[i].volume;
                    w = 4u;
                    break;
                }
            }
        }
    }
    recomp_dsound_output_unlock();
    if (volume_out != NULL) *volume_out = volume;
    return playing;
}

static uint8_t *span(uint32_t address, uint32_t size)
{
    if (xbox_survival_items(address)) {
        return size <= XBOX_SURVIVAL_ITEMS_BASE + XBOX_SURVIVAL_ITEMS_SIZE - address
            ? recomp_memory(address, size) : NULL;
    }
    uint32_t offset = canonical(address);
    return address && offset < RECOMP_XBOX_RAM_SIZE && size <= RECOMP_XBOX_RAM_SIZE - offset
        ? recomp_memory(address, size) : NULL;
}

static uint32_t read32(uint32_t address)
{
    uint32_t value;
    memcpy(&value, recomp_memory(address, sizeof value), sizeof value);
    return value;
}

static void write32(uint32_t address, uint32_t value)
{
    memcpy(recomp_memory(address, sizeof value), &value, sizeof value);
}

static uint64_t now_ms(void)
{
#ifdef RECOMP_DSOUND_TEST_CLOCK
    uint64_t recomp_test_dsound_now_ms(void);
    return recomp_test_dsound_now_ms();
#else
    return recomp_xapi_performance_counter() / 1000000u;
#endif
}

/* The host's own clock, which the frame-locked guest clock never replaces. */
static uint64_t wall_ms(void)
{
#ifdef RECOMP_DSOUND_TEST_CLOCK
    uint64_t recomp_test_dsound_wall_ms(void);
    return recomp_test_dsound_wall_ms();
#else
    return recomp_host_monotonic_ms_u64();
#endif
}

static bool buffer_matches(uint32_t slot, uint32_t address)
{
    const Buffer *buffer = &buffers[slot];
    return handle_table[slot] == address && read32(buffer->root + 4u) == buffer->references &&
        read32(address) == buffer->settings;
}

static Buffer *buffer_at(uint32_t handle)
{
    /* The slot each handle was last found in. A stage can ask for the status of
       all 40 voices once per object, so skip the scan when it still holds. */
    static uint8_t hints[BUFFER_COUNT];
    uint32_t address = canonical(handle);
    uint8_t *const hint = &hints[address * 0x9e3779b1u >> 24];
    if (mask_test(active_mask, *hint) && buffer_matches(*hint, address)) return &buffers[*hint];
    for (uint32_t w = 0u; w < 4u; ++w) {
        uint64_t bits = active_mask[w];
        while (bits) {
            const uint32_t bit = ctz64(bits);
            bits &= bits - 1u;
            const uint32_t i = (w << 6) | bit;
            if (buffer_matches(i, address)) {
                *hint = (uint8_t)i;
                return &buffers[i];
            }
        }
    }
    recomp_stop(2, "dsound:buffer-handle-invalid:%08x", handle);
    return NULL;
}

static uint32_t decoded_bytes(const Buffer *buffer, uint32_t bytes)
{
    return buffer->format == 0x69u
        ? bytes / buffer->align * XBOX_ADPCM_BLOCK_SAMPLES * buffer->channels * 2u : bytes;
}

static uint32_t source_cursor(const Buffer *buffer)
{
    uint32_t bytes = buffer->model.cursor_bytes;
    if (buffer->format == 0x69u) bytes = bytes / (64u * buffer->channels * 2u) * buffer->align;
    return bytes / buffer->align * buffer->align;
}

static uint64_t source_ms(const Buffer *buffer, uint32_t bytes)
{
    const uint64_t frames = (uint64_t)(bytes / buffer->align) * (buffer->format == 0x69u ? 64u : 1u);
    return buffer->model.sample_rate ? frames * 1000u / buffer->model.sample_rate : 0u;
}

/* CVTTSS2SI: NaN and out-of-range values give the integer indefinite. */
static int32_t to_int(float value)
{
    return value > -2147483648.0f && value < 2147483648.0f ? (int32_t)value : INT32_MIN;
}

static int32_t clamp_db(int64_t value) { return value < -10000 ? -10000 : value > 0 ? 0 : (int32_t)value; }

/* 0x36344B: amplitude ratio to hundredths of dB. */
static int32_t amplitude_db(float ratio)
{
    return !(ratio > 0.0f) ? -10000 : ratio < 1.0f ? to_int(2000.0f * log10f(ratio)) : 0;
}

/* 0x369565 per-bin 3D terms. Cone and I3DL2 source terms stay zero at their
   defaults. */
static int32_t bin_3d(const Buffer *buffer, uint32_t bin)
{
    const int32_t base = clamp_db(buffer->distance_volume);
    if (bin == 2u) return clamp_db((int64_t)buffer->center + buffer->pan_front + base);
    if (bin == 6u || bin == 7u) return clamp_db((int64_t)buffer->center_front + buffer->pan_front + base);
    return bin == 8u || bin == 9u ? clamp_db((int64_t)buffer->pan_rear + base) : base;
}

/* 0x366A14 front/back split. 0x364B53 enables it only for surround or AC3
   speakers; stereo keeps the whole signal in front. */
static void pan_3d(Buffer *buffer, float azimuth, float elevation, float distance, bool surround)
{
    buffer->pan_front = 0;
    buffer->pan_rear = -10000;
    if (!surround) return;
    float p = ((fabsf(azimuth) * 0.011111111f - 1.0f) * (1.0f - fabsf(elevation) * 0.011111111f) + 1.0f) * 0.5f;
    p = p + p - 0.5f;
    p = !(p <= 1.0f) ? 1.0f : p < 0.0f ? 0.0f : p;
    /* Within half a meter the split eases toward an even front/back share. */
    const float meters = buffer->distance_factor * distance;
    if (meters < 0.5f) p = ((p - 0.5f) * meters + 1.0f) * 0.5f;
    buffer->pan_front = amplitude_db(1.0f - p);
    buffer->pan_rear = amplitude_db(p);
}

/* 0x3697B9: base pitch plus the 3D Doppler term, clamped to [-32767, 8191]
   at 4096 per octave from 48 kHz. */
static uint32_t pitch_hz(const Buffer *buffer)
{
    if (!buffer->doppler) return buffer->frequency;
    long pitch = lrint(4096.0 * log2(buffer->frequency / 48000.0)) + buffer->doppler;
    pitch = pitch < -32767 ? -32767 : pitch > 8191 ? 8191 : pitch;
    return (uint32_t)lround(48000.0 * exp2(pitch / 4096.0));
}

static void apply_routing(Buffer *buffer)
{
    uint32_t headroom[32], channels = buffer->is3d ? 3u : buffer->channels;
    float dry[18], wet[6];
    RecompDsoundMixModel mix = buffer->mix;
    for (uint32_t i = 0u; i < 32u; ++i) headroom[i] = recomp_dsound_effects_headroom(i);
    /* 3D voices reach their bins as the two HRTF ears and the unfiltered voice. */
    for (uint32_t i = 0u; buffer->is3d && i < mix.count; ++i) {
        mix.volumes[mix.bins[i]] = clamp_db((int64_t)mix.volumes[mix.bins[i]] + bin_3d(buffer, mix.bins[i]));
    }
    const uint32_t speakers = recomp_audio_output_speakers();
    if (!recomp_dsound_mix_matrices(&mix, channels, speakers, headroom, dry, wet)) {
        recomp_stop(2, "dsound:signal-route-unbound");
    }
    if (!output_suppressed && buffer->is3d && buffer->model.playing && buffer->volume > -10000) {
        if (wet[2] > 0.0f) {
            const float clamped = wet[2] > 1.0f ? 1.0f : wet[2];
            last_3d_wet += (clamped - last_3d_wet) * 0.25f;
        }
        if (buffer->hrtf.filter.left != NULL && buffer->hrtf.filter.right != NULL &&
            (dry[0] > 0.01f || dry[4] > 0.01f || dry[12] > 0.01f || dry[16] > 0.01f)) {
            last_3d_spatial.hrtf = buffer->hrtf.filter;
            memcpy(last_3d_spatial.dry, dry, sizeof dry);
            memcpy(last_3d_spatial.wet, wet, sizeof wet);
            last_3d_spatial.speakers = speakers;
            last_3d_spatial.valid = true;
        }
    }
    if (!recomp_audio_output_set_voice_routing((uint32_t)(buffer - buffers), channels, dry, wet)) {
        recomp_stop(2, "dsound:routing-failed");
    }
}

/* A silent 3D voice keeps only its guest terms current, which rollback saves;
   Play routes it in reset_output. One that finished is not silent until the host
   has played its queue. Whether it plays is read first, as update_3d can pump a
   one-shot's last span, which still needs its route. */
static void refresh_voice(Buffer *buffer)
{
    const uint32_t slot = (uint32_t)(buffer - buffers);
    const bool audible = !buffer->is3d || mask_test(playing_mask, slot) || wall_ms() < host_tail_ms[slot];
    update_3d(buffer);
    if (audible) apply_routing(buffer);
}

static void refresh_routing(bool only_3d)
{
    recomp_dsound_output_lock();
    for (uint32_t w = 0u; w < 4u; ++w) {
        uint64_t bits = active_mask[w];
        while (bits) {
            const uint32_t bit = ctz64(bits);
            bits &= bits - 1u;
            const uint32_t slot = (w << 6) | bit;
            Buffer *buffer = &buffers[slot];
            if (only_3d && !buffer->is3d) continue;
            set_dirty_3d(buffer, false);
            refresh_voice(buffer);
        }
    }
    recomp_dsound_output_unlock();
}

void recomp_dsound_buffers_refresh_routing(void) { refresh_routing(false); }
void recomp_dsound_buffers_refresh_3d(void) { refresh_routing(true); }

void recomp_dsound_buffers_flush_dirty_3d(void)
{
    recomp_dsound_output_lock();
    if (!mask_any(dirty_3d_mask)) {
        recomp_dsound_output_unlock();
        return;
    }
    for (uint32_t w = 0u; w < 4u; ++w) {
        uint64_t bits = dirty_3d_mask[w];
        while (bits) {
            const uint32_t bit = ctz64(bits);
            bits &= bits - 1u;
            const uint32_t slot = (w << 6) | bit;
            if (!mask_test(active_mask, slot)) {
                mask_clear(dirty_3d_mask, slot);
                continue;
            }
            Buffer *buffer = &buffers[slot];
            if (!buffer->is3d || !buffer->dirty_3d) {
                mask_clear(dirty_3d_mask, slot);
                continue;
            }
            set_dirty_3d(buffer, false);
            refresh_voice(buffer);
        }
    }
    recomp_dsound_output_unlock();
}

static uint32_t read_mix(RecompDsoundMixModel *mix, uint32_t address, bool replace, bool is3d)
{
    if (!address) {
        if (!replace) return RECOMP_DSOUND_POINTER_ERROR;
        /* DirectSoundDefaultMixBins_3D (0x380424) or the stereo default. */
        if (is3d) *mix = (RecompDsoundMixModel){.count = 5u, .bins = {6u, 8u, 7u, 9u, 10u}};
        else recomp_dsound_mix_default(mix);
        return RECOMP_DSOUND_OK;
    }
    uint8_t *header = span(address, 8u);
    uint32_t words[2];
    if (!header) return RECOMP_DSOUND_POINTER_ERROR;
    memcpy(words, header, sizeof words);
    if (words[0] > 8u) return RECOMP_DSOUND_INVALID_PARAM;
    RecompDsoundMixPair pairs[8];
    uint8_t *data = words[0] ? span(words[1], words[0] * sizeof *pairs) : NULL;
    if (words[0] && !data) return RECOMP_DSOUND_POINTER_ERROR;
    if (words[0]) memcpy(pairs, data, words[0] * sizeof *pairs);
    RecompDsoundMixModel next = *mix;
    if (!recomp_dsound_mix_set(&next, pairs, words[0], replace)) return RECOMP_DSOUND_INVALID_PARAM;
    uint32_t headroom[32] = {0};
    float dry[18], wet[6];
    if (!recomp_dsound_mix_matrices(&next, 2u, 2u, headroom, dry, wet)) {
        recomp_stop(2, "dsound:signal-route-unbound");
    }
    *mix = next;
    return RECOMP_DSOUND_OK;
}

static void write_mix(Buffer *buffer)
{
    write32(buffer->settings + 0x24u, buffer->mix.count);
    for (uint32_t i = 0u; i < 8u; ++i) {
        *recomp_memory_i8(buffer->settings + 0x28u + i) =
            (int8_t)(i < buffer->mix.count ? buffer->mix.bins[i] : 0u);
    }
    memcpy(recomp_memory(buffer->settings + 0x30u, sizeof buffer->mix.volumes),
        buffer->mix.volumes, sizeof buffer->mix.volumes);
}

static void reset_output(Buffer *buffer)
{
    /* Host voices belong to the frames the game keeps; a speculative run-ahead
       frame resetting one would discard audio those frames queued. */
    const uint32_t slot = (uint32_t)(buffer - buffers);
    if (!output_suppressed) reset_host_voice(slot);
    else hidden_reset[slot] = true;
    const RecompHrtfFilter filter = buffer->hrtf.filter;
    buffer->hrtf = (RecompHrtfVoice){.filter = filter, .rendered = filter};
    buffer->filled_until_ms = buffer->locked_until_ms = 0u;
    ++buffer->generation;
    /* The backend accepts routing only from its owner thread, so it is set here
       and on every change, never by the pump thread. */
    apply_routing(buffer);
}

static uint64_t bytes_for_ms(const RecompDsoundBufferModel *model, uint64_t ms)
{
    return ms * model->sample_rate / 1000u * model->block_align;
}

/* How far host output may run ahead of the guest's play cursor, and fall
   behind it. The lead covers one ring fill (300 ms in the stall test), so a
   guest stall keeps feeding the device, yet a stalled output cannot drift a
   whole fill (360-740 ms on CRI's rings) ahead of the picture. */
enum { HEARD_AHEAD_MS = 300u, HEARD_BEHIND_MS = 100u, HEARD_RESUME_MS = 50u };

/* Puts output `past` bytes beyond the guest's cursor. A ring that falls
   behind resumes this far past the cursor, inside the game's last Lock: guest
   time runs up to the presenter's two queued frames ahead of real time, and a
   ring the game refills every frame (CRI's announcer) has already rewritten
   what lies behind its cursor. Output put on the cursor fell behind it within
   a frame and skipped 3-6 times a line; three frames past it stays ahead. */
static void resume_past(Heard *h, const RecompDsoundBufferModel *guest, uint64_t past)
{
    uint64_t at = (uint64_t)guest->cursor_bytes + past;
    const uint64_t span = guest->loop_end_bytes - guest->loop_start_bytes;
    if (span != 0u && guest->cursor_bytes >= guest->loop_start_bytes && at >= guest->loop_end_bytes)
        at = guest->loop_start_bytes + (at - guest->loop_end_bytes) % span;
    h->model.cursor_bytes = (uint32_t)at;
    h->model.frame_remainder = guest->frame_remainder;
}

/* The span host output plays next on the frame-locked clock. The guest's
   cursor follows guest time, which falls behind when frames run slow and
   jumps when the game waits; output plays real time from its own place
   instead, near that cursor: ahead into data the game has written (a
   one-shot to its end, a timed ring to its last Lock), behind while the data
   is still there. Past either bound it waits, or skips to the guest's cursor
   (a ring to just past it).
   The pump thread reads a copy of the guest model, which only the game thread moves. */
static uint32_t heard_span(Buffer *buffer, uint64_t now, uint64_t wall, bool background, uint32_t *offset)
{
    Heard *h = &heard[buffer - buffers];
    RecompDsoundBufferModel copy = buffer->model, *guest = background ? &copy : &buffer->model;
    recomp_dsound_buffer_cursor(guest, now);
    /* A re-simulated frame neither plays nor moves output, which resumes at real time. */
    if (output_suppressed) return 0u;
    if (h->identity != identity[buffer - buffers] || h->serial != buffer->serial ||
        h->generation != buffer->generation ||
        h->model.size_bytes != guest->size_bytes || h->model.block_align != guest->block_align ||
        h->model.loop_start_bytes != guest->loop_start_bytes ||
        h->model.loop_end_bytes != guest->loop_end_bytes || h->model.play_flags != guest->play_flags) {
        h->identity = identity[buffer - buffers];
        h->serial = buffer->serial;
        h->generation = buffer->generation;
        h->model = *guest;
        h->model.last_ms = wall;
        /* A ring the game filled before Play starts where a trailing ring
           resumes, three frames past the cursor. Output put on the cursor
           trailed it, guest time running ahead of real time; once CRI's refills
           filled the ring, what lay behind the cursor was already rewritten and
           output skipped 55 ms mid-line. Those 50 ms now come off the line's
           lead-in. */
        if (guest->playing && buffer->prefill_bytes != 0u && (guest->play_flags & RECOMP_DSOUND_PLAY_LOOPING) &&
            guest->loop_start_bytes == 0u && guest->loop_end_bytes == guest->size_bytes) {
            const uint64_t want = bytes_for_ms(guest, HEARD_RESUME_MS);
            const uint64_t cap = buffer->prefill_bytes < guest->size_bytes ? buffer->prefill_bytes : guest->size_bytes;
            const uint64_t past = want < cap ? want : cap - cap % guest->block_align;
            if (past != 0u) resume_past(h, guest, past);
        }
        h->hrtf = (RecompHrtfVoice){.filter = buffer->hrtf.filter, .rendered = buffer->hrtf.filter};
        return 0u;
    }
    /* A one-shot the guest finished plays on to its own end; a stop starts a new generation. */
    if (!guest->playing && (guest->play_flags & RECOMP_DSOUND_PLAY_LOOPING)) h->model.playing = 0u;
    if (!h->model.playing || wall < h->model.last_ms + 10u) return 0u;
    h->model.sample_rate = guest->sample_rate; /* a pitch change plays on from here */
    const bool looping = (guest->play_flags & RECOMP_DSOUND_PLAY_LOOPING) != 0u;
    /* An untimed loop holds the same data on every lap. */
    if (looping && !buffer->filled_until_ms) return recomp_dsound_buffer_consume(&h->model, wall, offset);
    /* After a mute or stall a ring resumes at the guest's cursor, at real time;
       its own place would have run on into data not yet written. */
    if (looping && wall > h->model.last_ms + HEARD_BEHIND_MS) {
        h->model.cursor_bytes = guest->cursor_bytes;
        h->model.frame_remainder = guest->frame_remainder;
        h->model.last_ms = wall;
        return 0u;
    }
    const uint32_t start = recomp_dsound_buffer_cursor(&h->model, h->model.last_ms);
    uint64_t ahead = 0u, behind = bytes_for_ms(guest, HEARD_BEHIND_MS), span = 0u;
    int64_t place = (int64_t)start - guest->cursor_bytes;
    if (looping) {
        /* A ring holds its last Lock ahead of the cursor; the next one reuses
           the oldest data behind it, assumed at most a quarter of the ring.
           Output plays into that last Lock, up to HEARD_AHEAD_MS ahead: a
           guest stall (a slow frame, a load, or a wait for the other player)
           freezes guest time, and the old 50 ms bound stopped feeding the
           device while the ring still held hundreds of milliseconds, draining
           the queue and cutting the voices it carries. Past the bound output
           waits for the cursor instead of running a whole fill ahead. */
        span = guest->loop_end_bytes - guest->loop_start_bytes;
        const uint64_t lead = bytes_for_ms(guest, buffer->filled_until_ms > now ? buffer->filled_until_ms - now : 0u);
        const uint64_t kept = span - span / 4u > lead ? span - span / 4u - lead : 0u;
        ahead = bytes_for_ms(guest, HEARD_AHEAD_MS);
        if (ahead > lead) ahead = lead;
        if (ahead > span) ahead = span;
        if (behind > kept) behind = kept;
        if (start >= guest->loop_start_bytes && guest->cursor_bytes >= guest->loop_start_bytes) {
            const uint64_t forward = ((uint64_t)start + span - guest->cursor_bytes) % span;
            const uint64_t mid = span > ahead + behind ? (span - ahead - behind) / 2u : 0u;
            place = forward <= ahead + mid ? (int64_t)forward : (int64_t)forward - (int64_t)span;
        }
    }
    /* A ring too full to trail its cursor by a frame step moves past it as
       soon as it trails at all, near the line's start, instead of mid-word. */
    const uint64_t resume = looping ? bytes_for_ms(guest, HEARD_RESUME_MS) : 0u;
    if (place < -(int64_t)behind || (behind < resume && place < 0)) {
        const uint64_t past = resume < ahead ? resume : ahead - ahead % guest->block_align;
        if (past != 0u) fprintf(stderr, "recomp dsound: ring %u moved %lld ms past the cursor\n",
            (unsigned)(buffer - buffers), (long long)(((int64_t)past - place) * 1000 / (int64_t)bytes_for_ms(guest, 1000u)));
        resume_past(h, guest, past);
        place = (int64_t)past;
    }
    uint32_t bytes = recomp_dsound_buffer_consume(&h->model, wall, offset);
    if (!looping) return bytes; /* a one-shot plays on to its end */
    const uint64_t room = place < 0 ? ahead + (uint64_t)-place : (uint64_t)place < ahead ? ahead - (uint64_t)place : 0u;
    if (bytes > room) {
        bytes = (uint32_t)(room - room % guest->block_align);
        uint64_t end = (uint64_t)*offset + bytes;
        if (end >= guest->loop_end_bytes) end = guest->loop_start_bytes + (end - guest->loop_end_bytes) % span;
        h->model.cursor_bytes = (uint32_t)end;
        h->model.frame_remainder = 0u;
    }
    return bytes;
}

static void output_span(Buffer *buffer, uint32_t offset, uint32_t bytes, bool background);

static bool has_output(const Buffer *buffer)
{
    return buffer->pcm && (buffer->model.playing || (frame_clock && heard[buffer - buffers].model.playing));
}

/* Copies the cursor's span up to now into host output. The pump thread
   (background) batches >= 10 ms and leaves failures to the game thread. */
static void pump(Buffer *buffer, uint64_t now, uint64_t wall, bool background)
{
    if (!recomp_audio_output_ready()) {
        if (background) return;
        recomp_stop(2, "dsound:audio-output-failed");
    }
    /* Every game-thread call counts, so a loop started by Play is not capped behind its start. */
    if (!background) game_pump_ms = now;
    const uint32_t slot = (uint32_t)(buffer - buffers);
    if (!has_output(buffer)) return;
    uint32_t offset = 0u, bytes;
    if (frame_clock) bytes = heard_span(buffer, now, wall, background, &offset);
    else {
        /* A stalled game cannot refill a ring: play what its last Lock filled, and
           at least 100 ms, then go quiet; past that the ring would replay audio
           already heard. */
        if (background && (buffer->model.play_flags & RECOMP_DSOUND_PLAY_LOOPING)) {
            uint64_t limit = game_pump_ms + 100u;
            if (buffer->filled_until_ms > limit) limit = buffer->filled_until_ms;
            if (now > limit) now = limit;
        }
        if (background && now < buffer->model.last_ms + 10u) return;
        bytes = recomp_dsound_buffer_consume(&buffer->model, now, &offset);
    }
    if (bytes) output_span(buffer, offset, bytes, background);
    sync_playing_slot(slot);
}

static void pump_one(Buffer *buffer, uint64_t now)
{
    pump(buffer, now, frame_clock && has_output(buffer) ? wall_ms() : 0u, false);
}

/* Apart from pump, so a call with nothing to play skips probing this 80 KB stack frame. */
#if defined(_MSC_VER)
__declspec(noinline)
#elif defined(__GNUC__)
__attribute__((noinline))
#endif
static void output_span(Buffer *buffer, uint32_t offset, uint32_t bytes, bool background)
{
    const uint32_t slot = (uint32_t)(buffer - buffers);
    int16_t samples[40000];
    uint8_t *pcm = (uint8_t *)samples;
    const char *failure = bytes > sizeof samples ? "dsound:buffer-output-size" : NULL;
    uint32_t end = buffer->model.play_flags & RECOMP_DSOUND_PLAY_LOOPING
        ? buffer->model.loop_end_bytes : buffer->model.size_bytes;
    for (uint32_t written = 0u; !failure && written < bytes;) {
        uint32_t count = end - offset;
        const uint8_t *source;
        int16_t decoded[XBOX_ADPCM_BLOCK_SAMPLES * 2u];
        if (buffer->format == 0x69u) {
            uint32_t block_bytes = 64u * buffer->channels * 2u;
            uint32_t within = offset % block_bytes;
            if (count > block_bytes - within) count = block_bytes - within;
            if (!xbox_adpcm_decode_block(buffer->pcm + offset / block_bytes * buffer->align,
                    buffer->align, buffer->channels, decoded, 128u)) {
                failure = "dsound:buffer-adpcm-invalid";
                break;
            }
            source = (const uint8_t *)decoded + within;
        } else source = buffer->pcm + offset;
        if (count > bytes - written) count = bytes - written;
        memcpy(pcm + written, source, count);
        written += count;
        offset += count;
        if (offset == end) offset = buffer->model.loop_start_bytes;
    }
    if (failure) {
        if (!background) recomp_stop(2, "%s", failure);
        if (frame_clock) heard[slot].model.playing = 0u;
        else buffer->model.playing = 0u;
        sync_playing_slot(slot);
        pump_failure = failure;
        return;
    }
    /* On the frame-locked clock the ears' state follows output, not the guest. */
    RecompHrtfVoice *voice = frame_clock ? &heard[slot].hrtf : &buffer->hrtf;
    voice->filter = buffer->hrtf.filter;
    const bool muted = output_muted ||
        (music_mute_handle != 0u && buffer->root + PUBLIC_OFFSET == music_mute_handle);
    if (!buffer->is3d && !output_suppressed) {
        recomp_audio_output_submit(slot, pcm, bytes, buffer->model.sample_rate, buffer->channels,
            buffer->format == 0x69u ? 16u : buffer->bits, muted ? -10000 : buffer->volume);
    }
    /* The APU filters 3D voices at 48 kHz; pieces keep each submission in bounds. */
    static float ears[3u * 20000u];
    uint32_t limit = (uint32_t)((uint64_t)19000u * buffer->model.sample_rate / RECOMP_HRTF_RATE);
    if (!limit) limit = 1u;
    for (uint32_t done = 0u, frames = buffer->is3d ? bytes / 2u : 0u; done < frames;) {
        uint32_t piece = frames - done < limit ? frames - done : limit;
        uint32_t rendered = recomp_hrtf_render(voice, samples + done, piece,
            buffer->model.sample_rate, ears, 20000u);
        if (rendered && !output_suppressed) {
            recomp_audio_output_submit(slot, (const uint8_t *)(const void *)ears, rendered * 12u,
                RECOMP_HRTF_RATE, 3u, 32u, muted ? -10000 : buffer->volume);
            host_tail_ms[slot] = wall_ms() + RECOMP_AUDIO_OUTPUT_MAX_QUEUE_MS + rendered * 1000u / RECOMP_HRTF_RATE;
        }
        done += piece;
    }
    if (!background && !recomp_audio_output_ready()) recomp_stop(2, "dsound:audio-output-failed");
}

/* DSOUND 5849 CDirectSound3DCalculator (0x365553, 0x364236) with the full-HRTF
   routines DirectSoundUseFullHRTF installs (0x366D1A). DOA2 never sets listener
   orientation or factors, cones, mode, rolloff curves or I3DL2 sources; they
   keep their 0x3803B4 defaults (+z ahead, +y up, factors 1). */
static void update_3d(Buffer *buffer)
{
    static const uint8_t *bank, *map;
    static const float *front_table, *center_table;
    float listener[6], d[3], n[3] = {0.0f, 0.0f, 0.0f}, u = 0.0f, azimuth, elevation;
    if (!buffer->is3d) return;
    pump_one(buffer, now_ms());
    recomp_dsound_listener_vectors(listener);
    for (int i = 0; i < 3; ++i) d[i] = buffer->position[i] - listener[i];
    const float distance = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    for (int i = 0; distance > 0.0f && i < 3; ++i) n[i] = d[i] / distance;

    /* 0x366873 without a curve: -2000 log10(1 + rolloff (d / min - 1)), d held at max. */
    const float held = buffer->max_distance < distance ? buffer->max_distance : distance;
    const float x = (held / buffer->min_distance - 1.0f) * buffer->rolloff;
    buffer->distance_volume = distance <= buffer->min_distance || x < 0.0f
        ? 0 : to_int(-2000.0f * log10f(x + 1.0f));

    if (!bank) {
        bank = recomp_memory(HRTF_BANK, HRTF_BANK_SIZE);
        map = recomp_memory(HRTF_MAP, HRTF_MAP_SIZE);
        front_table = (const float *)(const void *)recomp_memory(CENTER_FRONT, CENTER_STEPS * sizeof(float));
        center_table = (const float *)(const void *)recomp_memory(CENTER, CENTER_STEPS * sizeof(float));
    }
    recomp_hrtf_angles(n[0], n[1], n[2], &azimuth, &elevation);
    const bool surround = recomp_audio_output_speakers() == 6u;
    buffer->hrtf.filter = recomp_hrtf_lookup(bank, map, azimuth, elevation, surround);
    pan_3d(buffer, azimuth, elevation, distance, surround);

    /* 0x366AE3, enabled by 0x364970 when mix slot 4 is the center bin. */
    buffer->center_front = buffer->center = 0;
    if (buffer->mix.count >= 5u && buffer->mix.bins[4] == 2u) {
        const int32_t a = to_int(fabsf(azimuth)), e = to_int(fabsf(elevation));
        buffer->center = -10000;
        if (a >= 0 && a < CENTER_STEPS && e >= 0 && e < CENTER_STEPS) {
            buffer->center = amplitude_db(center_table[a] * center_table[e]);
            buffer->center_front = amplitude_db(1.0f - front_table[a] * front_table[e]);
        }
    }

    /* 0x366828 and 0x366B85: radial speed in m/s against the speed of sound. */
    for (int i = 0; i < 3; ++i) u += (buffer->velocity[i] - listener[3 + i]) * n[i];
    const float v = buffer->distance_factor * u;
    buffer->doppler = v == 0.0f ? 0 : !(v < 342.0f) ? -32767 : !(v > -342.0f) ? 4096
        : (int32_t)lrintf(4096.0f * log2f(1.0f - v * 0.0029239766f));
    if (buffer->size) {
        const uint32_t next_rate = pitch_hz(buffer);
        if (buffer->model.sample_rate != next_rate) {
            recomp_dsound_buffer_set_frequency(&buffer->model, next_rate, now_ms());
            buffer->filled_until_ms = buffer->locked_until_ms = 0u; /* timed at the old rate */
        }
    }
}

static void pump_playing_locked(uint64_t now, uint64_t wall, bool background)
{
    /* The pump thread already feeds these voices, so DoWork leaves it spans under
       10 ms. On the frame-locked clock every call moves the guest's cursor, and
       heard_span batches output itself. */
    const bool batch = !background && !frame_clock && pump_started && !pump_stopping;
    for (uint32_t w = 0u; w < 4u; ++w) {
        uint64_t bits = playing_mask[w];
        while (bits) {
            const uint32_t bit = ctz64(bits);
            bits &= bits - 1u;
            const uint32_t i = (w << 6) | bit;
            if (!mask_test(active_mask, i)) mask_clear(playing_mask, i);
            else if (!batch || now >= buffers[i].model.last_ms + 10u) pump(&buffers[i], now, wall, background);
        }
    }
}

static void start_pump(void);

void recomp_dsound_buffers_pump(void)
{
    recomp_dsound_output_lock();
    /* The game thread owns the output, so a lost device reopens from here even
       when only another thread (the Jukebox) is playing. */
    recomp_audio_output_initialize();
    if (pump_failure) recomp_stop(2, "%s", pump_failure);
    if (mask_any(active_mask)) {
        if (!recomp_audio_output_ready()) recomp_stop(2, "dsound:audio-output-failed");
        start_pump(); /* the buffers may be older than a device that was missing */
        const uint64_t now = now_ms(), wall = frame_clock ? wall_ms() : 0u;
        game_pump_ms = now;
        pump_playing_locked(now, wall, false);
    }
    recomp_dsound_output_unlock();
}

#ifndef RECOMP_DSOUND_TEST_CLOCK
#ifdef _WIN32
static DWORD WINAPI pump_thread(LPVOID unused)
{
    (void)unused;
    recomp_dsound_output_lock();
    for (;;) {
        while (!pump_stopping && !mask_any(playing_mask)) {
            SleepConditionVariableSRW(&pump_cond, &output_lock, INFINITE, 0u);
        }
        if (pump_stopping) {
            pump_started = false; /* the next buffer starts another */
            break;
        }
        const uint64_t now = now_ms(), wall = frame_clock ? wall_ms() : 0u;
        pump_playing_locked(now, wall, true);
        if (pump_stopping) {
            pump_started = false;
            break;
        }
        SleepConditionVariableSRW(&pump_cond, &output_lock, 10u, 0u);
    }
    recomp_dsound_output_unlock();
    return 0u;
}
#else
static void *pump_thread(void *unused)
{
    (void)unused;
    recomp_dsound_output_lock();
    for (;;) {
        while (!pump_stopping && !mask_any(playing_mask)) {
            pthread_cond_wait(&pump_cond, &output_lock);
        }
        if (pump_stopping) {
            pump_started = false;
            break;
        }
        const uint64_t now = now_ms(), wall = frame_clock ? wall_ms() : 0u;
        pump_playing_locked(now, wall, true);
        if (pump_stopping) {
            pump_started = false;
            break;
        }
        struct timespec deadline;
#if defined(CLOCK_MONOTONIC) && !defined(__APPLE__)
        clock_gettime(pump_cond_monotonic ? CLOCK_MONOTONIC : CLOCK_REALTIME, &deadline);
#else
        clock_gettime(CLOCK_REALTIME, &deadline);
#endif
        deadline.tv_nsec += 10000000L;
        if (deadline.tv_nsec >= 1000000000L) {
            deadline.tv_sec += 1;
            deadline.tv_nsec -= 1000000000L;
        }
        pthread_cond_timedwait(&pump_cond, &output_lock, &deadline);
    }
    recomp_dsound_output_unlock();
    return NULL;
}
#endif
#endif

/* Feeds host output while the game thread is busy, as the APU plays guest
   buffers on its own; a frame hitch then delays only the guest's refills.
   Synthetic tests keep pumping on their test clock. */
static void start_pump(void)
{
#ifndef RECOMP_DSOUND_TEST_CLOCK
    pump_stopping = false; /* a pump that has not seen a reset yet keeps running */
    if (pump_started || !recomp_audio_output_enabled()) return;
#ifdef _WIN32
    HANDLE thread = CreateThread(NULL, 0u, pump_thread, NULL, 0u, NULL);
    pump_started = thread != NULL;
    if (thread) { SetThreadPriority(thread, THREAD_PRIORITY_HIGHEST); CloseHandle(thread); }
#else
    if (!pump_cond_ready) {
#if defined(CLOCK_MONOTONIC) && !defined(__APPLE__)
        pthread_condattr_t attr;
        pthread_condattr_init(&attr);
        pump_cond_monotonic = pthread_condattr_setclock(&attr, CLOCK_MONOTONIC) == 0;
        pump_cond_ready = pthread_cond_init(&pump_cond, &attr) == 0;
        pthread_condattr_destroy(&attr);
#else
        pump_cond_ready = pthread_cond_init(&pump_cond, NULL) == 0;
#endif
    }
    pthread_t thread;
    pump_started = pump_cond_ready && pthread_create(&thread, NULL, pump_thread, NULL) == 0;
    if (pump_started) pthread_detach(thread);
#endif
    if (!pump_started) fprintf(stderr, "recomp dsound: output pump thread failed to start\n");
#endif
}

static void dispose(Buffer *buffer)
{
    const uint32_t slot = (uint32_t)(buffer - buffers);
    mask_clear(active_mask, slot);
    mask_clear(playing_mask, slot);
    mask_clear(dirty_3d_mask, slot);
    handle_table[slot] = 0u;
    if (!output_suppressed) reset_host_voice(slot);
    else hidden_reset[slot] = true;
    if (buffer->owned) recomp_kernel_free_pool(buffer->owned);
    if (buffer->settings) recomp_kernel_free_pool(buffer->settings);
    if (buffer->root) recomp_kernel_free_pool(buffer->root);
    *buffer = (Buffer){0};
}

void recomp_dsound_buffers_reset(void)
{
    /* A stop raised under the lock exits through here; the process ends anyway. */
    if (output_lock_held()) { pump_stopping = true; pump_wake(); return; }
    recomp_dsound_output_lock();
    pump_stopping = true;
    pump_wake();
    music_mute_handle = 0u;
    memset(hidden_reset, 0, sizeof hidden_reset);
    for (uint32_t w = 0u; w < 4u; ++w) {
        uint64_t bits = active_mask[w];
        while (bits) {
            const uint32_t bit = ctz64(bits);
            bits &= bits - 1u;
            dispose(&buffers[(w << 6) | bit]);
            recomp_dsound_device_release_owner();
        }
    }
    memset(active_mask, 0, sizeof active_mask);
    memset(playing_mask, 0, sizeof playing_mask);
    memset(dirty_3d_mask, 0, sizeof dirty_3d_mask);
    memset(handle_table, 0, sizeof handle_table);
    last_3d_volume_db = -1000;
    last_3d_wet = 0.45f;
    memset(&last_3d_spatial, 0, sizeof last_3d_spatial);
    recomp_dsound_output_unlock();
}

int recomp_dsound_buffer_addref_root(uint32_t root, uint32_t *references)
{
    uint32_t address = canonical(root);
    uint32_t target = canonical(address + PUBLIC_OFFSET);
    int found = 0;
    recomp_dsound_output_lock();
    for (uint32_t w = 0u; w < 4u; ++w) {
        uint64_t bits = active_mask[w];
        while (bits) {
            const uint32_t bit = ctz64(bits);
            bits &= bits - 1u;
            const uint32_t i = (w << 6) | bit;
            if (handle_table[i] == target && buffers[i].root == address) {
                Buffer *buffer = buffer_at(address + PUBLIC_OFFSET);
                if (buffer->references == UINT32_MAX) recomp_stop(2, "dsound:buffer-refcount-overflow");
                *references = ++buffer->references;
                write32(address + 4u, *references);
                found = 1;
                w = 4u;
                break;
            }
        }
    }
    recomp_dsound_output_unlock();
    return found;
}

static uint32_t set_data(Buffer *buffer, uint32_t data, uint32_t size)
{
    if (size % buffer->align || (buffer->format == 0x69u &&
        (uint64_t)(size / buffer->align) * 64u * buffer->channels * 2u > UINT32_MAX)) {
        return RECOMP_DSOUND_INVALID_PARAM;
    }
    if (data && size && !span(data, size)) return RECOMP_DSOUND_POINTER_ERROR;
    if (canonical(data) == canonical(buffer->data) && size == buffer->size) return RECOMP_DSOUND_OK;
    if (buffer->owned && data && size) {
        uint32_t start = canonical(data);
        if (start < buffer->owned + buffer->owned_size && buffer->owned < (uint64_t)start + size)
            return RECOMP_DSOUND_INVALID_PARAM;
    }
    uint32_t owned = 0u;
    if (!data && size) {
        if (size > RECOMP_XBOX_RAM_SIZE - 31u) return RECOMP_DSOUND_OUT_OF_MEMORY;
        owned = recomp_kernel_allocate_pool(size + 31u);
        if (!owned) return RECOMP_DSOUND_OUT_OF_MEMORY;
        data = (owned + 31u) & ~31u;
        uint8_t *storage = span(data, size);
        if (!storage) { recomp_kernel_free_pool(owned); return RECOMP_DSOUND_OUT_OF_MEMORY; }
        memset(storage, buffer->format == 1u && buffer->bits == 8u ? 0x80 : 0, size);
    }
    pump_one(buffer, now_ms());
    reset_output(buffer);
    if (buffer->owned) recomp_kernel_free_pool(buffer->owned);
    buffer->owned = owned;
    buffer->owned_size = owned ? size + 31u : 0u;
    buffer->data = size ? data : 0u;
    buffer->size = size;
    buffer->pcm = size ? span(data, size) : NULL;
    buffer->model = (RecompDsoundBufferModel){0};
    sync_playing_slot((uint32_t)(buffer - buffers));
    buffer->filled_until_ms = 0u;
    buffer->locked_until_ms = 0u;
    buffer->prefill_bytes = 0u;
    if (size) recomp_dsound_buffer_configure(&buffer->model, decoded_bytes(buffer, size),
        pitch_hz(buffer), buffer->channels * (buffer->format == 0x69u ? 2u : buffer->bits / 8u), now_ms());
    write32(buffer->settings + 8u, buffer->flags | (owned ? 0x80000000u : 0u));
    write32(buffer->settings + 0xbcu, buffer->data);
    write32(buffer->settings + 0xc0u, size);
    return RECOMP_DSOUND_OK;
}

static void create_buffer_locked(void)
{
    recomp_dsound_require_device(kernel_arg(1u));
    uint32_t desc_address = kernel_arg(2u), output = kernel_arg(3u);
    uint32_t result = RECOMP_DSOUND_POINTER_ERROR, desc[6];
    uint8_t *desc_span = span(desc_address, sizeof desc);
    if (!span(output, 4u)) { kernel_return(4u, result); return; }
    write32(output, 0u);
    if (!desc_span) { kernel_return(4u, result); return; }
    memcpy(desc, desc_span, sizeof desc);
    if (desc[0] != sizeof desc || kernel_arg(4u)) { kernel_return(4u, RECOMP_DSOUND_INVALID_PARAM); return; }
    if (desc[5]) recomp_stop(2, "dsound:buffer-input-bin-unbound");
    if (desc[1] & ~0x400b0u) recomp_stop(2, "dsound:buffer-create-flags-unbound:%08x", desc[1]);
    uint8_t *format = span(desc[3], 18u);
    if (!format) { kernel_return(4u, result); return; }
    uint16_t tag, channels, bits, align, extra;
    uint32_t rate, average;
    memcpy(&tag, format, 2); memcpy(&channels, format + 2, 2);
    memcpy(&rate, format + 4, 4); memcpy(&average, format + 8, 4);
    memcpy(&align, format + 12, 2); memcpy(&bits, format + 14, 2); memcpy(&extra, format + 16, 2);
    uint16_t samples = 0u;
    if (tag == 0x69u && extra == 2u && span(desc[3], 20u)) memcpy(&samples, format + 18, 2);
    result = RECOMP_DSOUND_INVALID_PARAM;
    if (channels < 1 || channels > 2 || rate < 1000 || rate > 200000 ||
        (tag != 1u && tag != 0x69u) ||
        (tag == 1u && ((bits != 8 && bits != 16) || align != channels * bits / 8 ||
            average != rate * align || extra != 0u)) ||
        (tag == 0x69u && (bits != 4 || align != 36u * channels || extra != 2u ||
            !span(desc[3], 20u) || samples != 64u))) {
        kernel_return(4u, result); return;
    }
    const bool is3d = (desc[1] & 0x10u) != 0u;
    if (is3d && (channels != 1u || (tag == 1u && bits != 16u))) recomp_stop(2, "dsound:buffer-3d-format-unbound");
    uint32_t slot = BUFFER_COUNT;
    RecompDsoundMixModel mix;
    recomp_dsound_mix_default(&mix);
    result = read_mix(&mix, desc[4], true, is3d);
    if (result != RECOMP_DSOUND_OK) { kernel_return(4u, result); return; }
    for (uint32_t w = 0u; w < 4u; ++w) {
        if (active_mask[w] != UINT64_MAX) {
            slot = (w << 6) | ctz64(~active_mask[w]);
            break;
        }
    }
    if (slot == BUFFER_COUNT) { kernel_return(4u, RECOMP_DSOUND_OUT_OF_MEMORY); return; }
    Buffer *buffer = &buffers[slot];
    identity[slot] = ++identities;
    *buffer = (Buffer){.root = recomp_kernel_allocate_pool(ROOT_SIZE),
        .settings = recomp_kernel_allocate_pool(SETTINGS_SIZE), .references = 1u,
        .flags = desc[1], .format = tag, .channels = channels, .bits = bits, .align = align,
        .rate = rate, .frequency = rate, .headroom = (desc[1] & 0x382010u) ? 0u : 600u, .is3d = is3d,
        /* 3D defaults from the 5849 template at 0x3803B4. */
        .min_distance = 1.0f, .max_distance = 1000000000.0f, .distance_factor = 1.0f, .rolloff = 1.0f,
        .pan_rear = -10000, .serial = ++buffer_serial};
    if (!buffer->root || !buffer->settings) { dispose(buffer); kernel_return(4u, RECOMP_DSOUND_OUT_OF_MEMORY); return; }
    mask_set(active_mask, slot);
    mask_clear(dirty_3d_mask, slot);
    handle_table[slot] = canonical(buffer->root + PUBLIC_OFFSET);
    buffer->volume = -(int32_t)buffer->headroom;
    buffer->mix = mix;
    memset(recomp_memory(buffer->root, ROOT_SIZE), 0, ROOT_SIZE);
    memset(recomp_memory(buffer->settings, SETTINGS_SIZE), 0, SETTINGS_SIZE);
    write32(buffer->root, recomp_xdk5849_config()->dsound.buffer_vtable);
    write32(buffer->root + 4u, 1u);
    write32(buffer->root + 8u, recomp_dsound_current_device() - 8u);
    write32(buffer->root + 0x10u, read32(recomp_dsound_current_device()));
    write32(buffer->root + 0x14u, buffer->root + 0x14u);
    write32(buffer->root + 0x18u, buffer->root + 0x14u);
    write32(buffer->root + PUBLIC_OFFSET, buffer->settings);
    write32(buffer->settings + 8u, buffer->flags);
    write32(buffer->settings + 0x1cu, (uint32_t)buffer->volume);
    write32(buffer->settings + 0x20u, buffer->headroom);
    write_mix(buffer);
    update_3d(buffer);
    buffer->hrtf.rendered = buffer->hrtf.filter;
    result = set_data(buffer, 0u, desc[2]);
    if (result != RECOMP_DSOUND_OK) dispose(buffer);
    else { recomp_dsound_device_add_owner(); write32(output, buffer->root + PUBLIC_OFFSET); start_pump(); }
    kernel_return(4u, result);
}

static void create_buffer(void)
{
    recomp_dsound_output_lock();
    create_buffer_locked();
    recomp_dsound_output_unlock();
}

static uint32_t release_buffer(Buffer *buffer)
{
    uint32_t references = --buffer->references;
    write32(buffer->root + 4u, references);
    if (!references) { dispose(buffer); recomp_dsound_device_release_owner(); }
    return references;
}

enum Operation { RELEASE, DATA, LOCK, UNLOCK, PLAY, STOP, STOP_EX, STATUS, POSITION, SEEK, LOOP, FREQUENCY, VOLUME, HEADROOM, MIX_BINS, MIX_VOLUMES,
    POSITION_3D, VELOCITY_3D, MIN_DISTANCE, MAX_DISTANCE, DISTANCE_FACTOR, ROLLOFF };
static uint32_t status_bits(const Buffer *buffer)
{
    return buffer->model.playing ? 1u | ((buffer->model.play_flags & 1u) ? 4u : 0u) : 0u;
}

static void buffer_call(enum Operation operation, uint32_t arguments)
{
    recomp_dsound_output_lock();
    Buffer *buffer = buffer_at(kernel_arg(1u));
    if (operation != RELEASE && !recomp_audio_output_ready()) recomp_stop(2, "dsound:audio-output-failed");
    uint32_t value = arguments >= 2u ? kernel_arg(2u) : 0u;
    uint32_t result = RECOMP_DSOUND_OK;
    uint64_t now = now_ms();
    switch (operation) {
    case MIX_BINS: case MIX_VOLUMES:
        result = read_mix(&buffer->mix, value, operation == MIX_BINS, buffer->is3d);
        if (!result) { write_mix(buffer); set_dirty_3d(buffer, false); update_3d(buffer); apply_routing(buffer); }
        break;
    case POSITION_3D: case VELOCITY_3D: case MIN_DISTANCE: case MAX_DISTANCE: case DISTANCE_FACTOR: case ROLLOFF: {
        /* The 5849 setters store without validation (0x364C2B-0x364D68). */
        if (!buffer->is3d) recomp_stop(2, "dsound:buffer-not-3d");
        float *target = operation == POSITION_3D ? buffer->position : operation == VELOCITY_3D ? buffer->velocity
            : operation == MIN_DISTANCE ? &buffer->min_distance : operation == MAX_DISTANCE ? &buffer->max_distance
            : operation == DISTANCE_FACTOR ? &buffer->distance_factor : &buffer->rolloff;
        for (uint32_t i = 0u; i + 2u < arguments; ++i) {
            uint32_t bits = kernel_arg(2u + i);
            memcpy(target + i, &bits, sizeof bits);
        }
        if (kernel_arg(arguments) & 1u) {
            set_dirty_3d(buffer, true);
        } else {
            set_dirty_3d(buffer, false);
            update_3d(buffer);
            apply_routing(buffer);
        }
        break;
    }
    case RELEASE: result = release_buffer(buffer); break;
    case DATA: result = set_data(buffer, value, kernel_arg(3u)); break;
    case LOCK: {
        uint32_t bytes = kernel_arg(3u), flags = kernel_arg(8u), size = buffer->size;
        uint32_t p1 = kernel_arg(4u), n1 = kernel_arg(5u), p2 = kernel_arg(6u), n2 = kernel_arg(7u);
        if (!span(p1, 4u) || !span(n1, 4u) || (p2 && !span(p2, 4u)) ||
            (n2 && !span(n2, 4u)) || (!p2 != !n2)) { result = RECOMP_DSOUND_POINTER_ERROR; break; }
        pump_one(buffer, now);
        if (flags & 1u) value = source_cursor(buffer);
        if (flags & 2u) bytes = size;
        if (!size || value >= size || !bytes || bytes > size || (flags & ~3u) ||
            value % buffer->align || bytes % buffer->align) { result = RECOMP_DSOUND_INVALID_PARAM; break; }
        uint32_t first = bytes < size - value ? bytes : size - value;
        if (bytes > first && !p2) { result = RECOMP_DSOUND_INVALID_PARAM; break; }
        write32(p1, buffer->data + value); write32(n1, first);
        if (p2) { write32(p2, bytes > first ? buffer->data : 0u); write32(n2, bytes - first); }
        /* Only a ring looping the whole buffer is timed; a fill of all of it, or
           one ending at the cursor, leaves a whole lap unheard. */
        const uint32_t ahead = (value + bytes + size - source_cursor(buffer)) % size;
        const bool ring = buffer->model.loop_start_bytes == 0u && buffer->model.loop_end_bytes == buffer->model.size_bytes;
        buffer->locked_until_ms = buffer->model.playing && ring
            ? now + source_ms(buffer, bytes == size || !ahead ? size : ahead) : 0u;
        break;
    }
    case UNLOCK: {
        uint32_t size = kernel_arg(3u), second = kernel_arg(4u), second_size = kernel_arg(5u);
        uint32_t offset = canonical(value), data = canonical(buffer->data);
        if (!buffer->size || offset < data || offset >= data + buffer->size ||
            size > data + buffer->size - offset || second_size > buffer->size - size ||
            (second_size && (offset + size != data + buffer->size || canonical(second) != data))) result = RECOMP_DSOUND_INVALID_PARAM;
        else {
            buffer->filled_until_ms = buffer->locked_until_ms;
            if (!buffer->model.playing) {
                const uint32_t written = second_size ? size + second_size : (offset - data) + size;
                const uint32_t decoded = decoded_bytes(buffer, written);
                if (decoded > buffer->prefill_bytes) buffer->prefill_bytes = decoded;
            } else {
                buffer->prefill_bytes = 0u;
            }
        }
        buffer->locked_until_ms = 0u;
        break;
    }
    case PLAY: {
        uint32_t flags = kernel_arg(4u);
        if (flags & ~3u) recomp_stop(2, "dsound:buffer-play-flags-unbound:%08x", flags);
        if (buffer->is3d && buffer->dirty_3d) {
            set_dirty_3d(buffer, false);
            update_3d(buffer);
            apply_routing(buffer);
        }
        pump_one(buffer, now);
        const bool was_playing = buffer->model.playing != 0u;
        uint32_t continuing = buffer->model.playing && !(flags & RECOMP_DSOUND_PLAY_FROMSTART);
        result = recomp_dsound_buffer_play(&buffer->model, flags, now);
        if (!result) {
            const uint32_t slot = (uint32_t)(buffer - buffers);
            sync_playing_slot(slot);
            if (!output_suppressed && buffer->is3d && buffer->volume > -10000) last_3d_volume_db = buffer->volume;
            if (!continuing) reset_output(buffer);
            if (!output_suppressed && !was_playing) pump_wake();
        }
        break;
    }
    case STOP_EX:
        if (value || kernel_arg(3u) || kernel_arg(4u)) recomp_stop(2, "dsound:buffer-stop-ex-unbound");
        /* Zero time/flags have immediate Stop semantics. */
    case STOP:
        pump_one(buffer, now); recomp_dsound_buffer_stop(&buffer->model, now);
        sync_playing_slot((uint32_t)(buffer - buffers));
        reset_output(buffer); break;
    case STATUS:
        if (!span(value, 4u)) { result = RECOMP_DSOUND_POINTER_ERROR; break; }
        pump_one(buffer, now);
        write32(value, status_bits(buffer)); break;
    case POSITION: {
        uint32_t write = kernel_arg(3u);
        if ((!value && !write) || (value && !span(value, 4u)) || (write && !span(write, 4u))) {
            result = RECOMP_DSOUND_POINTER_ERROR; break;
        }
        pump_one(buffer, now);
        if (value) write32(value, source_cursor(buffer));
        if (write) write32(write, source_cursor(buffer));
        break;
    }
    case SEEK:
        if (value >= buffer->size || value % buffer->align) { result = RECOMP_DSOUND_INVALID_PARAM; break; }
        pump_one(buffer, now);
        result = recomp_dsound_buffer_set_position(&buffer->model, decoded_bytes(buffer, value), now);
        if (!result) reset_output(buffer); break;
    case LOOP: {
        uint32_t length = kernel_arg(3u);
        if (value >= buffer->size || !length || length > buffer->size - value ||
            value % buffer->align || length % buffer->align) { result = RECOMP_DSOUND_INVALID_PARAM; break; }
        pump_one(buffer, now);
        buffer->model.loop_start_bytes = decoded_bytes(buffer, value);
        buffer->model.loop_end_bytes = decoded_bytes(buffer, value + length);
        reset_output(buffer); break;
    }
    case FREQUENCY:
        if (!value) value = buffer->rate;
        if (value < 1000u || value > 200000u) { result = RECOMP_DSOUND_INVALID_PARAM; break; }
        pump_one(buffer, now); buffer->frequency = value;
        buffer->filled_until_ms = buffer->locked_until_ms = 0u; /* timed at the old rate */
        if (buffer->size) result = recomp_dsound_buffer_set_frequency(&buffer->model, pitch_hz(buffer), now); break;
    case VOLUME: case HEADROOM: {
        int32_t input = (int32_t)value;
        int64_t volume = operation == HEADROOM
            ? (int64_t)buffer->volume + buffer->headroom - value : (int64_t)input - buffer->headroom;
        /* Native arithmetic rejects overflow; retail has no headroom bound. */
        if ((operation == VOLUME && (input < -10000 || input > 0)) || volume < INT32_MIN || volume > 0) {
            result = RECOMP_DSOUND_INVALID_PARAM; break;
        }
        pump_one(buffer, now); buffer->volume = (int32_t)volume;
        if (!output_suppressed && buffer->is3d && buffer->model.playing && buffer->volume > -10000) last_3d_volume_db = buffer->volume;
        if (operation == HEADROOM) { buffer->headroom = value; write32(buffer->settings + 0x20u, value); }
        write32(buffer->settings + 0x1cu, (uint32_t)buffer->volume); break;
    }
    }
    kernel_return(arguments, result);
    recomp_dsound_output_unlock();
}

#define METHOD(name, op, count) static void name(void) { buffer_call(op, count); }
METHOD(release, RELEASE, 1u) METHOD(data, DATA, 3u) METHOD(lock_buffer, LOCK, 8u)
METHOD(unlock, UNLOCK, 5u) METHOD(play, PLAY, 4u) METHOD(stop, STOP, 1u)
METHOD(stop_ex, STOP_EX, 4u) METHOD(position, POSITION, 3u)
METHOD(seek, SEEK, 2u) METHOD(loop, LOOP, 3u) METHOD(frequency, FREQUENCY, 2u)
METHOD(volume, VOLUME, 2u) METHOD(headroom, HEADROOM, 2u)
METHOD(mix_bins, MIX_BINS, 2u) METHOD(mix_volumes, MIX_VOLUMES, 2u)
METHOD(position_3d, POSITION_3D, 5u) METHOD(velocity_3d, VELOCITY_3D, 5u)
METHOD(min_distance, MIN_DISTANCE, 3u) METHOD(max_distance, MAX_DISTANCE, 3u)
METHOD(distance_factor, DISTANCE_FACTOR, 3u) METHOD(rolloff, ROLLOFF, 3u)
/* Some stages ask for the status of all 40 voices once per object, tens of
   thousands of calls a frame. On the frame-locked clock only guest calls move
   the models, so a voice that is stopped or already at this millisecond needs
   neither the lock nor a pump; the pump thread plays out what heard[] holds. */
static void status(void)
{
    const uint32_t result = kernel_arg(2u);
    if (!frame_clock || !span(result, 4u)) {
        buffer_call(STATUS, 2u);
        return;
    }
    Buffer *buffer = buffer_at(kernel_arg(1u));
    const uint64_t now = now_ms(); /* each read moves the guest clock a tick */
    if (buffer->model.playing && now > buffer->model.last_ms) {
        recomp_dsound_output_lock();
        pump_one(buffer, now);
        recomp_dsound_output_unlock();
    }
    write32(result, status_bits(buffer));
    kernel_return(2u, RECOMP_DSOUND_OK);
}

static void private_release(void)
{
    recomp_dsound_output_lock();
    kernel_return(1u, release_buffer(buffer_at(kernel_arg(1u) + PUBLIC_OFFSET)));
    recomp_dsound_output_unlock();
}

RecompFunction recomp_dsound_buffer_lookup_manual(uint32_t address)
{
    if (address == 0u) return NULL;
    const RecompXdk5849Config *cfg = recomp_xdk5849_config();
    if (address == cfg->dsound.create_buffer) return create_buffer;
    if (address == cfg->dsound.buf_release) return release;
    if (address == cfg->dsound.buf_private_release) return private_release;
    if (address == cfg->dsound.buf_data) return data;
    if (address == cfg->dsound.buf_lock) return lock_buffer;
    if (address == cfg->dsound.buf_unlock) return unlock;
    if (address == cfg->dsound.buf_play) return play;
    if (address == cfg->dsound.buf_stop) return stop;
    if (address == cfg->dsound.buf_stop_ex) return stop_ex;
    if (address == cfg->dsound.buf_status) return status;
    if (address == cfg->dsound.buf_position) return position;
    if (address == cfg->dsound.buf_seek) return seek;
    if (address == cfg->dsound.buf_loop) return loop;
    if (address == cfg->dsound.buf_frequency) return frequency;
    if (address == cfg->dsound.buf_volume) return volume;
    if (address == cfg->dsound.buf_headroom) return headroom;
    if (address == cfg->dsound.buf_mix_volumes) return mix_volumes;
    if (address == cfg->dsound.buf_mix_bins) return mix_bins;
    if (address == cfg->dsound.buf_max_distance) return max_distance;
    if (address == cfg->dsound.buf_min_distance) return min_distance;
    if (address == cfg->dsound.buf_position_3d || address == cfg->dsound.buf_position_3d_alt) return position_3d;
    if (address == cfg->dsound.buf_velocity_3d || address == cfg->dsound.buf_velocity_3d_alt) return velocity_3d;
    if (address == cfg->dsound.buf_distance_factor) return distance_factor;
    if (address == cfg->dsound.buf_rolloff) return rolloff;
    return NULL;
}
