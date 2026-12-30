# DOA2 Ultimate bring-up

## Established baseline

The project has public source, synthetic tests, custody checks, a pinned
lifter and a native kernel/graphics/audio runner. The actual game has been lifted;
its generated source and receipt remain private. Library API replacements
and game compatibility remain bring-up work.

Ultimate's launcher and main game are separate executables. Read the ignored
`private/target.json` to obtain the selected game path and its hashes; do not
assume the disc's default executable is the game.

The ISO hash establishes import consistency, not independent authentication
of a retail disc revision. Keep the selected revision provisional until its
identity has been checked against a trusted independent reference.

## Memory and startup

The allocation arena starts at the loaded image's page-aligned end and stops
at `0x03F00000`. The remaining guest RAM holds the bootstrap stack, kernel
exports, PCR and TLS. PCR occupies `0x03FF0800` through `0x03FF0BFF`;
generated FS reads and native thread snapshots use that dedicated block.
Physical page zero remains available to the SDK startup pool and cannot
overwrite PCR. Heap and contiguous allocations grow toward each other and
reject overlap. The loader checks sections, source digests, stack/TLS bounds
and reserved ranges before running code.

The runners place guest RAM at one host address (`XBOX_RAM_HOST_BASE` in
`xbox_memory_layout.h`), so lifted game code reaches it with a 28-bit mask and
no call or range check. The mask folds the cached and physical aliases onto
RAM. An address past stage scratch faults, and `host_diagnostics.cpp` turns
that into the usual `memory:0x...` stop with its high bits cleared; one whose
low 28 bits land in RAM, such as `0x10001000`, reads RAM instead of stopping.
A host that already uses the range cannot start the game. Chunks from the
first one that names a device register (the SDK sections, which follow the
game's `.text`) keep every check, because only `recomp_memory()` reaches the
APU and OHCI models. Configure with `-DRECOMP_CHECKED_MEMORY=ON` to check
every access, for a bad guest pointer or `RECOMP_WATCH=<hex address>`.

Guest RAM is 128 MB, as on a development kit, but the game sees only the
retail 64 MB: its allocators stop below `0x04000000` and memory statistics
report 64 MB in total. The upper 64 MB (`XBOX_MOD_RAM_BASE`) belongs to the
runtime: `big_xpr.c` keeps the data of mod models larger than the game's
2 MiB costume slot there, in eight fixed 8 MB blocks. A fixed-address virtual
allocation that reaches into that half is refused, since zeroing it would
drop a model's data. Rollback and SyncTest snapshots cover the lower 64 MB
and, once a model has been placed above it, every block used so far
(`recomp_big_xpr_ram_end`). The blocks rewind page by page like the rest of
guest RAM, so a save copies only the vertices a frame moved, and the
`big_xpr` module saves just its table of blocks and the read notes.

The loader fills a scratch image that the runner then copies into the guest
block. On Windows that block is allocated with `MEM_WRITE_WATCH`, which
cannot be added later, so rollback snapshots (`guest_snapshot.c`,
`docs/rollback-netcode.md`) can copy only the pages written since the last
save. A boot's first session and each later one also take their first save
point from that list instead of copying all of guest RAM; hosts without write
watch copy it whole.

Memory statistics report the arena's available pages and reusable allocation
capacity, with image, pool, stack and virtual reservations accounted for.
Raw runtime allocations and alignment gaps stay consumed. Cache pages are
zero because this host has no separate guest cache-page allocator.

Bootstrap TLS data is aligned to 16 bytes, with its pointer slot included in
the stack-base calculation used by XAPI's negative TLS index. The selected
entry creates the startup worker and returns; the host then schedules that
worker. Closing its handle invalidates external use while retaining the
worker until it exits.

The XAPI kernel-compatibility entry is a temporary whole-library replacement:
the native host owns its kernel's executable lifetime, so console kernel
patching and INIT/LDT registration are unnecessary. Its no-argument calling
convention is tested; it consumes the return slot and leaves game globals
untouched. SDK initializer-table callbacks are supplied through the public
seed recipe rather than replaced by success stubs.
Game handlers reached only through data tables (the game-mode table at
0x6959f0 and the four-entry handler groups at 0x7c0040) are seeded the same
way when the lifter misses them; an unresolved indirect call names the next one.
Tail-jump switch cases past a null table slot (0x2a82bc, cases 0x2a8247 and
0x2a8286) are seeded too. A lone in-function arm ended by a null slot
(0x2929f4) resolves in the lifter as a local switch. A switch table's null
slots are holes, not its end: the online lobby's life and timer settings
dispatch (0x2b3233) shares its arms with the following table, and the two
arms after its holes (0x2b3260 and 0x2b3253) are local gotos.

`tools/build_game.py` authenticates the selected XBE, lifter revision,
generated source manifest and final runner. CMake rejects partial or wrong
authentication, chunk gaps and uninitialized generated EBP prologues. Missing
function bodies, unsupported imports and untranslated instructions stop
explicitly.

Use `tools/run_game.py` for a bounded probe. It hardlinks the disc files
(copying them on drives without hardlinks), preserves saves and logs the
runner identity. Private notes hold the observed
frontier; a timeout by itself does not establish gameplay progress.

For normal play, open `DOA2U.exe` or run `python tools/run_game.py --play`.
It uses the player's existing saves and physical controls with no time limit.
Close the game window to exit. Session logs, including the runner identity and any
runtime stop, are kept under `private/play-logs/`.
The startup legal presentation is skipped automatically at its game-owned
wrapper (`0xd92c0`), before its menu and asset setup. The intro movies play
unless `--skip-intro` (the launcher's **Intro Movies: Skip**) is set. Then the
logo movie (`0xd9300`) keeps its setup and teardown but omits its playback
wait, and the boot opening movie (scene 5, ticked by `0x69180`) ends on its
first tick; attract replays and story movies still play. The game's soft reset
relaunches its own XBE through XLaunchNewImage (`0x2bab9d`); the runner exits
with code 4 and `run_game.py` starts a fresh runner, so the relaunch boots
like a cold start without its launch data.
A null path opens the Dashboard: the Live menus' account and network prompts
and the save-space prompts do this when the player answers Yes. The runner
ends normally there (`xapi:dashboard`, code 0), as the desktop stands in for
the Dashboard. A launch with reason 1 (error) still stops with code 2.

The optional dedication card (`RECOMP_DEDICATION_CARD`, set by `run_game.py`
from `private/dedication.bmp`) starts on the first guest read of the staff
roll track. Music table entry 17 (`0x6a0c3c`) points at the track's file name
at +8, and the runner finds that entry through each AFS archive's own
directory. Track loops seek past
the entry's start, so they do not repeat the card. At the next Swap the runner
presents the card through the D3D8 adapter for 10 seconds and then subtracts
the held time from the guest clock. A new press of any pad button or mapped
key fades the card out early; a button still held from the fight must be
released first. In Kasumi's Story the track is first read
after the final KO's white flash, so the card plays just before the ending,
which carries the staff credits over it. **Dedication: Hide** on the launchers'
**GAMEPLAY** page or the game's **PC SETTINGS** page, or `--no-dedication-card`,
skips it.

`--story-finale` (runner and `run_game.py`) holds every live Story CPU at 1
life and sets the stage to 5 at the first CPU KO, so the game's own advance
loads the final fight. Addresses were measured from Kasumi's Story: mode
`0x87cfa0` (3 in Story), stage `0x8783ec` (0..6, Tengu last), and per side
(stride `0x94`) the human flag `0x87ae30` and 16-bit life `0x87ae54`. Setting
the stage during fight setup crashed in `0x120e0`. A scripted Kasumi run went
through one fight, the Tengu scenes and fight, the dedication card, the ending
with credits, the epilogue and the CG Gallery unlock without a stop. Other
characters' Story lengths are unverified.

On first boot the game installs `voice.afs`, `datahdd.afs` and `datahdd2.afs`
(about 700 MB) from `D:\doa2` to the `Z:` cache. `check_hdd_install`
(`0xf6cc0`) accepts a cached archive whose size matches the disc's (the host
reports no file times outside save profiles). Otherwise `hdd_install_thread`
(`0xf70c0`) streams it 32 KB at a time behind `g_hdd_install_gate`
(`0x8a9920`: 0 runs, 1 asks to pause, -1 is paused, 2 stops), and ADX init
holds the boot on a black screen until `voice.afs` is in; measured on this
runtime that alone took six minutes. ADX init busy-waits on the load while the
CRI file server (`cri_file_server_thread`, `0x2fc240`) runs at base priority
-2 (`cri_set_server_priorities`, `0x2fc4a0`), so it gets only the moment after
each vblank. The legal screen (`0xd92c0`, shown only while an install is
pending) waits a frame at a time and lets it run; skipping that screen since
`2d474b5` took the copy from about 1 MB/s to 60 KB/s. With the screen restored
and no cache, `voice.afs` installed in 23 s and the opening movie began about
70 s after launch, the rest installing behind it. `run_game.py` therefore copies the three
archives into `private/play-disc/.recomp-storage/partition5` before launch,
replacing any of the wrong size. They are copies, not hardlinks: the installer
reopens a stale archive with `CREATE_ALWAYS`.

Disc loads run on another CRI thread. `cri_main_server_thread` (`0x2fc630`)
waits for a vblank, then runs `stream_server_tick` (`0x3071f0`) through
`cri_adxt_middleware_callback` (`0x2fd990`), the only entry of server queue 4.
Each tick finishes the last ADXF block and asks for the next, at most 1 MB, so
a load took one frame per block however fast the disc. The file server's queue
6 (`0x300460`) holds only a movie worker and reads nothing. Offline,
`stream_middleware_tick` (`program_manual.c`) repeats the callback while guest
file reads complete, up to 32 times a vblank; the thread still sleeps in each
read, at its own priority. On the frame clock (netplay, SyncTest) it ticks
once, since the number of repeats would follow host timing.

The CRT remainder intrinsic at `0x336dfe` is replaced as a whole with native
`fmod`. It consumes the x87 divisor at ST(0) and dividend at ST(1), returns
one x87 result, and pops only the return address. This avoids unseeded
internal special-value dispatch branches such as `0x338e10`. Numeric results
include NaN for domain errors; guest CRT errno, math-error callbacks and
unmasked floating-point exceptions are not implemented by this seam.

`RCPSS` and `RSQRTSS` return Intel's estimate on every host: the result at
the middle of the interval that the operand's top 11 bits select, rounded to
12 fraction bits (`recomp_types.h`). The game's square root (`0x282ef0`, 230
call sites) and reciprocal square root (`0x282f50`) refine that estimate with
one Newton step, so its low bits reach fight positions. With the exact
quotient, the Tina and Bass attract demo left the console's path at the
cliff: Bass's ledge throw (motion 353) did not start, and the camera circled
until the demo timed out (issue #199). With the estimate the throw starts,
both fall to the lower level and the demo ends on Tina's win, as reported
from a console. The formula reproduces Bochs's tables for the two
instructions; it is not measured on the Xbox CPU.

## Graphics API contract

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
their own shape.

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
position; vertex programs keep their own lighting. On a scaled target a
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

On a window with HDR on, the SDL_GPU presenter's Vulkan driver presents
through an `HDR_EXTENDED_LINEAR` (scRGB) swapchain (`d3d_hdr_sdl.h`); the
other drivers, and Vulkan on an SDR window, keep the `SDR` one. The gate is
the driver and the window's HDR state, not the OS, so a Linux Vulkan window
that reports HDR switches too (untested). The picture,
overlay and every earlier pass still draw to an 8-bit image
(`HdrPresent::image`, at the swapchain's size); a last pass decodes it from
sRGB and multiplies by the window's SDR white level
(`SDL_PROP_WINDOW_SDR_WHITE_LEVEL_FLOAT`, as SDL's own renderer scales SDR
content), so the window shows SDR content at the user's SDR brightness.
Screenshots and frame dumps read the game's picture before this pass.
`SDL_EVENT_WINDOW_HDR_STATE_CHANGED` and `SDL_EVENT_WINDOW_DISPLAY_CHANGED`
re-read the state after the next present, so HDR toggled, the SDR brightness
slider and a move to another display follow; `RECOMP_D3D_HDR=0` keeps the SDR
swapchain. Why: measured with Windows Graphics Capture (the compositor's fp16
scRGB for the window), NVIDIA's Vulkan SDR swapchain was composed unlike a
Direct3D 11 or 12 window showing the same pixels, and not the same way twice:
a flat sRGB 0.5 came out as scRGB 0.40 in one run against 0.96 for Direct3D 12,
and the game's fight scene came out with a mean of 0.17 to 0.51 in the green channel
against 0.43, with a brightest value of 1.9 in one run and 12.5 in another. `PrintWindow` also reads such a window differently (up
to about 1.7x brighter than Direct3D 11). The scRGB swapchain composed
the same as Direct3D 11 and 12 in every run (flat grays and the game's fight
scene within 1%). Limits: only an HDR-on display with an NVIDIA driver was
tried; the HDR-off, AMD and Linux or macOS paths are unchanged code but unseen.
`PrintWindow` of a window on the scRGB swapchain reads about 1.8x brighter than
Direct3D 11's, because it treats scRGB 1.0 as SDR white; compare windows with
Graphics Capture, not `PrintWindow`. The overlay always draws on the 8-bit
image, whichever swapchain shows it, and its pipeline is made again when that
image's format changes (an SDR swapchain on another display may use another). The output is SDR content at SDR white, not HDR: there
is no extra range.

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

## Game tasks

Game logic runs as up to 24 XAPI fibers, resumed each frame by a task
scheduler. `fiber_adapter.c` replaces XAPI 5849 CreateFiber, DeleteFiber,
SwitchToFiber and ConvertThreadToFiber with Windows fibers, or
`fiber_switch_*.S` stack switches on Linux and macOS, ported from DOA3. 5849
keeps DOA3's 16-byte fiber object but moves the TLS slots:
the current fiber is TLS block +0xC and the converted main fiber +0x10.
Guest FS refers to the PCR block. The guest-thread scheduler saves and
restores each thread's current fiber. Without this binding, the tasks never
run and the game only clears frames.

Guest threads share one host thread, so `NtReadFile` on a handle without
write access reads on a host worker while the reading thread waits and the
scheduler runs the others (`recomp_kernel_wait_host`). A blocking read
otherwise stalls frames and audio for its whole length; from a Steam Deck
microSD card that was up to 1.4 s (issue #34). Handles with write access
still read in place. A read issued by the main game thread still pauses
frames until it finishes, as it would on hardware. Reads at the handle
cursor and close both wait until no read on that handle is in flight.

Stage Select also offers Tengu's boss stage (issue #117). Its list
(`stage_select_build_rows`, `0x1354a0`) writes one-byte entry numbers into
rows at `0xdf5f10`, indexing the 24-byte entries at `0x6e22b0`, and appends
Random; every other read goes through `0x135410`, `0x135510` and
`0x135580`, and a row's confirm through `0x1357f0`. `stage_select.c`
replaces those five and adds stage 18 (the Miyama his story fight loads)
before Random in the regular list, with the game's unused Miyama name (61)
and thumbnails (14, 36). Its entry sits in the reserved kernel page at
`0x03ff0c00`, since other data follows the table. The row list's only caller
(`0x1357a0`) passes list 1 (the retail 5-stage tag list) for a tag match and
for game mode 8, Live's Team Battle (session type 2, `0x2a8ab0`).
`stage_select_build_rows` now maps list 1 to the regular list (list 2), so
offline and online Tag and Team Battle offer all 21 retail stages plus Miyama
before Random. Miyama sends no stage state with the match settings (only
stages 9 and 55 do, `0x14c220`).

Ids 18, 27, 63, 64 and 65 are one stage group (`0x693370`) with identical data
and area descriptors. Stage Select's preview load (`0x12e720`) sets the stage
layout to 0 for all of them, as Story's ladder does for the only two it uses
(18 and 64). The game's own confirm handler (`0x1357f0`) already committed 27,
63 and 65 from 64 with X, Y and Left trigger plus A or Start, but retail never
offers 64, so that path was dead. D-pad Up (or left-stick up) on the Miyama
row now steps the entry's id through 18, 64, 63, 65 and back, and Down steps
the other way, playing the row
sound (`0xfed70`) and committing the new id to the preview through the call a
row change makes (`0x12f360`); after a confirm it does nothing. 27 showed a
black void in game, so it is left out of the cycle and X on the row does
nothing. All four share label 61 and thumbnails 14 and 36, so only the preview
changes. The entry's id bytes hold the pick, and it stays across visits to
the screen. Random's `row_stage(row, 0)` and the confirm take the current
variant; find-stage (`0x135580`), which the fallback match scene the joining
side runs (`0x132520`) uses, writes the peer's id back. Replays restore the
stage id itself (`0x136bb0`), so any variant replays without a row. Played in
game: the Up cycle, a fight on each variant, the X, Y and Left trigger picks,
the kept variant and Random; 27 was the black void.

A stage's id reaches the session's other players on a row change (`0x1393b0`
calls the broadcast, `0x293f00`) and on the online scene's post-confirm
countdown (`0x1318e0`); the joining side applies it in `0x132520` through
find-stage. Stepping a variant changes the id without moving the row, so before
the countdown runs the peer kept the season the cursor landed on and fought a
different one; issue #337 reported that desync. The step now broadcasts the new
id itself, under the row-change path's guard (an online select and a local
side). Two runners in a Live single battle repeated the test: the joining side
moved to The Miyama, pressed Up and confirmed with A, and the other side, which
took no input, showed the same stepped variant; both fought on autumn Miyama
and their guest RAM matched through frame 600. In a separate timer-stage run, a pick left
to the timer after a cursor move failed the frame-30 check for a separate
reason, with or without this change: each pad's key-repeat latch (`+0x28` of
its `g_pad_state` record) kept that side's last frontend press. Clearing it at
session start is a separate change. The variant is still a stage id the
game already carries and the entry sits in the kernel page that rollback
restores, so both sides need this build, which netplay's build check already
requires.

The same Up/Down pair on The Aerial Gardens row steps its id between 15
(day) and 1 (night), and on The Great Opera row between 10 (on fire) and 11
(calm). Those rows keep their ids in kernel-page copies at `0x03ff0c50` and
`0x03ff0c68`, so the game's stage table is not written and rollback restores
the pick; a copy is seeded from the retail table the first time anything reads
it, so a lookup before the grid opens (a remembered stage restored at boot)
still sees the row's retail ids. All four variant rows work online as well as
offline: online grid setup resets Aerial Gardens, Great Opera and White Storm
to their retail defaults so offline picks never leak into online sync, both
fighters run `0x1357f0` in lockstep during `0x1318e0`, and `0x293f00` packs
White Storm's two-bit variant into bits 8..9 of the 32-bit stage word sent in
msg08 subtype `0xc` so spectators (`0x132520`) unpack it via `0x135580` and
mask it back to stage 0 in `0x12f360`. That row steps four combinations of the
storm flag at `0x6fe9d0`, the same u32 its own confirm sets from X, and the
Koku An snowman that stage 0's init (`0x1a9720`) otherwise rolls at 1/16
through `0x6ffa0c` (`-1` random, `0` none, `1` snowman, `2` broken): bit 0 of
the choice byte is snowing and bit 1 is the snowman. The choice lives at
`0x03ff0c40` (with an online-active flag at `0x03ff0c41`), and the game's
A/Start confirm is re-applied afterward so it keeps the Up/Down choice instead
of clearing it (X sets the snowing, no-snowman choice). Stage 0 keeps its stage
id when stepped, so `stage_preview_load` never reloads it for the new weather
or snowman; the step also writes stage 0's live storm flag at `0x6fe9d8` (the
value its init, `0x1a3eb0`, derives from `0x6fe9d0`) and its live object mode
at `0xe28658` (the value `0x1a9720` derives from `0x6ffa0c`) so the running
preview's fog, snowfall and snowman follow the choice. Online, `0x1a3eb0` and
`0x1a9720` apply the confirmed choice whenever `0x03ff0c41` is set, including
after spectator/replay rewind calls from `0x1a9f00`, while leaving Random online
matches clear with no snowman so `_rand()` is never consulted online. Opening
the grid or moving to another row clears `0x03ff0c41` and restores `0x6ffa0c`
to `-1`. The alt ids, White Storm flags, online broadcast/spectator unpacking,
and stage 0 init overrides are covered by `stage_select_test.c`.

