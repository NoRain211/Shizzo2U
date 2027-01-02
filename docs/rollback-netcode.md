# Rollback netcode

Status: the save/replay core, a rollback ring, input prediction, a frame-synced
transport, and the game's own Xbox Live fights on top of them. Live fights roll
back; the game's pages and its menus run in lockstep. `RECOMP_ROLLBACK=loopback`
plays the same session against a generated peer for a determinism test. A
frame-locked clock and SyncTest (`docs/bring-up.md`, Determinism checks) save,
replay and compare whole frames, with guest RAM in page snapshots
(`guest_snapshot.c`). Watching a fight uses the game's own state stream, not
rollback ([Xbox Live](xbox-live.md)).
Game addresses below come from static analysis of `/DOA2.xbe` in Ghidra
unless a section says otherwise.

## The game's Xbox Live lockstep

Online fights use delay-based lockstep over XNet UDP. The host picks a batch
size of up to four frames (`g_lockstep_batch_frames`, `0xf192a4`) and a
delay in batches (`g_lockstep_delay_batches`, `0xf19af8`) when it starts the
exchange (`online_lockstep_host_start`, `0x29c7b0`); the guest copies both
values from the start packet. Each frame, `online_lockstep_frame`
(`0x298930`) packs the local pad into a 20-byte record
(`online_lockstep_pack_pad`, `0x2937b0`) in a ring of 2 sides x 16
batches x 4 frames (`g_lockstep_pad_ring`, `0xf1a1f8`), scheduled
`delay` batches ahead. A full batch goes out through
`online_send_lockstep_packet` (`0x29fc00`). When the peer's batch for the
current slot has not arrived (`g_lockstep_batch_received`, `0xf09a00`),
the frame sets `g_lockstep_stalled` (`0xf0a540`), skips the pad update and
resends every four frames. Sequence numbers with the high bit set are resend
requests; `0xfffffffc` to `0xffffffff` are stop, stop acknowledgement,
start acknowledgement and start (`online_lockstep_receive`, `0x29c1b0`).

Received input reaches the fight through two virtual pads.
`online_lockstep_apply_pads` (`0x293870`) unpacks both sides into
`g_pad_state` slots 5 and 6 and recomputes their pressed and released edges.
`fight_copy_player_pads` (`0xda080`) copies `g_pad_state[g_player_pad_index[p]]`
(`0x8a56dc`) into the four per-player input blocks at `0x87d260`, which the
fight and the frontend read. The frontend's online match scene
(`frontend_online_match_update`, `0x1318e0`) calls the lockstep once per
frame, so character select also runs in lockstep. The match RNG is
MT19937, seeded from the lockstep token at `0xf09b88`, the session key's
two dwords at `0xf21cdc` and `0xf21ce0`, and `g_lockstep_batch` at `0xf0a560`
(`online_seed_random_from_session`, `0x127a00`). The token is a FILETIME that
`online_lockstep_host_start` (`0x29c7b0`) writes and sends, and the joiner
adopts it from that start packet in `online_lockstep_receive`'s `0xffffffff`
case, so both sides hold the same value; both hold the same session key too.
The batch counter is the number of batches this side had exchanged when the
scene reached the seeding call, the only per-side term; it matches on one
machine but not across two peers, so `live_fight.c` zeroes it for that call.
Both sides should then start the fight from the same RNG state, which a
matched-build two-machine session has not yet confirmed. The reported
two-machine session desynced at its first check before this change.

`game_mode_match_update` (`0xdb030`) also reseeds the RNG every frame once
the batch reaches 10, from the session key, the token, `g_online_match_seq`
(the word at `0xf19a57`) and the live batch. The lockstep start
(`0x29c1b0`, `0x29c7b0`) zeroes the batch, but the game's own exchanges run
on while the round handshake (`battle_online_round_start`, `0xd1000`)
waits, and each side reaches its own count. In two-machine runs at about
173 ms round trip, 3 of 4 matches failed their frame-30 check. A Live
session therefore zeroes the batch where it starts
(`recomp_live_reset_lockstep_batch`), and each session frame adds one on
both sides, so the reseed waits for session frame 10 on both.

On the Xbox, a stall does not freeze the fight. In the PC port it does: the
lifted lockstep waits inside the frame for the missing batch. The rest of this
paragraph is the static trace of the Xbox code, made before the Live
adapter could reach the online match scene (XNetStartup used to fail and
there was no XOnline logon). Game logic runs in task fibers resumed by
`task_fiber_scheduler` (`0xfa440`); the only pause is a per-slot suspend
bit set by `task_slot_set_flag_2` (`0xfa390`), and its callers are round
start and end, movies and fight setup. `game_mode_task_main` (`0xdaef0`)
copies the pads and runs the mode update from `g_game_mode_table`
(`0x6959f0`) every frame, and `fight_task_main` (`0x5c3e0`) and the other
fight tasks from `0x69cc0` run as well. None of their call trees, nor any
mode's init, update or exit, reads the lockstep state. During a stall the
fight keeps running while pads 5 and 6 hold their last applied state,
including its press edges. The stall flag only gates the frontend's own pad
update (task loop at `0x13b800`), the waiting indicator
(`online_stall_indicator_update`, `0x131040`) and the round-end waits
(`0xd1000`, `0xd1280`, `0xd1570`, `0xd1f10`, `0xd2070`). Rollback
therefore has to pace frames itself: the host blocks at the frame boundary
when the remote side falls outside the prediction window.

## What rollback can reuse

The lockstep proves the fight simulation is deterministic given both pad
streams and the seed, at least on the Xbox. The virtual pad slots and
`g_player_pad_index` give one clean place to inject remote input, and the
20-byte record is a ready input format. The lockstep transport, its stall
loop and the XOnline role handshakes do not carry over: Live's rollback
replaces the lockstep for a fight, and the game's own pages provide logon and
matchmaking.

## Host state

Rollback needs a save and restore of everything a fight frame changes, taken
every frame and restored several frames at a time. Most of it now exists for
SyncTest.

