// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef DOA2U_RECOMP_D3D_RTGI_H
#define DOA2U_RECOMP_D3D_RTGI_H

/* Optional hardware ray-traced diffuse GI for the D3D11 presenter. A D3D12
   device with DXR 1.1 runs beside the D3D11 device on the same adapter; the
   D3D11 path stays complete when this is off or unavailable. Every call runs
   on the render worker thread that owns the D3D11 immediate context. */

#include "d3d_presenter.h"

#include <d3d11.h>

struct D3dRtgi;

/* True when device's hardware adapter supports D3D12, DXR 1.1, Shader Model 6.5
   and cross-API shared fences (software renderers return false). */
bool d3d_rtgi_supported(ID3D11Device *device);

/* Returns null, after logging why, when D3D12, DXR 1.1 or cross-API sharing is
   unavailable. width x height is the presenter's main render target, which
   draw viewports measure as guest_width x guest_height. timing records CPU
   times and GPU timestamps for d3d_rtgi_take_stats. */
D3dRtgi *d3d_rtgi_create(ID3D11Device *device, uint32_t width, uint32_t height,
    uint32_t guest_width, uint32_t guest_height, bool timing = false);
void d3d_rtgi_destroy(D3dRtgi *rtgi);

/* Totals since the previous call, for the RECOMP_PERF_COUNTER line; all zero
   without timing. GPU times cover only passes whose timestamps had resolved.
   sync is D3D11 GPU time spent waiting for D3D12 between reduction and composite. */
struct D3dRtgiStats {
    uint32_t traced = 0, refitted = 0, reused = 0;
    uint64_t triangles = 0;
    double collectMs = 0, waitMs = 0;  // the render thread's; helperMs is the scene thread's
    double helperMs = 0;
    double buildMs = 0, traceMs = 0, temporalMs = 0, spatialMs = 0, compositeMs = 0, syncMs = 0;
};
D3dRtgiStats d3d_rtgi_take_stats(D3dRtgi *rtgi);

/* Adds one draw to this frame's scene. Keeps only main-target, depth-writing,
   transformed triangle draws. A helper thread builds the scene from them. stable:
   the vertices and indices last until the next finish, apply or discard; otherwise they are copied.
   Returns true when the draw joined the scene. */
/* texture: the stage-0 view the D3D11 path sampled for this draw, or null when it
   had none or the view holds render-target/backbuffer content. alphaMask: the
   separate alpha-mask view when draw.has_alpha_mask, else null. RTGI keeps its own
   references to views it still needs; callers keep ownership of theirs. With
   null views, or alpha testing off, the draw's triangles are opaque. */
/* colorMaterial opts into static single-texture modulation only after the caller
   has ruled out original pixel shaders/unsupported combiners; the presenter passes
   true for draws without vertex programs or special texture stages. RGB capture
   still excludes reflection, masks and RTs. reuse: relight this frame with the last
   traced GI when the camera allows it, as display passes between 60 Hz ticks do. */
bool d3d_rtgi_add_draw(D3dRtgi *rtgi, const RecompD3dPresenterDrawCommand &draw,
    ID3D11ShaderResourceView *texture, ID3D11ShaderResourceView *alphaMask,
    bool colorMaterial = false, bool reuse = false, bool stable = false);

/* Waits until the scene has taken in every added draw, so a stable one's memory can go. */
void d3d_rtgi_finish(D3dRtgi *rtgi);

/* Drops the draws recorded since the last d3d_rtgi_apply without tracing them,
   for a scene that restarts or ends with no apply. GI history is kept unless
   forget: after a frame without a scene, the next one can be another place. */
void d3d_rtgi_discard(D3dRtgi *rtgi, bool forget = false);

/* True once an error stopped tracing; only a new D3dRtgi traces again. */
bool d3d_rtgi_failed(const D3dRtgi *rtgi);

/* True when the open capture will reproject the last traced GI rather than trace a new
   frame, so callers can skip resolving the full-resolution MSAA color target. */
bool d3d_rtgi_is_reusing(const D3dRtgi *rtgi);

/* Traces the recorded scene and relights target in place, per sample:
   target *= 1 + strength * gi, where gi is the signed change from open sky:
   nearby occluders darken and lit surfaces bounce light. Sky pixels (depth 1)
   and target alpha stay unchanged. The caller runs this before drawing the
   frame's screen-space UI so the UI is not lit.
   target: the main render target (B8G8R8A8_UNORM, width x height, may be
   multisampled).
   color: a resolved copy of target, B8G8R8A8_UNORM, width x height; null while
   d3d_rtgi_is_reusing(), as a reused frame does not read it.
   depth: the main depth buffer viewed as R24_UNORM_X8_TYPELESS, a
   Texture2DMS when depth_samples > 1.
   Returns false, for the caller to light the scene another way, when nothing
   was recorded or tracing has failed.
   Clears the recorded draws and leaves the context state cleared. */
bool d3d_rtgi_apply(D3dRtgi *rtgi, ID3D11DeviceContext *context,
    ID3D11RenderTargetView *target,
    ID3D11ShaderResourceView *color, ID3D11ShaderResourceView *depth,
    uint32_t depth_samples);

#endif