When PC SETTINGS' **Remember Picks** row is enabled (off by default, saved as
`rememberPicks` in `private/launcher.json`), Character Select starts each pad on
that pad's last confirmed character and costume (`select_memory.cpp`).
`select_init_new_match` (`0x1203f0`) calls `select_player_reset` (`0x11ee20`)
with `0xff` for each pad's default; the replacement keeps the game's own
preference for an unknown pad but moves the grid cursor and character to the
remembered pick, and `select_confirm_character` (`0x122fa0`) records each
confirmed pick. The costume list confirms through it
(`select_state_choose_costume`, `0x123e90`), so the group is final there and
backing out of the list is never recorded; Random and locked slots, sides with
no human pad (`0x8a56d4`), and opposing CPU picks in Sparring or 1P VS CPU
(`select_get_pick_slot_index`, `0x11eff0`) are not recorded either. Both costume
routines take the record's side (`+0x18`), not its index.
`select_setup_new_match` (`0x121650`) clears each record's per-character costume
group array right after `select_init_new_match`, so its wrapper restores the
remembered group before `select_state_apply_preset_picks` (`0x11f830`) loads the
3D preview and before the costume list opens, keeping both on the remembered
costume without jumping from costume 0. The unlocked group count is checked
first, so an earned-only profile never preselects a locked costume. Every
offline mode that opens Character Select is covered; the code does not look at
the game mode. Stage Select's grid open (`0x1357a0`, `stage_select.c`) defaults to Random (the
last row of the active list) in every mode, offline and online, unless Remember
Picks supplies a listed remembered stage offline (a Miyama or alt variant also
becomes the variant that row shows); it also clears `g_frontend_selection_invalid`
(`0xdf5812`) on entry. Because the interactive Stage Select enters (`0x139660`,
`0x131720`, `0x132fd0`) and the online retry timeout (`0x1330e0`) pass the
current row's stage straight into `stage_preview_request` (`0x12f360`), which
would queue `0xff` for `stage_preview_task` (`0x12eb70`) and wedge it once both
stage slots hold stages, `stage_select.c` skips `0xff` preview requests and sets
`0xdf5812` only on the online retry timeout (return address `0x1331cb`; a
second player's interactive enter still runs after `0xdf57ce` is set), while
`stage_select_confirm_input` records the confirmed stage. The Random default and `0xff` preview skip have so far been
exercised only by the `recomp-runtime-stage-select` unit test and have not yet
been played through in a live game build (offline or online). The picks live in
`private/last-picks.json`, not `launcher.json`, because the launchers rewrite
that file with only their own keys. Every select-memory hook stands down while
`frontend_online_select_enabled` (`0x134550`, an identical copy of the `0xcfa20`
above) is true, and the runner turns the feature off for rollback and SyncTest
sessions, so Live selection and fight state keep the game's own values.

Stage Select's 2D renderer (`0x12c880`) is replaced unless **Stage Select** is
**Original** (`classicStageSelect` in `private/launcher.json`) or
`RECOMP_STAGE_SELECT=classic`, which outranks it: `stage_select.c` publishes a snapshot and
`overlay_stage_select_draw.cpp` draws it on the window with Dear ImGui. The
default Wide Hero layout keeps the game's Up and Down for variants, and steps
Left and Right in `0x12a480` itself so a held direction moves 12 stages a second
(the game's 15-frame repeat gives 4); `shattered` replaces both. Online, both
sides run each other's pad, so every layout keeps the game's input and
`shattered` draws as Wide Hero. The variant pill shows only with
Original, as the other layouts list the variants themselves. The card
samples the presented picture, and only once `0xdf5c68` is `0xff` (no load
waiting, `stage_preview_ready`, `0x12e710`) and `0xdf5c67` (the stage last
loaded) is the row's id; until then it is an open frame. Random shows its die,
and offline `stage_random_tour` requests a stage of the list for the scene behind
it 300 frames after the last one loaded, as a cursor move would. That is only a
backdrop: confirming Random runs `stage_select_pick_random` (`0x135700`), which
draws its own stage and waits for `stage_preview_ready`.
Direct3D 11 copies the window's buffer for this, as swap chain buffers cannot be
sampled. The replaced renderer also set `0xdf5ce4` when the online countdown ran
out, so the hook does. Someone online who is not choosing still gets the game's
own renderer. Played offline with both renderers: Versus at 4:3, 16:9 and 21:9,
Sparring's tag list, and Miyama's four variants, which are 18 dark red, 64
autumn, 63 spring and 65 winter. The online path has only its unit test.

Modes that pick stages without Stage Select read fixed lists, so Miyama and
the full 22-stage pool are wired into those too. Time Attack (game mode 4)
fills one stage per opponent from the 20 stages at `0x692ba4`
(`battle_fill_random_stages`, `0xc7fd0`, cdecl list and count); a pick in a
stage group becomes a random member of that group. The fill now gets that pool
plus 18, with the Miyama group narrowed to 18, 64, 63 and 65 only while it
runs, so 27 never comes up. Tag Time Attack (`0xc7770`) and Team Battle
(`0xc7410`), both reached via `0xcced0`, shuffle five stages inline from the
five-stage list; `stage_select.c` refills their five-bout course from the
22-stage pool once when a new course starts (`0x8783ec == 0` and
`0x8a3924 == 1`). `battle_pick_next_stage` (`0xc7c80`) steps rematches through
the 21 stages at `0x692bd0` (`g_stage_rotation_index`, `0x8783b5`) or the five
tag stages (`0x692bc8`, via `0x87d3ec` in Tag and `0x87d48c` in Team Battle),
or draws one at random through `rand_below` (`0xc4410`, `rand() % EAX`, from
`0xc7e86`, `0xc447e`, `0xc7ce2`, `0xc7dfc` and `0xc44ab`). Singles rematches
append Miyama after the 21st stage; Tag and Team Battle keep their native
`0..4` indices in range for other readers while tracking separate 22-stage
cursors in the reserved kernel page (`0x03ff0c1a`, `0x03ff0c1b`, cleared by
`0xc60b0`), and all five random draws pick from all 22 stages (using the
Miyama row's current variant) before `0xc7c80` substitutes the chosen stage.
For fixed-stage rematches outside Battle Record (`0xf`/`0x10`) and
single-player Story (`mode == 3`, `players == 0`), `stage_pick_next` also
restores `g_initial_stage` (`0x8a3a16`) when retail returns its two-slot
lower-tier partner (`0x695978[initial] == stage`), matching singles (`0xc7e78`)
so Tag and Team Battle rematches on two-tier stages (`0/3`, `1/26`, `8/33`,
`12/13`, `15/16`, `21/30`) restart on the upper tier rather than the prior
lower tier (which also misplaced Bass+Tina's tag intro on Crimson `13`).
The pending step, draw result, Tag/Team cursors and pool copy sit in the
reserved kernel page (`0x03ff0c18..0x03ff0c3f`), so rollback restores them.
Survival always uses stage 9 and Story keeps its ladder.

Running non-tag stages in Tag and Team Battle also hits seven engine limits
that `tag_stage.c` handles:

- **Reserve fighter banks and optional stage actors (`0xc5650`, `0x1747f0`,
  `0x21f220`)**. Stages 24, 52 and 57 have entries in the optional stage actor
  table at `0x693350`. The loader can replace the inactive partner's model and
  motions with a background actor's, and stage 24's (`0x1747f0`) and stage
  57's (`0x21f220`) stage-actor updates share the third actor slot
  (`g_tag_actor`, `0x8a8c78`) and clear it through `0xee020` on phase cuts
  (`g_stage_context+0x87`, e.g. intro and victory starts), view-cone culls,
  and missing `0xc5710` lookups. Tag and Team Battle skip both the load and
  those two updates, leaving the bank and `g_tag_actor` to the selected
  partner. Singles still load and update the stage actors.
- **Two-tier partner slot preservation (`0xc5d40`):** Online fight setup
  (`0xce2d2`) and Battle Record (`0x13cc20`) call `0xc5d40` to borrow a 6 MiB
  scratch buffer. Because four-bank modes use all four fighter slots, retail
  evicts and repurposes stage slot `g_stage_slot ^ 1`, which hangs `0xc91e0`
  if a fighter falls to a two-slot partner stage (`0/3`, `1/26`, `8/33`,
  `12/13`, `15/16`, `21/30`). For Tag and Team Battle on any stage with a
  partner marker (`0x695978[stage] != 0xff`), `0xc5d40` returns a dedicated
  6 MiB host region at `XBOX_STAGE_SCRATCH_BASE` (`0x08000000`, right after
  guest RAM in the runner's fixed host window and registered in `runner.cpp`
  without disabling `recomp_fast_ram` in `runtime.c`). `d3d_texture_model.c`,
  `d3d8_resource_adapter.c` and `d3d8_draw_adapter.c` preserve and bounds-check
  textures/palettes in that range so banks 8 and 9 render from it directly.
- **Tag-in entry fallback (`0x10bc40`).** The five retail Tag stages
  (`9`, `51`, `54`, `55`, `56`) keep their authored jump-in points in `0x6ad790`.
  Other stages use the game's nearest wall. If no wall is found or its
  height puts the entry at or below the landing or more than six units above
  it, the partner jumps from three units up and two units beyond the landing,
  away from the opponent. Returning a point
  lets `0x10e6a0` start move `0x35`. During that move `0x10e910` clears both
  pending actions before `0x115eb0` can process a second tag (`0xc4`).
- **Third-actor tier shift (`0x102dc0`):** When a fall shifts/rotates both
  active fighters, the wrapper recovers the common rigid transform from side 0
  and applies it to an active third tag actor (`0x8a8c78`) and its stream
  pose (`0x8a9454`).
- **KO fall-before-partner-entry gate (`0x10a9c0`, `0x1027b0`, `0x10e830`):**
  On non-retail tag stages, `tag_swap_fighters_ready` (`0x10a9c0`) waits while
  a stage fall is active (`0x87d225 != 0`, `0xdf38c4 != -1`, or either side's
  fall-airborne byte `0x87ae84`/`0x87af18 != 0`), without blocking on
  `0xdf3bf0` alone (which stays set on non-fall danger-wall KOs). Otherwise a
  KO'd fighter thrown off a slope or cliff swaps mid-fall, stranding
  `FALL_STATE == 1` and `FALL_PHASE == 3` so attacks stay wiped to `0xffff`
  and Time Up locks round end and the Start menu. In phase 3, `0x1027b0` also
  settles a KO'd fighter left on the upper tier once the fallen side reaches
  danger state `2`, and `0x10e830` clears `0xdf3c6c[side]` before `0x10e6a0`
  queries floor height.
- **Tag-throw drop handling (`0x1027b0`, `0xf0740`, `0xf1c00`):** On non-slope
  drops in Tag, `ledge_fall_follow_check` (`0x1027b0`) waits while a tag-throw
  swap (`0xdf3c34[side]`) is still pending so `0x10e0f0 -> 0xf1c00` does not
  copy a jump-down move (`0x33`/`0x34`/`0x37`) into `TAG_ACTOR` (`0x8a8c78`),
  which lacks a landing handler and stays frozen while blocking future swaps.
  `0xf0740` preserves `TAG_ACTOR.y` while `FALL_STATE == 1` and its side has
  not landed (`danger != 2`), and `0xf1c00` clears stale `TAG_ACTOR` flags
  (such as `0x20`) before the swap and drops any outgoing fall/jump-down,
  active-fall danger, or frame-0 actor (resetting mid-jump flags if the partner was
  placed back on the upper tier).
- **Tag KO replay (`0xe6af0`) and spectator stream (`0xff5e0` / `0x1000b0`):**
  KO replay restores `g_stage_slot`, area (`0x87d570`), previous area
  (`0x87d571`) and fall state (`0x87d225`) in Tag as singles does, disabling
  interpolation across tier boundaries. For online spectators on non-retail
  tag stages, `0xff5e0` / `0x1000b0` pack the game's 3-byte singles stage
  state (`0x100230` / `0x100310`) into the 77-byte frame without changing wire
  size — flagging bit 7 of tail byte 11 and storing the 3 bytes in unused
  partner relative position bytes (`+3..+5`) when no partner is on screen, or
  in the low 4 mantissa bits of the six spectator fighter xyz floats during an
  active tag swap.

Time Attack (singles) was played with an earlier build; the expanded Tag and
Team Battle stage lists, rotations, five-bout courses, two-tier transition,
KO replay rewind and spectator stream codec have been verified in unit tests
(`recomp-runtime-stage-select`, `recomp-runtime-tag-stage`,
`recomp-runtime-d3d8-draw-adapter`, `recomp-runtime-kernel`) and lifted-code
probes, and have not yet been played through in a full live Tag or Team match.

Every costume and character is offered. The game data pointer at `0x87cfa8`
(observed `0x7feae0`) points 0xf200 into the active profile's 0x12118-byte
save slot and holds one costume byte per character at +0x2ed8, in the
15-character order from `0x6959dc` mapped through `0x6959c0`. New saves start
at 2; the select screen (`0x11e410`) shows `min(byte, count)` with counts from
`0x6e0f08`. Characters 0x11, 0x18 and 0x15 need the flags at +0x2ed2, +0x2ed3
and +0x2ed4 (`0x11e5f0`). The main menu list (`0x134330`) hides the item
collection (mode 0xb) until +0x2ed5 is set and CG Gallery (0x17) until +0x2ed6
is; the game sets them only after a fight, from earned values. After each Swap,
`unlock_profile.c` records the live profile's 20 values as earned, then sets
each costume byte to its count, the character flags and +0x2ed6 to 1 and
+0x2ed5 to 3. The records sit in the reserved kernel page at
`0x03ff0d00` (eight of 0x20 bytes), so rollback restores them. Every slot
save goes through `0x21b50` or `0x21bb0` and every load through `0x21d90` or
`0x21de0` (cdecl name, slot); the saves write the earned values and unlock
again, and the loads drop the records of the slot they replace. The award
entry `0xdc840` (costumes through `0xdc640` and `0xdc090`, flags through
`0xdc100`) runs on the earned values, so awards and their notices still
happen and are kept. A record whose profile no longer holds the unlocked
values is taken as rewritten and recorded again. Unlocks at +0x2ee7 to
+0x2eeb (`0xdc4c0`) cover other content and are not touched.
`--no-unlock-all` (runner and `run_game.py`) and the launchers' **Unlocks: Earn**
(`unlockAll` in `launcher.json`) turn it off: each recorded profile still
holding the unlocked values gets its earned values back, so unlocks come only
from the game's own award paths. Profiles saved by earlier builds keep the
unlocks those builds saved.

With `RECOMP_RANDOM_CPU_COSTUMES=1` (the launchers' **CPU Costumes: Random**,
issue #116), `cpu_costume.c` wraps `battle_get_fighter_costume` (`0xc6b00`,
cdecl character and opponent index). In Story, Time Attack, Survival and Team
(battle modes 3, 4, 6, 7) a plain pick, the character's first costume group or
the second when the player wears the first, becomes a random unlocked group
(`0x11e410`), skipping one that matches the player's costume (`0xc5490`).
Other callers ask again during a run, so the pick hashes a per-boot seed with
the run's opponent lists (`0x8a3a08`, `0x8a3a24`), the character and the
index. Story's scenes read the per-opponent array (`0x8a393c`) through
`battle_find_opponent_costume` (`0xc3ee0`, from the scene scripts' costume
opcodes at `0x66ac0`), often before the fight asks, so that lookup is wrapped
too: it finds the character's bout, makes the same pick and writes it back to
the array, as the fight's hook does, and the scenes and the fight show the
same costume. Story's own picks stay. Netplay and SyncTest boots
leave it off, and so does a logon to DOA ONLINE until the player leaves.
The hook is routed whenever it may be wanted and checks the setting itself,
so PC Settings can switch it while the game runs.

Versus takes one controller too, against the CPU (`vs_cpu.c`, issue #116).
Retail greys Versus out with fewer than two pads (`0x134570` sets frontend
mode 5's slot at `0xdf5d70` from the pads connected) and its Normal/Tag
confirm (`0x1389f0`) refuses one pad. Sparring (frontend mode 6, game mode 9)
already lets one pad pick both fighters, and its partner side has no human
flag (`0x87ae30`, side blocks `0x94` apart; only `0xd8f60` sets it, per joined
pad), so the fight runs that side on the CPU. With one pad and Normal chosen,
Versus confirms as Sparring; the character and stage selects are Sparring's
under Versus's banner (`0xa3ee0`, a draw callback that switches on the
frontend mode `0xdf57b4`: sprite `0x70025` for Versus, `0x70027` for
Sparring). The frontend's hand-off (`0xd87c0`, which copies game mode
`0x878392` to the battle's `0x87cfa0`) gets game mode 5 back, so the fight
keeps Versus's rounds, time and win tally. The hand-off sets the player flag
`0x8783a8` to 0 for one human, and with 0 the round's end runs the arcade
ladder, so it is set to Versus's 1. The game then leaves the CPU level (`0x87d0d4`) alone, and
`battle_reset_match_state` leaves `g_battle_opponent_index` (`0x8783ec`) at 0,
which `cpu_ai_task` (`0x120e0`) reads each frame to pick the `0x1b`-byte AI
parameter row under `g_battle_difficulty` (1 in Versus, matching Sparring and
COM Battle). PC SETTINGS' **Versus CPU** row (`Options` or `Level 1`–`Level 8`,
saved as `versusCpuLevel` in `private/launcher.json`; default `Options`) picks
the level (`0`–`7`): `Options` reads Story's level table (`0x692438`, 11 bouts
per difficulty) at the Options difficulty and the fifth bout (1, 5, 6 and 7
from Easy to Very Hard), and `Level 1`–`Level 8` set levels 0–7 directly. Both
`0x87d0d4` and `0x8783ec` are written together, matching
`battle_set_cpu_level_setting` (`0xc6010`) and Sparring's COM Lv. 1–8
(`0x28ad20`). Quick Settings changes update both live during a paused offline
Versus vs CPU match, AGAIN re-applies them, returning to the main menu or
Normal/Tag clears `0x8783ec` to 0, and DOA ONLINE leaves the hooks inactive. After a fight, CHARACTER enters the character select
(`0x138e10`) as Sparring again. AGAIN restarts the fight without the frontend:
the post-match menu resets `0x8783a8` to 0 for one human and calls `0x121580`,
which wipes any non-human side's picks when its human-side bitmask (`0x87cfb0`)
lacks that side (for Team Battle's CPU team) before calling `0x137530` to
re-roll Random-flagged slots (`0xe0c664`). Wrapping `0x121580` to restore
`0x8783a8` to 1 and temporarily set `0x87cfb0 = 3` is meant to match two-player
Versus so fixed picks stay, Random picks re-roll, and the fight setup stays on
Versus's path without calling `0xc6690`. Tag (issue #509) confirms as
Watch instead (frontend mode 8, game mode 12), because Sparring's tag select
picks three fighters (`select_init_new_match`, `0x1203f0`, limits 2 and 1 for
game mode 10) and Watch's lets one pad pick all four (limits 2 and 2; the pad
is done at their sum, `0x1202f0`). `frontend_selection_copy_to_side_setup`
(`0x136370`) clears both human flags for frontend mode 8, so the hand-off sets
the flag again for each side a pad joined (`0x8a56d4`). The Tag path is checked
only by the synthetic `vs_cpu` test and static reading; it has not been played.
The menu's help line for
Versus is the runner's own (`menu_quit.c`). Played with one scripted pad
(before the `0x121580` rematch wrap): the menu, Normal, both picks, stage
select, CPU fights, AGAIN, CHARACTER, Back to the main menu, and Sparring
unchanged. The `0x121580` rematch wrap and Random re-roll are checked only by
the synthetic `vs_cpu` test and have not been played in a live build; two-pad
Versus, Tag, MAIN MENU from the post-match menu and a human win were not
played.

Christie plays from the player's DOA3 disc (`christie.c`,
`tools/import_christie.py`). DOA2U's executable is DOA3's roster with Hitomi
added: character `0x14` has a name, a Character Select template row and icon,
and two DOA3-format costumes on the disc, but `select_build_grid_tables`
(`0x11e640`) leaves her out and her file row (`0x693b50`) is Kasumi's. The
importer converts her DOA3 BIN and MOT (`tools/christie_bank.py`: move rows,
reaction ids and command byte-code renumbered, the hold table halved) and
all five of her DOA3 costumes (`tools/christie_model.py`: C1, C2 and C2 alt from
DOA3's `loadfile.afs` indices 763/768/773 as `cos00`..`cos02`, plus C3 and C3
alt from DOA2U's disc as `cos03`..`cos04`, rewritten into DOA2U's object layout,
CAT script, turned limb bones, shin cloth grids, and face/chest/hand morphs)
into `private/christie`,
and accepts only results that hash to the files that were played. Random
fighter selection is bound to **LT** (`0x4000`, **L2** / keyboard **E**) in
`select_state_choose_character` (`0x123760`), invoking `0x122fa0` on the
stock Random row while keeping the grid at 2×8 so Christie replaces Random's
slot directly without needing a third row or legend drop (on older imports
without `dummy.bin`, Sparring dummy navigation and `0x137530`/`0x137750`
random rolls skip her in-place). Only if a non-Random grid ever appends an
extra 17th slot does the Select/Back legend draw 12 px lower (`0xa0b70`,
kind 2 `0x67b4b0`, height + 12 in `frontend_match_update`). It serves her files under file ids from `0x7f00`
through `file_queue_start_read` (`0xd6f60`), with no archive changed; the
comment in `christie.c` has each table and limit. Tag Select's partner line
(`0x129f00`, `0x12a100`, `0x12ec80`) resolves her name cleanly despite icon 15.
All three launchers (`tools/launcher.cs`, `tools/launcher_sdl.cpp`,
`tools/launcher_macos.swift`) import Christie together with DOA3's soundtrack
and costumes through **Game > Import Disc** (and reuse any remembered DOA4
disc, or add slope throws when a DOA4 disc is imported). Played with a scripted pad
in Versus against the CPU: both picks, Stage Select, rounds, a KO replay and
the next round, with no runtime stop. Still omitted: Story mode. Her only pair
tag throws are with Helena, as in DOA3; other partners get the generic one. Her Pause Command List and Sparring
Exercise list are converted from DOA3 (`0x26c6c0` Japan / `0x26d0c0` Europe,
identical) into `command_list.bin` (`christie_tables.command_list`): 7 pages
(omitting DOA3's Brad Wong stance page 3), UTF-16LE English/Japanese names and
inputs, `4F -> 6F` on her Mid and Anti-air Kick Holds (`sit` `0x0e`/`0x14`),
DOA3 `X!` analog markers converted to DOA2U `強X` (`0x2903b0`), situation codes
remapped (`0x36 -> 0x31` crouching, `0x31 -> 0x39` running with DOA3's 6-language
"While running" label from `0x21c77c` Japan / `0x21d0bc` Europe stored in the v2
header), backwards `0xffff`-prefixed Exercise move sequences renumbered to DOA2U
moves, and her 5 removed `2P+K`/`8P+K` Jakeiho sidestep entries dropped while
keeping her ground-attack `8P+K` (`sit 0x0a`); `christie.c` relocates
`command_list.bin` in runner memory and swaps it into stat slot 0
(`0x447950`/`0x44798c`/`0x4479c8`/`0x447914`) while Pause Command List and
Exercise functions (`0x28b3a0`, `0x28b4c0`, `0x28b590`, `0x28b760`, `0x28b8f0`,
`0x28d3c0`, `0x28d580`, `0x28d960`) run for her, and `0x28cf30` swaps her
running situation strings over text id `0x3d2` (`0x670bb8`) for `sit 0x39`. Her hit slots also name 12 common reaction records that DOA2U
dropped with their motions: two guard breaks, ground knockdowns and airborne
slams. `REACTION_OVERRIDES` in `import_christie.py` gives each hit-slot column
the DOA2U reaction Team Ninja used for the shared fighters, so a guarded 4P+K,
3P+KK or 7P is a normal mid block. Kept as DOA3's, a 4P+K victim could freeze
upright in midair. The importer can still add dropped records after her own in
section 8 (`motion_record_for_fighter`, `0x109910`, has no upper bound) and
their motions and scripts to the copies of DOA2U's common motions (`comon.mot`,
file id 2, `christie_bank.common_motions`) and move scripts (`anime_cm.bin`,
file id 1, `christie_bank.common_scripts`) that `christie.c` serves, but none
is needed now.
DOA3 common reaction `0x1d5` (`mot 0x2212`) differs from DOA2U `0x1b5` only in
its byte-2 end-table entry (`0xc9` vs `0x9a`); `reaction_map` matches it to
`0x1b5` rather than copying `0xc9`, which in DOA2U indexes `(0, 0x16e)` and
would run the victim's own move `0x16e` after airborne hits.
An 0.8.0 or 0.8.1 import that is not refreshed still plays the airborne slams
`0x2257`, `0x227a` and `0x227b`: `motion_script_start` (`0xe00d0`) starts a
10-frame height blend (`0x8a6d88`) for them, and `fighter_motion_pose_sample`
(`0xe3df0`) lowers the victim from `0x8a6cfc[side]`. DOA2U dropped DOA3's
per-frame write (`0x990f0` -> `0x5cbc40`) of `pelvis_y - floor_y(x, z)`, so
`christie.c` restores it after `fighter_timers_update` (`0xe6090`).
`motion_common_relocate` (`0xd33a0`) skips a record it has
moved, so the added ones can follow the disc's. The copy is `0x12ec88`
bytes with none added, inside the `0x130000` that
`fighter_bank_memory_alloc` (`0xd8500`) gives `g_common_motion_data`
(`0x87cfc4`); added motions can pass that, so `christie.c` grows the buffer to
`0x140000` at the guest heap's end, or moves it, and serves the copy as file
id 2. DOA3's command op `0x16` tests the move before the current
one, in six of her commands (her running 2K slide among them). DOA2U keeps
that move per side (`g_command_previous_move`, `0x7caa2c`, written at
`0x12682`) but no op reads it, so the importer writes op `0x13`
(`command_op_own_move_is`, `0x1a5b0`, which no DOA2U fighter's records use)
with bit `0x8000` on the move, and `christie.c` tests the previous move for
that bit. DOA3 folds its mid punch and mid kick holds together (Japan
`0xaf580`), so her 4F also catches mid kicks; DOA2U does not (`0x109d80`) and
gives every fighter a 6F record for the mid kick hold (move `0x70`). The
importer adds a 6F like her 4F (`0x6f`) to each command group that has it.
A fighter's anti-air holds are a u16 per character in
`g_anti_air_punch_hold_moves` (`0x6ac8bc`) and `g_anti_air_kick_hold_moves`
(`0x6ac8f0`); hers are `0xffff`, so her holds against a jump played the
generic evade. `christie.c` writes her DOA3 ones (Japan `0x2d3008` and
`0x2d303c`: `0x18a` and `0x18e`, DOA2U `0x17d` and `0x181`). DOA2U's higher hold
damage lives in section 7's per-hold damage lists (`0x109620`/`0x10ce60`) rather
than an engine multiplier, so `christie_bank.scale_hold_damage` patches her
eight active `sec7` rows (`4..11`: standard holds plus both anti-air holds) in
place to match Hitomi's official DOA3-to-DOA2U conversion (`45 -> 58`,
`[20, 25] -> [28, 30]`, and low punch `[20, 10] -> [30, 15]`, leaving generic
rows `0..3` untouched). `christie_bank.patch_6fk` also tunes her `6F+K`
(`Ren-Ken-Kyaku`, moves `0x127`/`0x128`, motion `0xed`): it replaces Hit 1's
front standing stumble reactions (`0x80`/`0x84`) with `0x40` (in-place critical
stun so Hit 2 connects consistently with stock hitboxes), drops `op 0x28(0xb4)`,
and changes `op 0x45(0xb4, 0xa)` to `(0, 0xa)` so she ends front-facing;
`pose_sample` (`0x000e3df0`) in `christie.c` smoothsteps an extra 180° across
frames `24..44` (calling `0x000dfbd0` / `0x000dcbc0` with facing-sign mirroring)
and holds it through frame 47 so she finishes the spin as both feet plant with
zero crouch/standup slide. A reaction
record's byte 12 names the launch it throws the victim on:
a 12-byte row `{s32 angle, f32 speed, u8 drag row}` (`0xf35d0`, `0xf4be0`,
`0xf5ad0`). DOA2U has `0x92` rows at `0x69dd08`; DOA3 (Japan `0x2d95a0`,
Europe `0x2d9fa0`) has the same rows and more after them. Seven of her custom
reactions named rows `0x91` to `0xa3`, which in DOA2U read what follows the
table. A victim hit on a stun by her move `0x126` (a stunned fighter, class
8, takes the counter-hit reaction) hung in the air; juggles by `0x76`,
`0x7d`, `0xfe`, `0x12d` and `0x138` to `0x13a` read such rows too. The importer gives each matching row its
DOA2U index and exports the four missing DOA3 rows into `launches.bin`
(`christie_bank.launch_map`, indices `0xd6..0xd9`). During the three launch
readers (`0xf35d0`, `0xf4be0`, `0xf5ad0`), `christie.c` temporarily places those
four exact rows into the zero-filled slice at `0x69dd08 + 0xd6 * 12` and
restores it on return, keeping DOA3's exact trajectories for all seven custom
launch reactions. A hit slot's word at `+0x1c` is the fighter's move that an
attack which hit goes on to when it ends (`fighter_hit_followup_move`,
`0x1097e0`, for `fighter_motion_end_pick_next`, `0x113350`; `0xffff` none),
and the importer renumbers it with her other moves. Left as DOA3's row, her
236KK's second kick (move `0x11f`) went on to her attack `0xf1`, a third hit,
instead of its landing `0xe4`. A move row's byte 2 picks the move it ends in
when nothing else follows: an entry `{u16 kind, u16 move}` of a table
(`fighter_command_to_motion`, `0x10eff0`; DOA2U `0x6b23a0`, DOA3 Japan
`0x2cbfd0`) whose entries past `0xb9` serve each game's own fighters. Left as
DOA3's, her 236KK's second kick ended in her move `0x167` instead of `0xe5`
(DOA2U's entry `0x2d`, which the importer writes), and her 4P+K charge
(`0x116`, entry `0xd0`) in her throw motion `0x16a`. The importer writes entry
0, standing, as DOA2U does for Hitomi's charge (`0x144`); the charge's own
script still goes on to its strike `0x117`. For an 0.8.x import, whose entry is
still `0xd0`, `christie.c` turns that `0x16a` into the strike. DOA2U's slope throws are edge throws: near a drop (a stage
wall of type `0x21`, such as the Great Wall's and the Shrine's stairs) a basic
throw, move `0x7f`, becomes the move a row of `g_ledge_throw_table`
(`0x4417f0`: 28-byte rows `{u16 character, u16 trigger, u16 throw, u16 fall,
land and follow-up, f32 probe, f32 placement, f32 side offset, u8}`, two per
character, 30 rows) names, and the victim that move + 1
(`fighter_ledge_throw_try`, `0x10bec0`). A probe of -1.5 finds a drop behind
the thrower and +3.0 one behind the victim; the victim is placed the
placement's distance from it. Nine fighters use one move pair per row: the
victim's ends in entry `0xba`, and `ledge_fall_motion_check` (`0x10ebe0`) sets
its danger flag so it falls over the edge. DOA3 has no such table. DOA4 does
have her 4-phase ride-down and sheer-drop slope throws (rows `0x233`..`0x23a`
and `0x23d`..`0x23e` of its big-endian `anm.afs/gokei.bin` and 10 motions
`0x1e6`..`0x1e7` and `0x1ec`..`0x1f3` of `mot.afs/gokei.mot`, which use the
same 44-channel Hermite format swapped to little-endian). Passing
`--doa4 <doa4_iso_or_folder>` to `tools/import_christie.py` appends those 10
rows, 5 `sec6` damage rows, 10 translated `sec21` scripts (stripping DOA4-only
ops `0x91`/`0x89` and remapping sound cues), and 10 spliced motions to her
converted bank and emits `edges.bin` (two 28-byte 4-phase rows with
`probe=-1.5/+3.0`, `place=1.75/2.80`, `side=1.50`). `christie.c` loads
`edges.bin` optionally, swaps her two rows into `g_ledge_throw_table` only
while she is the thrower in `0x10bec0`/`0x10ba60`/`0x10ebe0` (leaving Zack's
rows at slots 0..1 intact when he throws her), chains `e1/e2 -> fall -> land`
(and `+1` for the victim) in `0x10eff0`, extends DOA4's -6.03 m `fup` drop by
-11.82 m across frames 25..51 in `fighter_motion_pose_sample` (`0xe3df0`) to
match The White Storm's 17.85 m cliff, appends cloned DOA2U stage-specific
Camera A (above-slope chase) rows (Tina's `0x168` for `e1`, Jann Lee's `0x144`
plus Tina's remaining `0x16a` stages for `e2`, skipping Camera B's low
bottom-of-slope rows that sit behind the crest for her larger `place`, and
cloning their scripts/streams to raise the slope-ride `TGT` by `+0.80 m` and
`EYE` by `+0.40 m` from the slope cut onward for her upright surfing stance) to
her `g_character_move_camera_lists` entry, hooks `0x2f120`/`0x2f2e0` so The White
Storm's lower ice cavern (stage 3) plays Tengu's 27f/60f fall camera (`0x74`)
for her ride-down throw instead of skipping `0x14 > 0x11`, and folds
`edges.bin` into the netplay digest. Without `--doa4`, no `edges.bin` is written
and she safely performs her
normal `5T` near drops. Her fights write no profile
statistics, unlocks or replays. Her local ranking records are separate. Her slot is listed in every
frontend mode with a Character Select but Story (1 to 6, 8 and DOA ONLINE's
`0x12`), Tag included. In a tag match `fighter_motion_load_step`
(`0xd50d0`) loads a motion patch per pair after the MOT (file id
`0x693518[partner + 15 * own]` by stat index, at the MOT's base plus
`g_tag_motion_patch_offset[own]`). Hers would be Zack's, at `0x120000`
inside her main MOT. While the loader
and its readiness check (`0xd3e60`) run she has Tengu's stat index 12, which
no pair patches. For a Christie/Helena pair, `christie.c` then applies DOA3's
pair motions itself (`tag_ch.mot`, `tag_hc.mot`) and puts that pair's row first
in each one's 66F+P+K list (`install_tag_throws`); her other pairs have no pair
throw. The AI's tag move tables
(`0x3c1ac4`, `0x3c1ae4`, `0x3c1b04` by stat index) get her DOA3 moves
(`0x26c930` and `0x3f6238` by character in the Japan executable, renumbered)
while `0x16320` and `0x17e50` run for her, and the tag play count
(`0xc4900`, which does not check its pair index) skips her team. Tag throws
read a row list per character in three tables (`0x6ac2ec`, by `0x10ab60` and
`0x10de80`: `{u8 partner, 0, u16 move, u16 partner's move, 0, f32}`, partner
`0xff` for any); a partner move of `0xfff0` makes the partner play its entry
of `0x6ac300` (`{u16 move, u16, f32 distance}`). The disc gives her empty
lists and `0xffff` there, so a generic tag throw with her as partner froze
her. She gets her DOA3 generic row (move `0x19d`) and partner move (`0x19f`,
`0x2d2900` in the Japan executable), renumbered.

`christie_records.c` keeps the player's Christie runs (`0x855bf4`, side
`0x879bf1`) in `.recomp-storage/christie-records-v1` under the disc root.
This file stores single and tag records, including the best three per
partner, and usage counts. The Xbox profile still has 15 slots. Record
displays use index 15 for Christie and 106–120 for her pairs, leaving 105
as the invalid pair. The hook at `0xc1440` ranks her runs by ascending time
or descending Survival score with wins as the tiebreaker. The results
and Bonus screens merge the two top tens for the draw and restore the
profile immediately. Character Select (`0x127690`) reads both sets of
personal bests. The six ranking reset calls clear their matching data
only from the confirmation menu.

`christie_online.c` labels the native Live capture (`0x2b4a70`) with the
same single or pair id. The character writer (`0x297870`) queues the local
player's picks and wins as stats 31 and 32. The Live adapter preserves the
raw counts before the 15-character decoder runs, and the draw hook presents
ten rows followed by six. Online both games need the same files: the runner folds
a hash of `private/christie` into its netplay digest. DOA3's life bar has
no faces and DOA2U's has none of hers (its faces, in `spgame.xpr`, are the
select icons scaled into a silver frame), so the importer makes her two the
same way from her select icon, and they are runner sprites (`0x1f00018`,
`0x1f00019`) that her entries at `0x68ee08` and `0x68ee88` name. Her wall
throws (6T facing a wall, 4T with her back to one) and her other linked throws
need rows in the throw-link table that `fighter_hold_link_apply` (`0x1091b0`)
reads at `0x440f60`. That table is DOA3's (`0x21e3f8` in the Japan executable)
renumbered without her 7 rows, and the table after it leaves no room. The
importer writes them to `links.bin`, and they stand in for the table's first
rows while the function runs for her. DOA3's engine also checks her by id in
code that DOA2U dropped: moves `0x18a`/`0x18e` count a type `0xe` surface as a
wall (`0xa9bd0`), and there are a facing exception (`0xac060`), a dust-effect
exclusion (`0x109460`) and a position offset (`0x95f00`). These are not
ported.