- Guest RAM snapshots: on Windows the runner allocates guest RAM with
  `MEM_WRITE_WATCH`, and `guest_snapshot.c` keeps a ring of save points
  that each store only the pages changed since the previous save. Write
  watch also reports `ReadFile` writes, which host read workers make
  straight into guest RAM. A save reads the list of written pages without
  clearing it and compares each with a shadow copy. After a clear the
  first write to every page faults, about 0.7 us each or 0.17 ms for a
  fight frame's 260 pages, so the list is cleared only once it holds more
  than twice the changed pages plus 64. Linux 6.7+ tracks written pages the
  same way with `userfaultfd` async write-protect (`UFFD_FEATURE_WP_ASYNC`)
  and `PAGEMAP_SCAN`. Older kernels, kernels that refuse it, and macOS
  protect the pages with `mprotect` instead: the first write to a page faults,
  and the handler marks the page and makes it writable. If that also fails,
  every page is compared, which is too slow to rewind inside a frame. The `mprotect`
  path is tested on Linux only. Saves and loads must run while no host thread
  writes guest RAM, so netplay makes file reads synchronous as SyncTest does.
- Each XAPI fiber keeps its C continuation on a native host stack. On
  Windows, parked fibers are saved with their captured context and live
  stack (up to 64 KiB), so a rewind restores the C frames as well as the
  guest registers. POSIX hosts save the stack pointer and the live stack
  the same way, since their switch keeps the registers on the stack. The
  fiber test rewinds a parked task on x86-64 Linux; a whole session's
  rollback on Linux and macOS is unverified.
- The other host modules (heap, allocations, threads, files, input, D3D8
  with its table of owned resources, DirectSound) save and restore their
  own state.
- `frame_time_update` (`0xfefc0`) feeds QueryPerformanceCounter time into
  `g_frame_time_6000ths` and `g_frame_fps`. `0x2506f0` spawns into a pool
  only when the frame time is below 101, so a slow frame changes guest RAM.
  The frame-locked clock makes time a function of the frame count.
- Re-simulated frames must not present, play sound or rumble. The D3D8
  adapter can skip the flip and GPU work, and the buffer adapter can drop
  audio output, while their models keep advancing. Host output keeps its
  own real-time place in each buffer outside the saved state, so an unchanged
  voice keeps playing smoothly across a rewind; when hidden frames finish, any
  voice whose generation or identity diverged (a phantom predicted one-shot
  rolled back, or a voice restarted during rerun) resets its host queue and
  re-applies routing cleanly. A skipped flip still
  runs Present's vblank wait, which moves guest time even though the frame
  clock never sleeps there; without it hidden frames diverged.
- The DOA4 costumes' host-side cloth (`multi_cloth.c`) is only drawn, never
  read by the fight. In a Live session it steps once per shown frame and is
  neither saved nor rewound; a physics reset on a hidden frame waits for the
  next shown one. Its vertex bytes in guest RAM therefore differ between
  peers, outside the fight hash. SyncTest, and Loopback without
  `RECOMP_ROLLBACK_SKIP_HIDDEN_DRAW=1`, still step, save and restore it on
  every frame, since they compare those bytes.
- The game's own cloth, hair, ribbons, ropes and grids (`0x5a740`) follow the
  same rule: only draws read them, and they were about a third of a hidden
  frame. Their nodes live in guest RAM, which a rewind does undo, so
  `live_fight.c` keeps the last shown frame's nodes and puts them back before
  the next one. Accessories, which move thrown items, still run on every
  frame. The node pools (from `0x80b7a8`) differ between peers, outside the
  fight hash.
- Frames that write saves or present from the display mode change cannot be
  rewound. A rollback window must not reach back past one.
- Both peers must produce identical floating-point results. Basic float
  operations are IEEE-exact on every host once GCC and Clang stop fusing
  multiply-adds (`-ffp-contract=off`). The x87 transcendentals are not: each
  host's libm differs in the last bit for a few percent of inputs. The runner
  defines `RECOMP_PORTABLE_MATH`, so generated fsin, fcos, fptan, fpatan,
  fyl2x, fyl2xp1 and f2xm1 call one copy of musl's code (`musl_math/`).
  `portable_math_test.c` pins a hash of 160,000 results; MSVC, GCC and Clang
  on x86-64 and arm64 Linux all match it.
  `RCPSS` and `RSQRTSS` are table approximations whose bits differ between
  Intel and AMD, so the runner computes Intel's result on every host
  (`recomp_types.h`; see `docs/bring-up.md`). It is taken to be the Xbox
  CPU's. That is not measured on a console.
- The game reads its widescreen (XC_VIDEO) and surround (XC_AUDIO) settings
  in its own logic. A Live fight's desync check ignores everything outside the
  fight (below), so each player keeps their own settings. The presenter fits
  the game's 4:3 or 16:9 picture into the window with black bars, and a player
  on stereo speakers hears the 5.1 mix folded to stereo. A 16:10 or ultrawide
  player keeps their own shape too: it changes projection bytes the fight
  check ignores.

## Rollback session

`rollback.c` keeps both sides' pads by frame. A remote frame that has not
arrived runs with the last remote pad; when its pad arrives and differs from
the one that ran, the session rewinds to the earliest wrong frame. A local
pad is stored with the values DOA2's pad update (`0xfa760`) reads as zero
set to zero: sticks within 0x2000 of center, face, Black and White under
0x20, and triggers under 0x80. A resting stick's noise is then no
misprediction. Past those limits the fight reads exact stick values (a
0x5000-wide tracker in `0x1f4c0`), so a held stick's noise still rewinds.
The local side runs at most `RECOMP_ROLLBACK_WINDOW` (8) frames past the last remote
pad. The ring in `synctest.c` keeps saves of SyncTest's modules and the
guest RAM pages, each tagged with its frame, and refuses a load that SyncTest
would skip.

The runner drives the session from the Swap boundary. At the newest frame it
adds the pads that arrived, then either loads the earliest mispredicted
frame or saves the frame about to run. A rewind only ever goes back to a
frame that started before the other player's pad for it arrived, so only
those frames save. A desync check hashes live RAM and needs no save.
Lockstep frames and frames whose pad came in time skip the
save, and their RAM changes fold into the next one. In a localhost fight of
2,400 frames the two sides made 79 and 106 saves. The frame's pads become the input
adapter's sample source, so every XInputGetState in that frame reads the
same pad however often the game polls. Frames run again are hidden.

