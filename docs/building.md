# Building on macOS and Linux

The runner also builds natively for macOS (Apple Silicon or Intel) and Linux
x86-64, including SteamOS. It is the same lifted program and runtime as the
Windows build; only the host layer differs:

> [!IMPORTANT]
> **To play online with Windows and other release players, download the
> `-macOS.zip` or `-Linux.zip` asset from the
> [latest release](https://github.com/NoRain211/Shizzo2U/releases/latest)**
> instead of cloning `main`. Release ZIPs pin a shared `NETPLAY` build
> fingerprint across all three platforms and support in-launcher updates; a
> `git clone` of `main` moves ahead of the release whenever the runtime
> changes, so its sessions are invisible to release players. Online matchmaking
> also requires matching `mods/` (including the DOA3 Booster Pack costumes
> imported automatically during the build) and Christie imports.

| | Windows | macOS | Linux |
|---|---|---|---|
| Rendering | Direct3D 11, or Vulkan or Direct3D 12 through SDL_GPU | Metal through SDL_GPU | Vulkan through SDL_GPU |
| Draw shaders | HLSL, D3DCompile (SDL_GPU: shaderc, then SDL_shadercross for Direct3D 12) | the same HLSL, shaderc and SPIRV-Cross | the same HLSL, shaderc |
| Audio | XAudio2 | SDL3 (CoreAudio) | SDL3 (PipeWire, PulseAudio or ALSA) |
| Input | SDL3 gamepads, keyboard | same | same |
| Fibers and threads | Win32 | `win32_compat.c` and `fiber_switch_*.S` | same |

Both presenters build their draw shaders from one HLSL source
(`recomp-runtime/d3d_draw_shader.cpp`), so a shading fix reaches every
platform. Windows builds a second runner, `recomp_program_runner_vulkan.exe`,
with the SDL_GPU presenter; the launcher's Renderer setting picks it, and the
build fetches LWJGL's `shaderc.dll` for it, plus SDL_shadercross and
Microsoft's `dxcompiler.dll` and `dxil.dll` for Direct3D 12. It compiles
SDL3 from source, with a fix for an SDL Direct3D 12 crash
(`recomp-runtime/sdl3_d3d12_patch.cmake`). The rendering
differences listed below apply to it too; it keeps XAudio2. The macOS and
Linux host layer comes from the sister projects
[doaxbv-re](https://github.com/NoRain211/doaxbv-re) and
[doa3-re](https://github.com/NoRain211/doa3-re).

The Renderer setting's D3D 12 choice starts that runner with
`SDL_GPU_DRIVER=direct3d12`, which needs the two DXC DLLs beside it; its Vulkan
choice stays on Vulkan whether or not they are present.

Both presenters keep every compiled draw shader in `private/shader-cache` and
load it at the next start. The build now fills that folder itself: after the
runners link, `tools/build_game.py` runs each one with `--precompile-shaders`,
which compiles the boot shaders for every resolution, MSAA count and frame
generation choice without opening a window or a GPU device, so the first
launch after a build or update compiles nothing during play. A failed pass
only warns; the game then compiles those shaders at boot as before.
The SDL_GPU presenter also keeps a small `.pipeline` record there for each
graphics pipeline a game draw needed, except those whose vertex program is not
one of the boot shaders. The next start with the same backend, resolution, MSAA
and depth format builds the recorded ones in the background at boot, so fewer
first draws stall. A draw still waits for a pipeline that is being built then,
and builds one itself that the background pass has not reached or that has no
record.
`RECOMP_SHADER_CACHE` names a different folder.

The Windows build also includes the optional DXR 1.1 RTGI backend for the
Direct3D 11 presenter. CMake option `RECOMP_ENABLE_RTGI` (on by default;
`-DRECOMP_ENABLE_RTGI=OFF` turns it off) builds it only when a `dxc` executable
is found, in the DXC binaries the build fetches for SDL_shadercross or on
`PATH`. Otherwise CMake prints `RTGI disabled: DXC executable not found` and
builds without it.

## Build from the launcher

`./launcher.sh` opens on its GAME page. Choose
your Disc 2 ISO with DISC 2 ISO, or drop it on the window, and the build starts
automatically. The page shows the elapsed time and the build's latest line, and
keeps the full output in `private/build.log`; leaving while it runs asks twice,
then stops it.
When it finishes, choose START GAME on the same page.

The build looks for optional soundtracks near Disc 2 and in common game
folders and lists what it found before it imports anything. Choose **Use All** to
take every image found, **Skip** to leave one out, **Add Disc** to supply a missing
one or **Continue** to go on without it. On the command line, use `--doa3`, `--doa4` or `--doax` with an
Xbox or Xbox 360 image or extracted folder. Use `--doad` with a decrypted
Dimensions `.cci`, `.3ds` or extracted RomFS. Pass `--no-optional-discs` to
skip automatic discovery and prompts. Explicit paths still work. A disc left out
of an ISO build is not imported at later game starts or updates either, until you
choose it again.

The Linux package ships a prebuilt launcher, so this page needs nothing
installed. The build it starts still needs the tools below; on SteamOS it runs
`build_steamdeck.sh`, which sets up its own container. On macOS the launcher
compiles on first use and needs the Xcode command line tools.

## macOS

Install CMake, Ninja, SDL3, the shader tools and Python 3.12 or newer:

```bash
brew install cmake ninja sdl3 shaderc spirv-cross python@3.13
```

Homebrew has no `extract-xiso`. Build it from
[XboxDev/extract-xiso](https://github.com/XboxDev/extract-xiso) and put it on
`PATH`, or pass its location with `--extractor`:

```bash
git clone https://github.com/XboxDev/extract-xiso.git
cmake -S extract-xiso -B extract-xiso/build && cmake --build extract-xiso/build
```

The lifter needs Capstone 5.0.7. Extract the `-macOS.zip` release asset (for
online play with release players) or clone the repository for development.
Homebrew's Python refuses a global `pip install`, so put it in the virtual
environment the scripts look for:

```bash
# Release ZIP (recommended for playing online):
cd DOA2U-<version>
# Or for development from source (pairs online only with matching commits):
# git clone --recurse-submodules https://github.com/NoRain211/Shizzo2U.git
# cd Shizzo2U

python3.13 -m venv private/venv
private/venv/bin/pip install capstone==5.0.7
```

Then build from your Disc 2 ISO:

```bash
./build_game.sh /path/to/disc2.iso --extractor extract-xiso/build/extract-xiso
```

Lifting takes several minutes; building again skips it while the generated
program still matches the executable and the lifter. The generated program is
checked against the same manifest hash as the Windows build, so a different
lifter or input stops the build before it compiles. The ISO is extracted once
into `private/imported-disc`, about 4.1 GB, and moved to `private/play-disc`
once the build succeeds.

`./launcher.sh` opens the same menu as the Windows launcher: choose **DOA2
Ultimate** or **DOA1 Ultimate** under **Title** on the **GAME** page, plus
resolution, MSAA, SMAA, sharpening, lighting, texture filtering, dynamic
shadows, global illumination and widescreen on **VIDEO**, stereo or 5.1 on
**AUDIO** and, for DOA2 Ultimate, the intro skip on **GAMEPLAY**. **Start Game**
on the **GAME** page saves them to `private/launcher.json` and starts the chosen
game. A
`private/launcher-background.png` (or `.jpg` on macOS) replaces its backdrop.
`./run_game.sh` starts the last chosen game with the saved choices, and
`./run_game.sh --play --game doa1u` or
`./run_game.sh --play --resolution 1080 --msaa 4 --widescreen` starts with
explicit ones. As on Windows, the game keeps its cache and saves in
`private/play-disc` and each session's log in `private/play-logs`.

## Linux and SteamOS

Linux renders with Vulkan and compiles shaders at run time with shaderc, so
the host needs `libshaderc_shared.so.1` (SteamOS includes it) or, on Debian
and Ubuntu, `libshaderc.so.1` from the `libshaderc1` package.

Build in an x86-64 distribution with CMake, Ninja, a C++17 compiler, Git,
Python 3.12 or newer with the `venv` module and SDL3's build dependencies.
A fresh container has none of these. `./install_deps.sh` installs them with
apt, dnf or pacman (`--print` only shows the command). On Ubuntu 24.04 or
Debian 13 the same packages are:

```bash
sudo apt install build-essential clang cmake ninja-build git python3-venv \
    libarchive-tools libshaderc1 libvulkan1 mesa-vulkan-drivers \
    libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxi-dev libxss-dev \
    libxkbcommon-dev libwayland-dev libegl-dev libasound2-dev libpulse-dev \
    libpipewire-0.3-dev libudev-dev libdbus-1-dev libxtst-dev
```

`libarchive-tools` provides `bsdtar`, which unpacks Gultigargar's costume pack;
without it the build skips that pack.

When no `extract-xiso` is on `PATH`, the build downloads upstream's pinned
Linux release into `private/` and checks its SHA-256. That binary needs
glibc 2.34 or newer; on other systems, build `extract-xiso` as in the macOS
section and pass it with `--extractor`. `build_game.sh` builds SDL3 when the
distribution has none:

Extract the `-Linux.zip` release asset (for online play with release players)
or clone the repository for development, then run `build_game.sh` from that
folder. `build_game.sh` sits at its top level, so `No such file or directory`
means you are in the wrong folder (`ls` should list it). Quote the ISO path if
it contains spaces:

```bash
# Release ZIP (recommended for playing online):
cd DOA2U-<version>
# Or for development from source (pairs online only with matching commits):
# git clone --recurse-submodules https://github.com/NoRain211/Shizzo2U.git
# cd Shizzo2U

./build_game.sh "/path/to/disc2.iso"
```

`build_game.sh` creates `private/venv` and installs Capstone there itself, and
stops at once if CMake, Ninja, Git or a C++ compiler is missing.

The build compiles with Clang when `clang` and `clang++` are on `PATH`, as
the Windows and macOS builds do, and with the system compiler otherwise; set
`CC` and `CXX` to choose another. It runs as many compile jobs as the CPU has
threads while every generated chunk still fits in the free memory: each takes
up to about 0.3 GB with Clang and 0.6 GB with GCC. On a 16-thread PC with
Clang 18 and at least 8 GB free (enough to run all 16 jobs), lifting,
configuring, compiling and shader precompilation finish in about 2 minutes.

SteamOS has a read-only system and no compiler. On a Steam Deck, keep the
checkout under your home folder, open Konsole in Desktop Mode and run:

```bash
./build_steamdeck.sh "/path/to/disc2.iso"
```

It installs distrobox into `~/.local` when it is missing, creates an Ubuntu
24.04 container named `doa2u-build` that shares your home folder, runs
`./install_deps.sh` there and then `./build_game.sh`. The ISO must be under
your home folder too. The finished checkout runs on SteamOS itself. To do it
by hand, create a container with `distrobox create --name doa2u --image
ubuntu:24.04`, enter it and run `./install_deps.sh` and `./build_game.sh`.

`./launcher.sh` opens a
gamepad-friendly settings screen with the Windows launcher's pages (GAME with
Start Game, Disc 2 ISO and Import Disc, VIDEO including VRR, AUDIO, GAMEPLAY
including Key Bindings, JUKEBOX with Music Folder, and UPDATES), then starts
the game; `./run_game.sh` starts the game with the saved choices. Disc images
dropped on the launcher are detected with `tools/import_soundtrack.py --detect`:
Disc 2 starts a build, and DOA3, DOA4, DOAXBV or Dimensions imports its
soundtrack and supported extras (DOA3 costumes and Christie, DOA4 hit voices,
costumes and slope throws, DOAXBV swimsuits; DOA4 imports on Linux require `ffmpeg`
with the `xma1` decoder installed on the system running the launcher). PlayStation
DOA and DOA2: Hardcore discs import their costumes. The launcher draws crisp TrueType text
with the system sans-serif font through `tools/stb_truetype.h`, falling back
to SDL's built-in font when none is installed.

For Steam Game Mode, add `launcher.sh` (or `run_game.sh`) with **Add a
Non-Steam Game** in Desktop Mode. Under Steam the game and launcher open full
screen. If one controller drives two player ports, turn Steam Input off for
that shortcut.

## Updating

Release ZIP installs update from the launcher's **Updates** page and rebuild
automatically on the next launch. A game started without the launcher
(`DOA2U.exe`, `run_game.sh`) also asks GitHub for a newer release in the
background, and shows a notice at the start and on entering DOA ONLINE. The
launcher's **Check at Startup** row (`checkUpdates` in `private/launcher.json`)
or `RECOMP_UPDATE_CHECK=0` turns that off.

For a source checkout, pull into the same clone and rebuild with `--update`;
the build reuses the disc in `private/play-disc`, keeps Capstone pinned,
imports any missing DOA3 Booster Pack costumes and mod costume packs, and
leaves your saves there.
Check out the latest release tag (e.g. `git checkout v0.8.1`) if you want a
clone to match release players in online matchmaking:

```bash
cd Shizzo2U  # or doa2u-re, for a clone made before the rename
before=$(git rev-parse HEAD)
git pull
git diff --stat "$before" HEAD -- tools/xboxrecomp tools/doa2u/functions
git submodule update --init --recursive
./build_game.sh --update
```

On Steam Deck, run the last line in the build container instead (the PATH
finds the `distrobox` that `build_steamdeck.sh` installed in `~/.local`):
`PATH="$HOME/.local/bin:$PATH" distrobox enter doa2u-build -- ./build_game.sh --update`.

The build lifts again only when the update changed the lifter or the function
list, and `--update` verifies the lift against the validated program hash. If
it cannot find the disc, run it once with the ISO path as before.

## Differences from the Windows build

- MSAA stops at the 8x SDL_GPU supports (Apple GPUs at 4x); a higher choice
  falls back as on Windows. SMAA runs the same upstream shader, and CAS
  sharpening follows it. With MSAA, dynamic shadows, SSGI and motion vectors read a copy of the
  depth that the scene's draws write and resolve, since SDL_GPU cannot sample
  a multisampled depth.
- SDL_GPU has no geometry shaders or occlusion queries. Wide and antialiased
  lines are expanded on the CPU, a draw's coverage probe rasterizes on the
  CPU, and the glare fade's visibility tests count passing samples with an
  additive pass. The presenter tests check all three against the Direct3D 11
  results.
- Metal samplers have no LOD bias, so on macOS the shader adds each
  sampler's bias. Vulkan applies it in the sampler, as Direct3D 11 does.
- Depth is 32-bit float with 8-bit stencil, as Apple and AMD GPUs lack D24S8.
- The I3DL2 reverb is FAudio's reimplementation of XAudio2's reverb
  (`recomp-runtime/audio_reverb.cpp`).
- `RECOMP_D3D_PRESENT_LOG` is a Direct3D 11 feature. `RECOMP_D3D_VRR` needs
  the immediate present mode; without it the game logs `vrr unsupported` and
  keeps vsync.
- `RECOMP_D3D_MOTION_VECTORS=1` makes both renderers derive camera motion
  vectors each frame, the input a temporal upscaler such as DLSS needs.
  `RECOMP_D3D_JITTER=1` also offsets the 3D scene by a sub-pixel Halton (2, 3)
  pattern of 8 phases, which shimmers without an upscaler, and
  `RECOMP_D3D_MOTION_DEBUG=1` blends the vectors over the scene: grey is
  still, hue is direction and colour strength is length, full at 16 pixels.
  Draws inside a visibility test take no jitter, so the glare fade's counts
  stay as before. Objects that move on their own get the camera's motion for
  now, and the hair and cloth the game skins on the CPU always will.
  `recomp-runtime/d3d_motion.h` describes the passes. On Direct3D 11,
  [DLAA](features.md#setting-up-dlaa) turns both on by itself.
- `RECOMP_AUDIO_CAPTURE` records SDL's dry mix as a float WAV and does not
  stop after 60 seconds.
- `RECOMP_HEADLESS=1` hides the window, for scripted runs.

## Runtime tests

```bash
cmake -S recomp-runtime -B build/recomp-runtime -G Ninja
cmake --build build/recomp-runtime
ctest --test-dir build/recomp-runtime --output-on-failure
```

These build test executables, not the game runner, and need no game files.
The presenter test renders on the GPU; on a Linux machine without one, set
`SDL_VIDEO_DRIVER=offscreen` and install Mesa's lavapipe.