DOA2U also kept five of DOA3's `{character, motion class, move}` condition
tables without her rows (Japan `0x2cde60`, `0x2ce058`, `0x2ce0d0`,
`0x2ce228`, `0x2d3070`; DOA2U `0x6a8a48`, `0x6a8ae8`, `0x6a8b28`,
`0x6a8ca4`, `0x6ac928`). `fighter_command_conditions_run` (`0x10f990`),
`fighter_condition_query` (`0x10c480`) and `fighter_hold_reversal_try`
(`0x10fe30`) read them through `fighter_condition_table_match` (`0x108cb0`,
cdecl: table, the record whose byte 1 is the character, the record whose
`+0x37` is the motion class and `+0x32` the move; 1 in `al` on a match, leaving
non-zero upper bytes in `eax` on `xor al, al`). The wrapper checks
`eax & 0xff == 0` and returns 1 for her renumbered rows (including `0x6a8a48`
whole-move tracking for 214P `0x11c`; her DOA3 `8P+K`/`2P+K` sidesteps
`0xe6`/`0xe7` are stripped from both player command groups and CPU AI scripts
since DOA2U has no sidesteps) when the game's table has no match. Without
`0x6a8ae8`'s rows the victim's own checks keep running during her
attack-throws `0x120`/`0x121`. The same function turns an attacker whose hit
left the victim reeling toward it (`0x10f230`, mode 1), but not Bass in his
move `0x113`; DOA3 (Japan `0xac060`) also spares her move `0x120`, DOA2U's
`0x113`, and `christie.c` skips that turn for her. DOA3 checks her only once
more, in a wall probe for the victim (Japan `0xa9bd0`) that also counts wall
type `0xe` when she holds with her anti-air holds `0x18a`/`0x18e`. DOA2U's
fight code (`0x90000` to `0x130000`) tests no list of those wall types.