`RECOMP_ROLLBACK=loopback` tests this without a peer. From swap
`RECOMP_ROLLBACK_START`, a generated remote player on port 0 changes pads
nearly every frame, and its pads arrive `RECOMP_ROLLBACK_LAG` frames late
(default 4, at most 8). At session frame `RECOMP_ROLLBACK_FRAMES` (default
600) every pad arrives. After the last rollback the runner exits 0, first
writing guest RAM, with SyncTest's host-scheduled ranges zeroed, to
`RECOMP_ROLLBACK_DUMP` when that is set. Lag 0 never predicts, so its dump
is the reference.

From swap 3000 of the scripted Story fight, lag 4 over 600 frames rolled
back 594 times (2,376 frames run again) and lag 8 over 900 frames 890 times
(7,120 frames). Both dumps matched lag 0 byte for byte, and two lag 0 runs
match each other, so separate processes simulate the same frames. File
times are reported to the guest: a loopback run reads the save folder's
host write time into guest RAM (8 bytes at `0x49c304`), so two dumps
compare only while that folder is unchanged between their runs.

With `RECOMP_ROLLBACK_SKIP_HIDDEN_DRAW=1`, as Live runs, a hidden frame at
lag 8 costs about 0.7 ms in a Story fight and 1.0 to 1.1 ms in a four-fighter
Tag fight on the development machine, plus about 0.2 ms for its save. Before
cloth moved only on shown frames and a sound status stopped pumping its
voice, the same runs, side by side, took 0.8 to 1.0 ms and 1.5 to 1.7 ms. On
that Tag stage an effect asks for the status of all 40 voices once per
object, about two million calls a second.

Limits of this stage:

- A save that cannot be rewound ends the run (`rollback:unrestorable`). At
  lag 8 the Story save after the fight, about 1,050 frames in, does this.
  Live sessions return to lockstep before the save after a match (see
  "Live fights"); `RECOMP_ROLLBACK` runs do not.
- Loopback has no local player, so port 1 stays empty.
- Two early hidden-frame runs ended with exit code -1 and no host report.
  Both started while the runner was being rebuilt and other runners were
  being killed. 69 later lag 4 runs of 1,000 frames, several at once, on
  this build and on a rebuild of the commit that first showed it, all exited
  normally, so the cause is unconfirmed.

## Live fights

`live_fight.c` hooks the game's Live fight. The game's first-round start
(`battle_online_round_start`) runs as on the Xbox, including its ready
handshake. The rollback session starts on the first frame after it returns,
as `RollbackMode::Live` in `netplay_session.cpp`, and replaces the game's
delay-based lockstep for the rest of the match. Both sides clear the pad
records first, all 0x30 bytes of each: the key-repeat latch at `+0x28` keeps
a side's last frontend press, so a stage chooser's last direction against the
other side's A failed the frame-30 check. A direction held across the start
stops auto-repeating until it is pressed again, and both players need a build
that clears the whole record, which the netplay build check already requires.
They clear them as the handshake returns too: its last act (`0xd1205`) resumes
the frozen fight tasks (3 and 5 to 11), and they run one step in that same
scheduler pass, before the frame boundary that starts the session. The game
mode task (0) has already copied the pads and run the game's own lockstep for
that pass, and nothing writes them again before that step, so without the
clear each side's step read its own last lockstep pads. While bit 0 of the
lockstep flags marks the game's lockstep participants, they are the fighters
(their XUIDs in `g_lockstep_player0_id` and `g_lockstep_player1_id`, resolved
through the session table), so a 3+ player lobby pairs the right two and a
spectator, being neither, gets no rollback. While the flag is clear, the game
itself takes session slots 0 and 1, and so does the runner, with the local
fighter being the slot marked at `+0x2c` or holding the logged-on XUID; a
spectator, outside those slots, matches neither.
The player index comes from the two fighters' virtual addresses, which both
sides read the same way.
Either side's request to stop its lockstep rides a pad bit, so both sides end
the session on the same frame; what follows (results, win poses, the lobby)
runs on the game's own Live messages, unsynced. A timeout, a failed rewind,
a profile save on a mispredicted frame or too little memory for the saves
hands the fight back to the game's Live code without stopping the runner. A
desync only reports (see "Desync checks"): the game's own lockstep cannot
continue one fight from two different states, so ending the session made the
two fights drift apart for good. The window closes to lockstep while a Live
page that writes the profile (voice or volume settings) is open over the
fight, so that save runs on confirmed pads. A write that finds itself on a
mispredicted frame is refused before it reaches the disk. A session that ends
before the frame carrying the stop bit sends the game's own stop request, since
a lost one left both players stuck at the end of the match. See
[Xbox Live](xbox-live.md).

Survival, and Team Battle with more than one fighter on a team, run on the
game's own lockstep without rollback. Their next fighter comes in from the
room's own messages in the middle of a match, which the two sides handle on
different frames, so those sessions broke at the first change of fighter.

The game's own datagrams still arrive during the session, and
`live_transport.c` logs each by the session frame that received it, so a
frame run again receives the same ones. Every run of a frame replays its log
from the start (`recomp_live_transport_frame_begin`). Before that, a second
rewind to the frame last replayed resumed past what the first rerun handed
out, and the keepalive (type 5, sent every 241 frames) could be lost on one
side only. The game counts frames since each player's last datagram and
forces a winner past 1,200 (`online_emergency_rival_lost`), so that side's
fight ended alone: 3 of 21 relayed test runs desynced so.

Start opens the game's online pause menu on the side whose player pressed it,
and only there. As on the Xbox, each console's own controller is its active
guest port (`g_frontend_active_pad`, `0..3`, usually port 0), and the
opponent's pad sits on the spare port (`1` when active is `0`, else `0`), on
both sides. `recomp_netplay_session_pad` maps them that way for either player
index, and `live_lockstep_frame` copies the active port to slot 5 and the spare
port to slot 6, so the fight still reads the local pad in slot 5 and the remote
pad in slot 6 and no fighter swaps. The game's pause poll (`pause_menu_poll`,
`0xdbb90`; online branch at `pause_menu_open`, `0xdbb50`) and the menu's page
update (`pause_menu_page_update`, `0xdb400`) read the active port alone, so the
other player's Start and menu input never reaches this side's menu, and a
joiner (player 1) can open its own: PAUSED with CONTINUE, COMMAND LIST,
FRIENDS, PLAYERS, ONLINE OPTIONS and QUIT SESSION (items from `0x695ae0`; the
offline menu also offers CHARACTER SELECT and QUIT). The fight keeps running
behind the menu with the same two pad streams, so the round timer and both
fighters advance, and the pauser's local pads are cleared once (`0x292e50`).
The pauser closes its menu with A or B (`pause_menu_close`, `0xdb280`); the
rollback session keeps supplying both pad slots until the session ends. The
menu's two bytes, `g_pause_menu_player` (`0x878390`) and `g_pause_menu_open`
(`0x87ae02`), are therefore one side's own; the fight never reads them, so the
desync check leaves them out (see "Desync checks", and `live_fight_rules.c`).
`g_pad_state` physical ports now differ per side and sit outside the hashed
ranges. Rumble follows the active port: the game drives its local controller
there, so only that guest port reaches the matching host pad. Detached XOnline
friend and invite mutations (`live_xapi.c`) are skipped during hidden rollback
rerun frames so rewinding an open Friends or Players overlay does not resend
duplicate backend requests. Loopback keeps its own order (its generated peer on
port 0, the local port 1 empty).

