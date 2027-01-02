# Game tasks

Part of [DOA2 Ultimate bring-up](bring-up.md).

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
Online Survival stays on retail stage 9 to preserve lobby protocol and
spectator compatibility; Story keeps its ladder. Offline Single and Tag
Survival open Stage Select (`0x136280` -> scene 4), keep Stage 2's item pack
(models, textures, SFX bank 7 and PRNG table) resident in a dedicated 4 MiB
host region (`XBOX_SURVIVAL_ITEMS_BASE`, `0x08600000`) so two-tier stages
retain both retail stage slots, run item init/update/results preview
(`0x268de0`) on every arena, query `stage_floor_height_at` (`0x146e90`) for
item landing and pickup heights, and preserve `g_initial_stage` on fixed Play
Again (`survival_stage.c`, `stage_select.c`, `tag_stage.c`).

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

With `RECOMP_RANDOM_CPU_COSTUMES=1` (the launchers' **CPU Costumes: Random** or
**No DOA1**, issues #116 and #844), `cpu_costume.c` wraps `battle_get_fighter_costume` (`0xc6b00`,
cdecl character and opponent index). In Story, Time Attack, Survival and Team
(battle modes 3, 4, 6, 7) a plain pick, the character's first costume group or
the second when the player wears the first, becomes a random unlocked group
(`0x11e410`), skipping one that matches the player's costume (`0xc5490`); with
**No DOA1** (`cpuDoa1Costumes: false`), entries imported from DOA1 and DOA1U
are filtered out of the candidate pool.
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

`christie_unlocks.c` keeps what she has earned under **Earn Added Costumes** in
`.recomp-storage/christie-unlocks-v1-<profile hash>`, as the Xbox profile has no
costume count for her. The same hook counts a clear: the results screen
(`0xd8960`) is its only caller, and a Time Attack run gets there only by
finishing the ladder. The count limits her rows at `0x11e410`, and `0xdbe10`
draws her unlock notice, which the game would give another fighter's name.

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
faces at boot. Team Battle's Character Select takes its 60×33 member icons
from `0x127580`, whose 15 ids are on its stack, indexed by cursor. Christie's
read the return address, which crashed, so `christie_ui.c` answers with a cut
of her select icon. `match_intro_move_select` (`0x110b70`) temporarily marks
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

The same seam records and plays back the dummy (`sparring_record.c`). While
recording, each input pass copies the player's 0x30-byte record
(`g_player_pads`, `0x87d260`) to host memory and to the dummy, then clears the
player's; playback copies the stored records to the dummy. Both lend the
player's pad index, so its button mapping applies and no second pad is needed.
Both sides' records are restored with the flag and index at `0x11710`, so
pausing and the camera still read the live pad. The take holds 600 passes and
is dropped at the first Swap outside an offline Sparring fight. The pass also
needs `recomp_game_in_active_fight`, so a pause freezes it.

Each pass also keeps the camera side (`0x87d49f`), which the game reads left
and right as forward or back by (`0x11f70`, `0x1a270`). Playback on the other
side swaps left and right in the record: bits 2/3 and 18/19 of its five button
words (`0x00` to `0x10`) and the sign of the three x values (`0x1c`, `0x20`,
`0x24`), as `input_update_pad_state` (`0xfa760`) lays them out. In the real
game a take made before a throw swapped the fighters gave the same walk, punch
and hold after it; the same side-step stays toward the same edge of the screen,
so it is the other of its two moves.

Sparring reads Back itself: `0x2928f0` tests a press on its pad and calls
`0x291f00`, which resets both fighters through `0x1112e0`. The Back + LB / RB
shortcuts therefore withhold Back in a Sparring fight and deliver it when it is
let go, unless a shortcut used it, Start joined it (the soft reset) or the
quit prompt opened. This is read from the disassembly and covered by the
synthetic test; it has not been played.

There is no save and load of a Sparring position. `guest_snapshot.c` restores
guest RAM only; a rewind is safe because SyncTest and rollback also restore the
modules in `synctest_modules.c` and run with the frame-locked clock and
synchronous file reads, which offline play leaves off. The modules also refuse
a load once a file was closed, a read is in flight or a fiber or thread ended
since the save, which seconds of offline play do not rule out. Restoring RAM
alone would leave file handles, DirectSound voices, D3D8 resources and fiber
stacks from the later time.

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

The last category, Controllers, has four rows, one per player port:
their labels (`P1` to `P4`) and values (the host's name for the pad on that
port, `recomp_input_host_pad_name`, a copy kept under the bindings lock) are written into a guest buffer as the
page draws, and the buffer is cleared as the draw ends, so a host's controllers
never rest in guest memory and rollback and SyncTest see none of them. The
game's thread owns the host pads (it samples first, and only a sample claims
them; another thread gets no input), and it draws the page too, so the pad set cannot change during a draw. A name
is cut to what the game's font and the value column take
(`controller_names.c`); a port with no pad reads Keyboard (port 0) or None,
and a pad with no usable name reads Controller. Left and right on a row ask the
input host for the port's next device (`recomp_input_host_step_port`), which swaps
two ports and then keeps every port silent until what is held is released, or the
press would step again from the pad's new port. The rows only show in Quick
Settings, where a swap could take the pad from whoever paused. The value draw gets
no cursor on Rebind or Shortcuts, so those rows show no arrows.

SOCD cleaning and the stick deadzone run in `input_host_win32.c` as a pad is
sampled, before a sample reaches the guest or a rollback session's local pad, so
both sides of a match and every rerun frame see the same cleaned input. The lost
controller's notice is presenter text (`overlay_hud.h`), never guest memory.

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