Her face moves through DOA2U's expression frames. DOA3 morphs the eyes, mouth
and chest by blending targets: the costume CAT's LNK section (`0x4c910`,
`0x4b380`) holds groups of vertices that share a position, a base and int16
deltas per target. DOA2U plays whole frames instead. The CAT's `apv` section
(`fighter_apv_section_bind` `0x60360`) gives each part an object, its vertex
offsets and a float position per vertex per frame. The script's `apa` blob
(tag 6, `0x605c0`) maps expression codes to the eyes' and mouth's frames
(`0x5d3f0`). DOA2U built its frames as weighted DOA3 targets. Fitted on the DOA2U
costumes made from DOA3 ones, her frames use the eye weights of Lei Fang (one
eye target, like hers) and the mouth weights and code map of Ayane (whose
five-target map is identical to hers). DOA2U's extra frames (codes from 101)
show her neutral face. Hand morphs (DOA3 `LNK` types 5 to 8) are converted into
`apv` slots 0 and 1 with separate normal streams, Lei Fang's target order and
`apa` transition maps, and mirrored left-hand playback (`0x5deb0`). Shin cloth
grids (`turn_grid`: ring anchors, per-node offsets, `+0x54` `cloth_twist_limit`
axis/cross-section centre, and `+0x4c` border-normal seeds) and tapered shin
capsules (`convert_collision`, approximated as Y-axis capsules at the mean
radius since DOA2U tapers only along Z) are turned into DOA2U's bone space for
her extra DOA3 costumes. DOA2U's joint
extra-list relocator (`0x638e0`) stops on `0xffffffff` while its runtime copy
and transform readers (`0x633f0`, `0x63460`) stop on `0`, so `christie.c`
zeroes the outer sentinel after `0x638e0` for Christie's C1 (`cos00.cat`)
`0x11`/`0x21` joint lists.