### Agreed match setup

Each console works out both fighters for itself, from selection bytes that
spectating, Story and the demos also write. In #781 a former spectator held
costume 0 for its own fighter and the opponent held 80. `battle_start_fight`
(`0xce050`) writes the side records back from the fighters it loaded, so by the
round start a different costume byte is a different model, and copying either
byte over the other would only hide it. So the two agree before either loads
(`live_match_setup.c`), in a hook on `battle_online_start_sync` (`0xd0cf0`), the first call
`battle_start_fight` makes online:

- Each player's own side is what that player's runner says it is: one fighter
  in a Single match or a two-player Team Battle, two in a Tag match. The lower
  virtual address says the stage. Rounds, time and life already come from the
  session's own settings.
- The message is content kind 6, with its own version byte, over the same
  datagram as the costume lists. It carries a nonce that is new for each fight
  and echoes the other side's, so a late message of the last fight cannot settle
  this one. It goes again every 50 ms, while frames run, and a side that is done
  keeps answering.
- A side whose bytes differ from the agreed setup logs `match setup here
  differed` and rewrites its side records, lists, rosters and the header its
  spectators load from. A side that already agrees writes nothing.
- The wait ends when the game loses the match, or after 15 s without an answer.
  The game's own picks then stay.

The hash of the setup each side holds as the session starts is part of the
rollback session id. If the two still differ, neither accepts the other's pads,
so frame 0 never runs and the session ends as a timeout. The `RNG seed inputs`
log line has the hash on both sides.

Survival and larger Team Battles skip this: they have no rollback session, and
their members can be more than two players. The round start then clears the list
places a fight does not use, in Tag matches too.

This is tested over synthetic guest RAM only (`live_fight_test.c`). It has not
been played on two runners yet, and which code first writes the wrong pick in
#781 is still not known.

## Netplay stats

PC SETTINGS' **Netplay Stats** row, off by default, renders a native-resolution
translucent telemetry card over every presented frame of a session through the
presenter's Dear ImGui overlay (`recomp-runtime/netplay_stats.c`,
`recomp-runtime/overlay_imgui_panel.cpp`), anchored in the bottom-right corner
and lifted above the Frame Data bar when both are visible:

- Header status strip: connection LED, route pill (`P2P`, `RELAY`, or `TEST`),
  `STALL` alert badge (held for 1 second after a frame waited 17 ms or more for
  the other player's pads in a rollback window; lockstep frames never count),
  and a 4-bar connection quality indicator driven by ping, jitter and stalls.
- `PING`: the transport's pad round trip (`rtt_ms`, `--` until a sample exists
  and in a Loopback run, which has no peer), plus `+/-jitter` when the smoothed
  mean deviation (`rtt_jitter_ms`) is non-zero (or `STEADY`): the time from
  stamping a pad to the other side's ack of it. The ack rides the other side's
  next packet, so the figure is the network plus up to one of its frames, and it
  keeps its last value while a wait goes on, since no new pad is stamped, unless
  an ack for a pad already sent arrives meanwhile. It reads higher than an ICMP
  ping and does not measure a stall.
- `DELAY`: the active local input delay and the frames this side may run ahead
  of the other's pads (`WIN nF`, at most `RECOMP_ROLLBACK_WINDOW`), or
  `LOCKSTEP` while the window is closed (a Live round's first 10 frames, and
  from its KO to the next round). A red `DESYNC` mark says a check failed. A
  Loopback run shows its full window; its generated peer's lateness is
  `RECOMP_ROLLBACK_LAG`.
- `ROLLBACK`: the frames the newest rewind ran again, and the deepest rewind in
  a sliding 1-second window (`1S MAX`).
- `6S` telemetry graph: a 48-bucket (6-second) rolling graph plotting pad ping
  as a line, rollback depth as bottom ticks, and stalls as full-height red
  bands (replaced by a `LOOPBACK TEST (LOCAL)` banner in loopback runs).

The runner samples it at every presented frame of the session (not the frames
a rewind runs again unseen), whether the row is on or not, so turning
it on mid-fight shows the session's numbers and a session that ends clears it.
It publishes a host-only snapshot to the presenter and reads the session's own
counters; it writes no guest memory, input record or desync hash, so it is safe
in a Live fight and applies at once online (the reworked ImGui card has been
verified in unit and presenter tests, not yet in a live SyncTest run).

A match that desyncs also shows a red banner at the top of the picture, `DESYNC
DETECTED - MATCH WILL NOT COUNT`, whether the row is on or not, until its fight
is left. Like the card, it is host output only. In DOA1U, whose ranking code is
not hooked, and after a desync found once the result was already written, it
says only `DESYNC DETECTED`.

## Transport and pacing

`netplay.c` sends one UDP packet per frame, and repeats the newest one every
4 ms (direct) or 16 ms (relay) during any wait, the wait for the frame's own
slot included. A packet (`NETPLAY_VERSION = 3`) carries the match's session id,
the sender's frame, how many of the receiver's pads it holds, its frame
advantage, how many frames it can run again in one frame (its budget), its
newest confirmed desync check, and every local pad the receiver has not
acknowledged, run-length encoded as `(length, 18-byte pad)` runs so
repeated pads compress tightly and the next packet covers a lost one without
resends. Packets from any address other than the
configured peer are dropped, and a malformed packet changes nothing. The
session id is a hash of the values that seed the match's RNG, which both sides
hold, and of the agreed match setup (`recomp_netplay_session_id`). Every session packet carries it, so a late
packet of the last match cannot end or feed the next one. A runner of another
version is refused before a match, by the build digest.

