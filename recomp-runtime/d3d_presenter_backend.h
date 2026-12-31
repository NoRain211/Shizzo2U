#ifndef DOAXBV_RECOMP_D3D_PRESENTER_BACKEND_H
#define DOAXBV_RECOMP_D3D_PRESENTER_BACKEND_H

#include "d3d_presenter.h"
#include "d3d_presenter_capture.h"

#include <string>
#include <vector>

/* The Windows presenter worker (d3d_presenter_thread.cpp) or, on macOS and
   Linux, d3d_presenter_inline.cpp calls these. The backend is
   d3d_presenter_d3d11.cpp or, for Vulkan and on other hosts,
   d3d_presenter_sdl_gpu.cpp. */

RecompD3dPresenterError d3d_backend_create(
    const RecompD3dPresenterConfig *config, RecompD3dPresenter **presenter);
RecompD3dPresenterError d3d_backend_submit(
    RecompD3dPresenter *presenter, const RecompD3dPresenterCommand *command);
/* Counts native raster coverage without shading or target writes. Errors leave
   covered true; an open guest visibility query cannot include this probe. */
RecompD3dPresenterError d3d_backend_draw_coverage(
    RecompD3dPresenter *presenter, const RecompD3dPresenterDrawCommand *draw, bool *covered);
/* targets=false keeps render and depth targets and drops only cached textures. */
RecompD3dPresenterError d3d_backend_release_memory(
    RecompD3dPresenter *presenter, uint32_t base, uint32_t size, bool targets);
RecompD3dPresenterError d3d_backend_destroy(RecompD3dPresenter **presenter);
/* SDL_GPU only, for tests: waits for the boot precompile and returns the draw
   shaders it holds. */
unsigned d3d_backend_draw_shader_count(RecompD3dPresenter *presenter);
/* For tests: waits for the boot precompile to finish, where destroy would stop it. */
void d3d_backend_join_precompile(RecompD3dPresenter *presenter);
/* SDL_GPU only, for tests: whether the presenter may switch the window to scRGB. */
bool d3d_backend_hdr_allowed(const RecompD3dPresenter *presenter);
/* For tests: waits until the 2D art queued for xBRZ is drawn; the next draw of
   each piece then swaps its larger copy in. */
void d3d_backend_wait_upscales(RecompD3dPresenter *presenter);
/* For tests: the cached texture's upscale scale at data (0 if absent), and how
   many xBRZ jobs this presenter has submitted. */
uint32_t d3d_backend_texture_scale(const RecompD3dPresenter *presenter, uint32_t data);
uint64_t d3d_backend_upscale_jobs(const RecompD3dPresenter *presenter);
/* For tests: reads the motion vector (d3d_motion.h) the last frame wrote at
   host pixel x, y of the main target. False without one. */
bool d3d_backend_motion_probe(RecompD3dPresenter *presenter, uint32_t x, uint32_t y, float vector[2]);
/* Direct3D 11 backend only: whether DLAA replaces MSAA and SMAA now. */
bool d3d_backend_dlaa_active(const RecompD3dPresenter *presenter);
/* Compiles every boot shader this run may use into RECOMP_SHADER_CACHE, with no
   window and no GPU device: tools/build_game.py runs it after a build so the
   first launch finds them cached. Returns how many compiled. */
unsigned d3d_backend_precompile_boot_shaders(const RecompD3dPresenterConfig *config);
void d3d_backend_set_immediate_present(bool enabled);
/* True when the presenter must not pace PRESENT: the backend paces it itself
   (on a VRR display, or Direct3D 11 holding each frame 2 or 4 refreshes) or
   presents each frame at once, as immediate present asks. */
bool d3d_backend_paces_present(RecompD3dPresenter *presenter);
#ifndef RECOMP_PRESENTER_SDL_GPU
/* Direct3D 11 only, for tests: rebuilds the device and every GPU cache as a
   lost device does. False when no new device could be made. */
bool d3d_backend_recover_device(RecompD3dPresenter *presenter);
/* Direct3D 11 only, for tests: destroy also releases the device, which the game
   leaves to its exit. Some 60 kept in one process made an NVIDIA driver lose the next. */