Her grunts, kiai and cries are script cues (op 3) of her own sound bank, the
cue's high byte naming the bank. DOA3's bank `0x1f` is hers, `voice_go.wva` in
its `loadfile.afs`, in the same format as DOA2U's banks (`{count, offsets}`,
then per sound a size, a WAVEFORMATEX for Xbox ADPCM, a loop and the data).
DOA2U gave `0x1f` to Hitomi and no fighter `0x18`, which
`game_sfx_id_category` (`0xfbaf0`) still counts as a fighter's voice. The
importer copies her bank (appending only the 5 missing partner voice cues
`>= 0x1000`, keeping `0x4e` on DOA2U's native `game_se.wva` SFX, and dropping
DOA3-only `0x58` like every shared DOA2U fighter so common SFX never enter
`0x1800..0x18ff` and choke active voices such as 7K's `0x180c`) and renumbers
her cues to `0x18`. A fighter's bank
file is `0x693d50[stat index]` (read by `0xd46f0` and inline by `0xd60a0`)
and its bank `0x6a1558[character]`; the disc gives her Zack's file under
Kasumi's bank. `christie.c` sets her bank and, while those two functions run,
gives her stat index 16, whose entry is the first of the other language's
list (`0x693d70`), which `0xf7880` never picks. For common SFX (`< 0x1000`),
`christie_bank.sound_map` only counts DOA2U votes `< 0x1000`, so fighter-bank
cues cannot pollute common mappings (fixing DOA3 `0x56` erroneously mapping to
Ayane's `0x1a21` across 16 moves). `christie.c` also patches Christie's private
shout slots for `op 0x3f` (`0x00697c38`: `{0x1801 x3}`) and `op 0x58`
(`0x00697d88`: `{0x1806, 0x1819, 0x1819 x2}`) for throw breaks and
stage-transition jumps/falls. For controller vibration (`0x292970`), the
importer fits 88 per-move rumble profiles (`rumble.bin`) from DOA2U fighters
and `christie.c` searches them before falling back to the common rumble list.

The post-match panel (`0xbd740`, with CHARACTER, AGAIN and MAIN MENU) shows
each side's face through `0xbd240` (Single, 80 x 48) and `0xbd120` (Tag,
60 x 48), sprites of group `0x2a` (`spvs.xpr`) chosen by stat index, so hers
was Zack's. `spvs.xpr` has her face in the first cell of textures 11 and 14
(Single) and textures 5 and 8 (Tag) — one per bit 0 of `g_video_mode_flags`
(`0xe65a98`) — which no sprite names. `christie.c` copies the group's rect
table (`0x683628`, `0x83` rows) to runner memory with four rows for her and
answers her in `0xbd240` (`0x2a0083`, `0x2a0084`) and `0xbd120` (`0x2a0085`,
`0x2a0086`). A row is `{s16 left, top, right, bottom; u16 texture, group}`;
a row with group 0 draws from group 0's textures, the font's. The results
and ranking screens use two 52×24 portraits cropped from the imported HUD
faces at boot. `match_intro_move_select` (`0x110b70`) temporarily marks
`g_character_is_female[0x14]` (`0x6ac5d0`) so Bass picks his female-opponent
intro (`0xdb` instead of `0xa7`) against her without changing `0x10a710`.

Her CPU AI is in section 29 of her BIN, which section 9 points at
(`cpu_ai_side_reset` `0x141e0`): move tables by situation, weighted lists
and scripts run by `cpu_ai_script_step` (`0x16320`). Its ops 0 to `0x57`
mean the same in both games, so `tools/christie_ai.py` renumbers the moves
in place; a move DOA2U lacks is never issued, picked or matched. Two AI
tables are per stat index (`g_cpu_ai_reply_move_by_stat` `0x3c1a84`,
`g_cpu_ai_comeback_move_by_stat` `0x3c1aa4`): `christie.c` writes her DOA3
moves into their unused entry 15 and gives her index 15 while `0x13df0` and
`0x149a0` read them. Tail jumps from `0x140d0` and `0x18c50` reach those two past
the manual lookup, so the callers are hooked (`0x18c50` only while the opponent
is downed; its other branches read tables whose entry 15 is not hers). The CPU can pick her in Versus, also with one controller, where Character
Select is Sparring's (`recomp_vs_cpu_active`), and she joins the CPU opponent
pools in Story's random bouts (`story_roster.c`, `0x692b84`'s last spare byte,
clearing stage-9/0 scene ids `0x15` and `0x5d` on bouts that draw her),
Time Attack Single (`0xca010`, `0x692b94`'s spare byte), Survival Single and
Tag (`0xc3f70`, keeping the 14/12-entry block size while drawing from the
unlocked non-Tengu pool plus her and excluding active Tag opponents by
character id), and Time Attack Tag / Tag Battle (`0xc7770`, `0xc7410`, placed
into the five-pair ladder with probability `10 / pool` while keeping her
costume outside `0x8a388c` via `cpu_costume.c` so Zack's slot stays clean).
`0xdbcc0` answers all-unlocked for her so Story and Time Attack never read
Zack's unlock count for her, single-play usage counters (`0xc48c0`, `0xc8040`)
save her plays separately, and unlock awards (`0xdc100`..`0xdc640`) check only whether the
player picked her so beating her as a CPU opponent still awards the player's
unlocks. The three Time Attack and Tag Battle pickers are only reached by tail
jumps from `battle_select_next_opponent` (`0xcced0`), past the manual lookup, so
`stage_select.c`'s hook there calls `recomp_christie_select_opponent`. Tag Battle's
fixed pairs (`0x8a3acd == 0`) leave her out when the player picked her, as they
do every fighter the player picked. The Sparring dummy (`0x28a110`, `0x28a8d0`, `0x97c90`, `0x292050`) receives her
converted DOA3 dummy actions, 14 combos and menu labels from `dummy.bin`,
enabling her as a Sparring dummy and in Random (older imports without
`dummy.bin` keep the player-only restriction).

Her intro, win and loss lines are ADX clips in DOA3's `voice.afs` (cues
`0x8280` to `0x829c`, entries `0x280` to `0x29c`, mono 22050 Hz like DOA2U's).
DOA2U plays cue `0x8000 + n` as entry n of its own `voice.afs`, partition 4
(fighter lines through `adx_voice_play_3d` `0xfbff0` and
`adx_voice_player_start_3d` `0xf8780`, the announcer's through
`adx_voice_play` `0xfbd60` and `adx_voice_player_start` `0xf86c0`, then
`ADXT_StartAfs` `0x2fdc30`); both refuse ids past `0x82ea`, and the
partition's table (`g_voice_afs_ptinfo` `0x8b3024`) has room for no more
entries. The importer renumbers her cues to `0x8300` on and packs her 29
clips followed by Helena's tag win line (`0x8225` to `0x831d`) into
`private/christie/voice.afs`, which the file layer serves as
`d:\christie\voice.afs` (`recomp_kernel_file_alias`). `christie.c` gives
both players a disc line in her cue's place (`0x8002`), so the game
picks the player, volume and mix as for any line, and turns its
`ADXT_StartAfs` into her entry of partition `0x40`, whose table
(`g_adxf_partition_infos` `0xf5df80`) it builds in runner memory at each
boot. `christie.c` hooks `continue_play_loser_line` (`0x000c6750`) to play Christie's
DOA3 Continue voices (`0x8319` / `0x831a`, `rand() % 2`) and localized subtitles
(the last two rows of `subtitles.bin`, 6 languages converted from
DOA3 `cp932`/`cp1252` to UTF-16LE). `subtitles.bin` also provides her 9 intro
and 9 victory subtitle rows (`0x691088` / `0x690348`) plus Helena's side of
their shared tag intro and win poses (`0x1c1` / `0x1c2`), and a hook on the
partner script sound handler (`0x000ee420`) dispatches `0x000babf0` / `0x000ba910`
when the partner speaks in those tag poses (keeping `0x8a31a8` on the lead's
move so `0xbb3d0` does not clear the win subtitle).

Character Select frames a fighter's preview with a camera script per
character (`g_select_preview_camera_scripts` `0x6e1e58` while the cursor is
on it, `g_select_preview_confirm_camera_scripts` `0x6e1ed8` once picked).
The disc gives her the generic far one (`0x1dc`), which shows her whole
body, and another fighter's does not fit her pose: the scripts do not
follow the model. DOA3 has her own two (`0x2b0`, `0x2c3`), in the same
format with other op numbers and script links. The importer writes DOA2U's
scripts `0x1e2` and `0x1f1` (Helena's), which have the same shapes, with her
DOA3 look-at point, camera path, roll and lens (`cameras.bin`). A script
holds those values in four streams, one per channel, after its op `0x14`,
each ending in op 9, but reads them through its op `0xd` (channel, entry)
from that channel's stream table (`0x44090`), whose entries point into the
disc's scripts: a copied script with the disc's entries runs the other
fighter's values. The tables are `(count, pointer)` pairs from `0x62e46c`:
the scripts (`0x106c`, `0x61fd70`), then the streams of the look-at point,
camera path, roll and lens. `christie.c` copies all five to runner memory
with her two scripts' entries after the disc's, points her ops `0xd` at
them and points the pairs at the copies while she is on. Ops 4 and 6 both
place the camera in the fighter's frame (`0x435a0`); op 4 (`0x43c10`) also
turns on the camera's stage tests (wall `+0xa91`, ceiling `+0xa93`, target
`+0xa94`, read in `0x39390`), and op `0xa` sets the floor and ceiling ones
or the wall one. The older fighters' picked scripts start with op 6,
Hitomi's and DOA3's with op 4. Once picked a fighter strikes pose
`g_select_preview_confirm_motions` (`0x6e1f58`), `0x18e` for her as in
DOA3, where it is a motion of her own MOT (`0x9c4d0` in the Japan release).

`camera_pick_move_camera` (`0x376d0`) frames a win pose only if the winner's
move is listed for its character in `g_character_pose_camera_lists`
(`0x637a08`, 20-byte rows ended by a state above 1). Every fighter's list
starts with the default wins `0xa8` to `0xac` in mode `0xb`; the disc gives
her the empty list (`0x62e870`), so her wins kept the fight camera.
Mode `0xb` (`camera_mode_win_pose_update`, `0x45c40`) and its variant selector
(`win_camera_select_variant`, `0x358d0`), fallback (`0x41110`) and right-stick
orbit clamp (`win_camera_get_active_record`, `0x35860`) read each character's
per-pose camera trajectories from `g_character_win_camera_tables` (`0x63f5e8`),
where the disc points her slot at the 5-entry dummy table (`0x63c1f8`, fixed
6.0 to 3.0 m at 35.5 deg FOV over 120 frames, leaving `0xd4..0xd7` out of range
for mode `0xc` fallback). The importer extracts her 9 DOA3 victory-pose camera
records (Japan `0x3ec608`, Europe `0x3ed060`, 76 bytes each) and appends
DOA2U's trailing zero orbit limit at `+0x4c` (`win_cameras.bin`, 80 bytes per
record, matching Hitomi's conversion); `christie_cameras.c` installs the
pointer hierarchy in runner memory and writes her entry in `0x63f5e8` while she
is enabled, keeping `0x63c1f8` on older imports without `win_cameras.bin`.
`christie.c` loads `poses.bin` (`christie_tables.pose_lists`) to restore her
special win and intro move lists (`g_character_match_win_moves` `0x6ad958` and
sibling tables), her pose camera rows in `g_character_pose_camera_lists`
(`0x637a08`), and her Christie/Helena tag poses in both lead orders (falling
back to the five default wins `0xa8..0xac` on older imports without `poses.bin`).
The tag intro and win selectors (`0x110d20`, `0x110a10`) read the partner move
at `+2` and the lead move at `+4`. Christie uses `0xe1/0xe2`. Helena's DOA3
pair moves `0xf2/0xf5` have no stock equivalents, so the importer appends
them at `0x1c1/0x1c2` in a copy of her DOA2U bank and adds motions
`0x29a/0x297` from her DOA3 pair patch to her main MOT, and `christie_cameras.c`
prepends a mode `0xc` (120-frame) pose camera row for `0x1c2` ahead of Helena's
stock `g_character_pose_camera_lists` (`0x62ef38`). The MOT ends below
the other pairs' patch area at `0x120000`. Without both extended files the
runner keeps Helena's disc files and the ordinary tag poses.

Her throw-camera list
(`g_character_move_camera_lists`, `0x637908`, 20-byte rows) is empty on the
disc (`0x62f734`). The importer converts her 44 DOA3 rows (Japan `0x3e3c48`,
Europe `0x3e46a0`, 16 bytes each without DOA2U's stage pair `{-1, -1}` at `+8`)
and translates their 53 camera scripts and 108 channel streams (DOA3 script ops
`0x09`/`0x0b`/`0x0c`/`0x0e`/`0x0f` -> DOA2U `0x0a`/`0x0c`/`0x0d`/`0x13`/`0x14`,
stream ops `0x09`/`0x0a` -> `0x08`/`0x09`) into `throw_cameras.bin`. `christie.c`
appends those scripts and streams to the same extended camera tables in runner
memory, relocates their relative indices and writes her list into `0x637908`
while she is enabled.

A hit knocks the victim through a window or over an edge only if the
attacker's move is listed for its character in `g_character_collision_records`
(`0x6ab908`, read by `fighter_move_collision_record` `0x10b0e0`): 16-byte rows
{u16 move, 0, f32 distance, f32, u8 kind, u8 flag, 0, 0} ended by a move of
`0xffff`. Without a row, `fighter_state_airborne` (`0x114c50`) never sets the
wall-hit state (`0xdf3a20`, then `0xdf3a90`) that the breakable-wall check
(`0x103e30`, surface kind `0x14` in Demon's Church) needs. DOA2U retuned every
fighter's list and gives her the empty one (`0x6ab8f8`); DOA3's table
(`0x2d1dc8` in the Japan executable, `0x2d27d0` in the Europe one) has 48
rows for her. The importer renumbers them into `collisions.bin` (46 rows: two
are for moves DOA2U dropped), and `christie.c` copies them with an end row
into runner memory at each boot and names them from her entry while she is
on.

PC SETTINGS' **Sparring Dummy** row (`CPU` / `2P`, off by default, saved as
`sparringDummy2P` in `private/launcher.json`; issue #556) lets a second
controller control the Sparring opponent. Joining a pad at character select
handoff leaves the game with two players when it reopens the single-player
select screen. Instead, `sparring_dummy.c` reads the setting each frame in
`cpu_ai_task` (`0x120e0`). Before the first stick update (`0x1f4c0`), it
copies the first connected, unassigned pad's input to the dummy's player
record, just as `fight_copy_player_pads` (`0xda080`) does for occupied sides.
The temporary pad index and human flag select the pad's button mapping and
the human input path. After both sides are processed, the popup update
(`0x11710`) restores the record, index and flag before the task yields.
The joined pads and player count stay unchanged.

This applies only to offline Sparring (frontend mode 6, battle modes 9 and
10) with a free pad, outside Versus against the CPU. Quick Settings changes
take effect on the next fight input frame. The synthetic tests cover live
switching, controller changes and returning to character select. The input
path has also been checked with simulated pads in the lifted task. A full
playthrough with two physical controllers remains unverified.

PC SETTINGS (`pc_settings.c`) is a page of the game's Options menu that the
main menu's PC SETTINGS entry opens alone. The menu
(`frontend_options_menu_update`, `0x11cfc0`) keeps a cursor per depth at
`0xdf4ac8`, the depth at `0xdf4ad4` and the page at `0xdf4ad8`; page 0 is the
top list, whose rows `0x11ac90` counts (7) and whose choices open pages 1 to 4
or the Video and Warning scenes (`0x18`, `0x17`). Its labels are sprites of
group 3 (`spOption`) that `0x95a70` draws through `0x97830` at x `0xf0`, the
selected one also as a glow at x `0xf6`. The entry asks for the page and
enters Options with Options' mode (`0xa`); the first update opens page 19 at
depth 1, `0x97830` drops the top list's sprites while it shows, and leaving
it leaves Options for the main menu as the top list's back does
(`0x134950`, `0x20a70`).

Page 19 is used by no table. The five per-page tables of `options_draw`
(`0x95a70`)—`0x67af00`/`0x67af50` (layout reset on enter/leave), `0x67afa0`
(enter draw, flag 0), `0x67aff0` (leave draw, flag 1) and `0x67b040` (shown
draw, flag 0)—get lookup keys for page 19's three functions (reset, flag-0
draw and flag-1 leave draw), which do what page 8's do: rows
through `0x91440`, values through `0x93270`, the cursor through `0x90f00`,
reading the page's layout (`0x90ad0`, page 8's records 26 apart), labels and
values (`0x910a0`, `0x91370`) and row count, all answered for page 19 by the
runner. Its input moves through the rows (`0x11b8d0`), steps the selected
value as the game's pages do (`0x11b9f0`) and goes back (`0x11bca0`). The
settings are grouped in six categories. Their list is drawn first, through
the same three calls with its own layout at x `0x24` and no values;
`0x91440` right-aligns every label at x `0x1d4`, so while it draws the list
`0x978e0` moves each label to the list's bar (`0x1d4 - 0x10a + 0x24`). The
renderers only compare their cursor with each row, so the list without the
focus gets one no row matches. Text is UTF-16 in five languages (Japanese
shows English), in message numbers from `0x7000`.

The last category, Controllers, has four read-only rows, one per player port:
their labels (`P1` to `P4`) and values (the host's name for the pad on that
port, `recomp_input_host_pad_name`, a copy kept under the bindings lock) are written into a guest buffer as the
page draws, and the buffer is cleared as the draw ends, so a host's controllers
never rest in guest memory and rollback and SyncTest see none of them. The
game's thread owns the host pads (it samples first, and only a sample claims
them; another thread gets no input), and it draws the page too, so the pad set cannot change during a draw. A name
is cut to what the game's font and the value column take
(`controller_names.c`); a port with no pad reads Keyboard (port 0) or None,
and a pad with no usable name reads Controller. The value draw gets no cursor
there, so the rows show no arrows.

The settings read and write the launchers'
`private/launcher.json` (`pc_settings_store.cpp`; `run_game.py` names it in
`RECOMP_LAUNCHER_SETTINGS`), keeping every key they do not own; Unlocks,
Dedication, Stage Select, the life bar, the fight HUD, frame data, hold feedback, hit voices, the KO replay, the three
volume rows and the display mode apply at once, as do CPU Costumes and the Free
Camera offline (both are off while logged on to DOA ONLINE), and the others at
the next launch. The Audio category's **Music Volume**, **S.E. Volume** and
**Voice Volume** are the game's own Options > Sound volumes, not launcher
settings: 0 to 100 bytes in the profile (`g_profile_data` `+0x1a`, `+0x1b`,
`+0x1c`) that the page reads as it draws and, as the game's page
(`frontend_options_sound_update`, `0x11bfc0`) does, steps by 1 without
wrapping and applies through the game's setters (`0xfd5d0`, `0xfe8b0`,
`0xfe900`). The profile saves them: the game writes it at every match's start
and end, and leaving the page writes it too. The game already applies them to
its sound effects, voices and music, the Jukebox's tracks included, since they
play through its own music stream. The Jukebox page's preview is the exception:
it plays on its own output slot at the game's default music level (`jukebox.c`),
so Music Volume does not change it.