A Live fight starts its session from the game's own round handshake
([Xbox Live](xbox-live.md)); the transport replaces the game's delay-based
lockstep and the local pad is this player's controller, on the active guest
port (`g_frontend_active_pad`, usually port 0) for either player index. Only
that guest port drives its host pad's rumble (Loopback's rumble target is port
1 while its pad input stays empty); motor changes during hidden rerun frames are held and flushed when
returning to a visible frame (or when the session ends). Runs with
`--input-script-only` play a generated stream for each player instead.

While the session is outside its window, the newest frame
waits on socket readability (`recomp_live_transport_wait_readable`, waking as
soon as a datagram arrives) for up to 15 s, between rounds too. After 1 s of waiting, the runner presents its last frame again
every 100 ms with an opaque WAITING FOR OPPONENT panel and a countdown
(CONNECTING before first contact), which also keeps the window answering.
If pads arrive in time the session goes on where it stopped; the log names
the frame where the other player went quiet and how long they were gone.
A save waiting for the other player's pads shows the same panel. The Live client
keeps running during a wait, so a player whose address changed is found again.
Shorter hitches in a live round are logged once per second when the second
had one: the time this side waited for the other player's pads after its
frame was due, its own slowest frame, how many frames it ran again after
rewinds and how long they took, and frames frame sync held back so the
other side could catch up. A slow second with long waits points at the other
machine; a slow frame here points at this one, and it includes any frames run
again after a rewind, since the player sees them as one late frame.
Two runners on one machine, through a relay holding each packet 60 ms
(+-20%) and with the joiner pressing a new pad every live frame, ran a hidden
frame in about 5 ms: 2.9 ms of game code, 0.7 ms building draws the hidden
frame drops, and 1 ms saving and loading state. At input delay 0 the host
ran about 80 frames a second again and nearly every live second had a frame
of 33 ms or more; at delay 2 one second did, and at delay 4 none. A hidden
frame now builds a draw only while it could still clear the back buffer
flags the saved state carries: the first on-screen draw after a Swap. In
the same 3,600-frame run at delay 0, frames run again in slow seconds took
3.7 ms instead of 5.6 ms, and the host's seconds with a slow frame fell from
28 to 3 (the joiner's from 41 to 30); guest RAM matched at every check.
A save then took about 0.6 ms: 0.27 ms of guest RAM pages and 0.25 ms
clearing the fiber states' 64 KB stack copies. Saves now clear only their
headers, as a restore reads just the used stack bytes, so a save takes about
0.4 ms. A rewind writes each page once, from the oldest save it undoes, instead
of once per save: on the joiner, whose rewinds undid about four saves, it fell
from 1.0 to 0.64 ms; on the host, about 1.6 saves, from 0.71 to 0.64 ms.
Repeated runs of this test vary by about a fifth, more than this changes.
Three later changes were measured with three runs of each build, taken in
turn. Packed SSE loads and stores of guest RAM compile inline like the
scalar ones (`recomp_types.h`); the calls were about a tenth of a hidden
frame. Saves leave write-watch tracking running (see Host state). Page
hashes are brought up to date at a check, not at every save and rewind. A
frame run again fell from 3.9 to 2.8 ms on the host (4.5, 3.6 and 3.6 ms
against 2.8 three times) and from 4.1 to 2.8 ms on the joiner, a host save
from 0.35 to 0.26 ms and a rewind's load from 0.39 to 0.29 ms. The host's
seconds with a slow frame went from 27, 3 and 0 to 1, 0 and 1, the
joiner's from 37, 28 and 28 to 8, 6 and 9. The host then keeps its pace, so
its rewinds reach further back (3.9 frames each, from 3.1) and hidden
frames still take a fifth of the run. In loopback, lag 4 over 600 frames
ran its 2,376 hidden frames in 7.0 s instead of 9.1 s over four runs of
each build. A session's saves also no longer wait for a pending visibility
test: the wait held 15 of 5,620 host saves for 2 to 3 ms each on this
stage, which has a lens flare. Loopback and SyncTest saves still wait,
since their compares include the counts. A hidden frame now drops a draw
before resolving its render target once the back buffer flags are clear,
and the audio pump reserves its 80 KB output buffer only when it plays. In
a loopback profile the host's draw work fell from 6.4% to 2.0% of a hidden
frame, which took 2.46 ms instead of 2.62 ms; over eight runs of each build
the frames run again took 3% less, less than the netsim varies between
runs. Generated game code is then 82% of a hidden frame. Both
renderers log each draw shader they build with how long it took: D3D11 only
outside its boot precompile, SDL_GPU at boot too.
Freezing the joiner's process for 6 s in the menus held the host on the
panel, and the session then played on into a live round with identical
guest RAM at frame 4,400; killing the joiner ended the host's session 15 s
later. A runner that quits, by closing its window or stopping on an error,
sends the other a goodbye first. The other runner then shows OPPONENT LEFT
for 2 s and ends the session (`rollback:peer-left`); closing the joiner's
window ended the host's session 2.1 s later. Scripted runs that reach their
last frame send none.

The presenter holds shown frames to 60 Hz, and while it normally allows only
one frame in flight, under the frame clock the guest may run up to two frames
ahead into its queue, so a sleep there only used up that slack. So
each new frame of a Live session starts on the runner's own 1/60 s grid, and
a late frame may catch up by at most two frames. The local pad is read and
any rewind taken when the frame's slot arrives, so pacing adds no input lag
and one rewind covers every pad that came in meanwhile. Hidden frames run
unpaced.

The frames that catch up fill the presenter's queue, and a 60 Hz display never
drains it: every later picture would stay two refreshes old for the rest of the
match. So once a frame started late, or a rewind or slow frame delayed `PRESENT`
past 21 ms (about 4.3 ms or more over a 16.7 ms frame), after 30 frames that had
to wait for the queue (summing any mid-frame flushes and tolerating isolated
non-blocking rewinds), one frame gives up its flip while its uploads, copies and
visibility tests still run (`dropsFlip` in `d3d_presenter_thread.cpp`). That
repeats until the game is back on its grid, and once more for the frame still
queued: three flips after a 50 ms hitch. A game on its grid with no late
`PRESENT` gaps loses no flips, even when its pictures wait for the display on
every frame. A gap can cost one probe flip even when the wait is due only to
display phase; if that probe fails to drain the queue, further gap-driven drops
stay suppressed until four frames run without waiting or five seconds pass. A GPU too slow for 60 fps
loses one shown frame in 30. Offline play and the macOS presenter keep every
flip; online frame interpolation keeps every whole frame and instead signals
`guest_lag` from `publish()` so its pacer sheds an intermediate subframe when
backed up.

Each side also reports its advantage: its frame minus the peer's last
reported frame, measured once per new frame and repeated unchanged while it
stalls. The receiver keeps one sample per new peer frame. Both advantages
include the same round trip, so half the difference of the two 16-frame
averages (`recomp_netplay_sync_slew`) is how far ahead one side really is. The
side at least a quarter frame ahead moves its grid back by that fractional lead,
in 1/16-frame (~1 ms) micro-steps (`recomp_netplay_micro_slew_step`) so the
adjustment is imperceptible, then waits 16 frames after the drain before it
checks again. On an asymmetric link the advantages settle equal, so both
sides predict the same number of frames.

Each side picks its own input delay each time the window opens, so once a
round: its pads then run that many frames after they are read, and the other
side predicts that many fewer. The delay shortens the other side's rewinds, not
this side's, so each side sizes it to the budget the other side sends. The lockstep frames before the window time the
round trip, from a pad's first send until the other side says it holds it;
pads first sent before the other side was heard are not counted, so a slow
start-up does not inflate it. If no such sample has arrived when the window opens, the adaptive delay is 0.
Otherwise the adaptive delay uses an effective round trip of `rtt_ms + 2 * rtt_jitter_ms`,
where the jitter part adds at most 66 ms (2 frames) so one spike cannot slow a whole round:
half that in frames, rounded up, plus one, less the other side's budget, at
most 8. A side's budget is how many frames it can run again in 9 ms of a frame:
2 until it has timed 16 rerun frames, then 1 to 4 from its moving averages of a
rewind's load and of one hidden frame. If at least 6 rewinds in one second still
take longer than that, the side sends one frame less (`asking the other side for
more input delay` in the log) and takes it back after ten easy seconds. A rewind
whose load, or average frame, takes over 50 ms counts as a stall and is not
measured, but from the third second in a row with stalls and no normal rewind,
each such second also takes a frame off. A later
round lowers the delay only with 16 round-trip samples or more, and only if the
round trip is 8 ms clear of the step. At zero jitter
and the default 2-frame budget, that gives 0 up to 33 ms, 1 from 34 to 66 ms,
2 from 67 to 100 ms, 3 from 101 to 133 ms, 4 from 134 to 166 ms, and so on up
to 8 from 267 ms. One pad is
read per frame and queued for the frame that many frames on; the slots the
chosen delay opens at that frame are neutral pads. While queued pads drain
after a delay falls, the pad is still read once a frame, and a press in a
skipped frame goes into the next queued pad, so a quick tap is not lost. Since
every pad is sent by its
frame, the two sides need not agree. PC SETTINGS' **Input Delay** row (`Auto`
or `0 F` to `8 F`, saved as `"netplayDelay"`) overrides the adaptive delay, and
`RECOMP_ROLLBACK_DELAY` overrides both: a plain decimal number is used up to 8,
and a larger one takes 8; anything else, including a negative value, keeps the
chosen delay. The log names the delay, round trip, jitter and budget it came
from.