void d3d_backend_set_release_device(bool enabled);
/* Direct3D 11 only, for tests: true when creation fell back to WARP. */
bool d3d_backend_uses_warp(RecompD3dPresenter *presenter);
/* Direct3D 11 only, for tests: true once RTGI traces, false when SSGI stands in. */
bool d3d_backend_uses_rtgi(const RecompD3dPresenter *presenter);
#endif
/* D3dInterpReplayHost::replay_draw: names the next DRAW submit as record index
   of the packet replayed as serial, so later passes of that packet reuse what
   its first resolved and the geometry it uploaded. packet_draw says the submit
   is the packet's own command, whose constants Direct3D 11 reuses too. */
void d3d_backend_replay_draw(
    RecompD3dPresenter *presenter, uint64_t serial, uint32_t index, bool packet_geometry, bool packet_draw);
/* For tests: process-wide totals over every presenter so far, as of its last
   performance line or its destruction: replayed draws that took an earlier
   pass's resolution, draws drawn from vertices an earlier pass uploaded, draws
   whose geometry did not fit SDL_GPU's packet geometry, draws that took the
   previous draw's resolution (SDL_GPU) and draws that took cached constants. */
void d3d_backend_replay_counts(uint64_t counts[5]);
/* For tests, SDL_GPU only: after the boot precompile, pipelines draws have used,
   and those built from an earlier run's records that no draw has taken yet. */
void d3d_backend_pipeline_counts(RecompD3dPresenter *presenter, unsigned &drawn, unsigned &waiting);
/* The replayed packet's memory is about to be reused: stops reading it, also
   when the packet ended early. */
void d3d_backend_finish_packet(RecompD3dPresenter *presenter);
/* Sends the frame's recorded GPU work before the presenter holds a PRESENT. */
void d3d_backend_flush(RecompD3dPresenter *presenter);
/* D3dInterpReplayHost::prepare_shadow_packet: marks an interpolated pass
   (!final_sub) so shadow and GI reuse 60 Hz state, then builds the shadow map
   from the packet before its pass draws (final_sub), or keeps the 60 Hz map. */
void d3d_backend_prepare_shadow_packet(RecompD3dPresenter *presenter, const D3dCapturePacket *packet, bool final_sub);
/* Ends a frame without a flip: sends its other work (offscreen draws, copies,
   visibility tests) and clears what a PRESENT clears for the next frame. */
void d3d_backend_discard_present(RecompD3dPresenter *presenter);
/* recomp_d3d_presenter_set_quality, from any thread. */
void d3d_backend_set_quality(float scale, uint32_t msaa, bool smaa, float sharpen, bool dlaa);
bool d3d_backend_quality_live();
bool d3d_backend_offer_dlaa(const char *folder);
/* recomp_d3d_presenter_set_display_mode, from any thread. */
void d3d_backend_set_display_mode(unsigned mode);
void d3d_backend_report_draw_textures();
/* Pumps pending host window events on the presenter thread. Windows' worker
   thread calls this outside runPacket so modal drag/resize loops never
   re-enter an active packet. */
RecompD3dPresenterError d3d_backend_pump(RecompD3dPresenter *presenter);
#ifdef _WIN32
/* Native HWND for the presenter worker's modal-loop timer, or nullptr if headless. */
void *d3d_backend_hwnd(RecompD3dPresenter *presenter);
#endif

enum D3dBackendVisibilityPoll {
    D3D_BACKEND_VISIBILITY_IDLE,
    D3D_BACKEND_VISIBILITY_PENDING,
    D3D_BACKEND_VISIBILITY_READY,
    D3D_BACKEND_VISIBILITY_FAILED,
};
/* Resolves the oldest ended visibility query without waiting; READY fills
   its index and count. Queries resolve in submission order. */
D3dBackendVisibilityPoll d3d_backend_poll_visibility(
    RecompD3dPresenter *presenter, uint32_t *index, uint32_t *pixels);
/* Inline backends only: true when the next swapchain acquire would not wait
   for the GPU to finish an earlier frame. Not a pure query: its only caller
   is Swap's wait, just before that frame's PRESENT, and with VRR the SDL_GPU
   backend queues the frame's draws here so they render during the wait. */
bool d3d_backend_present_ready(RecompD3dPresenter *presenter);

/* SDL_GPU backend only: SMAA's three passes' HLSL and its defines for a frame
   of this size, so the presenter and the DXIL test compile the same source. */
void d3d_backend_smaa_source(uint32_t width, uint32_t height, std::string &source,
    std::vector<std::string> &defines);

#endif
