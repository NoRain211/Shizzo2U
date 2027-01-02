/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "xvoice_adapter.h"

#include "audio_output.h"
#include "dsound_buffer_adapter.h"
#include "input_adapter.h"
#include "kernel_abi.h"
#include "live_session.h"
#include "live_voice.h"
#include "voice_capture.h"
#include "xdk5849_config.h"
#include "xmo_queue.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

enum {
    XVOICE_OBJECT_BYTES = 0x1cu,
    XVOICE_MAX_OBJECTS = 8u,
    XVOICE_HEADPHONE_SLOT_BASE =
        RECOMP_AUDIO_OUTPUT_VOICE_SLOT_BASE + RECOMP_AUDIO_OUTPUT_VOICE_STREAM_SLOTS,
    XVOICE_DEFAULT_PACKET_BYTES = 0x280u, /* 20 ms at 16 kHz mono 16-bit */

    XMO_STATUS_ACCEPT_INPUT = 1u,
    XMO_STATUS_ACCEPT_OUTPUT = 2u,
    XVOICE_E_NOT_CONNECTED = 0x8007048fu,
    VOICE_OUTPUT_OFF = 2u,
};

typedef struct XvoiceObject {
    bool active;
    bool is_mic;
    uint32_t port;
    uint32_t guest_addr;
    uint32_t ref_count;
    RecompXmoQueue queue;
} XvoiceObject;

enum { MIC_RETRY_INTERVAL_MS = 1000u };

static XvoiceObject objects[XVOICE_MAX_OBJECTS];
static unsigned active_mics;
static bool mic_capture_open;
static bool mic_capture_requested;
static bool mic_retry_pending;
static uint64_t mic_retry_at_ms;
static uint64_t last_pump_ms;
static bool mute_key_was_down;

bool recomp_voice_output_off(void)
{
    const uint32_t profile = recomp_xdk5849_config()->xvoice.voice_output_profile;
    return !recomp_voice_capture_enabled() ||
        (profile != 0u && *recomp_memory(profile, 1u) == VOICE_OUTPUT_OFF);
}

void recomp_xvoice_submit_pcm(uint32_t slot, const uint8_t *pcm, uint32_t bytes,
    uint32_t rate, uint32_t channels, uint32_t bits, int32_t volume_db)
{
    const float gain = recomp_live_voice_gain();
    if (gain <= 0.0f || bytes == 0u) return;
    if (gain == 1.0f || (bits != 16u && bits != 8u)) {
        recomp_dsound_output_lock();
        recomp_audio_output_submit(slot, pcm, bytes, rate, channels, bits, volume_db);
        recomp_dsound_output_unlock();
        return;
    }
    uint8_t scaled[1024];
    const uint32_t frame_bytes = (bits == 16u ? 2u : 1u) * (channels > 0u ? channels : 1u);
    const uint32_t chunk_max = ((uint32_t)sizeof scaled / frame_bytes) * frame_bytes;
    if (chunk_max == 0u) return;
    recomp_dsound_output_lock();
    for (uint32_t offset = 0u; offset < bytes; ) {
        uint32_t chunk = bytes - offset;
        if (chunk > chunk_max) chunk = chunk_max;
        if (bits == 16u) {
            const uint32_t count = chunk / 2u;
            for (uint32_t i = 0u; i < count; ++i) {
                int16_t sample;
                memcpy(&sample, pcm + offset + i * 2u, sizeof sample);
                const float value = (float)sample * gain;
                const int16_t out = (int16_t)(value > 32767.0f ? 32767 : value < -32768.0f ? -32768 : (int)value);
                memcpy(scaled + i * 2u, &out, sizeof out);
            }
            chunk = count * 2u;
        } else {
            for (uint32_t i = 0u; i < chunk; ++i) {
                const float value = ((float)pcm[offset + i] - 128.0f) * gain + 128.0f;
                scaled[i] = (uint8_t)(value > 255.0f ? 255 : value < 0.0f ? 0 : (int)value);
            }
        }
        if (chunk == 0u) break;
        recomp_audio_output_submit(slot, scaled, chunk, rate, channels, bits, volume_db);
        offset += chunk;
    }
    recomp_dsound_output_unlock();
}

