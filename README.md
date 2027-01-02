<div align="center">

# Shizzo2U

**An Xbox fighting game, running natively on Windows, macOS and Linux. No emulator. Online play with rollback netcode.**

[![Latest release](https://img.shields.io/github/v/release/NoRain211/Shizzo2U?label=alpha)](https://github.com/NoRain211/Shizzo2U/releases/latest)
[![CI](https://github.com/NoRain211/Shizzo2U/actions/workflows/public-ci.yml/badge.svg)](https://github.com/NoRain211/Shizzo2U/actions/workflows/public-ci.yml)
[![License: GPL-3.0-or-later](https://img.shields.io/badge/license-GPL--3.0--or--later-blue)](LICENSE)
![Platform: Windows | macOS | Linux](https://img.shields.io/badge/platform-Windows%20%7C%20macOS%20%7C%20Linux-0078D6)

[Download](https://github.com/NoRain211/Shizzo2U/releases/latest) ·
[All features](docs/features.md) ·
[Report a bug](https://github.com/NoRain211/Shizzo2U/issues)

Sister projects: [Shizzo3](https://github.com/NoRain211/Shizzo3) ·
[ShizzoX](https://github.com/NoRain211/ShizzoX)

<a href="https://discord.gg/56TGGxZnE3"><img src="https://img.shields.io/badge/Join%20the%20Discord-5865F2?style=for-the-badge&logo=discord&logoColor=white" alt="Join the Discord" height="30"></a>

[![Support me on Ko-fi](https://ko-fi.com/img/githubbutton_sm.svg)](https://ko-fi.com/norainsrecomps)

</div>

> [!IMPORTANT]
> This project ships **no game files**. You need your own legally obtained copy
> of the game's Xbox release (USA), Disc 2. It is not affiliated with or
> endorsed by the game's rights holders.

## What is this?

A PC port of the Xbox classic, made by translating the original game code
into a program your computer runs directly. It plays like the Xbox version,
at 60 fps, but at up to 4K, in widescreen, and with a few extras.

## Highlights

- **Two games from one disc**: **DOA2 Ultimate** and **DOA1 Ultimate**.
- **Up to 4K and widescreen**, including 21:9 and 32:9 ultrawide, with
  anti-aliasing, sharpening and **120–240 fps interpolation** (the game still
  runs at 60 Hz).
- **Online play** through the game's own Xbox Live menus, with rollback
  netcode. See [Xbox Live](docs/xbox-live.md).
- **48 kHz Opus voice chat, text chat and DOA TV spectating.**
- **Any controller**: Xbox, PlayStation and others, or the keyboard. Rebind
  buttons from the game's Options menu.
- **Everything unlocked** from the start, or earn it yourself if you prefer.
- **Playable Christie**, imported from your own Japanese or European DOA3 disc.
- **Imported costumes** from DOA1, DOA1 Ultimate, DOA2: Hardcore, DOA3 and
  DOA4, plus **DOAXBV and Xtreme 2 swimsuits**, all built from your own discs.
  See [DOAXBV swimsuits](docs/doaxbv-swimsuits.md).
- **Jukebox** with the game's music, plus the soundtracks of the series' third and
  fourth games from your own discs, and the option to swap any track in the game.
- **Hit voices** from your own copy of the series' fourth game, since this
  game's fighters are silent when hit.
- **Training tools**: **Frame Data, Frame Meter and Hold Feedback**.
- **Extras**: a dynamic KO replay, combo damage and stun readouts, life bar
  colours, a free camera for screenshots.
- **Mods and texture packs**: drop files in a folder, no rebuild needed. See
  [how to use mods](docs/features.md#mods-custom-textures-and-prompts).
- **Steam Deck** support.

The full list, with every option explained, is in
[Features and status](docs/features.md). Not everything has been played through:
see [what is verified and what is experimental](docs/features.md#status-and-known-issues).

## How to play

You need **Windows 10/11 (64-bit)**, **macOS**, or **Linux / Steam Deck**, about
**6 GB** free, an internet connection for the first setup, and your **Disc 2 ISO**.

1. Download your platform's ZIP (`DOA2U-<version>.zip`, `-macOS.zip`, or `-Linux.zip`) from the
   [latest release](https://github.com/NoRain211/Shizzo2U/releases/latest) and
   extract it to a short path, such as `C:\Shizzo2U`.
2. On Windows, open `Launcher.exe` and drag your ISO onto it. Setup takes about 10
   minutes, builds both **DOA2 Ultimate** and **DOA1 Ultimate** from the same disc, and
   needs nothing else installed. If your disc has no **DOA1 Ultimate** or it cannot be
   built, setup says so and still builds **DOA2 Ultimate**. On macOS, Linux, or Steam Deck, install
   the prerequisites in [building on macOS and Linux](docs/building.md) (or the ZIP's
   `README.txt`) and run `./launcher.sh` or `./build_game.sh`.
3. Choose **DOA2 Ultimate** or **DOA1 Ultimate** in **Title** on the **GAME**
   page, pick your settings, and press **Start Game**.

> [!NOTE]
> For **online matchmaking across platforms**, download the release ZIP rather than
> cloning `main`. Matchmaking only pairs players with the same build and mod set
> (including the DOA3 Booster Pack costumes imported during setup).

After that, `DOA2U.exe` starts the last chosen game straight away with your settings.
Press **F11** for fullscreen. Offline, hold **Back** for two seconds to quit.

**Keyboard (player 1):** arrows move, Z/X are A/B, A/S are X/Y, Q/W are
White/Black, E/R are the triggers, Enter is Start, Backspace is Back.

## Reporting bugs

[Open an issue](https://github.com/NoRain211/Shizzo2U/issues) saying what you
did and what happened. Attach the last lines of the newest log in
`private\play-logs` (or `private\build-logs` if setup failed). Please don't
upload game files, saves or whole logs.

## Decompilation progress

The game runs as translated code today. The long-term goal is to rewrite it,
function by function, into readable source. So far about **1% of the game-owned
functions** have been replaced by hand-written C, each built into the runner and
covered by tests:

<!-- replaced-code:start -->
| Game-owned code replaced by hand-written C | Replaced | Total | Share |
| --- | ---: | ---: | ---: |
| Functions | 109 | 9,568 | 1.14% |
| x86 code bytes | 45,106 | 2,948,339 | 1.53% |
<!-- replaced-code:end -->

The table below is something else: the reverse-engineering registry kept in
Ghidra. It covers only the functions that have a name so far, not the whole
game. **Annotated** means a function has been studied and commented, **not**
rewritten, so its percentages are not the share of the game that is now source.
**Bound / tested** also counts host replacements of library functions.

<!-- function-status-grid:start -->
| Area | Named | Annotated | Bound / tested | Total | Past named |
| --- | ---: | ---: | ---: | ---: | ---: |
| Game | 728 | 617 | 111 | 1,456 | 50% |
| CRI middleware | 68 | 82 | 15 | 165 | 59% |
| SDK / CRT | 143 | 131 | 6 | 280 | 49% |
| Sdk Xvoice | 42 | 0 | 2 | 44 | 5% |
| Untagged | 711 | 508 | 6 | 1,225 | 42% |
| **Total** | **1692** | **1338** | **140** | **3,170** | **47%** |
<!-- function-status-grid:end -->

## For developers

Building from source, tests, packaging and the decompilation registry are in
[Development](docs/development.md). Read [bring-up](docs/bring-up.md) before
changing the runtime. The [docs index](docs/README.md) lists everything else,
and [CONTRIBUTING](CONTRIBUTING.md) says how to help.

## AI assistance

This project uses large language models and AI coding agents extensively for
code, reverse-engineering analysis, debugging, tests and documentation. Their
output can contain mistakes; changes are reviewed and tested, and unverified
behavior is tracked as such.

## License

Original code and documentation are licensed under
[GPL-3.0-or-later](LICENSE); see also [NOTICE](NOTICE). Third-party components
keep their own licenses. The license grants no rights to the game or its assets.
