/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_DSOUND_BUFFER_ADAPTER_H
#define DOA2U_RECOMP_DSOUND_BUFFER_ADAPTER_H

#include "dsound_hrtf.h"
#include "runtime.h"

#ifdef __cplusplus
extern "C" {
#endif
RecompFunction recomp_dsound_buffer_lookup_manual(uint32_t address);
void recomp_dsound_buffers_pump(void);
void recomp_dsound_buffers_refresh_routing(void);
void recomp_dsound_buffers_refresh_3d(void);
void recomp_dsound_buffers_flush_dirty_3d(void);
/* Serializes host output calls with the buffer output pump thread. */
void recomp_dsound_output_lock(void);
void recomp_dsound_output_unlock(void);
/* Reset buffers before releasing/resetting their device owner. */
void recomp_dsound_buffers_reset(void);
/* Shared private AddRef dispatch: root, not the public root+0x1C handle. */
int recomp_dsound_buffer_addref_root(uint32_t root, uint32_t *references);
size_t recomp_dsound_buffer_state_size(void);
void recomp_dsound_buffer_state_save(void *state);
void recomp_dsound_buffer_state_restore(const void *state);
bool recomp_dsound_buffer_state_equal(const void *left, const void *right, size_t size);
/* Hidden run-ahead frames advance the buffers without output. */
void recomp_dsound_buffer_set_output_suppressed(bool suppressed);
/* Muted voices keep playing at zero volume (the Jukebox over the game). */
void recomp_dsound_buffer_set_output_muted(bool muted);
/* Mute a single guest IDirectSoundBuffer8 handle's host output (e.g. the
   active ADX music stream while the Jukebox plays a Versus rotation track
   over it), leaving SFX and voices untouched. Pass 0 to unmute. Purely
   host-side: never saved in rollback state. */
void recomp_dsound_buffer_set_music_mute(uint32_t handle);
/* True while the muted music buffer handle is playing; writes its current
   volume (hundredths of dB) to *volume_out when non-NULL. */
bool recomp_dsound_buffer_music_mute_status(int32_t *volume_out);
/* A session that must match another runner or a replay reads play cursors on
   the frame-locked guest clock; host output then keeps its own place on the
   real clock, and the pump thread moves only that. */
void recomp_dsound_buffer_set_frame_clock(bool locked);
/* Live mix context from audible 3D game voices for host-injected hit voices:
   in-game volume (1/100 dB), stage reverb wet send (0..1), and mute state.
   Volume-muted (-10000) and rollback-suppressed voices do not update it. */
void recomp_dsound_buffer_mix_hint(int32_t *volume_db, float *wet_send, bool *muted);
/* Live 3D HRTF + routing snapshot from the most recent audible 3D game voice,
   so host-injected hit voices share DOA2U's exact 3D HRTF and spatial mix.
   Retained across buffer stops until replaced by a later audible 3D voice or
   cleared by recomp_dsound_buffers_reset; volume-muted (-10000) and
   rollback-suppressed voices do not update it. */
typedef struct RecompDsoundSpatialHint {
    RecompHrtfFilter hrtf;
    float dry[18];
    float wet[6];
    uint32_t speakers;
    bool valid;
} RecompDsoundSpatialHint;
void recomp_dsound_buffer_spatial_hint(RecompDsoundSpatialHint *out);
void recomp_dsound_buffer_hit_voice_hints(int32_t *volume_db, float *wet_send, bool *muted,
    RecompDsoundSpatialHint *spatial);
#ifdef __cplusplus
}
#endif
#endif