Lockstep frames, from each KO through the next round's intro, run no frame
before the other side's pad for it arrives. At delay 0 each one ran half a
round trip late: on a 15 ms link one KO stretch of 191 frames waited 1.4 s,
and the game and its announcer played at about 70% speed. Once the round trip
is known, lockstep frames queue their pads at least half the round trip in
frames, rounded up, plus one ahead, at most 8. The slots that opens are
neutral pads, which those frames do not read.

At a KO the window does not close at once. From 8 frames to 0 the KO froze for
half a round trip, since its frame waited for every pad it had predicted. The
window stays open until the other side's pads prove that the round ended, then
closes by one frame per frame, with pads already queued at the lockstep delay.
A save page or an open profile file still closes it at once.

Two runners on one machine, each in its own hardlinked play folder, started
at swap 3000 and stopped at frame 900 with every pad confirmed. The lossy
link went through a relay that delayed each packet ±20% and dropped some:

| Link | Input delay | Rollbacks per side | Frames run again | Time |
|---|---|---|---|---|
| localhost | 0 | about 450 | about 455 | 15.0 to 15.2 s |
| localhost | 2 | 0 | 0 | 15.0 s |
| 50 ms each way, 5% loss | 0 | 350 to 390 | 1,210 to 1,270 | 18.9 to 19.1 s |
| 10 ms out, 90 ms back, 2% loss | 0 | 380 to 460 | 1,240 to 1,460 | 17.5 to 19.4 s |
| 10 ms out, 90 ms back, 2% loss | 2 | about 500 | about 950 | 15.4 to 15.5 s |

Other work on the machine moved times by up to 2 s between identical runs.
Alternating runs with and without the grid on the asymmetric link took the
same time within that spread. At input delay 0 the reruns cost more than a
frame's budget, so both sides fall below 60 Hz together.

In every pair the two sides' guest RAM matched except for one save file's
times, which the game lists at boot and the host reports from each play
folder. Players' profiles and save metadata differ the same way; a Live
fight's check ignores them (see "Desync checks").

A temporary hook slept player 1 for 250 ms at frame 300 on localhost with
input delay 2. Before the grid, player 0 settled a frame ahead (advantages
about 2 and 0) and waited 15 times without closing the gap, because each
sleep only drained the presenter queue. With the grid it waited 4 frames
and both advantages were back to 0 by frame 420.

Limits of the transport:

- There is no acknowledged close. A finished side repeats its last packet for
  half a second, then sends `D2EN` (the session ended, the player stays in the
  match) or `D2BY` (the player leaves) six times over half a second. A side that
  gets a normal `D2EN` before its own stop frame still runs up to it on the pads
  it holds, and does not wait there for the last ack. A side that already ran
  ahead of those pads on guesses, as when the other player picks Pause and Quit,
  hands the fight back to the game with no dump and no `FALLBACK` mark. When neither the ack nor a
  `D2EN` comes, a side holding every pad finishes after 2 s. For 15 s after a
  session ends, the transport answers an opponent that still sends with this
  side's last pads and goodbye (`answer_ended` in `live_transport.c`), so a
  connection that drops as the match ends removes nobody from the lobby.