/* The microphone stays open while a mic XMO exists and voice is on. */
static void sync_mic_capture(void)
{
    const bool want = active_mics > 0u && !recomp_voice_output_off();
    if (!want) {
        if (!mic_capture_requested && !mic_capture_open) return;
        mic_capture_requested = false;
        mic_capture_open = false;
        mic_retry_pending = false;
        mic_retry_at_ms = 0u;
        recomp_voice_capture_close();
        return;
    }
    if (mic_capture_open) return;
    if (mic_retry_pending && last_pump_ms < mic_retry_at_ms) return;
    for (unsigned i = 0u; i < XVOICE_MAX_OBJECTS; ++i) {
        const XvoiceObject *obj = &objects[i];
        if (!obj->active || !obj->is_mic) continue;
        mic_capture_requested = true;
        mic_capture_open = recomp_voice_capture_open(
            obj->queue.sample_rate, obj->queue.channels, obj->queue.bits_per_sample);
        if (mic_capture_open) {
            mic_retry_pending = false;
            mic_retry_at_ms = 0u;
        } else {
            mic_retry_pending = true;
            mic_retry_at_ms = last_pump_ms + MIC_RETRY_INTERVAL_MS;
        }
        return;
    }
}

static XvoiceObject *find_object(uint32_t guest_addr)
{
    if (guest_addr == 0u) return NULL;
    for (unsigned i = 0u; i < XVOICE_MAX_OBJECTS; ++i) {
        if (objects[i].active && objects[i].guest_addr == guest_addr) return &objects[i];
    }
    return NULL;
}

static uint32_t headphone_slot(const XvoiceObject *obj)
{
    return (uint32_t)XVOICE_HEADPHONE_SLOT_BASE + (obj->port & 3u);
}

static void release_object(XvoiceObject *obj)
{
    const uint32_t guest = obj->guest_addr;
    const bool was_mic = obj->is_mic;
    const uint32_t slot = headphone_slot(obj);
    /* Clear slot before freeing so callbacks cannot re-enter a dying XMO. */
    memset(obj, 0, sizeof *obj);
    if (guest != 0u) {
        recomp_guest_memset(guest, 0, XVOICE_OBJECT_BYTES);
        recomp_kernel_free_pool(guest);
    }
    if (was_mic && active_mics > 0u) {
        --active_mics;
        sync_mic_capture();
    } else if (!was_mic) {
        recomp_dsound_output_lock();
        recomp_audio_output_reset_voice(slot);
        recomp_dsound_output_unlock();
    }
}

static uint32_t create_xmo(uint32_t type, uint32_t port, uint32_t max_packets, uint32_t format_addr,
    uint32_t callback_addr, uint32_t callback_context, uint32_t out_addr)
{
    if (out_addr == 0u) return RECOMP_XMO_E_INVALIDARG;
    *recomp_memory_u32(out_addr) = 0u;
    if (!recomp_voice_capture_enabled()) return XVOICE_E_NOT_CONNECTED;
    const RecompXdk5849Config *cfg = recomp_xdk5849_config();
    const bool is_mic = type != 0u && (type == cfg->xvoice.type_mic || type == cfg->xvoice.type_hifi_mic);
    const bool is_hp = type != 0u && type == cfg->xvoice.type_headphone;
    if (!is_mic && !is_hp) return RECOMP_XMO_E_INVALIDARG;
    if (port >= 4u || (recomp_input_adapter_voice_mask() & (1u << port)) == 0u) return XVOICE_E_NOT_CONNECTED;

    XvoiceObject *slot = NULL;
    for (unsigned i = 0u; i < XVOICE_MAX_OBJECTS; ++i) {
        if (!objects[i].active) {
            slot = &objects[i];
            break;
        }
    }
    if (slot == NULL) return RECOMP_XMO_E_OUTOFMEMORY;

    uint32_t rate = 16000u, channels = 1u, bits = 16u;
    recomp_xmo_parse_waveformat(format_addr, &rate, &channels, &bits);

    const uint32_t guest = recomp_kernel_allocate_pool(XVOICE_OBJECT_BYTES);
    if (guest == 0u) return RECOMP_XMO_E_OUTOFMEMORY;
    recomp_guest_memset(guest, 0, XVOICE_OBJECT_BYTES);
    *recomp_memory_u32(guest + 0x00u) = cfg->xvoice.vtable;
    *recomp_memory_u32(guest + 0x0cu) = 1u;
    *recomp_memory_u32(guest + 0x10u) = callback_addr;
    *recomp_memory_u32(guest + 0x14u) = callback_context;

    memset(slot, 0, sizeof *slot);
    slot->active = true;
    slot->is_mic = is_mic;
    slot->port = port;
    slot->guest_addr = guest;
    slot->ref_count = 1u;
    recomp_xmo_init(&slot->queue, max_packets, rate, channels, bits, callback_addr, callback_context);

    if (is_mic) {
        ++active_mics;
        sync_mic_capture();
    }
    *recomp_memory_u32(out_addr) = guest;
    return RECOMP_XMO_S_OK;
}