Hold feedback (`hold_feedback.c`) wraps
`fighter_hold_reversal_try` (`0x10fe30`), which the interaction resolver
(`0x116030`) runs once a frame for each side. It is cdecl: the side is the
stack argument at `esp+4` on entry and the result is a byte in `al` (1 when
the hold starts a reversal; the rest of `eax` is leftover). P1's hold is
judged only while the opponent is attacking (motion class 2 or 3) with its
hit slot active (`0x87ae7d`); P2 is never judged, because the message has one
place on screen and P2 may be the CPU. Over a Live fight the local player's
side is judged instead, found as `fight_hud_draw_side` (`0xb36a0`) finds it:
`online_get_player0_side` (`0x299fa0`) ^ `online_get_local_player_slot`
(`0x298f70`) ^ 1, read from guest memory (the lockstep's copy while
`g_online_lockstep_flags` `0xf0a548` bit 0 is set, else the session's). A
spectator, an unset or out-of-RAM session record pointer, and an unset (zero)
local XUID get none. Outside Sparring or the Live fight the resolver hook
reads no fighter, move or hold data, and clears the message. The attack's category is the
attacker's section 2 at `0x18 + slot * 0x24`, slot from
`fighter_motion_hit_slot` (`0x108c00`): 0 and 1 high punch and kick, 2 middle
punch, 3 middle kick, 4 and 5 low punch and kick. A slot of `0xff`, a null or
out-of-RAM section pointer or a move id past `0x400` gives no verdict, so a
stale pointer at a character data swap cannot stop the game.
`fighter_hold_reversal_row_entry` (`0x109d80`) reads the holder's section 3
at `cat + slot * 6`, 0xffff meaning no catch. The game takes motions
`0x6d` to `0x72` as holds (its own range test here and in
`fighter_hold_timing_grade`); by the rows they catch, `0x6d` and `0x6e` are
the high hold, `0x6f` the middle punch hold, `0x70` the middle kick hold and
`0x71` and `0x72` the low hold, so six motions make the four holds the
message names. Characters differ: Kasumi's `0x6d`/`0x6e` rows are the same
and catch high punch and kick, while Tina's `0x6e` and `0x72` catch only the
kick. The expected hold is the first of the six whose row catches the
attack's category, not a table by category. A catch is graded by
`fighter_hold_timing_grade` (`0x109b10`) from the hold's age:
under 4 frames 1 (late, 1.5x damage), over 10 frames 3 (early, 1x), else 2
(1.25x). The message lasts 120 resolver frames of the judged side (P1
offline, the local side online; not presents, so frame
generation and a high refresh rate do not shorten it; a throw frame skips the
resolver), ends when Sparring or the Live fight does, is off by default, and
is PC SETTINGS' Hold Feedback row (`Off`, `Sparring`, or `Always`). Logged on
to DOA ONLINE it shows only when set to `Always` and a Live fight runs on
rollback (`recomp_live_rollback_active`); a fight the game keeps on its own
lockstep shows none. A rollback runs frames again, so
the message's state is a rollback ring module (`synctest_modules.c`, beside
the frame data's): a rewind puts it back with the fight, so frames run again
after a rewind do not judge the same attack twice. It is drawn with the HUD text module below,
as a draw callback: the verdict centred at 640x480 y 344 in the game's blue
(a catch) or red (a miss), the hint or grade under it in the info bar's label
colour, with no backing, so it reads as part of Sparring's own bar.
`RECOMP_HOLD_FEEDBACK_TRACE=1` logs each
verdict and the six hold rows to stderr.

QUIT GAME (`menu_quit.c`) is one more carousel position after the main
menu's unlocked entries (`0x134330` builds the list, `0x1343a0` and
`0x1343d0` read it), with mode `0x13`, which no entry uses and the mode
switch ignores. Its confirm quits to the desktop at once, without asking.
PC SETTINGS and the JUKEBOX are absorbed into the SETTINGS and BONUS XMB
categories below when categories are enabled, and otherwise fall back to
standalone positions before QUIT GAME with Options' mode. A
confirm counts only after the carousel's own leave (`0x127840` with state 2
on the carousel at `0xdf5d28`): the first boot's region and profile screens
play the same confirm sound inside the menu's update. PC SETTINGS' label is
the P of SPARRING (`0x70015`), the C of CG GALLERY (`0x7000e`) and the whole
of SETTINGS (`0x70009`, the Options entry's own label).

Main-menu XMB categories (`menu_categories.c`) condense related modes into
three horizontal carousel slots after `0x134330` builds the unlocked list,
reducing the 19-entry title menu to 7 slots in the order `STORY`, `VERSUS`,
`BATTLE`, `DOA ONLINE`, `SETTINGS`, `BONUS`, `QUIT GAME`
(`RECOMP_MENU_CATEGORIES=0`, the launchers' **Main Menu: Original**, leaves them
uninstalled):
- **BATTLE**: Time Attack (`1`), Survival (`2`), Tag Battle (`3`), Team Battle
  (`4`) and Sparring (`6`), with a crossed-blades picture (`quit_icon.c`) and
  the second word of TEAM BATTLE (`0x7000f`).
- **SETTINGS**: Settings (`0x0a`), the runner's PC Settings and User (`0x16`),
  with a three-slider control panel picture (`quit_icon.c`) and Settings'
  native label.
- **BONUS**: Watch (`8`), Replay (`9`), Ranking (`0x18`), Collection (`0xb`),
  CG Gallery (`0x17`), the runner's Jukebox (offline only) and Booster
  (`0x15`), with a film-strip/gallery/music-note picture (`quit_icon.c`) and a
  `BONUS` label from group-7 letters.

When a multi-item category is focused, `0x12b610` (`frontend_carousel_draw`)
draws up to 4 sub-mode icons and labels in a vertical column between the top
header and horizontal bar (`x = 360`, active item affixed at `y = 168`); Up
and Down step through the sub-modes through the game's pad-repeat helpers
(`0x11b3f0` / `0x11b450`), play sound `0x23` and refresh the bottom help bar
(`0x1345c0` / `0x6a3e0` / `0xa0920`), while A launches the selected sub-mode.

HUD text (`game_hud_text.c`) is one shared way for the runner's overlays to
print in the game's own lettering, with no host rectangle or font. Sparring's
info bar (`0x28e610`, called from `sparring_hud_update`) shows both of the
game's ways to print. Labels and units go through the text engine
(`ui_draw_text`, `0xb20b0`) from a `0x20`-byte descriptor of 1/16 px
coordinates in the 720x480 layer: charset 0, style 0, scale `0.9`,
`0xffd3c8ff`, flags `0x30031100` (layer 3, kerning, English, the enable bit 28
and bit 29, which turns off the `@` and `]` escapes of `ui_text_parse_escape`,
`0xacea0`). Numbers go through the score digits (`draw_score_digits`,
`0xbb370`): white sprites, left to right from `g_ui_draw_origin` (`0x8a0980`)
with `int(14 x scale)` px per digit (12 for `/`, 10 for `.` and `"`, 8 for `'`),
right-aligned by padding with spaces (`"%3d"`). The digits read their scale
from `g_ui_sprite_scale_x` and `_y` (`0x8a0990`, `0x8a0994`) and a mode byte
from `g_ui_sprite_mode` (`0x8a0998`); `combo_hud.c` draws through `0x75a50`
and `ui_sprite_draw`, which read `0x8a098c` and `0x8a0999` (a layer offset)
instead, so the two modules' constants differ on purpose. The caller picks
the face of each run (`RECOMP_HUD_TEXT_LETTERS` or `_DIGITS`), in 640x480
coordinates, so the text matches the bar at every size and, in the same 2D
list the game flushes, follows the HUD's 720x480 centering on 21:9 and 32:9.
Blue and red are the Sparring menu's player colours (`0x28fc50`); the digits
cannot be tinted. The module is ready once `ui_system_init` (`0xafa10`) has
run: it clears `g_ui_init_pending` (`0x68ebd4`, 1 in the executable) and sets
charset 0's line height at `0x88eec0` (0 in the executable).

Overlays register a draw callback (`recomp_hud_text_add_draw`); the module's
one hook on the 2D list flush (`ui_sprite_list_draw`, `0xb0600`) calls them
once per presented frame, before the flush, and puts the list back after it.
What a drawn frame leaves in guest RAM outside the runner's asset area is
what it would be with nothing drawn: each guest call runs with the 2 KiB
below ESP saved and restored (the engine reaches 212 bytes), each run restores
the 2D draw state `ui_draw_state_reset` rewrites (origin, scale, mode, clip,
fit width, clip depth `0x8a0758`, the score digits' state at `0x692250`), and
after the flush the sprite queue from its tail, the list nodes and heads and
the text engine's variables (`0x89c110` to `0x8a01e0`), each layer's tail
(`0x8a0940`), the newline scratch (`0x8a0e9c`) and the queue tail (`0x8a0754`)
are put back. The registers and the x87 and SSE context are restored per call.
The runner area holds the text buffers and the frame mark; a rewind restores
them and the hashes ignore that area. The host keeps the callback list and
the demo's counter, which a rewind does not restore. With no callback the
hook calls the flush and nothing else.

One effect is not undone: the XDK's `SetTexture`, which the flush runs, stamps
a texture header in the guest heap the first time it binds it, and a glyph on
a font page the scene does not otherwise bind (the demo's backtick, braces,
bar, tilde, `@` and `]` were such) stamps that page's header, one word of
`D3DTexture.Common` (`0x147e168` in the dumps below). It is renderer state
the simulation has no reason to read (not traced) and outside the Live fight's
hashed ranges.

Checked on this build (Sparring, Kasumi against Kasumi, loopback and
SyncTest from the scripted boot): `RECOMP_GAME_HUD_TEXT_DEMO=3` draws text that
changes with a host counter a rewind does not restore, plus every printable
ASCII character, so a SyncTest replay draws other text than its first pass.
775 SyncTest checks (`loop`, 3 frames) matched. Without the list restore the
first check failed (`ram_equal rejects +0x88fbd4`, the queue); without the
stack restore 189 checks matched, as thread and fiber stacks are ignored.
Loopback at lag 4 from swap 3000 for 600 frames (594 rollbacks, 2,376 frames
run again) dumped guest RAM identical to the same run with the demo off for
`=2`, and differing only in the two `D3DTexture.Common` bytes for `=3`.
`RECOMP_GAME_HUD_TEXT_DEMO=1` shows a label with a plus and a minus value in
Sparring's bottom right corner; `=2` shows it in every scene; `=3` adds the
host-text line and the ASCII rows.

The fight's own pause menu is separate from those pages: `pause_menu_begin`
(`0xdb2f0`) points `g_pause_menu_list` at one hardcoded list of action ids for the
mode and stores its length in `g_pause_menu_count`; `pause_menu_page_update`
(`0xdb400`) moves the position in `g_pause_menu_position` and switches on the selected
id, and `0xb9900` draws PAUSED, a label and a small bar per entry. Offline,
`fight_menu.c` appends two ids the switch ignores, `0xd` PHOTO MODE and `0xe`
QUICK SETTINGS, to that list (`pause_menu_open` `0xdbb50` tail-jumps into
`0xdb2f0` past the manual lookup, so the list is extended after the open as
well), draws their labels and bars in the menu's own font, and replaces the
description line the game has only for its own ids. A confirm on PHOTO MODE
closes the menu as CONTINUE does and takes up the free camera in photo mode,
driven by the pausing pad, and leaving photo mode puts the pause menu back up;
a confirm on QUICK SETTINGS shows PC Settings' page 19 over the paused fight
and B returns to the pause menu. The page draws with the pause menu's own
row plates, blue selection bar, PAUSED-style header plate and description
line (`recomp_fight_menu_plate`, `_title`, `_text`, `_description`; the
frontend's option-page bars are sprites a fight does not load), with
categories left, the category's settings right and the pause menu's row
height. The fight HUD (`fight_hud_draw` `0xba120`, called by
`fight_screen_update` `0x97c90` apart from the pause menu) is skipped while it
is up. The page's update keeps the game's
own page update running behind it with the pad held still, since the pause
menu's frame expects its turn. Online the list is left exactly as the game
built it, and a synctest or rollback run lists neither entry, since its
replays rewind the guest but not the page.

The entries follow the game's own menu in two more ways. The game reads one
pad, `g_player_controller_slot[g_pause_menu_player]`, and ignores the other three, so
`recomp_fight_menu_buttons` does too, and QUICK SETTINGS reads its input from
it: confirm and back are `0x110` and `0x220`. The game's list takes only
fresh presses, from that pad's pressed word (`g_pad_pressed_buttons`,
`0xa94a78`, `0x30` bytes a pad), taking the d-pad's bits 0 to 3 or, while the stick is held
(`g_pad_state`, `0xa94a70`, bits 16 to 19), the stick's bits 16 to 19. The page
reads the repeat word beside it (`0xa94a80`, set by `input_update_pad_state`,
`0xfa760`: a fresh press, then a held direction again `0x14` frames later and
every 5 frames after), under the same d-pad or stick rule, so a held direction
steps a value as the frontend's pages do. The
page's input follows PC SETTINGS' (`0x11b8d0`, `0x11bca0`, `0x11b9f0` and
`0x11bda0` read the frontend's pad slots and state, so a fight cannot call
them): up and down wrap, left and right step a setting and wrap, confirm or
right goes into a category, and back goes out a level; confirm on a setting
does nothing. The list is laid out again when the Free Camera setting changes
while the menu is up, so PHOTO MODE appears or goes at once and the cursor
stays on the row it was on. `0xb9900`, `0xba120` and `0xb7840` end in a plain
`RET` whose result their callers ignore (the first two are called with three
and one argument and cleaned up by the caller), so the skipped draws return
as `kernel_return_caller_cleanup(0)`.

The Jukebox's now-playing toast (`jukebox_toast.c`) also uses the
module: offline it registers one draw callback, which writes
`album - track` as a lavender `LETTERS` run (the info bar's label colour,
alpha faded over 1.2 s after 3.2 s) anchored to the bottom right, 16 px in, and
lifts it 88 px while the free camera's or the quit prompt's hint shows. The
caption is cut to 64 characters and then, by the game's own measurement
(`ui_text_measure_width`), to 360 px, so a long name ends in `...` rather than
running across the screen; characters the font lacks draw as `?`. Online it takes its callback
out. The toast draws only where the game flushes its 2D list, and every scene
checked flushes it (the boot and opening movies, menus and Story fights, on
Direct3D 11 and Vulkan), so the toast has no host-font fallback.

Both features' guest data lives in the runner's asset area (256 KiB at
`0x03f00000`, below the startup stack), which `runner_assets.c` hands out at
each boot. It also owns their sprites, a group past the game's `0x1a5`
(`0xaa970` rectangle, `0xaa9b0` texture and palette), and their message text
(`0x6a3e0`).

The Frame Data panel (`frame_data.c`, forwarded from `combo_hud.c`, PC SETTINGS
`Off` / `Sparring` / `Always`) is a client of the HUD text module
(`game_hud_text.c`) and has no host overlay of its own: while it is on, it
registers a draw callback, so an off panel leaves the flush alone. Logged on to
DOA ONLINE, where Sparring cannot start, it follows and draws only when set to
`Always` during an active Live fight on rollback, with its tracking state
in the rollback ring (`synctest_modules.c`) so a rewind's frames count once, and
resets at each such fight's start and end (seen at a hit pass or at a present,
so no hit pass is needed between fights). There it draws from y 392, under the
hold-feedback band, since the fight's combo counters sit under the life bars;
this placement has not yet been checked in a Live fight. In active Sparring and
Training fights (hidden on pause, Sparring's settings menu and non-match
screens, and reset on `battle_fight_state_reset` `0x1112e0` or leaving the
match) it draws two rows
centred in the 640x480 layer from y 80, just under the info bar, clear of the
hold-feedback band and of the game's input display along the bottom. It tracks
attack classes 2, 3, 5, 14 and 16, classifies contacts on the impact frame from
`fighter_interaction_resolve` (`0x87ae70` new motion and `0x87ae72` hitbox
overlap: class 7 guard stun, including a guarded string when a new reaction
starts while already in class 7; class 8 critical stun; class 9 with defender
move ID `< 0xee` normal hit stun; class 9 with defender move ID `>= 0xee` or
classes 10/11/12/15 knockdown/launch/throw/hold), credits a move that ends free
on the contact frame to the attacker's pre-pass tracker (`before[]`), and
measures advantage on the same frame clock using the defender's stun-end
actionable flag (`0x87ae7c`). The counter level is the byte at `0xdf3c30 + side`
that `fighter_hit_reaction_select` (`0x112be0`) sets as it picks the reaction
(1 high counter, 2 and 4 counter, 3 a hit on a stunned fighter, which is
plain). Each row has the move's frames (`Str`, `Act`, `Rcv`), plus strike
priority (`Pri`, 0-9, lower wins simultaneous strike clashes) for strikes
(classes 2 and 3, read from the hit slot in section 0 indexing side's section 2
at `+0x1e`, matching `fighter_strike_priority_compare` `0x109830`; from
static analysis, not yet checked in a live Sparring run), in the
bar's lettering at scale 0.75 (the bar's is 0.9), then a result column starting a
fixed distance along, so it does not move as a result comes and goes: the label
("On Hit", "On Guard") then, one space on, the number or KND or CR, then CH or
HCH for a counter hit, blue for a plus, red for a minus, the bar's value colour
for zero, KND and CR. Earlier live checks on the panel lettering and layout,
before the labels were shortened and the scale lowered (Sparring, Kasumi
against Kasumi, 720p and 21:9 at 1080p), confirmed the bar's lettering and
column alignment, and a SyncTest run (`loop`, 3 frames) with the panel's online
gate lifted by a temporary edit drew it through 889 checks that all matched.
The reworked class 7/8/9 contact classification (including guarded strings),
`0x87ae7c` actionable-flag advantage, counter tags, bounds checks and menu
visibility gating are so far verified only against `DOA2.xbe` disassembly and
in `combo_hud_test.c`, not yet in a live Sparring run.

