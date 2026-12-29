Dead or Alive 2 Ultimate native macOS port - 0.8.3
==================================================

This is an early build. It contains no game files. You
build the game yourself from your own copy of Dead or Alive Ultimate
(Xbox, USA), Disc 2. Other regions, versions and Disc 1 are refused.

What you need (macOS on Apple Silicon or Intel):

- Homebrew (https://brew.sh). Run this command in Terminal to install the
  build tools and FFmpeg with the `xma1` decoder for DOA4 imports.

      brew install cmake ninja sdl3 shaderc spirv-cross python@3.13 ffmpeg

- The Xcode command line tools, for the settings window and extract-xiso:

      xcode-select --install

- extract-xiso, which Homebrew does not have. Build it once:

      git clone https://github.com/XboxDev/extract-xiso.git
      cmake -S extract-xiso -B extract-xiso/build
      cmake --build extract-xiso/build

- An internet connection for the first build, your Disc 2 as an Xbox ISO,
  and about 6 GB of free space.

Build (once; lifting and compiling take several minutes):

1. Extract this ZIP to a new folder and open Terminal in that folder.
2. Give the build its own Python packages:

      python3.13 -m venv private/venv
      private/venv/bin/pip install capstone==5.0.7

3. Build from your ISO. The ISO is only read:

      ./build_game.sh /path/to/disc2.iso --extractor /path/to/extract-xiso/build/extract-xiso

4. Wait for "Build complete", or "Built without DOA1 Ultimate" if DOA1
   Ultimate could not be built. DOA2 Ultimate is checked against the exact
   program the developers tested; any difference stops the build.

Or build from the launcher: ./launcher.sh opens on its GAME page.
Choose your Disc 2 ISO with DISC 2 ISO, or drop it on the window,
and the build starts automatically. The launcher shows progress, keeps the
full output in private/build.log, and asks twice before it stops a build.
The launcher compiles on first use with the Xcode command line tools.

Choose GAME > IMPORT DISC or drop a DOA3, DOA4, DOAXBV, or decrypted
Dimensions disc image or folder onto the launcher to import soundtracks and
extras. A DOA3 disc also adds costumes and playable Christie (Japan 3.1 /
Europe 3.2), a DOA4 disc also imports hit voices, costumes and Christie's
slope throws, and a DOAXBV disc sets up swimsuits. DOA2: Hardcore (PS2, USA)
and Dead or Alive (PlayStation, USA; select the .cue with its .bin files beside
it) discs add costumes. The game installs NumPy and Pillow in private/venv
automatically when a costume import needs them. Keep
your disc accessible and connect to the internet for the first import. See
private/import.log for details.

Play: ./launcher.sh opens a menu mirroring the Windows launcher: Start Game,
DOA2 Ultimate or DOA1 Ultimate under Title, Disc 2 ISO and Import Disc on GAME;
resolution, display mode, VRR, aspect ratio, frame rate, MSAA, SMAA,
sharpening, lighting, texture filtering, dynamic shadows and global
illumination on VIDEO; stereo or 5.1 and Hit
Voices on AUDIO; intro skip, unlocks, CPU costumes, dedication card, Stage
Select layout, free camera, swimsuits, texture dump, keyboard player and Key
Bindings on GAMEPLAY; and Music Folder on JUKEBOX. Disc images or folders can
also be dropped on the window: Disc 2 builds the game, and DOA3, DOA4, DOAXBV
or Dimensions discs import their soundtracks and extras. Choose START GAME on
the GAME page. Settings that apply only to DOA2 Ultimate are hidden while DOA1
Ultimate is selected.
Arrow keys move and change values, Q and E switch pages, Return or Space
selects and Esc goes back; the mouse works too. It saves the choices and
starts the chosen game.
./run_game.sh plays again with the saved choices (add --play --saved --game doa1u
or --play --saved --game doa2u to pick one). The
first launch copies about 700 MB of the game's disc archives into its
hard-disk cache, which takes a few seconds. Saves and the cache live in
private/play-disc. Start + Back + both triggers resets the game.

In DOA2 Ultimate, SETTINGS > PC SETTINGS (or QUICK SETTINGS in an offline pause
menu) changes settings, and BONUS > JUKEBOX swaps in-game music (DOA1 Ultimate
does not have these menus). File mods go in their own folders under mods, and
replacement textures in textures/replacement; restart the game after adding
them.

With Unlocks on Everything (the default), every character and costume is
unlocked while you play, but your profile saves only what you earn. Earn
offers only what your profile has earned, so switching back gives you your
own progress. Profiles saved by earlier releases keep the unlocks those
releases saved.

Controls: the first connected controller (Xbox, PlayStation and other
controllers SDL3 supports). The keyboard drives player 1:

    Arrow keys = D-pad      Enter = START     Backspace = BACK
    A = X    S = Y    Z = A    X = B
    Q = White    W = Black    E = Left trigger    R = Right trigger

GAMEPLAY > KEY BINDINGS rebinds these keys and the menus' Confirm/Cancel
keys in private/keyboard.json.

Online play (work in progress): DOA ONLINE on the main menu opens the game's
own Xbox Live pages, which run on the project's server. The first start writes
`live-identity.bin` to the play folder's `.recomp-storage`, next to the saves,
and the first logon makes an account from it, named after your game profile;
losing that file loses the account. UPDATES > BACKUP ACCOUNT in the launcher
copies it somewhere safe; never share the copy. Quick Match, OptiMatch and the
lobby have been played. Fights use rollback netcode, except Survival and Team
Battle with more than one fighter on a team, which use the game's own lockstep.
Friends, invites and rankings have only been tested without the game. Both
players need this same release built from the same disc; players of other
builds, or with different mods (added costumes aside), do not see each other's
sessions.

- DOA TV (DOA2 Ultimate only): the DOA TV icon on the DOA ONLINE menu watches
  public lobbies without taking a player slot.
- Voice chat: 48 kHz Opus. It starts Muted: you hear the others, and your
  microphone stays off until you press F7. DOA2 Ultimate's PC SETTINGS > Audio
  > Voice Chat chooses Muted, On or Off (change it there for DOA1 Ultimate too).
- Text chat: press T to type a message, and F8 to hide or show the chat. DOA2
  Ultimate's PC SETTINGS > HUD > Text Chat changes placement or turns it off
  (for DOA1 Ultimate too).

Versus is the game's own again: two controllers on one machine, or one
controller against the CPU.

What the server sees: nothing is sent until you open DOA ONLINE. Logging on
sends the server your IP address and port, the account's ID, the build's
fingerprint and your profile name, which other players see as your
gamertag. Players who join you, or ask the server to connect to you, get your
IP address and port, as on the Xbox. To keep Live off, start the game with
`RECOMP_LIVE=0 ./launcher.sh` (or `./run_game.sh`). A profile made with
Live on shows as damaged with Live off: answer No if the game offers to
delete it.

Known limits: this is bring-up software. Story, Watch and the attract demo
play in development runs on every stage, but many modes and characters have
not been tried. A draw the port cannot render yet stops the game, and the log
says why. Players have played matches over the internet, but the developers
have not formally verified play between separate machines or different
systems; DOA TV, voice chat and text chat are verified mainly in tests. If the
two games stop matching, the log records it, the Netplay Stats card shows
DESYNC and the match goes on.
MSAA stops at 4x on Apple GPUs; a higher choice falls back to 4x.

This macOS build comes from @tmcleroy's port (pull request #1), which was
built and played on an Apple M4 Mac. The developers have not built this ZIP
on a Mac.

Troubleshooting: if Gatekeeper blocks a script or says it cannot verify the
developer, and the ZIP came from
https://github.com/NoRain211/Shizzo2U/releases, clear the download flag from
inside the extracted folder:

    xattr -dr com.apple.quarantine .

If the build fails, read private/build.log or the newest private/build-logs
folder, and check that the tools above are installed.

More: every feature and option, and what is verified or experimental:
https://github.com/NoRain211/Shizzo2U/blob/main/docs/features.md
Help and matchmaking chat on Discord: https://discord.gg/56TGGxZnE3

Reporting problems: open an issue at
https://github.com/NoRain211/Shizzo2U/issues and say what you did and what
happened. UPDATES > CREATE BUG REPORT in the launcher makes a ZIP you can
attach; it redacts saved disc paths, microphone names, user names, public IPv4
addresses and standard paths, but review it before sharing in case a log holds
other private text. Or copy the "recomp stop" or crash lines from the end of the newest
log in private/play-logs, or the error from the newest private/build-logs
folder if the build failed. Logs show your home folder and user name as ~;
remove any other private paths, and do not upload whole logs or any game files.