static void xvoice_create(void)
{
    kernel_return(5u, create_xmo(kernel_arg(1u), kernel_arg(2u), kernel_arg(3u),
        kernel_arg(4u), 0u, 0u, kernel_arg(5u)));
}

static void xvoice_create_ex(void)
{
    kernel_return(7u, create_xmo(kernel_arg(1u), kernel_arg(2u), kernel_arg(3u),
        kernel_arg(4u), kernel_arg(5u), kernel_arg(6u), kernel_arg(7u)));
}

static void xvoice_addref(void)
{
    XvoiceObject *obj = find_object(kernel_arg(1u));
    const uint32_t count = obj != NULL ? ++obj->ref_count : 0u;
    if (obj != NULL) *recomp_memory_u32(obj->guest_addr + 0x0cu) = count;
    kernel_return(1u, count);
}

static void xvoice_release(void)
{
    XvoiceObject *obj = find_object(kernel_arg(1u));
    if (obj == NULL) {
        kernel_return(1u, 0u);
        return;
    }
    const uint32_t count = obj->ref_count > 0u ? --obj->ref_count : 0u;
    if (count == 0u) release_object(obj);
    else *recomp_memory_u32(obj->guest_addr + 0x0cu) = count;
    kernel_return(1u, count);
}

static void xvoice_getinfo(void)
{
    XvoiceObject *obj = find_object(kernel_arg(1u));
    const uint32_t info_addr = kernel_arg(2u);
    if (obj == NULL || info_addr == 0u) {
        kernel_return(2u, RECOMP_XMO_E_INVALIDARG);
        return;
    }
    /* XMEDIAINFO: dwFlags, dwInputSize, dwOutputSize, dwMaxLookahead. */
    *recomp_memory_u32(info_addr + 0x00u) = 0x03u;
    *recomp_memory_u32(info_addr + 0x04u) = obj->is_mic ? 0u : XVOICE_DEFAULT_PACKET_BYTES;
    *recomp_memory_u32(info_addr + 0x08u) = obj->is_mic ? XVOICE_DEFAULT_PACKET_BYTES : 0u;
    *recomp_memory_u32(info_addr + 0x0cu) = XVOICE_DEFAULT_PACKET_BYTES;
    kernel_return(2u, RECOMP_XMO_S_OK);
}

static void xvoice_getstatus(void)
{
    XvoiceObject *obj = find_object(kernel_arg(1u));
    const uint32_t status_addr = kernel_arg(2u);
    if (obj == NULL || status_addr == 0u) {
        kernel_return(2u, RECOMP_XMO_E_INVALIDARG);
        return;
    }
    uint32_t flags = 0u;
    if (obj->queue.count < obj->queue.max_packets)
        flags = obj->is_mic ? XMO_STATUS_ACCEPT_OUTPUT : XMO_STATUS_ACCEPT_INPUT;
    *recomp_memory_u32(status_addr) = flags;
    kernel_return(2u, RECOMP_XMO_S_OK);
}

static void xvoice_process(void)
{
    XvoiceObject *obj = find_object(kernel_arg(1u));
    const uint32_t pkt_addr = obj != NULL ? (obj->is_mic ? kernel_arg(3u) : kernel_arg(2u)) : 0u;
    if (obj == NULL) {
        kernel_return(3u, RECOMP_XMO_E_INVALIDARG);
        return;
    }
    RecompXmoPacket pkt;
    const uint32_t hr = recomp_xmo_enqueue(&obj->queue, pkt_addr, &pkt);
    /* The voice settings preview plays the host's Opus copy instead (live_voice.c). */
    if (hr == RECOMP_XMO_S_OK && !obj->is_mic && !recomp_live_rollback_hidden() &&
        !recomp_live_voice_preview_active() && !recomp_voice_output_off()) {
        const uint8_t *pcm = recomp_memory(pkt.buffer_addr, pkt.max_size);
        recomp_xvoice_submit_pcm(headphone_slot(obj), pcm, pkt.max_size,
            obj->queue.sample_rate, obj->queue.channels, obj->queue.bits_per_sample, 0);
    }
    kernel_return(3u, hr);
}

