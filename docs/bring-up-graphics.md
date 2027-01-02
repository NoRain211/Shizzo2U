# Graphics API contract

Part of [DOA2 Ultimate bring-up](bring-up.md).

`RECOMP_D3D_WIDESCREEN=1` supplies XC_VIDEO 0x004f0000 (widescreen, no
letterbox) instead of the standard 0x004e0000. The selected image's
XGetVideoFlags (0x2bb87e) returns bit 0 from this setting; game initialization
(0x282570) retains it and requests presentation flag 0x10. The device model
accepts that flag at creation and Reset. The game's existing camera and UI
branches select their 16:9 behavior, and the presenter sizes the window to
match. No game matrices or guest code are patched for 16:9.

A `W:H` value keeps the widescreen bit and renders that shape (16:10, 32:9,
or an ultrawide such as 64:27). Every widescreen view builds its projection with
0x34280 (cdecl matrix, fov, aspect, near, far, offset, scale), passing aspect
1 / (9/16) from the pooled constant 0x3c2cec; `camera_build_look_at_matrix`
(0x39710) and `stage_fighter_proximity_trigger` (0x192010)
read the same constant as unrelated thresholds, so it stays. The manual
lookup wraps 0x34280 and replaces exactly that aspect with the shape, which
keeps the vertical field of view and widens or narrows the view.
Culling has its own view cone: `camera_setup_view_cone` (0x34E10) stores the
tan, sin and cos of the horizontal half angle at 0x879BF4, 0x877C6C and
0x87D228 from the same 9/16, and `camera_query_view_cone` (0x36490) returns
it for a camera slot. At 16:9 a wider shape culled objects outside the
middle 16:9, so they popped in at the sides. The manual lookup puts the
shape's height over width in 0x3c2cec for those two calls only and restores
it; neither reaches the threshold readers. Mirror cameras build their
projection and cone from `g_back_buffer_width_over_height` (0x877EA0, 720/480)
instead. Koku An's polished floor renders the mirrored stage into a 256x256
target (`floor_mirror_setup_camera` 0x279D60 or `_at` 0x27A070, then
`floor_mirror_begin_render` 0x27A430) and projects it onto the floor with the
same matrix. With 1.5 the mirror covered the middle 42% of a 32:9 view, and
the floor smeared its clamped edge texels over the rest, flickering as the
camera moved (issue #139). Every reader of 0x877EA0, including the water
mirror (0x26C2E0) and a plane mirror (0x280460), gets the shape for its call
only, 16:9 included: at the game's 1.5 its outer 8% showed the same smear.
The D3D8
adapter scales on-screen pretransformed draws narrower than the target, the
game's 16:9 HUD and menus, about the viewport center into the screen's
largest 16:9 area, scissor included; quads as wide as the target (fades,
backdrops) and height-spanning screen effects drawn from the game's own render
targets (`widescreen.h`) keep filling it. A 3D draw into a viewport narrower than the
target, such as the character select portrait in its panel, moves toward
the center with that panel and keeps its size, since its projection already
has the screen's shape; its scissor fits the same way, and program draws
shift their viewport offset in c59. The projections live in guest RAM,
outside the ranges a Live fight's desync check hashes, so each player keeps
their own shape. Only a thrown accessory's view test uses the 4:3 cone online
([desync checks](rollback-netcode.md#desync-checks)).

Both presenters include the pinned upstream SMAA shader and lookup tables.
`RECOMP_D3D_MSAA=1/2/4/8/16/32` selects main-target samples, with GPU capability
fallback; `RECOMP_D3D_SMAA=1` applies SMAA 1x Ultra to the resolved image
before gamma. Both can run together. SDL_GPU's main depth is D32F with stencil;
`RECOMP_D3D_DEPTH_FORMAT=d24s8` prefers D24S8, the guest's and Direct3D 11's
format. Each falls back to the other where unsupported. `RECOMP_D3D_SHARPEN=0.3`, `0.6` or `1`
adds AMD FidelityFX CAS sharpening after anti-aliasing; unset or 0 leaves it
off. `RECOMP_D3D_AO=1` (or the launcher's **Ambient Occlusion: On**) darkens
creases and contact areas with screen-space ambient occlusion, off by default.
It runs once per frame after depth-written 3D draws, at the first other draw
into the main target: a pretransformed 2D layer, or a 3D draw without depth
writes such as a blended effect. With no such draw it runs when the main color
is copied or at PRESENT. A lit draw (the game's directional light, as on the
fighters) does not start the scene, so a frame of only lit 3D, such as the
character select portrait, gets no occlusion. The HUD, menus, fonts, movies, the game's own
full-screen effects and blended 3D effects drawn afterwards keep their pixels;
depth-written 3D drawn after that point is not occluded. It reconstructs view space from the main depth buffer and
the projection the adapter attached to the scene's draws (`d3d_ao.h`), at half
resolution up to 1440p and quarter resolution above 1500p (720×540 at 4K), with discontinuity-aware normals, attenuation by the scene's
table fog (so heavy fog like Miyama's winter snowstorm is not darkened into grey
halos), and a depth-aware blur. Direct3D 11 reads sample 0 of its
multisampled depth; at feature level 10.0 it cannot, and AO stays off with MSAA. SDL_GPU can neither sample nor resolve a multisampled
depth. With MSAA and AO but no motion vectors, it draws each segment's
depth-writing main-target draws (excluding stencil-tested draws) again into a single-sample depth at the AO
size, with no color target, no stencil test and a pixel shader that keeps only
their alpha discards, and AO reads that depth at each AO texel's centre.
`RECOMP_D3D_AO_DEPTH_REPLAY=0`, or motion vectors, keeps the older path: the
main target's draws also write their depth to an `R32_FLOAT` (`R16_FLOAT`
1 - z for AO alone) color target, which those passes resolve and read;
silhouette edges then see the samples' average depth.
`RECOMP_D3D_LIGHTING=per-pixel` (PC SETTINGS **Lighting**) reruns the
fixed-function lights in the pixel shader on the interpolated normal and world
position; vertex programs keep their own lighting.
`RECOMP_D3D_TONEMAP=neutral` or `filmic` (launcher and PC SETTINGS **Tone
Mapping**, SDL_GPU only: Vulkan, Direct3D 12, Metal) enables an FP16
(`R16G16B16A16_FLOAT`) internal color pipeline (`d3d_tonemap.h`,
`d3d_tonemap_sdl.h`), off by default. When active, draw shaders unclamp
fixed-function and per-pixel lighting, specular, additive blends,
`MODULATE2X`/`MODULATE4X`, bright-pass and water shading up to `[0, 8]` via
existing uniform slots (zero extra shader permutations) and saturate sampled
alpha so accumulated FP16 target alpha never leaks past `[0, 1]`. For
subtractive, multiplicative (`SRC_COLOR`/`DST_COLOR`) and inverse-color blends
with a non-zero color write mask, shader outputs clamp to `[0, 1]` and inline
`MAX(0)` / alpha-only `MIN(1)` hardware blend passes (`kFp16ClampShader` in
`d3d_tonemap_sdl.h`) keep FP16 targets non-negative after
`SUBTRACT`/`REVERSE_SUBTRACT` and non-screen `INV_DST_COLOR` (note: an unusual
`ONE/INV_DST_COLOR` pairing over `dst > 1` still clamps to 0 rather than
`src`), and keep destination alpha in `[0, 1]` before `INV_DST_ALPHA`,
`DST_ALPHA` and `SRC_ALPHA_SATURATE` without clipping unrelated HDR highlights.
A pre-SMAA tone mapping pass compresses highlights into display range:
**Neutral** is exact linear identity below `0.76 * headroom` (preserving
midtones; on SDR, white 1.0 rolls off gently to ~0.88 linear / 241/255 sRGB so
>1.0 highlights separate, while HDR displays with headroom >= 1.32 leave SDR
white 1.0 untouched); **Filmic** is an AgX-inspired curve combining AgX
inset/outset primary rotation with a gentle shadow toe and C1 hyperbolic
shoulder. Screenshots, frame dumps, draw logs and the Wide Hero Stage Select
live preview read back SDR-tonemapped opaque pixels. Direct3D 11 leaves tone
mapping off. On a scaled target a
slope-scaled depth bias is exact per guest pixel: the pixel shader writes
`SV_Depth`, per sample with MSAA, which turns off early-Z for those draws.
`RECOMP_D3D_NATIVE_DEPTH_BIAS=1`, in either presenter, instead gives the
rasterizer the guest slope times the larger axis scale. That keeps pixel-rate
shading and early-Z and never biases less than the guest, but biases up to
12.5% more along the smaller axis at 4:3 4K (4.0 by 4.5). It stays off until
it is measured and checked in game. `RECOMP_PERF_COUNTER=1` adds
`scaled_bias_draws` and `scaled_bias_indices` per frame to each performance
line in either mode, and Direct3D 11's line also gives its draws, their CPU
time (`draw_ms`) and its replay cache hits per frame. Native GPU tests compare each mode
against the same AA-disabled image and cover widescreen window/target size,
scaled shared-depth offscreen rendering, resolve, gamma and resource release;
a synthetic floor-and-wall frame checks that the crease darkens while an open
floor, a flat wall and a later 2D layer do not.
The launcher exposes 480p through 2160p, mapped to `RECOMP_D3D_SCALE` as
height/480. The presenter's existing display-size and downsampling behavior
applies. A 1080p GPU test requests 32 samples and checks the resolved output
and shared depth after capability fallback.

Graphics work keeps the authentic look (see `GLOSSARY.md`), one PR each.
Two accuracy fixes have landed in both presenters: uncompressed textures keep
their guest mip levels, and point min/mag filtering no longer stops the
runner. The 16:9 mirror projection now has the screen's shape whenever
widescreen is on, Live fights included. It is the only change that is not
presenter-only: the projection is in guest RAM, outside the ranges a Live
fight's desync check hashes. 16x anisotropic filtering is shelved. In in-game
frame dumps, stage floors were bit-identical with and without it in both
presenters. A possible cause, not confirmed: the stages request point mip
filtering, and that turns anisotropy off. Scaling the depthless effect targets
(bloom, heat haze) with the main scale stays open because their taps sit one
guest texel apart. The fighters' shadows have no such target: each is a small
hull blended onto the main target with a per-character 128x128 A8R8G8B8
texture, so the render scale already reaches it and the game's own soft edge is
all there is. The stage floor mirror's 512x256 target is not a shadow: it has its own
depth and scales with the render scale. Bloom looks the same as at 480. SDL_GPU
parity (MSAA above 8x) is separate work.

**Frame interpolation.** Opt-in native high-frame-rate rendering at 120, 180
or 240 fps interpolates frames in the presenter (`d3d_interp.h`,
`d3d_interp_pacing.h`, `d3d_interp_runner.h`) without AI or optical-flow frame
generation. Guest simulation and draw submission stay at 60 Hz, so rollback
netplay, SyncTest and replays see identical guest RAM. 60 turns it off.

*Setting.* The frame rate comes from the first of: `--fps` in
`tools/run_game.py`; `RECOMP_D3D_FPS`; the saved **Frame Rate** in
`launcher.json` (the launchers, or the game's **PC SETTINGS** > **Display**
page); 60. `run_game.py --saved` forwards the saved value as `RECOMP_D3D_FPS`
and reads `launcher.json` again at each soft reset, so a change on the page
survives it while an explicit `--fps` stays. The page applies a change at once
through `recomp_d3d_presenter_set_fps`; only the exact values 60, 120, 180 and
240 are accepted, and any other saved value is 60.

*Mechanism.* `d3d8_draw_adapter.c` attaches uncomposed `WORLD` /
vertex-blend / `VIEW` matrices and the draw's guest vertex and index addresses
(`interp_source`, the presenter's draw identity) to fixed-function 3D and
programmable vertex shader draws. Both the worker-thread presenter
(`d3d_presenter_thread.cpp`) and the inline POSIX presenter
(`d3d_presenter_inline.cpp`) buffer each frame until `PRESENT`, holding
mid-frame `KickPushBuffer` flushes, and match draws across the previous and
current 60 Hz packets. Matched draws then:

- TRS/quaternion-slerp cameras and rigid or skinned bone transforms, snapping on
  cuts and teleports, and recompute lighting normals and reflection matrices;
- lerp CPU-deformed fixed-topology 3D vertex buffers with a particle wrap guard.
  Normal length interpolates separately from direction so snow imprints retain
  their shading between game frames;
- interpolate the six boot programmable vertex shaders' transform, eye and
  projection constants (water, floor mirror, stage bump and effects);
- slide 2D UI and menu quads, hashing texcoords so changing sprites never
  morph, pinning stationary UI quads before bucket assignment, and excluding
  `A8` font glyphs, offscreen passes and render-target post-process passes.

Intermediate sub-frames skip visibility queries, `GetBackBuffer(-1)` copies
and live target reconfigurations.

*Pacing.* Sub-frames pace onto the `1 / target_fps` grid (D3D11 fixed-refresh
`syncInterval`; VRR or SDL_GPU `MAILBOX` with frame-clock pacing). On VRR and
`MAILBOX`, adaptive interpolation anchors each sub-frame's present to a
deadline (`pace_deadline_ns`): the final one lands 1.5 ms before the next
60 Hz guest tick, on a grid that stays phase locked across 5-10 ms guest busy
spikes, and the earlier ones spread over what remains, so a heavy first pass
absorbs into the later passes' sleeps. `commit()` runs inside the final
sub-frame, whose pass never reads the interpolator. `D3dVrrPacer` sheds
sub-frames one at a time when the measured work of the remaining passes and
commit would pass 16.2 ms, steps the tier down after sustained overruns with
per-tier probe and backoff holds, and pays back guest lag (a guest wait of
1.5 ms or more) by dropping one intermediate sub-frame, so 180 and 240 fps
never drop the guest below 60 Hz. A tier backs off for up to 6 s after a
failed probe. It probes again early after 15 ticks where the next tier's
projected work (prepare, the first pass, the later passes and commit) stays
under 12.5 ms; if that early probe fails, the full backoff applies.

*Line batching.* Capture merges a run of untransformed main-target
`LINELIST` draws that match in state, matrices, interpolation transforms and
shape into one draw, from the run's 33rd line (Burai Zenin's rain sends about
2,500 a frame), up to 3,640 lines so antialiased expansion stays in 16-bit
indices. A key with more than 32 draws in the previous frame takes the
fallback camera whether or not its lines are merged, so steady runs
interpolate unchanged. Merged draws still count as their lines for key
buckets and camera choice. One case differs. In the first frame after a frame
that held 1-32 lines of the key, the merged draw takes the fallback camera.
Unmerged, its first lines would match those earlier lines.
`RECOMP_D3D_BATCH_LINES=0` keeps one draw per line.

*Replay cache (SDL_GPU).* The runner names each replayed draw's packet record
(`d3d_backend_replay_draw`), so later passes of a packet take what its first
pass resolved for a main-target draw: validation, shaders, textures, samplers
and pipelines (`d3d_draw_cache_sdl.h`). Within every pass, a replayed
fixed-function draw whose state equals the previous one's (rain, particles)
takes that draw's resolution too and, with the same matrices and target, its
constants; a textured pretransformed draw computes its own, since its UV clamp
box reads its own vertices. A replayed draw with at least 256 bytes of
vertices or 18 indices stages the packet's own vertex and index bytes once
into a per-packet buffer (packet geometry, 16 MB of vertices and 8 MB of
indices), and later passes draw from it without another copy; interpolated
vertices, fans, widened lines and what does not fit upload through the vertex
and index rings every pass (`d3d_segment_sdl.h`).
A retired texture, sampler, target or depth sink or a quality change ends the
reuse of resolved state. Draws that sample a render target, the frame buffer
or linear BGRA, offscreen draws and visibility-counted draws always resolve
again. `RECOMP_D3D_REPLAY_CACHE=0` turns all of this off.

*Replay cache (Direct3D 11).* `d3d_draw_cache_d3d11.h` keeps the same things
per packet record, under the same limits and switch: later passes take the
pipeline, textures, samplers and states their first pass resolved. A record's
own vertices and indices, and the constants of a draw the pass did not
interpolate, stay in their upload rings, and later passes bind them there until
that ring starts over (its epoch changes). The vertex ring is at least 16 MB and the
index ring 4 MB so a packet's passes rarely cross a wrap. There is no
consecutive-draw reuse and no separate packet geometry.

*Verification.* Unit tests (`recomp-runtime-d3d-interp`,
`recomp-runtime-d3d-interp-pacing`, `recomp-runtime-d3d-capture-line-batch`,
`recomp-runtime-pc-settings`,
`recomp-runtime-pc-settings-store`, `tools/test_run_game.py`) and native GPU
pixel tests on Direct3D 11 and Vulkan (`testNativeInterpolation`) verify 3D
transforms, CPU-deformed vertices, programmable vertex shader constants, 2D UI
quads, mid-frame kick buffering, visibility gating, pacing and live toggling.
On both, `testReplayCache` checks that 240 fps dumps match with the replay
cache on and off and with lines unbatched.
Live full-game playthroughs at 120/240 fps have not been run here yet.

Textures aliasing either embedded frame-buffer surface use host-rendered
storage. The front-buffer selector chooses the previous presented frame;
both selectors retain the presenter's shared frame-buffer flag. Constant-alpha
blend factors (`0x8003`/`0x8004`) retain their native blend semantics. Adapter
and GPU pixel regressions cover the final-stage style frame blend that would
otherwise cover the scene with blank guest memory.

D3DBLENDOP_REVSUBTRACTSIGNED (`0xf005`) maps to reverse subtract (dst - src);
the signed intermediate range is not modelled. Great Opera's baked floor
shadows (`0x1f3be3`) draw a dark map, about 0.1 grey, at ONE/ONE with it. Read
as ADD it washed the floor out, and a 0.5 bias would brighten it too. ADDSIGNED
(`0xf006`) has no observed caller. An NV2A compare, stencil or blend value with
no mapping leaves the field at its Xbox D3D8 default and is logged once as
`recomp d3d: unmapped NV2A value`.

Polygon offset now survives the simple-state model, captured draw and native
rasterizer. The 5849 `ZBias(1)` receiver state is slope `-0.25`, D24 units
`-1`, with fill offset enabled; resetting it restores zero bias. The reflection
and floor-mirror receivers both use this state to separate their polygons
from the floor. Active nonfinite parameters or out-of-range constant units stop explicitly;
finite fractional constant units (used by DOA1U's camera-distance polygon
offset) snap to 16 steps per power of two, because SDL_GPU needs a pipeline for
each value. Disabled offset does not consume those parameters.
The native rasterizer uses the [D3D11 depth-bias equation](https://learn.microsoft.com/en-us/windows/win32/direct3d11/d3d10-graphics-programming-guide-output-merger-stage-depth-bias)
with the existing D24 depth surfaces. Scaled main targets reconstruct slope
per guest pixel in the receiver pixel shader, independently for X and Y, after
clipping; constant bias remains in the native rasterizer. With multisampling,
sample positions restore each sample depth while color and alpha retain their
pixel-center evaluation. This scaled MSAA path requires feature level 10.1 on
Direct3D 11. Adapter, queued-capture and native pixel tests cover parameter
transfer, sign, slope, scaling, 4x sample visibility and restoration.

`d3d8_adapter.c` owns the whole 5849 CreateDevice boundary and creates the
presenter ported from the sister project: Direct3D 11 on the default Windows
runner, and SDL_GPU on the others: Vulkan on the Windows Vulkan runner (or
Direct3D 12 under `SDL_GPU_DRIVER=direct3d12`) and on Linux, Metal on macOS.
The plain device, frame and tile
models remain callable independently of interception. Creation shares its mode
check with `Reset` (`recomp_d3d_create_request_supported`), accepting the
verified 720x480 linear BGRA8/D24S8 mode (including the 2x horizontal
supersample type `0x2021`) and two caller-provided color headers plus depth. It
validates their storage before creating the host device and publishes the
static guest device only after host creation succeeds.

When the driver removes the Direct3D 11 device (a reset after a GPU hang,
`DXGI_ERROR_DEVICE_HUNG`, or a driver update), the presenter makes a new
device and swap chain for the same window and drops its GPU caches. The
command that finds the loss is dropped and the next frame draws on the new
device; a `VISIBILITY_BEGIN` that finds it is retried. Textures upload again
from guest memory, render targets hold nothing until the game draws them
again, and occlusion counts that were open or waiting when the device was lost
resolve as 0 pixels. A coverage probe that finds the loss reports covered true
without measuring. It never falls back to WARP and stops after five tries a
second apart; after that, commands fail rather than use released resources.
`testDeviceRecovery` forces the rebuild and skips WARP. Presenter test runs on
an RTX 4070 SUPER also hit real `DXGI_ERROR_DEVICE_HUNG` resets and kept
running; a reset during a game session is untested, and a recovery between
`PersistDisplay` and its `CopyRects` restore leaves the saved front buffer
empty. The SDL_GPU presenter still stops on a lost device.

On a window with HDR on and tone mapping **Off**, the SDL_GPU presenter's
Vulkan driver presents through an `HDR_EXTENDED_LINEAR` (scRGB) swapchain
(`d3d_hdr_sdl.h`); the other drivers, and Vulkan on an SDR window, keep the
`SDR` one. The gate is the driver and the window's HDR state, not the OS, so a
Linux Vulkan window that reports HDR switches too (untested). The picture,
overlay and every earlier pass still draw to an 8-bit image
(`HdrPresent::image`, at the swapchain's size); a last pass decodes it from
sRGB and multiplies by the window's SDR white level
(`SDL_PROP_WINDOW_SDR_WHITE_LEVEL_FLOAT`, as SDL's own renderer scales SDR
content), so the window shows SDR content at the user's SDR brightness.
Screenshots and frame dumps read the game's picture before this pass.
When tone mapping is **Neutral** or **Filmic** (and neither `RECOMP_D3D_HDR=0`
nor `RECOMP_D3D_HDR_OUTPUT=0` is set), SDL_GPU negotiates a true HDR swapchain
on any HDR-capable window across Vulkan, Direct3D 12 and Metal, preferring
`HDR_EXTENDED_LINEAR` (scRGB) and falling back to `HDR10_ST2084` (BT.2020 PQ).
The tone mapping pass reads `SDL_PROP_WINDOW_HDR_HEADROOM_FLOAT` (or
`RECOMP_D3D_HDR_HEADROOM` when set), compresses highlights up to the display's
headroom and encodes into a `[0, 1]` perceptual HDR working space
(`(L / H)^(1 / 2.2)`) in `R16G16B16A16_FLOAT` so SMAA, CAS sharpening and
interpolated gamma ramps (with continuous linear scaling above 1.0 for screen
fades) run without highlight clipping or haloing. The final HDR present pass decodes back to linear light, composites the ImGui
overlay (drawn into the transparent 8-bit `HdrPresent::image` and
un-premultiplied) in exact linear light at SDR paper white in the same pass,
and outputs scRGB or BT.2020 PQ.
`SDL_EVENT_WINDOW_HDR_STATE_CHANGED` and `SDL_EVENT_WINDOW_DISPLAY_CHANGED`
re-read the state after the next present, so HDR toggled, the SDR brightness
slider and a move to another display follow; `RECOMP_D3D_HDR=0` keeps the SDR
swapchain. Why (Vulkan SDR-on-HDR workaround): measured with Windows Graphics Capture (the compositor's fp16
scRGB for the window), NVIDIA's Vulkan SDR swapchain was composed unlike a
Direct3D 11 or 12 window showing the same pixels, and not the same way twice:
a flat sRGB 0.5 came out as scRGB 0.40 in one run against 0.96 for Direct3D 12,
and the game's fight scene came out with a mean of 0.17 to 0.51 in the green channel
against 0.43, with a brightest value of 1.9 in one run and 12.5 in another. `PrintWindow` also reads such a window differently (up
to about 1.7x brighter than Direct3D 11). The scRGB swapchain composed
the same as Direct3D 11 and 12 in every run (flat grays and the game's fight
scene within 1%). Limits: the legacy Vulkan SDR-on-HDR path was tried only on
an HDR-on display with an NVIDIA driver; the FP16 tone mapping pipeline,
subtractive-blend clamp, gamma fades, live switching and HDR policy gating
passed GPU and shader tests on Linux Vulkan (Lavapipe), while physical HDR
displays (including Wayland HDR10 where SDL defaults SDR white to 1.0 / 80
nits, and SMAA's fixed edge threshold at high HDR headroom), Direct3D 12 and
Metal remain untested on hardware.
`PrintWindow` of a window on the scRGB swapchain reads about 1.8x brighter than
Direct3D 11's, because it treats scRGB 1.0 as SDR white; compare windows with
Graphics Capture, not `PrintWindow`. The overlay always draws on the 8-bit
image, whichever swapchain shows it, and its pipeline is made again when that
image's format changes (an SDR swapchain on another display may use another).
With tone mapping **Off**, the output is SDR content at SDR white, not HDR:
there is no extra range.

The device has 5849's embedded 24-byte surface headers and owner/binding
references. Getters add references, Release preserves retained surfaces,
and default Swap rotates Data/Lock fields while keeping header addresses
fixed. Viewport extents are clamped; invalid origins stop. Tiles retain their
six-word API descriptors without exposing hardware. Clear and default Swap
submit semantic commands, with the shared guest-vblank pacing model.

`d3d8_state_adapter.c` binds gamma, ten transforms, point/directional light
records and active slots, and fog color. Gamma uses two identity-initialized
SDK shadow banks; Swap consumes the bank selected by preincrement frame
parity. Light-array growth repairs active pointers. HRESULT and void
calling conventions have separate synthetic ABI checks.
CreateDevice replays the SDK render-state defaults from the game's own tables
into the guest shadow and the simple-state model, so state the game saves and
restores (such as the color write mask) keeps its SDK value. Complex-state
defaults reach only the shadow.

The frame-state adapter records semantic depth, stencil, blend and alpha-test
state through the shared render-state model. Simple states use the SDK's
fastcall convention, with separate guest shadows maintained by the caller.
SetVertexShader rebuilds the fixed-function declaration and applies the 5849
dirty bits. Program handles load their CreateVertexShader upload blocks into
the device program shadow and select the object as LoadVertexShader and
SelectVertexShader do; SetVertexShaderConstant1/4 keep the 192-entry constant
shadow. Declaration-only handles and declaration constants stop explicitly.
VertexBlend preserves the Xbox mode encoding: 0 disables blending; 1, 3 and
5 select one, two and three explicit weights plus the remaining weight.
Draw submission checks that encoded mode against the FVF and passes a weight
count to the presenter. Other mode encodings remain guarded.
SetMaterial retains its 17-word device shadow. Spot lights, nondefault raster
modes and runtime multisampling remain explicit limits.

`d3d8_resource_adapter.c` binds registered textures, palettes, vertex/index
buffers and surface views. Binding references retain storage independently
of visible references. Native-created vertex buffers and mip surface wrappers
have owned lifetimes; final destruction of external headers is guarded until
their allocator is verified. Locks validate mip/rectangle spans. Write locks
retire native textures and rendered targets in their span. Registration drops
only cached texture uploads: the attract demo re-registers a render-target
texture between rendering and sampling it. Queued draws own
all submitted vertex, index, palette and texture bytes, including non-linear
formats. Cube/volume views and displaced swizzled locks remain unsupported.
The XPR loader (`xpr_bank_register_resources`, 0x289f80) registers volume textures (a 64x64x8 A8R8G8B8
map appears after a Story fight), so Register invalidates a swizzled,
uncompressed volume's full span: width x height x depth per level, each
axis halving to 1. Stage-0 fixed-function FVF 0x142 draws can sample a
single-level A8R8G8B8 volume through a native 3D texture. The upload
unswizzles all three axes; UV0 supplies S/T, with R zero unless COUNT3's
texture matrix supplies it. U/V/W addressing and point or linear min/mag
filtering apply. Other volume formats, mip chains, coordinate generators, locks
and views remain guarded.

`d3d8_draw_adapter.c` binds DrawVertices, DrawVerticesUP and
DrawIndexedVertices to the shared presenter. It snapshots fixed-function
layouts, transforms, viewport, depth/blend state, stage-0 texture and palette.
Supported combinations include texture/diffuse modulation, white diffuse alpha
selection, texture alpha selection and texture factors. Stage-0 min and mag
filters reach the host sampler independently, so point requests stay point and
linear requests stay linear; anisotropic min/mag requests remain guarded and
stop the runner. Point or linear mip selection is supported, with LOD bias
encoded as the lazy texture-state upload (0x34f400) does: 1/256 steps,
truncated after +0.5 and clamped to the 13-bit field, so NaN and out-of-range
biases clamp to -16 or 15.99 (D3D11's maximum).
Uncompressed textures keep every guest mip level: each level is unswizzled from
its own guest surface, laid end to end as the level locks read them, so a
minified sample reads the level the game stored. A level count or span that
disagrees with that storage keeps level 0 alone. Mipped 2D art keeps the
guest's levels and is not upscaled: only single-level art gets the larger copy.
That copy's pixels are normally made by the presenter's upscaler worker
(`texture_upscale.cpp`); if the worker cannot start, scaling and the swap run
inline. Otherwise the presenter thread creates and uploads the larger texture
when a later draw of the same art swaps it in, and samples the plain texture
until then.
Pixel-shader creation, deletion, binding and
constants retain the 5849 layout; native custom shading supports the sister
presenter's four-tap filter in its doubled and identity-scale variants, with
live C0/C1 factors, and the post-process bright pass. The bright pass matches
its exact combiner words and Gaussian-cubic stage-0 filtering, then computes
saturate(2 * (gauss3x3(t0) - c0) - 1) with the 1-2-1 kernel at level 0. The
bloom composite binds stage-0 MODULATE2X or MODULATE4X of texture and texture
factor over white vertices. The native color result clamps after scaling;
alpha retains its independent stage operation. Adapter and GPU pixel checks
cover both scales, clamping and alpha preservation. The screen tint
(built by `create_screen_tint_shader` 0xa74f0, drawn over the back buffer by
`screen_tint_draw` 0xa75d0) matches its
pushed combiner words and computes saturate(c1 * dot(t0.rgb, c0.rgb)) for RGB
and alpha, with stage-0 C0 holding the luminance weights and stage-1 C0 the
tint; fog must be off so 0x34f5f0's default final combiner outputs r0.
Quad strips draw as triangle strips. Quad lists (type 8,
including `stage56_draw_ribbon_quads` 0x23d2a0's four-vertex draws) expand each group of four indices
to two triangles, preserving vertex order and ignoring an incomplete final
quad. UP, stream and indexed draws share the conversion. The split uses
diagonal 0-2; hardware interpolation parity is unverified. The fight's trail strips
(setup 0x23a42d, FVF 0x102, draw 0x23ca7e) use 1x MODULATE(TEXTURE, TFACTOR)
with a grey factor, stage-0 alpha DISABLE and stages 1-3 off, so they draw
texture times factor with the white diffuse alpha.
The stage distortion pass (`distortion_effect_render_pass` 0x27b070, definition
`g_distortion_pixel_shader_def` 0x7af5d8) draws FVF
0x140404 quads, 56 bytes each, with t0 PROJECT2D, t1 DOTPRODUCT and t2 DOT_ST
using the MINUS1_TO_1_D3D dot mapping. One combiner sets r0 = t2, and the final
combiner words are zero, so with FogEnable (0x3553d0) off, 0x34f5f0 outputs
r0 plus v1 when specular (0x3553fc) is enabled, with r0.a as alpha.
SetVertexShader (0x3493de) supplies zero for this FVF's absent specular
attribute; the pretransformed passthrough programs copy it to v1. The result
is therefore r0 regardless of SpecularEnable, including state left by water
rendering. The adapter matches those words, keeps the 48 bytes the shader
reads and swaps textures: the stage-2 scene copy becomes the primary texture
and the stage-0 normal map the second. The presenter decodes n =
(b - 128) / 127 from the normal texel and samples the scene at
(dot(tc1.str, n), dot(tc2.str, n)). Fog, other layouts or different words
keep the vertex-layout stop.
The same effect's overlays bind with fixed-function stages. `distortion_effect_draw_objects` (0x27be10) draws
scene objects (FVF 0x142, unlit). Stage 0 has color SELECTARG1(TEXTURE) and alpha
MODULATE(TEXTURE, CURRENT), where stage-0 CURRENT is diffuse. Its texcoords come
from TCI_CAMERASPACEPOSITION with COUNT3|PROJECTED. For that case the TEXTURE0
upload (0x34f7d0, case 0x331) emits S, T and Q as matrix columns 0, 1 and 2.
The presenter interpolates (s, t) and q and divides per pixel. Stage 1 keeps
the color and applies alpha MODULATE(TFACTOR, CURRENT) with ALPHAKILL. Per
object, `distortion_effect_draw_objects` binds a stage-1 texture (0x27c370, table `g_stage_textures` 0xeaad20) before
its fan (DrawVerticesUP, 0x27c388) or model (`model_draw_ex` 0x2878b0 without the material
binder). Stage 1's ops never read it, so it only discards pixels whose texel
alpha at UV0 (TCI 0) is zero; alpha is not multiplied. `distortion_effect_draw_quad` (0x27c400) then draws
a pretransformed quad (FVF 0x244). Its stage-0 alpha takes TFACTOR times diffuse.
Stage 1 applies alpha MODULATE(TEXTURE, CURRENT) from a mask sampled at UV1,
with ALPHAKILL, which discards zero mask alpha. An unbound mask passes
through, as 0x352e46 compiles it. Unlit stage-0 selection reuses the lit
path's per-channel choice of texture and diffuse. A bound stage-1 texture
under the TFACTOR variant on another coordinate set, a mask on another
coordinate set or a linear or paletted mask still stop.
Unprojected camera-space position with COUNT2 also binds for rigid world
draws. The SDK upload (0x34f7d0, case 0x320) keeps the full S/T columns and
sets Q to one; the adapter supplies that constant column to the same presenter
path, so the texture matrix's third column cannot cause a divide. Native
pixels check world-view position and S/T translation independently of mesh UVs.
Normal inverses are captured only for generated reflections with a normal
stream. Camera-position texgen, mesh UVs and the no-normal eye-vector path
accept finite singular world-view matrices; a required invalid inverse stops
with the layout, generating matrix, influence and caller, and the line before
it logs the world matrix and primitive type.
The fixed-function draw snapshot
binds up to eight directional/point light slots, front material and ambient,
normalization, blended world/normal transforms and infinite-view specular.
Missing vertex colors resolve material sources as the SDK does. On stage 0 a
CURRENT argument reads diffuse: the combiner compiler flags the first stage
(0x352aba) and its arg mapper (0x3529c0) then maps CURRENT to V0, so a fight's
lit MODULATE(TEXTURE, CURRENT) binds as texture times lit diffuse. Lit stage 0
also accepts MODULATE(TEXTURE, TFACTOR) in either argument order, independently
for RGB and alpha. The SDK arg mapper (`0x3529c0`) maps TFACTOR to combiner
constant C0. The presenter selects that factor instead of lit diffuse for the
chosen channel and adds lit specular after the texture stages. Unlit colored
vertices use the same selection for MODULATE(TEXTURE, TFACTOR): the factor
replaces vertex diffuse in RGB, while alpha independently uses factor or
diffuse. This includes the FVF 0x142 mesh draw at 0x287120. Adapter tests
check both channels and argument orders; native pixels check tint, alpha and
specular ordering. Unlit streams without vertex color also admit texture times
factor in both RGB and alpha (FVF 0x102, draw return 0x1a1edd), through the same
per-channel selection. The RGB-only factor flag is cleared so it cannot apply
twice; adapter tests cover world/screen layouts and native pixels check alpha.
Stage-0 COLOROP DISABLE ends the fixed-function combiner chain with diffuse
RGB and alpha (`0x352b1e`), ignoring ALPHAOP and later combiners. Bound texture
sampling remains active (`0x34f080`), including stage-0 ALPHAKILL. Adapter and
native pixel checks cover diffuse/material alpha passthrough and that rejection.
Material
checks cover only what the SDK uploads: diffuse, ambient and specular RGB
(0x34fb90), emissive RGB and diffuse alpha (0x34fc80), and specular RGB and
power (0x34fe40) only while specular is enabled. Non-finite unused terms draw;
a used one stops with its index and bits. Diffuse alpha is the exception:
0x34fc80 sends it unchanged as the lit alpha, so a NaN there (a play session
wrote 7fc08080) saturates by sign to 1 or 0 as a passthrough vertex color does
on hardware. That rule is unverified for material alpha.
Native pixel
tests cover diffuse/ambient, point range/attenuation, specular, normal transforms
and alpha. The reflection material binds the sister presenter's two-texture
straight or premultiplied texture-alpha blend and final diffuse modulation,
with generated reflection coordinates or mesh UV0. Each stage keeps its own
ALPHAKILL: a zero-alpha sampled texel discards the fragment before the blend,
independently for stages 0 and 1. Native pixels check each discard and an
opaque surviving fragment. Each stage also keeps its own
mip filter, LOD bias and WRAP or CLAMP addressing. The fight's chrome (Zack,
Stage 01) clamps its environment map while the base texture wraps, and
`stage_effect_bump_draw` (0x2807f0) and `stage_effect_reset_render_state` (0x280f80) write a stage-0 LOD bias without touching stage
1's. MAXMIPLEVEL, BORDER and MIRROR addressing stay guarded.
The material binder (`bind_material_stages`, 0x286d30) takes each stage's ops from table
`g_material_stage_ops` (0x7b0078), indexed through `g_material_mode_stage_ops` (0x7affc8). Stage 2 MODULATEs by diffuse in mode 5 and
by its own texture in modes 9 and 11. With no stage-2 texture bound, 0x352e46
compiles the texture variant to a CURRENT pass-through, so the blend skips the
final diffuse. A bound stage-2 texture would need a third sampler and still
stops with `d3d8:reflection-stage2-texture`.
Mode 21, used by alternate costumes, blends stage-1 color like mode 4 but takes
alpha entry 18, SELECTARG1(CURRENT), so the blend keeps the stage-0 alpha.
Fan-made costumes can also give stage 0 SELECTARG1(DIFFUSE) alpha, which
ignores the base texture's alpha; no disc costume has been seen to use it.
Mode 21 before a second stage-2 blend is accepted but unverified in play.
The binder also reaches modes 3, 4, 4, 5: a base, two successive
BLENDTEXTUREALPHA stages, then diffuse. The second blend binds a third native
sampler, with stage 2's own mip filter, bias and WRAP/CLAMP addressing. Stages
1 and 2 generate reflection coordinates through TEXTURE1 and TEXTURE2
respectively; both use the same eye and normal inputs. The queued draw owns
the third texture's bytes. Native pixels cover its alpha endpoints and midpoint,
its independent matrix and CLAMP addressing, and the final diffuse RGB/alpha.
Other third-stage combiners and coordinate sources remain guarded.

A capture packet also keeps standing texture bytes: a copy keyed by guest
address, length and sampled contents survives the present that queued it, so
the next frame's draws reuse it instead of copying it again. A write lock,
Register, or guest heap free (through `kernel_memory.c`), the events that also
invalidate presenter textures, drops the affected spans in every packet; linear
surfaces and palettes are rewritten in place and stay per-present. A raw guest
store that skips those wrappers can leave later binds with the previous
contents until the span is locked, registered, freed, or invalidated.

Vertex records may overlap: SetStateUP (0x3506f0) and DrawVerticesUP copy the
full declaration and advance by the caller's stride, even when it is smaller
than that declaration. The adapter checks the final record's complete extent
and repacks these records before queuing the draw. Regression cases cover the
four-UV layout with a 24-byte stride, reordered indices, and a final record
exactly at the guest-RAM boundary; extending it beyond RAM still stops.
Other fight chrome
(draw 0x28708b, FVF 0x112) swaps the coordinate sources: stage 0 samples the
environment through camera-space reflection texgen (TEXTURE0 matrix) and
stage 1 blends the mesh-UV0 base by its own alpha. The combiner is the same,
so the presenter runs stage-0 texgen alongside the mesh-UV blend. Texgen on
both stages (material modes 3, 4 and 5 with coordinate mode 1 on stages 0 and
1, byte +0xf through 0x7b018c) generates one camera-space reflection vector and
transforms it by each stage's own matrix: TEXTURE0 for stage 0, which
`render_reset_d3d_state` (0x289680) sets to the 0.5/-0.5 sphere-map scale and offset, and TEXTURE1
for stage 1, which the game leaves at Reset's identity (FUN_0034bc80) apart
from the `stage_preview_begin_render`/`stage_preview_end_render` (0x268de0/0x269010) and `distortion_effect_save_state`/`distortion_effect_restore_state` (0x27b700/0x27b900) save and
restore pairs. Stage 2's MODULATE(DIFFUSE,
CURRENT) is the blend's final diffuse multiply. Generated
coordinates on a draw without a normal stream (fight FVF 0x142) take the zero
inline normal: no SDK path writes v2 inline data (0x34aac0 sets only v0 and v9
through SetVertexData2f), so the reflection vector is the eye direction.
Unlit vertex diffuse and lit material diffuse retain their respective alpha
sources. Skinned reflection draws (including FVF 0x116) blend camera-space
positions and normal-matrix results with the position weights and final
remainder. The SDK upload at 0x3502d0 supplies each world-view matrix; with
NORMALIZENORMALS, 0x34b530 supplies signed cofactors before the final normalize.
Light snapshots validate only RGB coefficients and the fields consumed by
the selected light type. Directional lights use the normalized record direction;
point lights use position, range and attenuation. Unused descriptor alphas,
spot parameters and disabled specular RGB do not affect the draw. Non-finite
consumed fields still stop with the light slot, type and field index.
Native pixel tests cover both endpoint weights and an equal blend. Exact
hardware rounding remains unverified. Vertex color lighting sources,
local-view specular, two-sided/spot lighting, other
combiners and multiple streams stop explicitly. The premultiplied blend clamps
its intermediate result before diffuse modulation and post-stage specular.
Screen-space offsets retain the SDK's biased shadows and snapshot API-relative
pixel translations. The presenter applies them after projection, including
blended and XYZRHW draws, without moving viewport clipping. Nonzero offsets on
programmable vertex draws remain guarded. SetScissors snapshots one allowed
rectangle in target pixels; the presenter scales its edges independently of
the draw's screen-space offset. Zero rectangles restores viewport clipping,
including pretransformed draws. Viewport, target and reset calls clear the
explicit rectangle as the SDK does. Multiple/exclusive rectangles and negative
edges remain guarded.

Programmable vertex draws snapshot the bound program, the constant shadow and
the viewport scale/offset constants c58/c59 that GetViewportOffsetAndScale
computes. They admit the position/normal/UV declaration and the sister
presenter's stage-0 texture select with an optional stage-1 alpha mask. As the
5849 combiner compiler does, an op that reads an unbound texture passes CURRENT
through. Stage-0 ALPHAKILL uses the same sampled-zero-alpha rejection as fixed
draws, before vertex or texture-factor alpha multiplication. Stage-1 ALPHAKILL
remains guarded. Other declarations, combiners and pixel shaders stop explicitly.
The stage floor mirror's projection uses program 0x7af4d0 (created by
`create_vertex_program_14`, 0x279b30) with a position/normal declaration and no texcoord stream, drawn
as FVF 0x012. `floor_mirror_begin_render` (0x27a430) renders the mirrored stage
into a linear A8R8G8B8 target that `floor_mirror_create_targets` (0x279b60)
sizes per stage, 512x256 for the default and stage 03. `floor_mirror_project_to_floor`
(0x27a760) then projects that target onto the floor. It is not the fighters'
shadow. The program writes
oT0 = (s, t, r, max(q, 0)) through MAC MAX and SLT, and the presenter
divides s and t by q per pixel in texel units. Stage 0 has color
SELECTARG1(TEXTURE) and alpha MODULATE(TEXTURE, TFACTOR), with the factor's
alpha. `floor_mirror_reset_render_state` (0x27aa70) binds the same program but then resets the device
through `render_reset_d3d_state` (0x289680), which binds FVF 0x112, so it never draws with it.
Program 0x7ae238 (created by `create_vertex_program_8` 0x26f850 and drawn by `stage_draw_program8_effect` 0x2718e0) declares
position, D3DCOLOR v3 and UV, drawn as FVF 0x142. It writes oPos from
c96-c99, oD0 = c112 and oT0 = v9. Program draws now select stage 0 per
channel, as fixed function does. This draw uses MODULATE(TEXTURE, oD0) for color,
MODULATE(TEXTURE, TFACTOR) for alpha, and its mipped texture's own mip filter
and LOD bias. The other program on that declaration (0x7add80, `create_water_shaders` 0x26bd20)
and the stage effect's 0x7afb48 (`create_stage_effect_shaders` 0x27ffc0) use LIT, SGE, oD1, oFog and
oT2/oT3. The translator follows D3D8 vs.1.1 LIT: y = max(x, 0), and z =
pow(y, w) with w clamped to +-127.9961 only when x and y are positive. oD1 is
passed to the pixel shader for the water combiner; oFog and oT2/oT3 also
reach it as separate fields. Program draws through the fixed-function stage
path still ignore fog and specular.
The stage effect's declaration 0x7afd0c (position, D3DCOLOR at 12, v9-v12 as
float2 at 16-40) binds as FVF 0x442, a 48-byte stride.

`stage_effect_bump_draw` (0x2807f0) draws the stage effect with the pixel shader that `create_stage_effect_shaders` (0x27ffc0)
builds: t0 PROJECT2D, t1-t3 BUMPENVMAP of t0 (texture modes 0x318c1, input
texture 0). Combiners 0-1 square T3.a twice, combiner 2 sets r0 = t2 *
(1 - T3.a), and combiner 3 multiplies by v0. The shader's own final combiner,
which 0x34f5f0 keeps because its words are nonzero, outputs lerp(fog.rgb, r0,
fog.a) with v0.a. T1 is never read, and stage 1 has no texture. The adapter
matches those words exactly and passes stage 0 (one of 17 animated 128x128
V8U8 maps, format 0x28 with COLORSIGN 0xe0000000), the stage-2 scene, the
stage-3 mask, and the stage-2/3 BUMPENVMAT00-11. The presenter reads the map
as R8G8_SNORM with U first and samples t2 and t3 at oT2/oT3 plus M n. Fog
follows 0x34f5f0's parameters: LINEAR stores bias end/(end - start) + 1 and
scale -1/(end - start), and mode 0 stores 1 and 1, so f = bias - 1 + scale *
oFog. With FogEnable off, FOG.a is taken as 1. Exponential fog, other maps or
signs, and other shader words stop. One session reached this draw on a stage
transition with stage state that matches `stage_effect_bump_draw` (0x2807f0), but its bound program
declared 0x112. Its 30-instruction pipeline fits 0x7af0f0 (`create_vertex_program_30`, 0x2786e0), but
why that handle was bound there is unverified. The host draws the bound
program with this shader, and oT2/oT3 read as zero when it does not write them.

Water draws in `water_draw` (0x26c980) with program 0x7add80
(FVF 0x142; it writes oPos, oD0, oD1, oFog, oT0, oT1 and oT3.xy) and the
pixel shader that `create_water_shaders` (0x26bd20) builds: t0 PROJECT2D, t1 and t3 BUMPENVMAP of
t0, no t2 (texture modes 0x300c1). Its seven combiners compute s =
max(0, dot(expand v0, expand t3))^8, r0 = v1 * t1.a, r0 = (s - 0.5) +
(r0 - 0.5), r0 = max(0, r0) + t3.a * t1 (combiner 5 reads r0 unsigned, so a
negative sum clamps to 0 rather than darkening the reflection) and r0.a =
t3.a * v0.a, with the stage effect's final combiner. The draw binds one of the 17 V8U8 maps on stage 0, the water
reflection target (`water_create_reflection_targets`, 0x26d610) on stage 1 and a filtered environment map
(`g_water_slot_state`+0x1b8, 0xe5b0a8) on stage 3, with matrices on stages 1 and 3, fog off and
SPECULARENABLE on. The adapter matches those words and reuses the bump path
with stage 1 in place of stage 2; the presenter computes the water combiner.
Register clamps are applied after each step. Water with SPECULARENABLE off
stops, since V1's source without it is unverified.
BGRA8 offscreen color targets and D24S8 custom depth targets bind through the
shared presenter; clears and draws
snapshot their storage descriptors. Binding counts retain parent textures,
and viewport extents follow the target. Front-buffer targets, offscreen sharing
of a supersampled main depth, and partial clears remain guarded. Synthetic draw
tests establish these contracts, not title acceptance.
Swizzled X8R8G8B8 (0x07) colors use the same BGRA8 host storage: the adapter
clears their alpha to 1 and masks it from draws, so samplers read it as 1. Tina's
Story ending (0x258a30) renders its scene into two alternating 256x256 textures
after the Tengu fight and blends them by that alpha (0x257a10).
Its projected lights (0x257ee0) add three more camera-space projected stages to
stage 0: ADD(TEXTURE, CURRENT), each through its own TEXTUREn with COUNT3 and
PROJECTED, on lit meshes without normals. Only V0 alpha reaches the image, so
the adapter skips lighting and takes material diffuse alpha (0x34fc80). An
unbound stage passes CURRENT through (0x352e46). The presenter samples the
stages through its three 2D slots, shared by texture and sampler state; the
ending binds two textures, and a fourth distinct pair stops. Fog on these
additive draws is not applied, as on other fixed-function draws.

SetRenderTarget (0x3447d0) programs the depth offset and pitch from the depth
header alone, so an offscreen color can test against the main depth. The fight
bloom source pass (0x2756f0) binds a 720x480 texture with the main depth,
clears color only and draws its glow objects behind the scene's occluders. The
adapter admits that pairing when the guest back buffer is not supersampled. The
host gives full-frame offscreen colors the main target's scaled size and MSAA
sample count, preserving shared depth and stencil. Multisampled colors resolve
to single-sample textures before effects sample them. Smaller offscreen targets
keep one sample. Those with their own depth, such as water reflections, scale
by the render scale; depthless filter chains such as bloom and heat haze keep
their guest size, because their taps sit one guest texel apart. The fighters'
shadows are not among them: the floor mirror's offscreen pass (0x27a430) renders
the stage, not the fighters' shadows, and each shadow is a small hull, alpha-blended onto the main target through a
per-character 128x128 A8R8G8B8 texture, with depth write off. Custom depth
follows the matching color size. The 64 MiB offscreen budget counts guest storage, preserving scene
capacity across resolution and AA settings. Host color storage and resolve
textures grow with those settings; in the threaded presenter, per-draw host or
allocation failures are counted and logged as draw declines while clear,
present, and other non-draw failures stop explicitly.

KickPushBuffer publishes queued native commands. WaitForIdle drains them.
InsertFence returns an even sequence and BlockOnFence returns at once: queued
commands own copies of their bytes, so every fence is already complete.
They do not supply render-target readback or hardware timing parity.
PersistDisplay retains the native displayed image, and same-mode Reset replaces
the guest surface headers, viewport and scissors while preserving other state
and frame count. Reset clears depth/stencil only. Resizing and other display modes
need further bindings. The lifter handles WBINVD over coherent host memory;
Reset (sharing the mode check with `CreateDevice`) also accepts the 2x
horizontal supersample type 0x2021 used by character select. The game supplies 1440-wide back and depth headers and a 720-wide front
header; the guest device keeps the SDK's scale, physical size and swap-filter
fields, while the host target and vertex-shader viewport constants stay in
logical 720x480 units. PersistDisplay publishes an SDK-shaped saved surface
without host pixels. Line lists draw natively; line strips expand adjacent
index pairs through the same path without closing the strip. The line-history
effects at `0x19d920`, `0x19de50` and `0x19e9a0` use these strips with
XYZ|DIFFUSE vertices. UP, stream and indexed draws retain their vertex order,
line width and antialias state. Pretransformed widths above
one pixel become screen-space quads. Untextured, unlit XYZ|DIFFUSE lines
(FVF 0x42) also support transformed widths and EdgeAntiAlias. The effect at
`0x254dd0` draws those lines with widths 0.3, 0.6, 0.9 and 1.2; the adapter
quantizes them to the SDK's 1/8-pixel steps. A geometry shader clips endpoints
against near/far/W planes and widens after projection in viewport pixels.
Fractional alpha coverage uses feathered strips, with culling disabled and
the ordinary pipeline restored after drawing. The trapezoidal filter and
square caps approximate hardware; exact line-filter calibration remains
unverified. Other transformed wide-line layouts and polygon edge smoothing
remain guarded. Native pixel tests cover fractional coverage, clipping,
both line directions and pipeline restoration.
The reached SDK pair writer (0x3443f0, fastcall method/data/format) binds a
stage-3 texture directly for method 0x81bc0. The adapter snapshots that binding
without changing the API resource shadow or its references. SetTexture on
stage 3 restores the API binding; the pair cannot enable a disabled sampler.
Swizzled A8R8G8B8, P8, A8 and DXT1/3/5 are
bound; other methods and formats, including linear textures without a size,
remain guarded. Point and multi-source draws consume the same snapshot.

Point lists draw as Xbox point sprites. With POINTSPRITEENABLE the 5849
combiner compiler (0x352a60) compiles stage 3 only, and that stage's texture
receives the sprite coordinates. The fight's particles (0x2345c0) use
POINTSCALEENABLE. The adapter expands each point to an eye-space quad that is
square in pixels and draws it with the projection alone. Its size is
Vh * Si / sqrt(A + B*De + C*De^2), clamped to [MIN, MAX], which is the D3D8
formula the SDK's point parameters (0x34ef10) encode. Stage 3 admits SELECTARG1
of texture or diffuse, or MODULATE of texture with diffuse or TFACTOR per
channel. The factor uses the existing per-channel selection and does not read
material alpha when it replaces diffuse alpha. Native pixels check sampled
alpha times factor alpha without vertex or material alpha. Lit points admit
texture-only RGB, optionally scaled by TFACTOR:
the effect at `0x1f5030` and the snow of Koku-An (`0x1ed3a0`) and the snowy
White Storm (`0x1a54a0`) keep LIGHTING enabled, but consume only lit alpha. That
alpha follows NV2A's color-material diffuse source, which
`d3d_color_material_sources` (`0x34ee70`) builds from COLORVERTEX and
DIFFUSEMATERIALSOURCE, dropping COLOR1 when the stream has no vertex color.
These effects draw XYZ|DIFFUSE points with COLOR1, so the vertex alpha passes
through and the snow's material alpha of 0 in fights is never read. With
MATERIAL, the adapter applies the diffuse alpha that `0x34fc80` uploads, once,
through the existing texture-alpha multiplier. Unused lighting RGB inputs are ignored. Texture-only
alpha reads neither. Lit vertex RGB, specular alpha sources, two-sided lit
points, unscaled sizes, shaders and projections that mix eye x/y into w stay
guarded.
Hardware size rounding and
frustum culling of whole points are not modelled: a quad that crosses the
screen edge is clipped instead.
there is no separate guest CPU cache or direct GPU consumer of guest bytes.

Fixed-function draws apply D3D8 table fog as `0x34f5f0` programs it from the
per-stage settings `stage_fog_apply` (0x286000) writes: FogEnable `0x3553d0`, table mode
`0x3553d4`, start, end and density at `0x3553d8`-`0x3553e0` and color
`0x355488`. Linear mode pushes bias `1 + end/(end - start)` and scale
`-1/(end - start)`. The port assumes NV2A then subtracts 1, as xemu models it
(unmeasured on hardware), which leaves `(end - d)/(end - start)` on planar eye
depth. The presenter recovers that depth from clip w, evaluates the
factor per pixel and blends RGB toward the fog color after specular. Koku-An
uses linear fog from 12.3 or 35 to 90.5; the snowy White Storm moves its range
and color during a fight. EXP and EXP2 use D3D8's density formulas,
unchecked against the SDK's scaled encoding. Range fog, vertex fog,
pretransformed and shader draws, and projections that mix eye x/y into w stay
unfogged.

Leaving character select, the game (0x282770) widens the old headers, persists
the display, and Resets back to type 0x11. That Reset writes the same SDK fields
for the new mode: scales 1.0, flag 0x4000 clear, MultiSampleMode 0 and swap
filter 2. The game then restores the saved display into the 720-wide back
buffer with CopyRects; the supersampled direction uses a CPU loop instead.
The host's single main target still holds that frame, so CopyRects binds only
this restore. It stops if a color clear or draw has written the target since
the Swap before PersistDisplay. A shattering stage mirror (0x277670) copies the
whole back buffer into a render-target texture of the same size and format,
then draws the shards with it. The adapter sends that copy as a presenter
command, which fills the texture's host target from the main target, so the
shards sample it like any rendered target. Partial or scaled copies still stop.
The shards (0x277950) are pretransformed triangles drawn with EdgeAntiAlias;
the host draws them without edge alpha coverage and relies on MSAA instead.

Reset's mode set (0x34d58d) raises device+0x1de0. The next Swap (0x34af40)
then programs the mode and frees the persisted copy (0x34a600). Both mode
switches (0x282770, 0x282880) free their 0x175000-byte scratch arena, persist,
Reset, Swap, and only then allocate the arena again (0x282390). That arena holds
a matrix stack growing down from its end. If the persisted copy were kept, the
arena allocation would fail with guest memory full. The stack would then start
at 0x175000 and overwrite the switch table at 0x174530, a crash seen in fights.

Fixed-function stage 0 also admits D3DTSS_ALPHAKILL ENABLE (4), which discards
fragments whose sampled texel alpha is zero. Programmable stage 0 keeps
independent WRAP, MIRROR or CLAMP U/V addressing, using the same native sampler
as fixed-function draws; a native pixel check covers mixed CLAMP/WRAP.
Fixed-function stage 0 also admits camera-space reflection
texgen (TCI 0x30000) with COUNT2. That texgen reuses the reflection inputs
with the TEXTURE0 matrix (0xce0) and writes UV0; without a normal stream it
uses a zero normal, as the stage-1 path does. COUNT2 over mesh UV0, which a
fight stage uses to scroll a texture, follows the texture-matrix upload
(0x34f7d0, case 0x220): s and t take the first two columns with the third row
as translation and q is 1, so UV0 becomes (u, v, 1, 0) times TEXTURE0.
Projected and other counts stop. When a lit world matrix is
singular, the SDK inverse (0x34b530) fails and uploads an unset matrix. The
adapter then uses zero normals, so only ambient and emissive light remain.
A reflection draw cannot use such a matrix. It is skipped only when its single
world has 3x3 rank at most one, so every triangle has zero area, or when
native raster coverage is empty; otherwise it stops. Rank one allows each 2x2
minor twice the error of one float rounding per entry (`2 * FLT_EPSILON` of
its two terms), as a zero squash scale leaves after the bone multiply.
A stage projector (0x1df200) divides by the square of its size minus 50, so
for one frame TEXTURE0 holds infinities and NaNs. With camera-space position
(w = 1) a non-finite translation makes every S and T non-finite, and CLAMP
sends them to the texture edge. When every edge texel of a single-level DXT5
texture has one exact value, the adapter samples that corner; other
non-finite texture matrices stop. Only columns the SDK upload (0x34f7d0)
sends for the stage's COUNT are checked: COUNT2 sends columns 0-1, so a
non-finite _43 under camera-space reflection texgen is never read.
MultiSampleMode and MultiSampleRenderTargetMode (0x3477a0/0x3477d0) store
their guest shadow only. The game's 4X stencil pass on a one-sample back
buffer shades fewer pixels, but it covers every sample, as the host's
full-rate rendering does.

Any SDK API that is still unreplaced reserves console push-buffer space and
would then wait forever for GPU hardware. The reservation routine stops
instead and reports the calling API's return address.

SetRenderState_ShadowFunc (`0x346580`, void/stdcall value) preserves state
0x9c at `0x3554d0` without reserving console push-buffer space. Both direct
game callers (`0x27aa70` and `0x280f80`) set the SDK default `0x200`; the
effect state restore (`0x27b900`) can restore its saved shadow. Only that
default is bound. Other values stop, and depth-texture sampling remains
guarded by the draw adapter.

SetTextureState_BumpEnv (`0x346bc0`, stdcall stage/state/value) stores
BUMPENVMAT00 through BUMPENVLOFFSET (states 22-27) in the deferred stage array
`0x355060`, which the draw adapter reads; its NV2A method has no host use.
Draws do not consume those states yet. SetTextureState_BorderColor
(`0x346c30`, stdcall stage/color) likewise only shadows D3DTSS_BORDERCOLOR
(state 29) there; BORDER addressing itself still stops in the draw sampler
checks. A stage-1 combiner the draw path cannot
express stops with `d3d8:draw-texture-stages` and reports the color/alpha ops
and arguments of stages 0-2, the stage-3 op, the stage-2 binding, and the
stage-0/1 addressing, kill and coordinate sources.

The first Story fight (Stage 01) plays through a 180-second probe. Its stage
fades a light glare by occlusion. Game code `0x276d40` brackets a
draw with BeginVisibilityTest (`0x3457c0`, no arguments) and
EndVisibilityTest(index) (`0x345860`, stdcall), then inserts a WRITE callback
(`0x276b50`) that marks the index ready. Next frame it polls
GetVisibilityTestResult(index, &result, NULL) (`0x344450`, stdcall) while it
returns D3DERR_TESTINCOMPLETE. The visible/total ratio of two tests feeds the
fade, so only relative counts matter. The presenter counts each END's draws in
a Direct3D 11 occlusion query, or on SDL_GPU in a count target whose mip
levels sum the samples, and resolves it without waiting; `draw_coverage` waits
only on pending command packets, not on unrelated GPU visibility queries.
Counts are normalized to guest target pixels and scaled by the back buffer's
supersample factor, as Xbox reports count samples. A pending poll publishes
queued work, as the SDK's fence kick does. No guest report slot is written.
Indices beyond the SDK's 64 report pages, an End without Begin, and a
requested report timestamp stop explicitly.
InsertCallback (`0x349e10`, stdcall type/callback/context) calls its cdecl
callback at the second following Swap: captured commands own their bytes and
the host GPU never writes guest memory, so READ and WRITE conditions already
hold. The game skips a flare test while its callback is pending, so the host
GPU can run a frame behind. Calling it at once made every next-frame poll spin
until the GPU finished (issue #118: about 6 ms of each frame at 3x on a fast
PC). Pending callbacks are part of the D3D8 rollback state.
