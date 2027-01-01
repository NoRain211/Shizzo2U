Dead or Alive 2 Ultimate native PC port - 0.8.3
===============================================

This is an early build. It contains no game files. You
build the game yourself from your own copy of Dead or Alive Ultimate
(Xbox, USA), Disc 2. Other regions, versions and Disc 1 are refused.

What you need (Windows 10 or 11, 64-bit):

- An internet connection for the first build (it downloads SDL3 and SMAA).
  Nothing else needs installing: this ZIP carries Python 3.12.10 with
  Capstone, Pillow, NumPy and truststore in tools\python, CMake 4.4.5 in
  tools\cmake and the llvm-mingw compiler in tools\llvm-mingw, each with its
  upstream license files.
- Your Disc 2 as an Xbox ISO, and about 6 GB of free space on the drive
  holding this folder.

Build (once, about 10 minutes):

1. Extract this ZIP to a folder with a short path, for example C:\DOA2U.
   On FAT32 or exFAT drives, common on USB sticks, the play folder holds a
   copy of the disc instead of hardlinks, so allow about 4 GB more space.
2. Open Launcher.exe and drag your Disc 2 ISO onto it, or choose it on the
   GAME page; the build starts at once. The ISO is only read.
3. Wait for "Build complete", or "Built without DOA1 Ultimate" if DOA1
   Ultimate could not be built. DOA2 Ultimate is checked against the exact
   program the developers tested; any difference stops the build.
   The launcher shows the elapsed time and the build's latest message; keep
   it open until it finishes.

Play: open Launcher.exe, choose DOA2 Ultimate or DOA1 Ultimate under Title on
the GAME page, pick resolution, MSAA, SMAA, sharpening, lighting, texture
filtering, dynamic shadows, global illumination, widescreen, the renderer and
VRR on VIDEO, stereo or 5.1 on AUDIO and the intro skip, unlocks and free
camera on GAMEPLAY, then choose START GAME on
the GAME page. Settings that apply only to DOA2 Ultimate are hidden while
DOA1 Ultimate is selected. Direct3D 11 is the default renderer; Vulkan and
Direct3D 12 are alternatives to try if it stutters. Turn VRR on only for a G-SYNC or FreeSync
display. A controller, the keyboard
(arrows, Q/E, Enter, Esc) or the
mouse all work. It remembers your choices, and DOA2U.exe plays the last chosen
game with the same choices. Widescreen
uses the game's own 16:9 camera and menus. The first
launch copies about 700 MB of the game's disc archives into its hard-disk
cache, which takes a few seconds. Saves and the cache live in
private\play-disc. Start + Back + both triggers resets the game.

In-game settings (DOA2 Ultimate only): SETTINGS > PC SETTINGS on the main menu,
or QUICK SETTINGS in an offline pause menu, changes display, graphics, audio,
gameplay, HUD and controller settings. DOA1 Ultimate reads shared chat and
netplay settings from DOA2 Ultimate's PC SETTINGS page.

Optional discs: after the build, choose GAME > Import Disc, or drop a disc
image or folder on Launcher.exe. Each comes from your own copy:

- DOA3: soundtrack, extra costumes and playable Christie (Christie needs the
  Japanese or European DOA3 release).
- DOA4: soundtrack, hit voices (this game's fighters are silent when hit),
  extra costumes and Christie's slope throws. The launcher downloads ffmpeg
  when it needs it.
- DOAXBV (Dead or Alive Xtreme Beach Volleyball): soundtrack and swimsuits.
- Dimensions (a decrypted .cci or .3ds image, or its RomFS folder):
  soundtrack.
- DOA2: Hardcore (PS2, USA) and Dead or Alive (PlayStation, USA; choose the
  .cue): extra costumes.

To keep only the music and hit voices, set GAMEPLAY > Added Costumes and
GAMEPLAY > Christie to Off in the launcher. With Christie off, Random returns
to its slot on Character Select.

In DOA2 Ultimate, BONUS > JUKEBOX on the main menu swaps in-game music, and
MP3, WAV or FLAC files in the user_music folder join it.

Mods and texture packs: put each file mod in its own folder under mods, and
replacement textures (PNG or DDS) in textures\replacement, then restart the
game. For movesets, keep the original .bin and .mot names and put both files
in mods\MyMod\DOA2\datahdd.afs, not loose in mods\MyMod. See the features
page below.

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
sessions. On Windows, allow the game through the firewall when asked.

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
IP address and port, as on the Xbox. To keep Live off, open a Command Prompt
in the release folder and run `set RECOMP_LIVE=0` and then `Launcher.exe`. A profile made with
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
A demanding moment on The Burai Zenin can still drop a single frame.

Troubleshooting: the launcher is unsigned, so Windows SmartScreen may say
"Windows protected your PC". If the ZIP came from
https://github.com/NoRain211/Shizzo2U/releases, choose More info > Run anyway.
If the build fails, check free space and that the folder path is short. If the
game stutters or stops while drawing, try another Renderer on VIDEO, and turn
off mods by starting their folder names with _.

More: every feature and option, and what is verified or experimental:
https://github.com/NoRain211/Shizzo2U/blob/main/docs/features.md
Help and matchmaking chat on Discord: https://discord.gg/56TGGxZnE3

Reporting problems: open an issue at
https://github.com/NoRain211/Shizzo2U/issues and say what you did and what
happened. UPDATES > CREATE BUG REPORT in the launcher makes a ZIP you can
attach; it redacts saved disc paths, microphone names, user names, public IPv4
addresses and standard paths, but review it before sharing in case a log holds
other private text. Or copy the "recomp stop" or crash lines from the end of the newest
log in private\play-logs, the error Launcher.exe shows if there is no log, or
the error from the newest private\build-logs folder if the build failed.
Logs show your home folder and user name as ~; remove any other private paths,
and do not upload whole logs or any game files.