- The grid assumes the 60 Hz progressive mode. With a display slower than
  60 Hz the guest would wait in the presenter queue instead; that is untested.

## Desync checks

Frame 1, every 30th frame and the stop frame of a Live session, each runner hashes guest RAM as the
frame starts, directly over the fight ranges listed below
(`recomp_live_hash_spans` in `live_fight_rules.c`, hashed on live RAM by
`RecompDesyncLog::capture` in `netplay_desync_dump.cpp`, without needing a save on
confirmed frames). Each kept
page has its own hash seeded with its index, matching `recomp_snapshots_hash`
bit for bit. Once
the other player's pads before that frame have all arrived, no rewind
reaches it again and the hash is final. Each packet carries the sender's
newest final frame and hash, 12 bytes, and packets stay capped at 1,185
bytes (up to 60 all-distinct RLE pad runs or all 64 identical pads), under
the matchmaker's 1,200-byte relay limit. Each side keeps its
last eight and compares the other side's newest with its own for that frame.

A mismatch logs the frame, both hashes, and this side's per-span hashes for
that frame (fight main, fight tail, battle state and the RNG's seed inputs) so reports pinpoint
which region diverged, and the RNG reseed's inputs as guest RAM holds them
then (session key, token, batch and match sequence, with the session frame);
sends this side's six span hashes for that frame in a 60-byte `D2SP` packet,
three times and before any goodbye, so the other side's log prints them beside
its own and names the spans that differ (one log is enough, even when this
side ends first); writes guest RAM to
`RECOMP_ROLLBACK_DUMP` when that is set (as of the frame that found it, a
few frames after the checked one); and marks the netplay card with `DESYNC`.
The session goes on with rollback, and later checks of that match stay quiet.

The match no longer counts in DOA2U's rankings, on either side. The game writes
a match as lost and unfinished when it starts (`0xd07f0`) and writes the result
over that when it ends (`0xd08e0`), as running totals. Blocking only the last
write would leave both players with the loss, and the next match would upload the
desynced one anyway. So the match-end hook (`live_fight.c`) writes back the
points, win streak and unfinished count from before the match, and the character
board (`0x297870`) is left alone. The next match starts clean. A desync found
only after the result was written cannot undo it. A false alarm costs the
match's ranking result as well as a log line and a dump. Loopback runs
make no desync checks. A side stalled on the other still compares. Every 20 matching checks
the log says so, with the slowest check.

Frame 1's check only reports. Frame 0 runs in lockstep on both sides' pads,
so a difference at frame 1 most likely predates the session (ruling out
input-driven divergence, though not non-input divergence inside frame 0), and
frames 2 to 29 decide whether the fight diverges too. The log says whether
frame 1 matched; a mismatch logs as above with `(session start, report
only)` and the session goes on to frame 30's check.

Each session start also logs the RNG reseed's inputs before the batch is
zeroed and the six fight spans' hashes as frame 0 starts. Compare two
players' lines: equal span hashes before frame 0 with a frame-1 mismatch
mean frame 0 itself diverged; different ones mean guest RAM differed before
the session.

A mismatch at frame 1, the first later mismatch, and a session the other runner
ended early also write a compact dump to
`private/play-logs/desync-<unix seconds>-s<session>-f<frame>-p<player>-d<dump>.bin`,
at most one report-only session-start dump and four session-ending dumps per
run (with collision suffixes if two launches share the same second): each
confirmed check frame this side still holds (up to
eight), as the kept spans' bytes exactly as hashed, with the own spans
zeroed, beside their hashes, the span tables, the session id and the build digest (format 2, in
`RecompDesyncLog::writeDump`, `netplay_desync_dump.cpp`). Each is about 39 KB a frame. A
failed write is logged and play goes on. With both players' dumps from one
match,

```powershell
python tools/desync_diff.py mine.bin theirs.bin
```

checks that both builds and span tables match, then prints, for each check
frame both hold, which span differs and each differing guest address run
with its first bytes. The dumps hold guest RAM: keep them in `private/` and
never commit them.

A Live fight hashes only the fight: the match and fighter block, the battle
state and the values that seed the game's Mersenne Twister. The generator's own
state stays out: camera shakes that each machine starts by itself draw from it
after the fight's logic (the burning Great Opera's debris does so), and the game
reseeds it before the fight's logic on every frame from batch 10 on. The match
sequence (`0xf19a57`) stays out too: the host counts it up as the match ends and
the other side only when it hears of it, so a check at the match end would report
a desync that is none. Everything else, including each side's
Live layer, profile, HUD, 2D draw state, cloth and stage effects keyed to
frames since boot, is ignored (`live_fight_rules.c`). Inside the fight block,
the bytes each player's own pause menu keeps (`0x878390`, `0x87ae02`),
the side the player picked offline (`0x879bf1`), bytes only draw code uses,
localized text language (`0x878393`), the XAPI launch/relaunch buffer
(`0x879cf0`–`0x87a8f0`), and the
camera, matrices and music track their widescreen and 5.1 choices shape are
left out too; no fight update reads them. Both peers must run a build with
the same exclusion table, since differing tables produce different check
hashes. Without that, pausing either side
failed the next check, which compared the pauser's `0x878390` with the other
side's.

One camera byte is not local: `camera_pick_move_camera` (`0x376d0`) picks a
move's camera side from the picture's shape, and `0x87d49f` holds the result,
which the fight reads. A 16:9 and a 4:3 player could then play different
fights. In a session the hook gives both the 4:3 answer, and the byte stays
checked. A thrown accessory (`fighter_accessory_item_update`, `0x53680`) had the
same problem: it comes to rest when it leaves the camera's view, and only then
may the throw move start again. Its view test (`0x286790`, called from
`0x53fb5`) now uses the 4:3 cone on both sides; drawing keeps each PC's own.
With the whole of guest
RAM hashed, the first live round failed its first check after the HUD
appeared, at frame 1,500, and both sides' guest RAM at that frame differed in
15 bytes, all of them HUD colours. SyncTest and the dumps still compare them.

