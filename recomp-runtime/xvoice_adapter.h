/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_XVOICE_ADAPTER_H
#define DOA2U_RECOMP_XVOICE_ADAPTER_H

#include "runtime.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Native XDK 5849 XVoice Media Object adapter: exposes the virtual Xbox
   Communicator mic/headphone XMOs backed by SDL3 host microphone capture. */
RecompFunction recomp_xvoice_lookup_manual(uint32_t guest_address);
/* DOA2U-only Online Settings VOICE OUTPUT OFF menu hooks (xvoice_menu_doa2u.c). */
RecompFunction recomp_xvoice_doa2u_menu_lookup(uint32_t guest_address);
/* True when the player hears and sends no voice: PC SETTINGS' Voice Chat is
   Off (launcher.json), or the profile's VOICE OUTPUT is OFF (ups.dat). The
   communicator stays attached for VOICE OUTPUT OFF, so Online Settings
   stays usable. */
bool recomp_voice_output_off(void);
/* Submits native XHV voice PCM to an audio output slot, scaled by Voice Chat
   Volume (recomp_live_voice_gain); drops the packet at 0%. */
void recomp_xvoice_submit_pcm(uint32_t slot, const uint8_t *pcm, uint32_t bytes,
    uint32_t rate, uint32_t channels, uint32_t bits, int32_t volume_db);
void recomp_xvoice_pump(uint64_t now_ms);
void recomp_xvoice_poll_mute_key(bool key_down, bool text_wanted);
void recomp_xvoice_reset(void);

#ifdef __cplusplus
}
#endif

#endif