Under the two rows in Sparring and Training, a frame meter (`frame_meter.c`)
draws one bar per side, a block per frame, coloured by that side's phase:
startup, active, recovery, hit stun, guard stun, knockdown or free. Then comes
a summary line ("P1  Startup 4F / Total 13F / Advantage +5F"). The panel's
tracker feeds it each frame offline: a stun class first (ending guard and plain
hit stun on `0x87ae7c` so visual tails read as free, matching the panel's
advantage), then the tracked move's frame against its record, then an attack
class (recovering) or free; any other class, such as 13 (wake-up/special), is
free. It starts
when either side leaves free, freezes once both have been free for 10 frames,
and the next action clears it. Both bars are one 512x16 runner sprite (slot
`RECOMP_RUNNER_SPRITE_FRAME_METER`), rewritten after a frame is added and drawn
through `recomp_hud_sprite_draw`. Its texels are kept out of the xBRZ upscaler
(`recomp_texture_upscale_exclude`, checked by both presenters): they change every
frame of an exchange, and smoothing would blur the blocks. Each boot's install
releases the previous boot's address first. The exclusion set, the install and
both presenters' checks are covered by tests. The frame meter is off online (its state is
not in the rollback ring, so a rollback replay never pushes duplicate frames to
it). None of the frame meter has been run in the game.

## Input API contract

`input_adapter.c` binds 5849 XInitDevices, device enumeration/changes,
XInputOpen/Close, capabilities, state and feedback. The shared controller model
retains packets, connection changes and per-port motor state. Packed guest
states have a four-byte packet followed by the 18-byte Xbox gamepad payload.
Feedback writes its final status and signals an optional native event handle
before returning. Rumble is synchronous; console USB allocation is host-owned.
An explicit XInputPoll binding remains unresolved.

The shared SDL host maps four gamepads and keeps a keyboard controller on
port zero. Enter is Start, arrows are the D-pad, Z/X are A/B, A/S are X/Y,
Q/W are White/Black and E/R are the triggers. Keyboard input requires window
focus. A PlayStation pad (SDL3's PS3, PS4 or PS5 type) names its own buttons
on the screens this runtime draws: Cross, Circle, Square, Triangle, L1, R1,
L2, R2, Select/Share/Create and Start/Options. The menus' Xbox prompts become
Cross/Circle, Square/Triangle and L1/R1 art for the game's 64x32 textures,
composed at the guest size from the CC0 Kenney Input Prompts glyphs in
`assets/glyphs/playstation` (see NOTICE); the launchers' hint bars draw the
same files. textures/playstation-buttons.txt adds keys for other resolutions.
A missing glyph file leaves that prompt as the game drew it, and the
settings files keep the Xbox names. Options, Controller, Rebind opens the
game's Button Config screen on the keys and host pad buttons
(`button_config.c`, `rebind.cpp`), which
`rebind.cpp` loads from and saves to the files `RECOMP_KEYBOARD_SETTINGS` and
`RECOMP_CONTROLLER_SETTINGS` name (`settings_file.cpp`). Pad bindings are one
shared set and a set for each controller model, found by the identity the pad
had when SDL opened it: its vendor and product ids (`045e:028e`), or its GUID
when it reports neither. The GUID alone would also carry the driver and bus, so
a pad that Windows moves from XInput to HID would lose its set. A pad
looks its set up as each sample is read (`read_pad`), before the sample reaches
the netplay session or the game, so rollback and SyncTest see the same pad
state as before; the runner scopes pad rebinds to active fights
(`recomp_input_host_set_pad_rebind_predicate` -> `recomp_game_in_fight()` in
`game_state.h`, excluding free camera and the quit prompt), masking any held
rebound button across menu/fight transitions until released so menus keep the
standard 1:1 pad buttons while keyboard bindings stay global. The one
exception is the keyboard's A and B: outside a fight (the same predicate) they
come from the menu Confirm and Cancel keys (`recomp_input_host_menu_key`,
saved as `confirm` and `cancel`), which override other bindings on the same
keys. Keys that change meaning stay masked until released.
The per-pad lookups live in host memory, and the sets persist
in the controller file. The Rebind device list is the game's five-row list (a
pad type other than 4), which is as tall as it gets: its items are the
keyboard, All Controllers (the shared set) and each connected controller by
name, and with four controllers the six items scroll through the five rows as
the cursor leaves them (`move_list`). The names are in a draw buffer that holds
them only while the list draws. Beside the list, the bindings are one
scrolling list of fourteen buttons and Default, nine rows at a time
(`draw_rows`). The rows replace the game's plates, icons and lines to the pad:
each is cut from the game's plate texture (0x19a0000) to any width and drawn
through `ui_draw_sprite` (0xb1060) for flips and tints. The F, P and K
bubbles, arrows, keycaps, scroll bar and PlayStation symbols are greyscale
pieces drawn at start into one runner sprite atlas (`rebind_art.c`) and
tinted as they are drawn. The Sparring art (group 0x1a2) is not loaded on
this screen. The pad picture moves under the list at 0.55 of its size.
The controller file keeps the shared set at the
top and the models' under `"controllers"`; an older runner skips that key with
a log line. A model's set starts as a copy of the shared set and is saved
whole, so later shared changes do not reach it.

`--input-start-pulse-at <poll>` sends a one-sample Start edge through
ordinary controller sampling; it can be repeated up to four times. The bounded
probe accepts the same option. Input scripts do not alter game-owned state.
The runner and bounded probe also accept `--input-analog-pulse-at <poll>
<index>` for one full-strength sample of A, B, X, Y, Black, White, left trigger
or right trigger (indices 0 through 7). Polls must be positive uint64 values;
up to 1024 analog edges may be scheduled, with one analog button per poll.
The runner also accepts up to eight `--input-analog-pulse-every <first>
<period> <last> <index>` rules, each pressing one button at poll first and
every period polls after it through poll last, so long automated fights fit on
the command line and can stop before an ending scene.
`--isolated` keeps probe storage separate and disables physical input and rumble.

## Audio API contract

`dsound_api_adapter.c` owns the 5849 DirectSound device singleton and its
public interior handle. Native caller/buffer ownership replaces the SDK's
internal hardware voices while preserving visible reference results. The
shared XAudio2 backend owns copied PCM storage. Explicit mute keeps timing
available; host/device failures cannot report native readiness. Shutdown
requires the COM initialization owner thread.