The title and menu demo scenes run real fights with up to four fighters, and
leave what they wrote in the fight block. A runner that sat on the attract
demo started a Live single battle against a fresh one with different bone
matrices, copies of fighter positions, matrix rows and the demo manager's own
state, and failed the frame-30 check; two fresh runners matched through frame
1,200 at the same speed, and two runners that had both watched the demo
failed on one word their last scenes left. Each match's round start
(`battle_online_round_start`, `0xd1000`) now zeroes all four fighters' bone
matrices before the session's first save, so both sides start from the same
bones and the bones the fight writes stay checked. The match load
(`battle_start_fight`, `0xce050`) would be earlier, but the program reaches it
by a direct tail call that the manual lookup never sees. Only the spans where those two runners' dumps differed are
left out of the hash; leftovers from scenes they did not watch may still
fail the frame-30 check. The bytes between the spans that the
fight reads stay in.

One such leftover was the CPU level (`g_cpu_ai_level`, `0x87d0d4`). An
offline fight sets it (7 for some modes, a Story table entry for others), and
a Live fight neither writes nor reads it: the round's level update skips it
while the player flag `0x8783a8` is 1, and only the CPU's AI reads it. Two
runners with different offline histories failed the frame-30 check on that
one byte, so the round start zeroes it with the bones.

Offline Story and Tag leave three more, and every player who had won such a
fight failed the frame-30 check against a player who had not. The results page's
time per ladder opponent (`0x87d0d8`-`0x87d108`) is written when an offline fight
is won. The cut scenes' text work table (`0x87d648`-`0x87f2b0`) and the flag that
swaps a fighter's model in a cut scene (`0x87f51c`) are written by Story. No
fight code reads them, so they stay out of the hash. The next byte, `0x87f51d`,
is read by the fight and stays in.

A finished Live match leaves more. Players who had just fought stayed in sync
with each other, but failed the frame-30 check against a fresh runner whose
match-load history differed. Every match load advances the
music rotation (`0x879bf0`), and only the choice of music reads it, so it stays
out of the hash, as does offline 2P Versus's stage rotation (`0x8783b5`).
Returning winners and rematches also skip `select_init_new_match_online`, so
post-match win/draw counts (`g_match_result_counts`, `0x87cfb4`-`0x87cfb9`,
read only by the offline Versus scoreboard `0xbde80`) and the post-match
counter byte (`0x87d49c`, offline wrap only) stay out of the hash, along with
the back-buffer size and aspect globals (`0x877ea0`, `0x8783b8`, `0x87d3b0`)
and the 74 KB draw-only matrix scratch buffer before `g_spectator_view_mode`
(`0x863a8c`-`0x875c0f`). The
round start also zeroes the KO replay's position (`0x87d25c`, `0x87ae2c`),
which every replay leaves at 299; the four hurtbox buffers, whose unused
slots keep the last fight's values; all four fighters' bone position banks
(`0x8783f0`, `0x8793f0`) so frame 0 does not shift pre-handshake positions into
frame 1; fighters 2 and 3's second bone bank; `0x87d3d0` selection scratch; and
unused `g_player_pick_costumes` slots (`0x87d3b8`) in Single Battle. The attack hitbox radii (`0x87d408`-`0x87d480`)
are live fight state, so the round start zeroes them and they stay checked, like
the other attack and body collision slots.

The match load keeps two stages loaded and puts a new stage in whichever of
its two slots is free. A runner that had played an offline fight on another
stage loaded the Live stage into slot 1 while a fresh one used slot 0, and
they failed the frame-30 check on `g_stage_slot` (`0x8783a9`) and
`g_stage_ids` (`0x87cfa4`) alone. The fight reads the stage through the slot,
so both played the same stage; those three bytes stay out of the hash.

A spectator who joins mid-fight loads the two fighters it watches into fighter
slots 2 and 3, and a cache miss in Single Battle or 1v1 Team Battle can load a
side's active fighter into slot `active ^ 2` (2 or 3). The game unloads idle
slots only where it wants their memory (`0xaadd0` on the way to the lobby,
`0xc5d40` in `battle_start_fight` for the stage), so an idle bank could stay
loaded into that player's next fight and `0xc5080` runs on every flagged slot.
At round start in Single Battle and 1v1 Team Battle, the runner unloads each
side's idle slot (`active ^ 2`, as `0xc5d40` does) with `fighter_bank_unload`
(`0xd3ac0`), leaving any unflagged slot alone and restoring registers and stack
below ESP. Because each runner's bank slot choice (`0x87ae51`, `0x87aee5`) and
loaded flags (`0x87ad74..0x87ad77`) still depend on earlier fights while gameplay
reads through the slot, those six bytes stay out of the hash, and Single Battle
writes each side's active fighter into both indices 0 and 1 of the fighter lists
(`0x87ae0c`, `0x87d24c`).

A fighter's model has two slots per side, like the stage:
`fighter_model_slot_select` (`0xd54d0`) takes the side's other slot when
that one already holds the character and costume. A player who had just
fought kept side 1's model in slot 3 while the former spectator loaded it
into slot 1, and they failed the first check on the side record's `+0x22`
(`0x87ae52`, `0x87aee6`) alone. The fight reads the model's sections through
the slot, so both played the same model; those two bytes stay out of the
hash, as the section pointers already did.

Two scripted runners on one machine at input delay 0 played six live rounds
in 15,600 frames, about 10,400 of them with the rollback window open, and
every check matched. After the first, a check took 0.01 to 0.06 ms, and
saves spent about 0.06 ms a frame hashing the pages they copy. Saves and rewinds later switched to marking pages stale for
`recomp_snapshots_hash` (0.1 to 0.6 ms every 30 frames, or 4 to 6 ms on a
64 MB first pass). Live sessions now bypass that scan and hash only the 15
kept fight pages directly from live RAM via `recomp_snapshots_hash_ranges`
(~8 us per check, bit-identical to `recomp_snapshots_hash`), while
`recomp_snapshots_hash` remains available for whole-RAM callers with moving
ignored ranges.

`RECOMP_ROLLBACK_FLIP=<frame>` is a test hook that flips the low bit of
fighter 1's life (`0x87ae54`) on that side alone at that frame. With it on
the joiner at frame 2,000 of a live round, both sides found the desync at
the next check, frame 2,010.

Limits of the checks:

- Only guest RAM is hashed; the host modules' state (D3D8, DirectSound,
  fibers, CPU) is not, and a difference only in the ignored ranges goes
  unseen.
- A desync is found at the next check frame plus about a round trip: up to
  half a second plus a round trip after it began.