static void xvoice_discontinuity(void)
{
    kernel_return(1u, find_object(kernel_arg(1u)) != NULL ? RECOMP_XMO_S_OK : RECOMP_XMO_E_INVALIDARG);
}

static void xvoice_flush(void)
{
    XvoiceObject *obj = find_object(kernel_arg(1u));
    if (obj == NULL) {
        kernel_return(1u, RECOMP_XMO_E_INVALIDARG);
        return;
    }
    if (!obj->is_mic && !recomp_live_rollback_hidden()) {
        recomp_dsound_output_lock();
        recomp_audio_output_reset_voice(headphone_slot(obj));
        recomp_dsound_output_unlock();
    }
    recomp_xmo_flush(&obj->queue, true);
    kernel_return(1u, RECOMP_XMO_S_OK);
}

static void fill_mic_packet(const RecompXmoPacket *pkt, void *user)
{
    const XvoiceObject *obj = (const XvoiceObject *)user;
    if (!obj->is_mic) return;
    uint8_t *dst = recomp_memory(pkt->buffer_addr, pkt->max_size);
    if (recomp_voice_output_off()) memset(dst, 0, pkt->max_size);
    else (void)recomp_voice_capture_read(dst, pkt->max_size);
}

void recomp_xvoice_pump(uint64_t now_ms)
{
    last_pump_ms = now_ms;
    sync_mic_capture(); /* Voice Output or Voice Chat may have changed */
    bool mic_pending = false;
    for (unsigned i = 0u; i < XVOICE_MAX_OBJECTS; ++i) {
        XvoiceObject *obj = &objects[i];
        if (!obj->active) continue;
        if (obj->is_mic && obj->queue.count > 0u) mic_pending = true;
        recomp_xmo_pump(&obj->queue, now_ms, &obj->active, fill_mic_packet, obj);
    }
    if (!recomp_live_rollback_hidden() && active_mics > 0u && !mic_pending) recomp_voice_capture_trim();
}

void recomp_xvoice_poll_mute_key(bool key_down, bool text_wanted)
{
    if (key_down && !mute_key_was_down && !text_wanted) {
        const bool muted = !recomp_voice_capture_muted();
        recomp_voice_capture_set_muted(muted);
        fprintf(stderr, "recomp voice: microphone %s\n", muted ? "muted" : "unmuted");
    }
    mute_key_was_down = key_down;
}

void recomp_xvoice_reset(void)
{
    for (unsigned i = 0u; i < XVOICE_MAX_OBJECTS; ++i) {
        if (objects[i].active) release_object(&objects[i]);
    }
    active_mics = 0u;
    mic_capture_open = false;
    mic_capture_requested = false;
    mic_retry_pending = false;
    mic_retry_at_ms = 0u;
    last_pump_ms = 0u;
    mute_key_was_down = false;
    recomp_voice_capture_close();
}

RecompFunction recomp_xvoice_lookup_manual(uint32_t guest_address)
{
    if (guest_address == 0u) return NULL;
    const RecompXdk5849Config *cfg = recomp_xdk5849_config();
    if (guest_address == cfg->xvoice.create) return xvoice_create;
    if (guest_address == cfg->xvoice.create_ex) return xvoice_create_ex;
    if (guest_address == cfg->xvoice.addref) return xvoice_addref;
    if (guest_address == cfg->xvoice.release) return xvoice_release;
    if (guest_address == cfg->xvoice.getinfo) return xvoice_getinfo;
    if (guest_address == cfg->xvoice.getstatus) return xvoice_getstatus;
    if (guest_address == cfg->xvoice.process) return xvoice_process;
    if (guest_address == cfg->xvoice.discontinuity) return xvoice_discontinuity;
    if (guest_address == cfg->xvoice.flush) return xvoice_flush;
    return NULL;
}