The buffer adapter binds the 5849 descriptor and public handle layout to
the independent cursor model, PCM/Xbox ADPCM decoding and native output.
Owned and borrowed sample storage have separate lifetimes. Headroom changes
adjust effective volume; API argument cleanup is verified per entry.
Buffer calls that read or move playback pump that buffer first, and DoWork
pumps them all. As the
APU plays on its own, a host thread (after DOA3's output pump) also pumps every
buffer about every 5 ms under the same lock, so a frame hitch delays only the
game's refills. DoWork alone ran 35-150 ms apart in heavy scenes, past the
50 ms output cushion, and voices dropped out (issue #69). CRI keeps its
announcer and music rings full, 360-740 ms ahead, but a stalled game cannot
refill them, so the pump plays a looping buffer up to the end of the game's
last Lock, and at least 100 ms past the game thread's last pump; a longer
stall goes quiet instead of replaying the ring's last lap as an echo. One-shot
buffers play on. Only the game thread sets voice
routing. A pump gap over 100 ms still drops its span while the cursor advances.
Netplay and SyncTest run play cursors on the frame-locked guest
clock, which falls behind real time when frames run slow and jumps when the
game waits. Host output there keeps its own place per buffer on the real
clock, outside the rollback state: a one-shot plays on to its end, also
after the guest's cursor has reached it, a ring
plays on into its last Lock, at most 300 ms ahead of the guest's cursor, and
output falls up to 100 ms behind it before it skips to it. Guest time runs up
to the presenter's two queued frames ahead of real time, and CRI refills the
announcer's ring to within a frame of its cursor, so what lies behind the
cursor is already rewritten: a ring too full to trail by 50 ms instead moves
50 ms past the cursor (within its last Lock) once it trails at all, and each
move logs `recomp dsound: ring N moved M ms past the cursor`. Landing on the
cursor fell behind again within a frame and skipped 3-6 times a line online,
spectating too. A ring the game filled before Play, as CRI fills its voice
rings, starts 50 ms past the cursor instead. Once CRI's refills ran at 60 Hz
its rings stayed full, and a line that started on the cursor moved past it
mid-line, cutting about 55 ms; now those 50 ms come off the line's lead-in.
Re-simulated frames neither play nor move that place, and the pump thread
feeds only it. A timed ring that was muted or frozen for more than 100 ms
starts again at the guest's cursor. Rings still gap when slow frames outrun
the game's refills; a stall
of up to 300 ms within that fill no longer leaves the host with nothing to
play, which cut the announcer and music at round boundaries online. Longer
stalls (CRI fills run 360-740 ms) still leave it with nothing. Output that reaches the 300 ms
lead waits for the guest's cursor; only a guest jump past it, a new buffer
generation, or a pump gap over 100 ms takes the lead back.
Native endpoint consumption has an opt-in host test;
synthetic API and backend tests remain suitable for public CI.

`dsound_effects_image.c` decodes the encrypted DSP programs; CPU parameter
states are plaintext. The parser owns its payload/maps, validates all spans
and rejects nonempty Y storage. Its 256-map budget bounds allocation and
overlap checks. Fixed decoder initialization comes from the authenticated
executable at runtime. Synthetic vectors use independent initialization;
no retail programs, keys or state are included in public source.

`dsound_effects_adapter.c` publishes owned guest-readable descriptor, state
and scratch allocations. Failed parsing/allocation leaves the old image
intact. Immediate state writes update the published view; deferred writes
stay in shadow storage and flush with a dirty listener commit. Direct CPU
state edits survive unless explicitly overwritten by a deferred update.
This initial adapter requires an assigned reverb role. Unassigned roles are
rejected before publication, preserving the current native graph and image.

Native I3DL2 reverb runs on a stereo XAudio2 submix, using Microsoft's
[parameter converter](https://learn.microsoft.com/en-us/windows/win32/api/xaudio2fx/nf-xaudio2fx-reverbconverti3dl2tonative).
The source keeps separate dry/wet matrices, per-route volumes and per-bin
headroom. Front stereo, wet bin 10 and muted other speaker routes are bound.
Recorded impulse tests establish actual wet processing, not Xbox bit parity;
the built-in converter ignores room rolloff. DSP programs are not executed.

Recording sends contain decimation, phase and scratch/DMA transfer semantics;
ordinary SourceVoice resampling is insufficient. Those sends remain guarded,
as do packet streams, scheduled StopEx, additional play flags and unsupported
DSP processing. This is an initial native FX subset.
Listener SetPosition/SetVelocity store their vectors and dirty bits in the
settings block. A commit with a dirty position or velocity recomputes every
3D voice.

Story fights play positioned effects through mono CTRL3D ADPCM buffers
(flags `0x40010`, created by game code at `0xfc516`). The six buffer setters
DOA2 calls are bound at their `IDirectSoundBuffer` thunks: SetMaxDistance
`0x365159`, SetMinDistance `0x36517d`, SetPosition `0x3651a1`, SetVelocity
`0x3651d6`, SetDistanceFactor `0x36520b` and SetRolloffFactor `0x36522f`.
Each takes the public handle (+0x1C) and stores into the 5849 3D block. The
adapter follows the 3D calculator (`0x365553`, `0x364236`) with the
full-HRTF routines DirectSoundUseFullHRTF installs (`0x366d1a`):
`-2000·log10(1 + rolloff·(d/min − 1))` distance volume held at max distance,
Doppler pitch `4096·log2(1 − v/342)` added to the base pitch and clamped, and
the game's own HRTF bank (`0x36de70`) and map (`0x37f430`). It renders through
DOA3's `dsound_hrtf.c`, with 5849 truncating quantization. DOA2's 3D voices
are 11-22 kHz ADPCM; the APU resamples them in hardware, outside the game
image, with 8-point Lagrange interpolation (retail measurements in xemu PR
3105). Linear interpolation lost up to 7 dB in their top octave against the
XAudio2-resampled 2D voices; the runtime now uses the same 8-point Lagrange
(4 source samples of latency), and like the APU steps a new HRTF filter in
over one 32-sample frame. Tap decoding below matches retail single-tap
measurements (xemu PR 3105, nxdk-ex PR 36). DSOUND writes the
bank's bytes unchanged to the APU (`0x369cae`). Taps decode as sign, 3-bit
exponent and 4-bit mantissa, unnormalized: of the readings tried, only this
one gives DOA2's bank a louder near ear at every azimuth. Linear int8
low-passed every 3D voice. Routes 0-3 of a 3D voice carry the ears and later
routes the unfiltered voice; the center split (`0x366ae3`) pans a frontal
source -3 dB into center and -6 dB into the ears. Per-bin terms follow
`0x369565`. On stereo output the front/back split is off, so XTLK front bins
6/7 carry the HRTF ears and back bins 8/9 are silent. DOA2's 3D bins
`{6,8,7,9,2,10,3,22}` place center in slot 4, which enables the center term
(`0x366ae3`). Bin 10 uses the existing I3DL2 send.

The launcher's Surround 5.1 option (`--surround`, `RECOMP_AUDIO_SURROUND=1`)
selects 5.1. The kernel answers XC_AUDIO (setting
9, read by `XGetAudioFlags` `0x2bb8c7`) and GetSpeakerConfig (`0x364721`)
with surround plus AC3 (`0x00010002`), so the game and DSOUND take their own
surround branches. The host opens a six-channel master (FL FR C LFE BL BR,
the same order as bins 0-5) and routes those bins straight through. XTLK
front 6/7 go to FL/FR and rear 8/9 to BL/BR, doubled. For 3D voices,
`0x364b53` turns on the front/back split (`0x366a14`): with
p = clamp(((|az|/90 − 1)(1 − |el|/90) + 1) − 0.5, 0, 1), front bins and
center take 2000·log10(1 − p) and rear bins 2000·log10(p). Within half a
meter (distance × distance factor) p eases toward 0.5. The HRTF lookup
folds directions behind the listener onto the front response (`0x366bfe`
with its fold flag set by `0x369cae`). The reverb return stays on the front
pair. Stereo remains the default.

DSOUND's GP kernel (`0x380670`, loaded at P:0) DMAs bins 0, 2, 1, 4, 5 and 3 to
the encode processor; its stereo program (`0x01067d58`) mixes
L = FL + 0.707·C + 0.707·SL and R = FR + 0.707·C + 0.707·SR, dropping LFE.
The game's `xtalkamp.bin` effects 5-8 double XTLK bins 6-9 and effect 14
cancels crosstalk: each ear adds a one-pole low-passed (pole 0x7645a1, feed
0xf88313) copy of the other ear's output from 11 samples earlier, front pair
into bins 0/1 and rear pair into 4/5. Its outputs address bins through a
second X window (0xc00 + bin·0x20); the effects accumulate, so the window
must be the per-frame mix bins. The runtime doubles XTLK routes and runs the
canceller per 3D voice. The game's SetEffectData calls only touch effects
1-4 and 15-18 (FX bins 23-30). The I3DL2 reverb return now passes through
the same canceller as the front XTLK pair, left into bin 6 and right into
bin 7, at unity gain.
Deferred 3D values apply at once. MUTE3DATMAXDISTANCE, stereo 3D voices, cones,
modes, orientation, listener factors and I3DL2 sources remain unbound; DOA2
sets none of them.
Private notes hold actual graphics/audio startup and boot observations.

The 5849 GetTickCount boundary reads shared monotonic time and offers bounded
cooperative scheduler polling. D3D BlockUntilVerticalBlank and its two CRI
tail aliases use the native shared-vblank service. These platform seams let
the existing worker modules run; they do not force middleware load status.
Swap waits for the host to finish the previous frame as a guest wait, so those
vblank threads keep their 60 Hz refills of CRI's audio rings when the GPU
falls behind; a host-blocked Swap let the rings replay as echoes (issue #69).
The Xbox preempts the game at each vblank to run those threads, but here they
run only when the game yields. A game frame that used the whole refresh
halved their wakes and speech crackled with stale ring audio (issue #145), so
a late vblank waiter is handed the refreshes it missed, up to four. The frame
clock has no catch-up, for netplay determinism. There, a thread that already
woke for a refresh waits for the next one, and each Swap polls the scheduler
so the threads the new frame's vblank woke run before the game goes on. Both
CRI vblank threads (priority 9) yield right after each wake. A yield runs a
ready thread of the same or higher priority first, and lower ones only when
there is none. A plain round-robin handed the yield to the game (priority 8).
On the frame clock nothing preempts the game before the next frame, so the
voice streams refilled at 30 Hz online and the announcer, intro and win
quotes crackled. Online mode restarts the refresh grid on the frame clock, so
the vblank wakes at each frame's end on both players.

Movies no longer run CRI's Sofdec player. Its MPEG decoder ran on CRI's file
server thread, and one decode burst held every other guest thread, the audio
refills included, for up to 250 ms. `mwply_adapter.c` binds the fifteen player
calls the game makes (creation, the function table at `0x7c6430`, frames,
conversion, audio switch and volume, subtitles) and plays the file on a host
thread (`sfd_movie.c`). Every disc SFD is an MPEG-1 program stream with
MPEG-1 video, standard unencrypted ADX audio and a CRITAGS subtitle block in
private stream 2; pl_mpeg decodes the video, `adx_decoder.c` the audio, which
plays on host output slot 256. The four DOA2 movies are TMPGEnc encodes that
code intra DC at 11 bits and say so only in a `TMPGEXS` user-data tag;
`pl_mpeg_patch.cmake` patches the fetched pl_mpeg to decode them as FFmpeg's
`mpeg12dec.c` does. A stream whose SofdecStream video entry holds 1 and 3
at bytes 0x20-0x21, as the boot opening's two do, converts through Sofdec's
own table (`movie_color_model.c`, built as `0x3261e0` builds it), which darkens
and turns near-grey color grey; BT.601 showed the opening's storm green
(issue #131). CRI also checks the header version before reading that flag;
the port does not, since every DOA2 movie passes the check. The other movies
convert as BT.601. Frames are due on the
guest clock from the first status poll that finds the first frame decoded,
and late frames are dropped as Sofdec drops them. `mwPlyInitSfdFx` still runs
as guest code, since
it also sets up the ADX library the music uses. The surround movie soundtrack
(`ninja.aix`), music and voices still stream through CRI's ADX library.

Online Settings' VOICE OUTPUT row gets a third choice, OFF, in
`xvoice_adapter.c`, beside its manual lookup. The row's choice list
(`0x679860`) has a count, a value-to-slot map at +4, a slot-to-value map at
+0x1d and text ID arrays at +0x3c and +0x40, both `0x414064` (XBOX
COMMUNICATOR, SPEAKER). When the voice_settings page is built (`0x79a90`),
the list gets count 3, map entries for value 2, and a pool array of
`0x27b`, `0x27c` and `0x269` (OFF, already localized in all six languages).
This happens once per boot, because a reboot reloads the list. The custom
voice mask page (`0x79c30`) also gives this list to its PITCH SCALE slider,
whose values (0..100, `0x2ac500`) already index past it.
`live_voice_settings_update` (`0x2b1e90`) steps the profile byte `0x7fa4d5`
(`0x7ef8e0 + 0xabf5`, saved in `ups.dat`) with
`menu_wrap_index(byte *, dir, 0, 1)` (`0x2ac340`); for that byte only, the
bound call raises the top to 2. It then calls
`voicemail_set_speaker(value)` (`0x2a6a50`, also called by
`live_main_menu_enter` `0x2a91b0`), which writes `g_voice_output`
(`0xf24b08`) and routes each talker (`remote_talker_apply_routing`
`0x2a65c0`: zero is headset, any other value is speaker).
`voicemail_start_play` (`0x2a6c90`) also gives that value to an XHV method
(vtable +0x64), so the bound call applies OFF as SPEAKER and the game only
sees 0 or 1. `voice_reset_talkers` (`0x2a7120`) resets `g_voice_output` to
0 at `0x2a7174`, so the host reads the profile byte instead:
`recomp_voice_output_off()` is true for OFF or for Voice Chat Off. Then the
XVoice headphone and every DirectSoundStream stay quiet (only XHV's
`0x2c42d2` creates streams, so music and effects are not affected), the
XVoice mic fills silence with the microphone closed, `live_voice.c` neither
captures, sends nor plays, and the local lobby row shows the muted icon
(`lobby_voice_icon`). None of these addresses is in the rollback hash.

## Determinism checks

Rollback replays frames, so a replayed frame must reproduce the first pass
exactly. `RECOMP_FRAME_CLOCK=1` replaces the host clock with a frame-locked
guest clock: every read inside a frame returns the frame's end, plus a 1 us
tick per read (`RECOMP_FRAME_CLOCK_TICK_NS`) so loops that poll the counter
reach their deadline. Live ignores both variables: each changes guest time, so
two players with different values would play different fights. Each Swap advances 1/60 s. A real Present is held to a
1/60 s host grid, so a display that accepts presents faster than 60 Hz does
not run the guest fast. A skipped wait (a vblank wait, or the scheduler
idling until the next timer) jumps the counter to its deadline; a wait that
ends by the next frame's end moves time inside the current frame only. A
wait whose deadline is more than two frames past the frame start moves
the next frame's start to that deadline, so that Swap advances further. A
refresh at the current time counts as reached, or every frame that waited
for vblank would span two. A thread or timer deadline within 10 us of the
current time is due: Swap advances 16,666,666 ns, so a thread sleeping one
60 Hz period (166,667 x 100 ns) woke 34 ns past the next frame's end and
waited a second frame. The scheduler slice a clock read offers is gated
on guest time, so a replay preempts at the same points.

`RECOMP_SYNCTEST=1` saves state at `RECOMP_SYNCTEST_START`, replays
`RECOMP_SYNCTEST_FRAMES` frames (default 1) and compares; `loop` keeps
checking. It implies the frame clock unless that is set to `0`, exits 0 on a
match, 2 on a mismatch and 3 when the saved state cannot be rewound, and in
`loop` waits 60 frames after such a skip. `RECOMP_SYNCTEST_VERBOSE=1` dumps
the first differing bytes.

The state is a table of modules (`synctest_modules.c`): CPU and FPU, clock
and vblank marks with each thread's last refresh, XAPI fibers, guest
threads, file positions and the handle table, kernel allocations, the guest
heap cursors, input, the D3D8 device, frame and render-state models with
completed visibility counts, the resource adapter's table of owned
resources, the DirectSound device, buffers and effects, the frame data,
combo and hold trackers, the hit voices, and the add-on costumes' maps and
cloth. Guest RAM rewinds through
`guest_snapshot.c`. The compare skips host-scheduled ranges: audio worker
counters, QPC bookkeeping, the lens flare's visibility counts
(`0xe5d728`-`0xe5d768`), XAPI fiber and guest thread stacks, and the whole
reserved final MiB (`0x03f00000`-`0x04000000`): the startup thread's stack,
kernel data and the PCR page.

On Windows, fibers are saved as plain data: each parked fiber's captured
CONTEXT and the live part of its native stack, up to 64 KiB. The running
fiber (its stack is the caller's), a converted thread's fiber and a fiber
whose stack does not fit are not rewound. Deleted fibers stay parked and
native fiber objects restart in place, so a saved state that still names one
stays valid. Linux and macOS keep a parked fiber's registers on its stack,
so they save the stack pointer and the live stack, with the same limits.

Some frames cannot be rewound and are skipped rather than reported:

- A Present from the display mode change (`0x28284f`) instead of the frame
  loop (`0x282947`): the rewind resumes the host in the frame loop's native
  continuation.
- A frame that opened a save file for writing, creating or deleting, wrote
  or changed one, or that ends inside a save transaction: save storage is
  host disk, outside the snapshot.
- A save taken on another guest thread, or before a guest thread's native
  fiber was created or replaced.
- A save from before the DirectSound effects image was replaced, released or mutated.
- A frame boundary with a guest thread waiting on a host read: the worker may
  still be writing guest RAM. SyncTest makes reads synchronous, so this
  does not happen while it runs.

On this branch a loop run from frame 600 through the scripted Story fight
and back to the menus matched 6,295 frames with no mismatch. It skipped three
display mode changes and one save. With asynchronous reads, 102 more frames
were skipped. With the owned-resource table in the state, a loop run of 540 s
matched 15,636 frames, from 601 to 16,724, through the Story fights and their
stage loads; it skipped five display mode changes, two saves and one frame
whose guest thread could not be rewound.

`RECOMP_ROLLBACK=loopback` keeps the same state in a ring of saves
and rewinds it on mispredicted input; `docs/rollback-netcode.md` describes
the run. It uses the frame clock and synchronous reads as SyncTest does.

## Decompiled game functions

The hottest lifted game functions of a rollback re-run frame have
hand-decompiled replacements in `recomp-runtime/game_*.c`, one file per
group. `recomp_lookup_manual()` binds them through
`recomp_game_decomp_lookup_manual()`. `RECOMP_DECOMP` selects the groups:
unset binds all, `none` binds none (the lifted reference), and a comma list
binds only the named groups. `tools/doa2u/function_status.json` lists each
bound function with its source and symbol.

A replacement must leave guest RAM identical to the lifted body, or rollback
peers diverge. Each group, and all groups together, gave the same guest RAM
as `RECOMP_DECOMP=none` after the scripted boot, menus and a Story fight
(loopback, frame 600). A lag 4 loopback run with all groups bound also
matched. With all groups bound, a SyncTest loop matched 12,028 frames (601
to 12,933) with no mismatch. Two netplay sessions paired a lifted runner with
a runner that had all groups bound, once as host and once as joiner, at 40 ms
delay. Each ran 3,600 frames with no desync over 5 guest RAM checks.

Exactness covers more than the result:

- Game code reads leftover stack. Light setup copies a word that an earlier
  call left in the argument area, and `render_vec4_remove_axis` (`0x283c60`)
  reloads 16 bytes over a 12-byte scratch, so its fourth lane is old stack.
  A replacement makes its pushes, spills and guest calls at the original's
  stack depth, and writes the final frame image the original leaves.
- `kernel_call_guest` pushes 0 as the return address. Where that word
  survives below ESP, push the original CALL's return address instead.
  `game_render_state.c` does this; without it a netplay session from boot
  desynced at frame 600, which the scripted check did not reach.
- `fighter_strand_update` (`0x591a0`) reads EAX left by an earlier callee.
  A replacement keeps every register a caller reads.
- SSE math is single precision in the original order; x87 math is double,
  rounded where the original stores.

`game_library_hot.c` is a temporary exception to replacing library code
wholesale: it holds exact copies of the CRI ADX decoder (`0x30bf90`,
`0x30c280`) and the SDK matrix multiply (`0x2bffba`) until native
replacements exist, because both are hot in rollback re-runs.

These functions stay lifted:

- `world_matrix_orthonormalize` (`0x63630`) and `node_list_transform`
  (`0x63780`): the leftover-stack lane above reaches `g_matrix_current`.
- `bone_segment_distance` (`0x144940`) and `sweep_triangle_callback`
  (`0x14a6c0`): not yet exact; no replacement is kept.
- `fighter_cloth_strand_update` (`0x51f20`) and `fighter_strand_update`
  (`0x591a0`): not yet decompiled.

In three interleaved lag 4 loopback runs, a re-run frame took 3.7 to 4.8 ms
lifted and 2.9 to 3.1 ms with all groups bound.


## Remaining work

The [roadmap](https://github.com/NoRain211/doa2u-re/issues/3) tracks the
order of work to feature complete, and the
[acceptance matrix](https://github.com/NoRain211/doa2u-re/issues/9) lists the
flows each platform must pass.

Online libraries and dashboard/update binaries are present on the disc.
`live_xapi.c` replaces the game's XOnline and XNet libraries, and Live fights
run on the rollback session; `docs/xbox-live.md` covers the matchmaker,
identity and limits. Live starts unless the runner has `RECOMP_LIVE=0`, and a
Loopback session (`RECOMP_ROLLBACK=loopback`) or a synctest (`RECOMP_SYNCTEST`)
keeps it off. Off, XNetStartup returns the native
offline policy error WSASYSNOTREADY without creating a console network stack,
link queries return disconnected flags and the game handles that failure. PHY
initialization reports hardware unavailable either way.

Record each observed frontier privately. A public model-test pass or a
completed lift alone is not a gameplay result.

## DOA1 Ultimate

Both retail discs carry `Doa1.xbe` alongside `DOA2.xbe`. The shared XDK 5849
adapters (`xdk5849_config.h`/`.c`) take a per-title address table so DOA1U binds
its own entry points (`doa1u_sdk_config.c`, `doa1u_manual.c`, `doa1u_runner.cpp`)
while reusing the native runtime, presenters, audio and input libraries without
DOA2U-only game hooks. `doa1u_runner.cpp` enables `recomp_kernel_hide_doa2_flag`
in `kernel_file.c` so `Doa1.xbe` does not chain-launch `d:\doa2.xbe` when run
from an unmodified Disc 2 tree.

DOA1U's lift metadata lives in `tools/doa1u/seed_functions.json` and
`tools/doa1u/functions/00.json`..`13.json`. `tools/build_game.py` lifts DOA1U
into `private/program-doa1u/` and builds `recomp_doa1u_runner` (plus
`recomp_doa1u_runner_vulkan` on Windows) alongside DOA2U in one CMake pass
(`--doa2u-only` and `--doa1u-only` select a single title). Launch DOA1U with
`python tools/run_game.py --game doa1u --play`.
