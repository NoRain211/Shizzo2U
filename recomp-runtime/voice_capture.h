/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_VOICE_CAPTURE_H
#define DOA2U_RECOMP_VOICE_CAPTURE_H

/* Host microphone capture for Xbox Live voice chat (SDL3 recording stream). */
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint32_t (*RecompVoiceCaptureSource)(uint8_t *out, uint32_t bytes);

/* PC SETTINGS' Voice Chat (RECOMP_PC_VOICE_CHAT): Muted keeps voice chat on
   with the microphone muted until F7 (the recording device stays closed, so
   Bluetooth headsets keep their stereo profile), On starts it unmuted, Off turns voice
   chat off. RECOMP_VOICE=0 forces Off and RECOMP_VOICE=1 forces On. Until a
   choice is set the microphone is muted. */
enum { RECOMP_VOICE_CHAT_MUTED, RECOMP_VOICE_CHAT_ON, RECOMP_VOICE_CHAT_OFF };
void recomp_voice_capture_set_chat(unsigned choice);
/* False when Voice Chat is Off: no communicator and no microphone. */
bool recomp_voice_capture_enabled(void);
/* Opens the host recording device converting into the requested PCM format
   (typically 16000 Hz, 1 channel, 16-bit signed PCM). While muted it only
   records the format and opens on unmute. Returns false when no device is
   available; read() then outputs silence cleanly. */
bool recomp_voice_capture_open(uint32_t sample_rate, uint32_t channels, uint32_t bits_per_sample);
void recomp_voice_capture_close(void);
/* Non-blocking read of up to `bytes` bytes of PCM; zero-fills any shortfall or
   when muted / unavailable. Returns the number of captured bytes copied (or
   the custom test source's count when hooked). */
uint32_t recomp_voice_capture_read(uint8_t *out, uint32_t bytes);
/* Discards buffered capture audio while no mic packets are pending. */
void recomp_voice_capture_trim(void);
/* The host's Opus voice (live_voice.c) captures 48 kHz mono 16-bit PCM on a
   second stream from the same device, beside the guest's XVoice mic. Read
   copies exactly `samples` samples when that many are buffered and returns
   samples, else 0 (also while muted or closed). */
enum { RECOMP_VOICE_CAPTURE_HOST_RATE = 48000 };
bool recomp_voice_capture_host_open(void);
void recomp_voice_capture_host_close(void);
uint32_t recomp_voice_capture_host_read(int16_t *out, uint32_t samples);
/* Mutes both streams (F7): muting closes the recording device and unmuting
   reopens it, staying muted if it cannot open. */
void recomp_voice_capture_set_muted(bool muted);
/* PC SETTINGS' Microphone: the device for both streams by name (exact, else a
   substring, ignoring case); "" or no match uses the default recording device.
   RECOMP_VOICE_MIC outranks it. An open microphone moves to it at once. */
void recomp_voice_capture_set_device(const char *name);
/* Calls each with the name of every recording device; opens none of them. */
void recomp_voice_capture_devices(void (*each)(const char *name, void *context), void *context);
/* True while a stream holds the recording device. */
bool recomp_voice_capture_device_open(void);
bool recomp_voice_capture_muted(void);
/* Test hook: replaces the SDL3 capture stream with a synthetic PCM source. */
void recomp_voice_capture_set_source(RecompVoiceCaptureSource source);

#ifdef __cplusplus
}
#endif

#endif
