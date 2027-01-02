# Features and status

Everything the native PC port adds or changes, in detail. See the
[README](../README.md) for the short version and quick-start steps.

## Contents

- [Platforms and setup](#platforms-and-setup)
- [DOA1 Ultimate](#doa1-ultimate)
- [Graphics and performance](#graphics-and-performance)
- [Online play (DOA ONLINE)](#online-play-doa-online)
- [Gameplay and menus](#gameplay-and-menus)
- [DOAXBV swimsuits](#doaxbv-swimsuits)
- [Training and fight HUD](#training-and-fight-hud)
- [Free camera and photo mode](#free-camera-and-photo-mode)
- [Audio, Jukebox and hit voices](#audio-jukebox-and-hit-voices)
- [Launcher and PC Settings](#launcher-and-pc-settings)
- [Mods, custom textures and prompts](#mods-custom-textures-and-prompts)
- [Controls and rebinding](#controls-and-rebinding)
- [Status and known issues](#status-and-known-issues)

---

## Platforms and setup

- **Built from your own disc.** The port ships no game files. You supply your
  own _Dead or Alive Ultimate_ (Xbox, USA) Disc 2 ISO, which the builder checks
  against the verified executable SHA-256 before lifting and compiling it.
- **Windows, macOS, Linux and Steam Deck.** All platforms run the same lifted
  program and shared HLSL shaders:
  - **Windows:** Direct3D 11 (default), plus Vulkan and Direct3D 12 via
    SDL_GPU; XAudio2 audio.
  - **macOS:** Metal via SDL_GPU on Apple Silicon and Intel Macs; SDL3
    (CoreAudio) audio.
  - **Linux and Steam Deck:** Vulkan via SDL_GPU; SDL3 (PipeWire, PulseAudio or
    ALSA) audio, with a gamepad-friendly launcher that works in Steam Game Mode.
    See [building on macOS and Linux](building.md).
- **Saves and soft reset.** Profiles, saves and the disc cache stay in
  `private/play-disc`. Holding **Start + Back + LT + RT** performs the Xbox
  soft reset.

---

## DOA1 Ultimate

Disc 2 also carries _Dead or Alive 1 Ultimate_. Setup builds it alongside
DOA2 Ultimate; if the disc has no `Doa1.xbe` or it cannot be built, setup says
so and DOA2 Ultimate still builds.

- **Choosing it.** Set **Title** on the launcher's **Game** page to
  **DOA1 Ultimate**. `DOA2U.exe` then starts the last chosen game. From a
  checkout: `python tools/run_game.py --game doa1u --play`.
- **Shared runtime.** It uses the same native graphics, audio and input. The
  launcher hides settings and imports that only DOA2U honours.
- **Online.** DOA1U's own Live pages use the same matchmaker and accounts, with
  rollback netcode, voice chat and text chat. There is no DOA TV, and DOA1U and
  DOA2U players do not share sessions ([details](xbox-live.md#dead-or-alive-1-ultimate)).

---

## Graphics and performance

### Resolution and aspect ratio

- **480p to 4K** internal rendering (`480p`, `720p`, `1080p`, `1440p`, `4K`).
  Water reflections render at the output resolution; bloom and lighting follow
  the game's own passes.
- **Native widescreen and ultrawide.** Choose `4:3`, `16:9` (the game's native
  widescreen camera and menus), `16:10`, `21:9` (matches a 21:9 primary
  monitor, otherwise `64:27`), or `32:9`. In ultrawide and `16:10`, the 3D view
  widens to fill the screen while 2D menus and HUD keep their `16:9`
  proportions in the center.

### Anti-aliasing, post-processing and lighting

- **MSAA:** `Off`, `2x`, `4x` or `8x` (falls back to the GPU's highest
  supported sample count; Apple GPUs cap at `4x`).
- **SMAA Ultra:** Post-process anti-aliasing applied after MSAA.
- **Sharpening:** AMD FidelityFX CAS (`Off`, `Low`, `Medium`, `High`), applied
  after anti-aliasing.
- **Ambient Occlusion (opt-in):** Screen-space ambient occlusion that darkens
  creases and contact areas of the 3D scene before HUD, menus and screen
  effects draw.
- **Per-pixel lighting (opt-in):** **Lighting: Per-pixel** smooths fighter and
  stage lighting; **Original** keeps Xbox vertex lighting.
- **Sharper 2D art (xBRZ):** Both renderers asynchronously upscale 32-bit 2D
  UI textures (menus, fonts, HUD) 4x with xBRZ on first sight (a piece shows at
  its original size for a few frames while it scales). Vulkan also upscales
  8-bit alpha art. Turn off **Video > UI Upscaling** in the launcher to keep the
  original art (`RECOMP_UI_UPSCALE=0` when starting the runner by hand).
- **Windows HDR (Vulkan):** On a Windows HDR display, Vulkan presents through
  an scRGB swapchain at the window's SDR white level so it composes like
  Direct3D 11 and 12. Set `RECOMP_D3D_HDR=0` to disable.

### Frame pacing, VRR and high-FPS interpolation

- **Xbox-like 60 fps pacing.** Frames flip on the next refresh as on the Xbox,
  holding 60 fps even on heavy rain stages at 4K.
- **VRR (`Off` / `On`).** For G-SYNC and FreeSync displays. At or above
  the reported refresh rate the presenter stops requesting mid-refresh
  flips. Leave VRR off on fixed-refresh displays to avoid tearing below
  that rate.
- **High-FPS interpolation (`60` / `120` / `180` / `240` fps).** Off at `60`.
  Higher rates render interpolated sub-frames in the presenter (cameras, rigid
  and skinned transforms, CPU-deformed cloth and hair vertices, programmable
  vertex shaders and sliding 2D menus) while keeping guest simulation locked at
  60 Hz so rollback netplay stays deterministic.
- **Shader precompilation.** The build precompiles boot shaders into
  `private/shader-cache` so first launch does not stutter during play.

---

## Online play (DOA ONLINE)

Online play uses the game's own **DOA ONLINE** menus against the project's
matchmaker, with rollback netcode replacing the Xbox lockstep during fights.
Live is enabled by default; set `RECOMP_LIVE=0` to turn it off (the Live pages
then report no account, and choosing **Yes** quits to desktop instead of the
Xbox Dashboard). See [Xbox Live](xbox-live.md) and
[rollback netcode](rollback-netcode.md) for full details.

### Rollback netcode and matchmaking

- **Seamless online/offline switching.** Logging on switches to online mode
  (frame-locked clock, synchronous disc reads, offline-only extras disabled);
  logging off restores offline settings automatically.
- **P2P with fast relay fallback.** Peers attempt direct UDP hole punching
  (including dual-stack IPv6 and LAN endpoint punching), fall back to the
  matchmaker relay after 1.5 s if blocked, and keep probing in the background
  to upgrade seamlessly to direct P2P.
- **Adaptive sync and QoS.** Rollback fights use 16-frame sub-frame micro-slew
  sync and measure round-trip time and packet loss on paired peers (plus
  matchmaker-relayed `SEARCH_QOS` for lobby listings).
- **Accounts and pairing.** First launch generates a local Ed25519 identity in
  `.recomp-storage/live-identity.bin`. Losing that file loses the account, so
  copy it somewhere private with the launcher's **Updates > Backup Account**;
  **Restore Account** puts a copy back. Builds
  pair on Git tree IDs and deterministic mod digests so mismatched builds or
  mods never desync each other.

### DOA TV (slotless live spectating)

Watch any public lobby (open or full) without occupying one of the lobby's 8
player slots; private and invite-only lobbies remain hidden and unspectatable.

- **Entry points:** Open the native **DOA TV** icon on the DOA ONLINE carousel
  (2x3 match-box browser sorted with active fights first), or press
  **RB / Black** on the DOA ONLINE menu, OptiMatch / Quick Match results, or a
  spectating friend on the Friends list.
- **On-demand fan-out:** Zero extra bandwidth when nobody is watching. With
  1–16 viewers, one active fighter uploads the game's native spectator stream
  to the matchmaker, which fans it out with automatic failover to the other
  fighter. Viewers never see players' IP addresses until they join.
- **Watching controls:** **Back** toggles the watching HUD, **LB / RB**
  channel-surfs between lobbies, **B** returns to the browser, and **A** joins
  the lobby (arming *Join after this match* mid-fight, or entering a
  first-come-first-served waitlist on full lobbies with a 10 s reserved slot
  prompt). Non-host players in a lobby can press **RB / Black** to step back to
  spectating between fights (or after the current match).

### Voice chat and Voice Mask

- **48 kHz Opus voice.** Between current builds, voice automatically upgrades
  from the game's 8 kHz XHV codec to 48 kHz Opus (20 ms VOIP frames, 24 kb/s,
  DTX, in-band FEC, jitter buffer and packet-loss concealment) while still
  respecting the game's talker lists, mute list and talk icons. Older builds
  (or `RECOMP_VOICE_CODEC=xhv`) fall back to the game's native XHV voice.
- **Host Voice Mask.** The game's Voice Mask presets and `CUSTOM` settings are
  applied on the host vocoder, with live loopback preview on the voice settings
  pages.
- **Controls and settings:** **PC Settings > Audio > Voice Chat** chooses
  `Muted` (default: hear others, mic closed until you unmute, so Bluetooth
  headsets keep full-quality audio), `On` (mic
  unmuted), or `Off` (disables communicator and mic). Press **F7** anytime to
  mute or unmute your microphone. **Voice Chat Volume** sets how loud the other
  players are, and **Microphone** picks the recording device; a device plugged in
  later is listed after a restart. Environment overrides: `RECOMP_VOICE=0|1`,
  `RECOMP_VOICE_MIC=<name>` and `RECOMP_VOICE_VOLUME=<0-200>`.

### Session text chat

- Press **T** in a Live session (lobby, fight or spectating) to send a message
  (`Enter` sends, `Esc` cancels).
- Press **F8** to hide or show the chat overlay.
- **Text Chat** (**PC Settings > HUD**) places the overlay: `Left` (default,
  a panel in the bottom-left corner), `Stretch` (a panel across the bottom),
  `Float` (shadowed text across the bottom, no panel) or `Off` (no overlay,
  and **T** does nothing). Saved as `textChat` in `private/launcher.json`.
- **Muting a player.** Send `/mute NAME` to hide a player's text and voice, and
  `/unmute NAME` to undo it; `/mute` alone lists who is muted. The commands are
  not sent to anyone, and the list is kept in
  `.recomp-storage/muted-players.txt`. A muted player still hears you. If two
  players share one console, muting only one leaves that console's voice
  audible; mute both players to silence that console.
- Chat lives in host memory only (cannot desync rollback) and runs through a
  word-aware slur filter on both client and matchmaker.

### Netplay stats and input delay

- **Netplay Stats** (**PC Settings > HUD**, off by default): Displays a
  native-resolution translucent telemetry card in the bottom-right corner
  (lifting above the Frame Data bar when both are on) showing connection LED,
  route pill (`P2P`, `RELAY` or `TEST`), `STALL` alert badge, 4-bar quality
  meter, ping and jitter, active input delay and rollback window (or
  `LOCKSTEP`), last and 1-second peak rollback depth, and a 6-second rolling
  sparkline ([details](rollback-netcode.md#netplay-stats)).
- **Desync banner**: if the two games stop agreeing, a banner says so, even with
  Netplay Stats off; when detected before the result is written, the match stays
  out of DOA2U's rankings (a result already written remains in rankings).
- **Input Delay** (**PC Settings > HUD**): `Auto` (adapts to ping) or fixed
  `0 F` to `8 F` (saved as `netplayDelay` in `private/launcher.json`, unless
  `RECOMP_ROLLBACK_DELAY` is set). Applies on the next match without
  restarting.

---

## Gameplay and menus

- **XMB-style main menu.** The main menu carousel is organized into compact
  categories — **STORY**, **VERSUS**, **BATTLE**, **DOA ONLINE**, **SETTINGS**,
  **BONUS**, and **QUIT GAME** — where **Up / Down** picks sub-modes:
  - **BATTLE:** Time Attack, Survival, Tag Battle, Team Battle, Sparring
  - **SETTINGS:** Settings, **PC Settings**, User Profile
  - **BONUS:** Watch, Replay, Ranking, Collection, CG Gallery, **Jukebox**
    (offline), Booster
  - **QUIT GAME:** Closes the game immediately.

  Set **Gameplay > Main Menu** to **Original** in the launcher to list every mode
  in one row as on the Xbox, followed by PC Settings, Jukebox and Quit Game.
- **Versus against the CPU (1 controller).** Normal and Tag Versus can be
  played solo against the CPU using a single controller. You pick both sides'
  fighters: yours first, then the CPU's. Choose **PC SETTINGS > Gameplay >
  Versus CPU** (or **QUICK SETTINGS > Gameplay > Versus CPU** while paused) to
  follow your global Options difficulty (**Options**, default) or pick an
  explicit CPU level (**Level 1**–**Level 8**) without affecting other modes.
- **Christie, from your own DOA3 disc.** DOA2U's disc still lists DOA3's
  Christie and carries two of her costumes, but not her moves. After building
  the game, choose **Game > Import Disc** (or drop your DOA3 ISO onto the
  launcher) on Windows, Linux/Steam Deck, or macOS — which imports the DOA3
  soundtrack, costumes, and playable Christie together (reusing any saved DOA4
  disc for her slope throws, or import your DOA4 disc afterward to add them) —
  or run `python tools/import_christie.py <DOA3 ISO or extracted folder> [<DOA4 ISO or folder>]`
  (the Japan or Europe DOA3 release; the USA release's earlier files are refused).
  This converts her moves, Pause Command List and Sparring Exercise entries,
  and all five DOA3 costumes (C1, C2, C2 alt, C3, C3 alt) with face, chest and
  hand morphs. She takes Random's old slot at the end of the second row on
  Character Select in every mode except **Story** — including Sparring, Tag and
  **DOA ONLINE** — keeping the roster on a clean 2×8 grid. Press **LT**
  (**L2** on PlayStation, **E** by default on keyboard; hidden if unbound or
  bound to menu Confirm/Cancel) on the fighter grid to pick Random immediately
  in any mode that supports Random. Online, she is selectable only when both
  players have the same import of her. She speaks with her DOA3 voice,
  the CPU can play her (including as a random opponent in Story, Time Attack,
  Survival, Tag Battle and as the Sparring dummy). **Bonus > Ranking** includes
  her single and tag Time Attack, Survival and usage records. Character Select
  shows her three best results. The game saves these records separately per
  profile in `private/play-disc/.recomp-storage/christie-records-v1-*` (or
  `christie-records-v1` when no profile is active) and
  clears the active profile's entries with the corresponding **Reset ranking**
  option. Older imports without `dummy.bin` still load, with Christie skipped
  in-place for Sparring dummy picks and random rolls until you reimport; supply
  the DOA4 source again if you want to keep slope throws, as running the tool
  with only a DOA3 disc removes `edges.bin`.
  **DOA ONLINE > Ranking** supports her Time Attack and Survival uploads.
  Popularity and win rate require an updated matchmaker. Her runs still
  skip Xbox profile statistics, unlocks and replay saving.
  In Tag she has the generic tag throw, plus DOA3's special tag throws
  (66F+P+K) and intro/win poses with Helena. She has no special tag throw with
  anyone else. Her life-bar face is made from her Character Select icon.
  Set **Christie** to **Off** on the launcher's **Gameplay** page to play
  without her: Random returns to its slot, and builds and disc imports skip
  her. Her files stay, so **On** brings her back; delete `private/christie` to
  remove them.
- **Stage Select additions and alternate variants.**
  - **Wide Hero layout:** One wide card shows the highlighted stage live, with
    its neighbours at the edges and every stage in a filmstrip below. Offline,
    holding Left or Right scrolls 12 stages a second. Set **Stage Select** to
    **Original** in the launcher's **Gameplay** page or **PC SETTINGS** >
    **Gameplay** for the game's own strip. `RECOMP_STAGE_SELECT=classic` or
    `shattered` (a glass-shard grid, offline) overrides the setting for a run;
    in `shattered`, **Up / Down** move between stages, **Y** cycles variants and
    **X** jumps to **Random**.
  - **All stages in Tag and Team Battle:** Every stage (all 21 regular stages
    plus **The Miyama**) is selectable in offline and online Tag and Team
    Battle, and included in Tag / Team Battle rematch rotations, Random draws,
    Tag Time Attack, and Team Battle five-bout courses (Survival keeps its
    fixed arena).
  - **Tengu's stage (The Miyama)** is selectable before **Random** in every
    mode. Press **Up / Down** on it to cycle its four working stage variants.
  - **Stage variant and weather cycling:** Press **Up / Down** on **The Aerial
    Gardens** (day / night), **The Great Opera** (fire / calm) or **The White
    Storm** (clear / snowing, with or without the snowman) offline or online.
  - **Default to Random:** Stage Select starts on **Random** in all modes
    unless **Remember Picks** restores a previous offline pick. Offline, the
    background tours every stage while the cursor rests on **Random**, a new one
    about every five seconds; the stage you get is still drawn when you confirm.
- **Unlocks without touching your save.** **Unlocks: Everything** (default)
  offers every character, costume and mode while your profile only saves what
  you genuinely earn. Switching to **Earn** returns to your earned progress.
- **CPU Costumes (`Default` / `Random` / `No DOA1`).** Offline, **Random**
  dresses CPU fighters in any unlocked costume, and **No DOA1** in any but those
  imported from DOA1 and DOA1U.
- **Remember Picks (`Off` / `On`).** Offline, starts Character Select on each
  controller's last confirmed character and costume, and Stage Select on the
  last confirmed stage (stored in `private/last-picks.json`; ignores costumes
  the profile has not earned).
- **Dynamic KO Replay (`Dynamic` / `Original`).** **Dynamic** (default) freezes
  briefly after a KO hit and plays the game's multi-angle replay three times
  from three cameras (the third at 85% speed) before playing out the fall live.
  Stage-hazard and fall KOs skip the replay. Disabled online.
- **Intro Movies & Dedication Card.** Optionally skip startup intro movies and
  show or hide the Tomonobu Itagaki memorial card before Story Mode credits.
- **Swimsuits.** Kasumi, Tina, Helena, Lei Fang, Ayane and Hitomi can wear
  their DOAXBV swimsuits from your own disc. Press **Up** from **COS. 1** on
  offline Character Select or open **L3** during a fight. See
  [DOAXBV swimsuits](doaxbv-swimsuits.md).

---

## DOAXBV swimsuits

Every woman DOA2U shares with _Dead or Alive Xtreme Beach Volleyball_ (Kasumi,
Tina, Helena, Lei Fang, Ayane and Hitomi, plus Christie when present) can wear
all 328 DOAXBV swimsuits (including every character-exclusive suit refitted
onto her own body), built on the fly from your own DOAXBV Xbox
disc (an `.iso` or its extracted `datahdd.afs` / `datadvd.afs`). Swimsuits from
your own _Dead or Alive Xtreme 2_ (Xbox 360) disc can be imported for all seven
fighters as well (with every exclusive suit refitted onto each fighter's body)
and appear in their own **DOAX2** browser group. The disc's hats, hair ornaments,
glasses, bracelets and shoes come with them, in the **Headwear**, **Glasses**,
**Wristwear** and **Footwear** groups. Each suit keeps
DOA2U's animated head, face and hair physics; Tina, Lei Fang and Christie keep
its live animated hands, while Kasumi, Helena, Ayane and Hitomi use the suit's
own morph-driven bare hands so stock gloves, hand armor and wrist bands do not
show.

- **Offline Character Select.** Press **Down** from the last costume or
  **Up** from the first to open the costume browser. It shows small pictures
  of every costume, grouped by game, and swimsuits by the character who owns
  them: **LT / RT** changes group, a held direction scrolls and **A** picks. It works for every fighter, with or
  without the DOAXBV suits. On the **DOAXBV** row, press **A** again to
  confirm, **X** to reopen the list, **Y** for a random suit or **LT / RT**
  for another of Kasumi's or Lei Fang's hairstyles.
- **Online.** **L3** on Character Select dresses your own fighter (disabled for
  active fighters during online fights so an accidental stick click cannot
  interrupt a match). Everyone in the room with a DOAXBV disc sees DOAXBV suits,
  and everyone with an imported DOAX2 pack sees DOAX2 suits. The same goes for
  their accessories, from this version on (DOAX2's need an import made with it).
- **Knocked-off hats and glasses.** A hard enough knockdown or throw sends her headwear
  and glasses to the floor until the next round.
- **Host overlay, no guest writes.** The suit is drawn from DOA2U's live
  fighter slot state without writing guest RAM, so it is safe for rollback
  netplay and SyncTest, on Direct3D 11 and SDL_GPU.
- **Controls.** In a fight, **L3** (pad) opens and closes the menu;
  **LB / LT** P1 suit, **RB / RT** P2 suit, **X / B** favorite, **Y**
  favorites-only. **D-pad up / down** moves from the suits to an accessory
  row, where the same **LB / LT** and **RB / RT** change what is worn. Keyboard: **1** / **2** (or **F5** / **F6**, **Shift** goes
  back), **F** favorite (**Shift+F** for P2), **G** favorites-only. In Free
  Camera, **D-Pad Left** selects the next fighter and **LB + D-Pad Left/Right**
  browses that selected fighter's suit.
- **Setup.** **Game > Import Disc** in the Windows, macOS, and Linux
  launchers (also imports DOA3/DOA4/DOAXBV/Dimensions soundtracks, DOA3/DOA4/DOA5LR/PlayStation costumes,
  DOAX2 swimsuits, Christie, and DOA4 hit voices); or put a DOAXBV ISO in
  `private/` or its path in `private/doaxbv-path.txt`. `--swimsuits` /
  `--no-swimsuits` on `tools/run_game.py`; `swimsuits` and
  `swimsuit_start_favorite` in `private/launcher.json`.

---

## Training and fight HUD

All HUD overlays are host-rendered or read-only with respect to fight timing
and never alter match outcomes.

- **Sparring Dummy (`CPU` / `2P`).** Offline Sparring uses the CPU for the
  opponent by default. Set **Sparring Dummy** to **2P** in **PC Settings > HUD**
  or **Quick Settings > HUD**. The first connected controller without a side
  (usually controller 2) takes over as soon as play resumes. Switch back to
  **CPU** at any time. With no free controller, the CPU takes over. The first
  player still picks both fighters, including on return to character select.
- **Dummy record and playback (offline Sparring).** Press **F9**, or hold
  **Back** and tap **LB**, to record: your controller moves the dummy and your
  own fighter stands still. Press again to stop; a recording stops by itself
  after 10 seconds (600 frames). Press **F2**, or hold **Back** and tap **RB**,
  to play it back on the dummy while you fight; press again to stop. Pressing
  play while recording saves and plays at once. **Dummy Playback** (`Once` /
  `Loop`) in **PC Settings > HUD** or **Quick Settings > HUD** sets whether it
  repeats. One controller or the keyboard is enough, and it takes the dummy
  over from both **CPU** and **2P** until it ends. A pill shows `REC`, `PLAY`
  or `SAVED` with the time.
  - The recording works from either side: if the fighters have swapped sides,
    left and right swap too, so toward you stays toward you. It follows a swap
    in the middle of playback. Up and down stay the same on screen.
  - Pausing freezes a recording or playback. Leaving the fight (character
    select, menus or DOA ONLINE) erases it; it is never saved to disk.
  - **Back** alone still resets both fighters' positions, as in the original
    game, but when you let go of it instead of when you press it.
- **Fight HUD (`Original` / `Damage` / `Stun Meter` / `Both`).** Outside
  Sparring (and online), displays combo damage under the hit counter and/or
  darkens remaining critical-stun threshold on the life bar, matching
  Sparring's bar.
- **Life Bar colour.** Pick **Default**, 16 named colours, or **Custom**
  (`"lifeBarCustom": "RRGGBB"` in `private/launcher.json`). Red and reddish
  custom bars automatically switch pending-damage drain to gold for contrast.
- **Frame Data & Frame Meter (`Off` / `Sparring` / `Always`).**
  - **Skill Info bar:** A DOA6-inspired translucent bar along the bottom of the
    picture (rendered via Dear ImGui at native resolution; works offline in
    Sparring/Training and, on **Always**, in DOA ONLINE rollback fights). Shows
    startup, active and recovery frames (`S (A) R`), strike priority (`Pri`
    0–9, lower wins simultaneous strike clashes), move damage and scaling %,
    critical stun taken vs. threshold, fighter status (standing, crouching,
    airborne, downed, guarding, stunned), move height/limb/type and tracking,
    frame advantage on hit or guard (blue plus, red minus, with `KND`/`CR` and
    `CH`/`HCH` tags), combo and round max damage, total frames, facing
    (`FORWARD` / `BACK TURNED`), and a compact opponent summary.
  - **View controls:** **F4** cycles Left Side (`1 / 3`), Right Side (`2 / 3`)
    and Both Sides (`3 / 3`); **F5** freezes or releases the snapshot (both
    ignored while Alt is held or if bound to a game button).
  - **80-frame Frame Meter (offline Sparring/Training only):** A top-docked
    scrolling timeline under Sparring's top bar with per-phase cells, 10-frame
    tick marks, a startup/total/advantage summary that follows later moves in
    long stun combos, and a phase legend.
- **Hold Feedback (`Off` / `Sparring` / `Always`).** On a hold attempt (P1 in
  Sparring; your own side in a DOA ONLINE rollback fight), shows whether the
  hold landed with its timing grade (**Early Hold**, **Late - Counter**,
  **Late - Hi Counter**) or, on a miss, which hold the attack needed (**High**,
  **Middle Punch**, **Middle Kick**, or **Low**). Inactive in lockstep online
  fights.

---

## Free camera and photo mode

Fly the camera anywhere in offline fight modes (Story, Time Attack, Survival,
Team Battle, Versus, Sparring, Watch and Replay), freeze the scene, hide the
HUD and save clean PNG screenshots. Disabled on menus, the attract loop,
synctests and DOA ONLINE. See [free camera](free-camera.md) for the complete
control list.

- **Activation:** Enable **Free Camera** in the launcher or **PC Settings**,
  then press **F1**, `` ` `` (backquote), or click the right stick — or pick
  **PHOTO MODE** from any offline fight pause menu (including Sparring).
- **Photo mode:** Taking the camera automatically freezes the scene and hides
  the game's 2D HUD while keeping a compact top telemetry bar (mode, freeze
  state, camera slot, speed gear `0.25x`–`16x`, FOV slider, roll angle) and a
  device-aware bottom controls dock (Xbox, PlayStation or keyboard badges).
  Press **P** to resume/freeze, **H** to toggle HUD visibility, **.** (or RB)
  to step one frame while frozen, and **B** / **Escape** to exit.
- **Near-clip:** Automatically tightens the near clip plane for close-ups
  while keeping the game's foreground stage occlusion fades active.
- **Clean screenshots:** **F12** (works even when free camera is off) or
  **D-pad Right** while flying saves a PNG without runtime overlays to
  `Pictures/DOA2U` (or `RECOMP_SCREENSHOT_DIR`), then says so on screen.

---

## Audio, Jukebox and hit voices

### Native audio and movies

- Music, SFX and voices play through XAudio2 (Windows) or SDL3 (macOS/Linux),
  with 3D voices routed through the game's HRTF tables and I3DL2 reverb.
- Supports **Stereo** or the game's native **5.1 Surround** mix.
- Intro and Story movies play natively.

### Jukebox

Open **BONUS > JUKEBOX** on the main menu (offline) to browse, preview and swap
in-game music.

- **Albums** include DOA2U's 50 tracks, **DOA2U-MOVIES** and **DOA1U** from
  Disc 2, plus your own **USER** album. The build searches for **DOA3**,
  **DOA4**, **DOAX** (Xtreme Beach Volleyball) and **DOAD** (Dimensions).
  Choose **Use All** to take every found image, **Skip** to leave one out,
  **Add Disc** for a missing one or **Continue** to go on without it.
  Dimensions needs a decrypted `.cci` or `.3ds` image or an extracted RomFS
  folder.
- **Import later** using any of these options:
  - **Start** (Import Disc) inside the in-game Jukebox (imports in the background),
  - **Game > Import Disc** or drag and drop an image or folder onto the Windows,
    macOS or Linux launcher, or
  - `python tools/import_soundtrack.py <image or extracted folder>`.
  Importing a DOA3 disc also imports DOA3 costumes and playable Christie (Japan
  3.1 / Europe 3.2); importing a DOA4 disc also imports its hit voices, DOA4
  costumes and Christie's slope throws when available; importing a DOAXBV disc
  sets it up for swimsuits. After an import from the in-game Jukebox, restart
  the game to use its costumes, Christie, slope throws or swimsuits. If the DOA4
  costumes or slope throws fail to import, later starts skip them until you
  choose the disc again.
  Build the game first so the importer can use `recomp_adx_encode` for
  Dimensions and match each album's volume to DOA2U. Windows fetches ffmpeg
  automatically when decoding DOA4.
- **User music (`user_music/`):** Drop MP3, WAV or FLAC files in the
  `user_music` folder beside `jukebox/` (or set `RECOMP_USER_MUSIC` to another
  folder). The launcher's **Music Folder** button (Windows and Linux Jukebox
  page; Audio page on macOS) opens it. Files are read where they are, without
  conversion or a cache, and appear as the **USER** album after a restart.
  Windows loads Media Foundation at runtime. Windows N editions without the
  Media Feature Pack skip user music. macOS and Linux use miniaudio.
  Tracks preview like any other album, can be assigned to music
  slots (played on the host over the muted original BGM, so assignments also
  work in DOA ONLINE without changing rollback state), and join Stage Music
  Random.
- **Track and slot names** show the stage for fixed themes and the fighter
  for shared themes. The Ray House and Crash Club each have multiple remixes,
  so their labels include the fighter. Custom names take precedence.
- **Playback and slot assignment:** The deck at the top shows one track of
  the album: its name, the slots that play it and, while it plays, its time,
  loop count and a level meter. The cards below are the game's music slots
  (stage/fighter themes, remixes, Character Select, endings, etc.); a slot
  with its own track shows it in green. **Up**/**Down** move between the deck,
  the cards, **Versus** and **Stages**, and **Left**/**Right** step the
  highlighted track, slot or mode. **A** gives the slot the deck's track, **Y**
  plays or stops it (music that plays follows the deck), and **X** restores
  the slot's original music. **LB**/**RB** change the album and **LT**/**RT**
  the play mode (`Repeat One`, `Play All` or `Shuffle`, advancing after two
  loops with a fade-out). Assignments save to `jukebox/assignments.txt`.
- **Versus / Online Versus music rotation:** Set **Versus** to `All Games`
  to rotate character battle themes across all imported games in order (e.g.
  `DOA2U -> DOA1U -> DOA3 -> DOA4 -> DOA2U`), or `Shuffle` to shuffle all
  imported character battle themes without repeats. Plays on the host voice
  while muting only the game's BGM stream, so it works in both local Versus
  and **DOA ONLINE** without affecting rollback determinism.
- **Stage Music Random:** Set **Stages** to `Random` to give every stage
  a shuffled stage/battle theme from all imported albums plus your
  `user_music` tracks (no back-to-back repeats across reshuffles). Plays on
  the host voice while muting only the stage BGM buffer, works offline and in
  **DOA ONLINE**, and saves as `@stages\trandom` in
  `jukebox/assignments.txt`.
- **Now-playing toast:** When a track starts, a brief corner toast shows the
  album and track name in the game's HUD font (ASCII only; non-ASCII shows as
  `?`). Toggle with **PC Settings > Audio > Jukebox Toast** (always off online).
- **Renaming and editing:** Use **JukeboxEditor.exe** (**Jukebox > Track
  Editor** in the Windows launcher, built from `tools/jukebox_editor.cs`) to
  preview, rename and assign tracks, or edit `jukebox/<album>/names.txt` by
  hand (`album = ...` and `file = name`).

### DOA4 hit voices

DOA2U's fighters are silent when struck. With your own copy of *Dead or Alive
4*, you can import hit grunts and KO cries for all 16 fighters (including Christie):

- **Import:** Choose **Game > Import Disc** or drag your DOA4 ISO onto the
  Windows, macOS, or Linux launcher, or run
  `python tools/import_doa4_voices.py <DOA4 ISO, folder or snd.afs>`. (Importing
  a DOA4 disc from **Game > Import Disc** or the in-game Jukebox also imports
  its soundtrack, hit voices, DOA4 costumes and Christie's slope throws.) Clips
  decode to
  `private/doa4-voice-all/<fighter>` and populate each
  fighter's `selections` folder from `tools/doa4_voice_selections.json` (which
  holds clip mappings only, never audio).
- **Behavior:** Hits are graded by move base damage before combo scaling into
  light (`_HIT_LV1_`), medium (`_HIT_LV2_`) and heavy (`_HIT_LV3_`) grunts
  (spaced at least 0.7 s apart), plus KO cries (`_KO_`, also played in KO
  replays). Online, each player's own **Hit Voices** setting applies and
  rollback re-run frames stay silent so hits voice once. Spectators hear them
  too, graded by the life each hit takes, since the stream carries no base
  damage.
- **Customization:** Use **VoiceEditor.exe** (**Audio > Voice Editor** on
  Windows, built from `tools/voice_editor.cs`) to audition and assign up to 16
  WAVs per category and tune trigger frequency (live-reloaded within a second
  while the game runs), or place custom WAVs directly in a fighter's
  `selections` folder (the importer never overwrites non-empty `selections`).

---

## Launcher and PC Settings

### Discord activity

With the Discord desktop app open, your activity shows the mode you are in
(offline or online, Tag, spectating), the fighters in the match with your side
first, or your online lobby's size. It never includes player names. Turn it off
with `RECOMP_DISCORD=0` or in Discord's Activity Privacy settings.

### Launcher

`Launcher.exe` (Windows) and `./launcher.sh` (macOS/Linux) share a sidebar-rail
UI with grouped settings, per-row descriptions, **Reset Defaults**, and
automatic GitHub release updates (**Updates** page; first launch after an
update rebuilds from `private/play-disc` automatically). After setup,
`DOA2U.exe` (or `./run_game.sh`) launches straight into the game with your
saved `private/launcher.json` settings.

- **All platforms:** **Game** (Start Game, Title, Disc 2 ISO, Import Disc; choosing or
  dropping Disc 2 starts the build, choosing or dropping a DOA3, DOA4, DOAXBV,
  or Dimensions disc imports its soundtrack and supported extras, and choosing
  or dropping a DOAX2 disc imports its swimsuits and accessories), **Video**
  (Resolution, Display Mode, Aspect Ratio, Frame Rate, MSAA, SMAA, Sharpening,
  Ambient Occlusion, Lighting, UI Upscaling, VRR), **Audio** (Output, Hit Voices,
  Voice Chat, Text Chat), **Gameplay**
  (Intro Movies, Main Menu, Unlocks, Earn Added Costumes, CPU Costumes,
  Added Costumes, Christie, Dedication Card, Stage Select, Free Camera, Swimsuits, Start In Favorite, Texture Dump, Keyboard Player,
  Key Bindings), **Jukebox** (Music Folder), and **Updates** (Release Check,
  Check at Startup, Backup Account, Restore Account, Create Bug Report).
- **Create Bug Report** writes `private/bug-reports/doa2u-bug-report-<time>.zip`
  with the version, your settings, mod folder names and the ends of the newest
  logs. It redacts saved disc paths and microphone names, standard home/drive
  and multi-folder paths, your user name and public IPv4 addresses, and holds
  no account file, saves, disc files or raw desync dumps; review the archive
  before sharing in case a log contains other private text.
- **DOA1 Ultimate:** has no PC Settings page, so set Display Mode, Voice Chat and
  Text Chat in the launcher.
- **Failed starts (macOS, Linux, Steam Deck):** when the game stops with an
  error and no terminal shows it (or you started it from `launcher.sh`), a
  dialog shows the end of the play log and its path.
- **Windows extras:** **Video > Advanced** adds the graphics **Renderer**
  choice (Direct3D 11, Vulkan or Direct3D 12), and the standalone **Voice
  Editor** and **Jukebox > Track Editor** apps.

### In-game PC Settings and Quick Settings

Open **SETTINGS > PC SETTINGS** from the main menu, or **QUICK SETTINGS** from
any offline fight pause menu (including Sparring), to adjust settings inside
the game. Every category and setting includes a bottom help description
(translated into English, French, German, Italian and Spanish; Japanese shows
English). Leaving the page saves changes back to `private/launcher.json` (except
the three game volumes, which sync directly with your in-game Options > Sound
profile).

| Category | Setting | Choices | When changes apply |
| --- | --- | --- | --- |
| **Display** | Display Mode | Windowed, Borderless, Fullscreen | Immediately |
| | Resolution | 480p, 720p, 1080p, 1440p, 4K | Immediately |
| | Screen | 4:3, 16:9, 16:10, 21:9, 32:9 | Next launch |
| | Renderer | Direct3D 11, Vulkan, Direct3D 12 | Next launch |
| | VRR | Off, On | Next launch |
| | Frame Rate | 60, 120, 180, 240 fps | Immediately |
| **Graphics** | MSAA | Off, 2x, 4x, 8x | Immediately |
| | SMAA | Off, On | Immediately |
| | Sharpening | Off, Low, Medium, High | Immediately |
| | Ambient Occlusion | Off, On | Immediately |
| | Lighting | Original, Per-pixel | Immediately |
| **Audio** | Audio Output | Stereo, 5.1 Surround | Next launch |
| | Music / S.E. / Voice Volume | 0–100 (synced with game profile) | Immediately |
| | Hit Voices | Off, Quiet, Normal, Loud | Immediately |
| | Jukebox Toast | Off, On | Immediately offline (after DOA ONLINE if online) |
| | Voice Chat | Muted, On, Off | Immediately |
| | Voice Chat Volume | 0–200% in steps of 25% | Immediately |
| | Microphone | Default, or a recording device | Immediately |
| **Gameplay** | Unlocks | Everything, Earn | Immediately |
| | CPU Costumes | Default, Random, No DOA1 | Immediately offline (after DOA ONLINE if online) |
| | Free Camera | Off, On | Immediately offline (after DOA ONLINE if online) |
| | KO Replay | Original, Dynamic | Immediately (off while in DOA ONLINE) |
| | Intro Movies | Play, Skip | Next launch |
| | Dedication | Show, Hide | Immediately |
| | Remember Picks | Off, On | Immediately offline (after DOA ONLINE if online) |
| | Stage Select | Wide Hero, Original | Immediately |
| | Versus CPU | Options, Level 1–Level 8 | Immediately offline (after DOA ONLINE if online) |
| | Costumes & Christie | Import Disc: pick your DOA3, DOA4 or DOAX2 disc image (Christie needs a Japanese or European DOA3 disc) | Next launch, which imports them first |
| **HUD** | Life Bar | Default, 16 colours, Custom | Immediately |
| | Fight HUD | Original, Damage, Stun Meter, Both | Immediately |
| | Netplay Stats | Off, On | Immediately |
| | Frame Data | Off, Sparring, Always | Immediately |
| | Hold Feedback | Off, Sparring, Always | Immediately |
| | Input Delay | Auto, 0 F–8 F | Next match |
| | Text Chat | Left, Stretch, Float, Off | Immediately |
| | Sparring Dummy | CPU, 2P | Immediately |
| | Dummy Playback | Once, Loop | Immediately |
| **Controllers** | P1–P4 | Each connected controller, Keyboard, None | Immediately; read-only in Quick Settings |
| | Keyboard | P1, P2, P3, P4 | Immediately |
| | SOCD Cleaning | Neutral, Up Priority, Last Input, Off | Immediately |
| | Stick Deadzone | Off, 10%, 15%, 20%, 25%, 30% | Immediately |
| | Rebind | Opens Button Config (hidden in Quick Settings) | Immediately |
| | Shortcuts | Lists the port's hotkeys (hidden in Quick Settings) | Read-only |

---

## Mods, custom textures and prompts

### File and archive mods

Give each mod its own folder in `mods/`, beside the launcher, then restart the
game. Your disc files are never changed.

| To | Put the file at |
| --- | --- |
| Replace a disc file | `mods/<mod>/DOA2/<file>` |
| Replace one file inside an archive | `mods/<mod>/DOA2/<archive>.afs/<entry>` |
| Add a costume | `mods/<mod>/costumes/<fighter>/<slot>.xpr` and `<slot>.cat` |

- **Archive entries:** Use the entry's full name (`<name>.adx`) or its number
  (`10.adx`). If several archives hold the same entry, add it to each.
- **Moveset mods:** Keep the original `.bin` and `.mot` names and put both
  files together in `mods/<mod>/DOA2/datahdd.afs/`; files left loose in
  `mods/<mod>/` are ignored.
- **Music and sound:** A plain PCM WAV can replace an ADX entry. The game
  converts it once and keeps its loop points.
- **Load order:** Mods load by name, and later mods win. To choose the order,
  list folder names in `mods/order.txt`, one per line; unlisted mods load last.
- **Turn a mod off:** Start its folder name with `_`.
- **Check what loaded:** See the newest log in `private/play-logs`.
- **Online:** You only pair with players whose active mods match yours, except
  for added costumes ([below](#costumes)).

#### Costumes

`<slot>` is `00`–`99`, then `100`–`159`, and `<fighter>` is one of these numbers:

| No. | Fighter | No. | Fighter | No. | Fighter | No. | Fighter |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `00` | Zack | `04` | Hayabusa | `08` | Leon | `17` | Tengu |
| `01` | Tina | `05` | Kasumi | `09` | Bass | `20` | Christie (imported) |
| `02` | Jann Lee | `06` | Gen Fu | `12` | Lei Fang | `21` | Hitomi |
| `03` | Ein | `07` | Helena | `13` | Ayane | `24` | Bayman |

Each fighter can have up to 160 extra costumes, counting colour and hairstyle
variants, and shows at most 127 costume rows, stock rows included. A model can
hold up to 8 MB of vertex and texture data beyond the game's 2 MiB costume slot.

With **Unlocks: Earn**, added costumes are open from the start. To earn them
too, turn on **Earn Added Costumes** on the launcher's **Gameplay** page. Each
Story or single Time Attack clear then opens one costume for that fighter, at any
difficulty: a stock one, then an added one, in turn. When one kind runs out, the
other continues. Every fighter starts with two outfits, and an outfit's recolours
open with it. Christie starts with two of her DOA3 outfits and earns the rest the
same way, from single Time Attack. A fighter with no added or replaced costumes,
Christie included, keeps a plain list, where each colour is a separate costume and
opens on its own. Online, every added costume and all of Christie's stay open.

Online, two players need not have the same added costumes: one the other player
lacks shows to them as a stock costume, and a message says what you are missing
or which imported costumes differ from yours
([matchmaking](matchmaking.md)). An added costume whose bone lengths differ from
that stock costume's can be picked only when both players have the same files
(and that match can be watched only with them too), and a complete `r<id>` replacement with its own bone lengths, or another joint
blending than the disc's, has to match before you can pair at all. DOA1U
costumes work the same way.

Setup imports the DOA3 Booster Pack and *Dead or Alive 1 Ultimate* (DOA1U)
costumes from your DOA2U disc, and more from your own DOA3 and DOA4 discs if
you add them. To import them yourself (requires `numpy`; large DOA4 costumes
also need `Pillow>=11.2.1`):

```
python tools/import_doa1_costumes.py
python tools/import_doa3_costumes.py --doa3 <DOA3 ISO or folder>
python tools/import_doa4_costumes.py <DOA4 ISO or folder>
python tools/import_doa5_costumes.py <DOA5LR folder with game.exe>
python tools/import_doa2_costumes.py <DOA2: Hardcore ISO>
python tools/import_doa1ps1_costumes.py <PlayStation Dead or Alive .cue>
python tools/import_doax2_swimsuits.py <DOAX2 ISO or folder>
```

Run any of these with `--help` for more options. If you have an older flat
`mods/doa3-disc` folder, a full DOA3 import updates it to the current layout.

The DOA3 import adds 31 costumes (29 from the USA disc) that DOA2U, its
Booster Pack costumes and DOA4 do not have. Hayate's are on Ein. Bass's blue
one is too large to import. Add `--include-duplicates` for Kasumi's DOA3
versions of outfits DOA2U already has.

Kasumi's and Lei Fang's DOA4 costumes have DOA4's other hairstyles. Confirm the
costume with a different button, as with their DOA2U costumes:

| Button | Default key | Kasumi | Lei Fang |
| --- | --- | --- | --- |
| **A** | Z | Hair down | Hair down |
| **X** | A | High ponytail | Braids |
| **Y** | S | Low ponytail | |
| **White** | Q | Braid | |

Each hairstyle uses one of the fighter's 48 places. Costumes come first, so if
you have many, the game leaves out the hairstyles that no longer fit. Online,
you can pick the hairstyles that both players have, as far as there is room
after both players' costumes.

To play without imported costumes, set **Added Costumes** to **Off** on the launcher's
**Gameplay** page. The game then leaves out every costume these imports made,
and builds and disc imports skip costumes and the packs below but still import
music and hit voices. Your own costume mods stay, and DOAXBV swimsuits have
their own **Swimsuits** switch. Nothing is deleted. After you turn it back **On**,
the next start imports missing costumes from your saved DOA3 and DOA4 discs. If
you built the game while it was **Off**, build it again (choose **Disc 2 ISO**)
for the ones from Disc 2 and the packs.

Neither this switch nor **Christie** splits players online. With **Added
Costumes** off you see a stock costume where the other player wears an imported
one, and they still see their own. With **Christie** off, nobody can pick her in
a match with you, and you cannot watch a fight she is in.

Setup also downloads two DOA3 mod costume packs from their authors (about
220 MB): 73 costumes by Gultigargar in `mods/doa3-gultigargar` and 26 by usagiZ
in `mods/doa3-usagiz`. It leaves out costumes DOA2U or the other imports already
have and ones that do not convert. A pack that fails to download is skipped and
tried again on the next build. To leave a pack out, rename its folder to start
with `_`; a deleted folder is downloaded again. The packs fill 18 of Kasumi's 48
extra slots. Online, a player without them is told to add DOA3 costumes, but a
DOA3 disc does not have these.

The DOA1U import adds the 35 costumes DOA2U has no version of, in
`mods/doa1u-costumes`. Setup runs it once, unless a mod folder, active or
turned off, already has them; an active folder left empty is retried. After an
update that improves the conversion, setup converts `mods/doa1u-costumes` again,
but not a renamed or turned-off folder. Raidou's costumes are on Hayabusa and the
helmeted test character's on Kasumi, who keep their own moves and voices.
Hands and faces switch between DOA1U's few poses. Add `--include-duplicates`
for the DOA1U versions of the 18 outfits DOA2U already has, or
`--only kas06 rai00` for single costumes with their colours. Costumes a
fighter has no room for are skipped.

The DOA5 import never runs on its own: choose `game.exe` in your DOA5LR folder
under **Game > Import Disc** (on macOS, the folder), drop it onto the launcher,
or use the command above. It takes 10 to 20 minutes.
It reads your own PC copy of *Dead or Alive 5 Last Round* with its
installed DLC (requires `numpy` and `Pillow>=11.2.1`) and adds every costume of
the DOA2U fighters: about 660 with all DLC, in about 5 GB of `mods/doa5-<fighter>/`
folders. Delete such a folder to remove that fighter's costumes, or import a few
with `--only kas00 aya03`. Hayate's costumes go on Ein, and Christie's need an
imported Christie. Fighters keep their DOA2U head, face and hair, and the DOA5
body's skin takes that head's color; Hayabusa's masked costumes keep their DOA5
hood. `--doa5-heads` imports DOA5's heads and hair instead, into the same slots.
The bodies keep DOA5's cloth movement and normal and specular maps, and with a
DOA2U head the women's ribs, arms and thighs are slimmed towards DOA2U's. DOA5's other color sets and its wet and torn states
are not imported.

An added costume can have hair and cloth movement in a `<slot>.mcl` beside its
`.cat`: version 1 holds DOA4 cloth sheets, version 2 bone chains for DOA5 hair,
skirts, sleeves and ribbons. The game rejects a file with an out-of-range count
or index; without one the same parts hang rigidly.

Two more discs hold costumes DOA2U lacks. Choose one under
**Game > Import Disc**, drop it onto the launcher, or use the commands above:

- ***Dead or Alive 2: Hardcore*** (PlayStation 2, USA, SLUS-20071): nine
  costumes for Kasumi, Ayane, Tina and Lei Fang in `mods/doa2hc-costumes`,
  with their own hair and cloth movement and moving faces and hands.
- ***Dead or Alive*** (PlayStation, USA, SLUS-00606; the `.cue`, with its
  `.bin` files beside it): 40 costumes DOA1U lacks, for Ayane, Tina, Lei
  Fang, Kasumi, Bass and Raidou (on Hayabusa), in `mods/doa1ps1-costumes`.
  Hands and faces switch between the original game's few poses.

Character Select lists added costumes by game, oldest first (DOA1 and DOA1U
together, DOA2: Hardcore, DOA3, DOA4, DOA5), then the costumes of other mods.
When two imports add identical outfits to the same fighter with the same
colours, hairstyles and cloth files, the list keeps the first copy.
Remember Picks still recognises either copy.
Hitomi's two blue DOA4 maid dresses share one browser tile. Pick the tile,
then press Left or Right on the costume row to switch between them.

Other versions of these two discs are refused. Both importers take `--only`.

### Custom textures

- Place PNG or DDS replacements in `textures/replacement/` named by texture key
  (e.g. `256x256_90b9f6d015002a1c_DXT1.png`) at any resolution; packs made for
  DOA2U-XBERecomp work here too. `A8` and `V8U8` textures remain untouched.
- Enable **Texture Dump** (`PNG` or `DDS`) on the launcher's **Gameplay** page
  (or `RECOMP_TEXTURE_DUMP=png|dds`) to dump each texture once to
  `textures/dumps/` for editing.
- **Material maps:** a mod's `mods/<mod>/materials/` folder (any subfolders)
  gives a texture a normal map and a specular map, named like that texture's
  dump with `_n` or `_s` added: `256x256_90b9f6d015002a1c_DXT1_n.dds` and
  `..._s.dds`. The key is the texture as the game uploads it (a costume's own
  diffuse in its `.xpr`, at its converted size), so every costume that shares
  a skin or hair texture shares its maps. Maps are DDS (DXT1, DXT3, DXT5 or
  32-bit BGRA, with their mip levels) or PNG, at any resolution. A normal map
  is tangent space with X in red and Y in green (X along the texture's
  rightward axis, Y up the image, 128 for zero); blue is ignored. A specular
  map holds its strength in red, and its alpha (not DXT1, which uses a default)
  is the gloss, sharper toward 255. Lit costume draws whose texture has maps
  then light per pixel with the game's own lights, whatever the **Lighting**
  setting; other draws keep their look. `tools/costume_materials.py` computes
  keys and names and writes the files for importers. Maps change only the
  picture, so they are not part of the netplay mod digest.
  `RECOMP_MATERIALS=0` turns them off.

### Dynamic button prompts

- **PlayStation glyphs:** When a PlayStation controller is active, on-screen
  Xbox button prompts swap to Cross, Circle, Square, Triangle and L1/R1/L2/R2
  art (Kenney's CC0 Input Prompts pack in `assets/glyphs/playstation`), and the
  launcher hint bars show matching glyphs. Built-in keys cover the game's 64x32
  prompts; add extra resolutions in `textures/playstation-buttons.txt` as
  `<key> = cross,circle`.
- **Keyboard keycap prompts:** When the keyboard is the active input device,
  prompt icons render as rounded keycaps labelled with your current key
  bindings.

---

## Controls and rebinding

Supports Xbox, PlayStation and other SDL3 controllers (hot-plug aware), plus
keyboard input on any chosen player port (**P1** by default).

- **Player ports:** Left and Right on **PC Settings > Controllers > P1–P4** give
  that port the next device; what it had moves to where that device was, so two
  players can swap sides without replugging. The first controller shares P1 with
  the keyboard until one of them is moved. A controller that disconnects returns
  to its port. The keyboard's port is saved; controller ports last until the game
  closes.
- **Fight sticks and unmapped joysticks:** A device SDL3 has no controller mapping
  for works as a plain joystick: its hat is the D-pad (its lever, if it has no
  hat), its first two axes the left stick, and its buttons in order A, B, X, Y,
  LB, RB, LT, RT, Back, Start, LS, RS, Misc, P1–P4. Rebind it like any
  controller. For anything else, put SDL mapping lines in
  `private/gamecontrollerdb.txt` (each needs its `platform:` field); the game
  reads it at startup. Wheels, throttles and flight sticks are left out.
- **SOCD Cleaning** (`socd` in `private/launcher.json`: `neutral`, `up`, `last`,
  `off`): what opposite directions held together on the keyboard or D-pad send.
  **Neutral**, the default, sends neither; **Up Priority** sends Up for Up+Down;
  **Last Input** sends the newer one, and the older one again once it is released;
  **Off** sends both, as before this setting.
- **Stick Deadzone** (`stickDeadzone`: `0`, `10`, `15`, `20`, `25`, `30`): a round
  deadzone on both sticks. Movement past it starts from zero, without a jump.
- **Online:** if the controller you are using disconnects during a match, a notice
  stays at the top of the picture until one is back on your port or the match
  ends. The keyboard plays meanwhile, whichever port it is on.

### Default keyboard controls

| Xbox control | Default key |
| --- | --- |
| D-pad | Arrow keys |
| A / B | **Z** / **X** |
| X / Y | **A** / **S** |
| White / Black | **Q** / **W** |
| Left / Right Trigger | **E** / **R** |
| Start / Back | **Enter** / **Backspace** |
| Menu Confirm / Cancel | **Z** / **X** |

Outside fights the keyboard's A and B come from the **Confirm** and
**Cancel** keys. If a key also has a fight binding, only its menu action
applies outside fights.

### Global and feature hotkeys

| Key | Action |
| --- | --- |
| **F11** or **Alt+Enter** | Toggle windowed / fullscreen (uses **Display Mode** fullscreen type) |
| **F3** | Toggle FPS, average frame time, and 1-second slowest frame readout |
| **F1** or **`` ` ``** | Toggle free camera / photo mode (offline fights, when enabled) |
| **P** | Freeze / resume scene (offline fights, when free camera is enabled) |
| **F12** | Save clean PNG screenshot (works with free camera off too) |
| **F4** / **F5** | Cycle Frame Data side (`1/3`, `2/3`, `3/3`) / freeze or release snapshot |
| **F9** or **Back + LB** | Record the Sparring dummy / stop (offline Sparring fights) |
| **F2** or **Back + RB** | Play the recorded dummy / stop (offline Sparring fights) |
| **F7** | Mute / unmute voice chat microphone |
| **T** / **F8** | Type Live session text chat / hide or show chat overlay |
| Hold **Back** (2 s) | Offline quit-to-desktop prompt (**A** quits, **B** cancels) |
| **Start + Back + LT + RT** | Xbox soft reset |

**PC Settings > Controllers > Shortcuts** lists these keys in game.

### Rebinding controls

- **In-game:** Open **Options > Controller > Rebind** or **PC Settings >
  Controllers > Rebind**. The left list holds **Keyboard**, **All
  Controllers**, and each connected controller by name, with the pad picture
  below. The rows on the right scroll through every binding: the eight face
  and shoulder buttons, then the D-pad, Start and Back, then **Default**. Each
  row shows the move as F, P and K bubbles (or a D-pad arrow), its name, and
  what presses it: the A/B/X/Y icon or a PlayStation symbol on a controller,
  or a keycap with the key or button name. The keyboard's list starts with
  its menu **Confirm** and **Cancel** keys. Pick a row, press **A**, then press
  the new key or button (pressing the other device type cancels). **Default**
  resets the selected device.
- **Launcher (Windows and Linux):** **Gameplay > Key Bindings** lets you view
  and edit keyboard bindings before launching.
- **Fight-only controller scope:** Controller rebinds apply during active
  fights; menus, pause screens, photo mode and the quit prompt keep standard
  button navigation. Keyboard bindings apply everywhere, except that menus
  take A and B from the Confirm and Cancel keys.
- **Per-model vs. shared controller layouts:** Each controller model keeps its
  own bindings (shared by identical pads and remembered on reconnect). **All
  Controllers** edits the fallback shared layout used by any model without its
  own; **Default** on a single controller clears its model override so it
  returns to the shared layout.
- **Config files (`private/keyboard.json`, `private/controller.json`):**
  Editable by hand (read at startup; invalid entries are logged and skipped).
  Example `keyboard.json`: `{"a": "Space", "b": "Ctrl", "start": "Tab",
  "confirm": "Z", "cancel": "X"}`. A file without `confirm` or `cancel` gives
  them its `a` and `b` keys.
  Example `controller.json` with a DualSense model override (vendor:product ID
  logged on connect, or `guid:<SDL GUID>`):
  `{"a": "LB", "controllers": {"054c:0ce6": {"a": "B", "b": "A"}}}`.
- **Bindable names:**
  - *Xbox buttons:* `up`, `down`, `left`, `right`, `start`, `back`, `a`, `b`,
    `x`, `y`, `white`, `black`, `ltrig`, `rtrig`; keyboard only: `confirm`,
    `cancel`.
  - *Keys:* `A`–`Z`, `0`–`9`, `F1`–`F9`, `F12`, `Up`, `Down`, `Left`, `Right`,
    `Enter`, `Backspace`, `Space`, `Tab`, `Shift`, `Ctrl`, `Esc`. (`F10`, `F11`
    and `Alt+Enter` are reserved and cannot be bound; `F3` and free-camera
    `F1`/`F12`/`P` keep their host actions if bound, whereas `F4`/`F5` yield to
    game bindings.)
  - *Controller buttons:* `A`, `B`, `X`, `Y` (positional, so Cross is `A`),
    `Back`, `Start`, `LB`, `RB`, `LT`, `RT`, `LS`, `RS`, `Up`, `Down`, `Left`,
    `Right`, `Misc`, `P1`–`P4`, `Touchpad`.

---

## Status and known issues

Current release: **0.9.0**. Story, Watch, Sparring, every stage, every ending
and rollback online matches run in development testing, while several newer
features and edge cases are verified in unit/presenter tests or disassembly and
have not yet been exercised in full live playthroughs. Unhandled GPU draws stop
the runner with a diagnostic line in `private/play-logs`.

### Area status

| Area | State |
| --- | --- |
| Boot, menus, attract demo, character select | Working |
| Stages and endings | Every stage, Story ending, credits and epilogue played |
| Tengu's stage (The Miyama) | Selectable before Random in all modes (including offline/online Tag and Team Battle); played in Sparring and Live single battle |
| All stages in Tag & Team Battle | Verified in unit tests and lifted-code probes (Stage Select, rotations, courses, tier transitions, KO replay, spectator stream); not yet played through in a full live Tag or Team match |
| Christie (DOA3 import) | Playable with all 5 DOA3 costumes, DOA3 voice/subtitles, Command List / Exercise, DOA4 hit voices, and optional DOA4 slope throws; no Story mode, and special tag throws only with Helena |
| Story, Watch, Sparring | Played in development runs (including 4K / 60 fps Watch fights on The Burai Zenin); other characters, Versus, Tag, Survival and Time Attack not fully played through |
| Native 16:9, 16:10, 21:9, 32:9, up to 4K, MSAA (up to 8x), SMAA Ultra | Working; `32:9` tried in attract demo and Story character select on D3D11 and Vulkan |
| Direct3D 11 & Vulkan (Windows) | Working (Vulkan not yet tested on AMD) |
| Direct3D 12 (Windows) | Available in launcher; presenter tests pass on NVIDIA, not yet played through |
| macOS (Metal) & Linux / Steam Deck (Vulkan) | Boot, menus and attract demo render at 60 fps with MSAA and SMAA ([building](building.md)) |
| Vulkan HDR (Windows) | Working on one NVIDIA GPU with HDR on; HDR off, live HDR toggle, multi-monitor moves, AMD/Intel and Linux HDR not yet tested |
| CAS sharpening, Ambient Occlusion, Per-pixel lighting | Presenter tests pass across D3D11/Vulkan (and D3D12 for CAS/AO); CAS and AO spotted in runs, not yet played through or tried on Metal |
| High-FPS interpolation (120 / 180 / 240 fps) | Verified in unit and GPU presenter tests on D3D11 and Vulkan; not yet verified in live playthroughs |
| Audio (3D HRTF, I3DL2 reverb, 5.1) & movies | Working |
| Controllers, keyboard & rebinding | Working; PlayStation prompts and the Rebind rows' PlayStation symbols verified in tests/disassembly (not yet tried on a real PlayStation pad) |
| DOAXBV swimsuits | Six shared fighters (and Christie when present) draw all 328 suits each as a host overlay on Direct3D 11 and SDL_GPU; see [swimsuits](doaxbv-swimsuits.md) |
| Free camera & Photo Mode | Working in attract demo on macOS; fight-mode gate and tightened near clip verified in tests/disassembly |
| Frame Data, Frame Meter, Hold Feedback, Remember Picks, Sparring Dummy, dummy record and playback, Netplay Stats card | Verified against disassembly and synthetic/presenter tests; not yet fully verified in live Sparring or Live matches |
| Online play (DOA ONLINE & rollback) | Players have played matches over the internet. Formally verified only with multiple runners on one machine: Quick Match, lobbies, Team Battle rollback (no desync) and 3–4 runner spectating. Cross-machine and cross-platform play, friends, invites and rankings have no formal multi-machine verification ([Xbox Live](xbox-live.md)) |
| DOA TV, Voice Chat (Opus + XHV) & Session Text Chat | Verified in unit tests (spectating also on one machine); no formal multi-machine verification yet |
| DOA1 Ultimate | Builds from the same disc; a Live match and rematch verified between two scripted runners on one machine; offline modes not systematically verified |
| Hand-written game logic (decompilation) | In progress: 109 game-owned functions (1.14%, 1.53% of game-owned code bytes) plus 4 library functions are replaced by hand-written, tested C (`RECOMP_DECOMP`). The rest runs as translated code ([README](../README.md#decompilation-progress), [decomp guide](decomp-guide.md)) |

### Scripted acceptance

`tools/run_acceptance.py` plays these on the built game and prints this table
([how each is judged](bring-up.md#milestones-and-scripted-acceptance)).

Scripted runs on Windows AMD64, commit `361c39c06b`, 2026-12-29:

| Scenario | Result | Evidence |
| --- | --- | --- |
| Main menu to a live Story fight | Pass | fight_start x1 in Story |
| Tag Battle through its results | Pass | match_end x1 in Tag Battle |
| Survival past its first opponent | Pass | fight_start x2 in Survival |
| SyncTest through a Story fight | Pass | synctest_fight x300 in Story |
| Winner-stays room, three runners | **Fail** | runner 2: desync at frame 1; runner 3: desync at frame 1 |

The winner-stays failure is
[#781](https://github.com/NoRain211/Shizzo2U/issues/781): the winner's next
match, against the player who watched, starts out of sync.

### Known issues

- A demanding moment on **The Burai Zenin** can still drop a single frame.
- On the safari stage, water reflections leave a visible gap between the
  elephants' reflections.
- The game's bloom glows around bright surfaces as on the Xbox, which reads
  more strongly on a sharp 4K image.
- While a fight is frozen in Free Camera / Photo Mode, stage animations such as
  falling leaves and swaying branches keep moving.
